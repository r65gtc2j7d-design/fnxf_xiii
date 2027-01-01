// perf/exact-cpu (2026-12-29): app/src/cpu/fnxf_xiii_effect_sync.h on a PC, against the game's own algorithm.
//
// A main thread gives phases to four workers as the game does (wait queue, start barrier, list emptied with
// compare-and-swap, last one done wakes the main thread), with random delays. Checked: every item of every phase is taken
// exactly once and never before its list is set up, no phase begins before the last is over, nothing hangs, and the
// queues' and barrier's guest words end as the game's algorithm (a model in this file) leaves them.
//
//   clang++ -O2 -std=c++20 -DNOMINMAX -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -I app/src/cpu
//     tools/test_effect_sync.cpp -o test_effect_sync.exe -lsynchronization
//   test_effect_sync.exe [phases] [seed] [early 0/1]
//
// For the console (the real memory order and scheduler; 60 000 phases, result in sdmc:/switch/effect_sync_test.txt):
//   python tools/test_effect_sync_switch.py     makes out/effect_sync_test/effect_sync_test.nro
#include "fnxf_xiii_effect_sync.h"

#ifdef __SWITCH__
#include <switch.h>
#else
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <vector>

namespace es = fnxf_xiii::effect_sync;
using es::Swap;
using es::Word;

#ifdef __SWITCH__
struct PcArbiter {
  static void Wait(Word &w, uint32_t raw, int64_t ns) { svcWaitForAddress(&w, ArbitrationType_WaitIfEqual, int32_t(raw), ns); }
  static void Wake(Word &w) { svcSignalToAddress(&w, SignalType_Signal, 0, -1); }
};
void SleepMs(int ms) { svcSleepThread(int64_t(ms) * 1000000); }
void AllCores() { svcSetThreadCoreMask(CUR_THREAD_HANDLE, -1, 7); }  // the game's effect threads: cores 0-2
#else
void SleepMs(int ms) { Sleep(ms); }
void AllCores() {}
struct PcArbiter {
  static void Wait(Word &w, uint32_t raw, int64_t ns) { WaitOnAddress(&w, &raw, 4, DWORD(ns / 1000000)); }
  static void Wake(Word &w) { WakeByAddressAll(&w); }
};
#endif
using Queue = es::WaitQueue<PcArbiter>;

constexpr uint32_t kGo = 0x10000, kDone = 0x10200, kBar = 0x10400, kN = 4, kItems = 24;
std::vector<uint8_t> g_mem(0x20000);
uint8_t *const base = g_mem.data();
Word &At(uint32_t ea) { return *reinterpret_cast<Word *>(base + ea); }
uint32_t Get(uint32_t ea) { return Swap(At(ea).load()); }

std::atomic<uint32_t> g_head{0}, g_head2{0}, g_left{0}, g_phase{0}, g_errors{0}, g_ahead{0};
std::atomic<uint32_t> g_taken[2][kItems + 1], g_arrived{0};
std::atomic<bool> g_quit{false}, g_early{true};
std::atomic<uint64_t> g_progress{0};

struct Keep {
  template <typename F>
  void operator()(Word &w, F keep) const {
    for (int i = 0; i < 64; ++i)
      if (!keep(Swap(w.load(std::memory_order_acquire)))) return;
    for (;;) {
      const uint32_t raw = w.load(std::memory_order_acquire);
      if (!keep(Swap(raw))) return;
      PcArbiter::Wait(w, raw, 1000000);
    }
  }
};
thread_local es::StartState t_state;

uint32_t Arm(bool site, bool more) {
  return es::ArmEarly<PcArbiter>(At(kBar + 48), At(kBar + 32), kBar, kN, site && g_early, more, t_state, Keep{});
}
void PassBarrier() {
  Word &count = At(kBar + 32), &leave = At(kBar + 36), &armed = At(kBar + 48);
  if (es::PassEarly<PcArbiter>(armed, count, leave, kBar, t_state, Keep{})) return;
  auto add = [](Word &w, uint32_t d) {
    uint32_t raw = w.load();
    while (!w.compare_exchange_weak(raw, Swap(Swap(raw) + d))) {}
    return Swap(raw);
  };
  if (add(count, ~0u) == 1) {
    PcArbiter::Wake(count);
    add(leave, kN - 1);
    Keep{}(leave, [](uint32_t v) { return v != 0; });
    armed.store(0);
  } else {
    Keep{}(count, [](uint32_t v) { return v != 0; });
    if (add(leave, ~0u) == 1) PcArbiter::Wake(leave);
  }
}
void Pause(std::minstd_rand &r) {
  const uint32_t k = r() % 64;
  if (k == 0) SleepMs(0);
  else if (k < 4) for (volatile int i = 0; i < int(r() % 4000); i = i + 1) {}
}
void Empty(std::atomic<uint32_t> &head, int list, std::minstd_rand &r) {
  for (;;) {
    uint32_t v = head.load();
    if (!v) return;
    if (!head.compare_exchange_strong(v, v - 1)) continue;
    g_taken[list][v].fetch_add(1);
    if (g_arrived.load() < kN) g_ahead.fetch_add(1);
    Pause(r);
  }
}
void Worker(uint32_t seed) {
  AllCores();
  std::minstd_rand r(seed);
  uint32_t last = 0;
  for (;;) {
    Queue::Wait(base, kGo);
    if (g_quit) return;
    const uint32_t phase = g_phase.load();
    if (phase != last + 1) g_errors.fetch_add(1);
    last = phase;
    Pause(r);
    const bool more = phase % 4 == 0;  // the phase with several barriers
    if (Arm(true, more)) { Pause(r); g_head = kItems; }
    g_arrived.fetch_add(1);
    PassBarrier();
    Empty(g_head, 0, r);
    if (more) {
      for (int k = 0; k < 3; ++k) {
        if (Arm(false, false)) {
          Pause(r);
          if (k == 1) g_head2 = kItems;
        }
        PassBarrier();
        if (k == 1) Empty(g_head2, 1, r);
      }
    }
    Pause(r);
    g_progress.fetch_add(1);
    if (g_left.fetch_sub(1) == 1) Queue::WakeAll(base, kDone);
  }
}
FILE *g_out = stdout;
#define SAY(...) (fprintf(g_out, __VA_ARGS__), fflush(g_out))
std::atomic<bool> g_hang{false};
void Watch() {  // a hang ends the test with an error
  uint64_t was = ~0ull;
  while (!g_quit) {
    for (int i = 0; i < 80 && !g_quit; ++i) SleepMs(100);
    const uint64_t now = g_progress.load();
    if (now == was && !g_quit) {
      g_hang = true;
      SAY("HANG at %llu: go %u %u %u, done %u %u %u, start %x %x %x\n", (unsigned long long)now, Get(kGo + 8), Get(kGo + 12),
          Get(kGo + 180), Get(kDone + 8), Get(kDone + 12), Get(kDone + 180), Get(kBar + 32), Get(kBar + 36), Get(kBar + 48));
#ifdef __SWITCH__
      fclose(g_out);
      svcExitProcess();
#else
      _exit(2);
#endif
    }
    was = now;
  }
}
int Run(uint32_t phases, uint32_t seed, int early) {  // early 2: changes from phase to phase
  std::fill(g_mem.begin(), g_mem.end(), 0);
  g_quit = false;
  g_errors = g_ahead = 0;
  g_head = g_head2 = 0;
  At(kGo + 20) = Swap(kN);
  At(kDone + 20) = Swap(1);
  std::vector<std::thread> t;
  for (uint32_t i = 0; i < kN; ++i) t.emplace_back(Worker, seed * 100 + i + 1);
  std::thread watch(Watch);
  std::minstd_rand r(seed);
  const auto t0 = std::chrono::steady_clock::now();
  for (uint32_t p = 1; p <= phases; ++p) {
    if (early != 2) g_early = early != 0; else g_early = r() % 2;
    for (auto &l : g_taken) for (auto &x : l) x = 0;
    g_arrived = 0;
    g_left = kN;
    g_phase = p;
    Queue::WakeAll(base, kGo);
    Pause(r);
    Queue::Wait(base, kDone);
    if (g_left != 0) g_errors.fetch_add(1);
    for (int l = 0; l < 2; ++l)
      for (uint32_t i = 1; i <= kItems; ++i)
        if (g_taken[l][i] != uint32_t(l == 0 || p % 4 == 0)) g_errors.fetch_add(1);
    if (Get(kBar + 32) || Get(kBar + 36) || Get(kBar + 48)) g_errors.fetch_add(1);
  }
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  while (Get(kGo + 8) != kN) SleepMs(1);
  // the words the game's algorithm leaves after `phases` wakes of n waiting threads
  auto check = [&](uint32_t q, uint32_t n, uint32_t waiting) {
    bool ok = Get(q + 8) == waiting && Get(q + 12) == phases && base[q + 16] == 1 && Get(q + 20) == n &&
              Get(q + 24) == 0 && Get(q + 28) == phases % 8 && Get(q + 92) == 0 && Get(q + 156) == 0 && Get(q + 180) == 0;
    for (uint32_t i = 0; i < 16; ++i)
      ok &= Get(q + 32 + i * 4) == 0 || i == 15, ok &= Get(q + 96 + i * 4) == (i < 8 && i < phases ? n : 0) || i == 15;
    if (!ok) { g_errors.fetch_add(1); SAY("queue %x: words differ\n", (unsigned)q); }
  };
  check(kGo, kN, kN);
  check(kDone, 1, 0);
  g_quit = true;
  Queue::WakeAll(base, kGo);
  for (auto &x : t) x.join();
  watch.join();
  SAY("%u phases, seed %u, early %d: %u errors, %u items taken before all had come, %.2f us a phase\n", (unsigned)phases,
      (unsigned)seed, early, (unsigned)g_errors.load(), (unsigned)g_ahead.load(), 1e6 * s / phases);
  return g_errors != 0;
}
int main(int argc, char **argv) {
#ifdef __SWITCH__
  g_out = fopen("sdmc:/switch/effect_sync_test.txt", "w");
  if (!g_out) return 1;
  int bad = 0;
  for (int round = 0; round < 2; ++round)
    for (int early = 0; early < 3; ++early) bad |= Run(10000, round * 3 + early + 1, early);
  SAY("%s\n", bad ? "FAILED" : "ALL PASSED");
  fclose(g_out);
  return 0;
#else
  return Run(argc > 1 ? atoi(argv[1]) : 100000, argc > 2 ? atoi(argv[2]) : 1, argc > 3 ? atoi(argv[3]) : 2);
#endif
}
