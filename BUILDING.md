# About the source

| Folder | What |
|---|---|
| `game/` | The port: app (`src/nascar09_app.h`), hooks and fixes (`src/nascar_hooks.h`, `config/nascar_hooks.toml`), the game's graphics switches (`src/nascar_gfx.h`), DualSense effects, heap watch, crash handler, codegen manifest and overrides, CMake files |
| `regpu/` | The ReGPU renderer plugin for this game (`rexgpu-regpu.dll`): boot screen, button icons, overlay, DLSS / FSR glue |
| `third_party/ReGPU/` | ReGPU (MIT) with our changes, marked `[nascar...]` in the code |
| `sdk/f1-panel/` | The F1 panel from our shared ReXGlue SDK: `xam_ui.cpp` (the panel: tabs, rows, pictures, themes, controller page, XAM dialogs) and `online_social.h` (its API). BSD-3 (ReXGlue SDK, `LICENSE.rexglue-sdk`) |
| `game/src/f1/` | NASCAR 09's F1 rows (`nascar_f1_rows.cpp`, an excerpt of the unpublished `nobk_setup.cpp`) |
| `patches/sdk/` | ReXGlue SDK patch for DualSense adaptive triggers and rumble |

**Not included:** the game and the C++ the SDK generates from it (`generated/`), the online parts (NOBK.Online
sign-in, pre-game window, the friends / party network channel (`xam_net.cpp`), updater, lobby / peer-link hooks,
servers), the Turkish translation, and
vendor SDKs (NVIDIA DLSS / Streamline, AMD FidelityFX, DXC: get them from their makers).

Because the online parts are left out, the code here is for reading and reference: it does not build into a
playable game by itself. `game/src/nascar09_app.h` and `game/CMakeLists.txt` still name the files that are not
published.

## How it is built (for reference)

Windows, Visual Studio 2022 with clang-cl, CMake, Ninja, Python 3 and your own NASCAR 09 Xbox 360 files.

1. Build and install the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) with our patches into `game/sdk`.
2. Generate the recompiled code from your `default.xex`: `rexglue codegen nascar09_manifest.toml` (in `game/`);
   it reads `nascar09_overrides.toml` and `config/*.toml`.
3. Build the game with the CMake presets, then the renderer plugin in `regpu/` against the installed SDK.
