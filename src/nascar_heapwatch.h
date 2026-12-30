// [nascarpostrace] 3 Dec: debug watch for the zeroed heap chunk header in front of the texture at guest 0xADD71000
// (src/nascar_hooks.h Heap_FreeGuard; docs/NASCAR09_NOTES.md "crash for both players after an online race").
// Finds the writer: the 4 KB page holding the watched bytes is made read-only in all four host views of that
// guest physical page (0xA0000000 / 0xC0000000 / 0xE0000000 views and the raw physical view), so every CPU write
// to it faults. A vectored handler lets the write run one instruction (trap flag), puts the protection back and,
// when the 16 watched bytes (guest W-8 .. W+8, W = the chunk header 0xADD70FF8) changed, records the writer: thread,
// host instruction and call stack, mapped to guest functions (sub_XXXXXXXX+off) with the exe's function table. A
// poller thread also checks the bytes every millisecond and reports a change no fault explains (kernel file I/O
// into the page, which a read-only page makes fail instead; or a protection change by the game).
// Log lines: "[heapwatch] ..." in run.log. Environment: NASCAR_HEAP_WATCH=1 = on (off by default since the 3 Dec fix),
// NASCAR_HEAP_WATCH_ADDR=<hex guest address in 0xA0000000-0xBFFFFFFF> = another header (default ADD70FF8).
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>

#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nwatch {
#if defined(_WIN32)
constexpr int kMaxRecs = 400;
constexpr int kFrames = 14;
struct Rec {
  uint64_t t_us;
  uint32_t tid;
  uint64_t write_at;   // host address the fault reported
  uint8_t before[16], after[16];
  uint64_t frames[kFrames];
  int nframes;
};
inline Rec g_recs[kMaxRecs];
inline std::atomic<int> g_nrecs{0};
inline std::atomic<uint64_t> g_faults{0};
inline uint8_t* g_pages[4] = {};
inline int g_npages = 0;
inline uint8_t* g_win = nullptr;     // host address of guest W-8 (0xA0000000 view)
inline uint32_t g_guest = 0;         // W
inline uint32_t g_guest_page = 0;    // guest page of W (0xA0000000 view)
inline std::atomic<uint64_t> g_seq{0};          // bumped by every recorded change
inline uint8_t g_last_after[16] = {};
inline std::atomic_flag g_last_lock = ATOMIC_FLAG_INIT;
inline thread_local bool t_pending = false;
inline thread_local uint8_t t_before[16];
inline thread_local uint64_t t_addr = 0;
inline LARGE_INTEGER g_freq{}, g_t0{};

inline uint64_t NowUs() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return uint64_t((t.QuadPart - g_t0.QuadPart) * 1000000 / g_freq.QuadPart);
}
inline void ProtectAll(DWORD prot) {
  for (int i = 0; i < g_npages; ++i) {
    DWORD old = 0;
    VirtualProtect(g_pages[i], 4096, prot, &old);
  }
}
inline bool InPages(const uint8_t* a, int* which) {
  for (int i = 0; i < g_npages; ++i)
    if (a >= g_pages[i] && a < g_pages[i] + 4096) { *which = i; return true; }
  return false;
}

inline LONG CALLBACK Veh(EXCEPTION_POINTERS* ep) {
  EXCEPTION_RECORD* er = ep->ExceptionRecord;
  if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2 && er->ExceptionInformation[0] == 1) {
    int which = 0;
    if (!InPages(reinterpret_cast<const uint8_t*>(er->ExceptionInformation[1]), &which)) return EXCEPTION_CONTINUE_SEARCH;
    g_faults.fetch_add(1, std::memory_order_relaxed);
    std::memcpy(t_before, g_win, 16);
    t_addr = er->ExceptionInformation[1];
    t_pending = true;
    ProtectAll(PAGE_READWRITE);
    ep->ContextRecord->EFlags |= 0x100;   // trap after this one write
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  if (er->ExceptionCode == EXCEPTION_SINGLE_STEP && t_pending) {
    t_pending = false;
    uint8_t now[16];
    std::memcpy(now, g_win, 16);
    if (std::memcmp(now, t_before, 16) != 0) {
      const int i = g_nrecs.load();
      if (i < kMaxRecs) {
        Rec& r = g_recs[i];
        r.t_us = NowUs();
        r.tid = GetCurrentThreadId();
        r.write_at = t_addr;
        std::memcpy(r.before, t_before, 16);
        std::memcpy(r.after, now, 16);
        // The writer's stack, from the instruction after the write.
        CONTEXT c = *ep->ContextRecord;
        r.nframes = 0;
        for (int k = 0; k < kFrames && c.Rip; ++k) {
          r.frames[r.nframes++] = c.Rip;
          DWORD64 image = 0;
          PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
          if (fe) {
            void* hd = nullptr;
            DWORD64 ef = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fe, &c, &hd, &ef, nullptr);
          } else {
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
            c.Rsp += 8;
          }
        }
        g_nrecs.store(i + 1);
      }
      while (g_last_lock.test_and_set(std::memory_order_acquire)) {}
      std::memcpy(g_last_after, now, 16);
      g_last_lock.clear(std::memory_order_release);
      g_seq.fetch_add(1);
    }
    ProtectAll(PAGE_READONLY);
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

inline std::string Hex16(const uint8_t* b) {
  char s[64];
  std::snprintf(s, sizeof(s), "%02X%02X%02X%02X %02X%02X%02X%02X | %02X%02X%02X%02X %02X%02X%02X%02X", b[0], b[1], b[2], b[3],
                b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
  return s;
}

// Host address -> "module+off", or "sub_XXXXXXXX+off" inside the game's recompiled code.
struct Namer {
  std::vector<std::pair<uintptr_t, uint32_t>> funcs;   // host entry -> guest address, sorted
  HMODULE exe = GetModuleHandleW(nullptr);
  Namer() {
    for (const PPCFuncMapping* m = PPCFuncMappings; m->host; ++m)
      funcs.emplace_back(reinterpret_cast<uintptr_t>(m->host), uint32_t(m->guest));
    std::sort(funcs.begin(), funcs.end());
  }
  std::string Name(uint64_t a) const {
    HMODULE mod = nullptr;
    char buf[160];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(a), &mod) || !mod) {
      std::snprintf(buf, sizeof(buf), "%llX", (unsigned long long)a);
      return buf;
    }
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    std::wstring w(path, n);
    const size_t slash = w.find_last_of(L"\\/");
    std::string base;
    for (wchar_t ch : w.substr(slash == std::wstring::npos ? 0 : slash + 1)) base += char(ch);
    const uint64_t off = a - reinterpret_cast<uint64_t>(mod);
    if (mod == exe && !funcs.empty()) {
      auto it = std::upper_bound(funcs.begin(), funcs.end(), std::make_pair(uintptr_t(a), UINT32_MAX));
      if (it != funcs.begin()) {
        --it;
        const uint64_t into = a - it->first;
        if (into < 0x20000) {
          std::snprintf(buf, sizeof(buf), "%s+0x%llX(sub_%08X+0x%llX)", base.c_str(), (unsigned long long)off, it->second,
                        (unsigned long long)into);
          return buf;
        }
      }
    }
    std::snprintf(buf, sizeof(buf), "%s+0x%llX", base.c_str(), (unsigned long long)off);
    return buf;
  }
};

inline void Reporter() {
  Namer namer;
  int shown = 0;
  uint8_t seen[16];
  std::memcpy(seen, g_win, 16);
  uint64_t seen_seq = g_seq.load();
  int unexplained = 0;
  REXKRNL_WARN("[heapwatch] watching guest {:08X}-{:08X} (chunk header at {:08X}) in {} host views; now {}", g_guest - 8,
               g_guest + 7, g_guest, g_npages, Hex16(seen));
  for (int tick = 0;; ++tick) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    // Changes the poller sees that no recorded fault explains.
    uint8_t now[16];
    std::memcpy(now, g_win, 16);
    if (std::memcmp(now, seen, 16) != 0) {
      bool explained = false;
      for (int spin = 0; spin < 20 && !explained; ++spin) {   // a record may be on its way (1 ms)
        while (g_last_lock.test_and_set(std::memory_order_acquire)) {}
        explained = g_seq.load() != seen_seq && std::memcmp(g_last_after, now, 16) == 0;
        g_last_lock.clear(std::memory_order_release);
        if (!explained) std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
      if (!explained && unexplained++ < 40)
        REXKRNL_ERROR("[heapwatch] t={} ms: {:08X} changed {} -> {} with no write fault seen (kernel I/O, a write while "
                      "another thread had the page open, or the page protection was changed)", NowUs() / 1000, g_guest - 8,
                      Hex16(seen), Hex16(now));
      std::memcpy(seen, now, 16);
      seen_seq = g_seq.load();
      if (!explained) ProtectAll(PAGE_READONLY);   // put it back in case the game changed it
    }
    const int n = g_nrecs.load();
    while (shown < n) {
      const Rec& r = g_recs[shown++];
      std::string stack;
      for (int k = 0; k < r.nframes; ++k) stack += (k ? " <- " : "") + namer.Name(r.frames[k]);
      int which = 0;
      InPages(reinterpret_cast<const uint8_t*>(r.write_at), &which);
      const uint32_t guest = g_guest_page + uint32_t(r.write_at - reinterpret_cast<uint64_t>(g_pages[which]));
      const bool zero_header = std::memcmp(r.after + 8, "\0\0\0\0\0\0\0\0", 8) == 0;
      REXKRNL_WARN("[heapwatch] t={} ms thread {}: {:08X}: {} -> {} (write at {:08X}, view {}){} by {}", r.t_us / 1000,
                   r.tid, g_guest - 8, Hex16(r.before), Hex16(r.after), guest, which,
                   zero_header ? " HEADER ZERO" : "", stack);
    }
    if (tick % 10000 == 0 && tick)
      REXKRNL_INFO("[heapwatch] {} write faults on the page, {} changes recorded", g_faults.load(), g_nrecs.load());
  }
}

inline void StartOnce() {
  static std::once_flag once;
  std::call_once(once, [] {
    const char* e = std::getenv("NASCAR_HEAP_WATCH");
    if (!e || e[0] != '1') return;   // off by default since the fix (3 Dec 08:35, ReGPU band search)
    uint32_t w = 0xADD70FF8u;
    if (const char* a = std::getenv("NASCAR_HEAP_WATCH_ADDR"); a && *a) w = uint32_t(std::strtoul(a, nullptr, 16));
    if (w < 0xA0000000u + 8 || w >= 0xC0000000u || (w & 0xFFF) < 8) {
      REXKRNL_ERROR("[heapwatch] address {:08X} not usable (0xA0000000 view, not the first 8 bytes of a page)", w);
      return;
    }
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_t0);
    auto* mem = REX_KERNEL_MEMORY();
    uint8_t* vbase = mem->virtual_membase();
    const uint32_t pp = (w & 0x1FFFFFFFu) & ~0xFFFu;      // physical page
    g_guest = w;
    g_guest_page = w & ~0xFFFu;
    g_win = mem->TranslateVirtual<uint8_t*>(w - 8);
    uint8_t* cand[4] = {vbase + 0xA0000000ull + pp, vbase + 0xC0000000ull + pp, vbase + 0xE0000000ull + pp,
                        mem->physical_membase() + pp};
    for (uint8_t* c : cand) {
      MEMORY_BASIC_INFORMATION mbi{};
      if (VirtualQuery(c, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && std::memcmp(c, cand[0], 4096) == 0)
        g_pages[g_npages++] = c;
    }
    AddVectoredExceptionHandler(1, &Veh);
    ProtectAll(PAGE_READONLY);
    std::thread(&Reporter).detach();
  });
}
#else
inline void StartOnce() {}
#endif
}  // namespace nwatch
