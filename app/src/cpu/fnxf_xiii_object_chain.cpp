// perf/exact-cpu (2026-12-30, fnxf_xiii_object_chain): the characters are computed without waiting for each other.
//
// The game's update is a list of levels; at each, the main thread and the job workers share the level's jobs, then all wait for
// the last one. Four of these levels (220, 234, 240, 244) hold one job per object each, the same objects in the same order
// (some 60 in a fight), and nothing else runs between them. One or two objects take far longer than the others: in a fight
// frame the last of the four levels lasts 2.7 ms because of a single job of 2.5 ms, while three cores wait.
// Here the threads take objects at the first of the four levels, the longest ones first, and run an object's four jobs in a row:
// one wait instead of four, and the long ones start at once. The three other levels are then found empty.
//
// What has to hold: no job of one object, at one of these levels, needs what another object's job of an earlier one of them
// left. In four whole fight frames recorded on the console (59 objects, every access) all they share is the game's lock around
// the physics queries and what a query keeps while it holds that lock. To be checked over whole scenes before this is on by
// default (IMPROVEMENTS.md).
// The game's own way is kept, frame by frame, when the four levels are not as described: another job among them, a job that
// is not one of the four known ones, one whose object is not found. A job added, moved or taken out while the objects run stops
// the rows where they are, and each job left waits for its level (sdk/tests/object_chain_test.cpp).
//
// Init-only. Switch only.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "fnxf_xiii_once.h"
#include <algorithm>
#include <atomic>
#include <cstdint>

#if defined(__SWITCH__)
#include <switch.h>
#include "fnxf_xiii_object_chain.h"
#endif

REXCVAR_DEFINE_BOOL(fnxf_xiii_object_chain, false, "fnxf_xiii",
                    "CPU: the threads compute the game's objects one by one, four steps in a row for each, instead of waiting "
                    "for all the objects after each step")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__)

REX_EXTERN(__imp__sub_82794C28);  // a level's lists set aside; r3 the lists, r4 the level; returns which threads are needed
REX_EXTERN(__imp__sub_821F3260);  // a job added to its level's list
REX_EXTERN(__imp__sub_821F02A0);  // a job taken out of its list
REX_EXTERN(__imp__sub_82734498);  // a job moved to another level

int FnxfXiiiTaskPrefetch();  // cpu/fnxf_xiii_task_prefetch.cpp
void FnxfXiiiTaskPrefetchStart(PPCContext &ctx, uint8_t *base, uint32_t object, uint32_t function, uint32_t offset, bool main);
void FnxfXiiiTaskPrefetchEnd(PPCContext &ctx);
extern uint32_t g_fnxf_job_argument;    // cpu/fnxf_xiii_job_helpers.cpp
extern int32_t g_fnxf_job_last_level;
bool FnxfXiiiJobTraceOn();  // cpu/fnxf_xiii_job_diag.cpp
int64_t FnxfXiiiJobTraceNow();
void FnxfXiiiJobTraceRan(const uint8_t *base, uint32_t node, int32_t level, int64_t begin);

namespace {

using namespace fnxf_object_chain;

constexpr uint32_t kScheduler = 0x82C00000u + 0xCDE4u;  // the game's pointer to its job system
Chains g_chains;
// main thread only
struct {
  uint64_t frames, objects, refused[kRefusals], window, longest, all;
  uint32_t not_done;
} g_seen;
uint64_t g_from = 0;
thread_local uint32_t t_thread = 0;  // 0 the main thread, 1 to 3 the workers

// As the game's loops do with a job they have taken (sub_82794E90, sub_82795018).
void RunOne(PPCContext &ctx, uint8_t *base, uint32_t node, uint32_t stage, uint32_t call, uint32_t argument) {
  static thread_local uint32_t known = 0;
  static thread_local PPCFunc *function = nullptr;
  if (known != call) {
    known = call;
    function = rex::runtime::ResolveIndirectFunction(call);
  }
  if (FnxfXiiiTaskPrefetch() > (t_thread ? 1 : 0))
    FnxfXiiiTaskPrefetchStart(ctx, base, Word(base, node + 12), Word(base, node + 16), Word(base, node + 20), true);
  const bool trace = FnxfXiiiJobTraceOn();
  const int64_t t0 = trace ? FnxfXiiiJobTraceNow() : 0;
  ctx.r3.u64 = t_thread;
  ctx.r4.u64 = node;
  ctx.r5.u64 = argument;
  ctx.ctr.u64 = call;
  function(ctx, base);
  if (trace) [[unlikely]]
    FnxfXiiiJobTraceRan(base, node, kLevel[stage], t0);
  if (ctx.task_touched)
    FnxfXiiiTaskPrefetchEnd(ctx);
}

void Report() {
  const double frames = double(std::max<uint64_t>(g_seen.frames, 1)), ms = 1e-6;
  REXLOG_INFO("[object chain] {} frames, {:.1f} objects; {:.3f} ms from the first to the last, the longest object {:.3f} ms, all "
              "together {:.3f} ms; lists changed on the way in {} ({} jobs lost); the game's own way: {} on one thread, {} other jobs, {} other "
              "functions, {} too many, {} too few, {} not found, {} twice",
              g_seen.frames, double(g_seen.objects) / frames, double(armTicksToNs(g_seen.window)) * ms / frames,
              double(armTicksToNs(g_seen.longest)) * ms / frames, double(armTicksToNs(g_seen.all)) * ms / frames,
              g_chains.NotDone() - g_seen.not_done, g_chains.Lost(), g_seen.refused[kOneThread], g_seen.refused[kOther],
              g_seen.refused[kFunctionOther], g_seen.refused[kTooMany], g_seen.refused[kFew], g_seen.refused[kUnknown],
              g_seen.refused[kTwice]);
  g_seen = {};
  g_seen.not_done = g_chains.NotDone();
}

}  // namespace

bool FnxfXiiiObjectChain() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_object_chain); });
}

// cpu/fnxf_xiii_job_levels.cpp, main thread: the objects of this run have been put in rows.
bool FnxfXiiiObjectChainActive() { return g_chains.Active(); }

// cpu/fnxf_xiii_job_diag.cpp: a thread asks for a job of `level`, from its own list (its number) or the shared one (-1). True: it
// has run the objects there were, there is no job for it at this level.
bool FnxfXiiiObjectChainRun(PPCContext &ctx, uint8_t *base, int32_t level, int32_t list) {
  if (list >= 0) {
    t_thread = uint32_t(list);
    return false;
  }
  if (level != kLevel[0] || !g_chains.Active())
    return false;
  const uint32_t scheduler = Word(base, kScheduler);
  const uint32_t call = Word(base, scheduler + (t_thread ? 36 : 32));
  const uint32_t argument = t_thread ? Word(base, scheduler + 20) : g_fnxf_job_argument;
  g_chains.Run(
      base, [&](uint32_t node, uint32_t stage) { RunOne(ctx, base, node, stage, call, argument); },
      [] { return armGetSystemTick(); });
  return true;
}

// The same thread has taken `node` at its level: true when it is not to run there (it ran in its object's row).
bool FnxfXiiiObjectChainSkip(int32_t level, uint32_t node) { return g_chains.Active() && g_chains.Skip(level, node); }

// cpu/fnxf_xiii_job_helpers.cpp, main thread: a run of levels is over.
void FnxfXiiiObjectChainEnd() {
  if (!g_chains.Active())
    return;
  g_chains.End();
  ++g_seen.frames;
  g_seen.objects += g_chains.Count();
  g_seen.longest += g_chains.LongestTicks();
  g_seen.all += g_chains.AllTicks();
  if (g_seen.frames >= 6000)
    Report();
}

#ifdef FNXF_XIII_MEM_SIM
bool FnxfXiiiJobCheck();  // cpu/fnxf_xiii_job_check.cpp
void FnxfXiiiJobCheckRows(uint8_t *base, uint32_t lists);
#endif

extern "C" REX_FUNC(sub_82794C28) {
#ifdef FNXF_XIII_MEM_SIM
  if (ctx.r4.s32 == kLevel[0] && g_fnxf_job_last_level >= kLevel[kStages - 1] && FnxfXiiiJobCheck())
    FnxfXiiiJobCheckRows(base, ctx.r3.u32);
#endif
  if (FnxfXiiiObjectChain()) {
    const uint32_t lists = ctx.r3.u32;
    const int32_t level = ctx.r4.s32;
    if (!g_chains.Active()) {
      if (level == kLevel[0] && g_fnxf_job_last_level >= kLevel[kStages - 1] && !RexAbFlipped(kRexAbObjectChain)) {
        Refusal refusal;
        const uint32_t objects = g_chains.Build(base, lists, &refusal);
        if (objects) {
          g_from = armGetSystemTick();
          ctx.r3.u64 = (1u << std::min(objects, 4u)) - 1;  // the main thread and up to three workers, as the game counts
          return;
        }
        if (++g_seen.refused[refusal] % 6000 == 0)
          Report();
      }
    } else if (level > kLevel[0]) {
      if (g_from) {
        g_seen.window += armGetSystemTick() - g_from;
        g_from = 0;
      }
      if (g_chains.Done(base, lists, level)) {
        ctx.r3.u64 = 0;
        return;
      }
    }
  }
  __imp__sub_82794C28(ctx, base);
}

extern "C" REX_FUNC(sub_821F3260) {
  g_chains.Adding(ctx.r4.u32, int32_t(Word(base, ctx.r4.u32 + 24)));
  __imp__sub_821F3260(ctx, base);
}
extern "C" REX_FUNC(sub_821F02A0) {
  g_chains.Removing();
  __imp__sub_821F02A0(ctx, base);
}
extern "C" REX_FUNC(sub_82734498) {
  g_chains.Adding(ctx.r4.u32, ctx.r5.s32);
  __imp__sub_82734498(ctx, base);
}

#endif  // __SWITCH__
