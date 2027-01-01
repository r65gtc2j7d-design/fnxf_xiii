// perf/exact-cpu (2026-12-30): app/src/cpu/fnxf_xiii_shared_door.h with real threads: some take a lock and write many words, others go in by
// the door and read them all, and write words of their own that those who hold the lock read. Nobody may see a half-written set.
//   clang++ -O2 -std=c++20 -I app/src sdk/tests/shared_door_test.cpp -o sdt.exe && sdt.exe SECONDS   (-DWRONG: without the readers' wait, must fail)
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "cpu/fnxf_xiii_shared_door.h"

constexpr int kReaders = 4, kWriters = 2, kWords = 64;
static fnxf_xiii::SharedDoor g_door;
alignas(64) static std::atomic<uint32_t> g_lock{0};
// volatile, not atomic: what the lock protects, as the game's memory is written
alignas(64) static volatile uint32_t g_shared[kWords];
alignas(64) static volatile uint32_t g_own[kReaders][kWords];
static std::atomic<bool> g_stop{false};
static std::atomic<uint64_t> g_in{0}, g_out{0}, g_held{0}, g_torn{0}, g_together{0};
static std::atomic<int> g_now{0};

static void Rest(uint32_t n) {
  for (uint32_t i = 0; i < n; ++i) std::atomic_signal_fence(std::memory_order_seq_cst);
}

static void Read(int me) {
  uint64_t in = 0, out = 0, together = 0;
  for (uint32_t turn = 1; !g_stop.load(std::memory_order_relaxed); ++turn) {
    const auto taken = [] { return g_lock.load(std::memory_order_acquire) != 0; };
    if (!g_door.TryEnter(uint32_t(me), taken)) {
      ++out;
      do Rest(50);  // as cpu/fnxf_xiii_contact_queries.cpp tries again
      while (!g_stop.load(std::memory_order_relaxed) && taken());
      continue;
    }
    ++in;
    together += g_now.fetch_add(1, std::memory_order_relaxed) > 0;
    const uint32_t first = g_shared[0];
    for (int i = 1; i < kWords; ++i)
      if (g_shared[i] != first) g_torn.fetch_add(1);
    for (int i = 0; i < kWords; ++i) g_own[me][i] = turn;
    g_now.fetch_sub(1, std::memory_order_relaxed);
    g_door.Leave(uint32_t(me));
    Rest(turn % 300);
  }
  g_in += in, g_out += out, g_together += together;
}

static void Write(int me) {
  uint64_t held = 0;
  for (uint32_t turn = 1; !g_stop.load(std::memory_order_relaxed); ++turn) {
    uint32_t free = 0;
    while (!g_lock.compare_exchange_weak(free, uint32_t(me) + 1, std::memory_order_acq_rel, std::memory_order_acquire)) free = 0;
#ifndef WRONG
    g_door.WaitReaders([](uint32_t n) {
      Rest(50);
      if (n > 1000) std::this_thread::yield();
    });
#endif
    ++held;
    for (int r = 0; r < kReaders; ++r) {
      const uint32_t first = g_own[r][0];
      for (int i = 1; i < kWords; ++i)
        if (g_own[r][i] != first) g_torn.fetch_add(1);
    }
    for (int i = 0; i < kWords; ++i) g_shared[i] = turn * 2 + uint32_t(me);
    g_lock.store(0, std::memory_order_release);
    Rest(turn % 1000);
  }
  g_held += held;
}

int main(int argc, char **argv) {
  std::vector<std::thread> all;
  for (int i = 0; i < kReaders; ++i) all.emplace_back(Read, i);
  for (int i = 0; i < kWriters; ++i) all.emplace_back(Write, i);
  std::this_thread::sleep_for(std::chrono::seconds(argc > 1 ? atoi(argv[1]) : 5));
  g_stop = true;
  for (auto &t : all) t.join();
  printf("%llu times in by the door (%llu beside another reader), %llu times back out, the lock held %llu times; %llu half-written words seen\n",
         (unsigned long long)g_in, (unsigned long long)g_together, (unsigned long long)g_out, (unsigned long long)g_held, (unsigned long long)g_torn);
  return g_torn != 0;
}
