// Native replacement for the game's spin barrier (vfx-qix-effect workers).
//
// sub_8274AFC0(obj, n) arms the barrier: the first arriver (CAS obj+48 0 -> 1)
// stores the participant count n at obj+32 and returns 1, the others wait for
// obj+32 to become non-zero and return 0.
// sub_8274B028(obj, n) is the barrier itself: every participant decrements
// obj+32; the last one (old value 1) adds n-1 to obj+36, waits for it to reach
// 0 and clears obj+48; the others wait for obj+32 to reach 0, then decrement
// obj+36.
//
// On the 360 this busy-waits on 6 hardware threads. On the Switch the four
// workers share 3 cores, so the spinners burn whole time slices waiting for a
// worker that is not even scheduled (~250% CPU in the main menu, 14 fps), and
// every lwarx/stwcx. pair also takes the global critical-region mutex.
// Here the same counters are updated with host atomics (the lwarx/stwcx. loops
// elsewhere still work against them: they are a CAS on the same word) and the
// waits block in the kernel's address arbiter after a short spin.

#include "cpu/fnxf_xiii_effect_sync.h"

#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

#ifdef __SWITCH__
#include <switch.h>
#endif

// perf/exact-cpu (2026-12-29): cpu/fnxf_xiii_effect_sync.h says why neither changes a result.
REXCVAR_DEFINE_BOOL(fnxf_xiii_native_effect_queue, true, "fnxf_xiii",
                    "CPU: the wait queue between the main thread and the effect threads as native code (one short lock "
                    "and one sleep a wait, instead of a critical section and three kernel events)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(fnxf_xiii_effect_early_start, false, "fnxf_xiii",
                    "CPU: an effect thread begins a phase once its list is ready, without waiting for the slowest of the "
                    "four to be awake")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_8274AFC0);
REX_EXTERN(__imp__sub_8274B028);

#if defined(__aarch64__)
// cpu/fnxf_xiii_sync_diag.cpp (fnxf_xiii_diag_sync_waits, 2026-10-25): the waits below, timed when it is on.
bool FnxfXiiiSyncDiagOn();
void FnxfXiiiSyncDiagSpin(uint32_t lr, uint64_t ns);
#define FNXF_XIII_SPIN_DIAG 1
#endif

namespace {

using Word = std::atomic<uint32_t>;

#if FNXF_XIII_SPIN_DIAG
struct SpinTimer {
  uint32_t lr;
  int64_t t0;
  explicit SpinTimer(uint32_t l) : lr(l), t0(FnxfXiiiSyncDiagOn() ? Now() : 0) {}
  ~SpinTimer() {
    if (t0)
      FnxfXiiiSyncDiagSpin(lr, uint64_t(Now() - t0));
  }
  static int64_t Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
};
#define SPIN_TIMED(ctx) SpinTimer spin_timer_(uint32_t((ctx).lr))
#else
#define SPIN_TIMED(ctx)
#endif

inline Word& At(uint8_t* base, uint32_t ea) {
  uint32_t off = 0;
#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && REX_ARCH_ARM64)
  if (ea >= 0xE0000000u) off = 0x1000u;
#endif
  return *reinterpret_cast<Word*>(base + ea + off);
}

inline uint32_t Load(Word& w) { return __builtin_bswap32(w.load(std::memory_order_acquire)); }

// Adds d to the big-endian word; returns the old value (host order).
inline uint32_t FetchAdd(Word& w, uint32_t d) {
  uint32_t raw = w.load(std::memory_order_relaxed);
  while (!w.compare_exchange_weak(raw, __builtin_bswap32(__builtin_bswap32(raw) + d),
                                  std::memory_order_seq_cst, std::memory_order_relaxed)) {
  }
  return __builtin_bswap32(raw);
}

inline void Wake(Word& w) {
#ifdef __SWITCH__
  svcSignalToAddress(&w, SignalType_Signal, 0, -1);
#else
  (void)w;
#endif
}

inline void Relax() {
#if defined(__aarch64__)
  asm volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}

// Waits while keep(value) holds.
template <typename Keep>
inline void WaitWhile(Word& w, Keep keep) {
  for (int i = 0, n = RexAbFlipped(kRexAbVfxSpin) ? 1024 : 64; i < n; ++i) {
    if (!keep(Load(w))) return;
    Relax();
  }
  for (;;) {
    const uint32_t raw = w.load(std::memory_order_acquire);
    if (!keep(__builtin_bswap32(raw))) return;
#ifdef __SWITCH__
    // Returns at once if the word already changed, so no wake is lost. The
    // 1 ms timeout only matters if guest code we do not replace writes it.
    svcWaitForAddress(&w, ArbitrationType_WaitIfEqual, static_cast<int32_t>(raw), 1000000);
#else
    std::this_thread::yield();
#endif
  }
}

namespace es = fnxf_xiii::effect_sync;

struct Arbiter {
  static void Wait(Word& w, uint32_t raw, int64_t ns) {
#ifdef __SWITCH__
    svcWaitForAddress(&w, ArbitrationType_WaitIfEqual, static_cast<int32_t>(raw), ns);
#else
    (void)w, (void)raw, (void)ns;
    std::this_thread::yield();
#endif
  }
  static void Wake(Word& w) { ::Wake(w); }
};

struct SpinThenSleep {
  template <typename Keep>
  void operator()(Word& w, Keep keep) const { WaitWhile(w, keep); }
};

thread_local es::StartState t_start;

// The start barriers of the four phases, by the return address of their Arm call; the last phase has more barriers.
bool EarlyStart(uint32_t lr, bool& more) {
  static const bool on = REXCVAR_GET(fnxf_xiii_effect_early_start);
  if (on == RexAbFlipped(kRexAbEffectEarly)) return false;
  more = lr == 0x8274D3ECu;
  return more || lr == 0x8274B6D8u || lr == 0x8274B820u || lr == 0x8274D05Cu;
}

}  // namespace

#ifdef __SWITCH__
bool FnxfXiiiEffectQueueOn() {
  static const bool on = REXCVAR_GET(fnxf_xiii_native_effect_queue);
  return on;
}
void FnxfXiiiEffectQueueWait(uint8_t* base, uint32_t queue) { es::WaitQueue<Arbiter>::Wait(base, queue); }

REX_EXTERN(__imp__sub_8278F400);
REX_HOOK_RAW(sub_8278F400) {
  if (FnxfXiiiEffectQueueOn() && (ctx.r4.u32 & 0xFF))
    es::WaitQueue<Arbiter>::WakeAll(base, ctx.r3.u32);
  else
    __imp__sub_8278F400(ctx, base);
}
#endif

// Arm: returns 1 to the first arriver.
REX_HOOK_RAW(sub_8274AFC0) {
  const uint32_t obj = ctx.r3.u32;
  const uint32_t n = ctx.r4.u32;
  SPIN_TIMED(ctx);
  Word& armed = At(base, obj + 48);
  Word& count = At(base, obj + 32);
  std::atomic_thread_fence(std::memory_order_seq_cst);

  bool more = false;
  const bool early = EarlyStart(uint32_t(ctx.lr), more);
  ctx.r3.u64 = es::ArmEarly<Arbiter>(armed, count, obj, n, early, more, t_start, SpinThenSleep{});
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

// Barrier.
REX_HOOK_RAW(sub_8274B028) {
  const uint32_t obj = ctx.r3.u32;
  const uint32_t n = ctx.r4.u32;
  SPIN_TIMED(ctx);
  Word& count = At(base, obj + 32);
  Word& leave = At(base, obj + 36);
  Word& armed = At(base, obj + 48);
  std::atomic_thread_fence(std::memory_order_seq_cst);

  if (es::PassEarly<Arbiter>(armed, count, leave, obj, t_start, SpinThenSleep{})) {
    // fnxf_xiii_effect_early_start, chosen by the thread that armed it
  } else if (FetchAdd(count, 0xFFFFFFFFu) == 1) {
    // Last arriver: release the others, wait until they have all left.
    Wake(count);
    FetchAdd(leave, n - 1);
    WaitWhile(leave, [](uint32_t v) { return v != 0; });
    armed.store(0, std::memory_order_seq_cst);
  } else {
    WaitWhile(count, [](uint32_t v) { return v != 0; });
    if (FetchAdd(leave, 0xFFFFFFFFu) == 1) Wake(leave);
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
}
