# nascar09 - ReXGlue Recompiled Project (NASCAR 09, Xbox 360, TU 0x45410879)
#
# SDK boilerplate lives in generated/rexglue.cmake (written by `rexglue codegen`).

cmake_minimum_required(VERSION 3.25)
project(nascar09 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(generated/rexglue.cmake)

set(NASCAR09_SOURCES
    src/main.cpp
    # [nascar] no launcher (from MK9): settings, NOBK.Online sign-in
    src/online/nobk_account.cpp
    src/online/nobk_setup.cpp
    # [f1v2] in-game updates (F1 > SETTINGS > Update), the port-kit file from mk9-pc
    src/online/nobk_update.cpp
    # [rules29] F1 > SETTINGS > Add to Steam (non-Steam shortcut with the art), the port-kit file from mk9-pc
    src/online/nobk_steam.cpp
    # [nascarart] pre-game window concepts A / B, boot screen concept 1, the theme music: art and music cut out of
    # the player's own game files at the first start (cache\nascar_boot, never shipped), the intro movie's VP6
    # frames decoded by a port of FFmpeg's VP6 decoder (LGPL, as the SDK's FFmpeg)
    src/online/nascar_assets.cpp
    src/online/nascar_vp6.cpp
    src/online/nascar_music.cpp
    src/online/nascar_setup_art.cpp
)

if(WIN32)
    add_executable(nascar09 WIN32 ${NASCAR09_SOURCES})
else()
    add_executable(nascar09 ${NASCAR09_SOURCES})
endif()

rexglue_setup_target(nascar09 GPU_PLUGINS xenos)

# [nascar] No launcher (src/online, copied from MK9): NOBK.Online sign-in (WinHTTP, DPAPI), game folder picker (COM),
# and the pre-game window (src/preboot): Direct3D 11 + Dear ImGui's own Win32 / DX11 backends (imgui 1.92.5, MIT).
if(WIN32)
    target_link_libraries(nascar09 PRIVATE winhttp crypt32 ole32 uuid)
    target_sources(nascar09 PRIVATE src/preboot/nobk_preboot.cpp src/preboot/imgui_impl_win32.cpp src/preboot/imgui_impl_dx11.cpp)
    target_link_libraries(nascar09 PRIVATE d3d11 dxgi d3dcompiler dwmapi)
    # UI fonts (SIL OFL 1.1) next to nascar09.exe: fonts\BarlowCondensed-ExtraBold.ttf (titles, NOBK wordmark)
    # [rules29] also resources\fonts (package layout, F1_SYSTEM.md 11; the game reads it first). fonts\ stays until
    # the ReGPU boot screen (regpu/src/nascar_boot_screen.cpp) reads resources\fonts too.
    add_custom_command(TARGET nascar09 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/fonts $<TARGET_FILE_DIR:nascar09>/fonts
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/fonts $<TARGET_FILE_DIR:nascar09>/resources/fonts
        VERBATIM)
    # [rules29] resources\ of this folder (local only, never in git: sounds\achievement.wav = the owner's achievement
    # card sound, steam\ = the Add to Steam art) beside nascar09.exe as resources\
    # [nascarrel] except lang\tr.txt: our own Turkish texts (ids + Turkish, no game text), in git (.gitignore exception)
    # and in every package (package.ps1 -> resources\lang\tr.txt)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources")
        add_custom_command(TARGET nascar09 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/resources $<TARGET_FILE_DIR:nascar09>/resources
            VERBATIM)
    endif()
endif()

# [nascarart] The theme music (src/online/nascar_music.cpp): the SDK's static libavcodec has the XMA2 decoder
# (ff_xma2_decoder, used directly) but installs no FFmpeg headers: third_party/ffmpeg-include holds FFmpeg 4.4's
# public libavcodec / libavutil headers, copied from the SDK's thirdparty/FFmpeg (LGPL 2.1, COPYING.LGPLv2.1 there).
# Without them (or without rex::libavcodec) the game builds without music; the art works either way.
if(WIN32 AND TARGET rex::libavcodec AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg-include/libavcodec/avcodec.h")
    set_source_files_properties(src/online/nascar_music.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg-include"
        COMPILE_DEFINITIONS NASCAR_HAVE_XMA=1)
    target_link_libraries(nascar09 PRIVATE rex::libavcodec rex::libavutil xaudio2 ole32)
    message(STATUS "nascar09: theme music on (XMA2 via the SDK's libavcodec, XAudio2)")
else()
    message(STATUS "nascar09: no theme music (third_party/ffmpeg-include or rex::libavcodec missing)")
endif()

# [f1v2] In-game updates (src/online/nobk_update.cpp, as mk9-pc): the public half of the owner's signing key
# (update_public_key.txt, 128 hex digits). Without the file the game has no updates (a development build).
if(WIN32)
    target_link_libraries(nascar09 PRIVATE bcrypt shell32)
    set(_nobk_key_file "${CMAKE_CURRENT_SOURCE_DIR}/update_public_key.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_nobk_key_file}")
    if(EXISTS "${_nobk_key_file}")
        file(READ "${_nobk_key_file}" _nobk_key)
        string(STRIP "${_nobk_key}" _nobk_key)
        if(_nobk_key MATCHES "^[0-9a-f]+$")
            string(LENGTH "${_nobk_key}" _nobk_key_len)
            if(_nobk_key_len EQUAL 128)
                target_compile_definitions(nascar09 PRIVATE NOBK_UPDATE_KEY="${_nobk_key}")
            endif()
        endif()
    endif()
endif()

# SDK DLLs can change without the executable needing a relink.
if(WIN32)
    add_custom_target(nascar09_runtime ALL
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:nascar09> $<TARGET_FILE:rex::gpu-xenos>
            $<TARGET_FILE_DIR:nascar09>
        DEPENDS nascar09
        COMMAND_EXPAND_LISTS
        VERBATIM)
endif()

# FSR (SDK built with REXGLUE_ENABLE_FIDELITYFX=ON): rexruntime needs
# amd_fidelityfx_dx12*.dll at run time; the SDK links it privately, so copy it
# next to nascar09.exe (same as the FIFA 09 project).
if(WIN32 AND TARGET rex::amd_fidelityfx_dx12)
    add_custom_command(TARGET nascar09 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:rex::amd_fidelityfx_dx12> $<TARGET_FILE_DIR:nascar09>
        VERBATIM)
endif()
