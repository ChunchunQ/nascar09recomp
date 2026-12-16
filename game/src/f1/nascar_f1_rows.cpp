// NASCAR 09's rows of the F1 panel (excerpt of src/online/nobk_setup.cpp, which is not published as a whole:
// it also holds the NOBK.Online sign-in and the pre-game window). Two parts of that file, unchanged:
//  1. the settings both the pre-game window and the F1 panel show (SETTINGS / CONTROLLER / GRAPHICS rows) and the
//     keyboard keys;
//  2. the glue that hands those rows to the panel (rex::kernel::xam::OnlineSocialSetSettings).
// The panel itself (tabs, layout, pictures, the Pit Box theme) is the shared SDK's: sdk/f1-panel/xam_ui.cpp.
// For reading: it uses helpers and state of the rest of nobk_setup.cpp (g_account, SaveSettings, Monitors, ...).

// ---- part 1 (nobk_setup.cpp lines 434-928)
// ---------------------------------------------------------------- the settings both screens show
struct Option {
  const char* label;
  std::vector<std::pair<std::string, std::string>> values;  // (value, label)
  const char* hint;
  std::function<std::string()> get;
  std::function<void(const std::string&)> set;
  int page = 0;   // != 0: not a value but a page of its own (A opens it; see SetupScreen::Page)
  // [f1v2] (as mk9-pc) where the F1 panel shows it (SDK SocialSettingRow): 0 SETTINGS, 1 CONTROLLER; a sub-setting of
  // the row above (drawn indented); a heading above it; the picture folder / value when they differ from label / get()
  int tab = 0;
  bool child = false;
  const char* section = nullptr;
  const char* preview_dir = nullptr;
  std::function<std::string()> preview_value;
  bool compare = false;      // [f1polish] F1 shows all values' pictures at once (DLSS5 NR Off / Fast / Full)
  bool no_picture = false;   // [f1v2] no picture beside the panel (owner: Display and Screen)
};
void SetShowFps(bool on);   // the FPS corner (in the game)

// Button icons: the SDK's F1 panel reads MK9_BUTTON_ICONS ("ps" / "xbox" / "kb:..."; the env name is the SDK's, kept
// as is). [nascar] ReGPU reads it too (regpu/src/nascar_button_icons.cpp): the game's own prompt textures are replaced
// by out\...\buttons\ps|kb\*.tga (tools/make_button_icons.py) or keycaps, at run time. Auto: PlayStation when a PlayStation controller is
// connected (SDL); keyboard keys when Controls is "Keyboard + controller" and no controller is connected.
bool PlayStationPadConnected() {
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  if (!ids) return false;
  bool ps = false;
  for (int i = 0; i < count && !ps; ++i) {
    const SDL_GamepadType t = SDL_GetGamepadTypeForID(ids[i]);
    ps = t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5;
  }
  SDL_free(ids);
  return ps;
}
bool AnyPadConnected() {   // [nascar] from mk9-pc
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  if (ids) SDL_free(ids);
  return count > 0;
}
std::string KeyboardIconsEnv();   // "kb:a=Space;b=Backspace;..." (below, with the key list)
// [nascar] MK9_BUTTON_ICONS: "xbox", "ps" or "kb:<button>=<key>;..." (as mk9-pc; the SDK's F1 hints follow it).
void UpdateButtonIcons() {
  const std::string mode = REXCVAR_GET(nascar_button_icons);
  std::string env = "xbox";
  if (mode == "ps" || (mode == "auto" && PlayStationPadConnected())) env = "ps";
  else if (mode == "kb" || (mode == "auto" && rex::cvar::Query<bool>("mnk_mode") && !AnyPadConnected())) env = KeyboardIconsEnv();
  static std::mutex m;
  static std::string last;
  {
    std::lock_guard lock(m);
    if (env == last) return;
    last = env;
  }
#ifdef _WIN32
  SetEnvironmentVariableA("MK9_BUTTON_ICONS", env.c_str());
#endif
  REXLOG_INFO("[nascar] button icons: {} (setting: {})", env, mode);
}

// [f1v2] [dualsense] [dualsense2] NASCAR's trigger setting. R2 is gas, L2 is brake. The SDK's per-trigger cvars stay
// "off" (menus, pause, replays); while driving, src/nascar_dualsense.h gives the SDK live effects
// (rex/input/sdl/dualsense.h) that replace them. Old saved values racing / click become on.
void ApplyDualSenseTriggers() {
  std::string mode = REXCVAR_GET(nascar_dualsense_triggers);
  if (mode == "racing" || mode == "click") {
    mode = "on";
    SetAndSave("nascar_dualsense_triggers", mode, true);
  }
  const bool on = mode != "off";
  g_nascar_ds_triggers.store(on);
  if (!on) rex::input::sdl::DualSenseClearTriggerEffects();
  rex::cvar::SetFlagByName("dualsense_right_trigger", "off");
  rex::cvar::SetFlagByName("dualsense_left_trigger", "off");
}
bool DualSenseConnected() {
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  if (!ids) return false;
  bool ds = false;
  for (int i = 0; i < count && !ds; ++i) ds = SDL_GetGamepadTypeForID(ids[i]) == SDL_GAMEPAD_TYPE_PS5;
  SDL_free(ids);
  return ds;
}

std::vector<Option> Options() {
  std::vector<Option> o;
  // [nascartr] the game's texts (src/nascar_text.h, resources\lang\tr.txt) and the NOBK panels; read at start
  o.push_back({"Language", {{"", "English"}, {"tr", "T\xC3\xBC" "rk\xC3\xA7" "e"}},
               "English: the game as it is. T\xC3\xBC" "rk\xC3\xA7" "e: the game's menus and messages in Turkish. "
               "Applies at the next start (the game restarts).",
               [] { return std::string(rex::cvar::GetFlagByName("online_ui_language") == "tr" ? "tr" : ""); },
               [](const std::string& v) { SetAndSave("online_ui_language", v, true); }});
  o.back().no_picture = true;
  o.push_back({"Display", {{"true", "Fullscreen (borderless)"}, {"false", "Window"}},
               "Fullscreen fills the screen at its own resolution, without changing the desktop's.",
               [] { return std::string(rex::cvar::Query<bool>("fullscreen") ? "true" : "false"); },
               [](const std::string& v) { SetAndSave("fullscreen", v); }});
  o.back().no_picture = true;   // [f1v2] owner: no picture for Display
  const int monitors = int(Monitors().size());
  if (monitors > 1) {
    std::vector<std::pair<std::string, std::string>> mv;
    for (int i = 1; i <= monitors; ++i) mv.push_back({std::to_string(i), i == 1 ? "Main screen" : "Screen " + std::to_string(i)});
    o.push_back({"Screen", mv, "Which screen the game opens on.",
                 [] { const int m = rex::cvar::Query<int32_t>("monitor"); return std::to_string(m < 1 ? 1 : m); },
                 [](const std::string& v) { SetAndSave("monitor", v); }});
    o.back().no_picture = true;   // [f1v2] owner: no picture for Screen
  }
  // [nascar] the boot movies only play at start, so a change shows at the next start
  o.push_back({"Skip intros", {{"true", "On"}, {"false", "Off"}},
               "On: the game starts at PRESS START, without the EA SPORTS, licence logo and intro movies. Applies at the next start.",
               [] { return std::string(REXCVAR_GET(nascar_skip_intros) ? "true" : "false"); },
               [](const std::string& v) { SetAndSave("nascar_skip_intros", v); }});
  // four presets of the render resolution; the first start picks the one that fits the screen
  // [nascar] ReGPU only: Xenos keeps its resolution_scale (2 = black 3D in races there)
  if (g_regpu) o.push_back({"Resolution",
               // [nascardeck] the Steam Deck: 720p only
               IsSteamDeck() ? std::vector<std::pair<std::string, std::string>>{{"720p", "Steam Deck"}}
                             : std::vector<std::pair<std::string, std::string>>{{"720p", "Steam Deck"}, {"1080p", "1080p"}, {"1440p", "2K"}, {"4k", "4K"}},
               IsSteamDeck() ? "Steam Deck: 720p, the screen's own size (the picture between thin bars at 16:9)."
                             : "The game draws at this resolution. Steam Deck: 720p, for the Deck and low-power PCs. 1080p, 2K (1440p) "
                               "and 4K: for screens of that size (more than the screen: sharper, but slower).",   // [rules29] live
               [] { return EffectiveRender(); },
               [](const std::string& v) { SetAndSave("nascar_render", v, true); }});
  // [nascar] hidden when the renderer has no such cvar
  if (!rex::cvar::GetFlagByName("anisotropic_override").empty())
  // [rules29] lowest first like every other row (mk9-pc [tforder]); live (the ReGPU glue: regpu::SetAnisotropy)
  o.push_back({"Texture filtering", {{"0", "Off"}, {"3", "4x"}, {"4", "8x"}, {"5", "16x"}},
               "Sharper floors and walls at an angle. 16x costs very little on today's graphics cards.",
               [] {
                 const int v = rex::cvar::Query<int32_t>("anisotropic_override");
                 return std::to_string(v < 0 ? 5 : v);   // ReGPU's "not set" (-1) is 16x here
               },
               [](const std::string& v) { SetAndSave("anisotropic_override", v); }});
  // [nascar] ReGPU only (its plugin reads nascar_msaa; Xenos has no MSAA setting)
  if (g_regpu)
  o.push_back({"Anti-aliasing",
               // [nascardeck] [deckmsaa] under Wine (the Steam Deck) only Off: the ReGPU glue keeps MSAA off there
               UnderWine() ? std::vector<std::pair<std::string, std::string>>{{"1", "Off"}}
                           : std::vector<std::pair<std::string, std::string>>{{"1", "Off"}, {"2", "2x MSAA"}, {"4", "4x MSAA"}, {"8", "8x MSAA"}},
               UnderWine() ? "Steam Deck: off (it would freeze the game while everything is rebuilt)."
                           : "Smoother edges on cars and tracks. 4x is a good balance; 8x needs a strong graphics card, more so "
                             "at 4K. Applies at once. Choosing it turns Upscaling, DLSS5 NR and Frame generation off.",
               [] { return std::to_string(REXCVAR_GET(nascar_msaa)); },
               [](const std::string& v) {
                 SetAndSave("nascar_msaa", v);
                 // [nascar] MSAA and DLSS / FSR / NR / frame generation do not mix (ReGPU), as mk9-pc: the last choice
                 // wins. Live: ReGPU changes its sample count between frames.
                 if (v != "1") SetAndSave("nascar_upscaler", "off", true);
                 if (v != "1") SetAndSave("nascar_neural", "off", true);
                 if (v != "1") SetAndSave("nascar_framegen", "off", true);
               }});
  // [nascar] Upscaling, DLSS5 NR and Frame generation (ported from mk9-pc): ReGPU only, read every frame by the
  // plugin (no restart). While one is on ReGPU keeps its MSAA off; nascar_msaa stays as chosen and comes back when
  // they are all off (renderer.cpp ApplyMsaa).
  // [f1v2] Upscaling: Off / DLSS / FSR (owner: not nine values in one row); DLSS or FSR opens its mode row under it
  // (as mk9-pc). nascar_upscaler keeps its values: choosing DLSS sets dlss_quality, FSR fsr_quality.
  if (g_regpu && !IsSteamDeck()) {   // [nascardeck] not on the Steam Deck (nor DLSS5 NR and frame generation below)
    auto family = [] {
      const std::string v = REXCVAR_GET(nascar_upscaler);
      return v == "off" || v.empty() ? std::string("off") : v.rfind("fsr", 0) == 0 ? std::string("fsr") : std::string("dlss");
    };
    Option up{"Upscaling", {{"off", "Off"}, {"dlss", "DLSS"}, {"fsr", "FSR"}},
              "NVIDIA DLSS (RTX cards) or AMD FSR (any graphics card; FSR 4 on Radeon RX 6000 and newer): pick the mode "
              "in the row under it. These replace Anti-aliasing (MSAA), which turns off at once.",
              family,
              [family](const std::string& v) {
                if (v == family()) return;
                SetAndSave("nascar_upscaler", v == "dlss" ? "dlss_quality" : v == "fsr" ? "fsr_quality" : "off", true);
                // [nascar] as MK9: the Anti-aliasing row shows Off at once (live, no restart)
                if (v != "off" && REXCVAR_GET(nascar_msaa) != 1) SetAndSave("nascar_msaa", "1");
              }};
    up.preview_dir = "upscaling";   // previews\upscaling\<nascar_upscaler>.jpg
    up.preview_value = [] { return std::string(REXCVAR_GET(nascar_upscaler)); };
    o.push_back(up);
    auto mode_row = [&](const char* label, std::vector<std::pair<std::string, std::string>> values, const char* hint) {
      Option m{label, std::move(values), hint, [] { return std::string(REXCVAR_GET(nascar_upscaler)); },
               [](const std::string& v) {
                 SetAndSave("nascar_upscaler", v, true);
                 if (REXCVAR_GET(nascar_msaa) != 1) SetAndSave("nascar_msaa", "1");
               }};
      m.child = true;
      m.preview_dir = "upscaling";
      o.push_back(m);
    };
    if (family() == "dlss")
      mode_row("DLSS mode", {{"dlaa", "DLAA"}, {"dlss_quality", "Quality"}, {"dlss_balanced", "Balanced"}, {"dlss_performance", "Performance"}},
               "DLAA: AI anti-aliasing at full resolution (the sharpest, no fps gain). Quality / Balanced / Performance "
               "draw smaller and rebuild the picture with AI: more fps each step.");
    else if (family() == "fsr")
      mode_row("FSR mode", {{"fsr_native", "Native AA"}, {"fsr_quality", "Quality"}, {"fsr_balanced", "Balanced"}, {"fsr_performance", "Performance"}},
               "Native AA: FSR's anti-aliasing at full resolution. Quality / Balanced / Performance draw smaller and "
               "sharpen it back: more fps each step.");
  }
  if (g_regpu && !IsSteamDeck()) {   // [nascardeck]
    // DLSS 5 neural rendering: regpu-nr.dll (built by build_regpu.bat, regpu/src/nr_dlss5_plugin.cpp) drives
    // NVIDIA's runtime nvngx_dlssnr.dll, which is not shipped: the player puts it beside nascar09.exe.
    std::error_code ec;
    const bool plugin = std::filesystem::exists(g_exe_dir / "regpu-nr.dll", ec);
    const bool runtime = std::filesystem::exists(g_exe_dir / "nvngx_dlssnr.dll", ec);
    o.push_back({"DLSS5 NR", {{"off", "Off"}, {"on", "Fast"}, {"full", "Full"}},
                 plugin && runtime
                     ? "DLSS 5 neural rendering on the cars and tracks (NVIDIA RTX), over DLAA or your DLSS setting. "
                       "Fast: lighter model, nearly the same look. Full: the full model, about 40% more GPU time. "
                       "If the race drops below 30 fps it slows down: use Fast. Turns Anti-aliasing (MSAA) off."
                 : plugin ? "Needs nvngx_dlssnr.dll (NVIDIA's DLSS 5 runtime, not included with the game) beside "
                            "nascar09.exe. Without it this does nothing."
                          : "Needs regpu-nr.dll beside nascar09.exe. Without it this does nothing.",
                 [] { return std::string(REXCVAR_GET(nascar_neural)); },
                 [](const std::string& v) {
                 SetAndSave("nascar_neural", v, true);
                 // [nascar] as MK9: the Anti-aliasing row shows Off at once (live, no restart)
                 if (v != "off" && REXCVAR_GET(nascar_msaa) != 1) SetAndSave("nascar_msaa", "1");
               }});
    o.back().compare = true;   // [f1polish] Off / Fast / Full one under the other (previews\dlss5_nr\*.jpg)
  }
  if (g_regpu && !IsSteamDeck()) {   // [nascardeck]
    // Frame generation (ReGPU regpu-upscalers.dll): AMD FSR (fsr3_fg.cpp + AMD's signed runtime, any graphics card) or
    // NVIDIA DLSS (dlssg.cpp + NVIDIA's Streamline runtime, RTX 40/50). Live: the swap chain changes between frames.
    std::error_code ec;
    const bool up = std::filesystem::exists(g_exe_dir / "regpu-upscalers.dll", ec);
    const bool fsr = up && std::filesystem::exists(g_exe_dir / "amd_fidelityfx_framegeneration_dx12.dll", ec);
    const bool dlss = up && std::filesystem::exists(g_exe_dir / "sl.interposer.dll", ec) &&
                      std::filesystem::exists(g_exe_dir / "nvngx_dlssg.dll", ec);
    o.push_back({"Frame generation", {{"off", "Off"}, {"fsr", "AMD FSR"}, {"dlss", "NVIDIA DLSS"}},
                 (fsr && dlss)
                     ? "A made-up picture between every two of the game's: the race runs at 30 fps, the screen shows "
                       "60 (twice the frame rate limit). AMD FSR: any graphics card; NVIDIA DLSS: RTX 40/50. The car "
                       "reacts a little later: keep it off for online races if you feel it. Turns MSAA off."
                     : "Some of its files are missing beside nascar09.exe (amd_fidelityfx_framegeneration_dx12.dll for "
                       "AMD FSR; sl.*.dll and nvngx_dlssg.dll for NVIDIA DLSS): run build_regpu.bat again or update the game.",
                 [] {
                   const std::string v = REXCVAR_GET(nascar_framegen);
                   return std::string(v == "on" ? "fsr" : v);   // "on" = mk9-pc's first build's FSR
                 },
                 [](const std::string& v) {
                   SetAndSave("nascar_framegen", v, true);
                   if (v != "off" && REXCVAR_GET(nascar_msaa) != 1) SetAndSave("nascar_msaa", "1");   // [nascar] as MK9, live
                 }});
  }
  // [f1v2] the CONTROLLER tab (tab 1): controls, keys, vibration, button icons, then the DualSense section
  const size_t controller_from = o.size();
  o.push_back({"Controls", {{"false", "Controller"}, {"true", "Keyboard + controller"}},
               "Keyboard plays as player 1's controller. A controller is recommended. Applies after a restart.",
               [] { return std::string(rex::cvar::Query<bool>("mnk_mode") ? "true" : "false"); },
               [](const std::string& v) { SetAndSave("mnk_mode", v); }});
  if (rex::cvar::Query<bool>("mnk_mode")) {
    Option keys{"Keyboard keys", {{"", "Change  >"}}, "Which key is which button: gas, brake, steering, camera, start."  /* [nascar] */,
                [] { return std::string(); }, [](const std::string&) {}};
    keys.page = 4;   // SetupScreen::Page::kKeys
    o.push_back(keys);
  }
  o.push_back({"Vibration", {{"true", "On"}, {"false", "Off"}}, "The controller's rumble.",
               [] { return std::string(rex::cvar::Query<bool>("vibration") ? "true" : "false"); },
               [](const std::string& v) { SetAndSave("vibration", v); }});
  o.push_back({"Button icons", {{"auto", "Auto"}, {"xbox", "Xbox"}, {"ps", "PlayStation"}, {"kb", "Keyboard"}},
               "The buttons the game and the F1 panel show. Keyboard: your keys (Keyboard keys). Auto: PlayStation buttons with a "
               "PlayStation controller, keys when you play on the keyboard with no controller, else Xbox.",
               [] { return std::string(REXCVAR_GET(nascar_button_icons)); },
               [](const std::string& v) {
                 SetAndSave("nascar_button_icons", v, true);
                 UpdateButtonIcons();
               }});
  // [f1v2] [dualsense] F1 > CONTROLLER > DUALSENSE (SDK sdl_input_driver.cpp; works without Steam Input, USB or
  // Bluetooth). As mk9-pc, mapped for a racing game: R2 gas, L2 brake.
  {
    const bool ds = DualSenseConnected();
#define NASCAR_DS_NEED " No DualSense found now: connect it (USB or Bluetooth); with Steam, turn Steam Input off for this game."
#define NASCAR_DS_HINT(text) (ds ? text : text NASCAR_DS_NEED)
    // [dualsense2] 27 Nov: On / Off only; the feel follows the car (src/nascar_dualsense.h). No Trigger strength row.
    Option trig{"Adaptive triggers", {{"on", "On"}, {"off", "Off"}},
                NASCAR_DS_HINT("On: the brake (L2) is firmer than the gas (R2) and gets heavier the deeper you press. The "
                               "brake pulses when the wheels lock, the gas buzzes on wheelspin and knocks at the rev "
                               "limiter. Off in menus and pause. Off: plain triggers."),
                [] { return std::string(REXCVAR_GET(nascar_dualsense_triggers)) == "off" ? std::string("off") : std::string("on"); },
                [](const std::string& v) { SetAndSave("nascar_dualsense_triggers", v, true); ApplyDualSenseTriggers(); }};
    trig.section = "DualSense";
    o.push_back(trig);
    o.push_back({"Light bar", {{"player", "Player colour"}, {"E4202A", "NOBK red"}, {"off", "Off"}},
                 NASCAR_DS_HINT("The light bar: the player colour, NOBK red, or off."),
                 [] { return std::string(rex::cvar::Query<std::string>("dualsense_lightbar")); },
                 [](const std::string& v) { SetAndSave("dualsense_lightbar", v, true); }});
    o.push_back({"Rumble", {{"100", "Full"}, {"60", "Soft"}},
                 NASCAR_DS_HINT("The DualSense's motors are haptic: Soft feels closer to a gentle console rumble."),
                 [] { return std::string(rex::cvar::Query<int32_t>("dualsense_rumble_percent") <= 60 ? "60" : "100"); },
                 [](const std::string& v) { SetAndSave("dualsense_rumble_percent", v); }});
#undef NASCAR_DS_HINT
#undef NASCAR_DS_NEED
  }
  for (size_t i = controller_from; i < o.size(); ++i) o[i].tab = 1;
  // [rules29] the owner's seven values (NOTE_FOR_GAMES_FROM_MK9_PORT_KIT.md section 0, rule 6): 90 dropped, 240 added
  // (nascar_hooks.h and the ReGPU glue clamp to 60..240). With VSync on the screen caps it: the hint says how far.
  // (Option::hint is a const char*: one text per refresh rate, kept for the whole run so the pointer stays valid)
  static std::mutex fps_hint_mutex;
  static std::map<int, std::string> fps_hints;
  const char* fps_hint = nullptr;
  {
    const int screen_hz = CurrentMonitor().hz;
    const std::string hz = std::to_string(screen_hz);
    std::lock_guard<std::mutex> lock(fps_hint_mutex);
    auto& text = fps_hints[screen_hz];
    if (text.empty())
      text = "Frames per second of the whole game (driving, cars and camera); race speed stays the same. Applies at "
             "once (in an online session: after it). With VSync on your screen shows up to " + hz +
             " (its refresh rate): a higher value still shows " + hz + ".";
    fps_hint = text.c_str();
  }
  o.push_back({"Frame rate",
               {{"30", "30 (original)"}, {"60", "60"}, {"120", "120"}, {"144", "144"}, {"165", "165"}, {"180", "180"},
                {"240", "240"}},
               fps_hint,
               [] { return std::to_string(REXCVAR_GET(nascar_fps)); },
               [](const std::string& v) { SetAndSave("nascar_fps", v); }});
  o.push_back({"Show FPS", {{"false", "Off"}, {"true", "On"}}, "Frames per second in the top right corner of the game.",
               [] { return std::string(REXCVAR_GET(nascar_show_fps) ? "true" : "false"); },
               [](const std::string& v) {
                 SetAndSave("nascar_show_fps", v);
                 SetShowFps(v == "true");
               }});
  return o;
}
// [nascargfx] 29 Nov: F1 > SETTINGS > GAME GRAPHICS, the game's own graphics switches (owner: "kendi grafik
// ayarlarinin hepsi eklensin"). cvars nascar_gfx_* are defined in src/nascar_gfx.h, whose hooks read them every
// frame: every row is live. F1 only (the first-start setup page keeps its short list). Values lowest first;
// "(original)" = the game's own value, the default. Pictures: previews\<row>\<value>.jpg as every row.
std::vector<Option> GfxOptions() {
  std::vector<Option> o;
  // [nascarnews] FPS costs measured 2 Dec (2560x1440, pit lane, CPU-bound ~100 fps, +-8): docs/NASCAR09_NOTES.md
  auto on_off = [&o](const char* label, const char* cvar, bool original_on, const char* hint) {
    o.push_back({label,
                 {{"false", original_on ? "Off" : "Off (original)"}, {"true", original_on ? "On (original)" : "On"}},
                 hint,
                 [cvar] { return std::string(rex::cvar::Query<bool>(cvar) ? "true" : "false"); },
                 [cvar](const std::string& v) { SetAndSave(cvar, v); }});
  };
  auto steps = [&o](const char* label, const char* cvar, std::vector<std::pair<std::string, std::string>> values,
                    const char* hint) {
    Option op{label, std::move(values), hint, [cvar] { return std::to_string(rex::cvar::Query<int32_t>(cvar)); },
              [cvar](const std::string& v) { SetAndSave(cvar, v); }};
    op.child = true;   // under Shadows
    o.push_back(op);
  };
  on_off("Shadows", "nascar_gfx_shadows", true,
         "Sun shadows of the cars, walls and grandstands. Off: no sun shadows (more fps on weak graphics cards). "
         "Applies at once. FPS cost: High (measured 4 Dec: Off draws about 1000 fewer things a frame, +17 % fps).");
  steps("Shadow distance", "nascar_gfx_shadow_distance", {{"100", "Original"}, {"125", "Far"}, {"150", "Very far"}},
        "How far out shadows are drawn (each shadow slice is bigger than the one before it). Far and Very far go "
        "beyond the console; the far shadows get a little softer. Applies at once. FPS cost: Low (measured).");
  steps("Shadow sharpness", "nascar_gfx_shadow_sharpness", {{"100", "Original"}, {"75", "Sharper"}, {"50", "Sharpest"}},
        "Sharper shadows close to the camera (the first shadow slice is made smaller). Sharpest can make shadows "
        "a few car lengths ahead softer: pair it with Far. Above the console. Applies at once. FPS cost: Low (measured).");
  on_off("Ambient shadows", "nascar_gfx_ambient_shadows", true,
         "Soft shadows under and around the cars. Off: the cars look like they float a little. Applies at once. "
         "FPS cost: Low (measured).");
  on_off("Motion blur", "nascar_gfx_motion_blur", true,
         "Blur on fast movement (track, wheels, other cars). Off: a sharp picture at speed. Applies at once. "
         "FPS cost: Medium (measured 4 Dec: Off draws about 600 fewer things a frame).");
  on_off("Depth of field", "nascar_gfx_dof", false,
         "Blurs what is far from the camera's focus, with the focus of each camera in the game's files. The console "
         "never turns it on: new, may look wrong on some cameras. Applies at once. FPS cost: Low (measured).");
  o.push_back({"Vignette", {{"2", "Off"}, {"0", "Camera (original)"}, {"1", "On"}},
               "Darker screen corners. Camera: as each camera of the game has it. On: every camera. Off: none. "
               "Applies at once. FPS cost: Low (measured).",
               [] { return std::to_string(rex::cvar::Query<int32_t>("nascar_gfx_vignette")); },
               [](const std::string& v) { SetAndSave("nascar_gfx_vignette", v); }});
  // [nascarrows] 4 Dec: Tone mapping removed (owner): the game's ToneMappingOn switch changes nothing on screen
  // (F12 frames with it on / off identical, docs/NASCAR09_NOTES.md "4 Dec"). nascar_gfx.h keeps the original.
  on_off("Particles", "nascar_gfx_particles", true,
         "Tyre smoke, sparks, dust, engine smoke and rain spray. Off: none of them (more fps in big wrecks). "
         "Applies at once. FPS cost: Medium in big wrecks, Low otherwise.");
  // [nascargfx2] the LOD manager's values (RacingLODManager.xml), scaled live by src/nascar_gfx.h LodApply
  auto lod = [&o](const char* label, const char* cvar, std::vector<std::pair<std::string, std::string>> values,
                  const char* hint) {
    o.push_back({label, std::move(values), hint,
                 [cvar] { return std::to_string(rex::cvar::Query<int32_t>(cvar)); },
                 [cvar](const std::string& v) { SetAndSave(cvar, v); }});
  };
  lod("Detail distance", "nascar_gfx_detail_distance",
      {{"100", "Original"}, {"150", "Far"}, {"200", "Very far"}, {"300", "Max"}},
      "How far away cars, pit crews and track-side objects keep their detailed models before simpler ones take "
      "over. Far, Very far and Max go beyond the console. Applies at once. FPS cost: Low (measured).");
  // [nascarrows] 4 Dec: Draw distance removed (owner): no change in draws or picture at Michigan (the game's own far
  // clip already reaches everything in view). nascar_gfx.h keeps the original (100 %).
  lod("Car detail", "nascar_gfx_car_detail",
      {{"100", "Original"}, {"200", "High"}, {"400", "Very high"}, {"1500", "Every car"}},
      "How many cars get the detailed models at the same time: the console keeps only the closest 3 at full detail "
      "and the rest simpler. Every car: the whole field of 43. Above the console. Applies at once. FPS cost: Medium "
      "with Every car (measured), Low below it.");
  return o;
}
// [nascargfx] the F1 panel's list: the shared settings, then GAME GRAPHICS
// [gfxtab] 2 Dec: the game's own rows go to their own F1 tab GRAPHICS (SocialSettingRow.tab = 2, shared SDK
// [gfxtab]; guides/F1_MENU.md "GRAPHICS tab", NEW_PORT rule 20), not into SETTINGS.
std::vector<Option> PanelOptions() {
  std::vector<Option> o = Options();
  std::vector<Option> g = GfxOptions();
  for (auto& op : g) op.tab = 2;   // [gfxtab]
  o.insert(o.end(), g.begin(), g.end());
  return o;
}
std::string ValueLabel(const Option& op) {
  const std::string v = op.get();
  for (const auto& [val, label] : op.values)
    if (val == v) return label;
  return op.values.empty() ? v : op.values[0].second;
}
void Step(const Option& op, int dir) {
  const std::string v = op.get();
  int i = 0;
  for (int k = 0; k < int(op.values.size()); ++k)
    if (op.values[k].first == v) i = k;
  const int n = int(op.values.size());
  op.set(op.values[((i + dir) % n + n) % n].first);
}

// ---------------------------------------------------------------- keyboard keys (the SDK's keybind_* cvars)
// [nascar] NASCAR's racing layout = the SDK's own defaults (src/input/mnk/mnk_input_driver.cpp): W/S/A/D left stick
// (A/D steer), E = gas (RT), Q = brake (LT), Space = A, Backspace = B, L = X, P = Y, Enter/X = Start, Z/Tab = Back,
// 1/3 shoulders, arrows = right stick, Shift+arrows = d-pad. Nothing is set at start (custom keybinds once broke
// the input, tools/online-test.ps1); "NASCAR DEFAULTS" writes these back. 24 rows: two columns of twelve.
struct KeyAction { const char* id; const char* label; const char* key; };
const KeyAction kKeyActions[] = {
    {"lstick_up", "Stick up", "W"},              {"lstick_down", "Stick down", "S"},
    {"lstick_left", "Steer left", "A"},          {"lstick_right", "Steer right", "D"},
    {"right_trigger", "Gas (RT)", "E,O"},        {"left_trigger", "Brake (LT)", "Q,I"},
    {"a", "A / select", "Semicolon,Space"},      {"b", "B / back", "Quote,Backspace"},
    {"x", "X button", "L"},                      {"y", "Y button", "P"},
    {"left_shoulder", "LB", "1"},                {"right_shoulder", "RB", "3"},
    {"rstick_up", "Look up", "Up"},              {"rstick_down", "Look down", "Down"},
    {"rstick_left", "Look left", "Left"},        {"rstick_right", "Look right", "Right"},
    {"dpad_up", "D-pad up", "Shift+Up"},         {"dpad_down", "D-pad down", "Shift+Down"},
    {"dpad_left", "D-pad left", "Shift+Left"},   {"dpad_right", "D-pad right", "Shift+Right"},
    {"lstick_press", "Left stick press", "F"},   {"rstick_press", "Right stick press", "K"},
    {"start", "Start / pause", "X,Return"},      {"back", "Back", "Z,Tab"},
};
std::string KeyOf(const KeyAction& k) { return rex::cvar::Query<std::string>(std::string("keybind_") + k.id); }
void SetKey(const KeyAction& k, const std::string& name) {
  SetAndSave((std::string("keybind_") + k.id).c_str(), name, true);
  UpdateButtonIcons();   // [nascar] keyboard icons show the new key
}
std::string KeyboardIconsEnv() {   // [nascar] from mk9-pc
  std::string e = "kb:";
  for (const auto& k : kKeyActions) e += std::string(k.id) + "=" + KeyOf(k) + ";";
  return e;
}
// [nascar] no ApplyDefaultKeys: the SDK's defaults already are NASCAR's layout.
// ImGui's key -> the SDK's key name (src/ui/keybinds.cpp); nullptr: not bindable.
const char* SdkKeyName(ImGuiKey key) {
  static char letter[2];
  if (key >= ImGuiKey_A && key <= ImGuiKey_Z) { letter[0] = char('A' + (key - ImGuiKey_A)); letter[1] = 0; return letter; }
  if (key >= ImGuiKey_0 && key <= ImGuiKey_9) { letter[0] = char('0' + (key - ImGuiKey_0)); letter[1] = 0; return letter; }
  static const char* pad[] = {"Numpad0", "Numpad1", "Numpad2", "Numpad3", "Numpad4",
                              "Numpad5", "Numpad6", "Numpad7", "Numpad8", "Numpad9"};
  if (key >= ImGuiKey_Keypad0 && key <= ImGuiKey_Keypad9) return pad[key - ImGuiKey_Keypad0];
  switch (key) {
    case ImGuiKey_UpArrow: return "Up";
    case ImGuiKey_DownArrow: return "Down";
    case ImGuiKey_LeftArrow: return "Left";
    case ImGuiKey_RightArrow: return "Right";
    case ImGuiKey_Space: return "Space";
    case ImGuiKey_Enter: return "Return";
    case ImGuiKey_KeypadEnter: return "NumpadEnter";
    case ImGuiKey_Tab: return "Tab";
    case ImGuiKey_Backspace: return "Backspace";
    case ImGuiKey_Delete: return "Delete";
    case ImGuiKey_Insert: return "Insert";
    case ImGuiKey_Home: return "Home";
    case ImGuiKey_End: return "End";
    case ImGuiKey_PageUp: return "PageUp";
    case ImGuiKey_PageDown: return "PageDown";
    case ImGuiKey_LeftShift: case ImGuiKey_RightShift: return "Shift";
    case ImGuiKey_LeftCtrl: case ImGuiKey_RightCtrl: return "Control";
    case ImGuiKey_LeftAlt: case ImGuiKey_RightAlt: return "Alt";
    case ImGuiKey_Apostrophe: return "Quote";
    case ImGuiKey_Comma: return "Comma";
    case ImGuiKey_Minus: return "Minus";
    case ImGuiKey_Period: return "Period";
    case ImGuiKey_Slash: return "Slash";
    case ImGuiKey_Semicolon: return "Semicolon";
    case ImGuiKey_Equal: return "Plus";
    case ImGuiKey_LeftBracket: return "LBracket";
    case ImGuiKey_Backslash: return "Backslash";
    case ImGuiKey_RightBracket: return "RBracket";
    case ImGuiKey_GraveAccent: return "Backtick";
    case ImGuiKey_KeypadAdd: return "NumpadPlus";
    case ImGuiKey_KeypadSubtract: return "NumpadMinus";
    case ImGuiKey_KeypadMultiply: return "NumpadStar";
    case ImGuiKey_KeypadDivide: return "NumpadSlash";
    case ImGuiKey_CapsLock: return "CapsLock";
    default: return nullptr;
  }
}


// ---- part 2 (nobk_setup.cpp lines 1962-2185)
// ---------------------------------------------------------------- the F1 panel's SETTINGS tab
// [f1v2] "Update" (row 0): the newest release from nobkonline.com/nascar09/update/ (nobk_update.cpp): check, download
// while playing, install + restart. (As mk9-pc.)
rex::kernel::xam::SocialSettingRow UpdateRow() {
  using nobk::update::Phase;
  const auto s = nobk::update::Get();
  const std::string cur = s.current.empty() ? "development build" : "v" + s.current;
  const auto mb = [](uint64_t b) { return std::to_string((b + (1u << 20) - 1) >> 20) + " MB"; };
  switch (s.phase) {
    case Phase::Off: return {"Update", cur, "This version of the game has no updates."};
    case Phase::Checking: return {"Update", "Checking...", "Asking nobkonline.com for the newest version."};
    case Phase::UpToDate: return {"Update", "Up to date (" + cur + ")", "You have the newest version. Press A to check again."};
    case Phase::Available:
      return {"Update", "v" + s.latest + " available (" + mb(s.total) + ")",
              "Press A to download it while you play; nothing changes until you install it. " + s.notes};
    case Phase::Downloading:
      return {"Update", "Downloading " + std::to_string(s.total ? int(s.done * 100 / s.total) : 0) + "%",
              "v" + s.latest + ": " + mb(s.done) + " of " + mb(s.total) + ". You can keep playing."};
    case Phase::Ready:
      return {"Update", "Install v" + s.latest + " and restart", "Downloaded. Press A: the game closes, updates and starts again."};
    case Phase::Failed: return {"Update", "Failed: " + s.error, "Press A to try again."};
  }
  return {"Update", cur, ""};
}
bool UpdateActivate() {
  using nobk::update::Phase;
  switch (nobk::update::Get().phase) {
    case Phase::Available: nobk::update::Download(); return false;
    case Phase::Failed:  // a failed download goes on where it stopped; a failed check asks again
      if (nobk::update::Get().total > 0) nobk::update::Download(); else nobk::update::Check();
      return false;
    case Phase::Ready:
      if (nobk::update::Apply()) { RestartNow(); return true; }
      return false;
    case Phase::UpToDate: nobk::update::Check(); return false;
    default: return false;
  }
}

// [nascar] As MK9 ([mk9preview]): previews\<row>\<value>.jpg beside nascar09.exe (row = the label in lower case,
// spaces as _; value = the setting's stored value), shown beside the F1 panel while the row is selected. Made from the
// player's own game, so they ship in the package only (never in git): tools/make_setting_previews.py.
std::string PreviewImage(const Option& op) {
  auto slug = [](std::string t) {
    std::string out;
    for (unsigned char c : t) out += std::isalnum(c) ? char(std::tolower(c)) : '_';
    return out;
  };
  if (op.page || !op.get || op.no_picture) return {};   // [f1v2] no_picture: Display, Screen
  std::error_code ec;
  // [f1v2] (as mk9-pc) preview_dir / preview_value: a folder / value other than the label / get() (Upscaling and its
  // DLSS / FSR mode rows share previews\upscaling\<nascar_upscaler>.jpg)
  const std::string dir = op.preview_dir ? std::string(op.preview_dir) : slug(op.label);
  const std::string value = op.preview_value ? op.preview_value() : op.get();
  // [rules29] [resources] the package keeps them in resources\previews (F1_SYSTEM.md 11, as mk9-pc); previews\ beside
  // the exe still works (development output, older folders)
  auto path = g_exe_dir / "resources" / "previews" / dir / (slug(value) + ".jpg");
  if (!std::filesystem::exists(path, ec)) path = g_exe_dir / "previews" / dir / (slug(value) + ".jpg");
  if (!std::filesystem::exists(path, ec)) return {};
  const auto u8 = path.u8string();
  return std::string(u8.begin(), u8.end());
}

// [f1v2] F1 > ONLINE > PATCH NOTES: what this build changed, one line each (the panel shows the first lines). Write
// the new release's lines here with every update (English, short, what the player notices).
// [nascarrel] Write this release's lines first (RELEASE.md 3, F1_MENU.md 3b). TabPatchNotes puts the installed version
// ("v2026.12.02.1234", resources\nobk_version.txt) above them as the first line.
constexpr const char* kPatchNotes =
    "Steam Deck version: 720p, sign in with the on-screen keyboard (A on a field, or tap it), one-click "
    "\"Add to Steam (Steam Deck)\" in the game's folder\n"   // [nascardeck]
    "Updates from inside the game: F1 > SETTINGS > Update\n"   // [nascarrel]
    "New F1 tab GRAPHICS: the game's own shadows, motion blur, depth of field, vignette, tone mapping, "
    "particles, detail and draw distance and car detail, changed live\n"   // [nascargfx2]
    "New F1 panel: FRIENDS, AWARDS, ONLINE, CONTROLLER and SETTINGS tabs; left / right switch tabs\n"
    "Settings: Enter selects a setting, left / right change it, Enter again to go on\n"
    "New CONTROLLER tab with DualSense adaptive triggers (gas and brake), light bar and rumble\n"
    "DualSense triggers follow the car: firm brake that pulses on lock-up, gas that buzzes on wheelspin\n"
    "Upscaling is now Off / DLSS / FSR, with the mode in the row under it\n"
    "Frame rate changes at once, no restart: 30, 60, 120, 144, 165, 180 or 240 fps\n"
    "Online races run at up to 60 fps, the same for every driver\n"
    "DLSS5 NR works on the real race scene; compare Off / Fast / Full in SETTINGS\n"
    "Anti-aliasing (MSAA) changes at once, no restart\n"
    "PlayStation and keyboard button icons in the game's own prompts\n"
    "Skip intros: straight to PRESS START\n"
    "Online races: best lap and every lap time go to your NOBK race results";
std::string TabPatchNotes() {
  const auto s = nobk::update::Get();
  std::string out = (s.current.empty() ? std::string("development build") : "v" + s.current) + "\n";
  if (s.phase == nobk::update::Phase::Available)
    out += "v" + s.latest + " is out: SETTINGS > Update" + (s.notes.empty() ? std::string() : " (" + s.notes + ")") + "\n";
  return out + kPatchNotes;
}

// [rules29] "Add to Steam" (as mk9-pc): the game as a non-Steam game in the player's Steam library, with its art from
// resources\steam (nobk_steam.cpp, port-kit file).
rex::kernel::xam::SocialSettingRow SteamRow() {
  using nobk::steam::Phase;
  const auto s = nobk::steam::Get();
  switch (s.phase) {
    case Phase::NoSteam: return {"Add to Steam", "Steam not found", "Install Steam and sign in once, then restart the game."};
    case Phase::Idle:
      return {"Add to Steam", "Add  >",
              "Puts the game in your Steam library as a non-Steam game, with its cover art: start it from Steam (or "
              "the Steam Deck's Game Mode). If Steam is open it closes and starts again."};
    case Phase::Added:
      return {"Add to Steam", "In your library",
              "The game is in your Steam library. Press A to add it again (puts its cover art back)."};
    case Phase::Working: return {"Add to Steam", "Adding...", "Closing Steam, adding the game and its art, starting Steam again."};
    case Phase::Done: return {"Add to Steam", "Added", s.message};
    case Phase::Failed: return {"Add to Steam", "Failed", "Not added: " + s.message + "."};
  }
  return {"Add to Steam", "", ""};
}
bool SteamActivate() {
  if (nobk::steam::Get().phase == nobk::steam::Phase::NoSteam) return false;
  nobk::steam::Add();
  return false;
}

// [rules29] whether the last TabRows() put "Restart the game" under Update: TabActivate counts the rows the panel
// shows (the panel calls activate with an index into the rows it got this frame).
std::atomic<bool> g_restart_row{false};

// Rows (F1_SYSTEM.md SETTINGS order): Update first (players find it without scrolling), "Restart the game" right
// under it when a change needs one, the options, NOBK.Online, Add to Steam.
std::vector<rex::kernel::xam::SocialSettingRow> TabRows() {
  std::vector<rex::kernel::xam::SocialSettingRow> rows;
  rows.push_back(UpdateRow());   // [f1v2] row 0
  const bool restart = NeedsRestart();
  g_restart_row.store(restart);
  if (restart) rows.push_back({"Restart the game", "to apply", "Some changes apply after a restart. Press A to restart now."});
  // [nascar] no present hook to poll from (Xenos): the auto button icons follow the controller while the panel is open
  static std::chrono::steady_clock::time_point next_icons;
  if (std::chrono::steady_clock::now() >= next_icons) {
    next_icons = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    UpdateButtonIcons();
  }
  for (const auto& op : PanelOptions()) {   // [nascargfx] + GAME GRAPHICS
    rex::kernel::xam::SocialSettingRow r{op.label, ValueLabel(op), op.hint, PreviewImage(op)};
    r.tab = op.tab;                                    // [f1v2]
    r.edit = !op.page && op.values.size() > 1;         // a value: Enter selects it, left / right change it
    r.child = op.child;
    if (op.section) r.section = op.section;
    if (op.compare) {   // [f1polish] every value's picture, labelled with its value
      for (const auto& [val, label] : op.values) {
        Option one = op;
        one.preview_value = [v = val] { return v; };
        const std::string img = PreviewImage(one);
        if (img.empty()) continue;
        r.images.push_back(img);
        r.image_labels.push_back(label);
      }
    }
    rows.push_back(r);
  }
  // [nascargfx] NOBK.Online / Add to Steam get their own heading (else they sit under GAME GRAPHICS)
  const size_t account_row = rows.size();
  auto account_heading = [&rows, account_row] {
    (void)rows; (void)account_row;   // [gfxtab] GAME GRAPHICS moved to its own tab: no heading (MK9 layout)
  };
  if (!g_account) {   // [nascar] test / dev start (nascar_skip_setup): the command line decides the account
    rows.push_back({"NOBK.Online", "Set by the command line", "This start skipped the setup and sign-in (nascar_skip_setup)."});
    rows.push_back(SteamRow());
    account_heading();   // [nascargfx]
    return rows;
  }
  const std::string who = g_account ? g_account->gamertag() : std::string();
  const bool armed = std::chrono::steady_clock::now() < g_signout_until;
  if (g_account && g_account->online_now())
    rows.push_back({"NOBK.Online", armed ? "Press A again to sign out" : "Signed in: " + who,
                    armed ? "The game restarts and asks for an account (or Play offline)."
                          : "Press A twice to sign out (the game then restarts)."});
  else if (g_account && g_account->state() == Account::State::kSignedIn)
    rows.push_back({"NOBK.Online", who + " (offline now)", "Signed in, but this run is offline (no connection at start). Press A to restart."});
  else
    rows.push_back({"NOBK.Online", "Not signed in", "Press A to sign in with your NOBK Online username and password."});
  rows.push_back(SteamRow());   // [rules29]
  account_heading();   // [nascargfx]
  return rows;
}
// dir: +1 A / Enter, -1 X / Del, +2 / -2 right / left (SDK [mk9nav]): left / right only step values; the action
// rows (Update, Restart, NOBK.Online, Add to Steam) act on A alone.
bool TabActivate(int row, int dir) {
  if (row == 0) return dir == 1 && UpdateActivate();   // [f1v2]
  --row;   // (the Update row is first)
  if (g_restart_row.load()) {   // [rules29] "Restart the game" right under Update
    if (row == 0) {
      if (dir == 1) RestartNow();
      return dir == 1;
    }
    --row;
  }
  auto ops = PanelOptions();   // [nascargfx] same list as TabRows
  const int n = int(ops.size());
  if (row < n) {
    if (ops[row].page) {   // a page of its own (keyboard keys): over the game, the panel closes
      if (dir == 1) OpenDialog(SetupScreen::Page::kKeys);
      return dir == 1;
    }
    // [f1v2] SDK [mk9nav]: dir +2 / -2 = right / left, +1 = A / Enter, -1 = X / Del. Values (edit rows) change with
    // left / right only (Enter selects them in the panel); the action rows below act on A alone.
    if (dir == 2 || dir == -2) Step(ops[row], dir > 0 ? 1 : -1);
    return false;
  }
  if (row == n) {
    if (dir != 1 || !g_account) return false;   // [nascar] no account row action on a test / dev start
    if (g_account->online_now()) {
      if (std::chrono::steady_clock::now() >= g_signout_until) {   // first press: arm for 4 s
        g_signout_until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        return false;
      }
      g_account->SignOut();
      SaveSettings({{"nascar_play_offline", "false"}});   // the next start asks for an account
      RestartNow();
      return true;
    }
    if (g_account->state() == Account::State::kSignedIn) { RestartNow(); return true; }
    OpenDialog(SetupScreen::Page::kAccount);
    return true;
  }
  if (row == n + 1) return dir == 1 && SteamActivate();   // [rules29]
  return false;
}

