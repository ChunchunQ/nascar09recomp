// NASCAR 09 PC port: paths and settings of the build from this repository.
//  - finds the game in <folder of nascar09.exe>\Game (a folder with default.xex) or where --game_data_root points,
//  - keeps saves and the shader cache in <folder of nascar09.exe>\userdata,
//  - reads the settings from nascar09.toml beside the exe (the cvars in offline_setup.cpp; BUILDING.md "Settings"),
//  - uses the ReGPU renderer (rexgpu-regpu.dll beside the exe).
#pragma once

#include <filesystem>

struct ImFont;
struct ImFontAtlas;

namespace rex {
struct PathConfig;
struct RuntimeConfig;
}  // namespace rex

namespace nascar {

void ConfigurePaths(rex::PathConfig& paths);
void ApplyStartSettings(rex::RuntimeConfig& config);
rex::PathConfig FinalizePaths(const rex::PathConfig& defaults);
void NotePresent();   // every presented frame: the button icons follow the controller

}  // namespace nascar
