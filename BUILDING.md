# Building

Windows 10 / 11, x64. Everything below runs from the repository folder.

## 1. Tools
- Visual Studio 2022 or newer with **Desktop development with C++** and **C++ Clang tools for Windows** (clang-cl / clang++),
  Windows SDK **10.0.26100.0**.
- CMake 3.25 or newer and Ninja (both come with Visual Studio; or install them and put them on `PATH`).
- Python 3 as `py` (ReGPU embeds its compute shaders with it).
- Git.

## 2. The ReXGlue SDK
The port is built against the ReXGlue SDK at commit **`bd833a2`** ("feat(codegen): add sync fences ..."):

```bat
git clone https://github.com/rexglue/rexglue-sdk.git third_party\rexglue-sdk
git -C third_party\rexglue-sdk checkout bd833a2
git -C third_party\rexglue-sdk submodule update --init --recursive
build_sdk.bat
```

`build_sdk.bat` builds it (Release, clang, Vulkan on) and installs it into `.\sdk` (log `build_sdk.log`; it takes a
while the first time).

## 3. Your game's executable
Copy `default.xex` from your own game (the root of the disc, or the folder you extracted it to) into `assets\`:

```
assets\default.xex
```

It has to be the European version (SHA-256 `0fbb43e48872ba4e3406363c35de973cfa8be451b5212647520c55ae607846c5`): the codegen
lists in `config\` are made for it.

From a disc image you can extract the files with `py tools\py\xiso_extract.py <image.iso> Game`.
Nothing in `assets\`, `Game\` or `generated\` may ever be committed (`.gitignore`).

## 4. Codegen and the game
```bat
codegen.bat
build_game.bat
```
`codegen.bat` recompiles `assets\default.xex` into `generated\` (and applies `tools\windows\fix_vpkd3d.ps1`);
`build_game.bat` builds `out\build\win-amd64-release\nascar09.exe`.

## 5. The renderer (ReGPU on Direct3D 12)
`build_regpu.bat` builds `rexgpu-regpu.dll` from `regpu\` + `third_party\ReGPU` and copies it beside the exe. It needs:
- `third_party\dxc\bin\x64\dxc.exe`, `dxcompiler.dll`, `dxil.dll`: Microsoft's DirectXShaderCompiler release
  (github.com/microsoft/DirectXShaderCompiler, releases, `dxc_*.zip`, extracted into `third_party\dxc`).
- `third_party\FidelityFX\Kits\FidelityFX`: AMD FidelityFX SDK (github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK,
  FSR 1 headers).
- Optional, NVIDIA DLSS / DLAA / DLSS 5: NVIDIA's DLSS SDK (github.com/NVIDIA/DLSS) in `third_party\dlss` (`include\nvsdk_ngx.h`,
  `lib\...`), together with the FidelityFX SDK's `signedbin` folder. Without them the plugin builds without upscaling. DLSS 5 also needs
  `nvngx_dlssnr.dll` beside the exe at run time.

The game does not start without `rexgpu-regpu.dll`: ReGPU is its only renderer.

## 6. Run
Put the game's files (the folder with `default.xex`) into `Game\` beside `nascar09.exe`, or start it with
`--game_data_root=<folder>`. Saves and the shader cache go to `userdata\` beside the exe. The first start prepares the
game's shaders behind a progress screen.

## 7. Settings
In `nascar09.toml` beside `nascar09.exe`, for example:

```toml
nascar_fps = 60                      # 30 (as the console), 60, 120, 144, 165, 180, 240; race speed stays the same
nascar_render = "auto"               # auto (from your screen), 720p, 1080p, 1440p, 4k
nascar_wide = "full"                 # 21:9 and 32:9 screens: full (the whole screen) or 16:9 (black bars)
nascar_msaa = 1                      # 1 (off), 2, 4, 8
nascar_upscaler = "off"              # off, dlaa, dlss_quality, dlss_balanced, dlss_performance, fsr_native, fsr_quality, ...
nascar_framegen = "off"              # off, dlss, fsr
nascar_neural = "off"                # DLSS 5: off, on (fast), full
nascar_button_icons = "auto"         # auto (follows the controller), xbox, ps
nascar_skip_intros = true
nascar_gfx_detail_distance = 100     # percent of the console's; 150 / 200 / 300 = full detail further away
nascar_gfx_motion_blur = true
```

All of the game's graphics switches (`nascar_gfx_*`) are at the top of `src\nascar_gfx.h`.

Keyboard: A D steer, E gas, Q brake, Space accept, Backspace back, Enter start, arrows look around. F2 shows the
picture's size.

## What is different from the release
DualSense trigger effects need our additions to the ReXGlue SDK, which are not in the upstream SDK; the code is in
`src\nascar_dualsense.h` and switches itself off without them. Everything online, the first-start window, the F1 panel
and in-game updates are only in the release.

Checked on 31 Dec 2026 from a clean tree: codegen, `nascar09.exe` and `rexgpu-regpu.dll` built against the SDK at
`bd833a2` with Visual Studio 2026's clang; the game ran on Direct3D 12 from the title screen into the test race at
Michigan with 43 cars.
