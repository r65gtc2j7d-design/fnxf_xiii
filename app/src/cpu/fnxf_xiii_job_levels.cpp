// perf/exact-cpu (2026-12-30): fnxf_xiii_native_job_levels, the loops that share the game's jobs between its threads (sub_82794E90 on
// the main thread, sub_82795018 on the three that help), as native code: cpu/fnxf_xiii_job_levels.h says how and why.
//
// In a fight frame recorded on the console (66 of them, 23.5 ms) the main thread spends 2.5 ms in the shared levels beside the four
// of the characters, for 1.2 ms of work left once it is shared out, and 0.2 ms going from one of its own levels to the next.
// Scheduling only: the same jobs at the same levels, taken from the same lists in the same order, nothing of a level before all of
// the one before it is over. The game's memory holds the same words after a run; its frames on the stack are the size they
// were, so that every job finds its own where it was.
// sdk/tests/job_levels_test.cpp runs the same header against the game's algorithm with real threads.
//
// Init-only. Switch only.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/frame_latency.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "fnxf_xiii_once.h"
#include <algorithm>
#include <atomic>
#include <cstdint>

#if defined(__SWITCH__)
#include "fnxf_xiii_job_levels.h"
#include "fnxf_xiii_object_chain.h"
#endif

REXCVAR_DEFINE_BOOL(fnxf_xiii_native_job_levels, true, "fnxf_xiii",
                    "CPU: the game's jobs are shared between its threads by native code: one wake-up instead of three, none for "
                    "threads that are still awake, and no waiting for a thread that comes when nothing is left. Scheduling only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_native_job_levels_stay_us, 40, "fnxf_xiii",
                     "fnxf_xiii_native_job_levels: how long a thread that helps looks for the next shared jobs before it goes to "
                     "sleep, in microseconds")
    .range(0, 2000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__)

REX_EXTERN(__imp__sub_82795018);  // the life of a thread that helps; r3 the game's scheduler, r4 the thread's number
REX_EXTERN(__imp__sub_82794978);  // the scheduler is about to go: every thread's event is set, with no level to run
REX_EXTERN(__imp__sub_829850B0);  // WaitForSingleObject
REX_EXTERN(__imp__sub_82986000);  // SetEvent
REX_EXTERN(sub_82794B68);         // a job taken from a list: cpu/fnxf_xiii_job_diag.cpp
REX_EXTERN(sub_82794C28);         // a level's lists set aside: cpu/fnxf_xiii_object_chain.cpp
REX_EXTERN(sub_82795548);         // Sleep(0): cpu/fnxf_xiii_sync_diag.cpp

bool FnxfXiiiObjectChainActive();  // cpu/fnxf_xiii_object_chain.cpp

namespace {

using fnxf_object_chain::Store;
using fnxf_object_chain::Word;

constexpr uint32_t kFrame = 160;  // the stack both of the game's loops take
fnxf_job_levels::Levels g_levels;

// What the loops need of the game. The scheduler: +12 its lists, +16 the threads' records (40 bytes each, +32 the event), +20
// where the argument for the threads that help is kept, +24 the shared level, +28 a bit for each thread still busy (the game's own
// loops), +32 and +36 what runs a job, for the main thread and for the others. The lists: +12 every level's, 40 bytes each
// (the shared one, then one for each thread), +16 the current level's.
struct Loops {
  PPCContext &ctx;
  uint8_t *const base;
  const uint32_t scheduler, thread, lists, all;
  uint32_t argument, call = 0;
  PPCFunc *function = nullptr;

  Loops(PPCContext &c, uint8_t *b, uint32_t s, uint32_t t, uint32_t a)
      : ctx(c), base(b), scheduler(s), thread(t), lists(Word(b, s + 12)), all(Word(b, lists + 12)), argument(a) {}

  bool Nothing(int32_t level) const {
    const uint32_t head = all + uint32_t(level) * 40;
    for (uint32_t k = 0; k < 5; ++k)
      if (Word(base, head + k * 8 + 4) != head + k * 8)
        return false;
    return !FnxfXiiiObjectChainActive();  // (it has something to do at the first level after the objects', empty or not)
  }
  uint32_t Prepare(int32_t level) {
    ctx.r3.u64 = lists;
    ctx.r4.s64 = level;
    sub_82794C28(ctx, base);
    return ctx.r3.u32;
  }
  void Shared(int32_t level) { Store(base, scheduler + 24, uint32_t(level)); }
  bool Reserved(uint32_t mask) const {
    const uint32_t current = Word(base, lists + 16);
    for (uint32_t i = 1; i < 4; ++i)
      if ((mask >> i & 1) && Word(base, current + (i + 1) * 8 + 4) != current + (i + 1) * 8)
        return true;
    return false;
  }
  bool RunOne(int32_t level, int32_t list) {
    ctx.r3.u64 = lists;
    ctx.r4.s64 = level;
    ctx.r5.s64 = list;
    sub_82794B68(ctx, base);
    const uint32_t node = ctx.r3.u32;
    if (!node)
      return false;
    if (const uint32_t now = Word(base, scheduler + (thread ? 36 : 32)); now != call) {
      call = now;
      function = rex::runtime::ResolveIndirectFunction(call);
    }
    ctx.r3.u64 = thread;
    ctx.r4.u64 = node;
    ctx.r5.u64 = argument;
    ctx.ctr.u64 = call;
    ctx.lr = thread ? 0x82700000u + 0x950C8u : 0x82700000u + 0x94F7Cu;  // where the game's loop calls it from
    function(ctx, base);
    return true;
  }
  void Wait() { sub_82795548(ctx, base); }

  void WaitEvent(int32_t ms) {
    ctx.r3.u64 = Word(base, Word(base, scheduler + 16) + thread * 40 + 32);
    ctx.r4.s64 = ms;
    __imp__sub_829850B0(ctx, base);
    std::atomic_thread_fence(std::memory_order_seq_cst);
  }
  void SetEvent(uint32_t other) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    ctx.r3.u64 = Word(base, Word(base, scheduler + 16) + other * 40 + 32);
    __imp__sub_82986000(ctx, base);
  }
  int32_t Woken() {
    argument = Word(base, scheduler + 20);
    return int32_t(Word(base, scheduler + 24));
  }
  void Done() {
    __atomic_fetch_and(reinterpret_cast<uint32_t *>(base + scheduler + 28), ~__builtin_bswap32(1u << thread), __ATOMIC_SEQ_CST);
    __atomic_store_n(base + ((scheduler + 28) >> 12), uint8_t(0), __ATOMIC_RELAXED);  // (tools/store_cards.py)
  }
};

// The game's frame for one of its loops.
class Frame {
 public:
  Frame(PPCContext &ctx, uint8_t *base) : ctx_(ctx), stack_(ctx.r1.u32) {
    Store(base, stack_ - kFrame, stack_);
    ctx.r1.u32 = stack_ - kFrame;
  }
  ~Frame() { ctx_.r1.u32 = stack_; }

 private:
  PPCContext &ctx_;
  const uint32_t stack_;
};

void Report() {
  static uint64_t from = 0;
  const uint64_t swaps = rex::latency::SwapCount();
  if (swaps - from < 6000)
    return;
  const double frames = double(std::max<uint64_t>(1, swaps - from)), ms = 1.0 / double(fnxf_job_levels::kTicksPerMs);
  from = swaps;
  const auto c = g_levels.TakeCounts();
  REXLOG_INFO("[job levels] a frame: {:.1f} shared levels, {:.1f} wake-ups, {:.1f} of them ahead of time, {:.1f} late; {:.1f} levels "
              "too short for one; the others work {:.3f} ms, the main thread waits for them {:.3f} ms",
              double(c.shared) / frames, double(c.wakes) / frames, double(c.early) / frames, double(c.late) / frames,
              double(c.short_ones) / frames, double(c.helped) * ms / frames, double(c.waited) * ms / frames);
}

}  // namespace

bool FnxfXiiiJobLevels() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_native_job_levels); });
}

// cpu/fnxf_xiii_job_helpers.cpp, main thread: sub_82794E90(r3 the scheduler, r4 the first level, r5 the last, r6 the argument). False:
// the game's own loop is to run them.
bool FnxfXiiiJobLevelsRun(PPCContext &ctx, uint8_t *base) {
  if (!FnxfXiiiJobLevels())
    return false;
  const PPCRegister r3 = ctx.r3, r4 = ctx.r4, r5 = ctx.r5, r6 = ctx.r6;
  Loops loops(ctx, base, r3.u32, 0, r6.u32);
  const bool ours = !RexAbFlipped(kRexAbJobLevels);
  if (ours != g_levels.Ours()) {
    g_levels.Follow(loops, ours);
    ctx.r3 = r3;
    ctx.r4 = r4;
    ctx.r5 = r5;
    ctx.r6 = r6;
  }
  if (!ours)
    return false;
  const Frame frame(ctx, base);
  Store(base, Word(base, loops.scheduler + 20), Word(base, r6.u32));
  g_levels.Run(loops, r4.s32, r5.s32);
  Store(base, loops.scheduler + 24, 0xFFFFFFFFu);
  Report();
  return true;
}

extern "C" REX_FUNC(sub_82795018) {
  if (!FnxfXiiiJobLevels()) {
    __imp__sub_82795018(ctx, base);
    return;
  }
  static std::atomic<bool> set{false};
  if (!set.exchange(true)) {
    g_levels.SetStay(uint32_t(REXCVAR_GET(fnxf_xiii_native_job_levels_stay_us)));
    REXLOG_INFO("[job levels] on: a thread that helps stays awake for {} us", REXCVAR_GET(fnxf_xiii_native_job_levels_stay_us));
  }
  const uint32_t scheduler = ctx.r3.u32, thread = ctx.r4.u32 & 3;
  const Frame frame(ctx, base);
  Loops loops(ctx, base, scheduler, thread, Word(base, scheduler + 20));
  loops.Done();
  g_levels.Helper(loops, thread);
}

// The game's threads end when their event is set and there is no level: they have to be waiting for it.
extern "C" REX_FUNC(sub_82794978) {
  if (FnxfXiiiJobLevels() && g_levels.Ours()) {
    const PPCRegister r3 = ctx.r3;
    Loops loops(ctx, base, r3.u32, 0, 0);
    g_levels.Follow(loops, false);
    ctx.r3 = r3;
  }
  __imp__sub_82794978(ctx, base);
}

#endif  // __SWITCH__
