# rexgpu-regpu.dll for NASCAR 09: ReGPU (third_party\ReGPU, rexglue-driver branch, NOBK patch) as a
# ReXGlue GPU plugin, loaded with --gpu_plugin=regpu --gpu_backend=d3d12 (Glue2GPU's approach, MIT).
# Built by tools\windows\build_regpu.ps1 against this project's .\sdk (same compiler: clang).
# [nascar] Copied from mk9-pc\regpu\CMakeLists.txt; MK9's UE3 static-shader scanner is left out. ReGPU's button-icon
# hooks: src/nascar_button_icons.cpp (the game's own prompts in PlayStation glyphs / keycaps, "Button icons").
cmake_minimum_required(VERSION 3.25)
project(rexgpu_regpu CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The ReXGlue SDK source the game's .\sdk was built from (headers, SIMDe): third_party\rexglue-sdk; else the
# installed .\sdk (same headers).
set(NASCAR_REXGLUE_SRC "" CACHE PATH "ReXGlue SDK source the game's .\\sdk was built from (empty: search)")
set(_nascar_rexglue "${NASCAR_REXGLUE_SRC}")
if(NOT EXISTS "${_nascar_rexglue}/include/rex/ppc/context.h")
    foreach(_c "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/rexglue-sdk" "${CMAKE_CURRENT_SOURCE_DIR}/../sdk")
        if(EXISTS "${_c}/include/rex/ppc/context.h")
            set(_nascar_rexglue "${_c}")
            break()
        endif()
    endforeach()
endif()
message(STATUS "ReXGlue headers for ReGPU: ${_nascar_rexglue}")
set(NASCAR_REGPU "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/ReGPU" CACHE PATH "ReGPU checkout (rexglue-driver branch)")
set(REGPU_FFX "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/FidelityFX/Kits/FidelityFX" CACHE PATH
    "FidelityFX SDK Kits/FidelityFX (FSR1 headers)")

find_package(rexglue CONFIG REQUIRED)

# ReGPU without its Vd* exports, against ReXGlue's PPCContext (regpu::driver).
set(REGPU_GUEST_ABI rexglue CACHE STRING "" FORCE)
set(REGPU_REXGLUE_DIR "${_nascar_rexglue}" CACHE PATH "" FORCE)
# [nascar] As mk9-pc: DLSS / DLAA (NVIDIA DLSS SDK, third_party/dlss) and FSR 3/4 (AMD FSR SDK 2.4's signed DLLs,
# third_party/FidelityFX/Kits/FidelityFX/signedbin) in regpu-upscalers.dll beside the renderer (F1 > SETTINGS >
# Upscaling, cvar nascar_upscaler). Without the SDKs: no module, ReGPU falls back to FSR 1.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dlss/include/nvsdk_ngx.h" AND
   EXISTS "${REGPU_FFX}/signedbin/amd_fidelityfx_loader_dx12.lib")
    set(REGPU_UPSCALER_MODULE ON CACHE BOOL "" FORCE)
    set(REGPU_FSR3 ON CACHE BOOL "" FORCE)
    set(REGPU_DLSS ON CACHE BOOL "" FORCE)
    set(REGPU_DLSS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dlss" CACHE PATH "" FORCE)
    # [nascar] DLSS frame generation: NVIDIA Streamline SDK 2.14.16 (include\ from the release zip; bin\x64 DLLs copied
    # next to nascar09.exe by tools\windows\build_regpu.ps1)
    set(REGPU_STREAMLINE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/streamline" CACHE PATH "" FORCE)
endif()
add_subdirectory("${NASCAR_REGPU}" regpu)
if(TARGET regpu-upscalers)
    set_target_properties(regpu-upscalers PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
# [nascar] regpu-nr.dll: DLSS 5 neural rendering (src/nr_dlss5_plugin.cpp, from mk9-pc). The runtime it drives,
# nvngx_dlssnr.dll, is not shipped (the player brings it).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dlss/include/nvsdk_ngx.h")
    add_library(regpu-nr SHARED src/nr_dlss5_plugin.cpp)
    target_include_directories(regpu-nr PRIVATE "${NASCAR_REGPU}/include" "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dlss/include")
    target_compile_definitions(regpu-nr PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(regpu-nr PRIVATE d3d12 "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dlss/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib")
    set_target_properties(regpu-nr PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
# DXC (third_party/dxc): ReGPU compiles the translated shaders with dxcompiler.dll (src/gpu/d3dcompiler.cpp).
target_include_directories(regpu PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/inc")

# The shipped pipeline list (Host::pipelineSeed): pipeline states only (shader hashes and render
# state, no game data). [nascar] Merged from players' pipelines.manifest files by tools\make_seed.bat
# (tools\regpu_seed.py); picked up at the next build_regpu.bat (cmake re-reads it).
set(NASCAR_PIPELINE_SEED "${CMAKE_CURRENT_SOURCE_DIR}/seed/pipelines.manifest" CACHE FILEPATH "Pipeline seed manifest")
set(_seed_cpp "${CMAKE_CURRENT_BINARY_DIR}/nascar_pipeline_seed.cpp")
set(_seed_hex "")
if(EXISTS "${NASCAR_PIPELINE_SEED}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NASCAR_PIPELINE_SEED}")
    file(READ "${NASCAR_PIPELINE_SEED}" _seed_hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _seed_hex "${_seed_hex}")
endif()
file(WRITE "${_seed_cpp}.tmp" "extern const char kNascarPipelineSeed[] = {${_seed_hex}0};\n")
file(COPY_FILE "${_seed_cpp}.tmp" "${_seed_cpp}" ONLY_IF_DIFFERENT)

add_library(rexgpu-regpu SHARED
    src/plugin_main.cpp src/overlay.cpp
    src/regpu_graphics_system.cpp src/nascar_boot_screen.cpp src/nascar_button_icons.cpp
    src/nascar_static_shaders.cpp  # [nascar] Host::staticShaders (qkl_boot.ast)
    src/stack_dump.cpp
    "${_seed_cpp}")
target_link_libraries(rexgpu-regpu PRIVATE regpu rex::runtime dbghelp shell32 gdi32 d3d12 d3dcompiler)
target_include_directories(rexgpu-regpu PRIVATE "${NASCAR_REGPU}/src")

# [nascar] As mk9-pc ([dxcworker]): regpu-dxc.exe, the DXC worker the game compiles its shaders in
# (third_party/ReGPU/src/gpu/dxc_worker.cpp); beside nascar09.exe with dxcompiler.dll + dxil.dll
# (tools\windows\build_regpu.ps1 copies it). A DXC crash then ends the worker, not the game.
add_executable(regpu-dxc "${NASCAR_REGPU}/src/gpu/dxc_worker.cpp")
target_include_directories(regpu-dxc PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/inc")
target_compile_definitions(regpu-dxc PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
set_target_properties(regpu-dxc PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
