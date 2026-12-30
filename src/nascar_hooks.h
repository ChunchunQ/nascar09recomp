#pragma once
// Mid-function hooks for NASCAR 09 ([[midasm_hook]] entries in config/nascar_hooks.toml).
// Included once, from nascar09_app.h.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <thread>
#include <vector>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <rex/cvar.h>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>

// [nascar] 26 Nov (live frame rate): F1 > SETTINGS > Frame rate (src/offline/offline_setup.cpp). The hooks read it
// directly (an int: no registry lookup on the task due check).
REXCVAR_DECLARE(int32_t, nascar_fps);
// F1 > SETTINGS > Skip intros (src/offline/offline_setup.cpp): Boot_SkipIntroMovie below.
REXCVAR_DECLARE(bool, nascar_skip_intros);

namespace nhook {

inline const uint8_t* Ptr(uint32_t addr) {
  if (addr < 0x10000) return nullptr;
  return REX_KERNEL_MEMORY()->TranslateVirtual<const uint8_t*>(addr);
}

inline uint32_t U32(uint32_t addr) {
  const uint8_t* p = Ptr(addr);
  if (!p) return 0;
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

// Guest heap/data pointers are 4-byte aligned and above the first 64 KB.
inline bool Valid(uint32_t addr) { return addr >= 0x10000 && (addr & 3) == 0; }

inline std::string GuestStr(uint32_t addr, size_t max = 96) {
  std::string s;
  const uint8_t* p = Ptr(addr);
  if (!p) return "(null)";
  for (size_t i = 0; i < max && p[i]; ++i) s += (p[i] >= 32 && p[i] < 127) ? char(p[i]) : '?';
  return s;
}

}  // namespace nhook

// 0x82775180 in sub_82775140 (input/profile manager): r11 = entry of the user's device
// list, r28 = user. Returns true (= leave the function) when the entry or the object it
// points to is not set up yet, which happens while another thread rebuilds the list.
bool Input_DeviceListGuard(PPCRegister& r11, PPCRegister& r28) {
  uint32_t dev = r11.u32;
  if (nhook::Valid(dev) && nhook::Valid(nhook::U32(dev + 24))) return false;
  static std::atomic<int> n{0};
  if (n.fetch_add(1) < 20) {
    REXKRNL_WARN("[guard] input device list: user {:08X} entry {:08X} (count {}) not ready - skipped this poll",
                 r28.u32, dev, nhook::U32(r28.u32 + 32));
  }
  return true;
}


// Other walks over the same list (see config/nascar_hooks.toml). true = skip the entry.
bool Input_EntryGuard(PPCRegister& r11) {
  uint32_t dev = r11.u32;
  if (nhook::Valid(dev) && nhook::Valid(nhook::U32(dev + 24))) return false;
  static std::atomic<int> n{0};
  if (n.fetch_add(1) < 20) REXKRNL_WARN("[guard] input device entry {:08X} not set up - skipped", dev);
  return true;
}

bool Input_NullGuard(PPCRegister& r3) {
  if (r3.u32) return false;
  static std::atomic<int> n{0};
  if (n.fetch_add(1) < 20) REXKRNL_WARN("[guard] input device teardown: NULL entry skipped");
  return true;
}

namespace nfps {
// [nascar] 26 Nov: set when the OSDK lobby settings are read (Online_MatchupTimeout below): the player entered the
// online menus. Fps_TaskRate caps the task loops to 60 Hz from here, before any session is joined or created.
inline std::atomic<bool> g_online_entered{false};
}  // namespace nfps

// [public] The online hooks (NOBK.Online lobby, peer links, voice, room sizes) are not published.

namespace nlimits {
// Big-endian guest write, used by the frame-rate hooks below.
inline void Write(uint32_t addr, uint32_t value) {
  auto* p = REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(addr);
  p[0] = uint8_t(value >> 24); p[1] = uint8_t(value >> 16);
  p[2] = uint8_t(value >> 8); p[3] = uint8_t(value);
}
}  // namespace nlimits

// [nascar] 25 Nov: the game asks D3D for one flip every 2 vblanks (present parameters, interval TWO, set at
// 0x8237D8B8). SynchronizeToPresentationInterval (sub_827D22A0) maps it at 0x827D23A8: r10 = vblanks per
// flip. With nascar_fps > 30, every vblank (the vblank rate is then the frame rate).
// [nascar] 26 Nov (live frame rate): follows nfps::g_base_hz, the rate Fps_TaskRate runs the task loops at (the
// F1 setting, held during an online session); before the first task check the setting itself. 30: the game's own
// interval 2 again.
namespace nfps {
// nascar_fps as the hooks use it: 30 (the game's own lock) or 60..240.
inline int32_t FpsSetting() {
  const int32_t f = REXCVAR_GET(nascar_fps);
  return f > 30 ? std::min<int32_t>(f, 240) : 30;
}
// Base rate of the task loops (before the online 60 Hz cap); 0 = no task check yet. Set by Fps_TaskRate.
inline std::atomic<int32_t> g_base_hz{0};
inline int32_t BaseHz() {
  const int32_t b = g_base_hz.load(std::memory_order_relaxed);
  return b ? b : FpsSetting();
}
}  // namespace nfps
void Fps_PresentInterval(PPCRegister& r10) {
  static std::atomic<bool> unlocked{false};
  const int32_t hz = nfps::BaseHz();
  const bool u = hz > 30;
  if (unlocked.exchange(u) != u)
    REXKRNL_INFO("[fps] present interval {} ({} Hz, game interval {})", u ? 1 : r10.u32, hz, r10.u32);
  if (u && r10.u32 > 1) r10.u64 = 1;
}

// [nascar] 25 Nov: the game's EA task loops run at 30.0 Hz (float at 0x820151A0, f1 before the task
// constructor sub_823C4618): RenderLoop (real dt) and SimulationLoop (fixed step dt = 1/Hz). With nascar_fps > 30
// both run at nascar_fps (start time). NASCAR_FPS_SIM=0: RenderLoop only (A/B test).
// [nascar] 26 Nov (live frame rate): the task objects are remembered at every start (also at 30 fps), so
// Fps_TaskRate can change their rate when the F1 setting changes (30 <-> 60..180 without a restart).
inline int32_t FpsTarget() {
  const int32_t f = rex::cvar::Query<int32_t>("nascar_fps");
  return f > 30 ? std::min<int32_t>(f, 240) : 0;
}
namespace nfps {
// Rate the SimulationLoop task currently runs at when raised above 30 Hz (0 = untouched, 30 Hz).
inline std::atomic<int32_t> g_sim_hz{0};
// True on the sim thread while sub_82241970 runs its 360 Hz tick loop (sim > 30 Hz only).
inline thread_local bool t_in_phys_loop = false;
// Real time spent inside that loop on this thread: sum of finished runs + start of the current run (ns).
inline thread_local int64_t t_loop_total_ns = 0, t_loop_enter_ns = 0;
inline int64_t SteadyNs() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
inline int64_t LoopNs(int64_t now) { return t_loop_total_ns + (t_in_phys_loop ? now - t_loop_enter_ns : 0); }
// Task objects (sub_823C4618 constructor, r3) and the rates they were built with (0 = left at 30 Hz).
inline std::atomic<uint32_t> g_render_task{0}, g_sim_task{0};
inline std::atomic<int32_t> g_render_built{0}, g_sim_built{0};
}  // namespace nfps
void Fps_RenderLoopHz(PPCRegister& r3, PPCRegister& f1) {
  const int32_t f = FpsTarget();
  if (f) {
    REXKRNL_INFO("[fps] RenderLoop {} Hz -> {} Hz", f1.f64, f);
    f1.f64 = double(f);
  }
  nfps::g_render_task.store(r3.u32); nfps::g_render_built.store(f ? f : 30);
}
void Fps_SimulationLoopHz(PPCRegister& r3, PPCRegister& f1) {
  const char* sim = std::getenv("NASCAR_FPS_SIM");
  if (sim && std::string(sim) == "0") return;
  const int32_t f = FpsTarget();
  if (f) {
    REXKRNL_INFO("[fps] SimulationLoop {} Hz -> {} Hz", f1.f64, f);
    f1.f64 = double(f);
  }
  nfps::g_sim_hz.store(f ? f : 30, std::memory_order_relaxed);
  nfps::g_sim_task.store(r3.u32); nfps::g_sim_built.store(f ? f : 30);
}

// [nascar] 26 Nov: online races run at most 60 Hz (fair physics between peers; offline keeps nascar_fps).
// The task rate is changed at run time like sub_823C4018 does (+68 Hz float, +80 period ns = 1e9/Hz, +96 max step
// = 3 periods) from the due check of sub_823C42C8 (0x823C4318, r31 = task, task lock held). g_sim_hz follows the
// sim task.
// When to cap, NASCAR_FPS_ONLINE_CAP:
//  "entry" (default): from the moment the online menus are entered (OSDK lobby settings read, g_online_entered)
//     or, as a fallback, NetComm has peers; then kept until the game exits. The 26 Nov 11:45 test capped 180 -> 60
//     in the middle of the join (NetComm peers appear with XSessionCreate, 1 s before PeerConnectGameSuccess) and
//     the joiner stayed on "CONNECTING TO HOST" at driver select; the working join (08:29) ran at a steady 60 Hz.
//  "peers": old behaviour: "online" = NetComm (*0x82C4200C) has peers (+116 > 0), stable for 1 s; back to
//     nascar_fps when the peers are gone.
//  "0" / "off": no online cap (nascar_fps everywhere).
namespace nfps {
inline std::atomic<bool> g_online{false};
enum class CapMode { kOff, kEntry, kPeers };
inline CapMode OnlineCapMode() {
  static const CapMode m = [] {
    const char* e = std::getenv("NASCAR_FPS_ONLINE_CAP");
    const std::string v = e ? e : "";
    const CapMode r = (v == "0" || v == "off") ? CapMode::kOff : v == "peers" ? CapMode::kPeers : CapMode::kEntry;
    REXKRNL_INFO("[fps] online cap mode: {}", r == CapMode::kOff ? "off" : r == CapMode::kPeers ? "peers" : "entry");
    return r;
  }();
  return m;
}
// [nascar] 26 Nov (noon): the OSDK lobby settings are also read for an offline Race Now (the game logs in for its
// leaderboards), so "entry" alone capped offline races too. Entry mode now: capped from the online menus on, EXCEPT
// while a race runs with no NetComm peers (an offline race): the rate changes only when such a race starts or ends
// (loading, no network), never during a join. g_race_step_ns: last race clock step (Fps_RaceClockStep).
inline std::atomic<int64_t> g_race_step_ns{0};
inline std::atomic<uint32_t> g_peers{0};
inline bool OnlineNow() {
  const CapMode mode = OnlineCapMode();
  if (mode == CapMode::kOff) return false;
  static std::atomic<int64_t> next{0};
  static std::atomic<int> streak{0};
  const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
  int64_t n = next.load(std::memory_order_relaxed);
  const bool poll = now >= n && next.compare_exchange_strong(n, now + 250000000);
  if (poll) {
    const uint32_t nc = nhook::U32(0x82C4200C);
    const uint32_t p = nhook::Valid(nc) ? nhook::U32(nc + 116) : 0;
    g_peers.store(p < 64 ? p : 0, std::memory_order_relaxed);
  }
  if (mode == CapMode::kEntry && g_online_entered.load(std::memory_order_relaxed)) {
    if (!g_online.exchange(true)) REXKRNL_INFO("[fps] online menus entered: 60 Hz cap (offline races excepted)");
    const bool race = now - g_race_step_ns.load(std::memory_order_relaxed) < 1000000000;
    const bool solo = race && g_peers.load(std::memory_order_relaxed) == 0;
    static std::atomic<bool> was_solo{false};
    if (was_solo.exchange(solo) != solo)
      REXKRNL_INFO("[fps] {}", solo ? "race with no peers (offline): full frame rate" : "back to the online cap");
    return !solo;
  }
  if (poll) {
    const uint32_t peers = g_peers.load(std::memory_order_relaxed);
    const bool on = peers > 0 && peers < 64;
    if (on != g_online.load()) {
      if (streak.fetch_add(1) + 1 >= 4) {
        g_online.store(on); streak.store(0);
        if (on && mode == CapMode::kEntry) REXKRNL_INFO("[fps] online cap from NetComm peers ({}), menus not seen", peers);
      }
    } else {
      streak.store(0);
    }
  }
  return g_online.load(std::memory_order_relaxed);
}
inline void Write64(uint32_t a, int64_t v) { nlimits::Write(a, uint32_t(uint64_t(v) >> 32)); nlimits::Write(a + 4, uint32_t(v)); }
inline float TaskHz(uint32_t t) { const uint32_t v = nhook::U32(t + 68); float f; std::memcpy(&f, &v, 4); return f; }
inline void SetTaskHz(uint32_t t, int32_t hz) {
  const float f = float(hz);
  uint32_t b; std::memcpy(&b, &f, 4);
  nlimits::Write(t + 68, b);
  const int64_t period = int64_t(1e9 / double(hz) + 0.5);
  Write64(t + 80, period);
  Write64(t + 96, period * 3);
}
}  // namespace nfps
void Fps_TaskRate(PPCRegister& r31) {
  const uint32_t t = r31.u32;
  if (!t) return;
  const bool render = t == nfps::g_render_task.load(std::memory_order_relaxed);
  const bool sim = !render && t == nfps::g_sim_task.load(std::memory_order_relaxed);
  if (!render && !sim) return;
  // [nascar] 26 Nov (live frame rate): the base rate is the F1 setting nascar_fps (read on every check, an int),
  // not the rate the task was built with. While an online session has peers it is held (no rate change in the
  // middle of a session; the online cap below pins it to at most 60 Hz anyway); the new setting applies after it.
  // On a change the guest refresh rate follows (ReGPU's vblank: RefreshRateLoop in regpu_graphics_system.cpp
  // polls VdQueryVideoMode; ReGPU's frame cap follows that refresh too).
  const bool online = nfps::OnlineNow();
  const uint32_t peers = nfps::g_peers.load(std::memory_order_relaxed);
  const bool session = online && peers > 0 && peers < 64;
  int32_t base = nfps::g_base_hz.load(std::memory_order_relaxed);
  if (const int32_t setting = nfps::FpsSetting(); base != setting) {
    if (base == 0 || !session) {
      if (nfps::g_base_hz.compare_exchange_strong(base, setting) && base != 0) {
        REXKRNL_INFO("[fps] frame rate {} -> {} Hz (F1 setting, live)", base, setting);
        rex::cvar::SetFlagByName("video_mode_refresh_rate", std::to_string(setting > 30 ? std::clamp(setting, 60, 240) : 60));
      }
      base = nfps::g_base_hz.load(std::memory_order_relaxed);
    } else {
      static std::atomic<int32_t> told{0};
      if (told.exchange(setting) != setting)
        REXKRNL_INFO("[fps] frame rate {} Hz waits for the end of the online session ({} Hz now)", setting, base);
    }
  }
  const int32_t want = online ? std::min<int32_t>(base, 60) : base;
  if (std::fabs(nfps::TaskHz(t) - float(want)) < 0.01f) return;
  nfps::SetTaskHz(t, want);
  if (sim) nfps::g_sim_hz.store(want, std::memory_order_relaxed);
  REXKRNL_INFO("[fps] {}: {} {} Hz", online ? "online: capped to" : "offline:", render ? "RenderLoop" : "SimulationLoop", want);
}

// [nascar] 26 Nov: race clock. sub_82232498 (once per simulation step) in fixed-step mode stores the step
// dt = 1/30 (double 0x82013A48) to 0x82BB3AA0; race time 0x82BB3AA8 += it, and the 360 Hz physics clock
// (sub_82241970: ticks = race time * 360) plus the 30/8/1 Hz sub-steps and timers follow race time.
// At 0x822325DC (stfd f13,15008(r31)): with the SimulationLoop at N > 30 Hz, each step is 1/N s.
void Fps_RaceClockStep(PPCRegister& f13) {
  nfps::g_race_step_ns.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
  const int32_t hz = nfps::g_sim_hz.load(std::memory_order_relaxed);
  if (hz <= 30 || f13.f64 < 0.03 || f13.f64 > 0.035) return;   // only the stock 1/30 step
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) REXKRNL_INFO("[fps] race clock step {:.5f} -> {:.5f} s ({} Hz)", f13.f64, 1.0 / hz, hz);
  f13.f64 = 1.0 / double(hz);
}

// [nascar] 26 Nov: per-physics-tick readers of the frame step. The 360 Hz loop of sub_82241970 (0x82241A7C..
// 0x82241F24) runs vehicle code that reads the step dt globals 0x82BB3AA0 (scaled, 1/30 at 30 Hz) and
// 0x82BB3A98 (measured) once per physics tick, e.g. timers in sub_82291C68 (via sub_82370298, the per-tick
// driver/controls update): "timer -= dt" per tick. With 1/N there the timers (launch) run N/30 times slower.
// Inside that loop the globals hold the stock 30 Hz value 1/30, outside they keep the real step (race clock).
namespace nfps {
inline uint32_t g_saved[4];
inline bool g_patched = false;   // sim thread only
inline uint32_t U32At(uint32_t a) { return nhook::U32(a); }
inline void WriteF64(uint32_t a, double v) {
  uint64_t b; std::memcpy(&b, &v, 8);
  nlimits::Write(a, uint32_t(b >> 32)); nlimits::Write(a + 4, uint32_t(b));
}
}  // namespace nfps
void Fps_PhysLoopEnter(PPCRegister& r31) {
  (void)r31;
  if (nfps::g_sim_hz.load(std::memory_order_relaxed) <= 30) return;
  if (!nfps::t_in_phys_loop) nfps::t_loop_enter_ns = nfps::SteadyNs();
  nfps::t_in_phys_loop = true;
  if (!nfps::g_patched) {
    for (int i = 0; i < 4; ++i) nfps::g_saved[i] = nfps::U32At(0x82BB3A98 + 4 * i);   // 0x82BB3A98..0x82BB3AA7
    nfps::g_patched = true;
  }
  nfps::WriteF64(0x82BB3A98, 1.0 / 30.0);
  nfps::WriteF64(0x82BB3AA0, 1.0 / 30.0);
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) REXKRNL_INFO("[fps] physics loop sees the 30 Hz step 1/30 (sim {} Hz)", nfps::g_sim_hz.load());
}
void Fps_PhysLoopLeave(PPCRegister& r31) {
  (void)r31;
  if (nfps::t_in_phys_loop) nfps::t_loop_total_ns += nfps::SteadyNs() - nfps::t_loop_enter_ns;
  nfps::t_in_phys_loop = false;
  if (!nfps::g_patched) return;
  for (int i = 0; i < 4; ++i) nlimits::Write(0x82BB3A98 + 4 * i, nfps::g_saved[i]);
  nfps::g_patched = false;
}

// [nascar] 26 Nov: input filters. The player's throttle/brake (veh+28140 / veh+28088: sub_82332938 force,
// sub_821CDBD8 dt, sub_82332998 step), steering (veh+28376 / veh+28192: sub_82333010, stepped per frame by the
// input action sub_8224EE98 and per physics tick by sub_823578D8 on the same object) and the clutch/launch
// logic (sub_82337478) take dt from a millisecond clock (object *0x82C2C7A4, read by sub_82441158). Their explicit
// steps damp per call, so the response follows the 30 Hz call pattern, not time. With the sim above 30 Hz:
//  1. Fps_InputClock: that clock advances in 1/30 s steps (all readers, one clock): the game's own filter code
//     steps exactly as at 30 Hz (one 33 ms step per 1/30 s, dt = 0 calls), so the curves are the 30 Hz ones.
//  2. Fps_FiltEnter / Fps_FiltExit (sub_82332998, sub_82333010): the stored position (+12) is smoothed for the
//     readers. Each 30 Hz step starts a 1/30 s linear blend from the shown value to the new state; between calls
//     +12 holds the blended value. On entry the true state is put back and the force (+20 = target - shown x,
//     written by the game since the last call) is corrected to target - true x, so the 30 Hz math is unchanged.
namespace nfps {
inline float RF32(uint32_t a) { const uint32_t v = nhook::U32(a); float f; std::memcpy(&f, &v, 4); return f; }
inline void WriteF32(uint32_t a, float f) { uint32_t v; std::memcpy(&v, &f, 4); nlimits::Write(a, v); }
struct Shown {
  float x_true = 0, x_from = 0, x_to = 0, x_shown = 0, force_seen = 0; int64_t t0 = 0; uint32_t ms = 0; bool valid = false;
  // Own 30 Hz step clock (throttle/brake, Fps_FiltEnterTB): next step time, target at the last call, steps since
  // the target last changed, 33/34 ms dt pattern (vms_i = whole ms handed out so far).
  bool own = false, stepped = false; int64_t next_ns = 0; float target = 0; int steady = 0; double vms = 0; int64_t vms_i = 0;
};
inline std::mutex g_shown_mu;
inline std::unordered_map<uint32_t, Shown> g_shown;
inline std::atomic<uint32_t> g_filter_steps{0}, g_filter_resyncs{0};
inline int64_t NowNs() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
inline float Blend(const Shown& s, int64_t now) {
  const float f = std::clamp(float(double(now - s.t0) * 30e-9), 0.0f, 1.0f);
  return s.x_from + (s.x_to - s.x_from) * f;
}
}  // namespace nfps

// 0x82441208 in sub_82441158 (r3 = time, r31 = clock object).
void Fps_InputClock(PPCRegister& r3, PPCRegister& r31) {
  if (nfps::g_sim_hz.load(std::memory_order_relaxed) <= 30) return;
  const uint32_t clock = nhook::U32(0x82C2C7A4);
  if (!clock || r31.u32 != clock) return;
  const int64_t v = int64_t(r3.u64);
  if (v <= 0) return;
  const int64_t q = int64_t(std::floor(double(v) * 0.03) / 0.03);   // floor to a multiple of 33.333 ms
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) REXKRNL_INFO("[fps] input clock in 1/30 s steps ({} -> {} ms)", v, q);
  r3.u64 = uint64_t(q);
}

namespace nfps {
// Entry part shared by both filters: true state back into +12, force corrected. Null = not tracked (yet).
// Caller holds g_shown_mu.
inline Shown* FiltEnterCommon(uint32_t o) {
  auto it = g_shown.find(o);
  if (it == g_shown.end() || !it->second.valid) return nullptr;
  Shown& s = it->second;
  if (RF32(o + 12) != s.x_shown) {   // the game wrote the position itself (reset, mode 0): start over
    s.valid = false;
    g_filter_resyncs.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
  }
  const float force = RF32(o + 20);
  // [finite] 8 Dec (NEWS 5 Dec 19:10, DEBUG_KIT 12): only finite floats are rewritten; anything else (a NaN, a word
  // that is not a float) is left as the game wrote it and the filter starts over.
  if (!std::isfinite(force) || !std::isfinite(s.x_true)) { s.valid = false; return nullptr; }
  if (nhook::U32(o) != 0 && force != s.force_seen)   // force rewritten as target - shown x
    WriteF32(o + 20, force + (s.x_shown - s.x_true));
  WriteF32(o + 12, s.x_true);
  return &s;
}
}  // namespace nfps

// Entry of sub_82333010 (steering, r3 = filter object).
void Fps_FiltEnter(PPCRegister& r3) {
  if (nfps::g_sim_hz.load(std::memory_order_relaxed) <= 30) return;
  const uint32_t o = r3.u32;
  if (!nhook::Valid(o)) return;
  std::lock_guard<std::mutex> lock(nfps::g_shown_mu);
  nfps::FiltEnterCommon(o);
}

// [brake fix 26 Nov] Entry of sub_82332998 (throttle veh+28140 / brake veh+28088, r3 = filter object, f1 = dt s
// from sub_821CDBD8). With the shared 1/30 s clock a press waited 0..33 ms for the next grid step (at 30 Hz the
// frame that sees the press steps at once: probe brake .058 at t+0, .339 at t+0.10; 180 fps .000 / .271).
// Here each of these filters has its own 30 Hz step clock: one step (dt 33/34 ms as the game's ms clock gives)
// every 1/30 s, and a new input after a held one (target moved > 0.02 after >= 2 steady steps) steps on this frame
// and restarts the 1/30 s cadence there, as the 30 Hz game does on the frame that sees the press.
void Fps_FiltEnterTB(PPCRegister& r3, PPCRegister& f1) {
  if (nfps::g_sim_hz.load(std::memory_order_relaxed) <= 30) return;
  const uint32_t o = r3.u32;
  if (!nhook::Valid(o)) return;
  std::lock_guard<std::mutex> lock(nfps::g_shown_mu);
  nfps::Shown* sp = nfps::FiltEnterCommon(o);
  if (!sp) return;
  nfps::Shown& s = *sp;
  if (nhook::U32(o) == 0) { s.own = false; return; }   // mode 0: position written directly, the step does nothing
  constexpr int64_t kStepNs = 33333333;
  const int64_t now = nfps::NowNs();
  const float target = nfps::RF32(o + 20) + s.x_true;   // force = target - true x (corrected above)
  bool step;
  if (!s.own) {   // take over from the shared clock: keep its decision for this call
    s.own = true; s.next_ns = now + kStepNs; s.target = target; s.steady = 0;
    step = f1.f64 > 0.0;
  } else {
    const bool changed = std::fabs(target - s.target) > 0.02f;
    step = false;
    if (now >= s.next_ns) {
      step = true;
      s.next_ns = (now - s.next_ns >= kStepNs) ? now + kStepNs : s.next_ns + kStepNs;
    } else if (changed && s.steady >= 2) {
      step = true;
      s.next_ns = now + kStepNs;
    }
    if (changed) s.steady = 0; else if (step) ++s.steady;
    s.target = target;
  }
  float dt = 0.0f;
  if (step) {
    s.vms += 1000.0 / 30.0;
    const int64_t d = int64_t(std::floor(s.vms)) - s.vms_i;
    s.vms_i += d;
    if (s.vms > 1e6) { s.vms -= 1e6; s.vms_i -= 1000000; }
    dt = float(d) * 0.001f;
  }
  s.stepped = step;
  f1.f64 = double(dt);
}

// Exit of sub_82332998 (0x82332B00) / sub_82333010 (0x82333368), r31 = filter object.
void Fps_FiltExit(PPCRegister& r31) {
  if (nfps::g_sim_hz.load(std::memory_order_relaxed) <= 30) return;
  const uint32_t o = r31.u32;
  if (!nhook::Valid(o)) return;
  const int64_t now = nfps::NowNs();
  const float x = nfps::RF32(o + 12);   // true state after the game's step
  if (!std::isfinite(x)) return;   // [finite] not a finite float: left alone (the entry hook then resyncs)
  std::lock_guard<std::mutex> lock(nfps::g_shown_mu);
  nfps::Shown& s = nfps::g_shown[o];
  const uint32_t ms = nhook::U32(o + 8);   // the step stores the (1/30 s) clock here: it changes once per 30 Hz step
  if (!s.valid) {
    s = {}; s.valid = true; s.x_true = s.x_from = s.x_to = s.x_shown = x; s.t0 = now; s.ms = ms;
  } else if (s.own ? s.stepped : (ms != s.ms || x != s.x_true)) {   // a 30 Hz step (also one that left x unchanged)
    nfps::g_filter_steps.fetch_add(1, std::memory_order_relaxed);
    // [launch fix 26 Nov] Blend from what is shown now to the new state + half of this step's change: over the
    // 1/30 s the readers then see on average the 30 Hz value x (the console holds x for the whole step). The old
    // target x lagged the 30 Hz curve by one step at the grid points (throttle/brake/steering ~33 ms late).
    // Mode 0 (+0 == 0, position written directly) keeps the plain blend.
    // [brake fix 26 Nov] Throttle/brake (own step clock): show the new state x at once, as the 30 Hz game does, and
    // run on towards x + this step's change (the next state if the change stays the same): equal to the 30 Hz value
    // at every step, smooth in between; at the next step it continues from the new x.
    float to = x, from = nfps::Blend(s, now);
    if (nhook::U32(o) != 0) {
      to = x + (s.own ? 1.0f : 0.5f) * (x - s.x_true);
      if (s.own) from = x;
      const float lo = nfps::RF32(o + 24), hi = nfps::RF32(o + 28);
      if (lo <= hi) to = std::clamp(to, lo, hi);
    }
    s.x_from = from; s.x_to = to; s.x_true = x; s.t0 = now; s.ms = ms;
  }
  s.stepped = false;
  s.x_shown = nfps::Blend(s, now);
  s.force_seen = nfps::RF32(o + 20);
  nfps::WriteF32(o + 12, s.x_shown);
}

// [nascar] 26 Nov (launch fix): clutch. sub_82337478 (clutch/launch, called per 360 Hz physics tick from
// sub_823578D8) integrates the clutch veh+27664 with dt from the ms clock (0x82337BE8..0x82337C44, f31 = dt s):
//   v = (v + a*dt) * d (d = veh+27684, 0.1 per call), clutch += (v + a*dt) * dt
// so the clutch moves ~ sum(dt^2) per 1/30 s, not ~ time. At 30 Hz the 12 ticks of a frame run back-to-back on the
// real-time clock: the first tick gets 33 ms minus the burst time B (the 12 ticks, ~2-6 ms here), the others the
// burst's own 0/1 ms steps. With Fps_InputClock (1/30 s steps) one tick got all 33.3 ms: sum(dt^2) 1111 instead of
// ~(33-B)^2, the clutch closed ~25 % faster (180 fps: 0.0075 per step vs 0.0053..0.0070, fully in at 2.07 s instead of
// 2.23 s: launch ~0.15 s early). Here the clutch sees the 30 Hz pattern again: stepped clock (veh+27716, just stored
// by the game) + the real time spent inside the physics loop since this step's first tick (= the 30 Hz burst).
namespace nfps {
struct ClutchClock { int64_t w = -1, e = 0, loop0 = 0; };
inline thread_local std::unordered_map<uint32_t, ClutchClock> t_clutch;   // sim thread, per vehicle
}  // namespace nfps
// 0x82337C54 in sub_82337478 (lfs f0,27668(r31)): r31 = vehicle, f31 = clamped dt (s).
void Fps_ClutchDt(PPCRegister& r31, PPCRegister& f31) {
  if (nfps::g_sim_hz.load(std::memory_order_relaxed) <= 30 || !nfps::t_in_phys_loop) return;
  const uint32_t veh = r31.u32;
  if (!nhook::Valid(veh)) return;
  const int64_t w = int64_t(nhook::U32(veh + 27716));   // 1/30 s stepped ms clock
  const int64_t loop = nfps::LoopNs(nfps::SteadyNs());
  nfps::ClutchClock& c = nfps::t_clutch[veh];
  if (c.w < 0 || w < c.w || w - c.w > 1000) {   // new vehicle, clock reset or long pause: keep the game's dt
    c.w = w; c.e = w; c.loop0 = loop;
    return;
  }
  if (w != c.w) { c.w = w; c.loop0 = loop; }   // first tick of a 30 Hz step
  const int64_t e = w + std::min<int64_t>((loop - c.loop0) / 1000000, 32);
  const int64_t d = std::max<int64_t>(e - c.e, 0);
  c.e = std::max(c.e, e);
  float dt = float(d) * 0.001f;   // as the game: ms * 0.001f, at most 0.1f
  if (dt > 0.1f) dt = 0.1f;
  f31.f64 = double(dt);
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) REXKRNL_INFO("[fps] clutch dt in the 30 Hz burst pattern (sim {} Hz)", nfps::g_sim_hz.load());
}

// [public] The online hooks (NOBK.Online lobby, peer links, voice, room sizes) are not published.

// [dualsense2] DualSense adaptive triggers + rumble pulses from the player's car (driven by FpsProbe_PlayerPhys and
// FpsProbe_SimUpdate below, which run always; their probe part stays behind NASCAR_FPS_PROBE=1).
#include "nascar_dualsense.h"

// [nascargfx] 29 Nov: the game's own graphics switches (F1 > SETTINGS > GAME GRAPHICS), live: render flags and
// shadow cascades (config/nascar_hooks.toml [nascargfx], hooks Gfx_FrameFlags / Gfx_ShadowCascades).
#include "nascar_gfx.h"

// [fpsprobe] 26 Nov: 30 Hz vs 60 Hz physics speed investigation (NASCAR_FPS_PROBE=1, off otherwise).
// Each probe counts calls of one function (hook at its first instruction) and keeps the last f1.
// Once per second: "[fpsprobe] rates ..." (calls/s) and "[fpsprobe] state ..." (physics scheduler and
// vehicle fields). Known layout (static RE):
//  0x82B31984 physics clock: +0 ticks done, +4 tick % +8, +8 rate 360 Hz, +12 360>>half, +16 float 30.0 (slow-step Hz),
//    +20 12 (ticks per slow step), +36 45, +44 361 (max catch-up), +48 quality mode.
//  sub_82241970 runs the 360 Hz loop up to floor(race_time * 360); race time = double 0x82BB3AA8,
//  frame dt = double 0x82BB3A98, scaled dt = double 0x82BB3AA0 (sub_82232498).
//  Vehicle: +15028 control type (2 player, 4 AI), +15888 AI substeps, +15896 substep dt, +19088 dt, +19092 time.
namespace nprobe {

enum Id : int {
  kSimUpdate, kEntityUpdate, kWorldTick, kTimeUpdate, kPhysSched, kPlayerVt80, kPlayerPhys, kWheelStep,
  kAiPhys, kAiSubsteps, kSubstepSetup, kPhys30, kPhys1Hz, kPhys8Hz, kEng8Hz, kEngine,
  kC821BB9B0, kC821DAF38, kC821E3360, kC8223D120, kC8222C470, kC825D0098, kC8228C390, kC8228C470,
  kC8228E9E8, kC822A3620, kC822DA710, kC822FA4E8, kC8231FB08, kC823200C0, kC823203F8, kC823230C8,
  kTask6A90, kTask9620, kRet4BD8, kRet4C88, kTimer82291C68, kPlayerCtl, kCount
};

struct Info { const char* name; bool f1; };
inline const Info kInfo[kCount] = {
    {"SimUpdate_822572C8", true},   {"EntityUpdate_82256BC0", true}, {"WorldTick_82246668", false},
    {"TimeUpdate_82232498", false}, {"PhysSched_82241970", false},   {"PlayerVt80_82371790", true},
    {"PlayerPhys_82364900", true},  {"WheelStep_82344830", true},    {"AiPhys_823705B0", true},
    {"AiSubsteps_82361B38", false}, {"SubstepSetup_823466E8", false}, {"Phys30_82220220", true},
    {"Phys1Hz_82362300", true},     {"Phys8Hz_82363348", true},      {"Eng8Hz_823492D0", false},
    {"Engine_82349428", false},     {"821BB9B0", true},  {"821DAF38", false}, {"821E3360", false},
    {"8223D120", false}, {"8222C470", false}, {"825D0098", false}, {"8228C390", false}, {"8228C470", false},
    {"8228E9E8", false}, {"822A3620", false}, {"822DA710", false}, {"822FA4E8", false}, {"8231FB08", false},
    {"823200C0", false}, {"823203F8", false}, {"823230C8", false}, {"Task_823C6A90", false},
    {"Task_823C9620", false}, {"Ret_823C4BD8", false}, {"Ret_823C4C88", false},
    {"DtTimer_82291C68", false}, {"PlayerCtl_822A23D0", true},
};

struct Slot {
  std::atomic<uint32_t> n{0};
  std::atomic<double> f1{0.0};
  std::atomic<uint32_t> r3{0};
};
inline Slot g_slot[kCount];
inline std::atomic<uint32_t> g_hits{0};
inline std::atomic<int64_t> g_next{0};
inline std::atomic<int64_t> g_last{0};
inline std::atomic<uint32_t> g_last_phys_ticks{0};
inline std::atomic<uint32_t> g_last_frames{0};
// Fixed-count helpers (sub_823C4BD8 / sub_823C4C88): last result, flag *(this+4)+40, cfg +44 / +48.
inline std::atomic<uint32_t> g_ret[2][4];

inline bool On() {
  static const bool on = [] { const char* e = std::getenv("NASCAR_FPS_PROBE"); return e && *e == '1'; }();
  return on;
}

inline uint8_t U8(uint32_t addr) { const uint8_t* p = nhook::Ptr(addr); return p ? p[0] : 0; }
inline float F32(uint32_t addr) { uint32_t v = nhook::U32(addr); float f; std::memcpy(&f, &v, 4); return f; }
inline double F64(uint32_t addr) {
  const uint64_t v = (uint64_t(nhook::U32(addr)) << 32) | nhook::U32(addr + 4);
  double d; std::memcpy(&d, &v, 8); return d;
}

inline void ReportInput(double sec);
inline void Report() {
  if ((g_hits.fetch_add(1, std::memory_order_relaxed) & 31) != 0) return;
  const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
  int64_t next = g_next.load(std::memory_order_relaxed);
  if (now < next) return;
  if (!g_next.compare_exchange_strong(next, now + 1000000000)) return;   // one reporter per second
  const int64_t last = g_last.exchange(now);
  if (last == 0) return;
  const double sec = double(now - last) * 1e-9;
  std::string s;
  char buf[96];
  for (int i = 0; i < kCount; ++i) {
    const uint32_t n = g_slot[i].n.exchange(0, std::memory_order_relaxed);
    if (!n) continue;
    if (kInfo[i].f1) std::snprintf(buf, sizeof(buf), " %s=%.1f(f1 %.5f)", kInfo[i].name, n / sec, g_slot[i].f1.load());
    else std::snprintf(buf, sizeof(buf), " %s=%.1f", kInfo[i].name, n / sec);
    s += buf;
  }
  REXKRNL_INFO("[fpsprobe] rates/s (window {:.3f} s, nascar_fps {}):{}", sec, rex::cvar::Query<int32_t>("nascar_fps"), s);

  const uint32_t G = 0x82B31984;
  const uint32_t ticks = nhook::U32(G), frames = nhook::U32(0x82BB3A88);
  const uint32_t dticks = ticks - g_last_phys_ticks.exchange(ticks), dframes = frames - g_last_frames.exchange(frames);
  REXKRNL_INFO("[fpsprobe] physclock ticks/s {:.1f} (done {}) rate {} rate2 {} slowHz {} perSlow {} maxCatch {} mode {} | "
               "frames/s {:.1f} frameDt {:.5f} scaledDt {:.5f} raceTime {:.3f}",
               dticks / sec, ticks, nhook::U32(G + 8), nhook::U32(G + 12), F32(G + 16), nhook::U32(G + 20),
               nhook::U32(G + 44), nhook::U32(G + 48), dframes / sec, F64(0x82BB3A98), F64(0x82BB3AA0),
               F64(0x82BB3AA8));
  const uint32_t pv = g_slot[kPlayerPhys].r3.load(), av = g_slot[kAiSubsteps].r3.load();
  if (nhook::Valid(pv))
    REXKRNL_INFO("[fpsprobe] player {:08X} type {} dt {:.6f} time {:.4f} substeps {} subDt {:.6f}/{:.6f}", pv,
                 nhook::U32(pv + 15028), F32(pv + 19088), F32(pv + 19092), nhook::U32(pv + 15888), F32(pv + 15896),
                 F32(pv + 15900));
  if (nhook::Valid(av))
    REXKRNL_INFO("[fpsprobe] ai {:08X} type {} dt {:.6f} time {:.4f} substeps {} subDt {:.6f}/{:.6f} spd2thr {:.1f}", av,
                 nhook::U32(av + 15028), F32(av + 19088), F32(av + 19092), nhook::U32(av + 15888), F32(av + 15896),
                 F32(av + 15900), F32(av + 15892));
  ReportInput(sec);
  for (int k = 0; k < 2; ++k)
    if (g_ret[k][0].load() | g_ret[k][1].load())
      REXKRNL_INFO("[fpsprobe] {} last result {} flag(+4->+40) {} cfg+44 {} cfg+48 {}", k ? "sub_823C4C88" : "sub_823C4BD8",
                   g_ret[k][0].load(), g_ret[k][1].load(), g_ret[k][2].load(), g_ret[k][3].load());
}

inline void Hit(Id id, uint32_t r3, double f1) {
  Slot& s = g_slot[id];
  s.n.fetch_add(1, std::memory_order_relaxed);
  s.f1.store(f1, std::memory_order_relaxed);
  s.r3.store(r3, std::memory_order_relaxed);
  Report();
}

// At the common return (r3 = count, r29 = this) of sub_823C4BD8 (k=0) / sub_823C4C88 (k=1).
inline void Ret(int k, Id id, uint32_t r3, uint32_t self) {
  const uint32_t cfg = nhook::Valid(self) ? nhook::U32(self + 4) : 0;
  g_ret[k][0].store(r3, std::memory_order_relaxed);
  if (nhook::Valid(cfg)) {
    g_ret[k][1].store(U8(cfg + 40), std::memory_order_relaxed);
    g_ret[k][2].store(nhook::U32(cfg + 44), std::memory_order_relaxed);
    g_ret[k][3].store(nhook::U32(cfg + 48), std::memory_order_relaxed);
  }
  Hit(id, r3, 0.0);
}

}  // namespace nprobe

#define NPROBE_ENTRY(fn, id) \
  void fn(PPCRegister& r3, PPCRegister& f1) { if (nprobe::On()) nprobe::Hit(nprobe::id, r3.u32, f1.f64); }
NPROBE_ENTRY(FpsProbe_EntityUpdate, kEntityUpdate)
NPROBE_ENTRY(FpsProbe_WorldTick, kWorldTick)
NPROBE_ENTRY(FpsProbe_TimeUpdate, kTimeUpdate)
NPROBE_ENTRY(FpsProbe_PhysSched, kPhysSched)
NPROBE_ENTRY(FpsProbe_PlayerVt80, kPlayerVt80)
// [dualsense2] the player's car for the DualSense effects (always), then the probe
void FpsProbe_PlayerPhys(PPCRegister& r3, PPCRegister& f1) {
  ndsx::NotePlayer(r3.u32);
  if (nprobe::On()) nprobe::Hit(nprobe::kPlayerPhys, r3.u32, f1.f64);
}
NPROBE_ENTRY(FpsProbe_WheelStep, kWheelStep)
NPROBE_ENTRY(FpsProbe_AiPhys, kAiPhys)
NPROBE_ENTRY(FpsProbe_AiSubsteps, kAiSubsteps)
NPROBE_ENTRY(FpsProbe_SubstepSetup, kSubstepSetup)
NPROBE_ENTRY(FpsProbe_Phys30, kPhys30)
NPROBE_ENTRY(FpsProbe_Phys1Hz, kPhys1Hz)
NPROBE_ENTRY(FpsProbe_Phys8Hz, kPhys8Hz)
NPROBE_ENTRY(FpsProbe_Eng8Hz, kEng8Hz)
NPROBE_ENTRY(FpsProbe_Engine, kEngine)
NPROBE_ENTRY(FpsProbe_821BB9B0, kC821BB9B0)
NPROBE_ENTRY(FpsProbe_821DAF38, kC821DAF38)
NPROBE_ENTRY(FpsProbe_821E3360, kC821E3360)
NPROBE_ENTRY(FpsProbe_8223D120, kC8223D120)
NPROBE_ENTRY(FpsProbe_8222C470, kC8222C470)
NPROBE_ENTRY(FpsProbe_825D0098, kC825D0098)
NPROBE_ENTRY(FpsProbe_8228C390, kC8228C390)
NPROBE_ENTRY(FpsProbe_8228C470, kC8228C470)
NPROBE_ENTRY(FpsProbe_8228E9E8, kC8228E9E8)
NPROBE_ENTRY(FpsProbe_822A3620, kC822A3620)
NPROBE_ENTRY(FpsProbe_822DA710, kC822DA710)
NPROBE_ENTRY(FpsProbe_822FA4E8, kC822FA4E8)
NPROBE_ENTRY(FpsProbe_8231FB08, kC8231FB08)
NPROBE_ENTRY(FpsProbe_823200C0, kC823200C0)
NPROBE_ENTRY(FpsProbe_823203F8, kC823203F8)
NPROBE_ENTRY(FpsProbe_823230C8, kC823230C8)
NPROBE_ENTRY(FpsProbe_Task6A90, kTask6A90)
NPROBE_ENTRY(FpsProbe_Task9620, kTask9620)
NPROBE_ENTRY(FpsProbe_DtTimer, kTimer82291C68)
NPROBE_ENTRY(FpsProbe_PlayerCtl, kPlayerCtl)
#undef NPROBE_ENTRY
void FpsProbe_Ret4BD8(PPCRegister& r3, PPCRegister& r29) { if (nprobe::On()) nprobe::Ret(0, nprobe::kRet4BD8, r3.u32, r29.u32); }
void FpsProbe_Ret4C88(PPCRegister& r3, PPCRegister& r29) { if (nprobe::On()) nprobe::Ret(1, nprobe::kRet4C88, r3.u32, r29.u32); }

// [fpsprobe] 26 Nov: launch probe (NASCAR_FPS_PROBE=1). Pad state after XamInputGetState (sub_824492B8,
// 0x8244933C: r3 = result, r24 = user, XINPUT_STATE at r1+80: buttons +84, LT +86, RT +87), calls/s and the
// calling thread. On the sim thread: while RT is released the player vehicle (r3 of sub_82364900, bytes
// 0..28671) and the player entity (r3 of sub_822A23D0 - 4348, bytes 4096..8191) are snapshot every 50 ms;
// 300 ms after RT goes down the words that changed like a throttle/clutch (float ~0 -> 0.2..1.5) or a gear
// (small int changed) are picked and logged every 250 ms for 15 s with speed (|+15012| * 2.2369 mph).
namespace nprobe {
inline std::atomic<uint32_t> g_rt{0}, g_lt{0}, g_btn{0}, g_xin_calls{0};
inline std::atomic<int32_t> g_lx{0};
inline std::atomic<uint64_t> g_xin_thread{0}, g_sim_thread{0};
inline uint64_t ThreadTag() { return std::hash<std::thread::id>{}(std::this_thread::get_id()); }

struct Region { const char* tag; uint32_t base, from, size; std::vector<uint32_t> prev; };
struct Cand { int region; uint32_t off; bool is_float; };
struct LaunchState {
  Region reg[2] = {{"veh", 0, 0, 28672, {}}, {"ent", 0, 4096, 4096, {}}};
  int64_t next_sample = 0, edge = 0, until = 0, next_log = 0;
  bool picked = false;
  std::vector<Cand> cand;
};
inline LaunchState g_launch;   // sim thread only

inline uint32_t BeAt(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
inline float AsF(uint32_t v) { float f; std::memcpy(&f, &v, 4); return f; }
inline bool Snap(Region& r, std::vector<uint32_t>& out) {
  out.clear();
  if (!nhook::Valid(r.base)) return false;
  const uint8_t* p = nhook::Ptr(r.base + r.from);
  if (!p) return false;
  out.resize(r.size / 4);
  for (uint32_t i = 0; i < r.size / 4; ++i) out[i] = BeAt(p + 4 * i);
  return true;
}
inline float PlayerMph(uint32_t veh) {
  const float x = F32(veh + 15012), y = F32(veh + 15016), z = F32(veh + 15020);
  return std::sqrt(x * x + y * y + z * z) * 2.2369363f;
}


// [fpsprobe] input tracker: on any change of user 0 RT/LT (> 128) or left stick X sign, log every 100 ms for 5 s:
// throttle veh+28152, brake veh+28100, steering veh+28388 / veh+28204, clutch veh+27664, speed.
inline void InputTick(uint32_t veh, int64_t now) {
  static int64_t until = 0, next = 0, edge = 0;
  static uint32_t last_sig = 0;
  const uint32_t rt = g_rt.load(std::memory_order_relaxed), lt = g_lt.load(std::memory_order_relaxed);
  const int32_t lx = g_lx.load(std::memory_order_relaxed);
  const uint32_t sig = (rt > 128 ? 1u : 0u) | (lt > 128 ? 2u : 0u) | (lx > 8000 ? 4u : 0u) | (lx < -8000 ? 8u : 0u);
  if (sig != last_sig) { last_sig = sig; edge = now; until = now + 5000000000LL; next = 0;
    REXKRNL_INFO("[fpsprobe] input change: rt {} lt {} lx {}", rt, lt, lx); }
  if (now > until || now < next) return;
  next = now + 100000000;
  REXKRNL_INFO("[fpsprobe] input t+{:.2f}s rt {} lt {} lx {} | thr {:.3f} brk {:.3f} steer {:.3f} steer2 {:.3f} clutch {:.3f} mph {:.1f}",
               double(now - edge) * 1e-9, rt, lt, lx, F32(veh + 28152), F32(veh + 28100), F32(veh + 28388),
               F32(veh + 28204), F32(veh + 27664), PlayerMph(veh));
}

inline void LaunchTick() {
  LaunchState& L = g_launch;
  const uint32_t veh = g_slot[kPlayerPhys].r3.load(std::memory_order_relaxed);
  const uint32_t ctl = g_slot[kPlayerCtl].r3.load(std::memory_order_relaxed);
  if (!nhook::Valid(veh)) return;
  const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
  InputTick(veh, now);
  if (now < L.next_sample) return;
  L.next_sample = now + 50000000;
  if (L.reg[0].base != veh || L.reg[1].base != ctl - 4348) {
    L.reg[0].base = veh; L.reg[1].base = ctl - 4348;
    L.reg[0].prev.clear(); L.reg[1].prev.clear(); L.edge = 0; L.picked = false;
  }
  const uint32_t rt = g_rt.load(std::memory_order_relaxed);
  if (rt < 128) {
    if (L.edge == 0 || now > L.until) {
      for (Region& r : L.reg) Snap(r, r.prev);
      L.edge = 0; L.picked = false;
    }
  } else if (L.edge == 0 && !L.reg[0].prev.empty()) {
    L.edge = now; L.until = now + 15000000000LL; L.next_log = 0;
    REXKRNL_INFO("[fpsprobe] launch: RT down (rt {}) mph {:.1f}", rt, PlayerMph(veh));
  }
  if (L.edge && !L.picked && now >= L.edge + 300000000) {
    L.picked = true; L.cand.clear();
    std::string s;
    for (int ri = 0; ri < 2; ++ri) {
      Region& r = L.reg[ri];
      std::vector<uint32_t> cur;
      if (r.prev.empty() || !Snap(r, cur)) continue;
      for (size_t i = 0; i < cur.size() && L.cand.size() < 48; ++i) {
        const uint32_t a = r.prev[i], b = cur[i];
        if (a == b) continue;
        const float fa = AsF(a), fb = AsF(b);
        const bool fl = std::isfinite(fa) && std::isfinite(fb) && std::fabs(fa) < 0.05f && fb >= 0.2f && fb <= 1.5f;
        const bool in = a <= 8 && b <= 8;
        if (!fl && !in) continue;
        const uint32_t off = r.from + uint32_t(i) * 4;
        L.cand.push_back({ri, off, fl});
        char buf[64];
        if (fl) std::snprintf(buf, sizeof(buf), " %s+%u:%.3f->%.3f", r.tag, off, fa, fb);
        else std::snprintf(buf, sizeof(buf), " %s+%u:%u->%u", r.tag, off, a, b);
        s += buf;
      }
    }
    REXKRNL_INFO("[fpsprobe] launch: candidates ({}):{}", L.cand.size(), s);
  }
  if (L.picked && now <= L.until && now >= L.next_log) {
    L.next_log = now + 250000000;
    std::string s;
    for (const Cand& c : L.cand) {
      const uint32_t v = nhook::U32(L.reg[c.region].base + c.off);
      char buf[48];
      if (c.is_float) std::snprintf(buf, sizeof(buf), " %s+%u=%.3f", L.reg[c.region].tag, c.off, AsF(v));
      else std::snprintf(buf, sizeof(buf), " %s+%u=%u", L.reg[c.region].tag, c.off, v);
      s += buf;
    }
    REXKRNL_INFO("[fpsprobe] launch t+{:.2f}s rt {} mph {:.1f}:{}", double(now - L.edge) * 1e-9, rt, PlayerMph(veh), s);
  }
}

}  // namespace nprobe

void FpsProbe_XInput(PPCRegister& r1, PPCRegister& r3, PPCRegister& r24) {
  if (!nprobe::On()) return;
  nprobe::g_xin_calls.fetch_add(1, std::memory_order_relaxed);
  nprobe::g_xin_thread.store(nprobe::ThreadTag(), std::memory_order_relaxed);
  if (r24.u32 != 0 || r3.u32 != 0) return;   // user 0, ERROR_SUCCESS
  nprobe::g_btn.store((uint32_t(nprobe::U8(r1.u32 + 84)) << 8) | nprobe::U8(r1.u32 + 85), std::memory_order_relaxed);
  nprobe::g_lt.store(nprobe::U8(r1.u32 + 86), std::memory_order_relaxed);
  nprobe::g_rt.store(nprobe::U8(r1.u32 + 87), std::memory_order_relaxed);
  nprobe::g_lx.store(int16_t((nprobe::U8(r1.u32 + 88) << 8) | nprobe::U8(r1.u32 + 89)), std::memory_order_relaxed);
}

namespace nprobe {
inline void ReportInput(double sec) {
  const uint32_t n = g_xin_calls.exchange(0, std::memory_order_relaxed);
  REXKRNL_INFO("[fpsprobe] input filters: 30 Hz steps {:.1f}/s, resyncs {}, online {}, sim {} Hz", nfps::g_filter_steps.exchange(0) / sec,
               nfps::g_filter_resyncs.exchange(0), nfps::g_online.load(), nfps::g_sim_hz.load());
  REXKRNL_INFO("[fpsprobe] input XamInputGetState {:.1f}/s (all users) thread {:016X} (sim thread {:016X}) user0 rt {} lt {} buttons {:04X}",
               n / sec, g_xin_thread.load(), g_sim_thread.load(), g_rt.load(), g_lt.load(), g_btn.load());
}
}  // namespace nprobe
void FpsProbe_SimUpdate(PPCRegister& r3, PPCRegister& f1) {
  ndsx::Tick();   // [dualsense2] once per sim frame (always)
  if (!nprobe::On()) return;
  nprobe::g_sim_thread.store(nprobe::ThreadTag(), std::memory_order_relaxed);
  nprobe::Hit(nprobe::kSimUpdate, r3.u32, f1.f64);
  nprobe::LaunchTick();
}


// Skip intros (config/nascar_hooks.toml, 0x8225883C / 0x82257100): before MoviePlayer::Play (sub_8232B470) of the
// two boot movies. r4 = the play request, file name at +16. true = jump over the call (no movie; the flow goes on
// as if it had ended). The name check keeps any other movie that might reach these calls playing.
bool Boot_SkipIntroMovie(PPCRegister& r4) {
  if (!REXCVAR_GET(nascar_skip_intros)) return false;
  const std::string name = nhook::GuestStr(r4.u32 + 16, 64);
  if (name != "eas_brand_ntsc.vp6" && name != "NASCAR_ea_intro_video_PAL.vp6") return false;
  REXKRNL_INFO("[nascar] skip intros: {} not played", name);
  return true;
}

// Skip intros, intro video (config/nascar_hooks.toml, 0x8232B4F8 in MoviePlayer::Play): r31 = player, the request
// already copied to player+8 (file name at player+24). true = take the game's own "do not play" branch (state 5 ->
// Stop -> idle + the request's finished callback, which tells the UI to show the first screen / PRESS START).
bool Movie_EndIntroAtOnce(PPCRegister& r31) {
  if (!REXCVAR_GET(nascar_skip_intros)) return false;
  const std::string name = nhook::GuestStr(r31.u32 + 24, 64);
  if (name != "NASCAR_ea_intro_video_PAL.vp6" && name != "eas_brand_ntsc.vp6") return false;
  // [nascarintro] 8 Dec: the start crash ([nascarcrash] below, write of guest 0 in zlib on the first menu load) came
  // back without any allocator-retry line, so the buffer is not the allocator's; every crash is still the first
  // menu load right after this point, while the online / OSDK / ticker start-up runs on other threads (two copies
  // started together: 2 of 2 crashed). The intro now ends after a short black pause (the start-up is done by then;
  // the original video is 30 s, so the player still waits far less). NASCAR_INTRO_DELAY_MS=<ms> (default 2500,
  // 0 = at once as before).
  static const int delay_ms = [] {
    const char* e = std::getenv("NASCAR_INTRO_DELAY_MS");
    return e ? std::max(0, std::atoi(e)) : 2500;
  }();
  if (delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
  REXKRNL_INFO("[nascar] skip intros: {} ended after {} ms", name, delay_ms);
  return true;
}

// [nascarcrash] 3 Dec: intermittent start crash "Unhandled guest access violation: write of guest 0x00000000" at
// nascar09.exe+0xC0662D (29 Nov 01:32, 2 Dec 09:53, 3 Dec 06:25 copy B; same stack each time). Host frames mapped
// to guest functions with the exe's function table: memcpy sub_828D61E0 <- zlib inflate_flush sub_828EEE20 <-
// inflate_codes sub_828EE040 <- inflate_blocks sub_828ED728 <- inflate sub_828EB5F8 <- the stream's read
// sub_8244A2C0 (vtable call) <- asset reader sub_824164B8 <- ... <- sub_82256998 (on to the first screen) <-
// Intro_FlowModule tick sub_82257058. zlib copies into z_stream.next_out = 0: the reader's output buffer r30.
// For a compressed entry (type 1 / 2) r30 comes from the game allocator sub_82400BB8(size, name, 0) (0x8241661C /
// 0x8241668C): the whole unpacked size, or 0x30000 (three 64 KiB stream buffers) when the entry is >= 0x30000.
// The game never checks the result, so one failed allocation = the crash. It only happens on the very first menu
// load right after the intro video "ended at once" (Movie_EndIntroAtOnce, every crash log; none before 27 Nov),
// the moment the online / OSDK / ticker start-up runs on other threads and also allocates: a short peak in the
// game heap, gone a moment later (good starts with the same texts, sizes and timings pass). Text / font / gfx
// hooks are not involved: English starts allocate nothing (Turkish copies use the SDK system heap, not this one)
// and the gfx hook had not run yet in the crash logs (no "[nascargfx] frame switches" line before it).
// Fix: when that allocation returns 0, wait 10 ms and run the same allocation again (jump back to 0x824165FC /
// 0x8241666C, which rebuild r3 / r4 / r5 from r18 / r28 / r15), up to 5 s; every retry is logged.
// A/B: environment NASCAR_ALLOC_RETRY=0 = log only (the old crash). Skip intros off (F1 > SETTINGS) = the old
// timing (the intro plays, the heap peak is long over).
namespace ncrash {
inline bool RetryOn() {
  static const bool on = [] {
    const char* e = std::getenv("NASCAR_ALLOC_RETRY");
    return !(e && e[0] == '0');
  }();
  return on;
}
inline bool AllocRetry(int site, PPCRegister& r3, PPCRegister& r15, PPCRegister& r18, PPCRegister& r28) {
  thread_local int tries = 0;
  thread_local std::chrono::steady_clock::time_point first;
  const bool chunked = (r18.u32 & 0xFF) != 0;
  const uint32_t size = chunked ? 0x30000u : r28.u32;
  const uint32_t name = r15.u32 + (site == 1 ? (chunked ? 268u : 336u) : (chunked ? 140u : 204u));
  if (r3.u32 != 0) {
    if (tries > 0) {
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - first);
      REXKRNL_WARN("[nascarcrash] asset buffer {} ({} bytes) allocated at {:08X} after {} retries, {} ms",
                   nhook::GuestStr(name, 64), size, r3.u32, tries, ms.count());
      tries = 0;
    }
    return false;
  }
  if (size == 0) return false;   // an empty entry: nothing to wait for
  if (tries == 0) {
    first = std::chrono::steady_clock::now();
    REXKRNL_WARN("[nascarcrash] game allocator returned 0 for asset buffer {} ({} bytes, site {}){}",
                 nhook::GuestStr(name, 64), size, site, RetryOn() ? ": waiting for memory" : " - retry off (A/B)");
  }
  if (!RetryOn() || std::chrono::steady_clock::now() - first >= std::chrono::minutes(15)) {   // [nascardest2]
    if (tries) REXKRNL_ERROR("[nascarcrash] still 0 after {} retries (15 min): the game heap is full, not a peak", tries);
    tries = 0;
    return false;
  }
  ++tries;
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return true;   // jump back: the game runs the same allocation again
}
}  // namespace ncrash

// config/nascar_hooks.toml [nascarcrash]: 0x82416620 / 0x82416690 in sub_824164B8, right after the allocator call
// (r3 = its result). true = jump back to the allocation (0x824165FC / 0x8241666C).
bool Asset_AllocRetry1(PPCRegister& r3, PPCRegister& r15, PPCRegister& r18, PPCRegister& r28) {
  return ncrash::AllocRetry(1, r3, r15, r18, r28);
}
bool Asset_AllocRetry2(PPCRegister& r3, PPCRegister& r15, PPCRegister& r18, PPCRegister& r28) {
  return ncrash::AllocRetry(2, r3, r15, r18, r28);
}

// [nascardest] 9 Dec: the start crash came back on a player's first start (release 2026.12.09.0924, .iso, no
// [nascarcrash] line). Mapped again with the release exe: same stack. The zlib output is NOT the reader's r30 for
// a big entry: sub_824164B8 (r18 = 1, entry >= 0x30000) reads into three 64 KiB staging buffers (r30) and inflates
// into the CALLER's buffer r5 (request +92, sub_8295DEA8 -> sub_82449D58). That buffer comes from the caller
// sub_8240AEA8: 0x8240B1C8..0x8240B1D0 r27->vtable[20](r27, size = u64 at r1+88, r28) -> r29, never checked, then
// handed down sub_824023A0 -> sub_82401D68 -> sub_824164B8 as r5. Hook right after that call (0x8240B1D4, r3 =
// result); true = jump back to 0x8240B1B8 (rebuilds r3 / r4 / r5 from r27 / r1+88 / r28) and allocate again.
// A/B: NASCAR_ALLOC_RETRY=0 = log only (the old crash).
bool Asset_DestAllocRetry(PPCRegister& r1, PPCRegister& r3) {
  thread_local int tries = 0;
  thread_local std::chrono::steady_clock::time_point first;
  const uint32_t size = nhook::U32(r1.u32 + 92);   // low word of the u64 at r1+88
  if (r3.u32 != 0) {
    if (tries > 0) {
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - first);
      REXKRNL_WARN("[nascardest] asset destination ({} bytes) allocated at {:08X} after {} retries, {} ms", size,
                   r3.u32, tries, ms.count());
      tries = 0;
    }
    return false;
  }
  if (size == 0) return false;
  if (tries == 0) {
    first = std::chrono::steady_clock::now();
    REXKRNL_WARN("[nascardest] game allocator returned 0 for an asset destination ({} bytes){}", size,
                 ncrash::RetryOn() ? ": waiting for memory" : " - retry off (A/B)");
  }
  // [nascardest2] 24 Dec 2026: 30 s was not enough either: on a first start (or the first one after an update) the shaders
  // are compiled, the drawing stands still for as long as that takes, and only then the game gives back the memory of the
  // boot screens this buffer needs (sub_821E6008, heap *0x82C41D64). PC2, two copies at once: 9.8 s, 22.5 s, and two
  // crashes after 60 s. So the time is not a count of tries but 15 minutes, with a line every 10 s.
  const auto waited = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - first).count();
  if (!ncrash::RetryOn() || waited >= 900) {
    if (tries) REXKRNL_ERROR("[nascardest] still 0 after {} retries, {} s: the game heap is full, not a peak", tries, waited);
    tries = 0;
    return false;
  }
  thread_local long long told = 0;
  if (waited >= told + 10 || waited < told) {
    if (waited >= 10) REXKRNL_INFO("[nascardest] still waiting for {} bytes, {} s (shaders are being compiled)", size, waited);
    told = waited;
  }
  // 9 Dec 23:30: 5 s was not enough on one player's PC (a player: still 0 after 500 retries, then the
  // crash); another needed 6.6 s. Up to 30 s now: the start waits a little longer instead of crashing.
  ++tries;
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return true;   // jump back: the game runs the same allocation again
}

// [public] The online hooks (NOBK.Online lobby, peer links, voice, room sizes) are not published.

// [nascarpostrace] 3 Dec: crash for BOTH players when an online race's scope is unloaded (host: Continue -> YES ->
// loading screen; guest: "Connection lost" -> OK -> loading screen): "write of guest 0x00807378" / "0x00807079" at
// nascar09.exe+0x15C886A, thread 0xF80000B8. Mapped: the game heap's free sub_824947F8 (dlmalloc-style, mspace
// 0x82C362D0) <- locked free sub_82494E60 <- allocator Free sub_826025F8 (allocator 0x82C36288) <- operator delete
// sub_8237CED8 <- D3D resource destroy sub_827BE490 (texture: frees BaseAddress, 0x827BE564) <- Release sub_827BEA38
// <- texture holder sub_82561778 / sub_825674D8 <- scope unload ("LockerAdaptor", "fromscope") sub_82576970 <- ...
// <- flow module sub_82254F40 / sub_82253F50. Both PCs free the same texture data, 0xADD71000, whose 8-byte chunk
// header in front of it (and the 0xF8 bytes before that) is all zeros; the texture's own bytes are resolved pixels
// (00 RR GG BB). With PINUSE clear and prev_size 0 the free "unlinks" the chunk itself: fd/bk = its first pixels
// -> the write. Writer: ReGPU's write-back of a window-offset tile resolve (renderer.cpp [nascarpostrace], placed
// by wy, rows above -wy written in front of the destination). That is fixed in ReGPU; this guard is the safety
// net and the proof line: before every free through sub_82494E60 the chunk is checked (the fields the free reads
// and writes through), and a broken one is logged and left alone (leaked) instead of crashing the game.
// A/B: environment NASCAR_FREE_GUARD=0 = log only (the old crash).
#include "nascar_heapwatch.h"   // [nascarpostrace] debug: who zeroes the header (NASCAR_HEAP_WATCH)
namespace npostrace {
inline bool GuardOn() {
  static const bool on = [] {
    const char* e = std::getenv("NASCAR_FREE_GUARD");
    return !(e && e[0] == '0');
  }();
  return on;
}
// A list pointer the free writes through: a chunk in the game's heaps or a bin in the image (0x82xxxxxx).
inline bool LinkOk(uint32_t a) { return (a & 3) == 0 && a >= 0x40000000u && a < 0xFFFF0000u; }
inline const char* CheckChunk(uint32_t ptr, uint32_t& p, uint32_t& size) {
  using nhook::U32;
  if ((ptr & 7) != 0 || ptr < 0x40000000u) return "pointer not a heap block";
  const uint32_t lead = U32(ptr - 4);
  p = (lead & 0x40000000u) ? ptr - (lead & ~0x40000000u) - 8 : ptr - 8;   // as sub_824947F8 finds the chunk
  if (p < 0x40000000u || p > ptr) return "bad offset header";
  const uint32_t s = U32(p + 4);
  size = s & 0x3FFFFFF8u;
  if (s & 2) return nullptr;                                              // a system block: freed elsewhere
  if (size == 0) return "chunk size 0 (header overwritten)";
  if (size > 0x10000000u) return "chunk size too big (header overwritten)";
  if (!(s & 1)) {                                                         // the chunk before is free: merged
    const uint32_t prev_size = U32(p);
    if (prev_size == 0 || (prev_size & 7) || prev_size > 0x10000000u) return "free chunk before: bad prev_size";
    const uint32_t prev = p - prev_size;
    if ((U32(prev + 4) & 0x3FFFFFF8u) != prev_size) return "free chunk before: its size does not match prev_size";
    if (!LinkOk(U32(prev + 8)) || !LinkOk(U32(prev + 12))) return "free chunk before: bad list links";
  }
  const uint32_t next = p + size;
  const uint32_t next_size = U32(next + 4) & 0x3FFFFFF8u;
  if (next_size > 0x10000000u) return "next chunk: size too big";
  if (next_size && !(U32(next + next_size + 4) & 1)) {                    // the chunk after is free: merged
    if (!LinkOk(U32(next + 8)) || !LinkOk(U32(next + 12))) return "free chunk after: bad list links";
  }
  return nullptr;
}
}  // namespace npostrace

// config/nascar_hooks.toml [nascarpostrace]: 0x82494E90 in sub_82494E60 (the "bl sub_824947F8"), r30 = block,
// r31 = mspace, r1 = this frame (the caller's return address at r1 + 104). true = skip the free (0x82494E94).
bool Heap_FreeGuard(PPCRegister& r30, PPCRegister& r31, PPCRegister& r1) {
  nwatch::StartOnce();   // [nascarpostrace] debug watch, started at the first heap free (NASCAR_HEAP_WATCH=1: on; off by default)
  uint32_t p = 0, size = 0;
  const char* why = npostrace::CheckChunk(r30.u32, p, size);
  if (!why) return false;
  static std::atomic<int> n{0};
  const int k = n.fetch_add(1);
  if (k < 40) {
    using nhook::U32;
    REXKRNL_ERROR("[nascarpostrace] heap free of {:08X} (mspace {:08X}, from {:08X}): {} - chunk {:08X} header {:08X} {:08X}, "
                  "first words {:08X} {:08X}, 16 bytes before {:08X} {:08X} {:08X} {:08X}{}",
                  r30.u32, r31.u32, U32(r1.u32 + 104), why, p, U32(p), U32(p + 4), U32(p + 8), U32(p + 12),
                  U32(p - 16), U32(p - 12), U32(p - 8), U32(p - 4),
                  npostrace::GuardOn() ? ": left alone (leaked)" : " - guard off (A/B): freeing anyway");
  }
  return npostrace::GuardOn();
}

// [nascarnull] 24 Dec 2026: a read of an object that is not there.
// Race_StateMissing (0x822FEE6C, sub_822FECE8: a race stage starts): sub_821B0378 gave no race object after a room
//    had closed (owner, 9 Dec 23:12:44: read of 0x10FC). true = go on behind the one check made with it (0x822FEE7C).
bool Race_StateMissing(PPCRegister& r3) {
  if (r3.u32 != 0) return false;
  static std::atomic<int> n{0};
  if (n++ < 20) REXKRNL_WARN("[nascarnull] race stage without a race object: check skipped");
  return true;
}
