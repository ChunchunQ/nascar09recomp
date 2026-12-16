/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <atomic>
#include <thread>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <mutex>
#include <chrono>
#include <rex/ui/image_decode.h>
#include <rex/ui/immediate_drawer.h>
#include <ctime>
#include <rex/ui/overlay/achievement_icon_cache.h>
#include "online_social.h"
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/string.h>
#include <rex/system/flags.h>
#include <rex/system/kernel_state.h>

#include <imgui.h>

// [mk9] "Quit game" in the F1 panel (Y / F4, asks once more). Off unless the title turns it on (MK9 does).
REXCVAR_DEFINE_BOOL(online_panel_quit, false, "Kernel",
                    "F1 panel: offer quitting the game (Y on a controller, F4 on the keyboard)");
// [mk9theme] F1 panel look: "" = NOBK.FRIENDS (white / red, every title), "kombat" = NOBK.ONLINE in bronze, gold and
// blood (MK9 sets it), "pitbox" = NOBK.ONLINE in race yellow and red on near-black (NASCAR 09 sets it).
// Fonts: OnlineSocialSetFonts (title / body), else the biggest font in the atlas.
REXCVAR_DEFINE_STRING(online_panel_theme, "", "Kernel", "F1 panel look: empty (default), kombat, pitbox, frontline or broadcast");
// [achtoast] language of the NOBK notifications drawn over the game (achievement card): "tr" = Turkish, else English.
// The title sets it from its own language setting (MK9: mk9_language).
REXCVAR_DEFINE_STRING(online_ui_language, "", "Kernel", "Language of the NOBK notifications: empty (English) or tr");
REXCVAR_DEFINE_BOOL(headless, false, "Kernel",
                    "Don't display any UI, using defaults for prompts as needed");
#include <rex/kernel/xam/private.h>
#include <rex/hook.h>
#include <rex/input/input_system.h>
#include <rex/types.h>
#include <rex/system/xtypes.h>
#include <rex/thread.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>
#if REX_PLATFORM_WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#undef min
#undef max
#endif

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;

// TODO(gibbed): This is all one giant WIP that seems to work better than the
// previous immediate synchronous completion of dialogs.
//
// The deferred execution of dialog handling is done in such a way that there is
// a pre-, peri- (completion), and post- callback steps.
//
// pre();
// result = completion();
// CompleteOverlapped(result);
// post();
//
// There are games that are batshit insane enough to wait for the X_OVERLAPPED
// to be completed (ie not X_ERROR_PENDING) before creating a listener to
// receive a notification, which is why we have distinct pre- and post- steps.
//
// We deliberately delay the XN_SYS_UI = false notification to give games time
// to create a listener (if they're insane enough do this).

extern std::atomic<int> xam_dialogs_shown_;

namespace {

// Holds guest input for as long as a dialog is on screen, so the title does
// not act on the presses driving it - including the one that dismisses it.
class ScopedGuestInputBlock {
 public:
  ScopedGuestInputBlock() {
    auto* runtime = REX_KERNEL_STATE()->emulator();
    input_system_ =
        runtime ? static_cast<rex::input::InputSystem*>(runtime->input_system()) : nullptr;
    if (input_system_) {
      input_system_->AddUIInputBlocker();
    }
  }
  ~ScopedGuestInputBlock() {
    if (input_system_) {
      input_system_->RemoveUIInputBlocker();
    }
  }

  ScopedGuestInputBlock(const ScopedGuestInputBlock&) = delete;
  ScopedGuestInputBlock& operator=(const ScopedGuestInputBlock&) = delete;

 private:
  rex::input::InputSystem* input_system_ = nullptr;
};

}  // namespace

class XamDialog : public rex::ui::ImGuiDialog {
 public:
  void set_close_callback(std::function<void()> close_callback) {
    close_callback_ = close_callback;
  }

 protected:
  XamDialog(rex::ui::ImGuiDrawer* imgui_drawer) : rex::ui::ImGuiDialog(imgui_drawer) {}

  void OnClose() override {
    if (close_callback_) {
      close_callback_();
    }
  }

 private:
  std::function<void()> close_callback_ = nullptr;
};

template <typename T>
X_RESULT xeXamDispatchDialog(T* dialog, std::function<X_RESULT(T*)> close_callback,
                             uint32_t overlapped) {
  auto pre = []() {
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto run = [dialog, close_callback]() -> X_RESULT {
    ScopedGuestInputBlock input_block;
    X_RESULT result;
    dialog->set_close_callback(
        [&dialog, &result, &close_callback]() { result = close_callback(dialog); });
    rex::thread::Fence fence;
    rex::ui::WindowedAppContext* app_context = REX_KERNEL_STATE()->emulator()->app_context();
    if (app_context &&
        app_context->CallInUIThreadSynchronous([&dialog, &fence]() { dialog->Then(&fence); })) {
      ++xam_dialogs_shown_;
      fence.Wait();
      --xam_dialogs_shown_;
    } else {
      delete dialog;
    }
    // dialog should be deleted at this point!
    return result;
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    auto result = run();
    post();
    return result;
  } else {
    REX_KERNEL_STATE()->CompleteOverlappedDeferred(run, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

template <typename T>
X_RESULT xeXamDispatchDialogEx(T* dialog,
                               std::function<X_RESULT(T*, uint32_t&, uint32_t&)> close_callback,
                               uint32_t overlapped) {
  auto pre = []() {
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto run = [dialog, close_callback](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    ScopedGuestInputBlock input_block;
    rex::ui::WindowedAppContext* app_context = REX_KERNEL_STATE()->emulator()->app_context();
    X_RESULT result;
    dialog->set_close_callback([&dialog, &result, &extended_error, &length, &close_callback]() {
      result = close_callback(dialog, extended_error, length);
    });
    rex::thread::Fence fence;
    if (app_context &&
        app_context->CallInUIThreadSynchronous([&dialog, &fence]() { dialog->Then(&fence); })) {
      ++xam_dialogs_shown_;
      fence.Wait();
      --xam_dialogs_shown_;
    } else {
      delete dialog;
    }
    // dialog should be deleted at this point!
    return result;
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    uint32_t extended_error, length;
    auto result = run(extended_error, length);
    post();
    // TODO(gibbed): do something with extended_error/length?
    return result;
  } else {
    REX_KERNEL_STATE()->CompleteOverlappedDeferredEx(run, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

X_RESULT xeXamDispatchHeadless(std::function<X_RESULT()> run_callback, uint32_t overlapped) {
  auto pre = []() {
    REXKRNL_DEBUG("xeXamDispatchHeadless: Broadcasting XN_SYS_UI = true");
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    REXKRNL_DEBUG("xeXamDispatchHeadless: Broadcasting XN_SYS_UI = false");
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    auto result = run_callback();
    post();
    return result;
  } else {
    REX_KERNEL_STATE()->CompleteOverlappedDeferred(run_callback, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

X_RESULT xeXamDispatchHeadlessEx(std::function<X_RESULT(uint32_t&, uint32_t&)> run_callback,
                                 uint32_t overlapped) {
  auto pre = []() {
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    uint32_t extended_error, length;
    auto result = run_callback(extended_error, length);
    post();
    // TODO(gibbed): do something with extended_error/length?
    return result;
  } else {
    REX_KERNEL_STATE()->CompleteOverlappedDeferredEx(run_callback, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

u32 XamIsUIActive_entry() {
  return xeXamIsUIActive();
}

class MessageBoxDialog : public XamDialog {
 public:
  MessageBoxDialog(rex::ui::ImGuiDrawer* imgui_drawer, std::string title, std::string description,
                   std::vector<std::string> buttons, uint32_t default_button)
      : XamDialog(imgui_drawer),
        title_(title),
        description_(description),
        buttons_(std::move(buttons)),
        default_button_(default_button),
        chosen_button_(default_button) {
    if (!title_.size()) {
      title_ = "Message Box";
    }
  }

  uint32_t chosen_button() const { return chosen_button_; }

  void OnDraw(ImGuiIO& io) override {
    bool first_draw = false;
    if (!has_opened_) {
      ImGui::OpenPopup(title_.c_str());
      has_opened_ = true;
      first_draw = true;
    }
    if (ImGui::BeginPopupModal(title_.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      if (description_.size()) {
        ImGui::Text("%s", description_.c_str());
      }
      if (first_draw) {
        ImGui::SetKeyboardFocusHere();
      }
      for (size_t i = 0; i < buttons_.size(); ++i) {
        if (ImGui::Button(buttons_[i].c_str())) {
          chosen_button_ = static_cast<uint32_t>(i);
          ImGui::CloseCurrentPopup();
          Close();
        }
        ImGui::SameLine();
      }
      ImGui::Spacing();
      ImGui::Spacing();
      ImGui::EndPopup();
    } else {
      Close();
    }
  }

 private:
  bool has_opened_ = false;
  std::string title_;
  std::string description_;
  std::vector<std::string> buttons_;
  uint32_t default_button_ = 0;
  uint32_t chosen_button_ = 0;
};

// https://www.se7ensins.com/forums/threads/working-xshowmessageboxui.844116/
u32 XamShowMessageBoxUI_entry(u32 user_index, mapped_wstring title_ptr, mapped_wstring text_ptr,
                              u32 button_count, mapped_u32 button_ptrs, u32 active_button,
                              u32 flags, mapped_u32 result_ptr, mapped_void overlapped) {
  REXKRNL_DEBUG(
      "XamShowMessageBoxUI({:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X})",
      uint32_t(user_index), title_ptr.guest_address(), text_ptr.guest_address(),
      uint32_t(button_count), button_ptrs.guest_address(), uint32_t(active_button), uint32_t(flags),
      result_ptr.guest_address(), overlapped.guest_address());
  std::string title;
  if (title_ptr) {
    title = rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
        REX_KERNEL_MEMORY()->TranslateVirtual(title_ptr.guest_address())));
  } else {
    title = "";  // TODO(gibbed): default title based on flags?
  }
  std::string text_str = text_ptr
                             ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                                   REX_KERNEL_MEMORY()->TranslateVirtual(text_ptr.guest_address())))
                             : "";

  std::vector<std::string> buttons;
  for (uint32_t i = 0; i < button_count; ++i) {
    uint32_t button_ptr = button_ptrs[i];
    auto button = rex::memory::load_and_swap<std::u16string>(
        REX_KERNEL_MEMORY()->TranslateVirtual(button_ptr));
    buttons.push_back(rex::string::to_utf8(button));
  }

  X_RESULT result;
  if (REXCVAR_GET(headless)) {
    // Auto-pick the focused button.
    auto run = [result_ptr, active_button]() -> X_RESULT {
      *result_ptr = static_cast<uint32_t>(active_button);
      return X_ERROR_SUCCESS;
    };
    result = xeXamDispatchHeadless(run, overlapped.guest_address());
  } else {
    // TODO(benvanik): setup icon states.
    switch (flags & 0xF) {
      case 0:
        // config.pszMainIcon = nullptr;
        break;
      case 1:
        // config.pszMainIcon = TD_ERROR_ICON;
        break;
      case 2:
        // config.pszMainIcon = TD_WARNING_ICON;
        break;
      case 3:
        // config.pszMainIcon = TD_INFORMATION_ICON;
        break;
    }
    auto close = [result_ptr](MessageBoxDialog* dialog) -> X_RESULT {
      *result_ptr = dialog->chosen_button();
      return X_ERROR_SUCCESS;
    };
    const Runtime* emulator = REX_KERNEL_STATE()->emulator();
    ui::ImGuiDrawer* imgui_drawer = emulator->imgui_drawer();
    if (imgui_drawer) {
      result = xeXamDispatchDialog<MessageBoxDialog>(
          new MessageBoxDialog(imgui_drawer, title, text_str, buttons, active_button), close,
          overlapped.guest_address());
    } else {
      // Fallback to headless if no drawer available
      auto run = [result_ptr, active_button]() -> X_RESULT {
        *result_ptr = static_cast<uint32_t>(active_button);
        return X_ERROR_SUCCESS;
      };
      result = xeXamDispatchHeadless(run, overlapped.guest_address());
    }
  }
  return result;
}

namespace {
uint16_t OskPadButtons(bool* has_pad);  // [osk] defined with ReadPads below
}  // namespace

class KeyboardInputDialog : public XamDialog {
 public:
  KeyboardInputDialog(rex::ui::ImGuiDrawer* imgui_drawer, std::string title,
                      std::string description, std::string default_text, size_t max_length)
      : XamDialog(imgui_drawer),
        title_(title),
        description_(description),
        default_text_(default_text),
        max_length_(max_length),
        text_buffer_() {
    if (!title_.size()) {
      if (!description_.size()) {
        title_ = "Keyboard Input";
      } else {
        title_ = description_;
        description_ = "";
      }
    }
    text_ = default_text;
    text_buffer_.resize(max_length);
    rex::string::copy_truncating(text_buffer_.data(), default_text_, text_buffer_.size());
  }

  const std::string& text() const { return text_; }
  bool cancelled() const { return cancelled_; }

  // [osk] (2 Dec) The title's keyboard (XamShowKeyboardUI) also works with a controller: an on-screen key grid
  // under the text box (d-pad / left stick move, A types the key, X backspace, Y space, L3 held = shift, the SHIFT
  // key toggles it, Start OK, B cancel). The PC keyboard keeps working as before. Needed on the Steam Deck (no
  // keyboard there, and Steam's own keyboard does not open over the game); every title gets it from the SDK.
  void OnDraw(ImGuiIO& io) override {
    bool first_draw = false;
    if (!has_opened_) {
      ImGui::OpenPopup(title_.c_str());
      has_opened_ = true;
      first_draw = true;
    }
    bool has_pad = false;
    const uint16_t pad = OskPadButtons(&has_pad);
    if (!pad_init_) {  // buttons held when the dialog opened (the A that opened it) are ignored
      pad_init_ = true;
      prev_pad_ = pad;
    }
    const uint16_t down = uint16_t(pad & ~prev_pad_);
    prev_pad_ = pad;
    const auto now = std::chrono::steady_clock::now();
    const uint16_t dirs = pad & 0x000F;  // up, down, left, right: repeat while held
    uint16_t moved = down & 0x000F;
    if (dirs && dirs == repeat_dirs_ && now >= repeat_next_) {
      moved |= dirs;
      repeat_next_ = now + std::chrono::milliseconds(110);
    } else if (dirs != repeat_dirs_) {
      repeat_next_ = now + std::chrono::milliseconds(380);
    }
    repeat_dirs_ = dirs;

    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(title_.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      if (description_.size()) {
        ImGui::TextWrapped("%s", description_.c_str());
      }
      if (first_draw) {
        ImGui::SetKeyboardFocusHere();
      }
      bool done = false, cancel = false;
      if (ImGui::InputText("##body", text_buffer_.data(), text_buffer_.size(),
                           ImGuiInputTextFlags_EnterReturnsTrue)) {
        done = true;
      }
      if (has_pad) {
        static const char* const kRows[2][4] = {
            {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm,._"},
            {"!@#$%&*()?", "QWERTYUIOP", "ASDFGHJKL:", "ZXCVBNM;'/"}};
        const int shift = (shift_ ^ ((pad & 0x0040) != 0)) ? 1 : 0;  // L3 held
        if (moved & 0x0001) row_ = (row_ + 4) % 5;
        if (moved & 0x0002) row_ = (row_ + 1) % 5;
        const int cols = row_ == 4 ? 4 : 10;
        if (col_ >= cols) col_ = cols - 1;
        if (moved & 0x0004) col_ = (col_ + cols - 1) % cols;
        if (moved & 0x0008) col_ = (col_ + 1) % cols;
        size_t len = strnlen(text_buffer_.data(), text_buffer_.size());
        auto type = [&](char c) {
          if (len + 1 < text_buffer_.size() && len < max_length_) {
            text_buffer_[len++] = c;
            text_buffer_[len] = 0;
          }
        };
        auto backspace = [&] {
          if (len) text_buffer_[--len] = 0;
        };
        ImGui::Spacing();
        const float key = ImGui::GetFrameHeight() * 1.5f;
        for (int r = 0; r < 4; ++r) {
          for (int c = 0; c < 10; ++c) {
            const char ch = kRows[shift][r][c];
            const bool sel = row_ == r && col_ == c;
            if (c) ImGui::SameLine();
            char label[16];
            std::snprintf(label, sizeof(label), "%c##k%d%d", ch, r, c);
            if (sel) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            if (ImGui::Button(label, ImVec2(key, key))) type(ch);
            if (sel) ImGui::PopStyleColor();
            if (sel && (down & 0x1000)) type(ch);  // A
          }
        }
        static const char* const kSpecial[4] = {"SHIFT", "SPACE", "DEL", "DONE"};
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float wide = (key * 10 + spacing * 9 - spacing * 3) / 4;
        for (int c = 0; c < 4; ++c) {
          const bool sel = row_ == 4 && col_ == c;
          if (c) ImGui::SameLine();
          if (sel) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
          const bool click = ImGui::Button(kSpecial[c], ImVec2(wide, key));
          if (sel) ImGui::PopStyleColor();
          if (click || (sel && (down & 0x1000))) {
            if (c == 0) shift_ = !shift_;
            else if (c == 1) type(' ');
            else if (c == 2) backspace();
            else done = true;
          }
        }
        if (down & 0x4000) backspace();    // X
        if (down & 0x8000) type(' ');      // Y
        if (down & 0x0010) done = true;    // Start
        if (down & 0x2000) cancel = true;  // B
        ImGui::TextDisabled("A type   X delete   Y space   L3 shift   START done   B cancel");
      }
      if (ImGui::Button("OK")) done = true;
      ImGui::SameLine();
      if (ImGui::Button("Cancel")) cancel = true;
      if (done) {
        text_ = std::string(text_buffer_.data(), strnlen(text_buffer_.data(), text_buffer_.size()));
        cancelled_ = false;
        ImGui::CloseCurrentPopup();
        Close();
      } else if (cancel) {
        text_ = "";
        cancelled_ = true;
        ImGui::CloseCurrentPopup();
        Close();
      }
      ImGui::Spacing();
      ImGui::EndPopup();
    } else {
      Close();
    }
  }

 private:
  bool has_opened_ = false;
  // [osk]
  bool pad_init_ = false, shift_ = false;
  uint16_t prev_pad_ = 0, repeat_dirs_ = 0;
  std::chrono::steady_clock::time_point repeat_next_{};
  int row_ = 1, col_ = 0;
  std::string title_;
  std::string description_;
  std::string default_text_;
  size_t max_length_ = 0;
  std::vector<char> text_buffer_;
  std::string text_ = "";
  bool cancelled_ = true;
};

// https://www.se7ensins.com/forums/threads/release-how-to-use-xshowkeyboardui-release.906568/
u32 XamShowKeyboardUI_entry(u32 user_index, u32 flags, mapped_wstring default_text,
                            mapped_wstring title, mapped_wstring description, mapped_wstring buffer,
                            u32 buffer_length, mapped_void overlapped) {
  REXKRNL_DEBUG("XamShowKeyboardUI({:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X})",
                uint32_t(user_index), uint32_t(flags), default_text.guest_address(),
                title.guest_address(), description.guest_address(), buffer.guest_address(),
                uint32_t(buffer_length), overlapped.guest_address());
  if (!buffer) {
    return X_ERROR_INVALID_PARAMETER;
  }

  assert_true(overlapped.guest_address() != 0);

  auto buffer_size = static_cast<size_t>(buffer_length) * 2;

  X_RESULT result;
  if (REXCVAR_GET(headless)) {
    auto run = [default_text, buffer, buffer_length, buffer_size]() -> X_RESULT {
      // Redirect default_text back into the buffer.
      if (!default_text) {
        std::memset(buffer, 0, buffer_size);
      } else {
        rex::string::copy_and_swap_truncating(buffer, default_text.value(), buffer_length);
      }
      return X_ERROR_SUCCESS;
    };
    result = xeXamDispatchHeadless(run, overlapped.guest_address());
  } else {
    auto close = [buffer, buffer_length](KeyboardInputDialog* dialog, uint32_t& extended_error,
                                         uint32_t& length) -> X_RESULT {
      if (dialog->cancelled()) {
        extended_error = X_ERROR_CANCELLED;
        length = 0;
        return X_ERROR_SUCCESS;
      } else {
        // Zero the output buffer.
        auto text = rex::string::to_utf16(dialog->text());
        rex::string::copy_and_swap_truncating(buffer, text, buffer_length);
        extended_error = X_ERROR_SUCCESS;
        length = 0;
        return X_ERROR_SUCCESS;
      }
    };
    const Runtime* emulator = REX_KERNEL_STATE()->emulator();
    ui::ImGuiDrawer* imgui_drawer = emulator->imgui_drawer();

    // Read and convert title/description/default_text from guest memory as utf16 to utf8 strings
    std::string title_str = title
                                ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                                      REX_KERNEL_MEMORY()->TranslateVirtual(title.guest_address())))
                                : "";
    std::string desc_str =
        description ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                          REX_KERNEL_MEMORY()->TranslateVirtual(description.guest_address())))
                    : "";
    std::string def_text_str =
        default_text ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                           REX_KERNEL_MEMORY()->TranslateVirtual(default_text.guest_address())))
                     : "";

    if (imgui_drawer) {
      uint32_t buffer_length_safe = buffer_length + 1;  // +1 for null terminator, just in case
      result = xeXamDispatchDialogEx<KeyboardInputDialog>(
          new KeyboardInputDialog(imgui_drawer, title_str, desc_str, def_text_str,
                                  buffer_length_safe),
          close, overlapped.guest_address());
    } else {
      // Fallback to headless
      auto run = [default_text, buffer, buffer_length, buffer_size]() -> X_RESULT {
        if (!default_text) {
          std::memset(buffer, 0, buffer_size);
        } else {
          rex::string::copy_and_swap_truncating(buffer, default_text.value(), buffer_length);
        }
        return X_ERROR_SUCCESS;
      };
      result = xeXamDispatchHeadless(run, overlapped.guest_address());
    }
  }
  return result;
}

u32 XamShowDeviceSelectorUI_entry(u32 user_index, u32 content_type, u32 content_flags,
                                  u64 total_requested, mapped_u32 device_id_ptr,
                                  mapped_void overlapped) {
  REXKRNL_DEBUG("XamShowDeviceSelectorUI({:08X}, {:08X}, {:08X}, {:016X}, {:08X}, {:08X})",
                uint32_t(user_index), uint32_t(content_type), uint32_t(content_flags),
                uint64_t(total_requested), device_id_ptr.guest_address(),
                overlapped.guest_address());
  // Only XN_SYS_UI = false, never true (as XamShowSigninUI does): nothing is shown, but games wait
  // for the "UI closed" notification before they go on (SvR 2009 sits on its save screen without
  // it). The "UI opened" half made SvR 2009 treat its Road to WrestleMania autosave as the Guide
  // opening: it paused at the next match's bell and ignored every controller.
  REXKRNL_INFO("XamShowDeviceSelectorUI: storage device picked (UI-closed notification only)");
  auto run = [device_id_ptr]() -> X_RESULT {
    // NOTE: 0x00000001 is our dummy device ID from xam_content.cc
    *device_id_ptr = 0x00000001;
    return X_ERROR_SUCCESS;
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);  // XN_SYS_UI = false
  };
  if (!overlapped) {
    const X_RESULT result = run();
    post();
    return result;
  }
  REX_KERNEL_STATE()->CompleteOverlappedDeferred(run, overlapped.guest_address(), [] {}, post);
  return X_ERROR_IO_PENDING;
}

void XamShowDirtyDiscErrorUI_entry(u32 user_index) {
  REXKRNL_ERROR("XamShowDirtyDiscErrorUI called! user_index={}", uint32_t(user_index));
  REXKRNL_ERROR("This indicates a disc/file read error - check that all game files exist");

  const Runtime* emulator = REX_KERNEL_STATE()->emulator();
  ui::ImGuiDrawer* imgui_drawer = emulator->imgui_drawer();
  if (imgui_drawer) {
    xeXamDispatchDialog<MessageBoxDialog>(
        new MessageBoxDialog(imgui_drawer, "Disc Read Error",
                             "There's been an issue reading content from the game disc.\nThis is "
                             "likely caused by bad or unimplemented file IO calls.",
                             {"OK"}, 0),
        [](MessageBoxDialog*) -> X_RESULT { return X_ERROR_SUCCESS; }, 0);
  } else {
    // No UI available - log prominently and pause to let user see the error
    REXKRNL_ERROR("===========================================");
    REXKRNL_ERROR("FATAL: Disc Read Error (no UI to display)");
    REXKRNL_ERROR("Check that all game content files are present");
    REXKRNL_ERROR("Missing files or bad mounts cause this error");
    REXKRNL_ERROR("===========================================");
  }
  // This is death, and should never return.
  // TODO(benvanik): cleaner exit.
  exit(1);
}

// [mk9] Party / community sessions UI (MK9's "Xbox LIVE Party" button): our friends panel is
// the place to see who is online and to invite or join them. No voice.
void OnlineSocialOpenGuide();
void OnlineSocialOpenParty();

u32 XamShowPartyUI_entry(u32 r3, u32 r4) {
  REXKRNL_INFO("[social] XamShowPartyUI(user={})", uint32_t(r3));
  OnlineSocialPartyUsed();
  OnlineSocialOpenParty();
  return X_ERROR_SUCCESS;
}

u32 XamShowCommunitySessionsUI_entry(u32 r3, u32 r4) {
  REXKRNL_INFO("[social] XamShowCommunitySessionsUI(user={})", uint32_t(r3));
  OnlineSocialPartyUsed();
  OnlineSocialOpenParty();
  return X_ERROR_SUCCESS;
}

uint32_t XamShowMessageBoxUIEx_entry() {
  // TODO(tomc): implement properly
  static bool warned = false;
  if (!warned) {
    REXKRNL_WARN("[STUB] XamShowMessageBoxUIEx - not implemented");
    warned = true;
  }
  return 0;
}

// ---------------------------------------------------------------------------
// [online] NOBK Online friends UI (online_social.h). Game-agnostic: the same
// panel and notification serve every NOBK title. Design: the title's own
// slanted menu bars on the right side of the screen ("NOBK.FRIENDS").

namespace {

std::atomic<bool> g_panel_open{false};
std::atomic<bool> g_panel_close{false};
// [mk9panel] F1 reopens the panel where it was left: its tab and row
std::atomic<int> g_panel_last_tab{0}, g_panel_last_sel{0};
std::mutex g_invited_mutex;
std::map<std::string, std::chrono::steady_clock::time_point> g_invited;  // name -> when we invited

ImFont* g_social_body = nullptr;   // [mk9theme] set by the title (OnlineSocialSetFonts)
SocialSettingsProvider g_settings;  // [mk9settings] the title's SETTINGS tab (rows == nullptr: no tab)
ImFont* g_social_title = nullptr;

ImFont* SocialFont() {
  if (g_social_body) return g_social_body;
  // the biggest font in the atlas (titles load a smooth TTF for their pop-ups), else the default one
  ImFont* best = nullptr;
  for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
    if (!best || f->LegacySize > best->LegacySize) best = f;
  return best ? best : ImGui::GetFont();
}

std::string Upper(std::string s) {
  for (auto& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

ImU32 Col(int r, int g, int b, float a = 1.0f) { return IM_COL32(r, g, b, int(255.0f * std::clamp(a, 0.0f, 1.0f))); }

// [mk9theme] colours of the panel parts that change with online_panel_theme
struct Rgb { int r, g, b; };
ImU32 Col(Rgb c, float a = 1.0f) { return Col(c.r, c.g, c.b, a); }
struct PanelTheme {
  bool kombat;
  const char* word2;                 // NOBK.<word2>
  Rgb brand, dot, name, sub, ring;
  Rgb tab_on, tab_on_text, tab_line, tab_off, tab_off_text, tab_edge_on, tab_edge_off;
  Rgb bar_top, bar_bottom, bar_line, sel_top, sel_bottom, inv_top, inv_bottom;
  Rgb chip, chip_text, key_label;
};
const PanelTheme& Th() {
  static const PanelTheme def{false, "FRIENDS", {255, 255, 255}, {227, 25, 46}, {255, 255, 255}, {205, 205, 212},
                              {255, 255, 255}, {255, 255, 255}, {17, 17, 17}, {227, 25, 46}, {22, 22, 25},
                              {190, 190, 196}, {0, 0, 0}, {0, 0, 0}, {44, 44, 48}, {14, 14, 16}, {255, 255, 255},
                              {255, 255, 255}, {214, 214, 218}, {232, 36, 56}, {170, 14, 30}, {233, 233, 236},
                              {17, 17, 17}, {235, 235, 238}};
  static const PanelTheme kombat{true, "ONLINE", {232, 198, 106}, {179, 18, 27}, {243, 230, 196}, {179, 154, 106},
                                 {201, 162, 74}, {142, 20, 20}, {246, 220, 146}, {232, 198, 106}, {36, 28, 20},
                                 {179, 154, 106}, {201, 162, 74}, {74, 58, 38}, {48, 36, 25}, {20, 15, 11},
                                 {232, 198, 106}, {240, 212, 134}, {196, 156, 70}, {150, 18, 24}, {92, 8, 12},
                                 {232, 198, 106}, {40, 22, 10}, {235, 222, 190}};
  // [pitbox] NASCAR 09: its own menus' look - near-black panel, dark slanted bars, race yellow values / accents,
  // red selected row and active tab (white text). kombat = true: title font, coloured chips, brand frames.
  static const PanelTheme pitbox{true, "ONLINE", {255, 199, 44}, {200, 16, 46}, {225, 225, 230}, {160, 160, 168},
                                 {255, 199, 44},                                    // ring
                                 {200, 16, 46}, {255, 255, 255}, {200, 16, 46},    // tab_on, tab_on_text, tab_line
                                 {30, 30, 34}, {160, 160, 168},                    // tab_off, tab_off_text
                                 {200, 16, 46}, {30, 30, 34},                      // tab_edge_on, tab_edge_off
                                 {24, 24, 28}, {18, 18, 21}, {255, 199, 44},       // bar_top, bar_bottom, bar_line
                                 {200, 16, 46}, {162, 12, 36},                     // sel_top, sel_bottom
                                 {140, 12, 32}, {90, 8, 20},                       // inv_top, inv_bottom
                                 {255, 199, 44}, {0, 0, 0}, {225, 225, 230}};      // chip, chip_text, key_label
  // [frontline] BF:BC: its own menus' look (owner's concept B, 27 Nov) - black panel, white text, white selected
  // bar with dark text, white active tab, red accents (wordmark dot, edit frame), light grey key chips.
  static const PanelTheme frontline{true, "ONLINE", {236, 236, 236}, {200, 40, 30}, {232, 232, 232}, {165, 165, 165},
                                    {236, 236, 236},                                  // ring
                                    {232, 232, 232}, {10, 10, 10}, {232, 232, 232},   // tab_on, tab_on_text, tab_line
                                    {20, 20, 20}, {190, 190, 190},                    // tab_off, tab_off_text
                                    {232, 232, 232}, {20, 20, 20},                    // tab_edge_on, tab_edge_off
                                    {16, 16, 16}, {8, 8, 8}, {110, 110, 110},         // bar_top, bar_bottom, bar_line
                                    {242, 242, 242}, {214, 214, 214},                 // sel_top, sel_bottom
                                    {200, 40, 30}, {120, 20, 14},                     // inv_top, inv_bottom
                                    {225, 225, 225}, {12, 12, 12}, {225, 225, 225}};  // chip, chip_text, key_label
  // [euro2008] UEFA EURO 2008: its broadcast graphics (owner's concept 1A, 1 Dec) - deep blue panel, white text and
  // white selected bar with dark blue text, white active tab, red / green accents, gold edit frame.
  static const PanelTheme broadcast{true, "ONLINE", {242, 246, 255}, {226, 35, 26}, {255, 255, 255}, {159, 208, 255},
                                    {255, 255, 255},                                  // ring
                                    {255, 255, 255}, {11, 42, 99}, {255, 255, 255},   // tab_on, tab_on_text, tab_line
                                    {12, 40, 100}, {207, 227, 255},                   // tab_off, tab_off_text
                                    {255, 255, 255}, {24, 66, 150},                   // tab_edge_on, tab_edge_off
                                    {18, 64, 150}, {10, 42, 107}, {120, 170, 240},    // bar_top, bar_bottom, bar_line
                                    {255, 255, 255}, {219, 234, 255},                 // sel_top, sel_bottom
                                    {226, 35, 26}, {150, 20, 16},                     // inv_top, inv_bottom
                                    {255, 255, 255}, {11, 42, 99}, {207, 227, 255}};  // chip, chip_text, key_label
  const std::string t = REXCVAR_GET(online_panel_theme);
  return t == "kombat" ? kombat : t == "pitbox" ? pitbox : t == "frontline" ? frontline : t == "broadcast" ? broadcast : def;
}
// [pitbox] colours outside PanelTheme that pitbox changes. The selected bar is red there, so its text is light:
// SelText = name, SelSub = right-hand / second line, SelDim = small grey line; Accent = edit frame, arrows, picks.
bool PitBox() { return REXCVAR_GET(online_panel_theme) == "pitbox"; }
ImU32 SelText(float a) { return PitBox() ? Col(255, 255, 255, a) : Col(17, 17, 17, a); }
ImU32 SelSub(float a) { return PitBox() ? Col(255, 199, 44, a) : Col(196, 15, 34, a); }
ImU32 SelDim(float a, int r, int g, int b) { return PitBox() ? Col(240, 214, 218, a) : Col(r, g, b, a); }
bool FrontLine() { return REXCVAR_GET(online_panel_theme) == "frontline"; }   // [frontline] BF:BC
bool Broadcast() { return REXCVAR_GET(online_panel_theme) == "broadcast"; }   // [euro2008] Euro 2008
Rgb Accent() {
  return PitBox() ? Rgb{255, 199, 44} : FrontLine() ? Rgb{200, 40, 30} : Broadcast() ? Rgb{242, 194, 48} : Rgb{255, 214, 107};
}
ImFont* SocialTitleFont() { return g_social_title ? g_social_title : SocialFont(); }

// Word-wraps text to `width` at font size `size`: at most max_lines lines, the last one ends in "..." when cut.
std::vector<std::string> WrapText(ImFont* font, float size, const std::string& text, float width, int max_lines) {
  std::vector<std::string> lines;
  auto w = [&](const std::string& t) { return font->CalcTextSizeA(size, FLT_MAX, 0, t.c_str()).x; };
  std::string cur;
  size_t i = 0;
  bool cut = false;
  while (i < text.size()) {
    size_t j = text.find(' ', i);
    std::string word = text.substr(i, j == std::string::npos ? std::string::npos : j - i);
    i = j == std::string::npos ? text.size() : j + 1;
    if (word.empty()) continue;
    std::string next = cur.empty() ? word : cur + " " + word;
    if (w(next) <= width || cur.empty()) {
      // a single word longer than the line: cut it by characters
      while (cur.empty() && w(next) > width && next.size() > 1) {
        size_t k = next.size();
        while (k > 1 && w(next.substr(0, k)) > width) --k;
        lines.push_back(next.substr(0, k));
        next = next.substr(k);
        if (int(lines.size()) >= max_lines) { cut = true; break; }
      }
      if (cut) break;
      cur = next;
    } else {
      lines.push_back(cur);
      cur = word;
      if (int(lines.size()) >= max_lines) { cut = true; break; }
    }
  }
  if (!cut && !cur.empty()) {
    if (int(lines.size()) < max_lines) lines.push_back(cur);
    else cut = true;
  }
  if (cut && !lines.empty()) {
    std::string& last = lines.back();
    while (!last.empty() && w(last + "...") > width) last.pop_back();
    last += "...";
  }
  return lines;
}

// profile pictures: PNG bytes from xam_net -> textures (UI thread only)
struct AvatarCache {
  std::map<std::string, std::unique_ptr<rex::ui::ImmediateTexture>> tex;
  std::set<std::string> bad;
  rex::ui::ImmediateTexture* Get(rex::ui::ImGuiDrawer* drawer, const std::string& path) {
    if (path.empty() || bad.count(path) || !drawer || !drawer->immediate_drawer()) return nullptr;
    auto it = tex.find(path);
    if (it != tex.end()) return it->second.get();
    std::vector<uint8_t> png;
    if (!OnlineSocialAvatar(path, &png)) return nullptr;
    int w = 0, h = 0;
    auto rgba = rex::ui::DecodeImageRGBA(png.data(), png.size(), w, h);
    if (rgba.empty() || w <= 0 || h <= 0) { bad.insert(path); return nullptr; }
    auto t = drawer->immediate_drawer()->CreateTexture(uint32_t(w), uint32_t(h),
                                                       rex::ui::ImmediateTextureFilter::kLinear, false, rgba.data());
    auto* raw = t.get();
    tex[path] = std::move(t);
    return raw;
  }
};
AvatarCache g_avatars;

// [mk9preview] setting pictures: files -> textures (UI thread only; kept for the run, a few dozen small JPEGs)
struct PreviewCache {
  struct Entry {
    std::unique_ptr<rex::ui::ImmediateTexture> tex;
    int w = 0, h = 0;
  };
  std::map<std::string, Entry> items;
  std::set<std::string> bad;
  const Entry* Get(rex::ui::ImGuiDrawer* drawer, const std::string& path) {
    if (path.empty() || bad.count(path) || !drawer || !drawer->immediate_drawer()) return nullptr;
    auto it = items.find(path);
    if (it != items.end()) return &it->second;
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    int w = 0, h = 0;
    auto rgba = bytes.empty() ? std::vector<uint8_t>{} : rex::ui::DecodeImageRGBA(bytes.data(), bytes.size(), w, h);
    if (rgba.empty() || w <= 0 || h <= 0) { bad.insert(path); return nullptr; }
    Entry e;
    e.tex = drawer->immediate_drawer()->CreateTexture(uint32_t(w), uint32_t(h), rex::ui::ImmediateTextureFilter::kLinear,
                                                      false, rgba.data());
    e.w = w;
    e.h = h;
    return &(items[path] = std::move(e));
  }
};
PreviewCache g_previews;
std::atomic<bool> g_previews_hidden{false};  // [f1polish] the player hid the setting pictures (kept until shown again)

ImU32 AvatarColour(const std::string& n) {
  static const ImU32 c[] = {Col(227, 25, 46), Col(37, 99, 235), Col(22, 163, 74), Col(147, 51, 234), Col(234, 88, 12), Col(8, 145, 178)};
  unsigned h = 0;
  for (char ch : n) h = h * 31 + static_cast<unsigned char>(ch);
  return c[h % 6];
}

// round picture (or coloured circle + initial) with a status dot
void DrawAvatar(ImDrawList* dl, rex::ui::ImGuiDrawer* drawer, ImVec2 c, float r, const std::string& name,
                const std::string& path, ImU32 dot, float alpha) {
  if (auto* t = g_avatars.Get(drawer, path)) {
    dl->AddImageRounded(reinterpret_cast<ImTextureID>(t), ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r),
                        ImVec2(0, 0), ImVec2(1, 1), Col(255, 255, 255, alpha), r);
  } else {
    ImU32 bg = AvatarColour(name);
    bg = (bg & 0x00FFFFFF) | (ImU32(255.0f * alpha) << 24);
    dl->AddCircleFilled(c, r, bg, 40);
    std::string ini = name.empty() ? "?" : Upper(name.substr(0, 1));
    ImFont* f = SocialFont();
    ImVec2 ts = f->CalcTextSizeA(r * 1.1f, FLT_MAX, 0.0f, ini.c_str());
    dl->AddText(f, r * 1.1f, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), Col(255, 255, 255, alpha), ini.c_str());
  }
  if (dot) {
    const float d = r * 0.3f;
    ImVec2 p(c.x + r * 0.72f, c.y + r * 0.72f);
    dl->AddCircleFilled(p, d + 2.5f, Col(14, 14, 16, alpha), 20);
    dl->AddCircleFilled(p, d, (dot & 0x00FFFFFF) | (ImU32(255.0f * alpha) << 24), 20);
  }
}

// [mk9icons] PlayStation buttons in the hints while the game shows them (mk9.exe sets MK9_BUTTON_ICONS=ps:
// its "Button icons" setting, Auto = from the connected controller). Read twice a second.
bool PsIcons() {
#if REX_PLATFORM_WIN32
  static std::atomic<int64_t> next{0};
  static std::atomic<bool> ps{false};
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  if (now >= next.load()) {
    char v[8] = {};
    ps = GetEnvironmentVariableA("MK9_BUTTON_ICONS", v, sizeof(v)) == 2 && v[0] == 'p' && v[1] == 's';
    next = now + 500;
  }
  return ps;
#else
  return false;
#endif
}
// [mk9nav] MK9_BUTTON_ICONS "kb..." (the game's "Button icons: Keyboard"): the panel shows its keyboard keys
bool KbIcons() {
#if REX_PLATFORM_WIN32
  static std::atomic<int64_t> next{0};
  static std::atomic<bool> kb{false};
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  if (now >= next.load()) {
    char v[1024] = {};
    const DWORD n = GetEnvironmentVariableA("MK9_BUTTON_ICONS", v, sizeof(v));
    kb = n >= 2 && n < sizeof(v) && v[0] == 'k' && v[1] == 'b';
    next = now + 500;
  }
  return kb;
#else
  return false;
#endif
}
// the shoulder buttons' names on the controller in use
const char* PadName(const char* xbox) {
  if (!PsIcons()) return xbox;
  if (!strcmp(xbox, "LB RB")) return "L1 R1";
  if (!strcmp(xbox, "LB")) return "L1";
  if (!strcmp(xbox, "RB")) return "R1";
  return xbox;
}
// A/B/X/Y as the PlayStation symbol (cross, circle, square, triangle); 0: not a face button / Xbox icons
int PsFace(const char* key) {
  if (!PsIcons() || !key[0] || key[1]) return 0;
  switch (key[0]) {
    case 'A': return 1;
    case 'B': return 2;
    case 'X': return 3;
    case 'Y': return 4;
  }
  return 0;
}
// the PlayStation face button: a dark round chip with the symbol in its colour
void DrawPsFace(ImDrawList* dl, ImVec2 c, float r, int face, float alpha) {
  dl->AddCircleFilled(c, r, Col(18, 18, 20, alpha), 32);
  dl->AddCircle(c, r, Col(Th().chip, alpha), 32, std::max(1.0f, r * 0.12f));
  const float k = r * 0.42f, w = std::max(1.5f, r * 0.2f);
  switch (face) {
    case 1: {  // cross
      const ImU32 col = Col(124, 178, 232, alpha);
      dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), col, w);
      dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), col, w);
      break;
    }
    case 2: dl->AddCircle(c, k * 1.05f, Col(255, 102, 102, alpha), 24, w); break;  // circle
    case 3: dl->AddRect(ImVec2(c.x - k * 0.9f, c.y - k * 0.9f), ImVec2(c.x + k * 0.9f, c.y + k * 0.9f),
                        Col(232, 148, 206, alpha), 0.0f, 0, w); break;            // square
    case 4: dl->AddTriangle(ImVec2(c.x, c.y - k * 1.1f), ImVec2(c.x + k * 1.15f, c.y + k * 0.75f),
                            ImVec2(c.x - k * 1.15f, c.y + k * 0.75f), Col(64, 216, 160, alpha), w); break;  // triangle
  }
}

// key chip like "[Enter] invite"
// [mk9nav] a chip's key text: two keys ("LB RB", "Q E") get a thin divider between them
float ChipKeysWidth(ImFont* f, float ks, float s, const char* key) {
  const char* sp = strchr(key, ' ');
  if (!sp) return f->CalcTextSizeA(ks, FLT_MAX, 0.0f, key).x;
  return f->CalcTextSizeA(ks, FLT_MAX, 0.0f, key, sp).x + 13.0f * s + f->CalcTextSizeA(ks, FLT_MAX, 0.0f, sp + 1).x;
}
void DrawChipKeys(ImDrawList* dl, ImFont* f, float ks, float s, ImVec2 p, float h, const char* key, ImU32 c) {
  const char* sp = strchr(key, ' ');
  const float ty = p.y + (h - f->CalcTextSizeA(ks, FLT_MAX, 0.0f, "L").y) * 0.5f;
  if (!sp) { dl->AddText(f, ks, ImVec2(p.x, ty), c, key); return; }
  const float w1 = f->CalcTextSizeA(ks, FLT_MAX, 0.0f, key, sp).x;
  dl->AddText(f, ks, ImVec2(p.x, ty), c, key, sp);
  const float lx = p.x + w1 + 6.5f * s;
  dl->AddLine(ImVec2(lx, p.y + h * 0.22f), ImVec2(lx, p.y + h * 0.78f), (c & 0x00FFFFFF) | (ImU32(((c >> 24) & 0xFF) * 0.55f) << 24), std::max(1.0f, 1.2f * s));
  dl->AddText(f, ks, ImVec2(lx + 6.5f * s, ty), c, sp + 1);
}
float DrawKey(ImDrawList* dl, ImVec2 p, float s, const char* key, const char* label, float alpha) {
  ImFont* f = SocialFont();
  const float ks = 17.0f * s, ls = 19.0f * s;
  if (const int face = PsFace(key)) {  // [mk9icons]
    const float h = 26.0f * s;
    ImVec2 lt = f->CalcTextSizeA(ls, FLT_MAX, 0.0f, label);
    DrawPsFace(dl, ImVec2(p.x + h * 0.5f, p.y + h * 0.5f), h * 0.5f, face, alpha);
    dl->AddText(f, ls, ImVec2(p.x + h + 6.0f * s, p.y + (h - lt.y) * 0.5f), Col(Th().key_label, alpha), label);
    return h + 6.0f * s + lt.x + 22.0f * s;
  }
  key = PadName(key);
  ImVec2 kt(ChipKeysWidth(f, ks, s, key), 0);
  ImVec2 lt = f->CalcTextSizeA(ls, FLT_MAX, 0.0f, label);
  const float h = 26.0f * s, pad = 7.0f * s;
  dl->AddRectFilled(p, ImVec2(p.x + kt.x + pad * 2, p.y + h), Th().kombat ? Col(Th().chip, alpha) : Col(255, 255, 255, alpha), 4.0f * s);
  DrawChipKeys(dl, f, ks, s, ImVec2(p.x + pad, p.y), h, key, Col(Th().chip_text, alpha));
  dl->AddText(f, ls, ImVec2(p.x + kt.x + pad * 2 + 6.0f * s, p.y + (h - lt.y) * 0.5f), Col(Th().key_label, alpha), label);
  return kt.x + pad * 2 + 6.0f * s + lt.x + 22.0f * s;
}

// a slanted bar: left edge slanted by `slant` px
void Bar(ImDrawList* dl, ImVec2 a, ImVec2 b, float slant, ImU32 top, ImU32 bottom) {
  const float mid = (a.y + b.y) * 0.5f;
  ImVec2 q[4] = {ImVec2(a.x + slant, a.y), ImVec2(b.x, a.y), ImVec2(b.x, mid), ImVec2(a.x + slant * 0.5f, mid)};
  dl->AddConvexPolyFilled(q, 4, top);
  ImVec2 r[4] = {ImVec2(a.x + slant * 0.5f, mid), ImVec2(b.x, mid), ImVec2(b.x, b.y), ImVec2(a.x, b.y)};
  dl->AddConvexPolyFilled(r, 4, bottom);
}

float Smooth(float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }

// "NOBK.FRIENDS" wordmark, drawn like the site's NOBK.Online logo: caps, wide tracking, heavy
// strokes and a red dot in the middle of the cap height. Returns the width; draw=false only measures.
// [f1v2] The site's logo (site/assets/nobk/favicon.svg, viewBox 100): a dark rounded square, a white N and a red
// dot with two signal arcs. Drawn as vectors, sharp at any size; (p, size) = the square's top left and side.
void DrawSiteLogo(ImDrawList* dl, ImVec2 p, float size, float al, bool shadow) {
  const float u = size / 100.0f;
  auto P = [&](float x, float y) { return ImVec2(p.x + x * u, p.y + y * u); };
  if (shadow) dl->AddRectFilled(P(4, 6), P(104, 106), Col(0, 0, 0, 0.5f * al), 22.0f * u);
  dl->AddRectFilled(P(0, 0), P(100, 100), Col(10, 10, 11, al), 22.0f * u);
  dl->AddRect(P(1, 1), P(99, 99), Col(44, 44, 49, al), 21.0f * u, 0, std::max(1.0f, 2.0f * u));
  const ImVec2 n[10] = {P(18, 82), P(18, 38), P(29, 38), P(46, 63), P(46, 38), P(57, 38), P(57, 82), P(46, 82), P(29, 57), P(29, 82)};
  dl->AddConcavePolyFilled(n, 10, Col(255, 255, 255, al));
  const ImU32 red = Col(228, 32, 42, al);
  const ImVec2 c = P(68, 32);
  dl->AddCircleFilled(c, 5.0f * u, red, 20);
  for (float r : {13.0f, 24.0f}) {
    dl->PathArcTo(c, r * u, -1.5707963f, 0.0f, 16);
    dl->PathStroke(red, 0, 6.0f * u);
    dl->AddCircleFilled(ImVec2(c.x, c.y - r * u), 3.0f * u, red, 12);  // round caps
    dl->AddCircleFilled(ImVec2(c.x + r * u, c.y), 3.0f * u, red, 12);
  }
}

// "NOBK.FRIENDS" wordmark, drawn like the site's NOBK.Online logo: caps, wide tracking, heavy
// strokes and a red dot in the middle of the cap height. Returns the width; draw=false only measures.
float DrawBrand(ImDrawList* dl, ImFont* f, float size, ImVec2 p, float al, bool shadow, bool draw = true) {
  const PanelTheme& th = Th();
  const float med = size * 1.18f;  // [f1v2] the site's logo before the wordmark (every theme)
  if (th.kombat) f = SocialTitleFont();
  if (draw) DrawSiteLogo(dl, ImVec2(p.x, p.y + size * 0.02f), size, al, shadow);
  p.x += med;
  const float track = size * (th.kombat ? 0.03f : 0.06f), bold = std::max(1.0f, size * 0.022f);
  const float dot_r = size * 0.085f, dot_w = dot_r * 2.0f + size * 0.22f;
  auto glyph_w = [&](char ch) { const char g[2] = {ch, 0}; return f->CalcTextSizeA(size, FLT_MAX, 0, g).x; };
  auto word_w = [&](const char* t) {
    float w = 0;
    for (const char* c = t; *c; ++c) w += glyph_w(*c) + track;
    return w - track + bold;
  };
  const float w1 = word_w("NOBK"), total = w1 + dot_w + word_w(th.word2) + med;
  if (!draw) return total;
  float cap_mid = size * 0.5f;
  if (ImFontBaked* bk = f->GetFontBaked(size))
    if (const ImFontGlyph* g = bk->FindGlyph('N')) cap_mid = (g->Y0 + g->Y1) * 0.5f * (bk->Size > 0 ? size / bk->Size : 1.0f);
  auto word = [&](float x, float y, const char* t, ImU32 c) {
    for (const char* ch = t; *ch; ++ch) {
      const char g[2] = {*ch, 0};
      dl->AddText(f, size, ImVec2(x, y), c, g);
      dl->AddText(f, size, ImVec2(x + bold, y), c, g);
      x += glyph_w(*ch) + track;
    }
  };
  auto all = [&](float ox, float oy, ImU32 white, ImU32 red) {
    word(p.x + ox, p.y + oy, "NOBK", white);
    dl->AddCircleFilled(ImVec2(p.x + ox + w1 + dot_w * 0.5f, p.y + oy + cap_mid), dot_r, red, 24);
    word(p.x + ox + w1 + dot_w, p.y + oy, th.word2, white);
  };
  if (shadow) all(size * 0.045f, size * 0.06f, Col(0, 0, 0, 0.55f * al), Col(0, 0, 0, 0.55f * al));
  all(0, 0, Col(th.brand, al), Col(th.dot, al));
  return total;
}

// width of a DrawKey chip (same maths)
float KeyWidth(float s, const char* key, const char* label) {
  ImFont* f = SocialFont();
  if (PsFace(key))  // [mk9icons] round PlayStation chip
    return 26.0f * s + 6.0f * s + f->CalcTextSizeA(19.0f * s, FLT_MAX, 0.0f, label).x + 22.0f * s;
  key = PadName(key);
  return ChipKeysWidth(f, 17.0f * s, s, key) + 14.0f * s + 6.0f * s +
         f->CalcTextSizeA(19.0f * s, FLT_MAX, 0.0f, label).x + 22.0f * s;
}


// ---------------------------------------------------------------- controller (XInput, read directly:
// guest input is blocked while the panel is open, so the title never sees these presses)
constexpr uint16_t kPadLeft = 0x0004, kPadRight = 0x0008;  // [mk9nav]
constexpr uint16_t kPadUp = 0x0001, kPadDown = 0x0002, kPadBack = 0x0020, kPadLB = 0x0100, kPadRB = 0x0200,
                   kPadA = 0x1000, kPadB = 0x2000, kPadX = 0x4000, kPadY = 0x8000;

// [mk9] quit: close the game's window like its X button (ReXApp::OnClosing ends the title cleanly)
void QuitGameWindow() {
#if REX_PLATFORM_WIN32
  struct Find { DWORD pid; HWND hwnd; } f{GetCurrentProcessId(), nullptr};
  EnumWindows([](HWND h, LPARAM lp) -> BOOL {
    auto* f = reinterpret_cast<Find*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == f->pid && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) { f->hwnd = h; return FALSE; }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&f));
  REXKRNL_INFO("[social] quit from the F1 panel (window {})", f.hwnd ? "found" : "not found");
  if (f.hwnd) PostMessageW(f.hwnd, WM_CLOSE, 0, 0);
#endif
}
struct PadState {
  bool ok = false;
  uint16_t buttons = 0;
  int16_t ly = 0;
  int16_t lx = 0;  // [osk]
};
PadState ReadPads() {
  PadState r;
  // the SDK's own input (SDL: PlayStation, Switch and Xbox pads, Steam Input ...), read for UI so it
  // works while the guest is blocked; XInput below only as a fallback
  if (auto* ks = REX_KERNEL_STATE()) {
    if (auto* em = ks->emulator()) {
      if (auto* is = static_cast<rex::input::InputSystem*>(em->input_system())) {
        for (uint32_t i = 0; i < 4; ++i) {
          rex::input::X_INPUT_STATE st{};
          if (is->GetStateForUI(i, &st) != X_ERROR_SUCCESS) continue;
          r.ok = true;
          r.buttons |= uint16_t(st.gamepad.buttons);
          const int16_t ly = int16_t(st.gamepad.thumb_ly);
          if (std::abs(int(ly)) > std::abs(int(r.ly))) r.ly = ly;
          const int16_t lx = int16_t(st.gamepad.thumb_lx);
          if (std::abs(int(lx)) > std::abs(int(r.lx))) r.lx = lx;
        }
        if (r.ok) return r;
      }
    }
  }
#if REX_PLATFORM_WIN32
  struct XIState { DWORD packet; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; };
  using GetStateFn = DWORD(WINAPI*)(DWORD, XIState*);
  static GetStateFn fn = [] {
    HMODULE m = LoadLibraryW(L"xinput1_4.dll");
    if (!m) m = LoadLibraryW(L"xinput9_1_0.dll");
    return m ? reinterpret_cast<GetStateFn>(GetProcAddress(m, "XInputGetState")) : nullptr;
  }();
  if (!fn) return r;
  for (DWORD i = 0; i < 4; ++i) {
    XIState st{};
    if (fn(i, &st) != 0) continue;
    r.ok = true;
    r.buttons |= st.buttons;
    if (std::abs(int(st.ly)) > std::abs(int(r.ly))) r.ly = st.ly;
    if (std::abs(int(st.lx)) > std::abs(int(r.lx))) r.lx = st.lx;
  }
#endif
  return r;
}
// [osk] the pad for the title's keyboard dialog: buttons, with the left stick as the d-pad.
uint16_t OskPadButtons(bool* has_pad) {
  const PadState p = ReadPads();
  *has_pad = p.ok;
  uint16_t b = p.buttons;
  if (p.ly > 16000) b |= kPadUp;
  if (p.ly < -16000) b |= kPadDown;
  if (p.lx > 16000) b |= kPadRight;
  if (p.lx < -16000) b |= kPadLeft;
  return b;
}
bool OurWindowFocused() {
#if REX_PLATFORM_WIN32
  DWORD pid = 0;
  HWND w = GetForegroundWindow();
  if (w) GetWindowThreadProcessId(w, &pid);
  return pid == GetCurrentProcessId();
#else
  return true;
#endif
}

// ---------------------------------------------------------------- invite sound
// sounds\invite.wav next to the exe if present, else a short two-note chime made here.
void PlayInviteSound() {
#if REX_PLATFORM_WIN32
  static std::vector<uint8_t> wav;
  static std::wstring file;
  static bool init = false;
  if (!init) {
    init = true;
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path p = std::filesystem::path(exe).parent_path() / "sounds" / "invite.wav";
    std::error_code ec;
    if (std::filesystem::exists(p, ec)) file = p.wstring();
    const int rate = 22050;
    std::vector<int16_t> pcm;
    auto note = [&](double hz, double secs) {
      const int n = int(rate * secs);
      for (int i = 0; i < n; ++i) {
        const double t = double(i) / rate, env = std::min(1.0, t * 60.0) * std::exp(-t * 9.0);
        pcm.push_back(int16_t(9000.0 * env * (std::sin(6.2831853 * hz * t) + 0.3 * std::sin(6.2831853 * hz * 2 * t))));
      }
    };
    note(784.0, 0.11);
    note(1175.0, 0.28);
    const uint32_t data = uint32_t(pcm.size() * 2);
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) wav.push_back(uint8_t(v >> (8 * i))); };
    auto u16 = [&](uint16_t v) { wav.push_back(uint8_t(v)); wav.push_back(uint8_t(v >> 8)); };
    for (char c : std::string("RIFF")) wav.push_back(uint8_t(c));
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) wav.push_back(uint8_t(c));
    u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
    for (char c : std::string("data")) wav.push_back(uint8_t(c));
    u32(data);
    const uint8_t* b = reinterpret_cast<const uint8_t*>(pcm.data());
    wav.insert(wav.end(), b, b + data);
  }
  if (!file.empty())
    PlaySoundW(file.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
  else
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
#endif
}

}  // namespace

// [mk9theme] the title's fonts for the panel (OnConfigureFonts); nullptr keeps the biggest font in the atlas
void OnlineSocialSetFonts(ImFont* body, ImFont* title) {
  g_social_body = body;
  g_social_title = title;
}

// ---------------------------------------------------------------- [achtoast] achievement card (every game)
// The owner's concept C (28 Nov): a card in the top-right corner that slides in from the right with the game's
// achievement picture, "ACHIEVEMENT UNLOCKED · 20G", the name, the description and how many of the game's
// achievements are unlocked (the bar fills up to the new count). Colours and fonts are the F1 panel's
// (online_panel_theme, OnlineSocialSetFonts), so every game gets its own look. Sound: resources\sounds\
// achievement.wav (or sounds\achievement.wav) next to the exe, else a short chime made here.
namespace {
void PlayAchievementSound() {
#if REX_PLATFORM_WIN32
  static std::wstring file;
  static std::vector<uint8_t> wav;
  static bool init = false;
  if (!init) {
    init = true;
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path dir = std::filesystem::path(exe).parent_path();
    std::error_code ec;
    for (const auto& p : {dir / "resources" / "sounds" / "achievement.wav", dir / "sounds" / "achievement.wav"})
      if (std::filesystem::exists(p, ec)) { file = p.wstring(); break; }
    if (file.empty()) {  // fallback: three rising notes
      const int rate = 22050;
      std::vector<int16_t> pcm;
      auto note = [&](double hz, double secs) {
        const int n = int(rate * secs);
        for (int i = 0; i < n; ++i) {
          const double t = double(i) / rate, env = std::min(1.0, t * 80.0) * std::exp(-t * 7.0);
          pcm.push_back(int16_t(8000.0 * env * (std::sin(6.2831853 * hz * t) + 0.25 * std::sin(6.2831853 * hz * 3 * t))));
        }
      };
      note(659.0, 0.09); note(880.0, 0.09); note(1319.0, 0.40);
      const uint32_t data = uint32_t(pcm.size() * 2);
      auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) wav.push_back(uint8_t(v >> (8 * i))); };
      auto u16 = [&](uint16_t v) { wav.push_back(uint8_t(v)); wav.push_back(uint8_t(v >> 8)); };
      for (char c : std::string("RIFF")) wav.push_back(uint8_t(c));
      u32(36 + data);
      for (char c : std::string("WAVEfmt ")) wav.push_back(uint8_t(c));
      u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
      for (char c : std::string("data")) wav.push_back(uint8_t(c));
      u32(data);
      const uint8_t* b = reinterpret_cast<const uint8_t*>(pcm.data());
      wav.insert(wav.end(), b, b + data);
    }
  }
  if (!file.empty())
    PlaySoundW(file.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
  else
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
#endif
}
float EaseOut(float t) { t = std::clamp(t, 0.0f, 1.0f); return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t); }
}  // namespace

void OnlineAchievementCard(float age, float seconds, uint32_t id, const std::string& name, const std::string& desc,
                           uint32_t gamerscore, void* icon, bool first_frame) {
  if (first_frame) {
    PlayAchievementSound();
    REXLOG_INFO("[achtoast] {}", name);
  }
  ImGuiIO& io = ImGui::GetIO();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const PanelTheme& th = Th();
  const bool tr = REXCVAR_GET(online_ui_language) == "tr";
  const float s = std::max(0.6f, io.DisplaySize.y / 1080.0f);
  // how many of the game's achievements are unlocked now (this one included)
  int total = 0, unlocked = 0;
  if (auto* ks = REX_KERNEL_STATE()) {
    for (const auto& a : ks->achievements().ListAchievements()) {
      ++total;
      if (ks->achievements().IsUnlocked(a.id)) ++unlocked;
    }
  }
  (void)id;
  // in: 0.45 s slide from the right; out: the last 0.5 s slide back and fade
  const float in = EaseOut(age / 0.45f);
  const float out = age > seconds - 0.5f ? EaseOut((age - (seconds - 0.5f)) / 0.5f) : 0.0f;
  const float al = std::clamp(std::min(age / 0.2f, 1.0f) * (1.0f - out), 0.0f, 1.0f);
  if (al <= 0.0f) return;
  const float w = 440.0f * s, pad = 14.0f * s, ic = 66.0f * s, margin = 28.0f * s;
  ImFont* tf = SocialTitleFont();
  ImFont* bf = SocialFont();
  const float hs = 14.0f * s, ns = 22.0f * s, ds = 15.0f * s;
  const float textw = w - pad * 3 - ic;
  std::vector<std::string> lines = desc.empty() ? std::vector<std::string>{} : WrapText(bf, ds, desc, textw, 2);
  const float texth = hs + 6.0f * s + ns + 4.0f * s + float(lines.size()) * (ds + 2.0f * s);
  const float bar = 5.0f * s;
  const float h = std::max(ic, texth) + pad * 2 + bar;
  const float x = io.DisplaySize.x - margin - w + (1.0f - in) * (w + margin + 8.0f * s) + out * (w * 0.35f);
  const float y = margin + 26.0f * s;  // below the FPS counter in the corner
  const ImVec2 a(x, y), b(x + w, y + h);
  const float r = 6.0f * s;
  // card: dark body, thin frame in the theme's ring colour, a brighter top edge
  dl->AddRectFilled(ImVec2(a.x + 3 * s, a.y + 4 * s), ImVec2(b.x + 3 * s, b.y + 4 * s), Col(0, 0, 0, 0.45f * al), r);
  dl->AddRectFilledMultiColor(a, ImVec2(b.x, b.y - bar), Col(th.bar_top, 0.96f * al), Col(th.bar_top, 0.96f * al),
                              Col(th.bar_bottom, 0.96f * al), Col(th.bar_bottom, 0.96f * al));
  dl->AddRectFilled(ImVec2(a.x, b.y - bar), b, Col(th.tab_edge_off, al));
  dl->AddRect(a, b, Col(th.ring, 0.85f * al), r, 0, std::max(1.0f, 1.2f * s));
  dl->AddLine(ImVec2(a.x + r, a.y + 1), ImVec2(b.x - r, a.y + 1), Col(th.brand, 0.6f * al), std::max(1.0f, s));
  // progress: from the old count to the new one during the first second
  if (total > 0) {
    const float grow = EaseOut((age - 0.35f) / 0.9f);
    const float from = float(std::max(0, unlocked - 1)) / total, to = float(unlocked) / total;
    const float f = from + (to - from) * grow;
    dl->AddRectFilled(ImVec2(a.x, b.y - bar), ImVec2(a.x + w * f, b.y), Col(th.ring, al));
  }
  // picture: the game's achievement icon in a gold frame (a trophy shape if the game has none)
  const ImVec2 ia(a.x + pad, a.y + pad), ib(ia.x + ic, ia.y + ic);
  dl->AddRectFilled(ia, ib, Col(th.tab_on, 0.55f * al), 4.0f * s);
  if (icon) dl->AddImage(reinterpret_cast<ImTextureID>(icon), ImVec2(ia.x + 2 * s, ia.y + 2 * s), ImVec2(ib.x - 2 * s, ib.y - 2 * s),
                         ImVec2(0, 0), ImVec2(1, 1), Col(255, 255, 255, al));
  else {
    const float cx = (ia.x + ib.x) * 0.5f, cy = ia.y + ic * 0.42f, cw = ic * 0.22f;
    dl->AddRectFilled(ImVec2(cx - cw, cy - cw), ImVec2(cx + cw, cy + cw * 0.6f), Col(th.brand, al), cw * 0.5f);
    dl->AddRectFilled(ImVec2(cx - cw * 0.18f, cy + cw * 0.6f), ImVec2(cx + cw * 0.18f, cy + cw * 1.3f), Col(th.brand, al));
    dl->AddRectFilled(ImVec2(cx - cw * 0.7f, cy + cw * 1.3f), ImVec2(cx + cw * 0.7f, cy + cw * 1.55f), Col(th.brand, al));
  }
  dl->AddRect(ia, ib, Col(th.ring, al), 4.0f * s, 0, std::max(1.0f, 1.5f * s));
  // a short shine across the picture when the card arrives
  if (age > 0.35f && age < 1.15f) {
    const float t = (age - 0.35f) / 0.8f, sx = ia.x - ic * 0.4f + (ic * 1.8f) * t;
    dl->PushClipRect(ia, ib, true);
    dl->AddQuadFilled(ImVec2(sx, ia.y), ImVec2(sx + ic * 0.18f, ia.y), ImVec2(sx - ic * 0.12f, ib.y), ImVec2(sx - ic * 0.3f, ib.y),
                      Col(255, 255, 255, 0.35f * al * std::sin(3.14159f * t)));
    dl->PopClipRect();
  }
  // text
  const float tx = ib.x + pad;
  float ty = a.y + pad - 1.0f * s;
  const std::string head = std::string(tr ? "BAŞARIM AÇILDI" : "ACHIEVEMENT UNLOCKED");
  const float track = hs * 0.08f;
  float hx = tx;
  for (size_t i = 0; i < head.size();) {  // letter-spaced header in the title font (UTF-8 aware)
    const unsigned char c = static_cast<unsigned char>(head[i]);
    const size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : 4;
    const std::string ch = head.substr(i, n);
    i += n;
    dl->AddText(tf, hs, ImVec2(hx, ty), Col(th.brand, al), ch.c_str());
    hx += tf->CalcTextSizeA(hs, FLT_MAX, 0, ch.c_str()).x + track;
  }
  (void)gamerscore;
  if (total > 0) {  // [nogs] owner 28 Nov: no "G" anywhere; the chip says how many of the game's achievements are unlocked
    const std::string gs = std::to_string(unlocked) + " / " + std::to_string(total);
    const float gw = bf->CalcTextSizeA(hs, FLT_MAX, 0, gs.c_str()).x + 10.0f * s;
    const ImVec2 ga(hx + 6.0f * s, ty - 1.0f * s), gb(ga.x + gw, ga.y + hs + 3.0f * s);
    dl->AddRectFilled(ga, gb, Col(th.tab_on, al), 3.0f * s);
    dl->AddText(bf, hs, ImVec2(ga.x + 5.0f * s, ga.y + 1.5f * s), Col(th.tab_on_text, al), gs.c_str());
  }
  ty += hs + 6.0f * s;
  dl->AddText(bf, ns, ImVec2(tx, ty), Col(th.name, al), name.c_str());
  ty += ns + 4.0f * s;
  for (const auto& l : lines) {
    dl->AddText(bf, ds, ImVec2(tx, ty), Col(th.sub, al), l.c_str());
    ty += ds + 2.0f * s;
  }

}

// ---------------------------------------------------------------- friends panel
class FriendsPanel : public XamDialog {
 public:
  // from_game: opened by the title's own invite menu (XamShowGameInviteUI). The title waits for
  // this call to return before it publishes its lobby, so the panel closes right after an invite.
  FriendsPanel(rex::ui::ImGuiDrawer* d, bool host, bool from_game, int tab)
      : XamDialog(d), host_(host), from_game_(from_game), tab_(tab == 3 ? 2 : tab), opened_(std::chrono::steady_clock::now()) {
    if (tab == g_panel_last_tab.load()) sel_ = std::max(0, g_panel_last_sel.load());  // [mk9panel] (clamped to the rows once drawn)
    rex::input::SetKeyboardPadMuted(true);  // [f1offline] the keyboard drives the panel only (input_system.h)
  }
  // (runs before the dialog's input block is dropped, so keys still held then stay masked from the game)
  ~FriendsPanel() { rex::input::SetKeyboardPadMuted(false); }

  void OnDraw(ImGuiIO& io) override {
    if (g_panel_close.exchange(false) || closing_) { Close(); return; }
    s_ = std::clamp(io.DisplaySize.y / 1080.0f, 0.7f, 2.5f);
    const float s = s_;
    now_ = std::chrono::steady_clock::now();
    const float t = std::chrono::duration<float>(now_ - opened_).count();
    in_ = Smooth(t / 0.22f);
    t_ = t;
    dl_ = ImGui::GetForegroundDrawList();
    font_ = SocialFont();
    W_ = io.DisplaySize.x;
    H_ = io.DisplaySize.y;
    io_ = &io;
    bar_w_ = (Th().kombat ? 780.0f : 660.0f) * s;  // [mk9tabs] kombat: wider, so the Cinzel tab labels stay readable
    left_ = W_ - bar_w_ + 300.0f * s * (1.0f - in_);

    // darken the right side so the panel reads on any menu / track / arena
    if (PitBox())  // [pitbox] near-black (8, 8, 10) at ~88%
      dl_->AddRectFilledMultiColor(ImVec2(W_ * 0.36f, 0), ImVec2(W_, H_), Col(8, 8, 10, 0.0f), Col(8, 8, 10, 0.88f * in_),
                                   Col(8, 8, 10, 0.88f * in_), Col(8, 8, 10, 0.0f));
    else if (Broadcast())  // [euro2008] deep blue (5, 22, 64) at ~86%
      dl_->AddRectFilledMultiColor(ImVec2(W_ * 0.36f, 0), ImVec2(W_, H_), Col(5, 22, 64, 0.0f), Col(5, 22, 64, 0.86f * in_),
                                   Col(5, 22, 64, 0.86f * in_), Col(5, 22, 64, 0.0f));
    else
      dl_->AddRectFilledMultiColor(ImVec2(W_ * 0.36f, 0), ImVec2(W_, H_), Col(0, 0, 0, 0.0f), Col(0, 0, 0, 0.76f * in_),
                                   Col(0, 0, 0, 0.76f * in_), Col(0, 0, 0, 0.0f));

    if (!from_game_) host_ = OnlineSocialHasHostSession();  // lobby opened / left while the panel is up
    // [f1v2] the title's rows once per frame (SETTINGS and CONTROLLER both read them)
    rows_ = g_settings.rows ? g_settings.rows() : std::vector<SocialSettingRow>{};
    legacy_rows_ = std::none_of(rows_.begin(), rows_.end(), [](const SocialSettingRow& r) { return r.edit; });
    has_controller_ = std::any_of(rows_.begin(), rows_.end(), [](const SocialSettingRow& r) { return r.tab == 1; });
    has_graphics_ = std::any_of(rows_.begin(), rows_.end(), [](const SocialSettingRow& r) { return r.tab == 2; });  // [gfxtab]
    ReadInput();
    DrawHeader();
    DrawTabs();
    if (tab_ == 4 && !OnlineSocialPartyTab()) tab_ = 0;
    if (tab_ == 5 && !g_settings.rows) tab_ = 0;
    if (tab_ == 6 && !has_controller_) tab_ = g_settings.rows ? 5 : 0;
    if (tab_ == 7 && !has_graphics_) tab_ = g_settings.rows ? 5 : 0;  // [gfxtab]
    if (tab_ == 3) tab_ = 2;
    const int count = tab_ == 0 ? DrawFriends() : tab_ == 1 ? DrawAchievements() : tab_ == 2 ? DrawServer()
                    : tab_ == 4 ? DrawParty() : DrawSettings(tab_ == 6 ? 1 : tab_ == 7 ? 2 : 0);
    sel_ = std::clamp(sel_, 0, std::max(0, count - 1));  // [f1v2] (also never negative)
    scroll_ = std::max(0, scroll_);
    if (!RowsTab()) first_sel_ = 0;
    g_panel_last_tab = tab_;  // [mk9panel]
    g_panel_last_sel = sel_;
    DrawHints();
    act_ = decline_ = false;
  }

 private:
  // ------------------------------------------------------------- input
  void ReadInput() {
    move_ = 0;
    side_ = 0;
    int tab_move = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) move_ = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) move_ = -1;
    // [mk9nav] left / right: in the list they belong to the row (SETTINGS: the value); on the tab bar they switch
    // tabs. Q / E and LB / RB always switch tabs.
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) side_ = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) side_ = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_E)) tab_move = 1;
    if (ImGui::IsKeyPressed(ImGuiKey_Q)) tab_move = -1;
    act_ = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
    decline_ = ImGui::IsKeyPressed(ImGuiKey_Delete);
    hide_key_ = ImGui::IsKeyPressed(ImGuiKey_H);  // [f1polish] hide / show the setting pictures
    bool back = ImGui::IsKeyPressed(ImGuiKey_Escape);  // [f1v2] leaves a value being edited, else closes
    bool quit_key = REXCVAR_GET(online_panel_quit) && ImGui::IsKeyPressed(ImGuiKey_F4);
    // controller: edges only (buttons held when the panel opened, e.g. Back, are ignored)
    const PadState pad = ReadPads();
    pad_ok_ = pad.ok;
    if (pad.ok) {
      if (!pad_init_) { pad_init_ = true; prev_ = pad.buttons; }
      const uint16_t down = uint16_t(pad.buttons & ~prev_);
      prev_ = pad.buttons;
      const int stick = pad.ly > 16000 ? -1 : pad.ly < -16000 ? 1 : 0;  // stick up = list up
      if (stick != stick_dir_) { stick_dir_ = stick; if (stick) { move_ = stick; stick_next_ = now_ + std::chrono::milliseconds(380); } }
      else if (stick && now_ >= stick_next_) { move_ = stick; stick_next_ = now_ + std::chrono::milliseconds(140); }
      if (down & kPadDown) move_ = 1;
      if (down & kPadUp) move_ = -1;
      if (down & kPadRight) side_ = 1;  // [mk9nav]
      if (down & kPadLeft) side_ = -1;
      if (down & kPadRB) tab_move = 1;
      if (down & kPadLB) tab_move = -1;
      if (down & kPadA) act_ = true;
      if (down & kPadX) {
        if (RowsTab() && !legacy_rows_) hide_key_ = true;  // [f1polish] Square / X: hide the pictures
        else decline_ = true;
      }
      if (down & (kPadB | kPadBack)) back = true;
      if ((down & kPadY) && REXCVAR_GET(online_panel_quit)) quit_key = true;
    }
    if (quit_key) {
      // first press asks, a second one within 4 s quits
      if (quit_ask_ && now_ - quit_since_ < std::chrono::seconds(4)) { QuitGameWindow(); closing_ = true; }
      else { quit_ask_ = true; quit_since_ = now_; }
    }
    if (quit_ask_ && now_ - quit_since_ >= std::chrono::seconds(4)) quit_ask_ = false;
    if (quit_ask_ && !quit_key && (move_ || act_)) quit_ask_ = false;  // anything else cancels the question
    // [f1v2] editing a value: left / right are its; up / down or Back leave the edit (Back does not close)
    if (editing_ && (move_ || back)) { editing_ = false; back = false; }
    if (back) closing_ = true;
    // [mk9nav] the tab bar has the focus: left / right switch tabs, down / A go back to the list
    if (on_tabs_) {
      if (side_) tab_move = side_;
      if (move_ > 0 || act_) on_tabs_ = false;
      move_ = 0;
      side_ = 0;
      act_ = decline_ = false;
    } else if (move_ < 0 && sel_ <= first_sel_) {
      on_tabs_ = true;  // up from the first row
      move_ = 0;
    } else if (side_ && !editing_ && !(legacy_rows_ && RowsTab())) {
      tab_move = side_;  // [f1v2] left / right switch tabs (an older title's settings rows keep them)
      side_ = 0;
    }
    if (tab_move) {
      const auto order = TabOrder();
      const int n = int(order.size());
      int at = int(std::find(order.begin(), order.end(), tab_) - order.begin());
      if (at >= n) at = 0;
      tab_ = order[(at + tab_move + n) % n]; sel_ = 0; scroll_ = 0; tab_since_ = now_;
      editing_ = false;
    }
    if (tab_ == 2) seen_notices_ = OnlineSocialNotices().size();  // [f1v2] notices are on ONLINE now
  }

  // ------------------------------------------------------------- header: NOBK.FRIENDS + profile card
  void DrawHeader() {
    const float s = s_;
    const float ty = 34.0f * s, big = 44.0f * s;
    const float title_end = left_ + 8.0f * s + DrawBrand(dl_, font_, big, ImVec2(left_ + 8.0f * s, ty), in_, true);
    const SocialMe me = OnlineSocialMe();
    if (me.name.empty()) return;
    const float r = 29.0f * s;
    const ImVec2 c(W_ - 36.0f * s - r + 300.0f * s * (1.0f - in_), ty + 24.0f * s);
    dl_->AddCircleFilled(c, r + 3.0f * s, Col(Th().ring, 0.9f * in_), 40);
    DrawAvatar(dl_, imgui_drawer(), c, r, me.name, me.avatar, 0, in_);
    std::string since;
    if (me.member_since > 0) {
      std::time_t tt = std::time_t(me.member_since);
      std::tm tmv{};
#if REX_PLATFORM_WIN32
      gmtime_s(&tmv, &tt);
#else
      gmtime_r(&tt, &tmv);
#endif
      char b[32];
      std::strftime(b, sizeof(b), "%b %Y", &tmv);
      since = b;
    }
    const std::string fr = std::to_string(me.friends) + (me.friends == 1 ? " friend" : " friends");
    const std::string pre = me.country.empty() ? "" : me.country + "  -  ";
    // the name card must never run into the wordmark: shorter line, then smaller text
    const float tx = c.x - r - 14.0f * s, room = tx - title_end - 24.0f * s;
    float ns = 27.0f * s, ss = 15.0f * s;
    auto TW = [&](float sz, const std::string& t) { return font_->CalcTextSizeA(sz, FLT_MAX, 0, t.c_str()).x; };
    std::string sub = pre + (since.empty() ? "" : "member since " + since + "  -  ") + fr;
    if (TW(ss, sub) > room) sub = pre + (since.empty() ? "" : "since " + since + "  -  ") + fr;
    if (TW(ss, sub) > room) sub = pre + fr;
    if (TW(ss, sub) > room && room > 0) ss *= room / TW(ss, sub);
    std::string nm = Upper(me.name);
    if (TW(ns, nm) > room && room > 0) ns = std::max(18.0f * s, ns * room / TW(ns, nm));
    dl_->AddText(font_, ns, ImVec2(tx - TW(ns, nm), c.y - ns * 0.62f), Col(Th().name, in_), nm.c_str());
    dl_->AddText(font_, ss, ImVec2(tx - TW(ss, sub), c.y + 9.0f * s), Col(Th().sub, in_), sub.c_str());
  }

  // ------------------------------------------------------------- tabs (LB / RB)
  // Logical tab ids: 0 friends, 1 achievements, 2 online, 4 party ([mk9], only when the title uses parties: MK9's
  // "Xbox LIVE Party"), 6 controller and 5 settings ([f1v2]: the title's rows); shown in this order. 3 (notices) is
  // gone: the notices and the patch notes are at the bottom of ONLINE.
  std::vector<int> TabOrder() const {
    std::vector<int> order = OnlineSocialPartyTab() ? std::vector<int>{0, 4, 1, 2} : std::vector<int>{0, 1, 2};
    if (has_controller_) order.push_back(6);  // [f1v2]
    if (g_settings.rows) order.push_back(5);  // [mk9settings]
    if (has_graphics_) order.push_back(7);    // [gfxtab]
    return order;
  }
  // the tabs that show the title's rows: 5 SETTINGS, 6 CONTROLLER, 7 GRAPHICS ([gfxtab])
  bool RowsTab() const { return tab_ == 5 || tab_ == 6 || tab_ == 7; }
  void DrawTabs() {
    const float s = s_;
    const auto order = TabOrder();
    const int nt = int(order.size());
    static const char* all_names[8] = {"FRIENDS", "ACHIEVEMENTS", "ONLINE", "NOTICES", "PARTY", "SETTINGS", "CONTROLLER", "GRAPHICS"};
    // [mk9tabs] Cinzel is wide: "ACHIEVEMENTS" shrank every label to ~8 px on a 1440p screen
    static const char* kombat_names[8] = {"FRIENDS", "AWARDS", "ONLINE", "NOTICES", "PARTY", "SETTINGS", "CONTROLLER", "GRAPHICS"};
    const float y = 112.0f * s, h = 42.0f * s, chip = 38.0f * s, sl = 12.0f * s;
    const float x0 = left_ + chip + 14.0f * s, x1 = W_ - chip - 14.0f * s;
    const float tw = (x1 - x0) / float(nt);
    const int all_badges[8] = {int(OnlineSocialPending().size()), 0,
                               int(OnlineSocialNotices().size()) - int(seen_notices_),  // [f1v2] notices: ONLINE
                               0, int(OnlineSocialPartyInvites().size()), 0, 0, 0};
    // one font size for all labels, shrunk until the longest fits its tab
    const PanelTheme& th = Th();
    ImFont* tf = SocialTitleFont();
    const char* const* label_set = th.kombat ? kombat_names : all_names;
    float fs = (th.kombat ? 19.0f : 17.0f) * s;
    for (int id : order) {
      const float avail = th.kombat ? tw - sl * 2.0f - 6.0f * s : tw - 4.0f * s - sl * 2.0f - 14.0f * s;
      const float w = tf->CalcTextSizeA(fs, FLT_MAX, 0, label_set[id]).x;
      if (w > avail) fs *= avail / w;
    }
    for (int k = 0; k < nt; ++k) {
      const int i = order[k];
      const char* const* names = label_set;
      const int* badges = all_badges;
      const ImVec2 a(x0 + k * tw + 2 * s, y), b(x0 + (k + 1) * tw - 2 * s, y + h);
      const bool on = i == tab_;
      ImVec2 q[4] = {ImVec2(a.x + sl, a.y), ImVec2(b.x, a.y), ImVec2(b.x - sl, b.y), ImVec2(a.x, b.y)};
      dl_->AddConvexPolyFilled(q, 4, on ? Col(th.tab_on, in_) : Col(th.tab_off, 0.88f * in_));
      if (th.kombat) dl_->AddPolyline(q, 4, on ? Col(th.tab_edge_on, in_) : Col(th.tab_edge_off, in_), ImDrawFlags_Closed, 1.5f * s);
      if (on) dl_->AddRectFilled(ImVec2(a.x + sl * 0.5f, b.y + 3.0f * s), ImVec2(b.x - sl * 0.5f, b.y + 6.0f * s), Col(th.tab_line, in_));
      if (on && on_tabs_) {  // [mk9nav] the tab bar has the focus: a bright frame on the tab
        const float g = 3.0f * s;
        ImVec2 o[4] = {ImVec2(a.x + sl - g, a.y - g), ImVec2(b.x + g, a.y - g), ImVec2(b.x - sl + g, b.y + g), ImVec2(a.x - g, b.y + g)};
        dl_->AddPolyline(o, 4, Col(255, 236, 170, in_ * (0.75f + 0.25f * std::sin(t_ * 6.0f))), ImDrawFlags_Closed, 2.5f * s);
      }
      ImVec2 ts = tf->CalcTextSizeA(fs, FLT_MAX, 0, names[i]);
      dl_->AddText(tf, fs, ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f),
                   on ? Col(th.tab_on_text, in_) : Col(th.tab_off_text, in_), names[i]);
      if (badges[i] > 0) {
        std::string n = std::to_string(badges[i]);
        ImVec2 bc(b.x - 6.0f * s, a.y - 2.0f * s);
        dl_->AddCircleFilled(bc, 10.0f * s, Col(14, 14, 16, in_), 20);
        dl_->AddCircleFilled(bc, 8.5f * s, Col(227, 25, 46, in_), 20);
        ImVec2 nt = font_->CalcTextSizeA(12.0f * s, FLT_MAX, 0, n.c_str());
        dl_->AddText(font_, 12.0f * s, ImVec2(bc.x - nt.x * 0.5f, bc.y - nt.y * 0.5f), Col(255, 255, 255, in_), n.c_str());
      }
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && io_->MousePos.x >= a.x && io_->MousePos.x < b.x &&
          io_->MousePos.y >= a.y && io_->MousePos.y < b.y && tab_ != i) {
        tab_ = i; sel_ = 0; scroll_ = 0; tab_since_ = now_; editing_ = false;
      }
    }
    // chips last, centred on the tab row, clear of the slanted ends
    const bool pad_names = pad_ok_ && !KbIcons();  // [mk9nav] "Button icons: Keyboard": Q / E
    DrawChip(ImVec2(left_, y + (h - 26.0f * s) * 0.5f), pad_names ? "LB" : "Q");
    DrawChip(ImVec2(W_ - chip - 4.0f * s, y + (h - 26.0f * s) * 0.5f), pad_names ? "RB" : "E");
  }
  void DrawChip(ImVec2 p, const char* txt) {
    const float s = s_;
    txt = PadName(txt);  // [mk9icons] L1 / R1 on a PlayStation controller
    ImVec2 ts = font_->CalcTextSizeA(14.0f * s, FLT_MAX, 0, txt);
    dl_->AddRectFilled(p, ImVec2(p.x + 38.0f * s, p.y + 26.0f * s), Col(Th().chip, in_), 6.0f * s);
    dl_->AddText(font_, 14.0f * s, ImVec2(p.x + (38.0f * s - ts.x) * 0.5f, p.y + (26.0f * s - ts.y) * 0.5f), Col(Th().chip_text, in_), txt);
  }

  // ------------------------------------------------------------- shared bar list
  // Draws rows [scroll_, ...) that fit; calls row(i, a, b, on, alpha). Returns nothing; handles mouse.
  template <typename F>
  void BarList(int count, float row_h, float sel_h, F&& row) {
    const float s = s_;
    if (move_ > 0) sel_ = std::min(sel_ + 1, count - 1);
    if (move_ < 0) sel_ = std::max(sel_ - 1, 0);
    // [f1v2] never below 0: down on an empty list made sel_ -1 (and scroll_ -1), and the first row that arrived later
    // (friends while the first poll is still on its way) was read at index -1
    sel_ = std::max(0, std::min(sel_, count - 1));
    scroll_ = std::max(0, scroll_);
    const float gap = 10.0f * s, top = list_top_, bottom = list_bottom_ > 0 ? list_bottom_ : H_ - 130.0f * s;
    const int fit = std::max(1, int((bottom - top) / (row_h + gap)));
    if (sel_ < scroll_) scroll_ = sel_;
    if (sel_ >= scroll_ + fit) scroll_ = sel_ - fit + 1;
    const float ts = std::chrono::duration<float>(now_ - tab_since_).count();
    float y = top;
    for (int i = scroll_; i < count && i < scroll_ + fit; ++i) {
      const bool on = i == sel_ && !on_tabs_;  // [mk9nav]
      const float h = on ? sel_h : row_h;
      const float slide = 300.0f * s * (1.0f - Smooth((std::min(t_, ts) - 0.03f * (i - scroll_)) / 0.25f));
      const ImVec2 a(W_ - bar_w_ - (on ? 34.0f * s : 0.0f) + slide, y), b(W_, y + h);
      if (io_->MousePos.x >= a.x && io_->MousePos.y >= a.y && io_->MousePos.y < b.y) {
        if (io_->MouseDelta.x != 0 || io_->MouseDelta.y != 0) { sel_ = i; on_tabs_ = false; }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && io_->MousePos.y > top) { sel_ = i; act_ = true; }
      }
      row(i, a, b, on);
      y += h + gap;
    }
    if (count > scroll_ + fit) {
      const char* more = "more below";
      float mw = font_->CalcTextSizeA(16.0f * s, FLT_MAX, 0, more).x;
      dl_->AddText(font_, 16.0f * s, ImVec2(W_ - 40 * s - mw, y), Col(170, 170, 176, in_), more);
    }
  }
  void PlainBar(ImVec2 a, ImVec2 b, bool on, float al) {
    const float sl = 26.0f * s_;
    const PanelTheme& th = Th();
    if (on) Bar(dl_, a, b, sl, Col(th.sel_top, in_), Col(th.sel_bottom, in_));
    else {
      Bar(dl_, a, b, sl, Col(th.bar_top, 0.93f * al), Col(th.bar_bottom, 0.93f * al));
      dl_->AddLine(ImVec2(a.x + sl, a.y), ImVec2(b.x, a.y), Col(th.bar_line, (th.kombat ? 0.3f : 0.16f) * al), 1.0f);
    }
  }
  void RightText(ImVec2 a, ImVec2 b, const std::string& txt, ImU32 c, float size = 19.0f) {
    const float rs = size * s_;
    float rw = font_->CalcTextSizeA(rs, FLT_MAX, 0, txt.c_str()).x;
    dl_->AddText(font_, rs, ImVec2(W_ - 34.0f * s_ - rw, (a.y + b.y) * 0.5f - rs * 0.5f), c, txt.c_str());
  }

  // ------------------------------------------------------------- tab 0: friends + invites
  int DrawFriends() {
    const float s = s_;
    struct Row { int kind; SocialInvite inv; SocialFriend f; };  // kind 0 = invite, 1 = friend
    std::vector<Row> rows;
    for (auto& inv : OnlineSocialPending()) rows.push_back({0, inv, {}});
    auto friends = OnlineSocialFriends();
    std::stable_sort(friends.begin(), friends.end(), [](const SocialFriend& a, const SocialFriend& b) {
      return (a.online ? (a.playing ? 1 : 0) : 2) < (b.online ? (b.playing ? 1 : 0) : 2);
    });
    for (auto& f : friends) {  // a friend who invited you shows once: as the red invite bar
      bool has_invite = std::any_of(rows.begin(), rows.end(), [&](const Row& x) { return x.kind == 0 && x.inv.from == f.name; });
      if (!has_invite) rows.push_back({1, {}, f});
    }
    const int n = int(rows.size());
    list_top_ = (host_ ? 176.0f : 214.0f) * s;
    if (sel_ >= n) sel_ = std::max(0, n - 1);
    sel_kind_ = n ? rows[sel_].kind : 1;
    if (!n) {
      const ImVec2 a(W_ - bar_w_, list_top_), b(W_, list_top_ + 62.0f * s);
      PlainBar(a, b, false, in_);
      dl_->AddText(font_, 22.0f * s, ImVec2(a.x + 50 * s, a.y + 20 * s), Col(220, 220, 225, in_),
                   OnlineSocialActive() ? "No friends yet - add friends on nobkonline.com"
                                        : "Offline - sign in to see your friends: SETTINGS > NOBK.Online");  // [f1offline]
    }
    BarList(n, 62.0f * s, 72.0f * s, [&](int i, ImVec2 a, ImVec2 b, bool on) {
      const Row& r = rows[i];
      const bool offline = r.kind == 1 && !r.f.online;
      const float al = in_ * (offline && !on ? 0.5f : 1.0f);
      ImU32 tc = Col(255, 255, 255, al), sc = Col(175, 175, 182, al);
      if (r.kind == 0) {
        Bar(dl_, a, b, 26.0f * s, Col(Th().inv_top, in_), Col(Th().inv_bottom, in_));
        if (on) dl_->AddRect(ImVec2(a.x + 13.0f * s, a.y), b, Th().kombat ? Col(Th().brand, in_) : Col(255, 255, 255, in_), 0, 0, 3.0f * s);
        sc = Col(255, 255, 255, in_);
      } else {
        PlainBar(a, b, on, al);
        if (on) { tc = SelText(in_); sc = SelSub(in_); }
      }
      const std::string name = r.kind == 0 ? r.inv.from : r.f.name;
      ImU32 dot = r.kind == 0 ? Col(61, 220, 132) : !r.f.online ? Col(120, 120, 126) : r.f.playing ? Col(245, 192, 75) : Col(61, 220, 132);
      const float ar = 23.0f * s * (on ? 1.08f : 1.0f);
      DrawAvatar(dl_, imgui_drawer(), ImVec2(a.x + 52.0f * s + ar, (a.y + b.y) * 0.5f), ar, name,
                 r.kind == 0 ? r.inv.avatar : r.f.avatar, dot, al);
      const float nx = a.x + 52.0f * s + ar * 2 + 18.0f * s, ns = (on ? 31.0f : 28.0f) * s;
      const std::string up = Upper(name);
      dl_->AddText(font_, ns, ImVec2(nx, (a.y + b.y) * 0.5f - ns * 0.55f), tc, up.c_str());
      if (r.kind == 1 && !r.f.country.empty()) {
        float nw = font_->CalcTextSizeA(ns, FLT_MAX, 0, up.c_str()).x;
        dl_->AddText(font_, 15.0f * s, ImVec2(nx + nw + 10 * s, (a.y + b.y) * 0.5f - 6 * s),
                     on ? Col(110, 110, 116, in_) : Col(140, 140, 148, al), r.f.country.c_str());
      }
      bool invited = false;
      if (r.kind == 1) {
        std::lock_guard<std::mutex> lock(g_invited_mutex);
        auto it = g_invited.find(r.f.name);
        invited = it != g_invited.end() && now_ - it->second < std::chrono::seconds(30);
      }
      std::string rt;
      if (r.kind == 0 && host_) rt = on ? "invited you  -  leave your lobby first to join" : "invited you to a game";
      else if (r.kind == 0) rt = on ? (pad_ok_ ? "invited you  -  A join  -  X decline" : "invited you  -  Enter to join") : "invited you to a game";
      else if (!r.f.online) rt = "Offline";
      else if (r.f.playing) rt = "In a game";
      else if (invited) rt = host_ ? "Invited" : "Joining...";
      else if (r.f.joinable && !host_) rt = on ? (pad_ok_ ? "A  -  join lobby" : "Enter  -  join lobby") : "Open lobby  -  join";
      else if (host_) rt = on ? (pad_ok_ ? "A  -  invite" : "Enter  -  invite") : "Online";
      else rt = "Online  -  in menus";
      RightText(a, b, rt, sc);
    });
    if (n && act_) {
      const Row& r = rows[sel_];
      if (r.kind == 0 && host_) {
        // 20 Oct (a player, 2 crashes): accepting an invite while hosting your own lobby
        // (Play a Friend, invite menu open) crashed the game right after XInviteGetAcceptedInfo
        // (write to 0x00100168). The invite stays open; it can be accepted after leaving the lobby.
        REXKRNL_INFO("[social] invite #{} not accepted: own lobby still open", r.inv.id);
      } else if (r.kind == 0) {
        OnlineSocialAccept(r.inv.id);
        closing_ = true;
      } else if (host_ && r.f.online && !r.f.playing) {
        bool again = false;
        {
          std::lock_guard<std::mutex> lock(g_invited_mutex);
          auto it = g_invited.find(r.f.name);
          again = it != g_invited.end() && now_ - it->second < std::chrono::seconds(30);
          if (!again) g_invited[r.f.name] = now_;
        }
        if (!again) OnlineSocialSendInvite({r.f.name});
        if (from_game_) closing_ = true;
      } else if (r.f.joinable && r.f.online && !r.f.playing) {
        bool again = false;
        {
          std::lock_guard<std::mutex> lock(g_invited_mutex);
          auto it = g_invited.find(r.f.name);
          again = it != g_invited.end() && now_ - it->second < std::chrono::seconds(10);
          if (!again) g_invited[r.f.name] = now_;
        }
        if (!again) OnlineSocialJoin(r.f.name);
        closing_ = true;
      }
    }
    if (n && decline_ && rows[sel_].kind == 0) OnlineSocialDecline(rows[sel_].inv.id);
    if (!host_) {
      const char* hint = "Join a friend's open lobby, or host one in the game to invite";
      float hw = font_->CalcTextSizeA(18.0f * s, FLT_MAX, 0, hint).x;
      dl_->AddText(font_, 18.0f * s, ImVec2(W_ - 34.0f * s - hw, 174.0f * s), Col(190, 190, 196, in_), hint);
    }
    return n;
  }

  // ------------------------------------------------------------- tab 1: achievements (was F7)
  int DrawAchievements() {
    const float s = s_;
    auto* ks = REX_KERNEL_STATE();
    if (!ks) return 0;
    auto& am = ks->achievements();
    auto list = am.ListAchievements();
    // unlocked first (newest first), then locked in the title's order
    std::vector<std::pair<rex::system::AchievementInfo, uint64_t>> rows;
    for (auto& a : list) rows.push_back({a, am.IsUnlocked(a.id) ? am.GetUnlockTime(a.id) : 0});
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
      if ((a.second != 0) != (b.second != 0)) return a.second != 0;
      return a.second > b.second;
    });
    int unlocked = 0;
    uint32_t score = 0, total = 0;
    for (auto& r : rows) { total += r.first.gamerscore; if (r.second) { ++unlocked; score += r.first.gamerscore; } }
    // fixed progress header above the list (the list scrolls under it, this stays)
    {
      const float x0 = W_ - bar_w_ + 34.0f * s, x1 = W_ - 30.0f * s, py = 170.0f * s;
      const float pct = rows.empty() ? 0.0f : float(unlocked) / float(rows.size());
      const std::string l1 = std::to_string(unlocked) + " / " + std::to_string(rows.size()) + "  UNLOCKED";
      const std::string pc = std::to_string(int(pct * 100.0f + 0.5f)) + "%";
      const float fs = 20.0f * s;
      dl_->AddText(font_, fs, ImVec2(x0, py), Col(255, 255, 255, in_), l1.c_str());
      const float l1w = font_->CalcTextSizeA(fs, FLT_MAX, 0, l1.c_str()).x;
      dl_->AddText(font_, fs, ImVec2(x0 + l1w + 14.0f * s, py), Col(227, 25, 46, in_), pc.c_str());
      (void)score; (void)total;   // [nogs] owner 28 Nov: no gamerscore ("G") in the panel
      const ImVec2 pa(x0, py + 31.0f * s), pb(x1, py + 39.0f * s);
      dl_->AddRectFilled(pa, pb, Col(255, 255, 255, 0.14f * in_), 4.0f * s);
      if (pct > 0.0f)
        dl_->AddRectFilled(pa, ImVec2(pa.x + std::max((pb.x - pa.x) * pct, 8.0f * s), pb.y), Col(227, 25, 46, in_), 4.0f * s);
      list_top_ = py + 56.0f * s;
    }
    if (!icons_ && imgui_drawer() && imgui_drawer()->immediate_drawer() && ks->emulator())
      icons_ = std::make_unique<rex::ui::AchievementIconCache>(imgui_drawer()->immediate_drawer(), const_cast<Runtime*>(ks->emulator()));
    BarList(int(rows.size()), 62.0f * s, 70.0f * s, [&](int i, ImVec2 a, ImVec2 b, bool on) {
      const auto& info = rows[i].first;
      const bool got = rows[i].second != 0;
      const float al = in_ * (got || on ? 1.0f : 0.55f);
      PlainBar(a, b, on, al);
      const float ic = 40.0f * s;
      const ImVec2 ia(a.x + 50.0f * s, (a.y + b.y - ic) * 0.5f), ib(ia.x + ic, ia.y + ic);
      rex::ui::ImmediateTexture* tex = icons_ ? icons_->GetIcon(info) : nullptr;
      if (tex) dl_->AddImageRounded(reinterpret_cast<ImTextureID>(tex), ia, ib, ImVec2(0, 0), ImVec2(1, 1),
                                    got ? Col(255, 255, 255, al) : Col(110, 110, 110, al), 6.0f * s);
      else dl_->AddRectFilled(ia, ib, got ? Col(245, 192, 75, al) : Col(60, 60, 64, al), 6.0f * s);
      const ImU32 tc = on ? SelText(in_) : Col(255, 255, 255, al);
      const ImU32 dc = on ? SelDim(in_, 85, 85, 90) : Col(160, 160, 168, al);
      const float tx = ib.x + 16.0f * s;
      dl_->PushClipRect(ImVec2(tx, a.y), ImVec2(W_ - 190.0f * s, b.y), true);
      dl_->AddText(font_, 22.0f * s, ImVec2(tx, (a.y + b.y) * 0.5f - 22.0f * s), tc, Upper(info.label).c_str());
      const std::string& d = got || info.unachieved_description.empty() ? info.description : info.unachieved_description;
      dl_->AddText(font_, 15.0f * s, ImVec2(tx, (a.y + b.y) * 0.5f + 3.0f * s), dc, d.c_str());
      dl_->PopClipRect();
      std::string rt;   // [nogs] the unlock date, or "locked" (no gamerscore)
      if (got) {
        // FILETIME -> date
        const int64_t unix_t = int64_t(rows[i].second / 10000000ULL) - 11644473600LL;
        std::time_t tt = std::time_t(unix_t);
        std::tm tmv{};
#if REX_PLATFORM_WIN32
        localtime_s(&tmv, &tt);
#else
        localtime_r(&tt, &tmv);
#endif
        char buf[24];
        std::strftime(buf, sizeof(buf), "%d %b", &tmv);
        rt = buf;
      } else {
        rt = "locked";
      }
      RightText(a, b, rt, on ? SelSub(in_) : dc, 17.0f);
    });
    if (rows.empty()) {
      const ImVec2 a(W_ - bar_w_, list_top_), b(W_, list_top_ + 62.0f * s);
      PlainBar(a, b, false, in_);
      dl_->AddText(font_, 20.0f * s, ImVec2(a.x + 50 * s, a.y + 20 * s), Col(220, 220, 225, in_), "No achievements in this game");
    }
    return int(rows.size());
  }

  // ------------------------------------------------------------- tab 2: online (server + my ranked line)
  int DrawServer() {
    const float s = s_;
    const SocialServer sv = OnlineSocialServer();
    const SocialStats me = OnlineSocialStats();
    const float x0 = W_ - bar_w_ + 34.0f * s, x1 = W_ - 30.0f * s, y0 = 178.0f * s;
    const ImU32 dim = Col(170, 170, 178, in_), white = Col(255, 255, 255, in_);
    auto TW = [&](float sz, const std::string& t) { return font_->CalcTextSizeA(sz, FLT_MAX, 0, t.c_str()).x; };
    auto TH = [&](float sz) { return font_->CalcTextSizeA(sz, FLT_MAX, 0, "N").y; };
    // centred text, shrunk to max_w when it would not fit
    auto Center = [&](float cx, float y, float sz, const std::string& t, ImU32 c, float max_w = 0.0f) {
      if (max_w > 0.0f) { const float w = TW(sz, t); if (w > max_w) sz *= max_w / w; }
      dl_->AddText(font_, sz, ImVec2(cx - TW(sz, t) * 0.5f, y), c, t.c_str());
    };
    auto Panel = [&](ImVec2 a, ImVec2 b, float sl) {
      Bar(dl_, a, b, sl, Col(24, 24, 27, 0.94f * in_), Col(14, 14, 16, 0.94f * in_));
      dl_->AddLine(ImVec2(a.x + sl, a.y), ImVec2(b.x, a.y), Col(255, 255, 255, 0.16f * in_), 1.0f);
    };
    // four tiles
    const float gap = 10.0f * s, tw = (x1 - x0 - gap * 3) * 0.25f, th = 104.0f * s, tsl = 10.0f * s;
    struct Tile { std::string v; const char* l; bool green; };
    const Tile tiles[4] = {
        {sv.have ? std::to_string(sv.online) : "-", "ONLINE NOW", true},
        {sv.have ? std::to_string(sv.searching) : "-", "SEARCHING", false},
        {sv.have ? std::to_string(sv.live) : "-", "LIVE GAMES", false},
        {sv.ping_ms >= 0 ? std::to_string(sv.ping_ms) + " ms" : "-", "YOUR PING", sv.ping_ms >= 0 && sv.ping_ms < 90},
    };
    for (int i = 0; i < 4; ++i) {
      const ImVec2 a(x0 + i * (tw + gap), y0), b(a.x + tw, a.y + th);
      Panel(a, b, tsl);
      const float cx = (a.x + tsl * 0.5f + b.x) * 0.5f;
      Center(cx, a.y + 16.0f * s, 46.0f * s, tiles[i].v, tiles[i].green ? Col(61, 220, 132, in_) : white, tw - 24.0f * s);
      Center(cx, b.y - 30.0f * s, 15.0f * s, tiles[i].l, dim, tw - 18.0f * s);
    }
    // my ranked line ([f1v2] a short bar until the first ranked game)
    const float yy = y0 + th + 14.0f * s, yh = (me.have ? 238.0f : 72.0f) * s;
    {
      const ImVec2 a(x0, yy), b(x1, yy + yh);
      Panel(a, b, 16.0f * s);
      const float cx = (a.x + 8.0f * s + b.x) * 0.5f;
      if (!me.have) {
        Center(cx, a.y + 12.0f * s, 14.0f * s, "YOU  -  RANKED", dim);
        Center(cx, a.y + 34.0f * s, 21.0f * s, "Play a Ranked Match to get on the leaderboard", Col(225, 225, 230, in_),
               b.x - a.x - 60.0f * s);
      } else {
        Center(cx, a.y + 16.0f * s, 16.0f * s, "YOU  -  RANKED", dim);
        // three equal columns: MMR | rank | W-D-L, value and label centred in each
        const float cl = a.x + 16.0f * s, cw = (b.x - cl) / 3.0f;
        const std::string wdl = std::to_string(me.won) + " - " + std::to_string(me.drawn) + " - " + std::to_string(me.lost);
        const std::string rank_v = me.rank > 0 ? "#" + std::to_string(me.rank) : "-";
        const std::string rank_l = me.rank > 0 ? "OF " + std::to_string(me.of)
                                               : "PLACEMENT: " + std::to_string(me.placement_left) +
                                                     (me.placement_left == 1 ? " GAME LEFT" : " GAMES LEFT");
        const std::string vals[3] = {std::to_string(me.rating), rank_v, wdl};
        const std::string labs[3] = {"WINS", rank_l, "W - D - L"};
        for (int i = 0; i < 3; ++i) {
          const float ccx = cl + cw * (i + 0.5f);
          Center(ccx, a.y + 46.0f * s, 56.0f * s, vals[i], i == 1 && me.rank <= 0 ? Col(160, 160, 168, in_) : white, cw - 26.0f * s);
          Center(ccx, a.y + 114.0f * s, 14.0f * s, labs[i], dim, cw - 18.0f * s);
          if (i) dl_->AddLine(ImVec2(cl + cw * i, a.y + 52.0f * s), ImVec2(cl + cw * i, a.y + 128.0f * s), Col(255, 255, 255, 0.10f * in_), 1.0f);
        }
        // last 5, centred as one group
        const float ry = a.y + 150.0f * s, cs = 34.0f * s, cg = 8.0f * s, ls = 15.0f * s;
        const std::string lab = "LAST 5";
        const std::string none = "no ranked games yet";
        const int n5 = int(me.last5.size());
        const float boxes = n5 ? n5 * cs + (n5 - 1) * cg : TW(17.0f * s, none);
        float gx = cx - (TW(ls, lab) + 16.0f * s + boxes) * 0.5f;
        dl_->AddText(font_, ls, ImVec2(gx, ry + (cs - TH(ls)) * 0.5f), dim, lab.c_str());
        gx += TW(ls, lab) + 16.0f * s;
        for (char c : me.last5) {
          const ImU32 bg = c == 'W' ? Col(47, 191, 115, in_) : c == 'L' ? Col(200, 35, 58, in_) : Col(107, 107, 115, in_);
          dl_->AddRectFilled(ImVec2(gx, ry), ImVec2(gx + cs, ry + cs), bg, 5.0f * s);
          const char t[2] = {c, 0};
          ImVec2 ts = font_->CalcTextSizeA(19.0f * s, FLT_MAX, 0, t);
          dl_->AddText(font_, 19.0f * s, ImVec2(gx + (cs - ts.x) * 0.5f, ry + (cs - ts.y) * 0.5f), white, t);
          gx += cs + cg;
        }
        if (!n5) dl_->AddText(font_, 17.0f * s, ImVec2(gx, ry + (cs - TH(17.0f * s)) * 0.5f), Col(160, 160, 168, in_), none.c_str());
        if (me.streak >= 2)
          Center(cx, ry + cs + 12.0f * s, 17.0f * s, std::to_string(me.streak) + " wins in a row", Col(245, 192, 75, in_));
      }
    }
    // [f1v2] bottom up: the patch notes, above them the latest notice from NOBK, then the players list in the room left
    float bottom = H_ - 128.0f * s;
    const ImU32 gold = Col(Th().brand, in_);
    if (g_settings.patch_notes) {
      std::vector<std::string> notes_lines;
      const std::string all = g_settings.patch_notes();
      size_t p0 = 0;
      while (p0 < all.size() && notes_lines.size() < 4) {
        size_t e = all.find('\n', p0);
        std::string l = all.substr(p0, e == std::string::npos ? std::string::npos : e - p0);
        p0 = e == std::string::npos ? all.size() : e + 1;
        if (l.empty()) continue;
        if (notes_lines.empty()) { notes_lines.push_back(l); continue; }  // the first line: the title ("v2026.11.27")
        for (auto& w : WrapText(font_, 17.0f * s, "-  " + l, x1 - x0 - 70.0f * s, 2))
          if (notes_lines.size() < 5) notes_lines.push_back(w);
      }
      if (!notes_lines.empty()) {
        const float lh = 22.0f * s, h = 40.0f * s + (notes_lines.size() - 1) * lh + 10.0f * s;
        const ImVec2 a(x0, bottom - h), b(x1, bottom);
        Panel(a, b, 14.0f * s);
        ImFont* tf = SocialTitleFont();
        const std::string head = "PATCH NOTES  -  " + notes_lines[0];
        dl_->AddText(tf, 16.0f * s, ImVec2(a.x + 30.0f * s, a.y + 10.0f * s), gold, head.c_str());
        for (size_t k = 1; k < notes_lines.size(); ++k)
          dl_->AddText(font_, 17.0f * s, ImVec2(a.x + 30.0f * s, a.y + 36.0f * s + (k - 1) * lh), Col(225, 218, 205, in_),
                       notes_lines[k].c_str());
        bottom = a.y - 10.0f * s;
      }
    }
    auto notes = OnlineSocialNotices();
    auto it = std::find_if(notes.begin(), notes.end(), [](const SocialNoticeLog& n) { return n.kind == 0; });
    if (it != notes.end()) {
      const float fs = 19.0f * s;
      const auto lines = WrapText(font_, fs, it->text, x1 - x0 - 70.0f * s, 2);
      const float h = 36.0f * s + lines.size() * 23.0f * s + 8.0f * s;
      const ImVec2 a(x0, bottom - h), b(x1, bottom);
      Bar(dl_, a, b, 14.0f * s, Col(232, 36, 56, in_), Col(170, 14, 30, in_));
      const float cx = (a.x + 7.0f * s + b.x) * 0.5f;
      Center(cx, a.y + 10.0f * s, 14.0f * s, "NOTICE FROM NOBK", Col(255, 255, 255, 0.85f * in_));
      for (size_t k = 0; k < lines.size(); ++k) Center(cx, a.y + 32.0f * s + k * 23.0f * s, fs, lines[k], white);
      bottom = a.y - 10.0f * s;
    }
    // players online now (server "O" lines): a dot by state, the name, what they are doing
    float py = yy + yh + 18.0f * s;
    if (sv.have && bottom - py > 70.0f * s) {
      ImFont* tf = SocialTitleFont();
      dl_->AddText(tf, 16.0f * s, ImVec2(x0 + 6.0f * s, py), gold, "PLAYERS ONLINE");
      py += 28.0f * s;
      const float rh = 36.0f * s, rg = 5.0f * s;
      const int fit = std::max(0, int((bottom - py + rg) / (rh + rg)));
      const std::string myname = OnlineSocialMe().name;
      const int total = int(sv.players.size());
      if (!total) {
        dl_->AddText(font_, 18.0f * s, ImVec2(x0 + 6.0f * s, py + 4.0f * s), dim, "Nobody else is on right now.");
      }
      const int show = total > fit ? std::max(0, fit - 1) : total;  // the last slot says how many more
      for (int i = 0; i < show; ++i) {
        const SocialPlayer& pl = sv.players[i];
        const ImVec2 a(x0, py), b(x1, py + rh);
        Bar(dl_, a, b, 10.0f * s, Col(28, 24, 22, 0.92f * in_), Col(18, 15, 14, 0.92f * in_));
        const ImU32 dot = pl.state == 2 ? Col(227, 25, 46, in_) : pl.state == 1 ? Col(245, 192, 75, in_)
                        : pl.state == 3 ? Col(90, 160, 255, in_) : Col(61, 220, 132, in_);
        const float cy = (a.y + b.y) * 0.5f;
        if (pl.state == 1) dl_->AddCircle(ImVec2(a.x + 30.0f * s, cy), (7.0f + 3.0f * (0.5f + 0.5f * std::sin(t_ * 5.0f))) * s,
                                          Col(245, 192, 75, 0.5f * in_), 20, 1.5f * s);  // searching: a soft ping
        dl_->AddCircleFilled(ImVec2(a.x + 30.0f * s, cy), 6.0f * s, dot, 16);
        const bool mine = pl.name == myname;
        const std::string nm = Upper(pl.name) + (mine ? "  (YOU)" : "");
        dl_->AddText(font_, 20.0f * s, ImVec2(a.x + 48.0f * s, cy - 11.0f * s), mine ? gold : white, nm.c_str());
        std::string what = pl.state == 2 ? (pl.opponent.empty() ? "In a match" : "In a match vs " + pl.opponent)
                         : pl.state == 1 ? "Searching for a match" : pl.state == 3 ? "Hosting a lobby" : "In the menus";
        RightText(a, b, what, dim, 17.0f);
        py += rh + rg;
      }
      if (show < total) {
        const std::string more = "+ " + std::to_string(total - show) + " more online";
        dl_->AddText(font_, 17.0f * s, ImVec2(x0 + 48.0f * s, py + 6.0f * s), dim, more.c_str());
      }
    }
    return 0;
  }

  // ------------------------------------------------------------- tab 3: notices
  int DrawNotices() {
    const float s = s_;
    auto notes = OnlineSocialNotices();
    list_top_ = 176.0f * s;
    if (notes.empty()) {
      const ImVec2 a(W_ - bar_w_, list_top_), b(W_, list_top_ + 62.0f * s);
      PlainBar(a, b, false, in_);
      dl_->AddText(font_, 20.0f * s, ImVec2(a.x + 50 * s, a.y + 20 * s), Col(220, 220, 225, in_), "No notices yet");
      return 0;
    }
    const int64_t nowt = int64_t(std::time(nullptr));
    // the selected notice opens to its full text (wrapped); the others show one line with "..."
    const float text_w = (W_ - 150.0f * s) - (W_ - bar_w_ - 34.0f * s + 70.0f * s + 32.0f * s);
    const int cur = std::clamp(sel_, 0, int(notes.size()) - 1);
    const int sel_lines = int(WrapText(font_, 19.0f * s, notes[cur].text, text_w, 6).size());
    const float sel_h = std::max(70.0f * s, 40.0f * s + sel_lines * 23.0f * s + 10.0f * s);
    BarList(int(notes.size()), 62.0f * s, sel_h, [&](int i, ImVec2 a, ImVec2 b, bool on) {
      const auto& n = notes[i];
      PlainBar(a, b, on, in_);
      const ImU32 accent = n.kind == 0 ? Col(245, 192, 75, in_) : Col(150, 150, 158, in_);
      const ImVec2 c(a.x + 70.0f * s, (a.y + b.y) * 0.5f);
      dl_->AddCircleFilled(ImVec2(c.x, on ? a.y + 35.0f * s : c.y), 18.0f * s, accent, 30);
      const char* g = n.kind == 0 ? "!" : "x";
      ImVec2 gs = font_->CalcTextSizeA(24.0f * s, FLT_MAX, 0, g);
      dl_->AddText(font_, 24.0f * s, ImVec2(c.x - gs.x * 0.5f, (on ? a.y + 35.0f * s : c.y) - gs.y * 0.5f), Col(30, 22, 6, in_), g);
      dl_->PushClipRect(ImVec2(c.x + 30 * s, a.y), ImVec2(W_ - 150.0f * s, b.y), true);
      dl_->AddText(font_, 13.0f * s, ImVec2(c.x + 32 * s, a.y + 10 * s), on ? SelDim(in_, 120, 120, 126) : Col(160, 160, 168, in_),
                   n.kind == 0 ? "NOBK.FRIENDS" : "INVITE");
      const float tw = (W_ - 150.0f * s) - (c.x + 32 * s);
      const auto lines = WrapText(font_, on ? 19.0f * s : 20.0f * s, n.text, tw, on ? 6 : 1);
      for (size_t k = 0; k < lines.size(); ++k)
        dl_->AddText(font_, on ? 19.0f * s : 20.0f * s, ImVec2(c.x + 32 * s, a.y + 28 * s + k * 23.0f * s),
                     on ? SelText(in_) : Col(255, 255, 255, in_), lines[k].c_str());
      dl_->PopClipRect();
      const int64_t ago = std::max<int64_t>(0, nowt - n.at);
      std::string rt = ago < 60 ? "now" : ago < 3600 ? std::to_string(ago / 60) + " min ago" : std::to_string(ago / 3600) + " h ago";
      RightText(a, b, rt, on ? SelSub(in_) : Col(160, 160, 168, in_), 16.0f);
    });
    return int(notes.size());
  }

  // ------------------------------------------------------------- tab 5: settings ([mk9settings], rows from the title)
  // [f1v2] also tab 6, CONTROLLER (which = 1): the rows whose tab is 1. Section headings take a slot of their own in
  // the list and are skipped by the selection. A value row (edit) is selected with Enter / A: a glowing frame and
  // < value > arrows, left / right change it, Enter / A or Back / B goes back to the rows.
  int DrawSettings(int which) {
    const float s = s_;
    struct Entry { int row; bool head; };  // row: index in rows_ (what activate() gets)
    std::vector<Entry> list;
    for (int i = 0; i < int(rows_.size()); ++i) {
      if (rows_[i].tab != which) continue;
      if (!rows_[i].section.empty()) list.push_back({i, true});
      list.push_back({i, false});
    }
    list_top_ = 176.0f * s;
    const int n = int(list.size());
    auto selectable = [&](int k) { return k >= 0 && k < n && !list[k].head; };
    first_sel_ = 0;
    while (first_sel_ < n && !selectable(first_sel_)) ++first_sel_;
    if (sel_ >= n) sel_ = std::max(0, n - 1);
    if (move_) {  // move here (not in BarList): skip the headings
      int k = sel_ + move_;
      while (k >= 0 && k < n && !selectable(k)) k += move_;
      if (selectable(k)) sel_ = k;
      move_ = 0;
    }
    if (!selectable(sel_)) {
      int k = sel_;
      while (k < n && !selectable(k)) ++k;
      if (k >= n) { k = sel_; while (k >= 0 && !selectable(k)) --k; }
      sel_ = std::max(0, k);
    }
    const bool any = n && selectable(sel_);
    const SocialSettingRow* cur = any ? &rows_[list[sel_].row] : nullptr;
    if (cur && !cur->edit) editing_ = false;
    if (cur && g_settings.activate) {
      const int row = list[sel_].row;
      if (cur->edit) {
        if (act_) { editing_ = !editing_; edit_since_ = now_; }
        else if (editing_ && side_) {
          if (g_settings.activate(row, 2 * side_)) closing_ = true;
          changed_since_ = now_;
          change_dir_ = side_;
        }
      } else if (act_ || decline_ || (legacy_rows_ && side_)) {
        if (g_settings.activate(row, act_ ? 1 : decline_ ? -1 : 2 * side_)) closing_ = true;  // [mk9nav] +-2
      }
    }
    // [mk9panel] room for the selected row's description under the list (3 lines), so the two never overlap
    const float hs = 19.0f * s, hl = 24.0f * s, hint_h = 3 * hl + 22.0f * s, hint_bottom = H_ - 122.0f * s;
    list_bottom_ = hint_bottom - hint_h - 30.0f * s;  // (and "more below" in the gap)
    const PanelTheme& th = Th();
    // [pitbox] selected row on red: white name, yellow value (others: dark name, dark red value)
    const ImU32 on_value = PitBox() ? Col(th.brand, in_) : Broadcast() ? Col(11, 42, 99, in_) : Col(122, 16, 16, in_);   // [euro2008] dark blue
    BarList(n, 58.0f * s, 64.0f * s, [&](int i, ImVec2 a, ImVec2 b, bool on) {
      const auto& r = rows_[list[i].row];
      if (list[i].head) {  // section heading: gold caps on a thin line, no bar
        ImFont* tf = SocialTitleFont();
        const float fs = 19.0f * s;
        const std::string h = Upper(r.section);
        const float y = b.y - fs - 8.0f * s;
        dl_->AddText(tf, fs, ImVec2(a.x + 46.0f * s, y), Col(th.brand, in_), h.c_str());
        const float hw = tf->CalcTextSizeA(fs, FLT_MAX, 0, h.c_str()).x;
        dl_->AddLine(ImVec2(a.x + 58.0f * s + hw, y + fs * 0.55f), ImVec2(W_ - 30.0f * s, y + fs * 0.55f),
                     Col(th.brand, 0.35f * in_), 1.0f);
        return;
      }
      if (r.child) a.x += 44.0f * s;  // a sub-setting: indented under its row
      const bool ed = on && editing_;
      if (ed) {
        // [f1v2] editing: a dark bar in a pulsing gold frame, a soft glow around it
        const float sl = 26.0f * s;
        Bar(dl_, a, b, sl, Col(48, 32, 16, in_), Col(30, 20, 10, in_));
        const float pulse = 0.65f + 0.35f * std::sin(t_ * 6.0f);
        const float pop = 1.0f - Smooth(std::chrono::duration<float>(now_ - edit_since_).count() / 0.18f);
        for (int g = 3; g >= 0; --g) {
          const float o = (g * 3.0f + pop * 6.0f) * s;
          ImVec2 q[4] = {ImVec2(a.x + sl - o, a.y - o), ImVec2(b.x + o, a.y - o), ImVec2(b.x + o, b.y + o), ImVec2(a.x - o, b.y + o)};
          dl_->AddPolyline(q, 4, Col(Accent(), (g ? 0.10f : 0.95f) * pulse * in_), ImDrawFlags_Closed, (g ? 3.0f : 2.5f) * s);
        }
      } else {
        PlainBar(a, b, on, in_);
      }
      const float fs = ((on ? 24.0f : 22.0f) - (r.child ? 2.0f : 0.0f)) * s;
      const ImU32 lc = ed ? Col(255, 240, 205, in_) : on ? SelText(in_) : Col(th.name, r.child ? 0.85f * in_ : in_);
      float lx = a.x + 46.0f * s;
      if (r.child) {  // a small gold chevron before a sub-setting's name
        const float cy = (a.y + b.y) * 0.5f, cs = 6.0f * s;
        dl_->AddTriangleFilled(ImVec2(lx - 18.0f * s, cy - cs), ImVec2(lx - 18.0f * s + cs * 1.3f, cy), ImVec2(lx - 18.0f * s, cy + cs),
                               on && !ed ? on_value : Col(th.brand, 0.8f * in_));
      }
      dl_->AddText(font_, fs, ImVec2(lx, (a.y + b.y) * 0.5f - fs * 0.55f), lc, r.label.c_str());
      if (r.value.empty()) return;
      if (!ed) {
        RightText(a, b, r.value, on ? on_value : Col(th.brand, in_), on ? 21.0f : 20.0f);
        return;
      }
      // < value >: the value nudges toward the arrow pressed, the arrow flashes
      const float vs = 22.0f * s, as = 9.0f * s, gap = 16.0f * s;
      const float k = 1.0f - Smooth(std::chrono::duration<float>(now_ - changed_since_).count() / 0.20f);
      const float vw = font_->CalcTextSizeA(vs, FLT_MAX, 0, r.value.c_str()).x;
      const float right = W_ - 34.0f * s, cy = (a.y + b.y) * 0.5f;
      const float vx = right - as * 1.6f - gap - vw + change_dir_ * k * 6.0f * s;
      dl_->AddText(font_, vs, ImVec2(vx, cy - vs * 0.55f), Col(255, 255, 255, in_), r.value.c_str());
      const float rx = right - as * 1.6f, lx2 = right - as * 1.6f - gap * 2.0f - vw - as * 1.6f;
      const ImU32 gold = Col(Accent(), in_), hot = Col(255, 255, 255, in_);
      dl_->AddTriangleFilled(ImVec2(rx, cy - as), ImVec2(rx + as * 1.6f, cy), ImVec2(rx, cy + as), change_dir_ > 0 && k > 0 ? hot : gold);
      dl_->AddTriangleFilled(ImVec2(lx2 + as * 1.6f, cy - as), ImVec2(lx2, cy), ImVec2(lx2 + as * 1.6f, cy + as),
                             change_dir_ < 0 && k > 0 ? hot : gold);
    });
    list_bottom_ = 0;
    // what the selected row does: on a dark bar of its own above the key hints, light text
    if (cur && !cur->hint.empty()) {
      const float hw = bar_w_ - 110.0f * s;
      const auto lines = WrapText(font_, hs, cur->hint, hw, 3);
      const ImVec2 a(W_ - bar_w_ + 10.0f * s, hint_bottom - hint_h), b(W_, hint_bottom);
      Bar(dl_, a, b, 22.0f * s, Col(14, 10, 8, 0.94f * in_), Col(8, 6, 5, 0.94f * in_));
      dl_->AddLine(ImVec2(a.x + 22.0f * s, a.y), ImVec2(b.x, a.y), Col(th.brand, 0.35f * in_), 1.0f);
      float y = a.y + (hint_h - lines.size() * hl) * 0.5f;
      for (const auto& l : lines) {
        dl_->AddText(font_, hs, ImVec2(a.x + 44.0f * s, y), Col(236, 226, 210, in_), l.c_str());
        y += hl;
      }
    }
    // [f1polish] H / X: hide the pictures (and show them again) to see the setting on the game itself
    if (hide_key_) g_previews_hidden = !g_previews_hidden.load();
    if (cur && !g_previews_hidden && !cur->images.empty()) DrawCompare(*cur);
    else if (cur && !g_previews_hidden && !cur->image.empty()) DrawPreview(*cur);
    has_picture_ = cur && (!cur->images.empty() || !cur->image.empty());
    sel_edit_ = cur && cur->edit;
    return n;
  }

  // [f1polish] all of a row's pictures left of the panel, one under the other (owner, 27 Nov: side by side they were
  // too small to tell apart), as big as the screen's height allows; each with its value in a chip on the picture, the
  // current value in a gold frame
  void DrawCompare(const SocialSettingRow& r) {
    const float s = s_;
    const int n = int(r.images.size());
    const float room = W_ - bar_w_ - 60.0f * s;
    if (room < 300.0f * s || !n) return;
    const float gap = 12.0f * s, pad = 8.0f * s, head = 30.0f * s;
    const float top = 24.0f * s + head, bottom = H_ - 24.0f * s;
    float h = (bottom - top - gap * (n - 1)) / n;
    float w = h * 16.0f / 9.0f;
    if (w > room - 40.0f * s) { w = room - 40.0f * s; h = w * 9.0f / 16.0f; }
    const float sx = W_ - bar_w_ - 34.0f * s - w;  // right edge where the single pictures sit (owner: same line)
    const float total_h = n * h + (n - 1) * gap;
    const float sy = top + (bottom - top - total_h) * 0.5f;
    dl_->AddRectFilled(ImVec2(sx - pad, sy - pad - head), ImVec2(sx + w + pad, sy + total_h + pad), Col(8, 6, 5, 0.9f * in_), 12.0f * s);
    dl_->AddText(SocialTitleFont(), 18.0f * s, ImVec2(sx + 4.0f * s, sy - head + 2.0f * s), Col(Th().brand, in_), Upper(r.label).c_str());
    for (int i = 0; i < n; ++i) {
      const float x = sx, y = sy + i * (h + gap);
      const std::string& label = i < int(r.image_labels.size()) ? r.image_labels[i] : std::string();
      const bool current = !label.empty() && label == r.value;
      if (const auto* p = g_previews.Get(imgui_drawer(), r.images[i])) {
        float iw = w, ih = w * float(p->h) / float(p->w);
        if (ih > h) { ih = h; iw = h * float(p->w) / float(p->h); }
        const float ix = x + (w - iw) * 0.5f, iy = y + (h - ih) * 0.5f;
        dl_->AddImageRounded(reinterpret_cast<ImTextureID>(p->tex.get()), ImVec2(ix, iy), ImVec2(ix + iw, iy + ih), ImVec2(0, 0),
                             ImVec2(1, 1), Col(255, 255, 255, in_), 6.0f * s);
      } else {
        dl_->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), Col(30, 24, 20, in_), 6.0f * s);
      }
      if (current)
        dl_->AddRect(ImVec2(x - 3.0f * s, y - 3.0f * s), ImVec2(x + w + 3.0f * s, y + h + 3.0f * s), Col(Accent(), in_), 8.0f * s, 0,
                     3.0f * s);
      // the value in a dark chip on the picture's top left
      const float fs = 22.0f * s;
      const std::string t = current ? label + "  (now)" : label;
      const float tw = font_->CalcTextSizeA(fs, FLT_MAX, 0, t.c_str()).x;
      const ImVec2 ca(x + 10.0f * s, y + 10.0f * s), cb(x + 10.0f * s + tw + 20.0f * s, y + 10.0f * s + fs + 12.0f * s);
      dl_->AddRectFilled(ca, cb, Col(8, 6, 5, 0.85f * in_), 6.0f * s);
      dl_->AddText(font_, fs, ImVec2(ca.x + 10.0f * s, ca.y + 6.0f * s), current ? Col(Accent(), in_) : Col(240, 232, 218, in_),
                   t.c_str());
    }
  }

  // [mk9preview] the selected row's picture left of the panel, over the game: framed, with "LABEL: value" under it
  void DrawPreview(const SocialSettingRow& r) {
    const float s = s_;
    const auto* p = g_previews.Get(imgui_drawer(), r.image);
    if (!p) return;
    const float room = W_ - bar_w_ - 70.0f * s;
    if (room < 260.0f * s) return;
    const float w = std::min(room, 720.0f * s), h = w * float(p->h) / float(p->w);
    const float cap = 40.0f * s, pad = 8.0f * s;
    const float x = W_ - bar_w_ - 34.0f * s - w;
    const float y = std::max(176.0f * s, (H_ - h - cap) * 0.5f);
    dl_->AddRectFilled(ImVec2(x - pad, y - pad), ImVec2(x + w + pad, y + h + cap + pad), Col(8, 6, 5, 0.92f * in_), 10.0f * s);
    dl_->AddRect(ImVec2(x - pad, y - pad), ImVec2(x + w + pad, y + h + cap + pad), Col(Th().brand, 0.55f * in_), 10.0f * s, 0,
                 1.5f * s);
    dl_->AddImageRounded(reinterpret_cast<ImTextureID>(p->tex.get()), ImVec2(x, y), ImVec2(x + w, y + h), ImVec2(0, 0),
                         ImVec2(1, 1), Col(255, 255, 255, in_), 6.0f * s);
    const std::string text = Upper(r.label) + ":  " + r.value;
    const float fs = 20.0f * s;
    dl_->AddText(font_, fs, ImVec2(x + 4.0f * s, y + h + (cap - fs) * 0.5f), Col(236, 226, 210, in_), text.c_str());
  }

  // ------------------------------------------------------------- tab 4: party ([mk9], no voice)
  // Rows: party invites to me (red, A join / X decline), the members (leader first; my own row: A leave;
  // the leader's view of a member: X remove), then online friends not in the party (A invite).
  int DrawParty() {
    const float s = s_;
    struct Row { int kind; SocialPartyInvite inv; SocialPartyMember m; SocialFriend f; };  // 0 invite, 1 member, 2 friend, 3 bring party
    std::vector<Row> rows;
    for (auto& pi : OnlineSocialPartyInvites()) rows.push_back({0, pi, {}, {}});
    auto party = OnlineSocialParty();
    // hosting a lobby with a party: one row that sends game invites to every member (like the console's
    // "invite party"; the title's own Back button in its lobby does the same through XamPartySendGameInvites)
    if (host_ && party.size() >= 2) rows.push_back({3, {}, {}, {}});
    std::stable_sort(party.begin(), party.end(), [](const SocialPartyMember& a, const SocialPartyMember& b) { return a.leader > b.leader; });
    const std::string me = OnlineSocialMe().name;
    bool i_lead = false;
    for (auto& m : party) {
      rows.push_back({1, {}, m, {}});
      if (m.leader && m.name == me) i_lead = true;
    }
    for (auto& f : OnlineSocialFriends()) {
      if (!f.online) continue;
      if (std::any_of(party.begin(), party.end(), [&](const SocialPartyMember& m) { return m.name == f.name; })) continue;
      rows.push_back({2, {}, {}, f});
    }
    // header: party size or how to start one
    {
      std::string head = !OnlineSocialActive() ? std::string("PARTY  -  offline")  // [f1offline]
                       : party.size() >= 2 ? "PARTY  -  " + std::to_string(party.size()) + " / 8" + (i_lead ? "  -  you lead" : "")
                       : party.size() == 1 ? "PARTY  -  waiting for your friends to join"
                                           : "No party yet  -  invite an online friend below";
      const float fs = 18.0f * s;
      float hw = font_->CalcTextSizeA(fs, FLT_MAX, 0, head.c_str()).x;
      dl_->AddText(font_, fs, ImVec2(W_ - 34.0f * s - hw, 174.0f * s), Col(190, 190, 196, in_), head.c_str());
    }
    list_top_ = 214.0f * s;
    const int n = int(rows.size());
    if (sel_ >= n) sel_ = std::max(0, n - 1);
    party_a_ = party_x_ = nullptr;
    if (!n) {
      const ImVec2 a(W_ - bar_w_, list_top_), b(W_, list_top_ + 62.0f * s);
      PlainBar(a, b, false, in_);
      dl_->AddText(font_, 22.0f * s, ImVec2(a.x + 50 * s, a.y + 20 * s), Col(220, 220, 225, in_),
                   OnlineSocialActive() ? "No friends online right now"
                                        : "Offline - sign in for parties: SETTINGS > NOBK.Online");  // [f1offline]
      return 0;
    }
    BarList(n, 62.0f * s, 72.0f * s, [&](int i, ImVec2 a, ImVec2 b, bool on) {
      const Row& r = rows[i];
      ImU32 tc = Col(255, 255, 255, in_), sc = Col(175, 175, 182, in_);
      if (r.kind == 3) {
        PlainBar(a, b, on, in_);
        const float fs = (on ? 27.0f : 25.0f) * s;
        dl_->AddText(font_, fs, ImVec2(a.x + 52.0f * s, (a.y + b.y) * 0.5f - fs * 0.55f),
                     on ? SelText(in_) : Col(255, 255, 255, in_), "INVITE YOUR PARTY TO THIS LOBBY");
        RightText(a, b, std::to_string(party.size() - 1) + (party.size() == 2 ? " member" : " members"),
                  on ? SelSub(in_) : Col(175, 175, 182, in_));
        if (on) party_a_ = "invite party";
        return;
      }
      if (r.kind == 0) {
        Bar(dl_, a, b, 26.0f * s, Col(Th().inv_top, in_), Col(Th().inv_bottom, in_));
        if (on) dl_->AddRect(ImVec2(a.x + 13.0f * s, a.y), b, Th().kombat ? Col(Th().brand, in_) : Col(255, 255, 255, in_), 0, 0, 3.0f * s);
        sc = Col(255, 255, 255, in_);
      } else {
        PlainBar(a, b, on, in_);
        if (on) { tc = SelText(in_); sc = SelSub(in_); }
      }
      const std::string name = r.kind == 0 ? r.inv.from : r.kind == 1 ? r.m.name : r.f.name;
      const std::string av = r.kind == 0 ? r.inv.avatar : r.kind == 1 ? r.m.avatar : r.f.avatar;
      const int st = r.kind == 1 ? r.m.state : r.kind == 2 ? (r.f.playing ? 2 : 1) : 1;
      const ImU32 dot = st == 0 ? Col(120, 120, 126) : st == 2 ? Col(245, 192, 75) : Col(61, 220, 132);
      const float ar = 23.0f * s * (on ? 1.08f : 1.0f);
      DrawAvatar(dl_, imgui_drawer(), ImVec2(a.x + 52.0f * s + ar, (a.y + b.y) * 0.5f), ar, name, av, dot, in_);
      const float nx = a.x + 52.0f * s + ar * 2 + 18.0f * s, ns = (on ? 31.0f : 28.0f) * s;
      std::string up = Upper(name);
      dl_->AddText(font_, ns, ImVec2(nx, (a.y + b.y) * 0.5f - ns * 0.55f), tc, up.c_str());
      if (r.kind == 1 && r.m.leader) {
        float nw = font_->CalcTextSizeA(ns, FLT_MAX, 0, up.c_str()).x;
        dl_->AddText(font_, 15.0f * s, ImVec2(nx + nw + 10 * s, (a.y + b.y) * 0.5f - 6 * s), Col(245, 192, 75, in_), "LEADER");
      }
      std::string rt;
      if (r.kind == 0) rt = "invited you to a party";
      else if (r.kind == 1 && r.m.name == me) rt = "You";
      else if (r.kind == 1) rt = st == 0 ? "Offline" : st == 2 ? "In a game" : "In the menus";
      else rt = r.f.playing ? "In a game  -  invite" : "Online  -  invite";
      RightText(a, b, rt, sc);
      if (on) {
        if (r.kind == 0) { party_a_ = "join party"; party_x_ = "decline"; }
        else if (r.kind == 1 && r.m.name == me) party_a_ = "leave party";
        else if (r.kind == 1 && i_lead) party_x_ = "remove";
        else if (r.kind == 2) party_a_ = "invite to party";
      }
    });
    const Row& r = rows[sel_];
    if (act_) {
      if (r.kind == 0) OnlineSocialPartyAnswer(r.inv.id, true);
      else if (r.kind == 3) {
        std::vector<std::string> names;
        for (auto& m : party)
          if (m.name != me && m.state != 0) names.push_back(m.name);
        if (!names.empty()) OnlineSocialSendInvite(names);
        {
          std::lock_guard<std::mutex> lock(g_invited_mutex);
          for (auto& n : names) g_invited[n] = now_;
        }
        if (from_game_) closing_ = true;
      }
      else if (r.kind == 1 && r.m.name == me) OnlineSocialPartyLeave();
      else if (r.kind == 2) {
        bool again = false;
        {
          std::lock_guard<std::mutex> lock(g_invited_mutex);
          auto it = g_invited.find("party:" + r.f.name);
          again = it != g_invited.end() && now_ - it->second < std::chrono::seconds(30);
          if (!again) g_invited["party:" + r.f.name] = now_;
        }
        if (!again) OnlineSocialPartyInvite(r.f.name);
      }
      OnlineSocialPoll();
    }
    if (decline_) {
      if (r.kind == 0) OnlineSocialPartyAnswer(r.inv.id, false);
      else if (r.kind == 1 && i_lead && r.m.name != me) OnlineSocialPartyKick(r.m.name);
      OnlineSocialPoll();
    }
    return n;
  }

  // ------------------------------------------------------------- key hints (right-aligned as one group)
  void DrawHints() {
    const float s = s_;
    const bool pad_ok_ = this->pad_ok_ && !KbIcons();  // [mk9nav] "Button icons: Keyboard": the keyboard's keys
    const bool inv_sel = tab_ == 0 && sel_kind_ == 0;
    std::vector<std::pair<const char*, const char*>> keys;
    if (RowsTab() && !legacy_rows_) {  // [f1v2] value rows: Enter selects, left / right change
      if (editing_) {
        keys.push_back({pad_ok_ ? "DPAD" : "Left Right", "change"});
        keys.push_back({pad_ok_ ? "A" : "Enter", "done"});
        if (has_picture_) keys.push_back({pad_ok_ ? "X" : "H", g_previews_hidden ? "show pictures" : "hide pictures"});
      } else {
        keys.push_back({pad_ok_ ? "A" : "Enter", sel_edit_ ? "select" : "OK"});
        if (has_picture_) keys.push_back({pad_ok_ ? "X" : "H", g_previews_hidden ? "show pictures" : "hide pictures"});
        keys.push_back({pad_ok_ ? "LB RB" : "Q E", "tabs"});
        keys.push_back({pad_ok_ ? "B" : "F1", "close"});
      }
    } else if (RowsTab()) {  // [mk9settings]
      keys.push_back({pad_ok_ ? "A" : "Enter", "change"});
      keys.push_back({pad_ok_ ? "X" : "Del", "back"});
      keys.push_back({pad_ok_ ? "LB RB" : "Q E", "tabs"});
      keys.push_back({pad_ok_ ? "B" : "F1", "close"});
    } else if (tab_ == 4) {  // [mk9] party: the selected row says what A / X do
      if (party_a_) keys.push_back({pad_ok_ ? "A" : "Enter", party_a_});
      if (party_x_) keys.push_back({pad_ok_ ? "X" : "Del", party_x_});
      keys.push_back({pad_ok_ ? "LB RB" : "Q E", "tabs"});
      keys.push_back({pad_ok_ ? "B" : "F1", "close"});
    } else if (pad_ok_) {
      if (tab_ == 0) keys.push_back({"A", inv_sel ? "join" : "invite"});
      if (inv_sel) keys.push_back({"X", "decline"});
      keys.push_back({"LB RB", "tabs"});
      keys.push_back({"B", "close"});
    } else {
      if (tab_ == 0) keys.push_back({"Enter", inv_sel ? "join" : "invite"});
      if (inv_sel) keys.push_back({"Del", "decline"});
      keys.push_back({"Q E", "tabs"});
      keys.push_back({"F1", "close"});
    }
    if (REXCVAR_GET(online_panel_quit) && !editing_) keys.insert(keys.end() - 1, {pad_ok_ ? "Y" : "F4", "quit game"});
    if (quit_ask_) {
      // red confirmation bar above the key hints
      const char* q = !pad_ok_ ? "QUIT THE GAME?  PRESS F4 AGAIN"
                      : PsIcons() ? "QUIT THE GAME?  PRESS TRIANGLE AGAIN" : "QUIT THE GAME?  PRESS Y AGAIN";
      const float fs = 24.0f * s;
      const ImVec2 a(W_ - bar_w_, H_ - 160.0f * s), b(W_, H_ - 108.0f * s);
      Bar(dl_, a, b, 20.0f * s, Col(232, 36, 56, in_), Col(170, 14, 30, in_));
      const float qw = font_->CalcTextSizeA(fs, FLT_MAX, 0, q).x;
      dl_->AddText(font_, fs, ImVec2(W_ - 40.0f * s - qw, (a.y + b.y) * 0.5f - fs * 0.5f), Col(255, 255, 255, in_), q);
    }
    float total = -22.0f * s;
    for (auto& k : keys) total += KeyWidth(s, k.first, k.second);
    float kx = W_ - 34.0f * s - total;
    const float ky = H_ - 92.0f * s;
    for (auto& k : keys) kx += DrawKey(dl_, ImVec2(kx, ky), s, k.first, k.second, in_);
  }

  bool host_ = false, from_game_ = false, closing_ = false;
  int tab_ = 0, sel_ = 0, scroll_ = 0, move_ = 0, sel_kind_ = 1;
  int side_ = 0;          // [mk9nav] left (-1) / right (+1) this frame
  bool on_tabs_ = false;  // [mk9nav] the tab bar has the focus (up from the first row)
  // [f1v2] the title's rows this frame; a value being edited; the first row that can be selected (after a heading)
  std::vector<SocialSettingRow> rows_;
  bool legacy_rows_ = true, has_controller_ = false, has_graphics_ = false, editing_ = false, sel_edit_ = false;
  bool hide_key_ = false, has_picture_ = false;  // [f1polish]
  int first_sel_ = 0, change_dir_ = 0;
  std::chrono::steady_clock::time_point edit_since_, changed_since_;
  float list_bottom_ = 0;          // [mk9panel] BarList's bottom edge when a tab needs room under it (0: the default)
  bool quit_ask_ = false;          // [mk9] quit asked once, waiting for the second press
  std::chrono::steady_clock::time_point quit_since_;
  const char* party_a_ = nullptr;  // [mk9] party tab: what A / X do on the selected row
  const char* party_x_ = nullptr;
  bool act_ = false, decline_ = false;
  size_t seen_notices_ = 0;
  bool pad_ok_ = false, pad_init_ = false;
  uint16_t prev_ = 0;
  int stick_dir_ = 0;
  std::chrono::steady_clock::time_point opened_, now_, stick_next_, tab_since_;
  float s_ = 1, in_ = 1, t_ = 0, W_ = 0, H_ = 0, bar_w_ = 0, left_ = 0, list_top_ = 176;
  ImDrawList* dl_ = nullptr;
  ImFont* font_ = nullptr;
  ImGuiIO* io_ = nullptr;
  std::unique_ptr<rex::ui::AchievementIconCache> icons_;
};

// ---------------------------------------------------------------- invite notification (top right, 10 s)
class InviteToast : public rex::ui::ImGuiDialog {
 public:
  explicit InviteToast(rex::ui::ImGuiDrawer* d) : rex::ui::ImGuiDialog(d) {}
  struct Item {
    uint32_t id = 0;   // invite id, or 0x80000000 | notice id
    int kind = 0;      // 0 invite, 1 notice from NOBK, 2 invite declined
    std::string who, avatar, text;
  };
  static std::mutex mutex;
  static std::deque<Item> queue;
  static InviteToast* instance;  // UI thread only

  void OnDraw(ImGuiIO& io) override {
    Item cur;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (queue.empty()) { instance = nullptr; Close(); return; }
      cur = queue.front();
      if (started_ && cur.id != shown_id_) started_ = false;  // the shown one was answered
      shown_id_ = cur.id;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!started_) {
      started_ = true;
      since_ = now;
      // long notices stay longer: 10 s, +1 s per 20 characters over 60, at most 18 s
      total_ = cur.kind == 0 ? 10.0f : std::min(18.0f, 10.0f + std::max(0.0f, float(cur.text.size()) - 60.0f) / 20.0f);
      PlayInviteSound();
    }
    const float kTotal = total_;
    const float age = std::chrono::duration<float>(now - since_).count();
    if (age > kTotal) {
      std::lock_guard<std::mutex> lock(mutex);
      if (!queue.empty()) queue.pop_front();
      started_ = false;
      return;
    }
    const float s = std::clamp(io.DisplaySize.y / 1080.0f, 0.7f, 2.5f);
    const float in = Smooth(age / 0.3f), out = 1.0f - Smooth((age - (kTotal - 0.35f)) / 0.35f);
    const float alpha = in * out;
    ImFont* font = SocialFont();
    const float w = 470.0f * s;
    const float r = 31.0f * s;
    const float text_w = w - (22 * s + r * 2 + 16 * s) - 12 * s;
    const std::vector<std::string> lines = cur.kind == 0
        ? std::vector<std::string>{cur.who + " invited you to a game"}
        : WrapText(font, 19.0f * s, cur.text, text_w, 5);
    const float h = cur.kind == 0 ? 104.0f * s : std::max(104.0f * s, 40.0f * s + lines.size() * 23.0f * s + 14.0f * s);
    const float x1 = io.DisplaySize.x - 28.0f * s + (1.0f - in) * (w + 40 * s);
    const ImVec2 a(x1 - w, 28.0f * s), b(x1, 28.0f * s + h);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(a.x + 4 * s, a.y + 6 * s), ImVec2(b.x + 4 * s, b.y + 6 * s), Col(0, 0, 0, 0.35f * alpha), 14 * s);
    dl->AddRectFilled(a, b, Col(18, 18, 22, 0.95f * alpha), 14 * s);
    dl->AddRect(a, b, Col(255, 255, 255, 0.12f * alpha), 14 * s, 0, 1.0f);
    dl->AddRectFilled(a, ImVec2(a.x + 5 * s, b.y), Col(227, 25, 46, alpha), 14 * s, ImDrawFlags_RoundCornersLeft);
    const ImU32 accent = cur.kind == 0 ? Col(227, 25, 46, alpha) : cur.kind == 1 ? Col(245, 192, 75, alpha) : Col(150, 150, 158, alpha);
    const ImVec2 ac(a.x + 22 * s + r, cur.kind == 0 ? (a.y + b.y) * 0.5f : a.y + 20 * s + r);
    if (cur.kind == 1) {
      dl->AddCircleFilled(ac, r, accent, 40);
      ImVec2 ts = font->CalcTextSizeA(r * 1.3f, FLT_MAX, 0, "!");
      dl->AddText(font, r * 1.3f, ImVec2(ac.x - ts.x * 0.5f, ac.y - ts.y * 0.5f), Col(42, 29, 5, alpha), "!");
    } else {
      DrawAvatar(dl, imgui_drawer(), ac, r, cur.who, cur.avatar, cur.kind == 0 ? Col(61, 220, 132) : 0, alpha);
    }
    const float tx = a.x + 22 * s + r * 2 + 16 * s;
    const char* title = cur.kind == 0 ? "GAME INVITE" : cur.kind == 1 ? "NOBK.FRIENDS NOTICE" : "INVITE";
    dl->AddText(font, 15.0f * s, ImVec2(tx, a.y + 16 * s), accent, title);
    dl->PushClipRect(ImVec2(tx, a.y), ImVec2(b.x - 12 * s, b.y), true);
    if (cur.kind == 0)
      dl->AddText(font, 22.0f * s, ImVec2(tx, a.y + 36 * s), Col(255, 255, 255, alpha), lines[0].c_str());
    else
      for (size_t k = 0; k < lines.size(); ++k)
        dl->AddText(font, 19.0f * s, ImVec2(tx, a.y + 38 * s + k * 23.0f * s), Col(255, 255, 255, alpha), lines[k].c_str());
    dl->PopClipRect();
    if (cur.kind == 0)
      DrawKey(dl, ImVec2(tx, a.y + 67 * s), s * 0.9f, ReadPads().ok ? "hold BACK" : "F1", "to answer", alpha);
    const float left = 1.0f - age / kTotal;
    dl->AddRectFilled(ImVec2(a.x + 6 * s, b.y - 4 * s), ImVec2(a.x + 6 * s + (w - 12 * s) * std::max(0.0f, left), b.y - 1 * s),
                      accent, 2 * s);
  }

 private:
  float total_ = 10.0f;
  bool started_ = false;
  uint32_t shown_id_ = 0;
  std::chrono::steady_clock::time_point since_;
};
std::mutex InviteToast::mutex;
std::deque<InviteToast::Item> InviteToast::queue;
InviteToast* InviteToast::instance = nullptr;

// ---------------------------------------------------------------- "F1 NOBK.FRIENDS" strip (menus)
// Shown for 3 s after sign-in, 8 s when a friend comes online, and while an invite waits;
// never while the panel is open or during an online game. Bottom centre, small.
namespace friendstrip {
std::atomic<int64_t> until_ms{0};
std::atomic<int> online{0}, invites{0};
inline int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace friendstrip

class FriendsStrip : public rex::ui::ImGuiDialog {
 public:
  explicit FriendsStrip(rex::ui::ImGuiDrawer* d) : rex::ui::ImGuiDialog(d) {}
  static FriendsStrip* instance;  // UI thread only

  void OnDraw(ImGuiIO& io) override {
    const int64_t now = friendstrip::NowMs();
    const bool want = now < friendstrip::until_ms.load() && !g_panel_open && !OnlineSocialInGame();
    alpha_ = std::clamp(alpha_ + (want ? 1.0f : -1.0f) * io.DeltaTime / 0.3f, 0.0f, 1.0f);
    if (!want && alpha_ <= 0.0f) { instance = nullptr; Close(); return; }
    const float s = std::clamp(io.DisplaySize.y / 1080.0f, 0.7f, 2.5f), al = Smooth(alpha_);
    ImFont* f = SocialFont();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const int on = friendstrip::online.load(), inv = friendstrip::invites.load();
    const std::string on_t = std::to_string(on) + (on == 1 ? " friend online" : " friends online");
    const std::string inv_t = std::to_string(inv) + (inv == 1 ? " invite" : " invites");
    const char* pad_t = "Controller: hold Back";
    const float h = 62.0f * s, ks = 22.0f * s, ts = 24.0f * s, ss = 20.0f * s, ps = 18.0f * s;
    auto W = [&](float sz, const char* t) { return f->CalcTextSizeA(sz, FLT_MAX, 0, t).x; };
    const float key_w = W(ks, "F1") + 26.0f * s;
    const float title_w = DrawBrand(dl, f, ts, ImVec2(0, 0), al, false, false);
    const float on_w = 18.0f * s + W(ss, on_t.c_str());
    const float inv_w = inv > 0 ? W(ss, inv_t.c_str()) + 26.0f * s : 0.0f;
    const float gap = 20.0f * s;
    const float total = 12.0f * s + key_w + gap + title_w + gap + 1.0f + gap + on_w + (inv > 0 ? gap + inv_w : 0.0f) + gap + W(ps, pad_t) + 26.0f * s;
    const float x0 = (io.DisplaySize.x - total) * 0.5f, y0 = io.DisplaySize.y - 40.0f * s - h + (1.0f - al) * 20.0f * s;
    dl->AddRectFilled(ImVec2(x0, y0 + 6 * s), ImVec2(x0 + total, y0 + h + 6 * s), Col(0, 0, 0, 0.30f * al), h * 0.5f);
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + total, y0 + h), Col(12, 12, 15, 0.88f * al), h * 0.5f);
    dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + total, y0 + h), Col(255, 255, 255, 0.14f * al), h * 0.5f, 0, 1.0f);
    float x = x0 + 12.0f * s;
    const float cy = y0 + h * 0.5f;
    // key cap
    const float kh = 42.0f * s;
    dl->AddRectFilled(ImVec2(x, cy - kh * 0.5f + 4 * s), ImVec2(x + key_w, cy + kh * 0.5f + 4 * s), Col(85, 85, 90, al), 9.0f * s);
    dl->AddRectFilled(ImVec2(x, cy - kh * 0.5f), ImVec2(x + key_w, cy + kh * 0.5f), Col(236, 236, 240, al), 9.0f * s);
    const ImVec2 kt = f->CalcTextSizeA(ks, FLT_MAX, 0, "F1");
    dl->AddText(f, ks, ImVec2(x + (key_w - kt.x) * 0.5f, cy - kt.y * 0.5f), Col(17, 17, 17, al), "F1");
    x += key_w + gap;
    const float ty = cy - f->CalcTextSizeA(ts, FLT_MAX, 0, "N").y * 0.5f;
    x += DrawBrand(dl, f, ts, ImVec2(x, ty), al, false) + gap;
    dl->AddLine(ImVec2(x, cy - 14 * s), ImVec2(x, cy + 14 * s), Col(255, 255, 255, 0.2f * al), 1.0f);
    x += 1.0f + gap;
    dl->AddCircleFilled(ImVec2(x + 6 * s, cy), 6.0f * s, on > 0 ? Col(61, 220, 132, al) : Col(120, 120, 126, al), 16);
    x += 18.0f * s;
    const float sy = cy - f->CalcTextSizeA(ss, FLT_MAX, 0, "N").y * 0.5f;
    dl->AddText(f, ss, ImVec2(x, sy), Col(220, 220, 224, al), on_t.c_str());
    x += W(ss, on_t.c_str());
    if (inv > 0) {
      x += gap;
      dl->AddRectFilled(ImVec2(x, cy - 16 * s), ImVec2(x + inv_w, cy + 16 * s), Col(227, 25, 46, al), 16.0f * s);
      dl->AddText(f, ss, ImVec2(x + 13.0f * s, sy), Col(255, 255, 255, al), inv_t.c_str());
      x += inv_w;
    }
    x += gap;
    dl->AddText(f, ps, ImVec2(x, cy - f->CalcTextSizeA(ps, FLT_MAX, 0, "N").y * 0.5f), Col(168, 168, 176, al), pad_t);
  }

 private:
  float alpha_ = 0.0f;
};
FriendsStrip* FriendsStrip::instance = nullptr;

// ---------------------------------------------------------------- ranked result card (bottom)
class ResultCard : public rex::ui::ImGuiDialog {
 public:
  explicit ResultCard(rex::ui::ImGuiDrawer* d, const SocialResult& r) : rex::ui::ImGuiDialog(d), r_(r),
      since_(std::chrono::steady_clock::now()) {}
  static ResultCard* instance;  // UI thread only

  void OnDraw(ImGuiIO& io) override {
    const float kTotal = 10.0f;
    const float age = std::chrono::duration<float>(std::chrono::steady_clock::now() - since_).count();
    if (age > kTotal) { instance = nullptr; Close(); return; }
    const float s = std::clamp(io.DisplaySize.y / 1080.0f, 0.7f, 2.5f);
    const float al = Smooth(age / 0.35f) * (1.0f - Smooth((age - (kTotal - 0.4f)) / 0.4f));
    ImFont* f = SocialFont();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float w = 960.0f * s, hh = 46.0f * s, bh = 132.0f * s;
    const bool foot = (r_.streak >= 2 && r_.bonus > 0) || r_.rank_after > 1 || r_.rank_after == 0;
    const float fh = foot ? 52.0f * s : 0.0f, h = hh + bh + fh;
    const float x0 = (io.DisplaySize.x - w) * 0.5f, y0 = io.DisplaySize.y - 56.0f * s - h + (1.0f - al) * 24.0f * s;
    const ImVec2 a(x0, y0), b(x0 + w, y0 + h);
    dl->AddRectFilled(ImVec2(a.x, a.y + 10 * s), ImVec2(b.x, b.y + 10 * s), Col(0, 0, 0, 0.40f * al), 16 * s);
    dl->AddRectFilled(a, b, Col(14, 14, 18, 0.96f * al), 16 * s);
    dl->AddRect(a, b, Col(255, 255, 255, 0.12f * al), 16 * s, 0, 1.0f);
    // header
    dl->AddRectFilled(a, ImVec2(b.x, a.y + hh), Col(255, 255, 255, 0.04f * al), 16 * s, ImDrawFlags_RoundCornersTop);
    dl->AddLine(ImVec2(a.x, a.y + hh), ImVec2(b.x, a.y + hh), Col(255, 255, 255, 0.08f * al), 1.0f);
    float x = a.x + 26 * s;
    const float hs = 20.0f * s, hy = a.y + (hh - f->CalcTextSizeA(hs, FLT_MAX, 0, "N").y) * 0.5f;
    auto put = [&](const char* t, ImU32 c, float sz) { dl->AddText(f, sz, ImVec2(x, hy), c, t); x += f->CalcTextSizeA(sz, FLT_MAX, 0, t).x; };
    x += DrawBrand(dl, f, hs, ImVec2(x, hy), al, false);
    put("   -  RANKED RESULT", Col(168, 168, 176, al), hs);
    const char* site = "counted on nobkonline.com";
    dl->AddText(f, 17.0f * s, ImVec2(b.x - 26 * s - f->CalcTextSizeA(17.0f * s, FLT_MAX, 0, site).x, hy + 2 * s), Col(168, 168, 176, al), site);
    // two halves
    const SocialMe me = OnlineSocialMe();
    const char opp_res = r_.result == 'W' ? 'L' : r_.result == 'L' ? 'W' : 'D';
    Half(dl, f, s, al, ImVec2(a.x, a.y + hh), w * 0.5f, bh, me.name, me.avatar, r_.result, r_.delta, r_.before, r_.after,
         r_.rank_before, r_.rank_after);
    dl->AddLine(ImVec2(a.x + w * 0.5f, a.y + hh + 14 * s), ImVec2(a.x + w * 0.5f, a.y + hh + bh - 14 * s), Col(255, 255, 255, 0.08f * al), 1.0f);
    Half(dl, f, s, al, ImVec2(a.x + w * 0.5f, a.y + hh), w * 0.5f, bh, r_.opponent, "", opp_res, r_.opp_delta, r_.opp_before,
         r_.opp_after, r_.opp_rank_before, r_.opp_rank_after);
    // footer: streak bonus, next rank
    if (foot) {
      const float fy = a.y + hh + bh;
      dl->AddLine(ImVec2(a.x, fy), ImVec2(b.x, fy), Col(255, 255, 255, 0.08f * al), 1.0f);
      const float fs = 19.0f * s, ty = fy + (fh - f->CalcTextSizeA(fs, FLT_MAX, 0, "N").y) * 0.5f;
      float fx = a.x + 26 * s;
      if (r_.streak >= 2 && r_.bonus > 0) {
        const ImVec2 c(fx + 9 * s, fy + fh * 0.5f);   // lightning bolt
        ImVec2 bolt[6] = {ImVec2(c.x + 2 * s, c.y - 11 * s), ImVec2(c.x - 6 * s, c.y + 2 * s), ImVec2(c.x, c.y + 2 * s),
                          ImVec2(c.x - 2 * s, c.y + 11 * s), ImVec2(c.x + 6 * s, c.y - 2 * s), ImVec2(c.x, c.y - 2 * s)};
        dl->AddPolyline(bolt, 6, Col(245, 192, 75, al), ImDrawFlags_Closed, 2.2f * s);
        fx += 28 * s;
        const std::string t = std::to_string(r_.streak) + " wins in a row  -  +" + std::to_string(r_.bonus) + " bonus";
        dl->AddText(f, fs, ImVec2(fx, ty), Col(245, 192, 75, al), t.c_str());
        fx += f->CalcTextSizeA(fs, FLT_MAX, 0, t.c_str()).x + 30 * s;
      }
      std::string nt;
      if (r_.rank_after > 1 && r_.to_next > 0) nt = std::to_string(r_.to_next) + " MMR to rank #" + std::to_string(r_.rank_after - 1);
      else if (r_.rank_after == 1) nt = "You are #1";
      else if (r_.rank_after == 0) nt = "Placement games: rank after 5 ranked games";
      if (!nt.empty())
        dl->AddText(f, fs, ImVec2(b.x - 26 * s - f->CalcTextSizeA(fs, FLT_MAX, 0, nt.c_str()).x, ty), Col(200, 200, 206, al), nt.c_str());
    }
  }

 private:
  void Half(ImDrawList* dl, ImFont* f, float s, float al, ImVec2 a, float w, float h, const std::string& name,
            const std::string& avatar, char res, int delta, int before, int after, int rb, int ra) {
    const float r = 38.0f * s;
    const ImVec2 c(a.x + 30 * s + r, a.y + h * 0.5f);
    const ImU32 rc = res == 'W' ? Col(61, 220, 132, al) : res == 'L' ? Col(255, 107, 120, al) : Col(200, 200, 206, al);
    DrawAvatar(dl, imgui_drawer(), c, r, name, avatar, res == 'W' ? Col(61, 220, 132) : 0, al);
    const float tx = c.x + r + 20 * s;
    const std::string up = Upper(name);
    dl->AddText(f, 26.0f * s, ImVec2(tx, a.y + 16 * s), Col(255, 255, 255, al), up.c_str());
    const char* rt = res == 'W' ? "WIN" : res == 'L' ? "LOSS" : "DRAW";
    dl->AddText(f, 17.0f * s, ImVec2(tx + f->CalcTextSizeA(26.0f * s, FLT_MAX, 0, up.c_str()).x + 12 * s, a.y + 23 * s), rc, rt);
    const std::string d = (delta > 0 ? "+" : "") + std::to_string(delta);
    dl->AddText(f, 46.0f * s, ImVec2(tx, a.y + 44 * s), rc, d.c_str());
    std::string line = std::to_string(before) + " -> " + std::to_string(after);
    if (ra > 0) line += "   -   " + (rb > 0 ? "#" + std::to_string(rb) + " -> " : std::string()) + "#" + std::to_string(ra);
    dl->AddText(f, 17.0f * s, ImVec2(tx, a.y + h - 32 * s), Col(200, 200, 206, al), line.c_str());
  }

  SocialResult r_;
  std::chrono::steady_clock::time_point since_;
};
ResultCard* ResultCard::instance = nullptr;

static void PushToast(InviteToast::Item item) {
  {
    std::lock_guard<std::mutex> lock(InviteToast::mutex);
    if (InviteToast::queue.size() >= 3) return;  // never a wall of notifications
    InviteToast::queue.push_back(std::move(item));
  }
  const Runtime* emulator = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
  ui::ImGuiDrawer* drawer = emulator ? emulator->imgui_drawer() : nullptr;
  if (!drawer || REXCVAR_GET(headless) || !emulator->app_context()) return;
  emulator->app_context()->CallInUIThreadDeferred([drawer]() {
    if (!InviteToast::instance) InviteToast::instance = new InviteToast(drawer);
  });
}

void OnlineSocialToast(const SocialInvite& inv) {
  OnlineSocialAvatar(inv.avatar, nullptr);  // start the picture download
  PushToast({inv.id, 0, inv.from, inv.avatar, ""});
}

void OnlineSocialNotice(uint32_t id, int kind, const std::string& text) {
  PushToast({0x80000000u | id, kind == 1 ? 2 : 1, "", "", text});
}

void OnlineSocialResult(const SocialResult& r) {
  const Runtime* emulator = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
  ui::ImGuiDrawer* drawer = emulator ? emulator->imgui_drawer() : nullptr;
  if (!drawer || REXCVAR_GET(headless) || !emulator->app_context()) return;
  OnlineSocialAvatar(OnlineSocialMe().avatar, nullptr);
  emulator->app_context()->CallInUIThreadDeferred([drawer, r]() {
    if (ResultCard::instance) return;   // one at a time
    ResultCard::instance = new ResultCard(drawer, r);
  });
}

// ---------------------------------------------------------------- portraits placed by the title (MK9 King of the Hill)
// The title gives names + positions (0..1 of its 16:9 picture) every frame; the layer hides itself 0.5 s after the
// last update. Each portrait is the player's NOBK.Online profile picture (or a coloured circle with the initial).
namespace {
struct Portrait {
  std::string name, path;
  float x = 0, y = 0, r = 0;
  int ring = 0;  // 0 white, 1 gold
};
std::mutex g_portrait_mutex;
std::vector<Portrait> g_portraits;
std::chrono::steady_clock::time_point g_portrait_time;
std::atomic<bool> g_portrait_layer_up{false};

std::string PortraitPath(const std::string& name) {
  auto same = [&](const std::string& a) { return Upper(a) == Upper(name); };
  const SocialMe me = OnlineSocialMe();
  if (same(me.name)) return me.avatar;
  for (const auto& f : OnlineSocialFriends())
    if (same(f.name)) return f.avatar;
  std::string p = "/api/avatar/u/";
  static const char* hex = "0123456789ABCDEF";
  for (unsigned char c : name) {
    if (std::isalnum(c) || c == '_' || c == '-' || c == '.') p += char(c);
    else { p += '%'; p += hex[c >> 4]; p += hex[c & 15]; }
  }
  return p;
}
}  // namespace

class PortraitLayer : public rex::ui::ImGuiDialog {
 public:
  explicit PortraitLayer(rex::ui::ImGuiDrawer* d) : rex::ui::ImGuiDialog(d) {}
  void OnDraw(ImGuiIO& io) override {
    std::vector<Portrait> list;
    {
      std::lock_guard<std::mutex> lock(g_portrait_mutex);
      const float age = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_portrait_time).count();
      if (g_portraits.empty() || age > 0.5f) {
        g_portraits.clear();
        g_portrait_layer_up = false;
        Close();
        return;
      }
      list = g_portraits;
    }
    // the game's 16:9 picture inside the window
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    const float gw = std::min(W, H * 16.0f / 9.0f), gh = gw * 9.0f / 16.0f;
    const float ox = (W - gw) * 0.5f, oy = (H - gh) * 0.5f;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (const auto& p : list) {
      const ImVec2 c(ox + p.x * gw, oy + p.y * gh);
      const float r = p.r * gh, ring = std::max(2.0f, r * 0.09f);
      dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.08f), r + ring + 1.0f, Col(0, 0, 0, 0.45f), 48);
      DrawAvatar(dl, imgui_drawer(), c, r, p.name, p.path, 0, 1.0f);
      dl->AddCircle(c, r + ring * 0.5f, p.ring == 1 ? Col(245, 192, 75) : Col(255, 255, 255, 0.9f), 48, ring);
    }
  }
};

void OnlineSocialSetPortraits(const char* const* names, const float* xyr, const int* ring, int n) {
  std::vector<Portrait> list;
  for (int i = 0; i < n; ++i) {
    if (!names[i] || !*names[i]) continue;
    Portrait p;
    p.name = names[i];
    p.x = xyr[i * 3];
    p.y = xyr[i * 3 + 1];
    p.r = xyr[i * 3 + 2];
    p.ring = ring ? ring[i] : 0;
    list.push_back(std::move(p));
  }
  {
    std::lock_guard<std::mutex> lock(g_portrait_mutex);
    // keep the resolved paths of names we already had (friends list lookups once, not every frame)
    for (auto& p : list) {
      for (const auto& q : g_portraits)
        if (q.name == p.name) p.path = q.path;
    }
  }
  for (auto& p : list)
    if (p.path.empty()) {
      p.path = PortraitPath(p.name);
      OnlineSocialAvatar(p.path, nullptr);  // start the download
    }
  {
    std::lock_guard<std::mutex> lock(g_portrait_mutex);
    g_portraits = std::move(list);
    g_portrait_time = std::chrono::steady_clock::now();
    if (g_portraits.empty() || g_portrait_layer_up) return;
    g_portrait_layer_up = true;
  }
  const Runtime* emulator = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
  ui::ImGuiDrawer* drawer = emulator ? emulator->imgui_drawer() : nullptr;
  if (!drawer || REXCVAR_GET(headless) || !emulator->app_context()) { g_portrait_layer_up = false; return; }
  emulator->app_context()->CallInUIThreadDeferred([drawer]() { new PortraitLayer(drawer); });
}

void OnlineSocialStripTick() {
  static bool launched = false;
  if (OnlineSocialMe().name.empty()) return;
  const int64_t now = friendstrip::NowMs();
  int online = 0;
  for (auto& f : OnlineSocialFriends()) online += f.online ? 1 : 0;
  const int inv = int(OnlineSocialPending().size());
  friendstrip::online = online;
  friendstrip::invites = inv;
  int64_t until = friendstrip::until_ms.load();
  if (!launched) { launched = true; until = std::max(until, now + 3000); }
  // Owner (23 Oct): no strip when a friend comes online; the count still updates.
  if (inv > 0) until = std::max(until, now + 4000);   // polled every 3 s: stays while the invite waits
  friendstrip::until_ms = until;
  if (until <= now || g_panel_open || OnlineSocialInGame()) return;
  const Runtime* emulator = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
  ui::ImGuiDrawer* drawer = emulator ? emulator->imgui_drawer() : nullptr;
  if (!drawer || REXCVAR_GET(headless) || !emulator->app_context()) return;
  emulator->app_context()->CallInUIThreadDeferred([drawer]() {
    if (!FriendsStrip::instance) FriendsStrip::instance = new FriendsStrip(drawer);
  });
}

// Hold Back for 0.7 s (window in front) to open or close the friends panel. A short press goes to the
// title as usual, so its own use of Back is not affected.
// [backhold] (BF:BC, 8 Dec 2026): a game that is played with Back held (BF:BC: the scoreboard) turns this off with
// online_back_hold=false; F1 / F7 still open the panel.
REXCVAR_DEFINE_BOOL(online_back_hold, true, "Online",
                    "Holding Back on a controller opens the friends panel (off for games that use a held Back)");
void OnlineSocialStartPadWatch() {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) return;
  std::thread([] {
    auto since = std::chrono::steady_clock::time_point();
    bool held = false, fired = false;
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      if (g_panel_open) { held = false; fired = true; continue; }  // the panel reads the pad itself
      const PadState p = ReadPads();
      const bool back = p.ok && (p.buttons & kPadBack) && OurWindowFocused() && REXCVAR_GET(online_back_hold);
      if (!back) { held = false; fired = false; continue; }
      const auto now = std::chrono::steady_clock::now();
      if (!held) { held = true; since = now; }
      if (!fired && now - since >= std::chrono::milliseconds(700)) {
        fired = true;
        REXKRNL_INFO("[social] Back held: opening the friends panel");
        OnlineSocialOpenGuide();
      }
    }
  }).detach();
}

void OnlineSocialToastDismiss(uint32_t id) {
  std::lock_guard<std::mutex> lock(InviteToast::mutex);
  auto& q = InviteToast::queue;
  q.erase(std::remove_if(q.begin(), q.end(), [id](const InviteToast::Item& x) { return x.id == id; }), q.end());
}

static X_RESULT ShowFriendsPanel(bool host, bool from_game, int tab = 0) {
  const Runtime* emulator = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
  ui::ImGuiDrawer* drawer = emulator ? emulator->imgui_drawer() : nullptr;
  if (!drawer || REXCVAR_GET(headless)) return X_ERROR_SUCCESS;
  if (g_panel_open.exchange(true)) return X_ERROR_SUCCESS;
  g_panel_close = false;
  if (OnlineSocialActive()) OnlineSocialPoll();  // fresh friends / host state right away ([f1offline] not offline)
  for (auto& f : OnlineSocialFriends()) OnlineSocialAvatar(f.avatar, nullptr);  // start downloads
  for (auto& i : OnlineSocialPending()) OnlineSocialAvatar(i.avatar, nullptr);
  REXKRNL_INFO("[social] friends panel opened (host session: {})", host);
  auto close = [](FriendsPanel*) -> X_RESULT { return X_ERROR_SUCCESS; };
  X_RESULT r = xeXamDispatchDialog<FriendsPanel>(new FriendsPanel(drawer, host, from_game, tab), close, 0);
  g_panel_open = false;
  return r;
}

u32 XamShowGameInviteUI_entry(u32 user_index, mapped_void recipients, u32 count, mapped_void text) {
  REXKRNL_INFO("[social] XamShowGameInviteUI(user={}, recipients={})", uint32_t(user_index), uint32_t(count));
  // the title's own invite menu only opens from its lobby: the player hosts it
  return ShowFriendsPanel(true, true);
}

// [mk9] XamShowFriendsUI: MK9's Private Match lobby opens the console's friends list to invite. Our panel
// does that: invite a friend into the hosted session, or (without one) just the list.
u32 XamShowFriendsUI_entry(u32 user_index) {
  REXKRNL_INFO("[social] XamShowFriendsUI(user={})", uint32_t(user_index));
  const bool host = OnlineSocialHasHostSession();
  std::thread([host] { ShowFriendsPanel(host, false); }).detach();
  return X_ERROR_SUCCESS;
}

// F1 from anywhere: opens the panel (on its own thread: the dispatch waits for the UI
// thread, which is where the key press arrives); pressed again while open: closes it.
void OnlineSocialOpenGuide() {
  if (g_panel_open) { g_panel_close = true; return; }
  int tab = g_panel_last_tab.load();  // [mk9panel]
  if (!OnlineSocialActive() && tab == 0 && g_settings.rows) tab = 5;  // [f1offline] offline: SETTINGS first, not an empty FRIENDS
  std::thread([tab] { ShowFriendsPanel(OnlineSocialHasHostSession(), false, tab); }).detach();
}

// [mk9] "Xbox LIVE Party" (Y in MK9's LIVE menu): the panel on its PARTY tab.
void OnlineSocialOpenParty() {
  if (g_panel_open) { g_panel_close = true; return; }
  std::thread([] { ShowFriendsPanel(OnlineSocialHasHostSession(), false, 4); }).detach();
}

// [mk9settings] the title's settings rows, and the panel opened on them
void OnlineSocialSetSettings(const SocialSettingsProvider& provider) {
  g_settings = provider;
  OnlineSocialPanelKeys();  // [f1offline] a title with SETTINGS rows has F1 from the start, signed in or not
}
void OnlineSocialOpenSettings() {
  if (g_panel_open) { g_panel_close = true; return; }
  std::thread([] { ShowFriendsPanel(OnlineSocialHasHostSession(), false, 5); }).detach();
}

// [gfxtab] the panel on any tab (5 SETTINGS, 6 CONTROLLER, 7 GRAPHICS, ...): a title's own button or a test
void OnlineSocialOpenTab(int tab) {
  if (g_panel_open) { g_panel_close = true; return; }
  std::thread([tab] { ShowFriendsPanel(OnlineSocialHasHostSession(), false, tab); }).detach();
}

// [f1v2] the panel on its CONTROLLER tab (the title's rows with tab 1)
void OnlineSocialOpenController() {
  if (g_panel_open) { g_panel_close = true; return; }
  std::thread([] { ShowFriendsPanel(OnlineSocialHasHostSession(), false, 6); }).detach();
}

// F7 (was the SDK's achievements overlay): the panel on its Achievements tab.
void OnlineSocialOpenAchievements() {
  if (g_panel_open) { g_panel_close = true; return; }
  std::thread([] { ShowFriendsPanel(OnlineSocialHasHostSession(), false, 1); }).detach();
}


}  // namespace xam
}  // namespace kernel
}  // namespace rex

REX_EXPORT(__imp__XamIsUIActive, rex::kernel::xam::XamIsUIActive_entry)
REX_EXPORT(__imp__XamShowMessageBoxUI, rex::kernel::xam::XamShowMessageBoxUI_entry)
REX_EXPORT(__imp__XamShowKeyboardUI, rex::kernel::xam::XamShowKeyboardUI_entry)
REX_EXPORT(__imp__XamShowDeviceSelectorUI, rex::kernel::xam::XamShowDeviceSelectorUI_entry)
REX_EXPORT(__imp__XamShowDirtyDiscErrorUI, rex::kernel::xam::XamShowDirtyDiscErrorUI_entry)
REX_EXPORT(__imp__XamShowPartyUI, rex::kernel::xam::XamShowPartyUI_entry)
REX_EXPORT(__imp__XamShowCommunitySessionsUI, rex::kernel::xam::XamShowCommunitySessionsUI_entry)
REX_EXPORT(__imp__XamShowMessageBoxUIEx, rex::kernel::xam::XamShowMessageBoxUIEx_entry)

REX_EXPORT_STUB(__imp__XamIsGuideDisabled);
REX_EXPORT_STUB(__imp__XamIsMessageBoxActive);
REX_EXPORT_STUB(__imp__XamIsNuiUIActive);
REX_EXPORT_STUB(__imp__XamIsSysUiInvokedByTitle);
REX_EXPORT_STUB(__imp__XamIsSysUiInvokedByXenonButton);
REX_EXPORT_STUB(__imp__XamIsUIThread);
REX_EXPORT_STUB(__imp__XamNavigate);
REX_EXPORT_STUB(__imp__XamNavigateBack);
REX_EXPORT_STUB(__imp__XamOverrideHudOpenType);
REX_EXPORT_STUB(__imp__XamShowAchievementDetailsUI);
REX_EXPORT_STUB(__imp__XamShowAchievementsUI);
REX_EXPORT_STUB(__imp__XamShowAchievementsUIEx);
REX_EXPORT_STUB(__imp__XamShowAndWaitForMessageBoxEx);
REX_EXPORT_STUB(__imp__XamShowAvatarAwardGamesUI);
REX_EXPORT_STUB(__imp__XamShowAvatarAwardsUI);
REX_EXPORT_STUB(__imp__XamShowAvatarMiniCreatorUI);
REX_EXPORT_STUB(__imp__XamShowBadDiscErrorUI);
REX_EXPORT_STUB(__imp__XamShowBeaconsUI);
REX_EXPORT_STUB(__imp__XamShowBrandedKeyboardUI);
REX_EXPORT_STUB(__imp__XamShowChangeGamerTileUI);
REX_EXPORT_STUB(__imp__XamShowComplaintUI);
REX_EXPORT_STUB(__imp__XamShowCreateProfileUI);
REX_EXPORT_STUB(__imp__XamShowCreateProfileUIEx);
REX_EXPORT_STUB(__imp__XamShowCsvTransitionUI);
REX_EXPORT_STUB(__imp__XamShowCustomMessageComposeUI);
REX_EXPORT_STUB(__imp__XamShowCustomPlayerListUI);
REX_EXPORT_STUB(__imp__XamShowDirectAcquireUI);
REX_EXPORT_STUB(__imp__XamShowEditProfileUI);
REX_EXPORT_STUB(__imp__XamShowFirstRunWelcomeUI);
REX_EXPORT_STUB(__imp__XamShowFitnessBodyProfileUI);
REX_EXPORT_STUB(__imp__XamShowFitnessClearUI);
REX_EXPORT_STUB(__imp__XamShowFitnessWarnAboutPrivacyUI);
REX_EXPORT_STUB(__imp__XamShowFitnessWarnAboutTimeUI);
REX_EXPORT_STUB(__imp__XamShowFofUI);
REX_EXPORT_STUB(__imp__XamShowForcedNameChangeUI);
REX_EXPORT_STUB(__imp__XamShowFriendRequestUI);
REX_EXPORT(__imp__XamShowFriendsUI, rex::kernel::xam::XamShowFriendsUI_entry)
REX_EXPORT_STUB(__imp__XamShowFriendsUIp);
REX_EXPORT(__imp__XamShowGameInviteUI, rex::kernel::xam::XamShowGameInviteUI_entry)
REX_EXPORT_STUB(__imp__XamShowGameVoiceChannelUI);
REX_EXPORT_STUB(__imp__XamShowGamerCardUI);
REX_EXPORT_STUB(__imp__XamShowGamerCardUIForXUID);
REX_EXPORT_STUB(__imp__XamShowGamerCardUIForXUIDp);
REX_EXPORT_STUB(__imp__XamShowGamesUI);
REX_EXPORT_STUB(__imp__XamShowGenericOnlineAppUI);
REX_EXPORT_STUB(__imp__XamShowGoldUpgradeUI);
REX_EXPORT_STUB(__imp__XamShowGraduateUserUI);
REX_EXPORT_STUB(__imp__XamShowGuideUI);
REX_EXPORT_STUB(__imp__XamShowJoinPartyUI);
REX_EXPORT_STUB(__imp__XamShowJoinSessionByIdInProgressUI);
REX_EXPORT_STUB(__imp__XamShowJoinSessionInProgressUI);
REX_EXPORT_STUB(__imp__XamShowKeyboardUIMessenger);
REX_EXPORT_STUB(__imp__XamShowLiveSignupUI);
REX_EXPORT_STUB(__imp__XamShowLiveUpsellUI);
REX_EXPORT_STUB(__imp__XamShowLiveUpsellUIEx);
REX_EXPORT_STUB(__imp__XamShowMarketplaceDownloadItemsUI);
REX_EXPORT_STUB(__imp__XamShowMarketplaceGetOrderReceipts);
REX_EXPORT_STUB(__imp__XamShowMarketplacePurchaseOrderUI);
REX_EXPORT_STUB(__imp__XamShowMarketplacePurchaseOrderUIEx);
REX_EXPORT_STUB(__imp__XamShowMarketplaceUI);
REX_EXPORT_STUB(__imp__XamShowMarketplaceUIEx);
REX_EXPORT_STUB(__imp__XamShowMessageBox);
REX_EXPORT_STUB(__imp__XamShowMessageComposeUI);
REX_EXPORT_STUB(__imp__XamShowMessagesUI);
REX_EXPORT_STUB(__imp__XamShowMessagesUIEx);
REX_EXPORT_STUB(__imp__XamShowMessengerUI);
REX_EXPORT_STUB(__imp__XamShowMultiplayerUpgradeUI);
REX_EXPORT_STUB(__imp__XamShowNetworkStorageSyncUI);
REX_EXPORT_STUB(__imp__XamShowNuiAchievementsUI);
REX_EXPORT_STUB(__imp__XamShowNuiCommunitySessionsUI);
REX_EXPORT_STUB(__imp__XamShowNuiControllerRequiredUI);
REX_EXPORT_STUB(__imp__XamShowNuiDeviceSelectorUI);
REX_EXPORT_STUB(__imp__XamShowNuiDirtyDiscErrorUI);
REX_EXPORT_STUB(__imp__XamShowNuiFriendRequestUI);
REX_EXPORT_STUB(__imp__XamShowNuiFriendsUI);
REX_EXPORT_STUB(__imp__XamShowNuiGameInviteUI);
REX_EXPORT_STUB(__imp__XamShowNuiGamerCardUIForXUID);
REX_EXPORT_STUB(__imp__XamShowNuiGamesUI);
REX_EXPORT_STUB(__imp__XamShowNuiGuideUI);
REX_EXPORT_STUB(__imp__XamShowNuiHardwareRequiredUI);
REX_EXPORT_STUB(__imp__XamShowNuiJoinSessionInProgressUI);
REX_EXPORT_STUB(__imp__XamShowNuiMarketplaceDownloadItemsUI);
REX_EXPORT_STUB(__imp__XamShowNuiMarketplaceUI);
REX_EXPORT_STUB(__imp__XamShowNuiMessageBoxUI);
REX_EXPORT_STUB(__imp__XamShowNuiMessagesUI);
REX_EXPORT_STUB(__imp__XamShowNuiPartyUI);
REX_EXPORT_STUB(__imp__XamShowNuiSigninUI);
REX_EXPORT_STUB(__imp__XamShowNuiVideoRichPresenceUI);
REX_EXPORT_STUB(__imp__XamShowOptionalMediaUpdateRequiredUI);
REX_EXPORT_STUB(__imp__XamShowOptionalMediaUpdateRequiredUIEx);
REX_EXPORT_STUB(__imp__XamShowOptionsUI);
REX_EXPORT_STUB(__imp__XamShowPamUI);
REX_EXPORT_STUB(__imp__XamShowPartyInviteUI);
REX_EXPORT_STUB(__imp__XamShowPartyJoinInProgressUI);
REX_EXPORT_STUB(__imp__XamShowPasscodeVerifyUI);
REX_EXPORT_STUB(__imp__XamShowPasscodeVerifyUIEx);
REX_EXPORT_STUB(__imp__XamShowPaymentOptionsUI);
REX_EXPORT_STUB(__imp__XamShowPersonalizationUI);
REX_EXPORT_STUB(__imp__XamShowPlayerReviewUI);
REX_EXPORT_STUB(__imp__XamShowPlayersUI);
REX_EXPORT_STUB(__imp__XamShowPrivateChatInviteUI);
REX_EXPORT_STUB(__imp__XamShowQuickChatUI);
REX_EXPORT_STUB(__imp__XamShowQuickChatUIp);
REX_EXPORT_STUB(__imp__XamShowQuickLaunchUI);
REX_EXPORT_STUB(__imp__XamShowRecentMessageUI);
REX_EXPORT_STUB(__imp__XamShowRecentMessageUIEx);
REX_EXPORT_STUB(__imp__XamShowReputationUI);
REX_EXPORT_STUB(__imp__XamShowSigninUIEx);
REX_EXPORT_STUB(__imp__XamShowSigninUIp);
REX_EXPORT_STUB(__imp__XamShowSignupCreditCardUI);
REX_EXPORT_STUB(__imp__XamShowSocialPostUI);
REX_EXPORT_STUB(__imp__XamShowStorePickerUI);
REX_EXPORT_STUB(__imp__XamShowTFAUI);
REX_EXPORT_STUB(__imp__XamShowTermsOfUseUI);
REX_EXPORT_STUB(__imp__XamShowUpdaterUI);
REX_EXPORT_STUB(__imp__XamShowVideoChatInviteUI);
REX_EXPORT_STUB(__imp__XamShowVideoRichPresenceUI);
REX_EXPORT_STUB(__imp__XamShowVoiceMailUI);
REX_EXPORT_STUB(__imp__XamShowVoiceSettingsUI);
REX_EXPORT_STUB(__imp__XamShowWhatsOnUI);
REX_EXPORT_STUB(__imp__XamShowWordRegisterUI);
REX_EXPORT_STUB(__imp__XamSysUiDisableAutoClose);
