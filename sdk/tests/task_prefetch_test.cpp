// perf/exact-cpu (2026-12-30): the tables of app/src/cpu/fnxf_xiii_task_prefetch.cpp, on a PC. They cannot change what the game
// computes; what they must not do is read or write outside of themselves, and what they are for is asking for the right lines.
//
// Alone: effects that come in the order of a list, a few of them new or gone from one frame to the next, each reading lines of its
// own in each phase. Every list asked for must be one that was noted, whole; and nearly all that an effect reads must have been
// asked for before it starts.
// "threads": four effect threads and three that run jobs, on tables that fill up; built with -fsanitize=address.
//   clang++ -O1 -g -fsanitize=address -std=c++23 -DFMT_HEADER_ONLY (the -I of tools/args_difftest/build.py) sdk/tests/task_prefetch_test.cpp
//   tpt.exe FRAMES SEED [threads]
#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

#include <malloc.h>

#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/frame_latency.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>

#undef REXCVAR_DEFINE_INT32
#undef REXCVAR_DEFINE_BOOL
#undef REXCVAR_GET
#undef REXLOG_INFO
struct Chain {
  Chain range(int, int) { return *this; }
  Chain lifecycle(rex::cvar::Lifecycle) { return *this; }
};
#define REXCVAR_DEFINE_INT32(name, value, group, text) \
  static int32_t cvar_##name = value;                  \
  static Chain chain_##name = Chain()
#define REXCVAR_DEFINE_BOOL(name, value, group, text) \
  static bool cvar_##name = value;                    \
  static Chain chain_##name = Chain()
#define REXCVAR_GET(name) (cvar_##name)
#define REXLOG_INFO(...) ((void)0)
#define memalign(alignment, size) _aligned_malloc(size, alignment)
#define FNXF_XIII_TASK_PREFETCH_TEST 1

std::atomic<uint64_t> g_rex_ab_flip{0};
static std::atomic<uint64_t> g_swaps{1};
uint64_t rex::latency::SwapCount() { return g_swaps.load(std::memory_order_relaxed); }

namespace {
void Ask(const uint8_t *, const uint32_t *p, uint32_t count, uint32_t near);
void AskCode(const uint32_t *p, uint32_t count);
}
#include "cpu/fnxf_xiii_task_prefetch.cpp"

using u32 = uint32_t;
using u64 = uint64_t;

static bool g_threads;
static std::unordered_map<u32, u32> g_asked;        // in this phase: a line, and the first effect that asked for it
static u32 g_now;
static std::map<u32, std::vector<u32>> g_lists;     // first line -> the lists noted that start with it
static u64 g_unknown, g_asks;

static void Fail(const char *what) {
  std::printf("failed: %s\n", what);
  std::fflush(stdout);
  std::_Exit(1);
}

namespace {
void Ask(const uint8_t *, const uint32_t *p, uint32_t count, uint32_t) {
  if (!count)
    return;
  bool inside = false;
  for (Table *t : {&g_jobs, &g_effects}) {
    const Lists *l = t->lists.load();
    inside |= l && p >= l->arena && p + count <= l->arena + t->arena;
  }
  if (!inside || count > kList)
    Fail("a list outside of its table");
  if (g_threads) {
    u32 sum = 0;
    for (u32 i = 0; i < count; ++i) sum += p[i];
    static volatile u32 sink;
    sink = sum;
    return;
  }
  ++g_asks;
  const auto known = g_lists.find(p[0]);
  if (known == g_lists.end() || known->second != std::vector<u32>(p, p + count))
    ++g_unknown;
  for (u32 i = 0; i < count; ++i) g_asked.try_emplace(p[i], g_now);
}
u64 g_code_asked = 0;
void AskCode(const uint32_t *p, uint32_t count) {
  if (!count)
    return;
  const Lists *l = g_jobs.lists.load();
  if (!l || p < l->arena || p + count > l->arena + g_jobs.arena || count > kCode)
    Fail("a list of code outside of its table");
  for (u32 i = 0; i < count && !g_threads; ++i)
    if (p[i] & 63 || p[i] - 0x7EFFFFC0u > 0x100100u)
      Fail("not a line of code");
  g_code_asked += g_threads ? 0 : count;
}
}  // namespace

static u32 Mix(u32 x) { return x = (x ^ x >> 15) * 0x2C1B3C6Du, x = (x ^ x >> 12) * 0x297A2D39u, x ^ x >> 15; }

static void Touch(PPCContext &ctx, u32 address) {  // REX_TASK_TOUCH
  u32 *at = ctx.task_touched;
  if (!at)
    return;
  *at++ = address;
  *at++ = 0x7F000000u + (Mix(address >> 14) & 0xFFFFCu);  // where the code is
  if (!(reinterpret_cast<uintptr_t>(at) & 1u << 18))
    ctx.task_touched = at;
}

// what the effect `object` reads in a phase
static std::vector<u32> Lines(u32 object, u32 phase) {
  std::vector<u32> lines;
  const u32 n = Mix(object + phase) % 23 == 0 ? 2 : 6 + Mix(object ^ phase * 77) % 90;
  for (u32 i = 0; i < n; ++i) lines.push_back((i < n / 2 ? object + 64 * i : 0x50000000u + (Mix(object * 31 + phase * 7 + i) & 0x3FFFFC0u)) & ~63u);
  return lines;
}

static int Alone(u64 frames, u64 seed) {
  std::mt19937 rng(static_cast<u32>(seed));
  PPCContext &ctx = *new PPCContext;
  ctx.task_touched = nullptr;
  std::vector<u32> list;
  u32 next = 0;
  const auto make = [&] { return 0x40000000u + 0x1000u * (next++ % 3000); };
  for (u32 i = 0; i < 300; ++i) list.push_back(make());
  u64 read = 0, early = 0, effects = 0, late_effects = 0;
  u32 again = 0;
  for (u64 f = 0; f < frames; ++f) {
    for (u32 phase = 0; phase < 5; ++phase) {
      g_asked.clear();
      for (u32 i = 0; i < list.size(); ++i) {
        const std::vector<u32> lines = Lines(list[i], phase);
        g_now = i;
        FnxfXiiiEffectPrefetchStart(ctx, nullptr, list[i], phase, true);
        if (f > 40 && i >= kAhead) {
          u64 here = 0;
          for (u32 l : lines) {
            const auto asked = g_asked.find(l);
            here += asked != g_asked.end() && asked->second < i;  // by those before it, not by itself
          }
          read += lines.size(), early += here;
          ++effects, late_effects += here < lines.size() / 2;
        }
        const bool noting = ctx.task_touched != nullptr;
        for (u32 l : lines) Touch(ctx, l + 4), Touch(ctx, l + 60), Touch(ctx, lines[0]);
        if (noting) {
          if (lines.size() >= 3)
            g_lists[lines[0]] = lines;  // (one object: another list in each phase, but each run compares with the last noted)
          FnxfXiiiTaskPrefetchEnd(ctx);
          if (ctx.task_touched)
            Fail("still noting");
        }
      }
    }
    // some are over, others start, anywhere in the list
    for (u32 k = 0; k < 4; ++k) {
      list.erase(list.begin() + rng() % list.size());
      list.insert(list.begin() + rng() % list.size(), make());
    }
    g_swaps.fetch_add(1);
    const u32 words = g_effects.words.load();
    FnxfXiiiTaskPrefetchFrame();
    again += g_effects.words.load() < words;
  }
  std::printf("%llu frames of 300 effects, 5 phases: %.1f %% of what an effect reads asked for before it starts; %.2f %% of the effects "
              "with less than half; %u known, %u words, %u times started again\n", (unsigned long long)frames, 100.0 * double(early) / double(read),
              100.0 * double(late_effects) / double(effects), g_effects.keys.load(), g_effects.words.load(), again);
  delete &ctx;
  return double(early) < 0.9 * double(read);
}

// The main thread's jobs, in nearly the same order from frame to frame, some of them taken by others: what a job reads must have been
// asked for by the other thread before it starts, and only the first lines again by itself.
static int Jobs(u64 frames, u64 seed) {
  std::mt19937 rng(static_cast<u32>(seed));
  PPCContext &ctx = *new PPCContext;
  ctx.task_touched = nullptr;
  static uint8_t memory[1];
  std::vector<u32> list;
  u32 next = 0;
  const auto make = [&] { return 0x40000000u + 0x1000u * (next++ % 3000); };
  for (u32 i = 0; i < 650; ++i) list.push_back(make());
  u64 read = 0, early = 0;
  for (u64 f = 0; f < frames; ++f) {
    g_asked.clear();
    for (u32 i = 0; i < list.size(); ++i) {
      if (rng() % 50 == 0)
        continue;  // a helper has taken it
      const std::vector<u32> lines = Lines(list[i], 1);
      g_now = i + 1;
      u64 here = 0;
      for (u32 l : lines) here += g_asked.contains(l);
      if (f > 80) read += lines.size(), early += here;
      FnxfXiiiTaskPrefetchStart(ctx, memory, list[i], 0x82000000u, 0, true);
      if (rng() % 4) AskAhead(memory, g_ahead.place.load(), true);  // the other thread, not always in time
      const bool noting = ctx.task_touched != nullptr;
      for (u32 l : lines) Touch(ctx, l + 4), Touch(ctx, l + 60);
      if (noting) {
        g_lists[lines[0]] = lines;
        FnxfXiiiTaskPrefetchEnd(ctx);
      }
    }
    for (u32 k = 0; k < 4; ++k) {
      list.erase(list.begin() + rng() % list.size());
      list.insert(list.begin() + rng() % list.size(), make());
    }
    g_swaps.fetch_add(1);
    FnxfXiiiTaskPrefetchFrame();
  }
  std::printf("%llu frames of 650 jobs: %.1f %% of what a job reads asked for before it starts; %.0f lines of code a frame\n",
              (unsigned long long)frames, 100.0 * double(early) / double(read), double(g_code_asked) / double(frames));
  delete &ctx;
  return double(early) < 0.85 * double(read);
}

static int Threads(u64 frames, u64 seed) {
  g_threads = true;
  TheLists(g_jobs), TheLists(g_effects);  // (this PC's aligned memory is not given back with free: no thread may lose that race)
  constexpr int kFour = 4, kJobs = 3;
  std::barrier sync(kFour + kJobs + 1);
  std::vector<u32> list(700);
  std::mt19937 rng(static_cast<u32>(seed));
  for (u32 &o : list) o = 0x40000000u + 0x400u * (rng() % 100000);
  std::atomic<u32> at[5]{};
  std::vector<std::thread> threads;
  for (int t = 0; t < kFour + kJobs; ++t)
    threads.emplace_back([&, t] {
      PPCContext &ctx = *new PPCContext;
      ctx.task_touched = nullptr;
      std::mt19937 mine(100 + t);
      for (u64 f = 0; f < frames; ++f) {
        sync.arrive_and_wait();
        if (t < kFour) {
          for (u32 phase = 0; phase < 5; ++phase)
            for (u32 i; (i = at[phase].fetch_add(1)) < list.size();) {
              FnxfXiiiEffectPrefetchStart(ctx, nullptr, list[i], phase, true);
              const u32 n = mine() % 400 == 0 ? 70000 : mine() % 200;  // sometimes more than the notes hold
              for (u32 k = 0; k < n; ++k) Touch(ctx, 0x40000000u + (Mix(list[i] + k) & 0xFFFFFF0u));
              if (ctx.task_touched)
                FnxfXiiiTaskPrefetchEnd(ctx);
            }
        } else {
          for (u32 k = 0; k < 400; ++k) {
            FnxfXiiiTaskPrefetchStart(ctx, nullptr, 0x40000000u + 64 * (mine() % 9000), 0x82000000u + 4 * (mine() % 9), 0, t == kFour);
            if (t == kFour + 1) AskAhead(nullptr, g_ahead.place.load(), true);
            for (u32 n = mine() % 100, i = 0; i < n; ++i) Touch(ctx, 0x40000000u + (mine() & 0xFFFFFF0u));
            if (ctx.task_touched)
              FnxfXiiiTaskPrefetchEnd(ctx);
          }
        }
        FnxfXiiiTaskPrefetchCount(false);
        sync.arrive_and_wait();
      }
      delete &ctx;
    });
  u32 again = 0;
  for (u64 f = 0; f < frames; ++f) {
    for (u32 k = 0; k < 40; ++k) list[rng() % list.size()] = 0x40000000u + 0x400u * (rng() % 100000);
    for (auto &a : at) a = 0;
    sync.arrive_and_wait();
    // the main thread's once a frame, while the others run: the tables may start again under them
    const u32 words = g_effects.words.load() + g_jobs.words.load();
    g_swaps.fetch_add(1);
    FnxfXiiiTaskPrefetchFrame();
    again += g_effects.words.load() + g_jobs.words.load() < words;
    sync.arrive_and_wait();
  }
  for (auto &t : threads) t.join();
  std::printf("threads: %llu frames, %llu effects and jobs, %u times started again; %u and %u known\n", (unsigned long long)frames,
              (unsigned long long)(g_effects.runs.load() + g_jobs.runs.load()), again, g_effects.keys.load(), g_jobs.keys.load());
  return 0;
}

int main(int argc, char **argv) {
  const u64 frames = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : 200, seed = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
  if (argc > 3)
    return Threads(frames, seed);
  const int alone = Alone(frames, seed);
  g_lists.clear();
  return Jobs(frames, seed) | alone;
}
