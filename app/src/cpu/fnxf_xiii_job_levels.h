// perf/exact-cpu (2026-12-30, fnxf_xiii_native_job_levels): the logic of cpu/fnxf_xiii_job_levels.cpp, apart from the console so that
// sdk/tests/job_levels_test.cpp can run it on the PC with real threads. Nothing here reads or writes the game's memory: the
// `Game` it is given does.
//
// The game's update is a list of levels (some 520, 96 of them with jobs in a fight, 20 with jobs any thread may take). At each
// the main thread sets the level's lists aside, takes the jobs reserved to it, then shared ones, and no job of the next level
// starts before the last one of this level is over. The three threads that help sleep between two shared levels. In the game:
//   - the main thread wakes each of them with an event of its own (three system calls), at every shared level;
//   - it then waits until each one it has woken has looked at the lists, also those that come when there is nothing left.
// Here a shared level is a door: open while there are jobs to take, shut by the main thread once it finds the lists empty. A
// thread that helps comes in through the door, takes jobs until there are none, goes out. The main thread waits for those
// inside, not for those still on their way: they find the door shut and take nothing. One system call wakes them all, and none
// is needed when they have not gone to sleep: they look for the next door for a few tens of microseconds first.
// The same as in the game: which jobs run, at which level, from which list and in which order they are taken; which threads may
// take them (the level's mask, the lists of one thread only); and nothing of a level starts before all of the level before it
// is over.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

#if defined(__SWITCH__)
#include <switch.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <chrono>
#endif

namespace fnxf_job_levels {

#if defined(__SWITCH__)
inline uint64_t Ticks() { return armGetSystemTick(); }
inline constexpr uint64_t kTicksPerMs = 19'200;
inline void Pause() { asm volatile("yield"); }
inline void GiveWay() { svcSleepThread(0); }  // to a thread of the same priority that waits for this core, if any
// Asleep until WakeAll, or not at all when the word is no longer `value`: the kernel compares and goes to sleep in one step.
inline void Nap(std::atomic<uint32_t> *word, uint32_t value) {
  svcWaitForAddress(word, ArbitrationType_WaitIfEqual, value, -1);
}
inline void WakeAll(std::atomic<uint32_t> *word) { svcSignalToAddress(word, SignalType_Signal, 0, -1); }
// The main thread's core, lent to a thread that helps while the main thread waits: it must have it back at once.
inline bool OnBorrowedCore() { return svcGetCurrentProcessorNumber() == 0; }
#elif defined(_WIN32)
inline uint64_t Ticks() {
  return uint64_t(std::chrono::steady_clock::now().time_since_epoch() / std::chrono::nanoseconds(1));
}
inline constexpr uint64_t kTicksPerMs = 1'000'000;
inline void Pause() { YieldProcessor(); }
inline void GiveWay() { SwitchToThread(); }
inline void Nap(std::atomic<uint32_t> *word, uint32_t value) { WaitOnAddress(word, &value, sizeof(value), INFINITE); }
inline void WakeAll(std::atomic<uint32_t> *word) { WakeByAddressAll(word); }
inline bool OnBorrowedCore() { return false; }
#endif

inline constexpr uint64_t FromUs(uint64_t us) { return us * kTicksPerMs / 1000; }

class Levels {
 public:
  static constexpr uint32_t kThreads = 4;    // the main one, number 0, and three that help
  static constexpr uint64_t kWorthUs = 12;   // shared jobs shorter than this, all together, are not worth waking anyone for
  static constexpr uint64_t kSoonUs = 150;   // how long a thread told that a door is about to open waits for it awake

  struct Counts {
    uint64_t runs, shared, wakes, early, late, short_ones, waited, helped;
  };

  // How long a thread that helps stays awake after a level.
  void SetStay(uint32_t us) { stay_ = FromUs(us); }

  // Main thread: the game's loop over its levels, first to last (sub_82794E90). Of `game`:
  //   Nothing(level)     no job in the level's lists: nothing to prepare
  //   Prepare(level)     sets its lists aside; which threads are needed, a bit each, 0 none (sub_82794C28)
  //   Shared(level)      others than the main thread are
  //   Reserved(mask)     a job is still in the list of one of those threads
  //   RunOne(level, l)   takes a job from list l (a thread's number, -1 the shared one) and runs it; false: there is none
  //   Wait()             a turn of the game's wait for the others (Sleep(0))
  template <typename Game>
  void Run(Game &game, int32_t first, int32_t last) {
    ++counts_.runs;
    starts_ = 0;
    told_ = -1;
    for (int32_t level = first; level <= last; ++level) {
      if (game.Nothing(level))
        continue;
      const uint32_t mask = game.Prepare(level);
      if (!mask)
        continue;
      const uint64_t start = Ticks();
      if (mask == 1) {
        Starts(level, start);
        RunAll(game, level, 0);
        continue;
      }
      ++counts_.shared;
      game.Shared(level);
      const bool reserved = game.Reserved(mask);
      Level *const known = Known(level);
      // (0: never seen)
      bool woken = reserved || !known || !known->ticks || known->ticks >= FromUs(kWorthUs);
      Foresee(start);
      Open(level, mask, woken);
      while (game.RunOne(level, 0)) {
      }
      const uint64_t from = Ticks();
      while (game.RunOne(level, -1)) {
        if (!woken && Ticks() - from >= FromUs(kWorthUs)) {  // longer than last time
          woken = true;
          ++counts_.late;
          Call();
        }
      }
      const uint64_t done = Ticks();
      while (reserved && game.Reserved(mask))
        game.Wait();
      Shut(game);
      const uint64_t helped = helped_.exchange(0, std::memory_order_relaxed);
      if (known)
        known->ticks = uint32_t(std::clamp<uint64_t>(done - from + helped, 1, 0xFFFFFFFFu));
      counts_.short_ones += !woken;
      counts_.helped += helped;
      counts_.waited += Ticks() - done;
    }
  }

  // A thread that helps, `thread` 1 to 3: its whole life (sub_82795018). Of `game`, beside RunOne:
  //   WaitEvent(ms)      the game's wait for this thread's event, -1 for ever
  //   Woken()            the level the game has woken it for, negative when the thread is to end
  //   Done()             tells the game that it is through with it
  template <typename Game>
  void Helper(Game &game, uint32_t thread) {
    for (bool ours = ours_.load(std::memory_order_seq_cst);;) {
      follows_[thread].store(ours ? kOurs : kGames, std::memory_order_seq_cst);
      if (ours_.load(std::memory_order_seq_cst) != ours) {
        ours = !ours;
        continue;
      }
      if (ours) {
        Help(game, thread);
        game.WaitEvent(0);  // an event set to bring it here that it did not wait for
        ours = false;
        continue;
      }
      game.WaitEvent(-1);
      if (ours_.load(std::memory_order_seq_cst)) {
        ours = true;
        continue;
      }
      const int32_t level = game.Woken();
      if (level < 0)
        break;
      RunAll(game, level, int32_t(thread));
      game.Done();
    }
    follows_[thread].store(kNobody, std::memory_order_seq_cst);
  }

  bool Ours() const { return ours_.load(std::memory_order_relaxed); }

  // Main thread, between two runs: the others are to follow Run (the way things are at first), or the game's own loops and
  // events. Back once they do. Of `game`: SetEvent(thread), Wait().
  template <typename Game>
  void Follow(Game &game, bool ours) {
    if (ours == Ours())
      return;
    if (ours) {
      dismissed_.store(false, std::memory_order_seq_cst);
      ours_.store(true, std::memory_order_seq_cst);
      for (uint32_t i = 1; i < kThreads; ++i)
        if (follows_[i].load(std::memory_order_seq_cst) == kGames)
          game.SetEvent(i);
    } else {
      ours_.store(false, std::memory_order_seq_cst);
      dismissed_.store(true, std::memory_order_seq_cst);
      news_.exchange(told_all_ += kNews, std::memory_order_seq_cst);
      WakeAll(&news_);
    }
    for (uint32_t i = 1; i < kThreads; ++i)
      for (uint32_t f; (f = follows_[i].load(std::memory_order_seq_cst)) != kNobody && f != (ours ? kOurs : kGames);)
        game.Wait();
  }

  Counts TakeCounts() {
    const Counts c = counts_;
    counts_ = {};
    return c;
  }

 private:
  // state_: how many are inside, which threads may come in, whether the door is open or about to
  static constexpr uint32_t kInside = 0xFF, kAsked = 8, kOpen = 1u << 16, kSoon = 1u << 17;

  enum : uint32_t { kNobody, kGames, kOurs };  // follows_: which loops a thread that helps is in

  template <typename Game>
  static void RunAll(Game &game, int32_t level, int32_t thread) {
    while (game.RunOne(level, thread)) {
    }
    while (game.RunOne(level, -1)) {
    }
  }

  // Until it is dismissed.
  template <typename Game>
  void Help(Game &game, uint32_t thread) {
    uint32_t seen = (news_.load(std::memory_order_acquire) & ~kAsleep) - kNews;  // the door may be open already
    while (!dismissed_.load(std::memory_order_acquire)) {
      seen = Next(seen);
      if (!Enter(thread))
        continue;
      const uint64_t from = Ticks();
      RunAll(game, level_.load(std::memory_order_relaxed), int32_t(thread));
      helped_.fetch_add(Ticks() - from, std::memory_order_relaxed);
      state_.fetch_sub(1, std::memory_order_acq_rel);
    }
  }

  struct Level {
    uint32_t ticks;  // its shared jobs, all threads together, last time
    bool early;      // a main thread's level: the others are to be woken as it starts, a shared one comes soon after
  };
  static constexpr int32_t kLevels = 1024;
  Level *Known(int32_t level) { return uint32_t(level) < uint32_t(kLevels) ? &known_[level] : nullptr; }

  // news_: a number that goes up with each door and each piece of news, and whether one of the others may be asleep. The kernel puts
  // a thread to sleep only while the word is the last number it has seen with that bit set, and the bit goes away in one step
  // followed by a call to all: so nobody is asleep without it for longer than that call takes.
  static constexpr uint32_t kAsleep = 1, kNews = 2;
  void Tell(bool call) {
    told_all_ += kNews;
    if (!call)
      news_.fetch_add(kNews, std::memory_order_seq_cst);
    else if (news_.exchange(told_all_, std::memory_order_seq_cst) & kAsleep)
      Wake();
  }
  void Call() {  // after Tell(false)
    if (news_.fetch_and(~kAsleep, std::memory_order_seq_cst) & kAsleep)
      Wake();
  }
  void Wake() {
    ++counts_.wakes;
    WakeAll(&news_);
  }

  void Open(int32_t level, uint32_t mask, bool call) {
    level_.store(level, std::memory_order_relaxed);
    state_.store(kOpen | (mask & 0xE) << kAsked, std::memory_order_seq_cst);  // (shut and nobody inside until now)
    Tell(call);
  }

  template <typename Game>
  void Shut(Game &game) {
    if (!(state_.fetch_and(~kOpen, std::memory_order_acq_rel) & kInside))
      return;
    const uint64_t from = Ticks();
    while (state_.load(std::memory_order_acquire) & kInside) {
      if (Ticks() - from < FromUs(3))
        Pause();
      else
        game.Wait();
    }
  }

  bool Enter(uint32_t thread) {
    uint32_t s = state_.load(std::memory_order_acquire);
    while ((s & kOpen) && (s >> kAsked >> thread & 1))
      if (state_.compare_exchange_weak(s, s + 1, std::memory_order_acq_rel, std::memory_order_acquire))
        return true;
    return false;
  }

  // The next number. (Left out of the profile a build is made from: its turns are idle time, not work.)
#if defined(__GNUC__)
  __attribute__((no_profile_instrument_function))
#endif
  uint32_t Next(uint32_t seen) {
    for (;;) {
      const uint64_t stay = state_.load(std::memory_order_relaxed) & kSoon ? FromUs(kSoonUs) : stay_;
      const uint64_t from = Ticks();
      for (uint32_t turns = 1;; ++turns) {
        for (uint32_t k = 0; k < 24; ++k) {
          if (const uint32_t n = news_.load(std::memory_order_acquire) & ~kAsleep; n != seen)
            return n;
          Pause();
        }
        if (Ticks() - from >= stay || (turns == 1 && OnBorrowedCore()))
          break;
        if (turns % 16 == 0)
          GiveWay();
      }
      if (const uint32_t n = news_.fetch_or(kAsleep, std::memory_order_seq_cst) & ~kAsleep; n != seen)
        return n;
      Nap(&news_, seen | kAsleep);
    }
  }

  // A level of the main thread alone starts.
  void Starts(int32_t level, uint64_t now) {
    Level *const known = Known(level);
    if (known && known->early) {
      told_ = level;
      told_at_ = now;
      ++counts_.early;
      state_.store(kSoon, std::memory_order_seq_cst);  // (shut and nobody inside)
      Tell(true);
    }
    start_[starts_++ % kStarts] = {now, level};
  }

  // A shared level starts: when the others have gone to sleep, the level of the main thread that starts 25 to 120 us before it
  // is where to wake them next time. When they were woken there and it was too early or too late, no more.
  void Foresee(uint64_t now) {
    if (told_ >= 0) {
      const uint64_t since = now - told_at_;
      if (since < FromUs(8) || since > FromUs(kSoonUs + 20))
        known_[told_].early = false;
      told_ = -1;
    } else if (news_.load(std::memory_order_relaxed) & kAsleep) {
      for (uint32_t k = 1; k <= std::min(starts_, kStarts); ++k) {
        const Start &s = start_[(starts_ - k) % kStarts];
        if (now - s.at < FromUs(25))
          continue;
        if (now - s.at <= FromUs(120) && Known(s.level))
          known_[s.level].early = true;
        break;
      }
    }
    starts_ = 0;
  }

  // the main thread's own
  static constexpr uint32_t kStarts = 8;
  struct Start {
    uint64_t at;
    int32_t level;
  } start_[kStarts] = {};
  uint32_t starts_ = 0, told_all_ = 0;
  int32_t told_ = -1;
  uint64_t told_at_ = 0;
  Counts counts_ = {};
  Level known_[kLevels] = {};
  uint64_t stay_ = FromUs(40);  // set before any thread helps

  alignas(64) std::atomic<uint32_t> news_{0};
  std::atomic<int32_t> level_{-1};
  std::atomic<bool> dismissed_{false}, ours_{true};
  std::atomic<uint32_t> follows_[kThreads] = {};
  alignas(64) std::atomic<uint32_t> state_{0};
  std::atomic<uint64_t> helped_{0};
};

}  // namespace fnxf_job_levels
