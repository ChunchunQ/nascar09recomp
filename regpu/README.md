# ReGPU renderer for NASCAR 09 (rexgpu-regpu.dll)

ReGPU with our changes, and Glue2GPU's plugin glue (MIT, `LICENSE.Glue2GPU`). Changes for this game are marked `[nascar]`.

- Sources: `..\third_party\ReGPU`, `..\third_party\FidelityFX` (FSR 1 headers), `..\third_party\dxc` (DXC).
- Build: `build_regpu.bat` (`tools\windows\build_regpu.ps1`; needs `py` and fxc), after `build_game.bat`.
- `seed\pipelines.manifest`: which shaders to prepare at the first start (hashes and render states only).
- Log: `regpu.log` beside `nascar09.exe`; a hang writes `regpu_stacks.txt`.
- `nascar_regpu_*`: the exports `src\nascar09_app.h` uses to draw ImGui windows on ReGPU's picture.
- `fonts\`: Barlow Condensed / Cinzel ExtraBold (SIL OFL 1.1, licences beside them) for the boot screen.
