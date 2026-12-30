#pragma once
// [nascargfx] 29 Nov: the game's own graphics switches, live, from F1 > SETTINGS > GAME GRAPHICS
// (src/offline/offline_setup.cpp, GfxOptions). Included once, from nascar_hooks.h. Hooks: config/nascar_hooks.toml
// ([nascargfx] entries). Every default is the game's own value: nothing changes until the player changes a row.
//
// Where NASCAR 09 keeps them (static RE, 29 Nov; docs/NASCAR09_NOTES.md "29 Nov: game graphics settings"):
//  1. Render switches. sub_8227CC98 (render frame setup, every rendered frame, from the render task sub_8222FC88)
//     builds the frame's flag word with sub_8259B748(flags, index, on). Index = row of the name table at
//     0x82AD3198 ({name, byte} x 8). The sources are bytes in .data that only this function reads (no game code
//     writes them, except Overlays 0x82AD4FF4), so writing them before they are read changes the frame at once:
//       0x82AD4FEE PostMotionBlurOn (3)   image 1      0x82AD4FEF DirectShadowsOn (11)   image 1
//       0x82AD4FF0 AmbientShadowsOn (12)  image 1      0x82AD4FF1 ParticlesOn (10)       image 1
//       0x82AD4FED ToneMappingOn (28)     image 1      0x82C82680 PostDOFOn (4)          bss 0 (never set:
//                                                                                        the console has no DOF)
//       0x82C82681 PostVignetteOn (9): the current camera's EnableVignette (getter sub_822023B8, camera +0x2F8),
//                  stored at 0x8227D5D8 every frame, read at 0x8227D650.
//     Not offered: PostCombineOn 0x82AD4FEC (the final HDR combine), Msaa4xOn 0x82AD4FF6 (0 on the console;
//     ReGPU has its own MSAA), EnableCommandBuffers 0x82AD4FF2, UIDisplayedOn 0x82AD4FF3, debug views.
//     Hook Gfx_FrameFlags at 0x8227D5E0 (after the vignette store, before the first flag read 0x8227D5E8).
//  2. Shadow cascades. sub_82226F78 (from sub_822270C0, every frame) copies the current camera's cascade values
//     (camera file keys CascBaseShadowVolumeSize, CascShadowVolumeSizeRatio, CascVolumeZScale, CascVolumeOverlap,
//     CascFalloffRange; camera +0x2C4..+0x2D4, defaults 12 / 4 / 2 / ? / 0.25, parser sub_822084C0) into the
//     frame's view (r31): +0x60 base size, +0x64 size ratio, +0x68 z scale, +0x6C overlap, +0x70 falloff.
//     Hook Gfx_ShadowCascades at 0x82227020 (after the copy; r30 = camera, 0 when there is none) scales +0x60
//     (first cascade: smaller = sharper near shadows) and +0x64 (each next cascade: bigger = shadows further out).
//  3. [nascargfx2] LOD manager values (Detail distance / Draw distance / Car detail): LodApply below, called from
//     Gfx_FrameFlags (no hook of its own).
// Dead on the Xbox build (not offered, notes): the player profile's "Graphic Options" (Shadows, Special FX, Track
// Detail, Max Visible Vehicles; object G+0x34, sub_822B13F8): no code reads their values.
//
// Measuring (main session): environment NASCAR_GFX_FPS_LOG=<seconds> logs
//   "[nascargfx] fps <s> s: avg <fps> (<frames> frames, worst <ms> ms) | <settings>"
// every <seconds>, counted on the game's render frame setup (one call per drawn frame).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>

// [nascargfx] saved in nascar09.toml by the F1 rows (SetAndSave); the hooks read them every frame.
REXCVAR_DEFINE_BOOL(nascar_gfx_shadows, true, "NASCAR",
                    "Game graphics: sun shadows of cars, walls and stands (the game's DirectShadowsOn; true = original)");
REXCVAR_DEFINE_INT32(nascar_gfx_shadow_distance, 100, "NASCAR",
                     "Game graphics: shadow cascade size ratio in percent of the camera's own (100 = original, "
                     "125 / 150 = shadows drawn further out, above the console)");
REXCVAR_DEFINE_INT32(nascar_gfx_shadow_sharpness, 100, "NASCAR",
                     "Game graphics: first shadow cascade size in percent of the camera's own (100 = original, "
                     "75 / 50 = sharper close shadows)");
REXCVAR_DEFINE_BOOL(nascar_gfx_ambient_shadows, true, "NASCAR",
                    "Game graphics: soft ambient shadows under and around the cars (AmbientShadowsOn; true = original)");
REXCVAR_DEFINE_BOOL(nascar_gfx_motion_blur, true, "NASCAR",
                    "Game graphics: motion blur (PostMotionBlurOn; true = original)");
REXCVAR_DEFINE_BOOL(nascar_gfx_dof, false, "NASCAR",
                    "Game graphics: depth of field from the camera files (PostDOFOn; false = original, the console "
                    "never turns it on)");
REXCVAR_DEFINE_INT32(nascar_gfx_vignette, 0, "NASCAR",
                     "Game graphics: vignette (darker screen corners): 0 = the camera's own (original), 1 = on for "
                     "every camera, 2 = off");
REXCVAR_DEFINE_BOOL(nascar_gfx_tone_mapping, true, "NASCAR",
                    "Game graphics: HDR tone mapping (ToneMappingOn; true = original)");
REXCVAR_DEFINE_BOOL(nascar_gfx_particles, true, "NASCAR",
                    "Game graphics: smoke, sparks, dust and spray (ParticlesOn; true = original)");
// [nascargfx2] LOD manager values (RacingLODManager.xml, see "LOD manager" below), percent of the game's own.
REXCVAR_DEFINE_INT32(nascar_gfx_detail_distance, 100, "NASCAR",
                     "Game graphics: model detail distance in percent (ModelLODs screen-size thresholds divided by it; "
                     "100 = original, 150 / 200 / 300 = full detail further away, above the console)");
REXCVAR_DEFINE_INT32(nascar_gfx_draw_distance, 100, "NASCAR",
                     "Game graphics: draw distance of track-side objects in percent (FarClipPlane x it; 100 = "
                     "original, 150 / 200 = above the console)");
REXCVAR_DEFINE_INT32(nascar_gfx_car_detail, 100, "NASCAR",
                     "Game graphics: how many cars get the detailed models, in percent of the game's LOD budget "
                     "(ModelLODPoolBudget / ModelLODPools x it; 100 = original: 3 cars at full detail)");

namespace ngfx {

inline uint8_t* Mem(uint32_t addr) {
  if (addr < 0x10000) return nullptr;
  return REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(addr);
}
inline void PutByte(uint32_t addr, uint8_t v) {
  if (uint8_t* p = Mem(addr)) *p = v;
}
inline uint8_t GetByte(uint32_t addr) {
  const uint8_t* p = Mem(addr);
  return p ? *p : 0;
}
inline float GetFloat(uint32_t addr) {
  const uint8_t* p = Mem(addr);
  if (!p) return 0.0f;
  const uint32_t u = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}
inline void PutFloat(uint32_t addr, float f) {
  uint8_t* p = Mem(addr);
  if (!p) return;
  uint32_t u;
  std::memcpy(&u, &f, 4);
  p[0] = uint8_t(u >> 24); p[1] = uint8_t(u >> 16); p[2] = uint8_t(u >> 8); p[3] = uint8_t(u);
}

// The guest bytes (see the top of this file).
constexpr uint32_t kMotionBlur = 0x82AD4FEE, kDirectShadows = 0x82AD4FEF, kAmbientShadows = 0x82AD4FF0,
                   kParticles = 0x82AD4FF1, kToneMapping = 0x82AD4FED, kDof = 0x82C82680, kVignette = 0x82C82681;

inline int Pct(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// One line with every setting (for the change log and the fps log).
inline std::string Summary() {
  std::string s = "shadows " + std::string(REXCVAR_GET(nascar_gfx_shadows) ? "on" : "off");
  s += ", shadow ratio " + std::to_string(Pct(REXCVAR_GET(nascar_gfx_shadow_distance), 50, 200)) + "%";
  s += ", first cascade " + std::to_string(Pct(REXCVAR_GET(nascar_gfx_shadow_sharpness), 25, 200)) + "%";
  s += ", ambient shadows " + std::string(REXCVAR_GET(nascar_gfx_ambient_shadows) ? "on" : "off");
  s += ", motion blur " + std::string(REXCVAR_GET(nascar_gfx_motion_blur) ? "on" : "off");
  s += ", dof " + std::string(REXCVAR_GET(nascar_gfx_dof) ? "on" : "off");
  const int vig = REXCVAR_GET(nascar_gfx_vignette);
  s += ", vignette " + std::string(vig == 1 ? "on" : vig == 2 ? "off" : "camera");
  s += ", tone mapping " + std::string(REXCVAR_GET(nascar_gfx_tone_mapping) ? "on" : "off");
  s += ", particles " + std::string(REXCVAR_GET(nascar_gfx_particles) ? "on" : "off");
  s += ", detail distance " + std::to_string(REXCVAR_GET(nascar_gfx_detail_distance)) + "%";   // [nascargfx2]
  s += ", draw distance " + std::to_string(REXCVAR_GET(nascar_gfx_draw_distance)) + "%";
  s += ", car detail " + std::to_string(REXCVAR_GET(nascar_gfx_car_detail)) + "%";
  return s;
}

// A key of all values: the hooks log once when it changes.
inline uint32_t Key() {
  return (REXCVAR_GET(nascar_gfx_shadows) ? 1u : 0u) | (REXCVAR_GET(nascar_gfx_ambient_shadows) ? 2u : 0u) |
         (REXCVAR_GET(nascar_gfx_motion_blur) ? 4u : 0u) | (REXCVAR_GET(nascar_gfx_dof) ? 8u : 0u) |
         (REXCVAR_GET(nascar_gfx_tone_mapping) ? 16u : 0u) | (REXCVAR_GET(nascar_gfx_particles) ? 32u : 0u) |
         (uint32_t(REXCVAR_GET(nascar_gfx_vignette) & 3) << 6) |
         (uint32_t(Pct(REXCVAR_GET(nascar_gfx_shadow_distance), 50, 200)) << 8) |
         (uint32_t(Pct(REXCVAR_GET(nascar_gfx_shadow_sharpness), 25, 200)) << 16);
}

// NASCAR_GFX_FPS_LOG=<seconds>: average frame rate of the drawn frames (0 / unset = off).
inline void FpsTick() {
  static const double period = [] {
    const char* e = std::getenv("NASCAR_GFX_FPS_LOG");
    const double v = e ? std::atof(e) : 0.0;
    return v > 0.0 && v <= 600.0 ? v : 0.0;
  }();
  if (period <= 0.0) return;
  using clock = std::chrono::steady_clock;
  static clock::time_point start = clock::now(), last = start;
  static uint32_t frames = 0;
  static double worst = 0.0;
  const auto now = clock::now();
  const double dt = std::chrono::duration<double>(now - last).count();
  last = now;
  if (frames > 0 && dt > worst) worst = dt;
  ++frames;
  const double span = std::chrono::duration<double>(now - start).count();
  if (span < period) return;
  REXKRNL_INFO("[nascargfx] fps {:.1f} s: avg {:.1f} ({} frames, worst {:.1f} ms) | {}", span,
              span > 0.0 ? (frames - 1) / span : 0.0, frames - 1, worst * 1000.0, Summary());
  start = now;
  frames = 1;
  worst = 0.0;
}


// ---------------------------------------------------------------- [nascargfx2] LOD manager
// RacingLODManager.xml (qkl_boot.ast; schema setupLODManager.xml) is parsed once at boot into the LOD manager
// *0x82DEA8F0 (sub_825B9610). Layout (static RE, 29 Nov):
//   mgr+0x0C / +0x14  variable types (descriptor vars) array / count; desc+0x10 = name hash (sub_82599660:
//                     FNV-1a 32 of the upper-case name), desc+0x14 = 0 int / 1 float, desc values = its defaults
//   mgr+0x1C / +0x24  scenes array / count, 0x20 bytes each: +0 name hash, +0x0C = var* per type index
//   var (vtable 0x82084590, ctor sub_825A9BE8): +0x18 desc, +0x1C 1 = use the desc's values, +0x20 size in
//                     bytes, +0x24 level count (byte), +0x28 values (big-endian int32 / float)
// The renderer reads the values through these pointers every frame (sub_825C77F8 car / object LOD: first level
// whose ModelLODs threshold <= the model's screen size; sub_825C21B8 FarClipPlane: cull when farther;
// sub_825A9F10 updateModeLODBudgetPools: ModelLODPoolBudget / ModelLODPoolCost = cars per LOD level; sub_825A9DB0
// ModelLODPools), so scaling the values in place is live. The game's own values are kept per array and written
// back at 100 %. The walk runs every 60 frames and at once when a value changes; arrays the game rewrote are
// learned again (the value we last wrote no longer matches).
constexpr uint32_t Fnv1aUpper(const char* s) {
  uint32_t h = 0x811C9DC5u;
  for (; *s && *s != '.'; ++s) {
    uint32_t c = uint8_t(*s);
    if (c >= 'a' && c <= 'z') c -= 0x20;
    h = (c ^ h) * 0x01000193u;
  }
  return h;
}
inline uint32_t U32(uint32_t addr) {
  const uint8_t* p = Mem(addr);
  return p ? (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3] : 0;
}
inline void PutU32(uint32_t addr, uint32_t v) {
  uint8_t* p = Mem(addr);
  if (!p) return;
  p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
}
inline bool GuestPtr(uint32_t a) { return a >= 0x40000000u && (a & 3) == 0; }

enum LodKind { kLodNone, kModelLODs, kFarClip, kPoolBudget, kPools };
struct LodArray {
  LodKind kind = kLodNone;
  bool is_float = false;
  uint32_t count = 0;
  uint32_t orig[16] = {};
  uint32_t written[16] = {};
};

inline uint32_t LodScaled(LodKind kind, bool is_float, uint32_t raw, int detail, int draw, int cars) {
  if (is_float) {
    float f;
    std::memcpy(&f, &raw, 4);
    if (!(f > 0.0f)) return raw;   // -1 = never culled / unused level
    const int pct = kind == kFarClip ? draw : kind == kPoolBudget ? cars : 100;
    if (kind == kModelLODs) f = f * 100.0f / float(detail);
    else f = f * float(pct) / 100.0f;
    uint32_t out;
    std::memcpy(&out, &f, 4);
    return out;
  }
  const int32_t v = int32_t(raw);
  if (v <= 0) return raw;
  if (kind == kModelLODs) {   // screen-size threshold: smaller = the detailed model stays on further away
    const int32_t n = (v * 100 + detail / 2) / detail;
    return uint32_t(n < 1 ? 1 : n);
  }
  if (kind == kPools) return uint32_t(int32_t((int64_t(v) * cars + 50) / 100));
  return raw;
}

inline void LodApply(bool force) {
  static uint32_t frame = 0;
  static uint32_t last_key = 0xFFFFFFFFu;
  const int detail = Pct(REXCVAR_GET(nascar_gfx_detail_distance), 100, 400);
  const int draw = 100;   // [nascarrows] Draw distance row removed 4 Dec: the game's own far clip
  const int cars = Pct(REXCVAR_GET(nascar_gfx_car_detail), 100, 2000);
  const uint32_t key = uint32_t(detail) | uint32_t(draw) << 10 | uint32_t(cars) << 20;
  const bool changed = key != last_key;
  if (!force && !changed && (++frame % 60) != 0) return;
  const uint32_t mgr = U32(0x82DEA8F0);
  if (!GuestPtr(mgr)) return;
  const uint32_t ntypes = U32(mgr + 0x14), types = U32(mgr + 0x0C);
  const uint32_t nscenes = U32(mgr + 0x24), scenes = U32(mgr + 0x1C);
  if (ntypes == 0 || ntypes > 64 || !GuestPtr(types) || nscenes > 4096 || (nscenes && !GuestPtr(scenes))) return;
  static constexpr uint32_t kHashModelLODs = Fnv1aUpper("ModelLODs"), kHashFarClip = Fnv1aUpper("FarClipPlane"),
                            kHashBudget = Fnv1aUpper("ModelLODPoolBudget"), kHashPools = Fnv1aUpper("ModelLODPools");
  LodKind kinds[64] = {};
  bool floats[64] = {};
  bool any = false;
  for (uint32_t t = 0; t < ntypes; ++t) {
    const uint32_t desc = U32(types + 4 * t);
    if (!GuestPtr(desc)) continue;
    const uint32_t h = U32(desc + 0x10);
    kinds[t] = h == kHashModelLODs ? kModelLODs : h == kHashFarClip ? kFarClip : h == kHashBudget ? kPoolBudget
             : h == kHashPools ? kPools : kLodNone;
    floats[t] = U32(desc + 0x14) == 1;
    any = any || kinds[t] != kLodNone;
  }
  if (!any) return;
  static std::unordered_map<uint32_t, LodArray> arrays;   // values address -> the game's own values
  uint32_t touched[5] = {}, writes = 0;
  auto visit = [&](uint32_t var, uint32_t t) {
    if (!GuestPtr(var) || kinds[t] == kLodNone) return;
    if (GetByte(var + 0x1C) != 0) return;   // uses the type's defaults (visited as the descriptor)
    const uint32_t values = U32(var + 0x28), bytes = U32(var + 0x20);
    if (!GuestPtr(values) || bytes < 4 || bytes > 64 || (bytes & 3)) return;
    LodArray& a = arrays[values];
    const uint32_t n = bytes / 4;
    bool relearn = a.kind != kinds[t] || a.count != n;
    for (uint32_t i = 0; i < n && !relearn; ++i) relearn = U32(values + 4 * i) != a.written[i];
    if (relearn) {
      a.kind = kinds[t];
      a.is_float = floats[t];
      a.count = n;
      for (uint32_t i = 0; i < n; ++i) a.orig[i] = a.written[i] = U32(values + 4 * i);
    }
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t want = LodScaled(a.kind, a.is_float, a.orig[i], detail, draw, cars);
      if (want != a.written[i] || U32(values + 4 * i) != want) {
        PutU32(values + 4 * i, want);
        a.written[i] = want;
        ++writes;
      }
    }
    ++touched[a.kind];
  };
  for (uint32_t t = 0; t < ntypes; ++t) visit(U32(types + 4 * t), t);   // defaults (scenes without the key)
  for (uint32_t s = 0; s < nscenes; ++s) {
    const uint32_t vars = U32(scenes + 0x20 * s + 0x0C);
    if (!GuestPtr(vars)) continue;
    for (uint32_t t = 0; t < ntypes; ++t) visit(U32(vars + 4 * t), t);
  }
  if (changed || writes) {
    // the fps / change logs show the percentages; this line also counts what was found (first run: the layout check)
    REXKRNL_INFO("[nascargfx] lod: {} scenes, {} types; arrays ModelLODs {}, FarClipPlane {}, budget {}, pools {}; "
                 "detail {}%, draw {}%, cars {}%; {} values written", nscenes, ntypes, touched[kModelLODs],
                 touched[kFarClip], touched[kPoolBudget], touched[kPools], detail, draw, cars, writes);
  }
  last_key = key;
}

}  // namespace ngfx

// [nascargfx] 0x8227D5E0 in sub_8227CC98, every drawn frame, before the frame's render flags are read. r30 is only
// there because a hook needs a register (= 0x82C80000 here, not used).
void Gfx_FrameFlags(PPCRegister& r30) {
  (void)r30;
  using namespace ngfx;
  PutByte(kDirectShadows, REXCVAR_GET(nascar_gfx_shadows) ? 1 : 0);
  PutByte(kAmbientShadows, REXCVAR_GET(nascar_gfx_ambient_shadows) ? 1 : 0);
  PutByte(kMotionBlur, REXCVAR_GET(nascar_gfx_motion_blur) ? 1 : 0);
  PutByte(kDof, REXCVAR_GET(nascar_gfx_dof) ? 1 : 0);
  PutByte(kToneMapping, 1);   // [nascarrows] row removed 4 Dec: always the game's own value
  PutByte(kParticles, REXCVAR_GET(nascar_gfx_particles) ? 1 : 0);
  const int vig = REXCVAR_GET(nascar_gfx_vignette);
  const uint8_t camera_vignette = GetByte(kVignette);   // the camera's own value, just stored by the game
  if (vig == 1) PutByte(kVignette, 1);
  else if (vig == 2) PutByte(kVignette, 0);
  static std::atomic<uint32_t> logged{0xFFFFFFFFu};
  const uint32_t key = Key() | (uint32_t(camera_vignette) << 24);
  if (logged.exchange(key) != key)
    REXKRNL_INFO("[nascargfx] frame switches: {} (camera vignette {})", Summary(), camera_vignette ? "on" : "off");
  LodApply(false);   // [nascargfx2] LOD manager values (every 60 frames / on a change)
  FpsTick();
}

// [nascargfx] 0x82227020 in sub_82226F78, every frame, right after the camera's cascade values were copied into the
// frame's view (r31). r30 = the camera (0: no camera, the view keeps whatever it had: left alone).
void Gfx_ShadowCascades(PPCRegister& r30, PPCRegister& r31) {
  using namespace ngfx;
  if (r30.u32 == 0 || r31.u32 < 0x10000) return;
  const int dist = Pct(REXCVAR_GET(nascar_gfx_shadow_distance), 50, 200);
  const int sharp = Pct(REXCVAR_GET(nascar_gfx_shadow_sharpness), 25, 200);
  const float base = GetFloat(r31.u32 + 0x60), ratio = GetFloat(r31.u32 + 0x64);
  // one line per camera value set (cockpit, chase, TV ... each has its own), so the notes can list them
  static std::atomic<uint64_t> logged{0};
  uint32_t b, r;
  std::memcpy(&b, &base, 4);
  std::memcpy(&r, &ratio, 4);
  const uint64_t key = (uint64_t(b) << 32 | r) ^ (uint64_t(dist) << 8) ^ uint64_t(sharp);
  if (logged.exchange(key) != key)
    REXKRNL_INFO("[nascargfx] shadow cascades: camera base {:.2f} ratio {:.2f} zscale {:.2f} overlap {:.2f} falloff "
                "{:.2f} -> base x{:.2f} ratio x{:.2f}", base, ratio, GetFloat(r31.u32 + 0x68),
                GetFloat(r31.u32 + 0x6C), GetFloat(r31.u32 + 0x70), sharp / 100.0, dist / 100.0);
  if (sharp != 100 && base > 0.0f) PutFloat(r31.u32 + 0x60, base * float(sharp) / 100.0f);
  if (dist != 100 && ratio > 0.0f) PutFloat(r31.u32 + 0x64, ratio * float(dist) / 100.0f);
}
