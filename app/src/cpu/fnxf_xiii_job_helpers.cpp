// perf/exact-cpu (2026-12-29, fnxf_xiii_job_helpers_main_core): the job workers may use the main thread's core while
// the main thread waits for them, and only then.
//
// The main thread hands work to the job workers, runs jobs itself, then loops on Sleep(0) (sub_82795548, from
// sub_82794E90) until the last worker is done: 3.6-4.1 ms a frame in the chapter 1 fight (2026-12-29, [syncwait]).
// The workers are kept off its core (switch_guest_thread_cores: cores 1-2), where they queue behind the audio mixer,
// the XMA decoder, the render thread and the vfx threads, while core 0 does nothing but yield. Here, once such a wait
// has lasted kSpins yields, the workers' masks take in core 0: the main thread's next yield (with core migration)
// lets a worker that is ready but waiting for a core run there. When the wait ends the masks go back.
// Scheduling only: the same jobs, the same order of dispatch, the same waits; no guest state is read or written.
//
// The same for a game mutex the main thread has to sleep on while a worker holds it (waits of up to 5 ms, the holder
// itself waiting for a core): that worker's mask takes in core 0 until the main thread has the mutex.
//
// The workers are the threads whose entry is sub_82795650, known by hooking it. Init-only cvar. Switch only.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "fnxf_xiii_once.h"
#include <atomic>
#include <cstdint>

#if defined(__SWITCH__)
#include <switch.h>
#endif

REXCVAR_DEFINE_BOOL(fnxf_xiii_job_helpers_main_core, true, "fnxf_xiii",
                    "CPU: while the main thread waits for the job workers, they may also run on its core (they are "
                    "kept to cores 1-2 the rest of the time). Scheduling only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__)

REX_EXTERN(__imp__sub_82795650);
REX_EXTERN(__imp__sub_82794E90);

namespace {

constexpr uint32_t kMax = 8;
constexpr uint32_t kSpins = 12;  // ~10 us: shorter waits are over before a mask change would help
std::atomic<uint32_t> g_count{0};
struct Worker {
  Handle handle = 0;
  s32 preferred = 0;
  u64 mask = 0;
};
Worker g_worker[kMax];
std::atomic<uint32_t> g_main{0};  // the main thread's handle: the one that waits for the jobs
// only the main thread touches these (a wait nests only on its own stack)
uint32_t g_yields = 0;
bool g_open = false;

bool On() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_job_helpers_main_core); });
}

bool OnNow() { return On() && !RexAbFlipped(kRexAbJobHelpers); }

void SetMasks(bool open) {
  const uint32_t n = g_count.load(std::memory_order_acquire);
  for (uint32_t i = 0; i < n; ++i)
    svcSetThreadCoreMask(g_worker[i].handle, g_worker[i].preferred, open ? (g_worker[i].mask | 1) : g_worker[i].mask);
  g_open = open;
}

}  // namespace

// cpu/fnxf_xiii_sync_diag.cpp: the job wait's Sleep(0).
void FnxfXiiiJobWaitYield() {
  if (OnNow() && !g_open && ++g_yields == (RexAbFlipped(kRexAbHelpersEarly) ? 2u : kSpins))
    SetMasks(true);
}

// cpu/fnxf_xiii_native_locks.cpp: the main thread is about to sleep on a game mutex `owner` (a thread handle) holds. When
// that is a job worker, it may finish on core 0, idle meanwhile, instead of waiting for its turn on cores 1-2. Returns
// the worker's number + 1 for FnxfXiiiJobLockWaitEnd, 0 when nothing was changed.
uint32_t FnxfXiiiJobLockWaitBegin(uint32_t owner) {
  if (!OnNow() || g_main.load(std::memory_order_relaxed) != uint32_t(threadGetCurHandle()) || g_open || !owner)
    return 0;
  const uint32_t n = g_count.load(std::memory_order_acquire);
  for (uint32_t i = 0; i < n; ++i) {
    if (g_worker[i].handle != owner)
      continue;
    svcSetThreadCoreMask(g_worker[i].handle, g_worker[i].preferred, uint32_t(g_worker[i].mask | 1));
    return i + 1;
  }
  return 0;
}
// This thread is the one that waits for the jobs (known from its first wait on, with fnxf_xiii_job_helpers_main_core).
bool FnxfXiiiIsJobMain() {
  return g_main.load(std::memory_order_relaxed) == uint32_t(threadGetCurHandle());
}
void FnxfXiiiJobLockWaitEnd(uint32_t opened) {
  if (opened)
    svcSetThreadCoreMask(g_worker[opened - 1].handle, g_worker[opened - 1].preferred, uint32_t(g_worker[opened - 1].mask));
}

// cpu/fnxf_xiii_job_split.cpp: where the first job worker runs. False when they are not known.
bool FnxfXiiiJobWorkerPlace(int32_t *preferred, uint64_t *mask, int32_t *priority) {
  if (!g_count.load(std::memory_order_acquire))
    return false;
  *preferred = g_worker[0].preferred;
  *mask = g_worker[0].mask;
  return R_SUCCEEDED(svcGetThreadPriority(priority, g_worker[0].handle));
}

bool FnxfXiiiJobSplit();  // cpu/fnxf_xiii_job_split.cpp
void FnxfXiiiJobSplitEnd(PPCContext &ctx);
void FnxfXiiiObjectChainEnd();  // cpu/fnxf_xiii_object_chain.cpp
uint32_t g_fnxf_job_argument = 0;  // what sub_82794E90 passes to every job; main thread only
int32_t g_fnxf_job_last_level = 0;  // the last level it is to run; main thread only
bool FnxfXiiiJobLevelsRun(PPCContext &ctx, uint8_t *base);  // cpu/fnxf_xiii_job_levels.cpp

extern "C" REX_FUNC(sub_82795650) {
  if (On()) {
    Worker w;
    Thread *self = threadGetSelf();
    w.handle = self ? self->handle : 0;
    if (w.handle && R_SUCCEEDED(svcGetThreadCoreMask(&w.preferred, &w.mask, w.handle))) {
      static Mutex mutex;  // (zero is unlocked)
      mutexLock(&mutex);
      const uint32_t i = g_count.load(std::memory_order_relaxed);
      if (i < kMax) {
        g_worker[i] = w;
        g_count.store(i + 1, std::memory_order_release);
      }
      mutexUnlock(&mutex);
      REXSYS_INFO("[threads] job worker {}: cores mask {:X}, core 0 added while the main thread waits "
                  "(fnxf_xiii_job_helpers_main_core)", i, uint64_t(w.mask));
    }
  }
  __imp__sub_82795650(ctx, base);
}

extern "C" REX_FUNC(sub_82794E90) {
  g_yields = 0;
  g_fnxf_job_argument = ctx.r6.u32;
  g_fnxf_job_last_level = ctx.r5.s32;
  if (On() && !g_main.load(std::memory_order_relaxed)) [[unlikely]]
    g_main.store(uint32_t(threadGetCurHandle()), std::memory_order_relaxed);
  if (!FnxfXiiiJobLevelsRun(ctx, base))
    __imp__sub_82794E90(ctx, base);
  if (FnxfXiiiJobSplit()) [[unlikely]]
    FnxfXiiiJobSplitEnd(ctx);
  FnxfXiiiObjectChainEnd();
  if (g_open) [[unlikely]]
    SetMasks(false);
}

#else
void FnxfXiiiJobWaitYield() {}
#endif
