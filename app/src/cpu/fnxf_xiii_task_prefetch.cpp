// perf/exact-cpu (2026-12-30): fnxf_xiii_task_prefetch, what a job of the game's job system is about to read asked for before
// it starts.
//
// A third of the main thread's time in a fight goes in waits for memory: some 32,000 lines of 64 bytes a frame are in neither
// cache. The game's update is a list of about 650 jobs, and a job reads nearly the same memory from one frame to the next (still
// so 20 s later: tools/task_prefetch_sites.py, frames recorded on the console). So now and then a job's run is noted: 785
// places of the recompiled code (tools/task_prefetch.py, REX_TASK_TOUCH in rex/ppc/context.h) write down the addresses they
// use, and the lines among them become the job's list. Each time the job is taken again, its whole list is asked for at once:
// the lines come together, and not one wait after the other.
// A prefetch changes no register and no memory and cannot fault: a list that is wrong, stale, or half written by another
// thread costs time and nothing else. Nothing here is guest state, and the game's code cannot see any of it.
// (Before, 2026-12-29: 256 places asked for what each had used in the frame before, a few turns ahead: 0.64 ms of a fight frame.)
// 2026-12-31, fnxf_xiii_task_prefetch_ahead: the main thread runs its jobs in nearly the same order in every frame, and one of the helpers'
// cores has nothing to do before nine of them in ten. A thread there, of the lowest priority, asks for the lists of the jobs that come
// next, and for the code they run (the places note where they are), into the cache the four cores share: the main thread finds it there.
// The visual effects have tables of their own and one step more, FnxfXiiiEffectPrefetchStart below: fnxf_xiii_effect_prefetch.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/frame_latency.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

#include <malloc.h>
#if defined(__SWITCH__)
#include <switch.h>
#endif

REXCVAR_DEFINE_INT32(fnxf_xiii_task_prefetch, 2, "fnxf_xiii",
                     "CPU (perf/exact-cpu): the memory a job of the game reads is asked for before it starts, from what it read "
                     "a few frames ago; changes nothing the game computes. 0: off, 1: the main thread's jobs, 2: the workers' too")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_task_prefetch_near, 96, "fnxf_xiii",
                     "fnxf_xiii_task_prefetch: how many lines of a job go to the first cache (512 fill it), the rest to the second")
    .range(0, 8192)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_task_prefetch_every, 32, "fnxf_xiii",
                     "fnxf_xiii_task_prefetch: a job is noted again after this many frames")
    .range(1, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(fnxf_xiii_task_prefetch_lists, true, "fnxf_xiii",
                    "fnxf_xiii_task_prefetch: a job also asks for the list of the job its thread ran after it the last time, and for the "
                    "entry of the one after that: finding what to ask for no longer waits for the memory. Asks only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(fnxf_xiii_task_prefetch_ahead, 0, "fnxf_xiii",
                     "fnxf_xiii_task_prefetch: a thread on a helper's core, when it has nothing else to do, asks for what the main thread's "
                     "next jobs read. 0: off, 1: the memory, 2: the code too")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__aarch64__) || defined(FNXF_XIII_TASK_PREFETCH_TEST)  // sdk/tests/task_prefetch_test.cpp

int FnxfXiiiTaskPrefetch();

namespace {

constexpr uint32_t kNotes = 1u << 16;                   // words a run may note, two at a time: REX_TASK_TOUCH stops at bit 18 of the place
constexpr uint32_t kCode = 1024;                        // lines of code a list may have
constexpr uint32_t kList = 8192, kSeen = 1u << 14;      // lines a list may have; the table that finds the doubles

struct Entry {
  std::atomic<uint64_t> key;    // 0: free
  std::atomic<uint64_t> span;   // where its list starts in the arena (low half), how many lines of memory, how many of code: inside it
  std::atomic<uint32_t> noted;  // the frame it was last noted in; 0 never
  std::atomic<uint32_t> turn;   // how many effects had begun when it last did; the main thread's jobs: the same, and one more
  std::atomic<uint32_t> first;  // the arena's words it has, `room` times 16
  std::atomic<uint16_t> room;
  std::atomic<uint8_t> busy;    // a thread is noting it
  std::atomic<uint8_t> times;   // it was noted, up to 4
};
static_assert(sizeof(Entry) == 32);
constexpr uint32_t First(uint64_t span) { return uint32_t(span); }
constexpr uint32_t Count(uint64_t span) { return uint32_t(span >> 32) & 0xFFFF; }
constexpr uint32_t Code(uint64_t span) { return uint32_t(span >> 48); }

struct Lists {
  Entry *entries;
  uint32_t *arena;
};

struct Table {
  const uint32_t entries, arena;  // jobs known; words of all the lists
  const uint32_t old;             // one not noted for so many frames is over: a new one may have its place
  const char *const name;
  std::atomic<Lists *> lists{nullptr};
  std::atomic<uint32_t> words{0}, keys{0};
  std::atomic<uint64_t> asked{0}, runs{0}, noted{0}, ahead{0};
};
Table g_jobs{4096, 1u << 20, 256, "jobs"}, g_effects{8192, 1u << 19, 96, "effects"};

struct Notes {
  uint32_t *addresses = nullptr;  // kNotes words on twice their size
  uint64_t *seen = nullptr;
  uint32_t *code = nullptr;  // kCode and a few
  Entry *entry = nullptr;
  Table *table = &g_jobs;  // this thread's
  uint32_t generation = 0;
  uint64_t asked = 0, runs = 0, noted = 0, ahead = 0;
  Entry *before = nullptr, *before2 = nullptr;  // the jobs this thread ran last (fnxf_xiii_task_prefetch_lists)
};
thread_local Notes t_notes;

Lists *TheLists(Table &table) {
  Lists *lists = table.lists.load(std::memory_order_acquire);
  if (!lists) {
    const size_t entries = table.entries * sizeof(Entry), arena = table.arena * sizeof(uint32_t);
    auto *room = static_cast<uint8_t *>(memalign(64, 64 + entries + arena));
    if (!room)
      return nullptr;
    std::memset(room, 0, 64 + entries + arena);
    auto *made = new (room) Lists{reinterpret_cast<Entry *>(room + 64), reinterpret_cast<uint32_t *>(room + 64 + entries)};
    if (table.lists.compare_exchange_strong(lists, made, std::memory_order_acq_rel)) {
      REXLOG_INFO("[task prefetch] on: {}", table.name);
      return made;
    }
    std::free(room);
  }
  return lists;
}

uint64_t Key(uint32_t object, uint32_t what) {
  const uint64_t key = (uint64_t(object) << 32 | what) * 0x9E3779B97F4A7C15ull;
  return (key ^ key >> 32) * 0xD6E8FEB86659FD93ull | 1;
}

Entry *Find(Table &table, Lists &lists, uint64_t key, uint32_t frame) {
  Entry *over = nullptr;
  uint64_t over_key = 0;
  for (uint32_t k = 0, i = uint32_t(key >> 48) % table.entries; k < 24; ++k, i = (i + 1) % table.entries) {
    Entry &e = lists.entries[i];
    uint64_t have = e.key.load(std::memory_order_relaxed);
    if (have == key)
      return &e;
    if (have == 0) {
      if (over)
        break;
      if (e.key.compare_exchange_strong(have, key, std::memory_order_relaxed)) {
        table.keys.fetch_add(1, std::memory_order_relaxed);
        return &e;
      }
      if (have == key)
        return &e;
    }
    if (!over) {
      const uint32_t noted = e.noted.load(std::memory_order_relaxed);
      if (noted && frame - noted > table.old && !e.busy.load(std::memory_order_relaxed)) {
        over = &e;
        over_key = have;
      }
    }
  }
  if (!over || !over->key.compare_exchange_strong(over_key, key, std::memory_order_relaxed))
    return nullptr;
  over->span.store(0, std::memory_order_relaxed);
  over->noted.store(0, std::memory_order_relaxed);
  over->times.store(0, std::memory_order_relaxed);
  return over;
}

// Another place of the game has other jobs: when the tables are nearly full, start again. A list somebody still reads or
// writes meanwhile only gives wrong guesses.
void StartAgainWhenFull(Table &table) {
  Lists *const lists = table.lists.load(std::memory_order_relaxed);
  if (!lists || (table.words.load(std::memory_order_relaxed) < table.arena - table.arena / 8 &&
                 table.keys.load(std::memory_order_relaxed) < table.entries / 4 * 3))
    return;
  for (uint32_t i = 0; i < table.entries; ++i) {
    Entry &e = lists->entries[i];
    if (e.busy.load(std::memory_order_acquire))
      continue;
    e.span.store(0, std::memory_order_relaxed);
    e.noted.store(0, std::memory_order_relaxed);
    e.times.store(0, std::memory_order_relaxed);
    e.first.store(0, std::memory_order_relaxed);
    e.room.store(0, std::memory_order_relaxed);
    e.key.store(0, std::memory_order_relaxed);
  }
  table.keys.store(0, std::memory_order_relaxed);
  table.words.store(0, std::memory_order_relaxed);
}

#if defined(__aarch64__)
inline void Ask(const uint8_t *base, const uint32_t *p, uint32_t count, uint32_t near) {
  const uint32_t *const end = p + count, *const close = p + std::min(count, near);
  for (; p < close; ++p)
    __builtin_prefetch(base + *p, 0, 3);
  for (; p + 8 <= end; p += 8) {
    asm volatile("prfm pldl1keep, [%0, #256]\n\tprfm pldl2keep, [%1, %w2, uxtw]\n\tprfm pldl2keep, [%1, %w3, uxtw]\n\t"
                 "prfm pldl2keep, [%1, %w4, uxtw]\n\tprfm pldl2keep, [%1, %w5, uxtw]"
                 :
                 : "r"(p), "r"(base), "r"(p[0]), "r"(p[1]), "r"(p[2]), "r"(p[3]));
    asm volatile("prfm pldl2keep, [%0, %w1, uxtw]\n\tprfm pldl2keep, [%0, %w2, uxtw]\n\t"
                 "prfm pldl2keep, [%0, %w3, uxtw]\n\tprfm pldl2keep, [%0, %w4, uxtw]"
                 :
                 : "r"(base), "r"(p[4]), "r"(p[5]), "r"(p[6]), "r"(p[7]));
  }
  for (; p < end; ++p)
    asm volatile("prfm pldl2keep, [%0, %w1, uxtw]" : : "r"(base), "r"(*p));
}
#endif

// The lines of code are kept by the low half of where they are; the program is far smaller than 4 GB.
#if defined(__aarch64__)
inline void AskCode(const uint32_t *p, uint32_t count) {
  const auto anchor = reinterpret_cast<uintptr_t>(&FnxfXiiiTaskPrefetch);
  for (const uint32_t *const end = p + count; p < end; ++p)
    asm volatile("prfm pldl2keep, [%0, %w1, sxtw]" : : "r"(anchor), "r"(*p - uint32_t(anchor)));
}
#endif

uint32_t Frame() { return uint32_t(rex::latency::SwapCount()) | 0x80000000u; }

}  // namespace

namespace {
// An option read at every job: without the barrier of a function's own static (fnxf_xiii_once.h). Two threads may read it at once
// the first time: the same value.
template <typename Get>
int32_t Option(std::atomic<int32_t> &kept, Get &&get) {
  int32_t v = kept.load(std::memory_order_relaxed);
  if (v < 0) [[unlikely]]
    kept.store(v = get(), std::memory_order_relaxed);
  return v;
}
}  // namespace

int FnxfXiiiTaskPrefetch() {
  static std::atomic<int32_t> mode{-1};
  return Option(mode, [] { return REXCVAR_GET(fnxf_xiii_task_prefetch); });
}

namespace {

uint32_t Near() {
  static std::atomic<int32_t> lines{-1};
  const uint32_t set = uint32_t(Option(lines, [] { return REXCVAR_GET(fnxf_xiii_task_prefetch_near); }));
  return RexAbFlipped(kRexAbPrefetchNear) ? 512 : set;
}

uint32_t Every() {
  static std::atomic<int32_t> frames{-1};
  const uint32_t set = uint32_t(Option(frames, [] { return REXCVAR_GET(fnxf_xiii_task_prefetch_every); }));
  return RexAbFlipped(kRexAbPrefetchEvery) ? 128 : set;
}

bool ListsOn() {
  static std::atomic<int32_t> on{-1};
  return (Option(on, [] { return int32_t(REXCVAR_GET(fnxf_xiii_task_prefetch_lists)); }) != 0) != RexAbFlipped(kRexAbPrefetchLists);
}

// The run that starts is to be noted.
void Note(PPCContext &ctx, Table &table, Entry &e, uint32_t frame) {
  Notes &t = t_notes;
  if (!t.addresses) {
    t.addresses = static_cast<uint32_t *>(memalign(kNotes * 8, kNotes * 4));
    t.seen = static_cast<uint64_t *>(std::calloc(kSeen, sizeof(uint64_t)));
    t.code = static_cast<uint32_t *>(std::calloc(kCode, sizeof(uint32_t)));
    if (!t.addresses || !t.seen || !t.code) {
      t.addresses = nullptr;
      return;
    }
  }
  if (e.busy.exchange(1, std::memory_order_acquire))
    return;
  e.noted.store(frame, std::memory_order_relaxed);
  e.times.store(std::min<uint32_t>(e.times.load(std::memory_order_relaxed) + 1u, 4u), std::memory_order_relaxed);
  t.entry = &e;
  t.table = &table;
  ctx.task_touched = t.addresses;
}

}  // namespace

// What the main thread's next jobs are, as far as the last frame tells, and the thread that asks for them.
namespace {
constexpr uint32_t kJobTurns = 4096, kJobsAhead = 6;
struct alignas(64) Ahead {
  std::atomic<uint32_t> place{0};   // the next job is the one that began at this turn in the last frame
  std::atomic<uint32_t> asleep{0};
  alignas(64) std::atomic<uint32_t> asked{0};  // up to this turn, not counting it
  alignas(64) std::atomic<uint16_t> at[kJobTurns]{};
  uint32_t turns = 0;  // main thread only
};
Ahead g_ahead;
uint8_t *g_ahead_base = nullptr;

int32_t AheadMode() {
  static std::atomic<int32_t> mode{-1};
  return Option(mode, [] { return REXCVAR_GET(fnxf_xiii_task_prefetch_ahead); });
}

// Asks for what comes up to kJobsAhead jobs after `place` and was not asked for yet.
void AskAhead(const uint8_t *base, uint32_t place, bool code) {
  const Lists *const lists = g_jobs.lists.load(std::memory_order_acquire);
  if (!lists)
    return;
  const uint32_t asked = g_ahead.asked.load(std::memory_order_relaxed), end = place + kJobsAhead;
  for (uint32_t turn = asked - place <= kJobsAhead ? asked : place; turn != end; ++turn) {
    const Entry &e = lists->entries[g_ahead.at[turn % kJobTurns].load(std::memory_order_relaxed)];
    const uint64_t span = e.span.load(std::memory_order_relaxed);
    if (!span)
      continue;
    Ask(base, lists->arena + First(span), Count(span), 0);
    if (code)
      AskCode(lists->arena + First(span) + Count(span), Code(span));
  }
  g_ahead.asked.store(end, std::memory_order_relaxed);
}

#if defined(__SWITCH__)
void AheadMain(void *) {
  const bool code = AheadMode() > 1;
  uint32_t seen = 0, quiet = 0;
  for (;;) {
    const uint32_t place = g_ahead.place.load(std::memory_order_acquire);
    if (place != seen) {
      seen = place;
      quiet = 0;
      if (!RexAbFlipped(kRexAbPrefetchAhead) && !RexAbFlipped(kRexAbTaskPrefetch))
        AskAhead(g_ahead_base, place, code);
    } else if (++quiet > 25) {  // a millisecond without a new job: the main thread will say
      quiet = 0;
      g_ahead.asleep.store(1, std::memory_order_seq_cst);
      if (g_ahead.place.load(std::memory_order_seq_cst) == seen)
        svcWaitForAddress(&g_ahead.asleep, ArbitrationType_WaitIfEqual, 1, 100'000'000);
      g_ahead.asleep.store(0, std::memory_order_relaxed);
      continue;
    }
    svcWaitForAddress(&g_ahead.place, ArbitrationType_WaitIfEqual, place, 40'000);  // nobody signals it: a sleep, unless it has moved
  }
}

// The helpers' cores, never the one the sound is on; the lowest priority the system gives.
void AheadStart(uint8_t *base) {
  g_ahead_base = base;
  static Thread thread;
  for (int priority = 0x3F; priority > 0x2C; --priority)
    if (R_SUCCEEDED(threadCreate(&thread, AheadMain, nullptr, nullptr, 0x4000, priority, 2))) {
      const Result r = svcSetThreadCoreMask(thread.handle, 2, 0b110);
      REXLOG_INFO("[task prefetch] ahead: priority {:X}, cores 1 and 2 ({:X}, {:X})", priority, r, threadStart(&thread));
      return;
    }
  REXLOG_WARN("[task prefetch] ahead: no thread");
}
#else
void AheadStart(uint8_t *base) { g_ahead_base = base; }
#endif

// Main thread: `e` begins. True: what it reads was asked for already.
bool AheadTurn(const Lists &lists, Entry &e, uint8_t *base) {
  if (!g_ahead_base) [[unlikely]]
    AheadStart(base);
  Ahead &a = g_ahead;
  const uint32_t turn = a.turns++, after = e.turn.load(std::memory_order_relaxed);
  e.turn.store(turn + 1, std::memory_order_relaxed);
  a.at[turn % kJobTurns].store(uint16_t(&e - lists.entries), std::memory_order_relaxed);
  if (!after || turn - after >= kJobTurns - 4 * kJobsAhead)
    return false;
  const bool asked = a.asked.load(std::memory_order_relaxed) - after < kJobsAhead;
  a.place.store(after, std::memory_order_seq_cst);
#if defined(__SWITCH__)
  if (a.asleep.load(std::memory_order_seq_cst)) [[unlikely]] {
    a.asleep.store(0, std::memory_order_relaxed);
    svcSignalToAddress(&a.asleep, SignalType_Signal, 0, 1);
  }
#endif
  return asked;
}
}  // namespace

// This thread is about to run the job `what` of `object` (function, and what it adds to the object).
void FnxfXiiiTaskPrefetchStart(PPCContext &ctx, uint8_t *base, uint32_t object, uint32_t function, uint32_t offset, bool main) {
  Lists *const lists = TheLists(g_jobs);
  if (!lists)
    return;
  const uint64_t key = Key(object + offset, function);
  const uint32_t frame = Frame();
  Entry *const e = Find(g_jobs, *lists, key, frame);
  if (!e)
    return;
  Notes &t = t_notes;
  // `turn` of a job (AheadTurn is not on): the entries this thread went to next the last time, one and two jobs later. The first
  // is in the cache if the job before this one asked for it; so its list can be asked for now, and its successor's entry.
  if (!AheadMode() && ListsOn()) {
    const uint32_t me = uint32_t(e - lists->entries), after = e->turn.load(std::memory_order_relaxed);
    if (t.before)
      t.before->turn.store((t.before->turn.load(std::memory_order_relaxed) & 0xFFFF0000u) | me, std::memory_order_relaxed);
    if (t.before2)
      t.before2->turn.store((t.before2->turn.load(std::memory_order_relaxed) & 0xFFFFu) | me << 16, std::memory_order_relaxed);
    t.before2 = std::exchange(t.before, e);
    __builtin_prefetch(&lists->entries[(after >> 16) % g_jobs.entries], 0, 3);
    const uint64_t next = lists->entries[(after & 0xFFFF) % g_jobs.entries].span.load(std::memory_order_relaxed);
    for (uint32_t k = 0; k < std::min(Count(next), 256u); k += 16)
      __builtin_prefetch(lists->arena + First(next) + k, 0, 2);
  }
  const bool asked = main && AheadMode() && AheadTurn(*lists, *e, base) && !RexAbFlipped(kRexAbPrefetchAhead);
  const uint64_t span = e->span.load(std::memory_order_relaxed);
  if (span && !RexAbFlipped(kRexAbTaskPrefetch)) {
    const uint32_t count = asked ? std::min(Count(span), Near()) : Count(span);  // the others are in the second cache, or on their way
    Ask(base, lists->arena + First(span), count, Near());
    t.asked += count;
    t.ahead += asked;
  }
  ++t.runs;
  const uint32_t noted = e->noted.load(std::memory_order_relaxed);
  if (!noted || frame - noted >= Every() + (uint32_t(key >> 40) & 7))
    Note(ctx, g_jobs, *e, frame);
}

// The effects of a phase come in nearly the same order in every frame, a few microseconds each, to four threads in turn: too short
// for a list asked for at an effect's own start to help its first reads. So each also asks for the one that came four turns after
// it in the last frame, into the cache the cores share. That one's list has to come from memory itself: it is asked for four turns
// earlier, and the entry that says where it is four turns earlier still. Nothing here is read through an address of the game.
namespace {
constexpr uint32_t kTurns = 4096, kAhead = 4;
struct alignas(64) Phase {
  std::atomic<uint32_t> turns{0};                 // effects begun in this phase, in all
  alignas(64) std::atomic<uint16_t> at[kTurns]{};  // the entries of the last ones
};
Phase g_phases[5];
}  // namespace

// This thread is about to compute the effect `object` in the phase `phase`, 0 to 4. `ahead`: also what comes next.
void FnxfXiiiEffectPrefetchStart(PPCContext &ctx, uint8_t *base, uint32_t object, uint32_t phase, bool ahead) {
  Table &table = g_effects;
  Lists *const lists = TheLists(table);
  if (!lists)
    return;
  const uint64_t key = Key(object, phase);
  const uint32_t frame = Frame();
  Entry *const e = Find(table, *lists, key, frame);
  if (!e)
    return;
  Notes &t = t_notes;
  t.table = &table;
  Phase &p = g_phases[phase];
  const uint32_t turn = p.turns.fetch_add(1, std::memory_order_relaxed), before = e->turn.load(std::memory_order_relaxed);
  e->turn.store(turn, std::memory_order_relaxed);
  p.at[turn % kTurns].store(uint16_t(e - lists->entries), std::memory_order_relaxed);
  if (!RexAbFlipped(kRexAbEffectPrefetch)) {
    const uint64_t span = e->span.load(std::memory_order_relaxed);
    Ask(base, lists->arena + First(span), Count(span), Near());
    t.asked += Count(span);
    if (ahead && turn - before < kTurns - 4 * kAhead) {
      const auto after = [&](uint32_t turns) -> Entry & {
        return lists->entries[p.at[(before + turns) % kTurns].load(std::memory_order_relaxed)];
      };
      __builtin_prefetch(&after(3 * kAhead), 0, 2);
      const uint64_t second = after(2 * kAhead).span.load(std::memory_order_relaxed);
      for (uint32_t k = 0; k < std::min(Count(second), 256u); k += 16)
        __builtin_prefetch(lists->arena + First(second) + k, 0, 2);
      const uint64_t first = after(kAhead).span.load(std::memory_order_relaxed);
      Ask(base, lists->arena + First(first), Count(first), 0);
      t.asked += Count(first);
    }
  }
  ++t.runs;
  // (an effect lives a second or two, and its first frames are not like the others)
  const uint32_t noted = e->noted.load(std::memory_order_relaxed);
  if (!noted || frame - noted >= std::min(Every(), 2u << e->times.load(std::memory_order_relaxed)) + (uint32_t(key >> 40) & 3))
    Note(ctx, table, *e, frame);
}

namespace {
void NextGeneration(Notes &t) {
  if (++t.generation == 0) {
    std::memset(t.seen, 0, kSeen * sizeof(uint64_t));
    t.generation = 1;
  }
}
// The first time this line is met since NextGeneration.
inline bool New(Notes &t, uint32_t line) {
  const uint64_t mark = uint64_t(t.generation) << 32 | line;
  for (uint32_t h = (line * 0x9E3779B1u) >> 18;; h = (h + 1) % kSeen) {
    if (t.seen[h] == mark)
      return false;
    if (uint32_t(t.seen[h] >> 32) != t.generation) {
      t.seen[h] = mark;
      return true;
    }
  }
}
}  // namespace

// The job this thread was noting is over (it is about to take another one).
void FnxfXiiiTaskPrefetchEnd(PPCContext &ctx) {
  Notes &t = t_notes;
  const uint32_t *const end = ctx.task_touched;
  ctx.task_touched = nullptr;
  Entry *const e = t.entry;
  Table &table = *t.table;
  Lists *const lists = table.lists.load(std::memory_order_relaxed);
  if (!e || !lists)
    return;
  t.entry = nullptr;
  NextGeneration(t);
  const uint32_t notes = std::min(uint32_t(end - t.addresses), kNotes) & ~1u;
  // the lines of code first: the one of each place, one before and two after
  uint32_t codes = 0, last_code = ~0u;
  if (&table == &g_jobs && AheadMode() > 1) {
    for (uint32_t i = 1; i < notes && codes < kCode; i += 2) {
      const uint32_t at = t.addresses[i] >> 6;
      if (at == last_code)
        continue;
      last_code = at;
      for (uint32_t line = at - 1; line != at + 3 && codes < kCode; ++line)
        if (New(t, line & 0x3FFFFFFu))
          t.code[codes++] = line << 6;
    }
    NextGeneration(t);
  }
  // the lines of memory, each once, in the order they were first used; written over the addresses
  uint32_t *const out = t.addresses;
  uint32_t count = 0, last = ~0u;
  for (uint32_t i = 0; i < notes && count < kList; i += 2) {
    const uint32_t line = t.addresses[i] >> 6;
    if (line == last)
      continue;
    last = line;
    if (New(t, line))
      out[count++] = line << 6;
  }
  t.noted += notes / 2;
  if (count < 3) {
    e->span.store(0, std::memory_order_relaxed);
  } else {
    uint32_t first = e->first.load(std::memory_order_relaxed), room = e->room.load(std::memory_order_relaxed) * 16u;
    const uint32_t both = count + codes;
    if (both > room) {
      room = (both + both / 4 + 15) & ~15u;
      first = table.words.fetch_add(room, std::memory_order_relaxed);
      if (first > table.arena - (kList + kCode) * 2)
        first = room = 0;
      e->first.store(first, std::memory_order_relaxed);
      e->room.store(uint16_t(room / 16), std::memory_order_relaxed);
    }
    if (room) {
      std::memcpy(lists->arena + first, out, count * sizeof(uint32_t));
      if (codes)
        std::memcpy(lists->arena + first + count, t.code, codes * sizeof(uint32_t));
      e->span.store(uint64_t(codes) << 48 | uint64_t(count) << 32 | first, std::memory_order_relaxed);
    }
  }
  e->busy.store(0, std::memory_order_release);
}

// Main thread, once a frame.
void FnxfXiiiTaskPrefetchFrame() {
  StartAgainWhenFull(g_jobs);
  StartAgainWhenFull(g_effects);
}

// Each thread's counts, now and then: a [task prefetch] line in the log every 6,000 frames.
void FnxfXiiiTaskPrefetchCount(bool main) {
  Notes &t = t_notes;
  t.table->asked.fetch_add(std::exchange(t.asked, 0), std::memory_order_relaxed);
  t.table->runs.fetch_add(std::exchange(t.runs, 0), std::memory_order_relaxed);
  t.table->noted.fetch_add(std::exchange(t.noted, 0), std::memory_order_relaxed);
  t.table->ahead.fetch_add(std::exchange(t.ahead, 0), std::memory_order_relaxed);
  static uint64_t from = 0;  // main thread only
  const uint64_t swaps = main ? rex::latency::SwapCount() : 0;
  if (!main || swaps - from < 6000)
    return;
  const double frames = double(std::max<uint64_t>(1, swaps - std::exchange(from, swaps)));
  for (Table *table : {&g_jobs, &g_effects})
    REXLOG_INFO("[task prefetch] a frame: {:.0f} {}, {:.0f} lines asked for, {:.0f} addresses noted, {:.0f} asked for ahead; {} known, {} words",
                double(table->runs.exchange(0)) / frames, table->name, double(table->asked.exchange(0)) / frames,
                double(table->noted.exchange(0)) / frames, double(table->ahead.exchange(0)) / frames, table->keys.load(std::memory_order_relaxed),
                table->words.load(std::memory_order_relaxed));
}

#endif  // __aarch64__
