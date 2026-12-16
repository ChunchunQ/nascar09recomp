# ReGPU renderer for NASCAR 09 (rexgpu-regpu.dll)

Copied from mk9-pc\regpu (same ReGPU + NOBK patch, Glue2GPU plugin glue, MIT). Changes are marked `[nascar]`.

- Sources: ..\third_party\ReGPU, ..\third_party\FidelityFX (FSR1 headers only), ..\third_party\dxc (DXC).
- Left out (MK9 only): mk9_static_shaders.cpp (UE3 package scanner), mk9_button_icons.* (src/nascar_stubs.cpp
  answers ReGPU's button-icon hooks with "no atlas"). Shaders compile as the game makes them.
- Seed: seed\pipelines.manifest is empty (no pipeline seed yet).
- Build: build_regpu.bat (tools\windows\build_regpu.ps1; needs `py` and fxc), after build_all.bat.
- Run: test_regpu.bat, or run.ps1 / tools\online-test.ps1 with -Regpu (--gpu_plugin=regpu --gpu_backend=d3d12).
- Log: regpu.log beside nascar09.exe; hangs/crashes write regpu_stacks.txt. Cache: <build>\cache\regpu.
- Overlay exports for the app: nascar_regpu_create_overlay_drawer, nascar_regpu_set_overlay_callback,
  nascar_regpu_overlay_capture (not used by nascar09_app.h yet).
- MSAA: cvar nascar_msaa if the game defines it, else env NASCAR_MSAA (1, 2, 4, 8).
- fonts\: Barlow Condensed / Cinzel ExtraBold (SIL OFL 1.1, licences beside them) for the boot screen.
