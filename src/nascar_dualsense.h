#pragma once
// [dualsense2] NASCAR 09: DualSense adaptive triggers and crisp rumble pulses driven by the player's car, the way
// racing games do it (brake firmer than the gas, the brake pulses when the wheels lock, the gas buzzes on wheelspin
// and knocks lightly at the rev limiter). F1 > CONTROLLER > DUALSENSE > Adaptive triggers (cvar
// nascar_dualsense_triggers on / off, src/offline/offline_setup.cpp -> g_nascar_ds_triggers).
//
// Driven from two existing hooks (nascar_hooks.h, config/nascar_hooks.toml; no new codegen entries):
//  FpsProbe_PlayerPhys (sub_82364900 entry, the player vehicle's physics step)  -> ndsx::NotePlayer(r3)
//  FpsProbe_SimUpdate  (sub_822572C8 entry, once per simulation frame)        -> ndsx::Tick()
// The SDK (rex/input/sdl/dualsense.h, [dualsense2]; our addition to the SDK, not in upstream: without it this file does nothing) applies the effects to every DualSense. Its 250 ms lease ends
// them by itself when the race stops (menus, pause, replays, loading): the trigger cvars ("off") apply again.
// The game's own rumble is kept; the pulses go on top (SDK: larger of the two per motor, Vibration and Rumble rows).
//
// Player vehicle (r3 of sub_82364900; static RE of the ISI HDV model; doubles unless noted):
//  +15012/15016/15020 float velocity, m/s (|v| * 2.2369 = mph, [fpsprobe])   +15028 u32 control type (2 player, 4 AI)
//  +17360 s32 gear (-1 R, 0 N, 1..; ratio = double +27304 + 8 * gear)        +27132 u32 drive layout (0 RWD, 1 4WD, 2 FWD)
//  +26632 engine speed, rad/s (sub_8236AD88; idle clamp +26672, max +26680)
//  +26776 rev limit (same units; sub_823372D8 cuts the throttle above it)     +27652 s32 limiter cut ticks (> 0 = cutting)
//  +28152 float throttle pedal, +28100 float brake pedal (filtered input, [fpsprobe] thr / brk)
//  Wheels: base +19472 + i * 1328, i = 0 FL, 1 FR, 2 RL, 3 RR (sub_82337218 picks 2,3 for RWD):
//   +152 rotation angle, +168 spin rad/s (sub_82341E90 turns the wheel by these), radius = +464 + +472 * |spin|
//   (sub_82350D38), +400 u8 wheel detached, +596 u32 ground contact (0 = in the air; contact +60 = surface
//   material), +752 suspension load, N.
//  Race clock: double 0x82BB3AA8, seconds (stops in pause).
// NASCAR_DS_PROBE=1: "[dualsense2] probe ..." every 250 ms (slip, loads, surfaces, impacts, effects) for tuning.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#if __has_include(<rex/input/sdl/dualsense.h>)
#include <rex/input/sdl/dualsense.h>
#include <rex/logging.h>

// F1 > CONTROLLER > Adaptive triggers (src/offline/offline_setup.cpp, ApplyDualSenseTriggers).
extern std::atomic<bool> g_nascar_ds_triggers;

namespace ndsx {

inline std::atomic<uint32_t> g_player{0};
inline std::atomic<int64_t> g_player_ns{0};
inline int64_t NowNs() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
constexpr int64_t kMs = 1000000;

inline uint8_t U8(uint32_t a) { const uint8_t* p = nhook::Ptr(a); return p ? p[0] : 0; }
inline int32_t S32(uint32_t a) { return int32_t(nhook::U32(a)); }
inline float F32(uint32_t a) { const uint32_t v = nhook::U32(a); float f; std::memcpy(&f, &v, 4); return f; }
inline double F64(uint32_t a) {
  const uint64_t v = (uint64_t(nhook::U32(a)) << 32) | nhook::U32(a + 4);
  double d; std::memcpy(&d, &v, 8); return d;
}
inline float Clamp01(float x) { return !(x > 0.f) ? 0.f : x > 1.f ? 1.f : x; }
inline bool Probe() {
  static const bool on = [] { const char* e = std::getenv("NASCAR_DS_PROBE"); return e && *e == '1'; }();
  return on;
}

// sub_82364900 entry (sim thread): the player's car (control type 2) steps.
inline void NotePlayer(uint32_t veh) {
  if (!nhook::Valid(veh) || nhook::U32(veh + 15028) != 2) return;
  g_player.store(veh, std::memory_order_relaxed);
  g_player_ns.store(NowNs(), std::memory_order_relaxed);
}

struct State {
  uint32_t veh = 0;
  bool live = false;
  double race_t = -1.0;
  int64_t moved_ns = 0;            // when the race clock last moved
  bool have_v = false;
  float v[3] = {}, a_s[3] = {};    // last velocity, smoothed acceleration
  bool have_load = false;
  double load[4] = {};
  float rough = 0.f, impact = 0.f;
  int gear = 0;
  int lock_lvl = 0, spin_lvl = 0;
  int64_t lock_hold = 0, spin_hold = 0, limiter_until = 0;
  int64_t next_impact = 0, next_tick = 0, next_log = 0;
  const char* r2 = "off";
  const char* l2 = "off";
};
inline State g_st;   // sim thread only

inline void Stop(State& S) {
  if (S.live) {
    rex::input::sdl::DualSenseClearTriggerEffects();
    REXKRNL_INFO("[dualsense2] race effects off");
  }
  S = State{};
}

// A level that rises at once and falls only after it has been lower for hold_ms (no flicker between effects).
inline void Level(int want, int& lvl, int64_t& hold, int64_t now, int64_t hold_ms) {
  if (want >= lvl) { lvl = want; hold = now + hold_ms * kMs; }
  else if (now >= hold) { lvl = want; hold = now + hold_ms * kMs; }
}

// Once per simulation frame (sim thread).
inline void Tick() {
  State& S = g_st;
  const int64_t now = NowNs();
  if (!g_nascar_ds_triggers.load(std::memory_order_relaxed)) { Stop(S); return; }
  const uint32_t veh = g_player.load(std::memory_order_relaxed);
  // Driving = the player's car stepped in the last 250 ms (menus, replays: it does not).
  if (!nhook::Valid(veh) || now - g_player_ns.load(std::memory_order_relaxed) > 250 * kMs) { Stop(S); return; }
  if (S.veh != veh) { Stop(S); S.veh = veh; S.moved_ns = now; }
  const double rt = F64(0x82BB3AA8);
  double dt = 0.0;
  if (rt != S.race_t) { dt = rt - S.race_t; S.race_t = rt; S.moved_ns = now; }
  if (now - S.moved_ns > 250 * kMs) { Stop(S); S.veh = veh; S.race_t = rt; return; }   // paused
  if (!(dt > 0.0)) return;               // no race step this frame: the last effects stay (lease 250 ms)
  if (dt > 0.25) { S.have_v = false; S.have_load = false; dt = 0.25; }   // a jump in the clock: no impact from it

  // ---- the car
  const float vel[3] = {F32(veh + 15012), F32(veh + 15016), F32(veh + 15020)};
  const float speed = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
  if (!std::isfinite(speed) || speed > 200.f) return;
  const float thr = Clamp01(F32(veh + 28152)), brk = Clamp01(F32(veh + 28100));
  const int gear = S32(veh + 17360);
  const uint32_t layout = nhook::U32(veh + 27132);
  float slip[4] = {}, load_rel = 0.f;
  bool ground[4] = {};
  int grounded = 0;
  double load[4] = {};
  const float vref = std::max(speed, 4.0f);
  for (int i = 0; i < 4; ++i) {
    const uint32_t w = veh + 19472 + 1328u * uint32_t(i);
    const double spin = std::fabs(F64(w + 168));
    double radius = F64(w + 464) + F64(w + 472) * spin;
    if (!(radius > 0.15 && radius < 0.8)) radius = 0.35;
    ground[i] = nhook::U32(w + 596) != 0 && U8(w + 400) == 0;
    slip[i] = std::isfinite(spin) ? float((spin * radius - speed) / vref) : 0.f;
    load[i] = F64(w + 752);
    if (!std::isfinite(load[i])) load[i] = 0.0;
    if (ground[i]) {
      ++grounded;
      if (S.have_load) {
        const double mean = std::max(0.5 * (load[i] + S.load[i]), 500.0);
        load_rel += float(std::fabs(load[i] - S.load[i]) / mean);
      }
    }
  }
  std::memcpy(S.load, load, sizeof(load));
  S.have_load = true;

  // Lock-up while braking: the fronts (and the rears, a bit less) turn slower than the car moves.
  float lock = 0.f;
  if (brk > 0.08f && speed > 5.f) {
    for (int i = 0; i < 4; ++i)
      if (ground[i]) lock = std::max(lock, -slip[i] * (i < 2 ? 1.0f : 0.8f));
  }
  Level(lock > 0.65f ? 3 : lock > 0.35f ? 2 : lock > 0.15f ? 1 : 0, S.lock_lvl, S.lock_hold, now, 120);
  // Wheelspin on the gas: the driven wheels turn faster than the car moves.
  float spin = 0.f;
  if (thr > 0.15f && gear >= 1) {
    for (int i = 0; i < 4; ++i) {
      const bool driven = layout == 1 || (layout == 2 ? i < 2 : i >= 2);
      if (driven && ground[i]) spin = std::max(spin, slip[i]);
    }
  }
  Level(spin > 0.5f ? 3 : spin > 0.25f ? 2 : spin > 0.10f ? 1 : 0, S.spin_lvl, S.spin_hold, now, 150);
  // Rev limiter: the engine's own cut (sub_823372D8) or right at the limit with the gas down.
  const double rpm = F64(veh + 26632), limit = F64(veh + 26776);
  if (thr > 0.5f && speed > 3.f && (S32(veh + 27652) > 0 || (limit > 50.0 && rpm >= 0.995 * limit)))
    S.limiter_until = now + 150 * kMs;

  // ---- triggers (Sony zones 0..9 from rest to fully pulled, strengths 1..8, frequency Hz)
  // R2 gas: free first 20%, then a light slope 1 -> 3; wheelspin stiffens it, then buzzes; the limiter knocks.
  S.r2 = S.spin_lvl == 3 ? "vibrate:2,7,45"
       : S.spin_lvl == 2 ? "vibrate:2,5,38"
       : S.spin_lvl == 1 ? "slope:2,9,3,6"
       : now < S.limiter_until ? "vibrate:3,2,22"
       : "slope:2,9,1,3";
  // L2 brake: firm from the first 10%, rising 3 -> 7; lock-up pulses (ABS-like), harder the deeper the lock.
  S.l2 = S.lock_lvl == 3 ? "vibrate:1,8,22"
       : S.lock_lvl == 2 ? "vibrate:1,6,17"
       : S.lock_lvl == 1 ? "vibrate:1,4,13"
       : "slope:1,8,3,7";
  rex::input::sdl::DualSenseSetTriggerEffects(S.r2, S.l2, 250);
  if (!S.live) { S.live = true; REXKRNL_INFO("[dualsense2] race effects on (vehicle {:08X})", veh); }

  // ---- crisp rumble pulses (on top of the game's rumble)
  // Contact / wall / hard landing: the acceleration jumps above its recent level (m/s^2) in one step, more than the
  // tyres alone can do. Only the rise counts, so the step back after a hit is no second pulse.
  S.impact = 0.f;
  if (S.have_v) {
    float a[3], dv2 = 0.f, a2 = 0.f, s2 = 0.f;
    for (int k = 0; k < 3; ++k) {
      const float dv = vel[k] - S.v[k];
      dv2 += dv * dv;
      a[k] = dv / float(dt);
      a2 += a[k] * a[k];
      s2 += S.a_s[k] * S.a_s[k];
    }
    if (dv2 < 25.f * 25.f) {             // not a reset / teleport to the track
      S.impact = std::max(0.f, std::sqrt(a2) - std::sqrt(s2));
      const float f = float(std::min(1.0, dt / 0.12));
      for (int k = 0; k < 3; ++k) S.a_s[k] += (a[k] - S.a_s[k]) * f;
    } else {
      std::memset(S.a_s, 0, sizeof(S.a_s));
    }
  }
  std::memcpy(S.v, vel, sizeof(vel));
  S.have_v = true;
  // Kerbs / rumble strips / rough ground: the wheel loads jump from step to step.
  const float rough_now = grounded ? load_rel / float(grounded) : 0.f;
  S.rough += (rough_now - S.rough) * float(std::min(1.0, dt / 0.10));
  bool pulsed = false;
  if (S.impact > 35.f && now >= S.next_impact) {
    const float k = Clamp01((S.impact - 35.f) / 120.f);
    rex::input::sdl::DualSenseRumblePulse(uint16_t(22000 + 43000 * k), uint16_t(30000 + 35000 * k), uint32_t(60 + 90 * k));
    S.next_impact = now + 110 * kMs;
    S.next_tick = now + 90 * kMs;
    pulsed = true;
  }
  if (!pulsed && gear != S.gear && S.gear != 0 && gear >= 1 && speed > 2.f && now >= S.next_tick) {   // gear change
    rex::input::sdl::DualSenseRumblePulse(12000, 26000, 40);
    S.next_tick = now + 80 * kMs;
    pulsed = true;
  }
  S.gear = gear;
  if (!pulsed && S.rough > 0.22f && speed > 8.f && now >= S.next_tick) {   // "tak tak": short ticks on the light motor
    const float k = Clamp01((S.rough - 0.22f) / 0.4f);
    const uint16_t hi = uint16_t(14000 + 40000 * k);
    rex::input::sdl::DualSenseRumblePulse(uint16_t(hi * 0.35f), hi, 35);
    S.next_tick = now + 70 * kMs;
  }

  if (Probe() && now >= S.next_log) {
    S.next_log = now + 250 * kMs;
    std::string surf;
    char b[48];
    for (int i = 0; i < 4; ++i) {
      const uint32_t c = nhook::U32(veh + 19472 + 1328u * uint32_t(i) + 596);
      std::snprintf(b, sizeof(b), " %08X", nhook::Valid(c) ? nhook::U32(c + 60) : 0u);
      surf += b;
    }
    REXKRNL_INFO("[dualsense2] probe mph {:.1f} thr {:.2f} brk {:.2f} gear {} rpm {:.0f}/{:.0f} cut {} | slip {:.2f} {:.2f} "
                 "{:.2f} {:.2f} ground {}{}{}{} load {:.0f} {:.0f} {:.0f} {:.0f} | lock {:.2f}/{} spin {:.2f}/{} rough {:.3f} "
                 "impact {:.1f} | surface{} | R2 {} L2 {}",
                 speed * 2.2369f, thr, brk, gear, rpm * 9.5493, limit * 9.5493, S32(veh + 27652), slip[0], slip[1], slip[2],
                 slip[3], int(ground[0]), int(ground[1]), int(ground[2]), int(ground[3]), load[0], load[1], load[2], load[3],
                 lock, S.lock_lvl, spin, S.spin_lvl, S.rough, S.impact, surf, S.r2, S.l2);
  }
}

}  // namespace ndsx

#else   // the SDK has no DualSense effects
namespace ndsx {
inline void NotePlayer(uint32_t) {}
inline void Tick() {}
}  // namespace ndsx
#endif
