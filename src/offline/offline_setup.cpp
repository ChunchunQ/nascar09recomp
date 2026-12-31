// NASCAR 09 PC port: see offline_setup.h.
#include "offline_setup.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

#include <SDL3/SDL.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/rex_app.h>
#include <rex/system/gpu_plugin.h>

#include "../boot/nascar_assets.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// The settings the hooks (src/nascar_hooks.h) and the ReGPU glue (regpu/src) read. Change them in nascar09.toml.
// The game's own graphics switches (nascar_gfx_*) are in src/nascar_gfx.h.
REXCVAR_DEFINE_STRING(nascar_game_path, "", "NASCAR 09", "The game files: a folder with default.xex (empty: <exe folder>\\Game)");
REXCVAR_DEFINE_STRING(nascar_wide, "full", "NASCAR 09", "Screens wider than 16:9: full (the whole screen, a wider view) or 16:9 (between black bars)");
REXCVAR_DEFINE_STRING(nascar_render, "auto", "NASCAR 09", "Render resolution: auto (from the screen), 720p, 1080p, 1440p or 4k");
REXCVAR_DEFINE_INT32(nascar_fps, 30, "NASCAR 09", "Frame rate: 30 (as the console), 60, 120, 144, 165, 180 or 240. Race speed stays the same");
REXCVAR_DEFINE_INT32(nascar_msaa, 1, "NASCAR 09", "Anti-aliasing (MSAA) samples per pixel: 1 (off), 2, 4 or 8");
REXCVAR_DEFINE_STRING(nascar_upscaler, "off", "NASCAR 09",
                      "Upscaling: off, dlaa, dlss_quality, dlss_balanced, dlss_performance (NVIDIA), fsr_native, fsr_quality, fsr_balanced, fsr_performance (AMD)");
REXCVAR_DEFINE_STRING(nascar_framegen, "off", "NASCAR 09", "Frame generation (needs the DLSS / FSR runtimes beside the exe): off, or a value of regpu/src/regpu_graphics_system.cpp");
REXCVAR_DEFINE_STRING(nascar_neural, "off", "NASCAR 09",
                      "DLSS 5 neural rendering: off, on or full (nvngx_dlssnr.dll beside the exe, NVIDIA RTX)");
REXCVAR_DEFINE_STRING(nascar_button_icons, "auto", "NASCAR 09", "Button pictures: auto (follows the controller), xbox or ps");
REXCVAR_DEFINE_BOOL(nascar_skip_intros, true, "NASCAR 09", "Skip the intro movies");

#if __has_include(<rex/input/sdl/dualsense.h>)
std::atomic<bool> g_nascar_ds_triggers{true};   // src/nascar_dualsense.h
#endif

namespace nascar {
namespace {
std::filesystem::path g_root;
std::atomic<uint32_t> g_presents{0};

std::string Utf8(const std::filesystem::path& p) {
  const auto u8 = p.u8string();
  return std::string(u8.begin(), u8.end());
}

bool HasGame(const std::filesystem::path& p) {
  std::error_code ec;
  return !p.empty() && std::filesystem::is_regular_file(p / "default.xex", ec);
}

// Is `key` set at the start of a line of nascar09.toml?
bool InToml(const std::string& key) {
  std::ifstream in(g_root / "nascar09.toml");
  for (std::string line; std::getline(in, line);)
    if (line.compare(0, key.size(), key) == 0 && line.find_first_not_of(" \t", key.size()) == line.find('=')) return true;
  return false;
}

std::string RenderChoice() {
  const std::string r = REXCVAR_GET(nascar_render);
  if (r == "720p" || r == "1080p" || r == "1440p" || r == "4k") return r;
#if defined(_WIN32)
  const int h = GetSystemMetrics(SM_CYSCREEN);
  return h <= 900 ? "720p" : h <= 1200 ? "1080p" : h <= 1600 ? "1440p" : "4k";
#else
  return "1080p";
#endif
}

bool PlayStationPadConnected() {
  int count = 0;
  bool ps = false;
  if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
    for (int i = 0; i < count && !ps; ++i) {
      const SDL_GamepadType t = SDL_GetGamepadTypeForID(ids[i]);
      ps = t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5;
    }
    SDL_free(ids);
  }
  return ps;
}

// What regpu/src/nascar_button_icons.cpp draws
void UpdateButtonIcons() {
#if defined(_WIN32)
  static std::string last;
  const std::string mode = REXCVAR_GET(nascar_button_icons);
  const std::string icons = mode == "ps" || (mode == "auto" && PlayStationPadConnected()) ? "ps" : "xbox";
  if (icons == last) return;
  last = icons;
  SetEnvironmentVariableA("MK9_BUTTON_ICONS", icons.c_str());
#endif
}
}  // namespace

void ConfigurePaths(rex::PathConfig& paths) {
#if defined(_WIN32)
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // the screen's real size
#endif
  g_root = rex::filesystem::GetExecutableFolder();
  if (paths.game_data_root.empty()) {   // --game_data_root on the command line wins
    std::filesystem::path game = std::filesystem::u8path(std::string(REXCVAR_GET(nascar_game_path)));
    if (!HasGame(game)) game = g_root / "Game";
    paths.game_data_root = game;
  }
  if (rex::cvar::Query<std::string>("user_data_root").empty()) paths.user_data_root = g_root / "userdata";
  if (rex::cvar::Query<std::string>("cache_root").empty()) paths.cache_root = paths.user_data_root / "cache";
  // ReGPU reads its cache folder from these cvars
  rex::cvar::SetFlagByName("user_data_root", Utf8(paths.user_data_root));
  rex::cvar::SetFlagByName("cache_root", Utf8(paths.cache_root));
}

void ApplyStartSettings(rex::RuntimeConfig& config) {
#if defined(_WIN32)
  _putenv_s("REGPU_NO_OVERLAY", "1");   // ReGPU's shader compiler panel stays off
  _putenv_s("REGPU_LOG_DIR", Utf8(g_root).c_str());
#endif
  config.gpu_plugin = "regpu";
  rex::cvar::SetFlagByName("gpu_plugin", "regpu");
  rex::cvar::SetFlagByName("gpu_backend", "d3d12");
  // ReGPU's own cvars (resolution_scale, anisotropic_override) exist once its DLL is loaded
  if (!config.graphics) config.graphics = rex::system::LoadGpuPlugin("regpu", "d3d12");
  if (!config.graphics) REXLOG_ERROR("[nascar] rexgpu-regpu.dll didn't load: build it with build_regpu.bat (BUILDING.md)");
  if (!InToml("mnk_mode")) rex::cvar::SetFlagByName("mnk_mode", "true");   // the keyboard plays too (the SDK's keys)
  // The game asks for one picture every two screen refreshes: the refresh rate follows the chosen frame rate, the
  // hooks (Fps_* in src/nascar_hooks.h) keep the race at its own speed.
  const int fps = REXCVAR_GET(nascar_fps);
  rex::cvar::SetFlagByName("vsync", "true");
  rex::cvar::SetFlagByName("video_mode_refresh_rate", std::to_string(fps > 30 ? std::clamp(fps, 60, 240) : 60));
  const std::string render = RenderChoice();
  rex::cvar::SetFlagByName("resolution_scale", render == "720p" ? "1" : render == "4k" ? "3" : "2");
#if defined(_WIN32)
  if (render == "1080p") _putenv_s("GLUE2GPU_RES", "1920x1080");   // not a whole multiple of 720p
#endif
  if (rex::cvar::Query<int32_t>("anisotropic_override") < 0) rex::cvar::SetFlagByName("anisotropic_override", "5");   // 16x
  UpdateButtonIcons();
  REXLOG_INFO("[nascar] rendering at {}, {} fps", render, fps);
}

rex::PathConfig FinalizePaths(const rex::PathConfig& defaults) {
  rex::PathConfig paths = defaults;
  if (!HasGame(paths.game_data_root))
    REXLOG_ERROR("[nascar] no default.xex in {}: put the game's files there (BUILDING.md)", Utf8(paths.game_data_root));
  else
    REXLOG_INFO("[nascar] game files: {}", Utf8(paths.game_data_root));
  rex::cvar::SetFlagByName("nascar_game_path", Utf8(paths.game_data_root));
#if defined(_WIN32)
  // the ReGPU glue's first-start shader search reads the game from here
  SetEnvironmentVariableW(L"NASCAR_GAME_DIR", paths.game_data_root.wstring().c_str());
#endif
  // the boot screen's pictures, cut out of the player's own game files into the cache at the first start
  if (HasGame(paths.game_data_root)) assets::Start(paths.game_data_root, paths.cache_root);
  return paths;
}

void NotePresent() {
  // about every two seconds; the overlay asks from ReGPU's present thread
  if (g_presents.fetch_add(1, std::memory_order_relaxed) % 120 == 119) UpdateButtonIcons();
}

}  // namespace nascar
