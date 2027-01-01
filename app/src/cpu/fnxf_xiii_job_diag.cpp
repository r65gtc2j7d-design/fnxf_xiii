// fnxf_xiii (2026-10-25, fnxf_xiii_diag_jobs): a measurement, no change in behaviour. The 2026-10-25 inclusive profile of
// the main thread (walk and fight, 23-26 fps) has it inside the job system's run-and-wait loop (sub_82794E90) for
// nearly all its game-code time: it runs jobs itself while the three CDevCommon Task workers (sub_82795018) are idle
// most of the time (31-37% of a core between the three). This says who runs the jobs and how long they take.
//
// Every job is taken from its queue by sub_82794B68(queue, level, ...): a spinlock at queue+4 (lwarx/stwcx., spun
// without a pause), then the job's node off the level's list (its address in r3; 0 = none). The thread then runs it
// (the main thread through scheduler+32, a worker through scheduler+36) and comes back for the next one. Timed here per
// thread: the calls, the jobs taken, the time inside the take (mostly the spinlock), and each job's run time (from the
// take that returned it to the same thread's next take; a job that runs other jobs inside it ends at the first of
// them). node+8 is a member-function-pointer thunk (sub_8272E340, 82733D90, 82727638, ...: lwz r10,0(r4); lwz r11,
// 4(r4); add r3,r11,r3; bctr) and node+12 the pointer pair it calls through; the job's function is the word node+12
// points at, which the report groups jobs by (with the thunk). Each take names its list: the second argument (r5) is
// the thread's own list (0 the main thread, 1-3 the workers' indices) or -1 (the shared one), so the report says how
// many of a kind's jobs came from a thread's own list (affine: only that thread takes them).
// A [jobs] report every 10 s in the game log.
//
// Off (the default): one cvar read per take. AArch64 (the Switch) only.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/frame_latency.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "fnxf_xiii_job_take.h"
#include "fnxf_xiii_once.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__SWITCH__)
#include <switch.h>
#include "profiler/switch_cpu_profiler.h"
#endif

REXCVAR_DEFINE_BOOL(fnxf_xiii_diag_jobs, false, "fnxf_xiii",
                    "Diagnostic: the job system's jobs (sub_82794B68 takes): who runs them (the main thread or the "
                    "CDevCommon Task workers), how many, how long each runs and how long the take's spinlock takes; "
                    "a [jobs] report every 10 s in the game log. No change in behaviour")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(fnxf_xiii_diag_job_trace, false, "fnxf_xiii",
                    "Diagnostic: two whole frames of the job system every 10 s, job by job and level by level, with the "
                    "main thread's waits ([jobtrace] lines, tools/job_trace.py reads them). No change in behaviour")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_diag_job_trace_slow, 0, "fnxf_xiii",
                     "Diagnostic (fnxf_xiii_diag_job_trace): also every pair of frames with one longer than this many "
                     "milliseconds, at most one pair every 1.5 s (0: none)")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Off until a whole series has run with it on the console (IMPROVEMENTS.md).
REXCVAR_DEFINE_STRING(fnxf_xiii_diag_job_peak, "", "fnxf_xiii",
                      "Diagnostic (fnxf_xiii_cpu_profiler): the job functions to watch on the main thread (hexadecimal, "
                      "separated by spaces); a run longer than fnxf_xiii_diag_job_peak_us is written with its call "
                      "chains every 0.5 ms (\"job peak\" in the profiler's log). No change in behaviour")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_diag_job_peak_us, 3000, "fnxf_xiii",
                     "Diagnostic (fnxf_xiii_diag_job_peak): the shortest run written, in microseconds")
    .range(0, 1'000'000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(fnxf_xiii_job_longest_first, false, "fnxf_xiii",
                    "CPU (2026-12-31, with fnxf_xiii_native_job_queue): the first jobs taken at a level any thread may help with are those that "
                    "ran longest last time, so that no thread is left waiting for a long one taken last. The same jobs at the "
                    "same level (cpu/fnxf_xiii_job_take.h)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(fnxf_xiii_native_job_queue, true, "fnxf_xiii",
                    "CPU: a job is taken from the job system's queue by native code (sub_82794B68): the same reads and "
                    "writes, the spinlock without the memory barriers the recompiled lwarx / stwcx. loop repeats")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__aarch64__)

REX_EXTERN(__imp__sub_82794B68);
bool FnxfXiiiJobLevels();  // cpu/fnxf_xiii_job_levels.cpp

namespace {

// perf/exact-cpu (2026-12-29, fnxf_xiii_native_job_queue): sub_82794B68(queue r3, level r4, list r5) as native code: 1.4 %
// of the main thread in the chapter 1 fight and 2 % of each worker, nearly all of it in the recompiled spinlock (five
// full barriers around each try, and a try while another thread holds the lock takes its cache line away from it).
//
// The same as the recompiled function: the lock's word goes 0 -> 1 (big-endian 1), the first node of the list
// queue[16] + (list + 1) * 8 is unlinked and appended to the list queue[12] + (level * 5 + list + 1) * 8, the lock is
// released; r3 = the node, 0 when the list is empty. Every guest load and store of it is made in the same order, with
// the page marks of the stores (tools/store_cards.py). The order other threads can see: one full barrier before the
// first try (the recompiled code's first), acquire when the lock is taken, release when it is given back (the game's
// lwsync before each). A lock that stays taken for long gives the core up: its holder may be waiting for this core.
bool LongestFirstOn() {
  static std::atomic<int8_t> longest{-1};
  return fnxf_xiii::OnceFlag(longest, [] { return REXCVAR_GET(fnxf_xiii_job_longest_first); }) && !RexAbFlipped(kRexAbJobLongest);
}

bool NativeQueueOn() {
  static std::atomic<int8_t> queue{-1};
  return (fnxf_xiii::OnceFlag(queue, [] { return REXCVAR_GET(fnxf_xiii_native_job_queue); }) && !RexAbFlipped(kRexAbJobQueue)) ||
         (FnxfXiiiJobLevels() && !RexAbFlipped(kRexAbJobLevels));
}

void TakeNode(PPCContext &ctx, uint8_t *base) {
  if (NativeQueueOn())
    ctx.r3.u64 = fnxf_job_take::TakeJob(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, LongestFirstOn());
  else
    __imp__sub_82794B68(ctx, base);
}

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void Take(PPCContext &ctx, uint8_t *base);

constexpr uint32_t kThreads = 16;
struct ThreadRow {
  char name[48] = {};
  std::atomic<uint64_t> takes{0}, jobs{0}, take_ns{0}, run_ns{0}, run_max_ns{0};
};
ThreadRow g_threads[kThreads];
std::atomic<uint32_t> g_thread_count{0};

constexpr uint32_t kKinds = 256;
struct KindRow {
  std::atomic<uint64_t> key{0};  // thunk << 32 | function; 0 = free
  std::atomic<uint64_t> jobs{0}, run_ns{0}, main_jobs{0}, main_ns{0}, affine{0};
};
KindRow g_kinds[kKinds];
std::atomic<uint64_t> g_kinds_overflow{0};

struct ThreadState {
  int32_t index = -1;
  bool main = false;
  int64_t job_start = 0;  // 0: no job taken
  uint64_t job_key = 0;
  bool job_affine = false;
};
thread_local ThreadState t;

ThreadRow &Row() {
  if (t.index < 0) {
    t.index = int32_t(std::min(g_thread_count.fetch_add(1, std::memory_order_relaxed), kThreads - 1));
    ThreadRow &row = g_threads[t.index];
    if (!row.name[0]) {
#if defined(__SWITCH__)
      if (!os::switch_cpu_profiler::TryGetCurrentThreadName(row.name, sizeof(row.name)))
#endif
        std::snprintf(row.name, sizeof(row.name), "thread %d", t.index);
    }
    t.main = std::strncmp(row.name, "Main", 4) == 0;
  }
  return g_threads[t.index];
}

KindRow *Kind(uint64_t key) {
  if (!key)
    return nullptr;
  const uint32_t start = uint32_t((key * 0x9E3779B97F4A7C15ull) >> 56) % kKinds;
  for (uint32_t k = 0; k < kKinds; ++k) {
    KindRow &row = g_kinds[(start + k) % kKinds];
    uint64_t have = row.key.load(std::memory_order_relaxed);
    if (have == 0 && row.key.compare_exchange_strong(have, key, std::memory_order_relaxed))
      have = key;
    if (have == key)
      return &row;
  }
  return nullptr;
}

void Max(std::atomic<uint64_t> &m, uint64_t v) {
  uint64_t cur = m.load(std::memory_order_relaxed);
  while (v > cur && !m.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
  }
}

std::atomic<int64_t> g_window_start{0};
std::atomic<uint64_t> g_window_swaps{0};
std::atomic<bool> g_reporting{false};

void MaybeReport(int64_t now) {
  int64_t start = g_window_start.load(std::memory_order_relaxed);
  if (start == 0) {
    if (g_window_start.compare_exchange_strong(start, now))
      g_window_swaps.store(rex::latency::SwapCount(), std::memory_order_relaxed);
    return;
  }
  if (now - start < 10'000'000'000ll || g_reporting.exchange(true))
    return;
  const uint64_t swaps = rex::latency::SwapCount();
  const uint64_t frames = std::max<uint64_t>(1, swaps - g_window_swaps.exchange(swaps));
  const double seconds = double(now - start) / 1e9;
  g_window_start.store(now, std::memory_order_relaxed);
  REXLOG_INFO("[jobs] {:.1f} s, {} frames ({:.2f} fps): per frame; take = sub_82794B68 (its spinlock), run = the job",
              seconds, frames, double(frames) / seconds);
  const uint32_t threads = std::min(g_thread_count.load(std::memory_order_relaxed), kThreads);
  for (uint32_t i = 0; i < threads; ++i) {
    ThreadRow &r = g_threads[i];
    const uint64_t takes = r.takes.exchange(0), jobs = r.jobs.exchange(0), take_ns = r.take_ns.exchange(0),
                   run_ns = r.run_ns.exchange(0), run_max = r.run_max_ns.exchange(0);
    if (!takes)
      continue;
    REXLOG_INFO("[jobs]   {:<28} {:7.1f} takes {:6.1f} jobs; take {:6.3f} ms ({:5.2f} us avg); run {:7.3f} ms ({:6.1f} "
                "us avg, longest {:7.1f} us)",
                r.name, double(takes) / frames, double(jobs) / frames, double(take_ns) / 1e6 / frames,
                double(take_ns) / 1e3 / takes, double(run_ns) / 1e6 / frames, jobs ? double(run_ns) / 1e3 / jobs : 0.0,
                double(run_max) / 1e3);
  }
  struct Copy {
    uint64_t key, jobs, ns, main_jobs, main_ns, affine;
  };
  std::vector<Copy> kinds;
  for (KindRow &k : g_kinds) {
    const uint64_t key = k.key.load(std::memory_order_relaxed);
    if (!key)
      continue;
    Copy c{key,
           k.jobs.exchange(0),
           k.run_ns.exchange(0),
           k.main_jobs.exchange(0),
           k.main_ns.exchange(0),
           k.affine.exchange(0)};
    if (c.jobs)
      kinds.push_back(c);
  }
  std::sort(kinds.begin(), kinds.end(), [](const Copy &a, const Copy &b) { return a.ns > b.ns; });
  for (size_t i = 0; i < kinds.size() && i < 30; ++i) {
    const Copy &c = kinds[i];
    REXLOG_INFO("[jobs]     job {:08X} (thunk {:08X}): {:6.1f} jobs {:7.3f} ms ({:6.1f} us avg); by the main thread "
                "{:5.1f} jobs {:6.3f} ms; from a thread's own list {:.0f}%",
                uint32_t(c.key), uint32_t(c.key >> 32), double(c.jobs) / frames, double(c.ns) / 1e6 / frames,
                double(c.ns) / 1e3 / c.jobs, double(c.main_jobs) / frames, double(c.main_ns) / 1e6 / frames,
                100.0 * double(c.affine) / double(c.jobs));
  }
  if (const uint64_t o = g_kinds_overflow.exchange(0))
    REXLOG_INFO("[jobs]     {} jobs of kinds not in the table", o);
  g_reporting.store(false);
}

// perf/exact-cpu (2026-12-29, fnxf_xiii_diag_job_peak)
const std::vector<uint32_t> &PeakFunctions() {
  static const std::vector<uint32_t> functions = [] {
    std::vector<uint32_t> out;
    const std::string text = REXCVAR_GET(fnxf_xiii_diag_job_peak);
    for (const char *at = text.c_str(); *at;) {
      char *end = nullptr;
      const unsigned long value = std::strtoul(at, &end, 16);
      if (end == at) {
        ++at;
        continue;
      }
      out.push_back(uint32_t(value));
      at = end;
    }
    os::switch_cpu_profiler::SetJobPeaks(!out.empty());
    return out;
  }();
  return functions;
}

void Take(PPCContext &ctx, uint8_t *base) {
  static std::atomic<int8_t> peaks{-1};
  if (!fnxf_xiii::OnceFlag(peaks, [] { return !PeakFunctions().empty(); })) [[likely]] {
    TakeNode(ctx, base);
    return;
  }
  const std::vector<uint32_t> &watched = PeakFunctions();
  Row();
  static uint32_t running = 0;  // main thread only
  if (t.main && running) {
    static const uint64_t limit = uint64_t(REXCVAR_GET(fnxf_xiii_diag_job_peak_us)) * 1000;
    os::switch_cpu_profiler::JobPeakEnd(running, limit);
    running = 0;
  }
  TakeNode(ctx, base);
  if (!t.main || !ctx.r3.u32)
    return;
  const uint32_t function = __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + ctx.r3.u32 + 16));
  if (std::find(watched.begin(), watched.end(), function) != watched.end()) {
    running = function;
    os::switch_cpu_profiler::JobPeakBegin();
  }
}

bool On() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_diag_jobs); });
}

// perf/exact-cpu (2026-12-29, fnxf_xiii_diag_job_trace): kFrames whole frames into a table, written to the log by the
// main thread once they are over (the frame that writes is slow; it is not one of the recorded ones).
bool TraceOn() {
  static std::atomic<int8_t> on{-1};
  return fnxf_xiii::OnceFlag(on, [] { return REXCVAR_GET(fnxf_xiii_diag_job_trace); });
}
struct TraceEvent {
  int64_t begin, end;
  uint32_t a, b, c;  // job: the thunk (node+8), the object's first word (node+12), the function (node+16); wait: detail
  int16_t level;
  int8_t list, thread;
  char kind;  // J a job, W the job wait's yields, others: FnxfXiiiJobTraceWait
};
constexpr uint32_t kEvents = 6000, kFrames = 2;
TraceEvent g_events[kEvents];
std::atomic<uint32_t> g_event_count{0};
std::atomic<bool> g_recording{false};
uint64_t g_trace_swap = 0;     // main thread only
int64_t g_trace_frames[kFrames + 1];
int64_t g_trace_next = 0, g_trace_next_slow = 0;
std::atomic<uint32_t> g_trace_run{0};  // which recording g_events holds
thread_local uint32_t t_event = 0;     // this thread's running job: its event's index + 1
thread_local uint32_t t_event_run = 0;

TraceEvent *NewTraceEvent() {
  const uint32_t i = g_event_count.fetch_add(1, std::memory_order_relaxed);
  return i < kEvents ? &g_events[i] : nullptr;
}

void TraceDump(const char *why) {
  const uint32_t n = std::min(g_event_count.load(std::memory_order_relaxed), kEvents);
  const int64_t origin = g_trace_frames[0];
  REXLOG_INFO("[jobtrace] begin {} events, frames of {} and {} us, {}", n, (g_trace_frames[1] - origin) / 1000,
              (g_trace_frames[2] - g_trace_frames[1]) / 1000, why);
  std::string line;
  for (uint32_t i = 0; i < n; ++i) {
    const TraceEvent &e = g_events[i];
    char text[96];
    std::snprintf(text, sizeof(text), " %c%d,%d,%d,%lld,%lld,%X,%X,%X", e.kind, int(e.thread), int(e.level),
                  int(e.list), (long long)((e.begin - origin) / 100), (long long)((e.end - e.begin) / 100), e.a, e.b,
                  e.c);
    line += text;
    if (line.size() > 900 || i + 1 == n) {
      REXLOG_INFO("[jobtrace]{}", line);
      line.clear();
    }
  }
  REXLOG_INFO("[jobtrace] end");
}

#ifdef FNXF_XIII_MEM_SIM
}  // namespace
void FnxfXiiiMemSimFrame();  // cpu/fnxf_xiii_mem_sim.cpp
bool FnxfXiiiMemSimOn();
void FnxfXiiiMemSimJob(uint32_t level, uint32_t list, uint32_t thunk, uint32_t function, uint32_t object, uint32_t owner);
namespace {
#endif
// Main thread, at each take: a new frame since the last one?
void TraceFrame(int64_t now) {
  const uint64_t swap = rex::latency::SwapCount();
  if (swap == g_trace_swap)
    return;
  g_trace_swap = swap;
#ifdef FNXF_XIII_MEM_SIM
  FnxfXiiiMemSimFrame();
  return;
#endif
  static uint32_t frame = 0;
  if (g_recording.load(std::memory_order_relaxed)) {
    g_trace_frames[++frame] = now;
    if (frame < kFrames)
      return;
    g_recording.store(false, std::memory_order_release);
    static const int64_t slow_ns = int64_t(REXCVAR_GET(fnxf_xiii_diag_job_trace_slow)) * 1'000'000;
    const bool slow = slow_ns && now >= g_trace_next_slow &&
                      std::max(g_trace_frames[1] - g_trace_frames[0], g_trace_frames[2] - g_trace_frames[1]) > slow_ns;
    if (slow || now >= g_trace_next) {
      svcSleepThread(2'000'000);  // the workers' last events
      TraceDump(slow ? "slow" : "usual");
      (slow ? g_trace_next_slow : g_trace_next) = NowNs() + (slow ? 1'500'000'000ll : 10'000'000'000ll);
    }
    if (!slow_ns)
      g_trace_next = std::max(g_trace_next, now + 1);
  } else if (now >= g_trace_next || (REXCVAR_GET(fnxf_xiii_diag_job_trace_slow) && now >= g_trace_next_slow)) {
    frame = 0;
    g_trace_frames[0] = now;
    g_trace_run.fetch_add(1, std::memory_order_relaxed);
    g_event_count.store(0, std::memory_order_relaxed);
    g_recording.store(true, std::memory_order_release);
  }
}

void TraceTake(PPCContext &ctx, uint8_t *base) {
  const ThreadRow &row = Row();
  (void)row;
  const int64_t t0 = NowNs();
  if (t_event) {
    if (t_event_run == g_trace_run.load(std::memory_order_relaxed))
      g_events[t_event - 1].end = t0;
    t_event = 0;
  }
  if (t.main)
    TraceFrame(t0);
  const int16_t level = int16_t(ctx.r4.s32);
  const int8_t list = int8_t(ctx.r5.s32);
#ifdef FNXF_XIII_MEM_SIM
  if (!t.main && list == -1 && FnxfXiiiMemSimOn()) {  // left to the main thread, which records them all
    ctx.r3.u64 = 0;
    return;
  }
  Take(ctx, base);
  if (t.main) {
    const auto word = [base](uint32_t ea) { return __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + ea)); };
    const uint32_t n = ctx.r3.u32, o = n ? word(n + 12) : 0;
    FnxfXiiiMemSimJob(uint32_t(level), uint32_t(list), n ? word(n + 8) : 0, o >= 0x10000 ? word(o) : 0, n ? word(n + 16) : 0, o);
  }
  return;
#endif
  Take(ctx, base);
  const uint32_t node = ctx.r3.u32;
  if (!node || !g_recording.load(std::memory_order_acquire))
    return;
  const uint32_t i = g_event_count.fetch_add(1, std::memory_order_relaxed);
  if (i >= kEvents)
    return;
  auto word = [base](uint32_t ea) { return __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + ea)); };
  const uint32_t object = word(node + 12);
  const int64_t t1 = NowNs();
  g_events[i] = {t1,    t1,   word(node + 8), object >= 0x10000 ? word(object) : 0, word(node + 16),
                 level, list, int8_t(t.index), 'J'};
  t_event = i + 1;
  t_event_run = g_trace_run.load(std::memory_order_relaxed);
}

}  // namespace

bool FnxfXiiiJobTraceOn() { return TraceOn() && g_recording.load(std::memory_order_relaxed); }

// A wait of the calling thread that ends now: kind 'Y' a yield of the job wait, 'B' the vfx threads, 'F' the render
// thread's fence, 'M' a game mutex.
void FnxfXiiiJobTraceWait(char kind, int64_t begin, uint32_t detail) {
  Row();
  if (TraceEvent *e = NewTraceEvent())
    *e = {begin, NowNs(), detail, 0, 0, -1, -1, int8_t(t.index), kind};
}
int64_t FnxfXiiiJobTraceNow() { return NowNs(); }
// cpu/fnxf_xiii_object_chain.cpp: a job this thread did not take from a list has just run.
void FnxfXiiiJobTraceRan(const uint8_t *base, uint32_t node, int32_t level, int64_t begin) {
  Row();
  auto word = [base](uint32_t ea) { return __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + ea)); };
  const uint32_t object = word(node + 12);
  if (TraceEvent *e = NewTraceEvent())
    *e = {begin, NowNs(), word(node + 8), object >= 0x10000 ? word(object) : 0, word(node + 16), int16_t(level), -1,
          int8_t(t.index), 'J'};
}

int FnxfXiiiTaskPrefetch();  // cpu/fnxf_xiii_task_prefetch.cpp
void FnxfXiiiTaskPrefetchStart(PPCContext &ctx, uint8_t *base, uint32_t object, uint32_t function, uint32_t offset, bool main);
void FnxfXiiiTaskPrefetchEnd(PPCContext &ctx);
void FnxfXiiiTaskPrefetchFrame();
void FnxfXiiiTaskPrefetchCount(bool main);

bool FnxfXiiiJobSplit();  // cpu/fnxf_xiii_job_split.cpp
void FnxfXiiiJobSplitBefore(PPCContext &ctx, uint8_t *base, int32_t level, uint32_t argument);
bool FnxfXiiiJobSplitTaken(PPCContext &ctx, uint32_t node);
extern uint32_t g_fnxf_job_argument;  // cpu/fnxf_xiii_job_helpers.cpp

bool FnxfXiiiObjectChain();  // cpu/fnxf_xiii_object_chain.cpp
bool FnxfXiiiObjectChainRun(PPCContext &ctx, uint8_t *base, int32_t level, int32_t list);
bool FnxfXiiiObjectChainSkip(int32_t level, uint32_t node);

static void TakeAny(PPCContext &ctx, uint8_t *base);
static void TakeTimed(PPCContext &ctx, uint8_t *base);
static void TakeSplit(PPCContext &ctx, uint8_t *base);
static void TakeChain(PPCContext &ctx, uint8_t *base);

extern "C" REX_FUNC(sub_82794B68) {
  if (NativeQueueOn()) {  // fnxf_xiii_job_longest_first: how long this thread's last job ran
    static thread_local uint32_t node = 0;
    static thread_local uint64_t since = 0;
    if (node)
      fnxf_job_take::NoteTime(node, armGetSystemTick() - since);
    TakeTimed(ctx, base);
    node = ctx.r3.u32;
    since = armGetSystemTick();
    return;
  }
  TakeTimed(ctx, base);
}

static void TakeTimed(PPCContext &ctx, uint8_t *base) {
  const int prefetch = FnxfXiiiTaskPrefetch();
  if (!prefetch) {
    TakeChain(ctx, base);
    return;
  }
  if (ctx.task_touched) [[unlikely]]
    FnxfXiiiTaskPrefetchEnd(ctx);
  TakeChain(ctx, base);
  const uint32_t node = ctx.r3.u32;
  if (!node)
    return;
  Row();
  static thread_local uint32_t frame = 0;
  const uint32_t swaps = uint32_t(rex::latency::SwapCount());
  if (swaps - frame >= (t.main ? 1u : 256u)) {
    frame = swaps;
    if (t.main)
      FnxfXiiiTaskPrefetchFrame();
    FnxfXiiiTaskPrefetchCount(t.main);
  }
  if (t.main || prefetch > 1) {
    auto word = [base](uint32_t ea) { return __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + ea)); };
    FnxfXiiiTaskPrefetchStart(ctx, base, word(node + 12), word(node + 16), word(node + 20), t.main);
  }
}

static void TakeChain(PPCContext &ctx, uint8_t *base) {
  if (!FnxfXiiiObjectChain()) {
    TakeSplit(ctx, base);
    return;
  }
  const PPCRegister lists = ctx.r3, level = ctx.r4, own = ctx.r5;
  if (FnxfXiiiObjectChainRun(ctx, base, level.s32, own.s32)) {
    ctx.r3.u64 = 0;
    return;
  }
  TakeSplit(ctx, base);
  while (ctx.r3.u32 && FnxfXiiiObjectChainSkip(level.s32, ctx.r3.u32)) [[unlikely]] {
    ctx.r3 = lists;
    ctx.r4 = level;
    ctx.r5 = own;
    TakeSplit(ctx, base);
  }
}

static void TakeSplit(PPCContext &ctx, uint8_t *base) {
  if (FnxfXiiiJobSplit()) {
    Row();
    if (t.main) {
      const PPCRegister lists = ctx.r3, level = ctx.r4, own = ctx.r5;
      FnxfXiiiJobSplitBefore(ctx, base, level.s32, g_fnxf_job_argument);
      TakeAny(ctx, base);
      while (own.s32 == 0 && FnxfXiiiJobSplitTaken(ctx, ctx.r3.u32)) {
        ctx.r3 = lists;
        ctx.r4 = level;
        ctx.r5 = own;
        TakeAny(ctx, base);
      }
      return;
    }
  }
  TakeAny(ctx, base);
}

static void TakeAny(PPCContext &ctx, uint8_t *base) {
  if (TraceOn()) [[unlikely]] {
    TraceTake(ctx, base);
    return;
  }
  if (!On()) {
    Take(ctx, base);
    return;
  }
  ThreadRow &row = Row();
  const bool own_list = ctx.r5.s32 != -1;
  const int64_t t0 = NowNs();
  // The job this thread took last time has run until now.
  if (t.job_start) {
    const uint64_t ran = uint64_t(t0 - t.job_start);
    row.run_ns.fetch_add(ran, std::memory_order_relaxed);
    Max(row.run_max_ns, ran);
    if (KindRow *k = Kind(t.job_key)) {
      k->jobs.fetch_add(1, std::memory_order_relaxed);
      k->run_ns.fetch_add(ran, std::memory_order_relaxed);
      if (t.job_affine)
        k->affine.fetch_add(1, std::memory_order_relaxed);
      if (t.main) {
        k->main_jobs.fetch_add(1, std::memory_order_relaxed);
        k->main_ns.fetch_add(ran, std::memory_order_relaxed);
      }
    } else {
      g_kinds_overflow.fetch_add(1, std::memory_order_relaxed);
    }
    t.job_start = 0;
  }
  Take(ctx, base);
  const int64_t t1 = NowNs();
  row.takes.fetch_add(1, std::memory_order_relaxed);
  row.take_ns.fetch_add(uint64_t(t1 - t0), std::memory_order_relaxed);
  const uint32_t node = ctx.r3.u32;
  if (node) {
    row.jobs.fetch_add(1, std::memory_order_relaxed);
    const uint32_t w8 = __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + node + 8));
    const uint32_t w12 = __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + node + 12));
    // the function the thunk calls: the first word of the pair node+12 points at (guest memory above 64 KB)
    const uint32_t fn = w12 >= 0x10000 ? __builtin_bswap32(*reinterpret_cast<const uint32_t *>(base + w12)) : 0;
    t.job_key = uint64_t(w8) << 32 | fn;
    t.job_affine = own_list;
    t.job_start = t1;
  }
  MaybeReport(t1);
}

#endif  // __aarch64__
