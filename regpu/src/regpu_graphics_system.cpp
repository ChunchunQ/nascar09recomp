// rexgpu-regpu for NASCAR 09: ReGPU (zer0ducksgiven/ReGPU, rexglue-driver branch, NOBK patch)
// behind ReXGlue's GPU plugin interface. Based on Glue2GPU's plugin (MIT, zer0ducksgiven/Glue2GPU,
// plugin/src/regpu_graphics_system.cpp) with Forza Horizon's hooks left out, via mk9-pc's copy.
// [nascar] No button-icon atlas. Static shaders: nascar_static_shaders.cpp reads the shipped shaders from
// qkl_boot.ast (first start compiles those the pipeline seed uses, behind the NOBK boot screen).
#include "regpu_graphics_system.h"
#include "overlay.h"
#include "stack_dump.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>  // CommandLineToArgvW

#include <rex/cvar.h>
#include <rex/kernel/xboxkrnl/video.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/mmio_handler.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <rex/system/xvideo.h>
#include <rex/ui/window.h>

#include <regpu/driver.h>
#include <regpu/regpu.h>

// Settings ReXGlue's own GPU plugin (rexgpu-xenos) defines; with this plugin loaded instead they
// would be unknown. The launcher passes all three.
REXCVAR_DEFINE_BOOL(vsync, true, "Display", "Wait for the display's refresh (ReGPU)");
REXCVAR_DEFINE_INT32(anisotropic_override, -1, "Display",
                     "Texture filtering: -1 the game's, 0 off, 1-5 1x-16x anisotropic (ReGPU)");
REXCVAR_DEFINE_INT32(resolution_scale, 1, "Display",
                     "Drawing size: 1 1280x720, 2 2560x1440, 3 3840x2160 (ReGPU)");

extern const char kNascarPipelineSeed[];  // regpu\seed\pipelines.manifest, compiled in (CMakeLists.txt)
// [nascar] The NOBK.Online screen shown while ReGPU builds the seed's pipelines (nascar_boot_screen.cpp).
bool NascarBootScreen(const wchar_t* title, uint32_t done, uint32_t total, std::vector<uint8_t>& rgba);
// [nascarart] concept 1 (the intro's burnout, the logo, the slanted bar) at the output's size; the end of the boot
// work (the theme music stops). Both in nascar_boot_screen.cpp.
bool NascarBootScreenSized(const wchar_t* title, uint32_t done, uint32_t total, uint32_t width, uint32_t height,
                           std::vector<uint8_t>& rgba);
void NascarBootScreenEnd();
// [nascar] The shipped shaders in the player's game files (nascar_static_shaders.cpp).
std::vector<regpu::ScannedShader> NascarStaticShaders();
bool NascarStaticShadersSaved();

// [nascar] nascar09.exe's cvar nascar_game_path (a folder or a disc image), for the static shader search when
// NASCAR_GAME_DIR is not set (nascar_static_shaders.cpp GamePath). "" when unset.
std::wstring NascarGamePathSetting()
{
    std::string v = rex::cvar::GetFlagByName("nascar_game_path");
    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front())
        v = v.substr(1, v.size() - 2);
    return v.empty() ? std::wstring() : std::filesystem::u8path(v).wstring();
}

namespace glue2gpu
{
namespace
{
constexpr uint32_t kRegisterBase = 0x7FC80000;

rex::memory::Memory* g_memory = nullptr;
rex::runtime::FunctionDispatcher* g_dispatcher = nullptr;
rex::system::KernelState* g_kernel = nullptr;

// ReGPU's threads (vblank interrupt, command processor) are guest threads.
std::mutex g_threadsMutex;
std::vector<rex::system::object_ref<rex::system::XHostThread>> g_threads;

std::atomic<bool> g_running{ false };
std::atomic<uint64_t> g_swapCount{ 0 };

// "--name=value" from the command line ("" when absent): these settings are registered after
// ReXGlue parsed it.
std::string StartingFlag(const char* name)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::string value;
    const std::wstring prefix = L"--" + std::wstring(name, name + strlen(name)) + L"=";
    for (int i = 1; argv && i < argc; i++)
        if (std::wstring_view(argv[i]).rfind(prefix, 0) == 0)
            for (const wchar_t* p = argv[i] + prefix.size(); *p; p++)
                value += char(*p);
    LocalFree(argv);
    return value;
}

uint32_t Alloc(bool physical, uint32_t size, uint32_t align)
{
    if (!physical)
        return g_memory->SystemHeapAlloc(size, align);
    // The 0xA0000000 view (64 KB pages), where ReGPU expects physical memory.
    constexpr uint32_t kPage = 64 * 1024;
    auto* heap = g_memory->LookupHeapByType(true, kPage);
    const uint32_t base = heap->heap_base();
    uint32_t address = 0;
    if (!heap->AllocRange(base, base + heap->heap_size() - 1, (size + kPage - 1) & ~(kPage - 1),
                          std::max(align, kPage),
                          rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                          rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite,
                          /*top_down=*/true, &address))
    {
        REXLOG_ERROR("regpu: physical alloc of {:#x} bytes (align {:#x}) failed", size, align);
        return 0;
    }
    REXLOG_INFO("regpu: physical alloc {:#x} bytes at {:08X}", size, address);
    return address;
}

void CreateThread(const char* name, void (*body)(PPCContext&))
{
    auto* thread = new rex::system::XHostThread(g_kernel, 128 * 1024, 0, [body]() {
        body(*rex::system::XThread::GetCurrentThread()->thread_state()->context());
        return 0;
    });
    thread->set_name(name);
    thread->Create();
    std::lock_guard lock(g_threadsMutex);
    g_threads.emplace_back(thread);
}

uint32_t CurrentPcr()
{
    return rex::system::XThread::GetCurrentThread()->pcr_ptr();
}

// ReGPU sets r3/r4 (source, user data); ExecuteInterrupt takes the dispatcher's lock itself.
void GuestCall(PPCContext& ctx, uint32_t address)
{
    auto* thread = rex::system::XThread::GetCurrentThread();
    uint64_t args[] = { ctx.r3.u64, ctx.r4.u64 };
    g_dispatcher->ExecuteInterrupt(thread->thread_state(), address, args, 2);
}

// GLUE2GPU_WRITEBACK: which resolves are also written to guest memory, for titles that read them
// on the CPU. "some" (default): an image the first time it is resolved and again after 60 frames
// without it; "all" (deferred), "now", "none".
regpu::Writeback ResolveWriteback(const regpu::ResolveCopy& copy)
{
    static const std::string mode = std::getenv("GLUE2GPU_WRITEBACK") ? std::getenv("GLUE2GPU_WRITEBACK") : "some";
    regpu::Writeback w;
    if (mode == "none")
        return w;
    if (mode == "some")
    {
        static std::mutex mutex;
        static std::unordered_map<uint64_t, uint64_t> lastSeen;  // image -> swap of its last resolve
        const uint64_t key = uint64_t(copy.base) << 32 ^ uint64_t(copy.width) << 18 ^ uint64_t(copy.height) << 6 ^
                             copy.format ^ (copy.depth ? 1ull << 63 : 0);
        const uint64_t now = g_swapCount.load(std::memory_order_relaxed);
        std::lock_guard lock(mutex);
        auto [it, fresh] = lastSeen.try_emplace(key, now);
        const bool stale = !fresh && now - it->second > 60;
        it->second = now;
        if (!fresh && !stale)
            return w;
    }
    w.mode = mode == "now" ? regpu::Writeback::Mode::Now : regpu::Writeback::Mode::Deferred;
    return w;
}

void InterruptLockAcquire(int) {}
void InterruptLockRelease() {}

// The title paces itself by VdQueryVideoMode's refresh rate (NASCAR: video_mode_refresh_rate=60);
// ReGPU's vblank follows it.
// [nascar] 26 Nov (live frame rate): F1 > SETTINGS > Frame rate changes video_mode_refresh_rate while the game runs
// (nascar_hooks.h Fps_TaskRate: 60 for 30 fps, else the frame rate). When it changes, ReGPU's frame cap follows it
// (with vsync: the refresh, at least 60; vsync off keeps no cap), as SetupGuestGpu set it from nascar_fps at start.
void RefreshRateLoop()
{
    double last = -1.0;
    while (g_running)
    {
        rex::system::X_VIDEO_MODE mode;
        rex::kernel::xboxkrnl::VdQueryVideoMode(&mode);
        const double hz = std::max(1.0, double(float(mode.refresh_rate)));
        regpu::driver::SetRefreshRate(hz);
        if (last > 0.0 && hz != last)
        {
            const regpu::Config& config = regpu::GetConfig();
            const uint32_t cap = config.vsync ? uint32_t(std::clamp(int(hz + 0.5), 60, 240)) : 1000u;
            if (cap != config.maxFps)
            {
                REXLOG_INFO("glue2gpu: frame cap {} fps (guest refresh {:.0f} Hz)", cap, hz);
                regpu::SetFrameLimit(cap, config.vsync);
            }
        }
        last = hz;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
}

void SetSwitchDefault(const char* name, bool env_too)
{
    if (std::getenv(name))
        return;
    if (env_too)
        _putenv_s(name, "1");
    regpu::driver::SetSwitch(name, true);
}

// [nascardeck] Running under Wine / Proton (the Steam Deck, a Linux PC): checked once.
bool UnderWine()
{
    static const bool wine = [] {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        return nt && GetProcAddress(nt, "wine_get_version") != nullptr;
    }();
    return wine;
}
// [nascardeck] [deck1610] (from mk9-pc) The output for a window narrower than 16:9 (the Steam Deck's 1280x800 screen):
// as tall as the window's shape needs, so ReGPU draws the 16:9 picture in the middle with black bars
// (Config::RenderSize: never narrower than 16:9) instead of the swap chain stretching it to 16:10 ("squeezed from the
// sides" on MK9). 16:9 and wider windows keep the size asked for.
HWND g_fit_window = nullptr;
void FitToWindow(uint32_t& w, uint32_t& h)
{
    RECT c{};
    if (!g_fit_window || !GetClientRect(g_fit_window, &c) || c.right <= 0 || c.bottom <= 0 || !w || !h)
        return;
    const uint64_t cw = uint64_t(c.right), ch = uint64_t(c.bottom);
    // [wide] Wider than 16:9 (21:9, 32:9; GRAPHICS.md 73, 31 Dec 2026): as wide as the window's shape needs. ReGPU then draws a
    // wider view with the menus and the HUD at 16:9 in the middle, or, with nascar_wide = "16:9", the 16:9 picture between bars
    // (Config::aspectW). Before, the swap chain stretched the 16:9 picture. A hair off 16:9 (a maximised window) stays.
    regpu::Config& config = regpu::GetConfig();
    config.aspectW = config.aspectH = 0;
    if (cw * 900 > ch * 1624)
    {
        const std::string v = rex::cvar::GetFlagByName("nascar_wide");
        const uint32_t before = w;
        w = uint32_t(uint64_t(h) * cw / ch + 1) & ~1u;
        if (v.find("16:9") != std::string::npos)
            config.aspectW = 16, config.aspectH = 9;
        else if (cw * 9 > ch * 32)
            config.aspectW = 32, config.aspectH = 9;
        REXLOG_INFO("glue2gpu: the window is {}x{} (wider than 16:9): output {}x{} instead of {} wide, {}", c.right, c.bottom, w, h, before,
                    config.aspectW == 16 ? "16:9 between bars" : "the whole width");
        return;
    }
    if (cw * 9 >= ch * 16) // 16:9
        return;
    const uint32_t tall = uint32_t(uint64_t(w) * ch / cw) & ~1u;
    if (tall > h)
    {
        REXLOG_INFO("glue2gpu: the window is {}x{} (narrower than 16:9): output {}x{}, the 16:9 picture between bars",
                    c.right, c.bottom, w, tall);
        h = tall;
    }
}

// [nascar] Anti-aliasing (nascar09.exe's setting nascar_msaa when it exists, else the NASCAR_MSAA environment variable:
// 1 off, 2, 4, 8): ReGPU draws the game's render targets multisampled and resolves them; it drops to the most the
// graphics card supports. Unknown cvar: "" -> off. Read at start and every frame (ApplyMsaaSetting): upstream ReGPU's
// regpu::SetMsaa changes the sample count between frames (renderer.cpp ApplyMsaa), no restart.
uint32_t MsaaSetting()
{
    // [nascardeck] [deckmsaa] Under Wine (the Steam Deck) anti-aliasing stays off: switching it on rebuilds every
    // pipeline, which vkd3d-proton does slowly (MK9 froze on the Deck after 2x from F1).
    if (UnderWine())
        return 1u;
    std::string msaa = rex::cvar::GetFlagByName("nascar_msaa");
    if (msaa.empty())
        if (const char* env = std::getenv("NASCAR_MSAA"))
            msaa = env;
    const int samples = std::atoi(msaa.c_str());
    return (samples == 2 || samples == 4 || samples == 8) ? uint32_t(samples) : 1u;
}

// [nascar] F1 > SETTINGS > Upscaling (nascar09.exe's cvar nascar_upscaler; ported from mk9-pc), read every frame:
// ReGPU switches the upscaler and its quality without a restart. DLSS / FSR 3 come from regpu-upscalers.dll; without
// it, or on a GPU without DLSS, ReGPU falls back to FSR 1. GLUE2GPU_UPSCALER (a test switch) wins.
void ApplyUpscalerSetting()
{
    if (std::getenv("GLUE2GPU_UPSCALER"))
        return;
    static std::string last = "\x01";
    const auto unquoted = [](std::string v) {
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
            v = v.substr(1, v.size() - 2);
        return v;
    };
    std::string value = unquoted(rex::cvar::GetFlagByName("nascar_upscaler"));
    // "DLSS5 NR" (nascar_neural): neural rendering by regpu-nr.dll; it needs ReGPU's temporal path, so with
    // Upscaling off it runs DLAA (native resolution) underneath.
    // "on" = fast model, "full" = full model: regpu-nr.dll reads REGPU_NR_PRESET (2 fast, 1 full) every frame and
    // recreates its feature when it changes.
    const std::string nr_value = unquoted(rex::cvar::GetFlagByName("nascar_neural"));
    const bool neural = nr_value == "on" || nr_value == "full";
    SetEnvironmentVariableA("REGPU_NR_PRESET", nr_value == "full" ? "1" : "2");
    // "Frame generation" (nascar_framegen): off / fsr (AMD, ReGPU fsr3_fg.cpp) / dlss (NVIDIA, dlssg.cpp); it needs
    // the temporal path too. NASCAR runs at 30 fps: the swap chain then shows 60 pictures a second.
    const std::string fg_value = unquoted(rex::cvar::GetFlagByName("nascar_framegen"));
    uint32_t framegen = fg_value == "dlss" ? 2u : (fg_value == "fsr" || fg_value == "on") ? 1u : 0u;
    // [nascar] 26 Nov: with the game's frame rate unlocked (nascar_fps > 30), frame generation only helps when
    // vsync is on and twice the game rate fits the screen's refresh; otherwise it would hold the game at half the
    // refresh and add lag, so it is ignored (the saved setting stays).
    const int game_fps = std::atoi(rex::cvar::GetFlagByName("nascar_fps").c_str());
    if (framegen && game_fps > 30)
    {
        static int refresh = 0;
        static ULONGLONG refresh_at = 0;
        if (const ULONGLONG now = GetTickCount64(); refresh == 0 || now - refresh_at > 1000)
        {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            refresh = EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1
                          ? int(dm.dmDisplayFrequency) : 60;
            refresh_at = now;
        }
        const bool vsync = rex::cvar::GetFlagByName("vsync") != "false";
        if (!vsync || 2 * game_fps > refresh)
        {
            static int logged = -1;
            if (logged != game_fps * 1000 + refresh)
                REXLOG_INFO("glue2gpu: frame generation off ({} fps x2 > {} Hz{})", game_fps, refresh, vsync ? "" : ", vsync off");
            logged = game_fps * 1000 + refresh;
            framegen = 0;
        }
    }
    if ((neural || framegen) && (value.empty() || value == "off"))
        value = "dlaa";
    const std::string key = value + (neural ? "+nr" + nr_value : "") + "+fg" + std::to_string(framegen);
    if (key == last)
        return;
    last = key;
    regpu::GetConfig().neural = neural ? 1u : 0u;
    regpu::GetConfig().frameGeneration = framegen;
    using Up = regpu::Config::Upscaler;
    struct Mode { const char* name; Up upscaler; uint32_t quality; };
    static const Mode modes[] = { { "dlaa", Up::Dlss, 0 }, { "dlss_quality", Up::Dlss, 1 }, { "dlss_balanced", Up::Dlss, 2 },
        { "dlss_performance", Up::Dlss, 3 }, { "fsr_native", Up::Fsr3, 0 }, { "fsr_quality", Up::Fsr3, 1 },
        { "fsr_balanced", Up::Fsr3, 2 }, { "fsr_performance", Up::Fsr3, 3 } };
    regpu::Config& config = regpu::GetConfig();
    config.upscaler = Up::Off;
    config.quality = 1;
    for (const Mode& m : modes)
        if (value == m.name)
        {
            config.upscaler = m.upscaler;
            config.quality = m.quality;
        }
    // ReGPU's temporal path (motion vectors in a second, single-sample target) does not mix with ReGPU's MSAA
    // (nascar_msaa; the game's own 4x EDRAM tiles are not this): while DLSS / DLAA / FSR 3 is on the glue sets MSAA to
    // 1 (ApplyMsaaSetting, regpu::SetMsaa), and back to nascar_msaa when the upscaler is turned off. No restart.
    REXLOG_INFO("glue2gpu: upscaling {}{}{}", config.upscaler == Up::Off ? "off" : value, neural ? ", neural rendering on" : "",
                framegen == 2 ? ", DLSS frame generation" : framegen == 1 ? ", FSR frame generation" : "");
}
// [nascar] Whether the upscaler chosen now is a temporal one (DLSS / DLAA / FSR 3 / FSR 4; DLSS5 NR and frame
// generation run DLAA underneath): those need ReGPU's MSAA off.
bool TemporalUpscalerOn()
{
    using Up = regpu::Config::Upscaler;
    const Up up = regpu::GetConfig().upscaler;
    return up == Up::Dlss || up == Up::Fsr3 || up == Up::Fsr4;
}
// [nascar] 29 Nov (ReGPU on upstream main): anti-aliasing while the game runs through upstream's regpu::SetMsaa
// (taken at the start of ReGPU's next frame, GPU idle; every pipeline is built again for the new count, a short
// hitch). The rule of NASCAR's own live MSAA (26 Nov) stays: MSAA 1 while a temporal upscaler is on, nascar_msaa
// again when it is turned off. The FPS corner shows "MSAA Nx" without an upscaler (renderer.cpp, REGPU_ACTIVE).
void ApplyMsaaSetting()
{
    const bool temporal = TemporalUpscalerOn();
    const uint32_t want = temporal ? 1u : MsaaSetting();
    static uint32_t last = 0;
    if (last == 0)
        last = std::max(1u, regpu::GetConfig().msaa); // the count ReGPU started with (SetupGuestGpu)
    if (want == last)
        return;
    last = want;
    regpu::SetMsaa(want);
    REXLOG_INFO("glue2gpu: anti-aliasing {}x (live{})", want, temporal ? ", off for the temporal upscaler" : "");
}
// [nascar] F1 > SETTINGS > Texture filtering while the game runs (as mk9-pc [liveaniso]): anisotropic_override read
// every frame; ReGPU writes the new samplers into its next bank and the draws switch to it (regpu::SetAnisotropy).
void ApplyTextureFiltering()
{
    static std::string last = "\x01";
    const std::string aniso = rex::cvar::GetFlagByName("anisotropic_override");
    if (aniso == last)
        return;
    const bool first = last == "\x01";
    last = aniso;
    if (first)
        return; // SetupGuestGpu set the starting value
    const int level = aniso.empty() ? -1 : std::atoi(aniso.c_str());
    regpu::SetAnisotropy(level <= 0 ? level : 1 << (level - 1));
    REXLOG_INFO("glue2gpu: texture filtering {} (live)", aniso);
}
// [nascar] F1 > SETTINGS > Resolution while the game runs (as mk9-pc [liveres]): nascar_render (auto, 720p, 1080p,
// 1440p, 4k) read every frame; a change goes to regpu::SetOutputSize (ReGPU's next frame: surfaces, upscaler and
// swap chain rebuilt). "auto" is picked as nobk_setup.cpp AutoRender does, by the height of the game window's monitor.
// The starting size stays the game side's (resolution_scale / GLUE2GPU_RES).
void ApplyLiveRender()
{
    const auto unquoted = [](std::string v) {
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
            v = v.substr(1, v.size() - 2);
        return v;
    };
    static std::string lastRender = "\x01";
    std::string render = unquoted(rex::cvar::GetFlagByName("nascar_render"));
    // [wide] The window's shape and the "Wide screen" row count too, live. Taken when the window has kept its size for half a
    // second (not while it is dragged).
    static LONG cw = 0, ch = 0, usedW = 0, usedH = 0;
    static ULONGLONG since = 0;
    if (RECT c{}; g_fit_window && !IsIconic(g_fit_window) && GetClientRect(g_fit_window, &c) && c.right > 0 && c.bottom > 0)
    {
        if (c.right != cw || c.bottom != ch)
            cw = c.right, ch = c.bottom, since = GetTickCount64();
        if (!usedW || GetTickCount64() - since > 500)
            usedW = cw, usedH = ch;
    }
    const std::string key = render + "|" + std::to_string(usedW) + "x" + std::to_string(usedH) + "|" + unquoted(rex::cvar::GetFlagByName("nascar_wide"));
    if (key == lastRender)
        return;
    // (The window can have changed between the start and the first picture; the same size does nothing. A size given for a test stays.)
    static const char* given = std::getenv("GLUE2GPU_RES");
    const bool first = lastRender == "\x01" && given && std::string(given) != "1920x1080";
    lastRender = key;
    if (first)
        return;
    if (render != "720p" && render != "1080p" && render != "1440p" && render != "4k")
    {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        HWND window = static_cast<HWND>(regpu::GetConfig().hostWindow);
        HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
        const int h = monitor && GetMonitorInfoW(monitor, &mi) ? int(mi.rcMonitor.bottom - mi.rcMonitor.top) : 1080;
        render = h <= 900 ? "720p" : h <= 1200 ? "1080p" : h <= 1600 ? "1440p" : "4k";
    }
    uint32_t w = render == "720p" ? 1280 : render == "1080p" ? 1920 : render == "1440p" ? 2560 : 3840;
    uint32_t h = render == "720p" ? 720 : render == "1080p" ? 1080 : render == "1440p" ? 1440 : 2160;
    FitToWindow(w, h); // [nascardeck] [deck1610]
    regpu::SetOutputSize(w, h);
    REXLOG_INFO("glue2gpu: resolution {} ({}x{}, live)", render, w, h);
}
// [wide] NASCAR's menus and race display. ReGPU pulls corners at the picture's left or right edge out to the wide edge (backgrounds, fades). The
// speed display's bar ends at the right edge too and was stretched beside its texts: with these shaders (the pictures, fills and the map of the
// menus and of the race display) only corners that are also at the top or bottom (a layer over the whole screen) are pulled.
constexpr uint64_t kFlatVs[] = { 0x48059a7752df3006ull, 0x6ba6b5900b2e3e02ull, 0x00c6196aae897538ull, 0x0ceda3caefca5080ull,
    0x780cbb08a65f518full, 0xd8a4ca673a96b6c1ull };
// The race display keeps panels waiting beside the picture (the lap's split time, the tyres) and slides them in: on a wide screen they stood in
// view. o[15].w carries the corner's place in the 16:9 picture and these pixel shaders cut what lies beyond it.
// (Not ef91d5ba109a8d40 / 490bfdb620e41cbc: the race's flares and sparks, which may reach past it.)
constexpr uint64_t kFlatPs[] = { 0xeed7fdc400831ec8ull, 0x99f5ebd4c7dfaa65ull, 0xaf25d5a2d17e0794ull, 0xfcd942d9ba0793c9ull };
// The title picture (2722327c834c343b with eed7fdc400831ec8) reaches a few pixels past 16:9, so it was neither pulled nor covered the sides, where
// the garage showed. It is drawn over the whole width, the picture kept at 16:9 in the middle and its outermost colours carried on, darker, to
// both sides (the look of our own first start screen). o[15]: x -1 / 1 at the left / right corner, y the part of the width the picture takes.
constexpr uint64_t kTitleVs = 0x2722327c834c343bull, kTitlePs = 0xeed7fdc400831ec8ull;
// The films (demo, intro): they were pulled to the whole width, everything in them too wide. 16:9 in the middle, black beside it.
constexpr uint64_t kFilmVs = 0xd0a9b9996ba70a13ull, kFilmPs = 0xc1836da7b8b63f19ull;
uint32_t TitleSides(std::string& hlsl, bool pixel, bool film)
{
    const std::string at = pixel ? "    float4 oC0 = 0" : "    if (flat && vwide.w > 0.5";
    const size_t p = hlsl.rfind(at), end = pixel ? hlsl.rfind("    float4 oC[1] = { oC0 };") : 0;
    if (p == std::string::npos || end == std::string::npos)
    {
        REXLOG_WARN("[wide] the title picture's {} shader has another shape", pixel ? "pixel" : "vertex");
        return 0;
    }
    if (pixel)
    {
        hlsl.insert(end, "    oC0.rgb *= titleShade;\n");
        hlsl.insert(p, "    float titleShade = 1.0;\n"
                       "    { const float s = input.o[15].x, sx = ddx(s), t = s / max(input.o[15].y, 0.01); const float2 ux = ddx(r0.xy);\n"
                       "      if (input.o[15].z > 0.5 && abs(sx) > 1e-9) {\n"
                       "        const float c = clamp(t, -0.998, 0.998); r0.xy += (c - s) * ux / sx;\n"
                       + std::string(film ? "        titleShade = abs(t) > 1.0 ? 0.0 : 1.0; } }\n" : "        titleShade = 1.0 - 0.8 * saturate((abs(s) - input.o[15].y) / max(1.0 - input.o[15].y, 0.05)); } }\n"));
    }
    else
        hlsl.insert(p, "    const float titleX = flat ? ndc.x : ndc.x / max(vwide.x, 0.01);   // (drawn with a camera of its own: already narrowed)\n"
                       "    if (vwide.w > 0.5 && vwide.z < 1.0 && (vte.x & 0x30Fu) != 0x300u) r.o[15].w = titleX;   // (cut at the 16:9 picture's sides, kFlatPs)\n"
                       "    if (vwide.z < 1.0 && (vte.x & 0x30Fu) != 0x300u && abs(titleX) > 0.98 && abs(ndc.y) > 0.98) {\n"
                       "        r.o[15] = float4(sign(ndc.x), vwide.z * abs(titleX), 1, 0); ndc.x = sign(ndc.x) * 1.00001; }\n    else\n");
    return 1;
}
uint32_t WideRewriteShader(uint64_t hash, std::string& hlsl, bool pixel)
{
    uint32_t tag = 0;
    if (hash == (pixel ? kTitlePs : kTitleVs))
        tag = TitleSides(hlsl, pixel, false);
    if (hash == (pixel ? kFilmPs : kFilmVs))
        return TitleSides(hlsl, pixel, true);
    if (pixel && std::find(std::begin(kFlatPs), std::end(kFlatPs), hash) != std::end(kFlatPs))
    {
        const size_t at = hlsl.rfind("    float4 oC0 = 0");
        if (at == std::string::npos)
            REXLOG_WARN("[wide] pixel shader {:016X} has another shape", hash);
        else
            hlsl.insert(at, "    if (abs(input.o[15].w) > 1.0) discard;\n"), tag = 1;
    }
    if (pixel || std::find(std::begin(kFlatVs), std::end(kFlatVs), hash) == std::end(kFlatVs))
        return tag;
    // (menus drawn with a camera of their own, not flat, are narrowed already: their place in the 16:9 picture is ndc.x / vwide.x)
    static const std::string kLine = "    if (flat && vwide.w > 0.5", kEdge = "abs(ndc.x) < 0.999)) ndc.x *= vwide.z;";
    const size_t line = hlsl.rfind(kLine), at = hlsl.rfind(kEdge);
    if (line == std::string::npos || at == std::string::npos || at < line)
    {
        REXLOG_WARN("[wide] shader {:016X} has no edge rule", hash);
        return 0;
    }
    hlsl.replace(at, kEdge.size(), "abs(ndc.x) < 0.999 || abs(ndc.y) < 0.98)) { r.o[15].w = ndc.x; ndc.x *= vwide.z; }");
    hlsl.insert(line, "    if (!flat && vwide.w > 0.5 && vwide.z < 1.0 && (vte.x & 0x30Fu) != 0x300u) r.o[15].w = ndc.x / max(vwide.x, 0.01);\n");
    return 1;
}
// [wide] How much wider than 16:9 the picture is (1 on a 16:9 screen), for the game's camera (nobk_regpu_game_wide below).
std::atomic<float> g_wide{ 1.0f };
std::atomic<uint64_t> g_wide_asked{ 0 };
void ApplyWide()
{
    uint32_t w = 0, h = 0;
    regpu::GetConfig().RenderSize(w, h);
    g_wide.store(h && w * 900ull > h * 1624ull ? float(w) * 9.0f / (float(h) * 16.0f) : 1.0f, std::memory_order_relaxed);
    const uint64_t asked = g_wide_asked.load(std::memory_order_relaxed);
    regpu::SetGameWidescreen(asked && GetTickCount64() - asked < 250);
}
// [nascar] ReXGlue's ImGui dialogs (overlay.cpp), after the settings that apply live (upscaling, MSAA, texture
// filtering, resolution), all read every frame here.
void PresentOverlayNascar(void* queue, void* back_buffer)
{
    ApplyUpscalerSetting();
    ApplyMsaaSetting();
    ApplyTextureFiltering();
    ApplyLiveRender();
    ApplyWide();
    OverlayPresent(queue, back_buffer);
}
}  // namespace

ReGpuGraphicsSystem::~ReGpuGraphicsSystem() { Shutdown(); }

X_STATUS ReGpuGraphicsSystem::SetupPresentation(rex::ui::WindowedAppContext*)
{
    // ReGPU creates its device in regpu::Start(), which needs Host filled (SetupGuestGpu).
    presentation_ = true;
    return X_STATUS_SUCCESS;
}

void ReGpuGraphicsSystem::FillHost()
{
    regpu::Host& host = regpu::GetHost();
    host.base = g_memory->virtual_membase();
    host.physicalSection = nullptr;
    host.alloc = Alloc;
    host.createThread = CreateThread;
    host.currentPcr = CurrentPcr;
    host.guestCall = GuestCall;
    host.interruptLockAcquire = InterruptLockAcquire;
    host.interruptLockRelease = InterruptLockRelease;
    host.logThreadStacks = LogThreadStacks;
    host.resolveWriteback = ResolveWriteback;
    host.onSwap = [](uint64_t frame) { g_swapCount.store(frame, std::memory_order_relaxed); };
    host.rewriteShader = WideRewriteShader;   // [wide]
    host.presentOverlay = PresentOverlayNascar; // [nascar] ReXGlue's ImGui dialogs (overlay.cpp), after the upscaling setting
    // Pipelines seen on other PCs: built as soon as their shaders exist (REGPU_NO_SEED_PIPELINES=1: off).
    if (kNascarPipelineSeed[0])
        host.pipelineSeed = [] { return kNascarPipelineSeed; };
    // [nascar] Every shader in the game files (qkl_boot.ast), compiled at the first start behind the boot screen
    // (REGPU_NO_STATIC_SHADERS=1: as before, compiled as the game makes them).
    host.staticShaders = NascarStaticShaders;
    host.staticShadersSaved = NascarStaticShadersSaved;
    host.bootScreen = NascarBootScreen;
    host.bootScreenSized = NascarBootScreenSized;   // [nascarart] (false without the pictures: bootScreen)
    host.bootScreenEnd = NascarBootScreenEnd;       // [nascarart]
}

X_STATUS ReGpuGraphicsSystem::SetupGuestGpu(rex::runtime::FunctionDispatcher* dispatcher,
                                            rex::system::KernelState* kernel_state)
{
    g_dispatcher = dispatcher;
    g_memory = dispatcher->memory();
    g_kernel = kernel_state;
    FillHost();

    for (const char* name : { "vsync", "anisotropic_override", "resolution_scale" })
        if (const std::string v = StartingFlag(name); !v.empty())
            rex::cvar::SetFlagByName(name, v);

    regpu::Config& config = regpu::GetConfig();
    // [nascar] As MK9: 60 fps with vsync. vsync=false is the launcher's
    // "unlock FPS" test mode (the game then also runs faster): no cap.
    config.vsync = rex::cvar::GetFlagByName("vsync") != "false";
    config.maxFps = config.vsync ? 60 : 1000;
    // [nascar] 26 Nov: nascar_fps (60-180, the game's unlocked frame rate) raises the cap; vsync still holds it to
    // the screen's refresh.
    if (const int fps = std::atoi(rex::cvar::GetFlagByName("nascar_fps").c_str()); fps > 30 && config.vsync)
        config.maxFps = uint32_t(std::clamp(fps, 60, 240));
    const int scale = std::clamp(std::atoi(rex::cvar::GetFlagByName("resolution_scale").c_str()), 1, 3);
    config.width = 1280 * uint32_t(scale);
    config.height = 720 * uint32_t(scale);
    if (const char* res = std::getenv("GLUE2GPU_RES"))
        std::sscanf(res, "%ux%u", &config.width, &config.height);
    if (const char* up = std::getenv("GLUE2GPU_UPSCALER"))
    {
        const std::string u = up;
        config.upscaler = u == "fsr1" ? regpu::Config::Upscaler::Fsr1 : regpu::Config::Upscaler::Off;
    }
    config.windowTitle = L"NASCAR 09 (ReGPU)";  // [nascar]
    // Present in ReXGlue's window (input, focus, fullscreen stay ReXGlue's).
    if (!std::getenv("GLUE2GPU_OWN_WINDOW"))
        if (auto* runtime = rex::Runtime::instance(); runtime && runtime->display_window())
            config.hostWindow = runtime->display_window()->GetNativeWindowHandle();
    // [nascardeck] [deck1610] the starting output as tall as a window narrower than 16:9 needs (Steam Deck 1280x800)
    g_fit_window = HWND(config.hostWindow);
    if (RECT c{}; g_fit_window && GetClientRect(g_fit_window, &c))
        REXLOG_INFO("glue2gpu: the game window is {}x{}", c.right, c.bottom);
    if (const char* res = std::getenv("GLUE2GPU_RES"); !res || std::string(res) == "1920x1080") // [wide] (1080p is given that way: it fits the window like the others)
        FitToWindow(config.width, config.height);
    if (cacheRoot_.empty())
        if (const std::string root = rex::cvar::GetFlagByName("cache_root"); !root.empty())
            cacheRoot_ = root;
    // Not beside nascar09.exe: the build folder is replaced with every update. <user_data_root>\cache.
    if (cacheRoot_.empty())
        if (const std::string user = rex::cvar::GetFlagByName("user_data_root"); !user.empty())
            cacheRoot_ = std::filesystem::path(user) / "cache";
    if (!cacheRoot_.empty())
        config.userDir = cacheRoot_ / "regpu";
    {
        const std::string aniso = rex::cvar::GetFlagByName("anisotropic_override");
        const int level = aniso.empty() ? -1 : std::atoi(aniso.c_str());
        regpu::SetAnisotropy(level <= 0 ? level : 1 << (level - 1));
    }
    // Anti-aliasing (see MsaaSetting; also read every frame, ApplyMsaaSetting). [nascar] The upscaling setting is taken
    // first, so a start with DLSS / FSR already chosen begins at 1x instead of rebuilding every pipeline at frame 1.
    ApplyUpscalerSetting();
    config.msaa = TemporalUpscalerOn() ? 1u : MsaaSetting();

    g_memory->AddVirtualMappedRange(kRegisterBase, 0xFFFF0000, 0x0000FFFF, this,
                                    reinterpret_cast<rex::runtime::MMIOReadCallback>(ReadRegisterThunk),
                                    reinterpret_cast<rex::runtime::MMIOWriteCallback>(WriteRegisterThunk));

    // ReGPU switches Glue2GPU turns on for ReXGlue ports (each can be set to 0 in the environment).
    // Console behaviour: resolves into the image's own base, gamma-encoded fetches and resolves of
    // k_8_8_8_8_GAMMA, vertex fetches not bounded by the fetch constant's size, filtering from the
    // fetch constant, fences written when the command processor reaches them.
    SetSwitchDefault("REGPU_RESOLVE_IMAGE_BASE", true);
    SetSwitchDefault("REGPU_TEXTURE_GAMMA", true);
    SetSwitchDefault("REGPU_RESOLVE_GAMMA", false);
    SetSwitchDefault("REGPU_NO_FETCH_BOUNDS", false);
    SetSwitchDefault("REGPU_ANISO_FROM_FETCH", false);
    SetSwitchDefault("REGPU_EARLY_FENCES", true);
    // [nascarstream] GLUE2GPU_DRAW_PIECES=1 (opt-in, for testing ReGPU's streamed draw pieces; BF:BC's [pieces] /
    // [workers6]): ReGPU's parallel draw pieces instead of the draw thread, REGPU_DRAW_WORKERS = half the hardware
    // threads (3..8) unless set. The pieces stream unless REGPU_NO_STREAM=1 (live). Off under Wine / Proton (the Deck
    // keeps the draw thread) and below 8 hardware threads. Not set: the draw thread, exactly as before.
    // [nascarpieceson] 4 Dec: on by default (owner: "fps adimlarina devam et"), after the tile-pass fix
    // ([nascarpiecetile]): +15-30 % fps where the draw translation was the limit. GLUE2GPU_DRAW_PIECES=0: the draw
    // thread, as before.
    const char* piecesEnv = std::getenv("GLUE2GPU_DRAW_PIECES");
    const bool piecesWanted = !piecesEnv || std::strcmp(piecesEnv, "0") != 0;
    const uint32_t hwThreads = std::thread::hardware_concurrency();
    const bool drawPieces = piecesWanted && !UnderWine() && hwThreads >= 8;
    if (piecesWanted && !drawPieces)
        REXLOG_INFO("glue2gpu: GLUE2GPU_DRAW_PIECES ignored ({}): the draw thread as before", UnderWine() ? "Wine / Proton" : "fewer than 8 hardware threads");
    if (drawPieces)
    {
        if (!std::getenv("REGPU_DRAW_WORKERS"))
            _putenv_s("REGPU_DRAW_WORKERS", std::to_string(std::clamp(hwThreads / 2, 3u, 8u)).c_str());
        REXLOG_INFO("glue2gpu: draw pieces on (REGPU_DRAW_WORKERS {}, no draw thread; streamed unless REGPU_NO_STREAM=1)",
                    std::getenv("REGPU_DRAW_WORKERS"));
    }
    // Performance: draws translated on a thread of their own; one sample per 2D fetch.
    if (!drawPieces && !std::getenv("GLUE2GPU_NO_DRAW_THREAD") && !std::getenv("REGPU_DRAW_THREAD"))
        _putenv_s("REGPU_DRAW_THREAD", "1");
    if (!std::getenv("GLUE2GPU_NO_LEAN_FETCH") && !std::getenv("REGPU_LEAN_FETCH"))
        _putenv_s("REGPU_LEAN_FETCH", "1");
    // Shaders and pipelines build in the background; a draw whose pipeline isn't ready yet is
    // skipped until the game has settled, then waited for (no lost one-time draws).
    SetSwitchDefault("REGPU_ASYNC_SHADERS", false);
    SetSwitchDefault("REGPU_ASYNC_PIPELINES", false);
    if (!std::getenv("GLUE2GPU_SETTLED_SKIP"))
        SetSwitchDefault("REGPU_NO_SETTLED_SKIP", false);
    SetSwitchDefault("REGPU_NO_TILE_MERGE", false);
    if (UnderWine())
        REXLOG_INFO("glue2gpu: under Wine / Proton: anti-aliasing off, a missing pipeline is not waited for, the seed is "
                    "built on the boot screen (ReGPU [decknowait] [deckseed])");
    // [nascardeck] [deckperf] Under Wine / Proton (the Steam Deck) or with REGPU_PERF: every 5 s the busiest threads in
    // the log ("perf: busy threads"), to see which one holds the frame rate back (stack_dump.cpp LogBusyThreads).
    if (UnderWine() || std::getenv("REGPU_PERF"))
        std::thread([] {
            LogBusyThreads(1.0); // (the first call only takes the starting times)
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                LogBusyThreads(5.0);
            }
        }).detach();

    REXLOG_INFO("glue2gpu: ReGPU {}x{}, vsync {}, cache {}", config.width, config.height, config.vsync,
                config.userDir.string());
    regpu::Start();
    started_ = true;
    g_running = true;
    std::thread(RefreshRateLoop).detach();
    return X_STATUS_SUCCESS;
}

uint32_t ReGpuGraphicsSystem::ReadRegisterThunk(void*, ReGpuGraphicsSystem*, uint32_t addr)
{
    return regpu::driver::ReadRegister((addr & 0xFFFF) >> 2);
}

void ReGpuGraphicsSystem::WriteRegisterThunk(void*, ReGpuGraphicsSystem*, uint32_t addr, uint32_t value)
{
    regpu::driver::WriteRegister((addr & 0xFFFF) >> 2, value);
}

void ReGpuGraphicsSystem::SetInterruptCallback(uint32_t callback, uint32_t user_data)
{
    regpu::driver::SetInterruptCallback(callback, user_data);
}

void ReGpuGraphicsSystem::InitializeRingBuffer(uint32_t ptr, uint32_t size_log2)
{
    regpu::driver::InitializeRingBuffer(ptr, size_log2);
}

void ReGpuGraphicsSystem::EnableReadPointerWriteBack(uint32_t ptr, uint32_t block_size_log2)
{
    regpu::driver::EnableReadPointerWriteBack(ptr, block_size_log2);
}

void ReGpuGraphicsSystem::InitializeShaderStorage(const std::filesystem::path& cache_root, uint32_t, bool)
{
    cacheRoot_ = cache_root;
}

void ReGpuGraphicsSystem::Shutdown()
{
    if (!started_)
        return;
    started_ = false;
    g_running = false;
    regpu::SaveCaches();
}
}  // namespace glue2gpu

// [wide] for a hook in the game's camera (port-kit/game/examples/wc2010_wide.cpp): how much wider than 16:9 the picture is
extern "C" __declspec(dllexport) float nobk_regpu_game_wide()
{
    glue2gpu::g_wide_asked.store(GetTickCount64(), std::memory_order_relaxed);
    return glue2gpu::g_wide.load(std::memory_order_relaxed);
}
