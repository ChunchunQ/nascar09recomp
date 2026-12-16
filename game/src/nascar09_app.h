#pragma once
// NASCAR 09 PC app. Kept close to the FIFA 09 app (fifa09_app.h) so the same
// launcher flags work: --graphics_api, F2 display info, FPS counter.

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <memory>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>  // [nascardeck] quit watchdog

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>  // [pitbox] fonts\ beside the exe
#include <rex/input/input_system.h>  // [nascar] the setup screen reads the pad
#include <rex/perf/counter.h>
#include <rex/rex_app.h>
#include <rex/runtime.h>
#include <rex/system/gpu_plugin.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/presenter.h>
#include <rex/ui/windowed_app_context.h>  // [nascar] QuitFromUIThread (setup screen QUIT)

#include <rex/ui/imgui_drawer.h>  // [nascar] ReGPU overlay (OnCreateImmediateDrawer)
#include <rex/logging.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "crash_handler.h"
#include "nascar_hooks.h"
#include "nascar_laptime.h"   // [nascar] 26 Nov: lap timing for the race report (config/nascar_laptime.toml)
#include "online/nobk_setup.h"  // [nascar] no launcher: paths, settings, NOBK.Online sign-in (from MK9)

// [nascardeck] [quitwd] (from mk9-pc) Quitting from the F1 panel froze MK9 on the Steam Deck (owner, 30 Nov: the game
// had to be closed from Steam): if the shutdown is not over 4 s after it began, the process ends at once (settings
// and the sign-in are saved as they change, nothing is lost).
inline void StartQuitWatchdog() {
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(4));
    REXLOG_WARN("[nascar] shutdown still running after 4 s: ending the process");
    std::_Exit(0);
  }).detach();
}

struct ImFont;
struct ImFontAtlas;
// [nascar] SDK (xam_ui.cpp): the F1 panel's fonts; exported by rexruntime, no public header.
namespace rex::kernel::xam { void OnlineSocialSetFonts(ImFont* body, ImFont* title); }

REXCVAR_DEFINE_STRING(graphics_api, "any", "GPU",
                      "Graphics backend for the GPU plugin: any, d3d12, vulkan")
    .allowed({"any", "d3d12", "vulkan"});

// F2: window size, size of the image the game presents, scale cvars.
class DisplayInfoDialog : public rex::ui::ImGuiDialog {
 public:
  DisplayInfoDialog(rex::ui::ImGuiDrawer* drawer, rex::ui::Presenter* presenter)
      : ImGuiDialog(drawer), presenter_(presenter) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    auto now = std::chrono::steady_clock::now();
    if (presenter_ && now >= next_capture_) {
      next_capture_ = now + std::chrono::seconds(1);
      rex::ui::RawImage image;
      if (presenter_->CaptureGuestOutput(image)) {
        out_w_ = image.width;
        out_h_ = image.height;
      } else {
        out_w_ = out_h_ = 0;
      }
    }
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 300, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(290, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.5f);
    if (ImGui::Begin("Display##nascar09", nullptr, ImGuiWindowFlags_NoCollapse)) {
      ImGui::Text("Window:      %.0f x %.0f", io.DisplaySize.x, io.DisplaySize.y);
      if (out_w_ && out_h_) {
        ImGui::Text("Game output: %u x %u", out_w_, out_h_);
      } else {
        ImGui::TextUnformatted("Game output: (no image)");
      }
      ImGui::Separator();
      ImGui::Text("resolution_scale: %s", Flag("resolution_scale").c_str());
      ImGui::Text("graphics_api:     %s", Flag("graphics_api").c_str());
    }
    ImGui::End();
  }

 private:
  static std::string Flag(const char* name) {
    std::string v = rex::cvar::GetFlagByName(name);
    return v.empty() ? "?" : v;
  }

  rex::ui::Presenter* presenter_;
  std::chrono::steady_clock::time_point next_capture_{};
  uint32_t out_w_ = 0, out_h_ = 0;
};

class Nascar09App : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<Nascar09App>(new Nascar09App(ctx, "nascar09", PPCImageConfig));
  }

  // [nascar] No launcher: <root>\Game, <root>\userdata, nascar09.toml and run.log (src/online/nobk_setup.cpp).
  // Test / dev starts (--game_data_root / --online_enabled=true on the command line, or
  // --nascar_skip_setup=true) keep the SDK's paths and skip the setup and sign-in.
  // [f1v2] CrashHandler (crash.txt + message box) first, from here (the earliest hook): nascar::ConfigurePaths then
  // installs the minidump reports (crash\nascar09_<time>.dmp / .txt), which run first and chain to it.
  void OnConfigurePaths(rex::PathConfig& paths) override {
    nascar09::CrashHandler::Install();
    nascar::ConfigurePaths(paths);
  }

  void OnPreSetup(rex::RuntimeConfig& config) override {
    // [nascar] Player start (no --gpu_plugin, i.e. not run.ps1 / online-test.ps1): ReGPU (owner, 25 Nov: the
    // renderer of every port; also the Steam Deck path through Proton), D3D12. ReGPU draws NASCAR's tiled 3D
    // since 25 Nov 15:50. Xenos-only flags below are kept for `--gpu_plugin=xenos` starts and ignored by ReGPU.
    // Env NASCAR_RENDERER=xenos = the old reference renderer.
    if (config.gpu_plugin.empty()) {
      const char* r = std::getenv("NASCAR_RENDERER");
      config.gpu_plugin = (r && std::string(r) == "xenos") ? "xenos" : "regpu";
      if (REXCVAR_GET(graphics_api) == "any") rex::cvar::SetFlagByName("graphics_api", "d3d12");
      rex::cvar::SetFlagByName("readback_resolve", "fast");
      rex::cvar::SetFlagByName("resolution_scale", "1");
      rex::cvar::SetFlagByName("present_effect", "bilinear");
      rex::cvar::SetFlagByName("anisotropic_override", "5");
      rex::cvar::SetFlagByName("edram_ownership_no_wrap", "true");
      rex::cvar::SetFlagByName("vsync", "true");
      rex::cvar::SetFlagByName("video_mode_refresh_rate", "60");
    }
    std::string api = REXCVAR_GET(graphics_api);
    if (api != "any" && !config.gpu_plugin.empty())
      config.graphics = rex::system::LoadGpuPlugin(config.gpu_plugin, api);
    // [pitbox] F1 panel look: NASCAR 09's own menus (SDK xam_ui.cpp, PanelTheme "pitbox")
    rex::cvar::SetFlagByName("online_panel_theme", "pitbox");
    // [nascar] the saved NOBK.Online sign-in, the pre-game window when needed, 60 Hz (nobk_setup.cpp)
    nascar::ApplyStartSettings(config);
  }

  // [nascar] F1 panel + setup screen fonts: Bahnschrift (Segoe UI / Arial) body, Barlow Condensed titles (fonts\).
  void OnConfigureFonts(ImFontAtlas* atlas) override {
    ImFont* body = nullptr;
    ImFont* title = nullptr;
    nascar::LoadUiFonts(atlas, &body, &title);
    nascar::SetSetupFonts(body, title);
    // [pitbox] the F1 panel in Fira Sans (fonts\, SIL OFL 1.1): Bold body, ExtraBold Italic titles / tabs /
    // wordmark. A missing file keeps the setup screen's font for that part.
    ImFont* panel_body = LoadPanelFont(atlas, "FiraSans-Bold.ttf");
    ImFont* panel_title = LoadPanelFont(atlas, "FiraSans-ExtraBoldItalic.ttf");
    rex::kernel::xam::OnlineSocialSetFonts(panel_body ? panel_body : body, panel_title ? panel_title : title);
    REXLOG_INFO("F1 panel fonts: body {}, title {}", panel_body ? "Fira Sans Bold" : "setup",
                panel_title ? "Fira Sans ExtraBold Italic" : "setup");
  }

  static ImFont* LoadPanelFont(ImFontAtlas* atlas, const char* file) {
    static const ImWchar ranges[] = {0x0020, 0x017F, 0};  // Latin, Latin-1, Latin Extended-A (Turkish names)
    // [rules29] [resources] resources\fonts (package layout, F1_SYSTEM.md 11, as mk9-pc); fonts\ beside the exe for
    // older folders and the development output
    const std::filesystem::path exe_dir = rex::filesystem::GetExecutableFolder();
    std::error_code ec;
    std::filesystem::path path = exe_dir / "resources" / "fonts" / file;
    if (!std::filesystem::exists(path, ec)) path = exe_dir / "fonts" / file;
    if (!std::filesystem::exists(path, ec)) return nullptr;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    const auto u8 = path.u8string();  // ImGui opens UTF-8 paths (wide on Windows)
    return atlas->AddFontFromFileTTF(reinterpret_cast<const char*>(u8.c_str()), 48.0f, &cfg, ranges);
  }

  // [nascar] the game files picked on the pre-game screen, when none were found
  std::optional<rex::PathConfig> OnFinalizePaths(const rex::PathConfig& defaults,
                                                 std::function<void(rex::PathConfig)> resume) override {
    (void)resume;
    return nascar::FinalizePaths(defaults);
  }

  void OnPostSetup() override {
    if (window())
      window()->SetTitle("NASCAR 09");  // [nascar]
    SetGuestFrameStats([]() {
      rex::ui::FrameStats stats;
      auto ft_us = rex::perf::GetSnapshotCounter(rex::perf::CounterId::kFrameTimeUs);
      if (ft_us > 0) {
        stats.frame_time_ms = ft_us / 1000.0;
        stats.fps = 1000.0 / stats.frame_time_ms;
        stats.frame_count = 1;
      }
      return stats;
    });
  }

  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
    // [nascar] the setup / sign-in screen when needed (no pre-game window) and the F1 panel's SETTINGS tab
    nascar::CreateSetupUi(
        drawer,
        [this]() -> rex::input::InputSystem* {
          return runtime() ? static_cast<rex::input::InputSystem*>(runtime()->input_system()) : nullptr;
        },
        [this] { app_context().QuitFromUIThread(); });
    rex::ui::RegisterBind("bind_display_info", "F2", "Toggle display info", [this, drawer] {
      if (display_info_) {
        display_info_.reset();
        return;
      }
      rex::ui::Presenter* presenter = nullptr;
      if (runtime() && runtime()->graphics_system())
        presenter = runtime()->graphics_system()->presenter();
      display_info_ = std::make_unique<DisplayInfoDialog>(drawer, presenter);
    });
  }

  void OnShutdown() override {
    rex::ui::UnregisterBind("bind_display_info");
    display_info_.reset();
#if defined(_WIN32)
    overlay_drawer_ = nullptr;
#endif
    StartQuitWatchdog();  // [nascardeck] [quitwd]
  }

#if defined(_WIN32)
  // [nascar] (from MK9) ReGPU (rexgpu-regpu.dll) has no ReXGlue presenter: its own drawer records the ImGui
  // overlays (F1 panel, setup screen, toasts) on the UI thread and ReGPU's Present draws the latest one.
  std::unique_ptr<rex::ui::ImmediateDrawer> OnCreateImmediateDrawer() override {
    HMODULE regpu = GetModuleHandleW(L"rexgpu-regpu.dll");
    if (!regpu)
      return nullptr;
    using CreateFn = rex::ui::ImmediateDrawer* (*)();
    using SetCallbackFn = void (*)(bool (*)(void*, uint32_t, uint32_t), void*);
    auto create = reinterpret_cast<CreateFn>(GetProcAddress(regpu, "nascar_regpu_create_overlay_drawer"));
    auto set_callback =
        reinterpret_cast<SetCallbackFn>(GetProcAddress(regpu, "nascar_regpu_set_overlay_callback"));
    overlay_capture_ = reinterpret_cast<CaptureFn>(GetProcAddress(regpu, "nascar_regpu_overlay_capture"));
    if (!create || !set_callback || !overlay_capture_) {
      REXLOG_WARN("ReGPU overlay exports missing: no F1 panel");
      return nullptr;
    }
    std::unique_ptr<rex::ui::ImmediateDrawer> drawer(create());
    overlay_drawer_ = drawer.get();
    set_callback(&Nascar09App::OverlayAtPresent, this);
    REXLOG_INFO("ReGPU overlay: ImGui dialogs drawn at Present");
    return drawer;
  }
#endif

 private:
#if defined(_WIN32)
  using CaptureFn = void (*)(rex::ui::ImmediateDrawer*, uint32_t, uint32_t,
                             void (*)(void*, rex::ui::UIDrawContext&), void*);

  // ReGPU's Present thread: says whether anything is to be drawn and records the next frame on the UI thread.
  static bool OverlayAtPresent(void* user, uint32_t w, uint32_t h) {
    nascar::NotePresent();  // the Show FPS corner counts presented frames
    auto* app = static_cast<Nascar09App*>(user);
    if (!app->overlay_drawer_ || !app->imgui_drawer() || !app->imgui_drawer()->HasDialogs())
      return false;
    if (!app->overlay_capture_pending_.exchange(true)) {
      app->app_context().CallInUIThread([app, w, h] {
        if (app->overlay_drawer_ && app->imgui_drawer())
          app->overlay_capture_(app->overlay_drawer_, w, h,
                                [](void* u, rex::ui::UIDrawContext& ctx) {
                                  static_cast<Nascar09App*>(u)->imgui_drawer()->Draw(ctx);
                                },
                                app);
        app->overlay_capture_pending_.store(false);
      });
    }
    return true;
  }

  rex::ui::ImmediateDrawer* overlay_drawer_ = nullptr;  // owned by ReXApp
  CaptureFn overlay_capture_ = nullptr;
  std::atomic<bool> overlay_capture_pending_{false};
#endif
  std::unique_ptr<DisplayInfoDialog> display_info_;
};
