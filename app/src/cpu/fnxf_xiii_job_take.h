// perf/exact-cpu (2026-12-29 and 2026-12-31): the native take of a job of the game's job system (cpu/fnxf_xiii_job_diag.cpp), apart
// from the console so that sdk/tests/job_take_test.cpp runs it on the PC with real threads.
//
// Longest first (fnxf_xiii_job_longest_first): at a level whose jobs any thread may take, the level lasts until its last job is
// over; a long job taken last leaves the other threads, the main one among them, with nothing to do meanwhile. So the first
// takes of a level take the jobs that were the longest the last time they ran, and the others as the game does. Which jobs
// run, at which level and on which threads is the same; the game itself starts them in whatever order its threads come.
#pragma once

#include <atomic>
#include <cstdint>
#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace fnxf_job_take {

inline constexpr uint32_t kLongEntries = 1024;  // by the node's address; another node in the same place only misses its time
inline constexpr uint32_t kLongTakes = 4;       // a level's takes that choose: one for each thread
inline constexpr uint32_t kLongWalk = 96;
struct LongEntry {
  std::atomic<uint64_t> v{0};  // node << 32 | how long it ran, in ticks
};
inline LongEntry g_long[kLongEntries];
inline uint32_t g_long_queue = 0, g_long_level = 0, g_long_takes = 0;  // under the queue's lock (the game has one)
inline std::atomic<uint64_t> g_long_moved{0};

inline LongEntry &EntryOf(uint32_t node) { return g_long[(node >> 4 ^ node >> 14) % kLongEntries]; }
inline uint32_t LastTime(uint32_t node) {
  const uint64_t v = EntryOf(node).v.load(std::memory_order_relaxed);
  return uint32_t(v >> 32) == node ? uint32_t(v) : 0;
}
inline void NoteTime(uint32_t node, uint64_t ticks) {
  EntryOf(node).v.store(uint64_t(node) << 32 | (ticks > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(ticks)),
                        std::memory_order_relaxed);
}

// Under the queue's lock: the node to take from the list `head`, whose next one is `node` (not empty).
template <typename Load>
inline uint32_t LongestFirst(const Load &load, uint32_t queue, uint32_t level, uint32_t head, uint32_t node) {
  if (g_long_queue != queue || g_long_level != level) {
    g_long_queue = queue;
    g_long_level = level;
    g_long_takes = 0;
  }
  if (g_long_takes >= kLongTakes)
    return node;
  ++g_long_takes;
  uint32_t best = node, time = LastTime(node), walked = 0;
  for (uint32_t n = load(node + 4); n != head && walked < kLongWalk; n = load(n + 4), ++walked) {
    if (const uint32_t was = LastTime(n); was > time) {
      best = n;
      time = was;
    }
  }
  if (best != node)
    g_long_moved.fetch_add(1, std::memory_order_relaxed);
  return best;
}

inline uint32_t TakeJob(uint8_t *base, uint32_t queue, uint32_t level, uint32_t list, bool longest = false) {
  auto word = [base](uint32_t ea) { return reinterpret_cast<uint32_t *>(base + ea); };
  auto load = [word](uint32_t ea) { return __builtin_bswap32(*word(ea)); };
  auto card = [base](uint32_t ea) { base[ea >> 12] = 0; };
  auto store = [word, card](uint32_t ea, uint32_t v) {
    *word(ea) = __builtin_bswap32(v);
    card(ea);
  };
  uint32_t *const lock = word(queue + 4);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  for (uint32_t spins = 0;;) {
    uint32_t expected = 0;
    if (__atomic_load_n(lock, __ATOMIC_RELAXED) == 0 &&
        __atomic_compare_exchange_n(lock, &expected, __builtin_bswap32(1u), true, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
      break;
#if defined(__aarch64__)
    asm volatile("yield");
#endif
#if defined(__SWITCH__)
    if (++spins % 1024 == 0)
      svcSleepThread(0);
#endif
  }
  card(queue + 4);
  const uint32_t head = load(queue + 16) + ((list + 1) << 3);
  uint32_t node = load(head + 4);
  if (node == head) {
    node = 0;
  } else {
    if (longest && list == 0xFFFFFFFFu)
      node = LongestFirst(load, queue, level, head, node);
    const uint32_t to = load(queue + 12) + ((level * 5 + list + 1) << 3);
    const uint32_t first = load(node), second = load(node + 4);
    store(first + 4, second);
    const uint32_t second_now = load(node + 4), first_now = load(node);
    store(second_now, first_now);
    store(load(to + 4), node);
    store(node + 4, load(to + 4));
    store(node, to);
    store(to + 4, node);
  }
  __atomic_store_n(lock, 0u, __ATOMIC_RELEASE);
  card(queue + 4);
  return node;
}

}  // namespace fnxf_job_take
