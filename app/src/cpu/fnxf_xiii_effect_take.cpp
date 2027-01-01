// perf/exact-cpu (2026-12-30): the visual effects, computed by four threads while the game's main thread sleeps: 2.2 ms of a fight
// frame (measured, 30 frames). Two options for them:
//
// fnxf_xiii_native_effect_take: the next effect taken off the phase's list by native code (cpu/fnxf_xiii_effect_take.h says how
// and why). The loops that do it took 14 % of those threads' time, a third of it on memory barriers.
// fnxf_xiii_effect_prefetch: about 40 % of their time goes in waits for memory. As for the jobs of the main thread
// (cpu/fnxf_xiii_task_prefetch.cpp), what an effect reads in a phase is noted now and then, and asked for before the next frames'
// turns; the places that note were chosen where the profiler saw those threads wait. It changes nothing the game computes.
//
// tools/effect_take.py puts the calls into the generated code: Take where a thread looks for the next effect, Begin once it has
// one. Init-only. Switch only.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/thread/mutex.h>

#include "fnxf_xiii_effect_take.h"
#include "fnxf_xiii_once.h"

REXCVAR_DEFINE_BOOL(fnxf_xiii_native_effect_take, true, "fnxf_xiii",
                    "CPU: the effect threads take the next effect of their list with one atomic step instead of two; same effects, "
                    "same order")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_effect_prefetch, 2, "fnxf_xiii",
                     "CPU: the memory a visual effect reads is asked for early, from what it read a few frames ago; changes nothing "
                     "the game computes. 0: off, 1: when it starts, 2: also four effects before (needs fnxf_xiii_task_prefetch = 2)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__)

int FnxfXiiiTaskPrefetch();  // cpu/fnxf_xiii_task_prefetch.cpp
void FnxfXiiiEffectPrefetchStart(PPCContext &ctx, uint8_t *base, uint32_t object, uint32_t phase, bool ahead);
void FnxfXiiiTaskPrefetchEnd(PPCContext &ctx);
void FnxfXiiiTaskPrefetchCount(bool main);

namespace {

bool NativeTake() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] {
           // (the other modes hold a lock around the game's atomic operations)
           return REXCVAR_GET(fnxf_xiii_native_effect_take) && rex::thread::guest_atomic_lock_mode == 0;
         }) &&
         !RexAbFlipped(kRexAbEffectTake);
}

bool Prefetch() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_effect_prefetch) > 0 && FnxfXiiiTaskPrefetch() > 1; });
}

bool Ahead() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_effect_prefetch) > 1; });
}

}  // namespace

// An effect thread looks for the next effect; `head`: the word with the list's first node. All bits set: the game's code is to do it.
extern "C" uint64_t FnxfXiiiEffectTake(PPCContext &__restrict ctx, uint8_t *base, uint32_t head) {
  if (ctx.task_touched) [[unlikely]]
    FnxfXiiiTaskPrefetchEnd(ctx);  // the one before is over
  if (!NativeTake())
    return ~uint64_t(0);
  const uint64_t took = fnxf_xiii::effect_take::Take(base, head);
  __atomic_store_n(base + (head >> 12), uint8_t(0), __ATOMIC_RELAXED);  // (tools/store_cards.py)
  if (took >> 32) {
    __builtin_prefetch(base + (took >> 32), 0, 2);  // for whoever comes next: the four cores share that cache
  } else if (!took) {
    static thread_local uint32_t lists = 0;
    if (++lists % 1024 == 0)
      FnxfXiiiTaskPrefetchCount(false);
  }
  return took;
}

// It has one, `node` of the list of the phase `phase` (0 to 4).
extern "C" void FnxfXiiiEffectBegin(PPCContext &__restrict ctx, uint8_t *base, uint32_t node, uint32_t phase) {
  if (Prefetch())
    FnxfXiiiEffectPrefetchStart(ctx, base, __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + node + 4)), phase, Ahead());
}

#endif  // __SWITCH__
