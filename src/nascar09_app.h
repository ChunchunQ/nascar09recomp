#pragma once
// NASCAR 09 PC app: ReGPU renderer, crash reports, F2 display info. Paths and settings: src/offline.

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
#include <rex/perf/counter.h>
#include <rex/rex_app.h>
#include <rex/runtime.h>
#include <rex/system/gpu_plugin.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/presenter.h>
#include <rex/ui/windowed_app_context.h>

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
#include "offline/offline_setup.h"  // paths, settings

// [nascardeck] [quitwd] Quitting froze another port on the Steam Deck (the game
// had to be closed from Steam): if the shutdown is not over 4 s after it began, the process ends at once (they
// are saved as they change, nothing is lost).
inline void StartQuitWatchdog() {
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(4));
    REXLOG_WARN("[nascar] shutdown still running after 4 s: ending the process");
    std::_Exit(0);
  }).detach();
}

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
      ImGui::Text("nascar_fps:       %s", Flag("nascar_fps").c_str());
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

  // <folder of nascar09.exe>\Game, \userdata, nascar09.toml and the log (src/offline/offline_setup.cpp).
  void OnConfigurePaths(rex::PathConfig& paths) override {
    nascar09::CrashHandler::Install();   // crash.txt + message box, from the earliest hook
    nascar::ConfigurePaths(paths);
  }

  void OnPreSetup(rex::RuntimeConfig& config) override {
    // [wildcall] with an SDK that has it: a call through a freed object is logged and skipped, not fatal
    if (const char* w = std::getenv("NASCAR_WILDCALL"); !(w && *w == '0'))
      rex::cvar::SetFlagByName("skip_wild_indirect_call", "true");
    nascar::ApplyStartSettings(config);
  }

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
  // overlays (F2 display info) on the UI thread and ReGPU's Present draws the latest one.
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
      REXLOG_WARN("ReGPU overlay exports missing: no F2 display info");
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
    nascar::NotePresent();  // button icons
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
