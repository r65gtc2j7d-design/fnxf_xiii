// perf/exact-cpu (2026-12-30, fnxf_xiii_object_chain): the logic of cpu/fnxf_xiii_object_chain.cpp, apart from the console so that
// sdk/tests/object_chain_test.cpp can run it on the PC. All words are the game's (big-endian) at base + address.
//
// The game's job lists (its object `lists`): +4 a spinlock, +12 the lists of every level, 40 bytes each: the shared one, then
// one for each of the four threads; +20 a byte, everything on the main thread. A list's head and its nodes: +0 the one
// before, +4 the one after. A node: +12 the object, +16 the job's function.
// Before a level the game moves its lists aside; a thread takes the first node, puts it back in front of the level's list, and
// runs it: after a level its list is the other way round.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace fnxf_object_chain {

inline constexpr uint32_t kStages = 4, kMost = 192;
inline constexpr int32_t kLevel[kStages] = {220, 234, 240, 244};
// (written so that tools/direct_calls.py does not take them for hooked functions)
inline constexpr uint32_t kFunction[kStages] = {0x82700000u + 0x3CB38u, 0x82700000u + 0x37158u, 0x82700000u + 0x346E0u,
                                                0x82700000u + 0x33F68u};

inline uint32_t Word(const uint8_t *base, uint32_t ea) {
  return __builtin_bswap32(__atomic_load_n(reinterpret_cast<const uint32_t *>(base + ea), __ATOMIC_RELAXED));
}
// with the page mark of tools/store_cards.py
inline void Store(uint8_t *base, uint32_t ea, uint32_t v) {
  __atomic_store_n(reinterpret_cast<uint32_t *>(base + ea), __builtin_bswap32(v), __ATOMIC_RELAXED);
  __atomic_store_n(base + (ea >> 12), uint8_t(0), __ATOMIC_RELAXED);
}

inline int Stage(int32_t level) {
  for (uint32_t s = 0; s < kStages; ++s)
    if (level == kLevel[s])
      return int(s);
  return -1;
}

class ListLock {  // the game's: 0 free, 1 taken
 public:
  ListLock(uint8_t *base, uint32_t lists) : base_(base), at_(lists + 4) {
    auto *const word = reinterpret_cast<uint32_t *>(base + at_);
    for (uint32_t tries = 0;; ++tries) {
      uint32_t expected = 0;
      if (__atomic_load_n(word, __ATOMIC_RELAXED) == 0 &&
          __atomic_compare_exchange_n(word, &expected, __builtin_bswap32(1u), false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
        break;
#if defined(__SWITCH__)
      if (tries % 1024 == 1023)
        svcSleepThread(0);
#endif
    }
    __atomic_store_n(base + (at_ >> 12), uint8_t(0), __ATOMIC_RELAXED);
  }
  ~ListLock() {
    __atomic_store_n(reinterpret_cast<uint32_t *>(base_ + at_), 0u, __ATOMIC_SEQ_CST);
    __atomic_store_n(base_ + (at_ >> 12), uint8_t(0), __ATOMIC_RELAXED);
  }
  ListLock(const ListLock &) = delete;
  ListLock &operator=(const ListLock &) = delete;

 private:
  uint8_t *base_;
  uint32_t at_;
};

enum Refusal : uint32_t { kNone, kOneThread, kOther, kFunctionOther, kTooMany, kFew, kUnknown, kTwice, kRefusals };

class Chains {
 public:
  bool Active() const { return active_.load(std::memory_order_acquire); }
  uint32_t Count() const { return count_; }
  uint32_t NotDone() const { return not_done_; }  // frames whose lists changed on the way
  uint32_t Lost() const { return lost_; }  // jobs added too late that were not kept (kLate): never expected

  // Main thread, instead of preparing level 220: the objects' jobs of the four levels, object by object. 0 when this frame's
  // are not as expected (why: *refusal): the game's own way then. Otherwise how many objects.
  uint32_t Build(uint8_t *base, uint32_t lists, Refusal *refusal) {
    Remember();
    active_.store(false, std::memory_order_relaxed);
    count_ = 0;
    ListLock lock(base, lists);
    changed_.store(false, std::memory_order_seq_cst);
    *refusal = Fill(base, lists);
    if (*refusal != kNone) {
      count_ = 0;
      return 0;
    }
    // the longest ones first: the last to finish is the one all wait for
    for (uint32_t k = 0; k < count_; ++k) {
      chain_[k].cost = Known(chain_[k].object);
      order_[k] = uint16_t(k);
    }
    std::sort(order_, order_ + count_, [this](uint16_t a, uint16_t b) {
      return chain_[a].cost != chain_[b].cost ? chain_[a].cost > chain_[b].cost : a < b;
    });
    turned_ = false;
    late_count_.store(0, std::memory_order_relaxed);
    next_.store(0, std::memory_order_relaxed);
    active_.store(true, std::memory_order_release);
    return count_;
  }

  // Every thread, at level 220: objects until there are none left. job(node, stage) runs one; ticks() is a clock.
  template <typename Job, typename Ticks>
  void Run(const uint8_t *base, Job &&job, Ticks &&ticks) {
    for (uint32_t i; (i = next_.fetch_add(1, std::memory_order_relaxed)) < count_;) {
      Chain &c = chain_[order_[i]];
      const uint64_t from = ticks();
      for (uint32_t s = 0; s < kStages; ++s) {
        // A job has been added to the lists or taken out of them: what is left waits for its own level, as in the game.
        if (s && changed_.load(std::memory_order_acquire))
          break;
        const uint32_t node = c.node[s];
        if (!node || Word(base, node) == node)  // none, or out of its list by now: the game would not find it
          continue;
        c.ran |= uint8_t(1u << s);
        t_stage = int(s);
        job(node, s);
        t_stage = 0;
      }
      c.cost = uint32_t(std::min<uint64_t>(ticks() - from, 0xFFFFFFFFu));
    }
  }

  // Main thread, a level after 220 of the same run, before it is prepared. True: all its jobs are done, there is nothing to
  // prepare. False: the game's own way (with Skip).
  bool Done(uint8_t *base, uint32_t lists, int32_t level) {
    if (!turned_) {  // the threads are through level 220
      turned_ = true;
      ListLock lock(base, lists);
      Turn(base, Head(base, lists, 0));
    }
    const int s = Stage(level);
    if (s <= 0)
      return false;
    ListLock lock(base, lists);  // whoever adds a job sets changed_ before it takes this lock
    if (changed_.load(std::memory_order_seq_cst))
      return false;
    // (one that set it before Build and took the lock after it is seen here: a job too many)
    const uint32_t head = Head(base, lists, uint32_t(s));
    uint32_t ran = 0, there = 0;
    for (uint32_t k = 0; k < count_; ++k)
      ran += chain_[k].ran >> s & 1;
    for (uint32_t node = Word(base, head + 4); node != head && there <= ran; node = Word(base, node + 4))
      ++there;
    if (there != ran) {
      changed_.store(true, std::memory_order_seq_cst);
      return false;
    }
    Turn(base, head);
    return true;
  }

  // Any thread, about to take a job out of its list.
  void Removing() {
    if (active_.load(std::memory_order_acquire))
      changed_.store(true, std::memory_order_seq_cst);
  }
  // Any thread, about to put a job into a list, that of `level`. Put there by a job that runs before its level has come, into
  // a level that is over by then in the game: it is for the next frame.
  void Adding(uint32_t node, int32_t level) {
    if (!active_.load(std::memory_order_acquire))
      return;
    changed_.store(true, std::memory_order_seq_cst);
    const uint32_t there = std::min(late_count_.load(std::memory_order_acquire), kLate);
    for (uint32_t i = 0; i < there; ++i)
      if (late_[i].load(std::memory_order_relaxed) == node)
        late_[i].store(0, std::memory_order_relaxed);
    if (t_stage > 0 && level > kLevel[0] && level <= kLevel[t_stage]) {
      const uint32_t i = late_count_.fetch_add(1, std::memory_order_acq_rel);
      if (i < kLate)
        late_[i].store(node, std::memory_order_relaxed);
      else
        ++lost_;
    }
  }

  // A thread has taken this node at `level`: is it not to run there, because it has run already or came too late?
  bool Skip(int32_t level, uint32_t node) const {
    if (level <= kLevel[0] || level > kLevel[kStages - 1])
      return false;
    const uint32_t late = std::min(late_count_.load(std::memory_order_acquire), kLate);
    for (uint32_t i = 0; i < late; ++i)
      if (late_[i].load(std::memory_order_relaxed) == node)
        return true;
    const int s = Stage(level);
    if (s <= 0)
      return false;
    for (uint32_t k = 0; k < count_; ++k)
      if (chain_[k].node[s] == node)
        return (chain_[k].ran >> s & 1) != 0;
    return false;
  }

  // Main thread: the run of levels is over.
  void End() {
    if (!active_.load(std::memory_order_relaxed))
      return;
    active_.store(false, std::memory_order_release);
    not_done_ += changed_.load(std::memory_order_seq_cst);
  }

  uint64_t LongestTicks() const {
    uint32_t most = 0;
    for (uint32_t k = 0; k < count_; ++k)
      most = std::max(most, chain_[k].cost);
    return most;
  }
  uint64_t AllTicks() const {
    uint64_t all = 0;
    for (uint32_t k = 0; k < count_; ++k)
      all += chain_[k].cost;
    return all;
  }

 private:
  struct Chain {
    uint32_t node[kStages];  // 0: the object has no job there
    uint32_t object;
    uint32_t cost;  // ticks: before it runs, what it took last time; written by the thread that runs it
    uint8_t ran;    // a bit for each stage run; the same thread, read once the level is over
  };

  static uint32_t Head(const uint8_t *base, uint32_t lists, uint32_t stage) {
    return Word(base, lists + 12) + uint32_t(kLevel[stage]) * 40;
  }

  Refusal Fill(const uint8_t *base, uint32_t lists) {
    if (base[lists + 20])
      return kOneThread;
    // no other job from the first of these levels to the last
    const uint32_t all = Word(base, lists + 12);
    for (int32_t level = kLevel[0]; level <= kLevel[kStages - 1]; ++level)
      for (uint32_t list = 0; list < 5; ++list) {
        const uint32_t head = all + uint32_t(level) * 40 + list * 8;
        if (Word(base, head + 4) != head && (list || Stage(level) < 0))
          return kOther;
      }
    uint32_t n = 0;
    const uint32_t first = Head(base, lists, 0);
    for (uint32_t node = Word(base, first + 4); node != first; node = Word(base, node + 4)) {
      if (n == kMost)
        return kTooMany;
      if (Word(base, node + 16) != kFunction[0])
        return kFunctionOther;
      chain_[n++] = {{node, 0, 0, 0}, Word(base, node + 12), 0, 0};
    }
    if (n < 2)
      return kFew;
    // The second level's jobs belong to an object's model (+4 its body), the two others' to its body (+160 the object). The
    // lists go in the same order as a rule: each one is looked for from where the one before it was.
    for (uint32_t s = 1; s < kStages; ++s) {
      const uint32_t head = Head(base, lists, s);
      uint32_t at = 0, seen = 0;
      for (uint32_t node = Word(base, head + 4); node != head; node = Word(base, node + 4)) {
        if (++seen > n)
          return kUnknown;
        if (Word(base, node + 16) != kFunction[s])
          return kFunctionOther;
        const uint32_t owner = Word(base, node + 12), body = s == 1 ? Word(base, owner + 4) : owner;
        const uint32_t object = body ? Word(base, body + 160) : 0;
        uint32_t tries = 0;
        while (tries < n && chain_[at].object != object) {
          at = at + 1 == n ? 0 : at + 1;
          ++tries;
        }
        if (tries == n)
          return kUnknown;
        if (chain_[at].node[s])
          return kTwice;
        chain_[at].node[s] = node;
        at = at + 1 == n ? 0 : at + 1;
      }
    }
    count_ = n;
    return kNone;
  }

  // A list the other way round, as a level leaves it.
  static void Turn(uint8_t *base, uint32_t head) {
    uint32_t at = head;
    do {
      const uint32_t before = Word(base, at), after = Word(base, at + 4);
      Store(base, at, after);
      Store(base, at + 4, before);
      at = after;
    } while (at != head);
  }

  // What each object took, for the next frame's order.
  static constexpr uint32_t kKnown = 1024, kWays = 4;
  struct Cost {
    uint32_t object, cost;
  };
  static uint32_t Row(uint32_t object) { return (object >> 4) * 0x9E3779B1u >> 24; }
  void Remember() {
    for (uint32_t k = 0; k < count_; ++k) {
      if (!chain_[k].ran)
        continue;
      Cost *const row = known_[Row(chain_[k].object)], *at = row;
      for (uint32_t w = 0; w < kWays; ++w) {
        if (row[w].object == chain_[k].object) {
          at = row + w;
          break;
        }
        if (row[w].cost < at->cost)
          at = row + w;
      }
      *at = {chain_[k].object, chain_[k].cost};
    }
  }
  uint32_t Known(uint32_t object) const {
    const Cost *const row = known_[Row(object)];
    for (uint32_t w = 0; w < kWays; ++w)
      if (row[w].object == object)
        return row[w].cost;
    return 0;
  }

  Chain chain_[kMost];
  uint16_t order_[kMost];
  uint32_t count_ = 0, not_done_ = 0;
  bool turned_ = false;
  Cost known_[kKnown / kWays][kWays] = {};
  static constexpr uint32_t kLate = 256;
  std::atomic<uint32_t> late_[kLate] = {}, late_count_{0};
  std::atomic<uint32_t> lost_{0};
  static inline thread_local int t_stage = 0;  // of the job this thread runs before its level; 0 none, or at its own
  alignas(64) std::atomic<uint32_t> next_{0};
  alignas(64) std::atomic<bool> active_{false};
  std::atomic<bool> changed_{false};
};

}  // namespace fnxf_object_chain
