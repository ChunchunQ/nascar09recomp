# nascar09 - NASCAR 09 (Xbox 360, Europe, title 45410879) on ReXGlue. SDK boilerplate lives in generated/rexglue.cmake.
# The ReGPU plugin (rexgpu-regpu.dll, Direct3D 12) is built from .\regpu by tools\windows\build_regpu.ps1.

cmake_minimum_required(VERSION 3.25)
project(nascar09 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(generated/rexglue.cmake)

# vpkd3d128 FLOAT16 sign fix: the build re-runs codegen, so the generated code is fixed after every codegen run, before
# it compiles. Writes only files that still need it. tools/windows/fix_vpkd3d.ps1.
if(WIN32)
    add_custom_command(TARGET nascar09_codegen POST_BUILD
        COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/windows/fix_vpkd3d.ps1"
        VERBATIM)
endif()

set(NASCAR09_SOURCES
    src/main.cpp
    src/nascar_usbcam.cpp
    src/nascar_input_lock.cpp
    src/nascar_handles.cpp
    src/offline/offline_setup.cpp
    # the boot screen's pictures, cut out of your own game files at the first start; nascar_vp6.cpp decodes the frames
    # of the game's intro movie (a port of FFmpeg's VP6 decoder, LGPL 2.1 or later)
    src/boot/nascar_assets.cpp
    src/boot/nascar_vp6.cpp
)

if(WIN32)
    # The exe's icon: steam/icon.ico when it exists (your own; not in the repository)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/steam/icon.ico")
        enable_language(RC)
        set(NASCAR09_ICON_RC "${CMAKE_CURRENT_BINARY_DIR}/nascar09_icon.rc")
        file(WRITE "${NASCAR09_ICON_RC}.tmp" "1 ICON \"${CMAKE_CURRENT_SOURCE_DIR}/steam/icon.ico\"\n")
        file(COPY_FILE "${NASCAR09_ICON_RC}.tmp" "${NASCAR09_ICON_RC}" ONLY_IF_DIFFERENT)
        list(APPEND NASCAR09_SOURCES "${NASCAR09_ICON_RC}")
    endif()
    add_executable(nascar09 WIN32 ${NASCAR09_SOURCES})
else()
    add_executable(nascar09 ${NASCAR09_SOURCES})
endif()

rexglue_setup_target(nascar09)

if(WIN32)
    target_link_libraries(nascar09 PRIVATE ole32 uuid)
endif()
