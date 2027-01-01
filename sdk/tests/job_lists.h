// perf/exact-cpu (2026-12-30): the game's job lists and the loops that run them, for the tests on the PC
// (object_chain_test.cpp, job_levels_test.cpp): the lists word for word, the loops written again from the game's code
// (sub_82794E90, sub_82795018, sub_82794C28, sub_82794B68), one main thread and three that help, real ones. Its lists can be run
// by the game's loops or by app/src/cpu/fnxf_xiii_job_levels.h, the objects' jobs one after the other or in the rows of
// app/src/cpu/fnxf_xiii_object_chain.h.
#pragma once

#include "fnxf_xiii_job_levels.h"
#include "fnxf_xiii_object_chain.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace job_lists {

using namespace fnxf_object_chain;

constexpr uint32_t kLists = 0x120000, kCurrent = 0x121000, kLevels = 0x130000, kObjects = 0x200000, kStep = 0x4000;
constexpr uint32_t kMemory = 0x1000000, kMaxObjects = 200, kExtra = 0xE00000;

inline thread_local uint32_t t_number = 0;  // 0 the main thread, 1 to 3 the others

struct Game {
  uint8_t *base;
  Chains chains;
  fnxf_job_levels::Levels doors;
  bool chained, ours;  // the objects in rows; the jobs shared by fnxf_xiii_job_levels.h
  int first = 200, last = 250;
  uint32_t used = 0, refused[kRefusals] = {}, slow = 0;
  std::atomic<int> level{-1};  // the scheduler's word: the shared level, negative when there is none
  std::atomic<uint32_t> busy{0};
  std::mutex m;
  std::condition_variable cv;
  uint32_t signals = 0;  // the threads' events, a bit each
  std::function<void(Game &, uint32_t node, int level)> job;
  std::function<void(Game &, int level, uint32_t mask)> prepared;  // main thread, a level's lists set aside
  std::vector<std::thread> workers;

  explicit Game(bool c, bool o = false) : base(static_cast<uint8_t *>(std::calloc(1, kMemory))), chained(c), ours(o) {
    Store(base, kLists + 12, kLevels);
    Store(base, kLists + 16, kCurrent);
    for (uint32_t l = 0; l < 5; ++l)
      Empty(kCurrent + l * 8);
    for (uint32_t at = 0; at < 500; ++at)
      for (uint32_t l = 0; l < 5; ++l)
        Empty(kLevels + at * 40 + l * 8);
  }
  ~Game() { std::free(base); }
  uint32_t W(uint32_t ea) const { return Word(base, ea); }
  void S(uint32_t ea, uint32_t v) { Store(base, ea, v); }
  void Empty(uint32_t head) {
    S(head, head);
    S(head + 4, head);
  }
  uint32_t HeadOf(uint32_t level, int32_t list) const { return kLevels + level * 40 + uint32_t(list + 1) * 8; }

  // sub_821F3260, sub_821F02A0, sub_82734498
  void Link(uint32_t node, uint32_t head) {
    S(W(head + 4), node);
    S(node + 4, W(head + 4));
    S(node, head);
    S(head + 4, node);
  }
  void Unlink(uint32_t node) {
    S(W(node) + 4, W(node + 4));
    S(W(node + 4), W(node));
  }
  void Add(uint32_t node, int to, int32_t list = -1) {
    chains.Adding(node, to);
    ListLock lock(base, kLists);
    Link(node, HeadOf(uint32_t(to), list));
  }
  void Remove(uint32_t node) {
    chains.Removing();
    ListLock lock(base, kLists);
    Unlink(node);
    S(node, node);
    S(node + 4, node);
  }
  void Move(uint32_t node, int to, int32_t list = -1) {
    chains.Adding(node, to);
    ListLock lock(base, kLists);
    Unlink(node);
    Link(node, HeadOf(uint32_t(to), list));
  }

  // sub_82794C28 (its lock-free splice is taken under the lock here: part 3 adds jobs from another thread)
  uint32_t PrepareGame(uint32_t level) {
    ListLock lock(base, kLists);
    uint32_t own = 0, shared = 0, bits = 0;
    for (uint32_t l = 1; l < 5; ++l)
      if (const uint32_t h = HeadOf(level, int32_t(l) - 1); W(h + 4) != h)
        own |= 1u << (l - 1), ++bits;
    const uint32_t head = HeadOf(level, -1);
    for (uint32_t n = W(head + 4); n != head && shared < 4; n = W(n + 4))
      ++shared;
    const uint32_t mask = (((1u << (bits + shared)) - 1) | own) & 15;
    if (!mask)
      return 0;
    for (uint32_t l = 0; l < 5; ++l) {
      const uint32_t from = HeadOf(level, int32_t(l) - 1), to = kCurrent + l * 8;
      if (W(from + 4) == from) {
        Empty(to);
        continue;
      }
      S(to, W(from));
      S(to + 4, W(from + 4));
      S(W(from + 4), to);
      S(W(from) + 4, to);
      Empty(from);
    }
    return mask;
  }
  uint32_t Prepare(uint32_t level) {  // the hook of cpu/fnxf_xiii_object_chain.cpp
    if (chained) {
      if (!chains.Active()) {
        if (int(level) == kLevel[0] && last >= kLevel[kStages - 1]) {
          Refusal why;
          if (const uint32_t n = chains.Build(base, kLists, &why)) {
            ++used;
            return (1u << std::min(n, 4u)) - 1;
          }
          ++refused[why];
        }
      } else if (int(level) > kLevel[0]) {
        if (chains.Done(base, kLists, int(level)))
          return 0;
        slow += Stage(int(level)) > 0;
      }
    }
    return PrepareGame(level);
  }

  uint32_t TakeGame(uint32_t level, int32_t list) {  // sub_82794B68
    ListLock lock(base, kLists);
    const uint32_t head = kCurrent + uint32_t(list + 1) * 8, node = W(head + 4);
    if (node == head)
      return 0;
    Unlink(node);
    Link(node, HeadOf(level, list));
    return node;
  }
  uint32_t Take(uint32_t level, int32_t list) {  // the hook of cpu/fnxf_xiii_job_diag.cpp
    if (chained && list < 0 && int(level) == kLevel[0] && chains.Active()) {
      chains.Run(base, [&](uint32_t node, uint32_t stage) { job(*this, node, kLevel[stage]); },
                 [] { return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()); });
      return 0;
    }
    uint32_t node = TakeGame(level, list);
    while (node && chained && chains.Active() && chains.Skip(int(level), node))
      node = TakeGame(level, list);
    return node;
  }

  // What fnxf_xiii_job_levels.h asks of the game, for one thread.
  struct Side {
    Game &g;
    uint32_t thread;
    bool Nothing(int32_t at) const {
      const uint32_t head = g.HeadOf(uint32_t(at), -1);
      for (uint32_t k = 0; k < 5; ++k)
        if (g.W(head + k * 8 + 4) != head + k * 8)
          return false;
      return !g.chains.Active();
    }
    uint32_t Prepare(int32_t at) {
      const uint32_t mask = g.Prepare(uint32_t(at));
      if (mask && g.prepared)
        g.prepared(g, at, mask);
      return mask;
    }
    void Shared(int32_t at) { g.level = at; }
    bool Reserved(uint32_t mask) const {
      for (uint32_t i = 1; i < 4; ++i)
        if (const uint32_t head = kCurrent + (i + 1) * 8; (mask >> i & 1) && g.W(head + 4) != head)
          return true;
      return false;
    }
    bool RunOne(int32_t at, int32_t list) {
      const uint32_t node = g.Take(uint32_t(at), list);
      if (node)
        g.job(g, node, at);
      return node != 0;
    }
    void Wait() { std::this_thread::yield(); }
    void WaitEvent(int32_t ms) {
      std::unique_lock lock(g.m);
      if (ms < 0)
        g.cv.wait(lock, [&] { return g.signals >> thread & 1; });
      g.signals &= ~(1u << thread);
    }
    void SetEvent(uint32_t other) {
      {
        std::lock_guard lock(g.m);
        g.signals |= 1u << other;
      }
      g.cv.notify_all();
    }
    int32_t Woken() { return g.level; }
    void Done() { g.busy.fetch_and(~(1u << thread)); }
  };

  void Frame() {  // sub_82794E90
    Side main{*this, 0};
    if (ours && doors.Ours()) {
      doors.Run(main, first, last);
    } else {
      for (int l = first; l <= last; ++l) {
        const uint32_t mask = main.Prepare(l);
        if (!mask)
          continue;
        if (mask != 1 && !workers.empty()) {
          level = l;
          busy.fetch_or(mask & ~1u);
          for (uint32_t i = 1; i < 4; ++i)
            if (mask >> i & 1)
              main.SetEvent(i);
        }
        for (int32_t list = 0;; list = -1) {
          while (main.RunOne(l, list)) {
          }
          if (list == -1)
            break;
        }
        while (busy.load())
          main.Wait();
      }
    }
    level = -1;
    chains.End();
  }
  void Worker(uint32_t i) {  // sub_82795018
    t_number = i;
    Side side{*this, i};
    if (ours) {
      doors.Helper(side, i);
      return;
    }
    for (;;) {
      side.WaitEvent(-1);
      const int32_t l = side.Woken();
      if (l < 0)
        return;
      for (int32_t list = int32_t(i);; list = -1) {
        while (side.RunOne(l, list)) {
        }
        if (list == -1)
          break;
      }
      side.Done();
    }
  }
  void Start() {
    for (uint32_t i = 1; i < 4; ++i)
      workers.emplace_back([this, i] { Worker(i); });
  }
  // Main thread, between two frames: the game's loops for all, or those of fnxf_xiii_job_levels.h.
  void Follow(bool o) {
    Side main{*this, 0};
    doors.Follow(main, o);
  }
  void Stop() {  // sub_82794978
    Side main{*this, 0};
    if (ours)
      doors.Follow(main, false);
    for (uint32_t i = 1; i < 4; ++i)
      main.SetEvent(i);
    for (auto &w : workers)
      w.join();
    workers.clear();
  }

  uint32_t Actor(uint32_t k) const { return kObjects + k * kStep; }
  uint32_t Body(uint32_t k) const { return Actor(k) + 0x800; }
  uint32_t Model(uint32_t k) const { return Actor(k) + 0x1000; }
  uint32_t NodeOf(uint32_t k, uint32_t s) const {
    return s == 0 ? Actor(k) + 112 : s == 1 ? Model(k) + 1800 : s == 2 ? Body(k) + 944 : Body(k) + 984;
  }
  // which: 1 the jobs of all four levels, else the first two (an object attached to another)
  void Object(uint32_t k, bool all) {
    S(Actor(k) + 12, Body(k));
    S(Body(k) + 160, Actor(k));
    S(Body(k) + 200, Model(k));
    S(Model(k) + 4, Body(k));
    const uint32_t owner[4] = {Actor(k), Model(k), Body(k), Body(k)};
    for (uint32_t s = 0; s < 4; ++s) {
      const uint32_t node = NodeOf(k, s);
      S(node, node);
      S(node + 4, node);
      S(node + 12, owner[s]);
      S(node + 16, kFunction[s]);
      if (s < 2 || all)
        Link(node, HeadOf(uint32_t(kLevel[s]), -1));
    }
  }
  bool In(uint32_t node) const { return W(node) != node; }
};


}  // namespace job_lists
