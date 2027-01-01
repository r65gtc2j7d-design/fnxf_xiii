// perf/exact-cpu (2026-12-30, fnxf_xiii_job_split): the sounds' update, a job the game reserves to its main thread, runs on a
// thread of its own, on another core, while the main thread goes on with the jobs before it.
//
// The game's update is a list of levels; at each, the main thread runs the jobs reserved to it, helps with the shared ones,
// then waits for the workers. Most of a fight frame is that one thread. The sounds' job (vtable + 112, alone at level 466) is
// started when level 420 begins and waited for at its own level, about 1 ms later: nothing after it starts sooner.
// What has to hold: no job of levels 420 to 465, nor the effect threads they start, shares a word of the game's memory with it
// but locks and the job lists. cpu/fnxf_xiii_job_check.cpp (build_switch.py --mem-sim) looks at every access of every frame.
// It found one (11,395 frames of chapter 1: menus, loading, a scene, a corridor, a whole fight): the random numbers. Each
// thread has a generator in its thread data (three functions in the whole game read that data, all three for it), and a few
// sounds draw from the main thread's. So the job runs with the main thread's data, and its first draw waits until the main
// thread has come to level 466: the same numbers in the same order. The same for the C library's rand and what it keeps for
// each thread, which that job was not seen to use.
// Of the thread it runs on, that job otherwise only asks whether it is the audio engine's own: neither thread is.
// The same for a second job (fnxf_xiii_job_split_view: vtable + 20, alone at level 450, 0.4 ms, no lock, nothing of its
// thread's own), started when level 402 begins, beside the physics, and waited for at its level. In four recorded fight frames
// nothing from level 291 to 449 touches what it reads or writes. To be checked over whole scenes: off until then.
// (Another job, vtable + 204 at level 142, looked as free in four recorded fight frames; the check found jobs that read what it
// writes in the menus and while loading, so it stays where it was.)
// Off unless asked for. Init-only. Switch only.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>

#include "fnxf_xiii_once.h"
#include <atomic>
#include <cstdint>

#if defined(__SWITCH__)
#include <switch.h>
#endif

REXCVAR_DEFINE_BOOL(fnxf_xiii_job_split, false, "fnxf_xiii",
                    "CPU: the sounds' update runs on another core while the game's main thread goes on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(fnxf_xiii_job_split_view, false, "fnxf_xiii",
                    "fnxf_xiii_job_split: a second job too (level 450), beside the physics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_job_split_cores, 0, "fnxf_xiii",
                     "fnxf_xiii_job_split: the cores that thread may use (a mask); 0: those of the job workers")
    .range(0, 15)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__)

bool FnxfXiiiJobWorkerPlace(int32_t *preferred, uint64_t *mask, int32_t *priority);  // cpu/fnxf_xiii_job_helpers.cpp
REX_EXTERN(__imp__sub_82795DA0);  // the next random number; r3 the generator
REX_EXTERN(__imp__sub_82976008);  // the C library's rand
int FnxfXiiiTaskPrefetch();                                                          // cpu/fnxf_xiii_task_prefetch.cpp
void FnxfXiiiTaskPrefetchStart(PPCContext &ctx, uint8_t *base, uint32_t object, uint32_t function, uint32_t offset, bool main);
void FnxfXiiiTaskPrefetchEnd(PPCContext &ctx);

namespace {

// The jobs that run on the other thread, in the order they are handed over: each one alone in its level's list of the main
// thread, started when the main thread comes to an earlier level.
struct Moved {
  const char *name;
  uint32_t function;
  int32_t start, level;
  uint32_t flip;  // rex/ab_trial.h
  // main thread only
  uint32_t ran_early = 0;  // its node, already run (or running) when its level comes
  uint32_t number = 0;     // of the job handed over and not yet waited for; 0 none
  uint64_t handed = 0, wait_ns = 0, run_ns = 0;
};
Moved g_moved[] = {{"the view's job", 0x82700000u + 0x2BCD8u, 402, 450, kRexAbJobSplitView},
                   {"the sounds' update", 0x82700000u + 0x27718u, 420, 466, kRexAbJobSplit}};

// A number that goes up, and who waits for it to. (libnx 4.12's LEvent with autoclear lost the signal when its waiter was
// already asleep: the kernel takes the word from 1 to 0 as it wakes it, and leventWait then looks for 2 and sleeps again.)
struct Count {
  std::atomic<uint32_t> n{0};
  void Post(uint32_t number) {
    n.store(number, std::memory_order_seq_cst);
    svcSignalToAddress(&n, SignalType_Signal, 0, 1);
  }
  void Wait(uint32_t number) {
    for (uint32_t seen; int32_t((seen = n.load(std::memory_order_seq_cst)) - number) < 0;)
      svcWaitForAddress(&n, ArbitrationType_WaitIfEqual, seen, -1);
  }
};
Count g_go, g_done;  // the number of the last job handed over, and over
struct Job {
  uint32_t thunk, object, args, argument;
  uint32_t csr, guest, guest_round;
  uint32_t thread_data, number;
  rex::system::XThread *owner;
  // written by the other thread
  uint32_t extra_guest, extra_vx;
  uint64_t ns;
} g_jobs[4];  // by number: at most one of each kind waits its turn
Job *g_job = nullptr;  // that thread only: the one it runs
std::atomic<uint32_t> g_arrived{0}, g_settling{0};  // the number of the last job the main thread has waited for
std::atomic<void *> g_extra_tls{nullptr};
uint32_t g_settled = 0;  // that thread only: the last job that drew a random number
std::atomic<bool> g_ready{false};
// main thread only
uint32_t g_number = 0;
uint64_t g_frames = 0;
std::atomic<uint32_t> g_draws{0};

uint32_t Word(const uint8_t *base, uint32_t ea) {
  return __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + ea));
}

// The job is about to use what the main thread uses too: all that comes before it in the game's order has to be done. Not for
// ever: should the main thread be waiting for a lock this job holds (never seen), 50 ms, and a line in the log.
void Settle() {
  if (g_settled == g_job->number)
    return;
  g_settled = g_job->number;
  g_draws.fetch_add(1, std::memory_order_relaxed);
  g_settling.store(1, std::memory_order_seq_cst);
  const uint64_t limit = armGetSystemTick() + armNsToTicks(50'000'000);
  for (uint32_t seen; int32_t((seen = g_arrived.load(std::memory_order_seq_cst)) - g_job->number) < 0;) {
    if (armGetSystemTick() > limit) {
      REXLOG_WARN("[job split] a job drew a random number out of turn: the main thread did not come in 50 ms");
      break;
    }
    svcWaitForAddress(&g_arrived, ArbitrationType_WaitIfEqual, seen, 10'000'000);
  }
  g_settling.store(0, std::memory_order_relaxed);
}

int ExtraThread() {
  auto *self = rex::system::XThread::GetCurrentThread();
  auto *state = self->thread_state();
  auto *dispatcher = rex::system::kernel_state()->function_dispatcher();
  const uint32_t want = uint32_t(REXCVAR_GET(fnxf_xiii_job_split_cores));
  int32_t preferred = 0, priority = 0;
  uint64_t mask = 0;
  if (FnxfXiiiJobWorkerPlace(&preferred, &mask, &priority)) {
    if (want) {
      mask = want;
      preferred = __builtin_ctz(want);
    }
    const Result r = svcSetThreadCoreMask(CUR_THREAD_HANDLE, preferred, uint32_t(mask));
    const Result p = svcSetThreadPriority(CUR_THREAD_HANDLE, uint32_t(priority));
    REXSYS_INFO("[threads] job split: cores mask {:X}, core {} preferred, priority {:X} ({:X}, {:X})", mask, preferred,
                priority, r, p);
  }
  g_extra_tls.store(armGetTls(), std::memory_order_relaxed);
  uint8_t *base = rex::system::kernel_state()->memory()->virtual_membase();
  g_ready.store(true, std::memory_order_release);
  for (uint32_t number = 1;; ++number) {
    g_go.Wait(number);
    std::atomic_thread_fence(std::memory_order_seq_cst);  // all the main thread wrote before
    Job &job = g_jobs[number % 4];
    g_job = &job;
    const uint64_t t0 = armGetSystemTick();
    auto *ctx = state->context();
    *reinterpret_cast<uint32_t *>(base + ctx->r13.u32) = __builtin_bswap32(job.thread_data);
    for (uint32_t slot = 0, value; slot < 64 && job.owner->GetTLSValue(slot, &value); ++slot)
      self->SetTLSValue(slot, value);
    ctx->fpscr.guest = job.guest;
    ctx->fpscr.guest_round = job.guest_round;
    ctx->fpscr.vx_host = 0;
    ctx->fpscr.restoreGuestBits(job.csr);
    if (FnxfXiiiTaskPrefetch())
      FnxfXiiiTaskPrefetchStart(*ctx, base, job.object, Word(base, job.args), Word(base, job.args + 4), false);
    uint64_t args[] = {job.object, job.args, job.argument};
    dispatcher->Execute(state, job.thunk, args, 3);
    if (ctx->task_touched)
      FnxfXiiiTaskPrefetchEnd(*ctx);
    ctx->fpscr.fold();
    job.extra_guest = ctx->fpscr.guest;
    job.extra_vx = ctx->fpscr.vx_host;
    job.ns = armTicksToNs(armGetSystemTick() - t0);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    g_done.Post(number);
  }
  return 0;
}

void Start() {
  static bool started = false;
  if (started)
    return;
  started = true;
  auto *kernel = rex::system::kernel_state();
  auto *thread = new rex::system::XHostThread(kernel, 512 * 1024, 0, ExtraThread);
  thread->set_name("Job Split");
  thread->Create();
}

}  // namespace

bool FnxfXiiiJobSplit() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_job_split); });
}

namespace {

void Hand(PPCContext &ctx, uint8_t *base, Moved &m, uint32_t node, uint32_t argument) {
  ctx.fpscr.fold();
  g_jobs[++g_number % 4] = {Word(base, node + 8), Word(base, node + 12), node + 16, argument,
                            ctx.fpscr.csr,        ctx.fpscr.guest,       ctx.fpscr.guest_round, Word(base, ctx.r13.u32), g_number,
                            rex::system::XThread::GetCurrentThread(), 0, 0, 0};
  m.number = g_number;
  m.ran_early = node;
  ++m.handed;
  std::atomic_thread_fence(std::memory_order_seq_cst);
  g_go.Post(g_number);
}

void Join(PPCContext &ctx, Moved &m) {
  if (!m.number)
    return;
  const uint64_t t0 = armGetSystemTick();
  g_arrived.store(m.number, std::memory_order_seq_cst);
  if (g_settling.load(std::memory_order_seq_cst))
    svcSignalToAddress(&g_arrived, SignalType_Signal, 0, 1);
  g_done.Wait(m.number);
  std::atomic_thread_fence(std::memory_order_seq_cst);  // all the job wrote
  const Job &job = g_jobs[m.number % 4];
  m.wait_ns += armTicksToNs(armGetSystemTick() - t0);
  m.run_ns += job.ns;
  ctx.fpscr.guest |= job.extra_guest;  // the exception flags it would have left
  ctx.fpscr.vx_host |= job.extra_vx;
  m.number = 0;
}

}  // namespace

// cpu/fnxf_xiii_job_diag.cpp, main thread: about to take a job of `level`, from its own list or the shared one.
void FnxfXiiiJobSplitBefore(PPCContext &ctx, uint8_t *base, int32_t level, uint32_t argument) {
  if (!g_ready.load(std::memory_order_acquire)) {
    Start();
    return;
  }
  static std::atomic<int8_t> with_view{-1};
  const bool view = fnxf_xiii::OnceFlag(with_view, [] { return REXCVAR_GET(fnxf_xiii_job_split_view); });
  for (Moved &m : g_moved) {
    if (m.number && (level >= m.level || level < m.start))
      Join(ctx, m);
    if (level != m.start || m.ran_early || m.number || RexAbFlipped(m.flip) || (&m == &g_moved[0] && !view))
      continue;
    // the job, alone in its level's list of the main thread, not taken out: it is when its level comes
    const uint32_t lists = Word(base, ctx.r3.u32 + 12), head = lists + uint32_t(m.level) * 40 + 8;
    const uint32_t node = Word(base, head);
    if (node != head && Word(base, node) == head && Word(base, node + 16) == m.function)
      Hand(ctx, base, m, node, argument);
  }
}

// The same thread has taken `node`: true when the other thread has run it.
bool FnxfXiiiJobSplitTaken(PPCContext &ctx, uint32_t node) {
  for (Moved &m : g_moved)
    if (node && node == m.ran_early) {
      Join(ctx, m);
      m.ran_early = 0;
      return true;
    }
  return false;
}

// cpu/fnxf_xiii_job_helpers.cpp, main thread: a group of levels is over.
void FnxfXiiiJobSplitEnd(PPCContext &ctx) {
  const bool report = ++g_frames % 6000 == 0;
  for (Moved &m : g_moved) {
    Join(ctx, m);
    m.ran_early = 0;
    if (!report || !m.handed)
      continue;
    REXLOG_INFO("[job split] {}: {} handed over, {:.3f} ms each, waited for {:.3f} ms", m.name, m.handed,
                double(m.run_ns) / 1e6 / double(m.handed), double(m.wait_ns) / 1e6 / double(m.handed));
    m.handed = m.run_ns = m.wait_ns = 0;
  }
  if (report)
    REXLOG_INFO("[job split] random numbers drawn in {} of them", g_draws.exchange(0, std::memory_order_relaxed));
}

extern "C" REX_FUNC(sub_82795DA0) {
  if (armGetTls() == g_extra_tls.load(std::memory_order_relaxed)) [[unlikely]]
    Settle();
  __imp__sub_82795DA0(ctx, base);
}

extern "C" REX_FUNC(sub_82976008) {
  if (armGetTls() == g_extra_tls.load(std::memory_order_relaxed)) [[unlikely]]
    Settle();
  __imp__sub_82976008(ctx, base);
}

#endif  // __SWITCH__
