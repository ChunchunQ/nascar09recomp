// [nascarart] The ReGPU boot screen's art (and the theme music), taken from the player's own NASCAR 09 files at the
// first start. Nothing of the game is shipped or committed: the pieces are cached under <cache_root>\nascar_boot
// (userdata\cache\nascar_boot) and made again when the game files change.
//
//   music.xma   DAVIDROBIDOUX_NASCARTHEME_SNS (qkl_fe2ig.ast > sfx_stream.ast): EA's SNS blocks re-cut into 2048-byte
//               XMA2 packets (header "NXMA": rate, channels, packets)
//   logo.bgra   the NASCAR 09 wordmark keyed out of BILLBOARD_EA_NASCAR09_COL_SPEC.XPR (qkl_misc.ast, DXT3)
//   a.bgra, b.bgra, boot0..4.bgra   frames of nascar_ea_intro_video.vp6 (qkl_stream.ast; the burnout), decoded with
//               nascar_vp6.cpp. Pictures: header "NBGR", width, height, then top-down BGRA (straight alpha).
//   stamp.txt   written last: the format version and the game files' sizes / times (unchanged: nothing is redone)
//
// The game may be a folder (default.xex + qkl_*.ast) or a disc image (.iso, read in place through XDVDFS).
// Anything missing or unreadable: no file, and the screens stay plain (no error shown).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace nascar::assets {

// Starts the extraction once, on a thread of its own (a second call does nothing). `cache_root`: the SDK's cache
// folder (the pieces go to cache_root\nascar_boot). Sets NASCAR_BOOT_DIR for the ReGPU boot screen.
// NASCAR_BOOT_ART=0: nothing (plain screens, no music). NASCAR_BOOT_REEXTRACT=1: made again even when the stamp fits.
void Start(const std::filesystem::path& game, const std::filesystem::path& cache_root);

// The folder of the pieces (empty before Start).
std::filesystem::path Dir();
// The music file is there / every picture is there (the extraction may still be running for the rest).
bool MusicReady();
bool ArtReady();

// A cached picture by name ("logo", "a", "b", "boot0".."boot4"): top-down BGRA. False when it isn't there (yet).
bool LoadPicture(const std::string& name, std::vector<uint8_t>& bgra, int* w, int* h);

// The extraction itself, synchronously (Start's thread; tests). `log`: one line per step.
bool Extract(const std::filesystem::path& game, const std::filesystem::path& dir, std::string* log);

// Frames of the intro movie used for each picture (stream order, 29.97 fps).
struct FramePick { const char* name; int frame; };
extern const FramePick kFramePicks[7];

}  // namespace nascar::assets
