// perf/exact-cpu (2026-12-31): app/src/cpu/fnxf_xiii_job_take.h on the PC: levels of jobs of unequal length, taken by four threads. Every job
// runs once and ends in its level's list, both lists stay whole both ways, and the longest jobs of a level go first.
//   clang++ -std=c++20 -O2 -I app/src/cpu sdk/tests/job_take_test.cpp
#include "fnxf_xiii_job_take.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
#ifdef _MSC_VER
#endif
static uint8_t *base;
static uint32_t rd(uint32_t a) { return __builtin_bswap32(*(uint32_t *)(base + a)); }
static void wr(uint32_t a, uint32_t v) { *(uint32_t *)(base + a) = __builtin_bswap32(v); }
static uint64_t now() { return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()); }
int main() {
  const uint32_t Q = 0x200000, IN = 0x201000, OUT = 0x202000, N0 = 0x300000;
  base = (uint8_t *)calloc(1, 0x400000);
  uint64_t jobs = 0, bad = 0, span[2] = {};
  std::srand(5);
  for (int longest = 0; longest < 2; ++longest)
    for (int frame = 0; frame < 400; ++frame) {
      for (uint32_t level = 0; level < 5; ++level) {
        const uint32_t count = level * 13 % 40 + 1;
        wr(Q + 4, 0); wr(Q + 16, IN); wr(Q + 12, OUT);
        const uint32_t to = OUT + ((level * 5) << 3);
        wr(IN, IN); wr(IN + 4, IN); wr(to, to); wr(to + 4, to);
        for (uint32_t i = 0; i < count; ++i) {  // appended as the game does
          const uint32_t n = N0 + (level * 64 + i) * 48, last = rd(IN + 4);
          wr(last, n); wr(n + 4, last); wr(n, IN); wr(IN + 4, n); wr(n + 40, 0);
        }
        std::atomic<int> go{0};
        std::vector<std::thread> ts;
        const uint64_t t0 = now();
        for (int k = 0; k < 4; ++k)
          ts.emplace_back([&] {
            ++go; while (go < 4) {}
            while (uint32_t n = fnxf_job_take::TakeJob(base, Q, level, 0xFFFFFFFFu, longest != 0)) {
              const uint64_t s = now();
              const uint32_t i = (n - N0) / 48 % 64;
              const uint64_t ns = i == 0 ? 60000 : 2000;  // the first appended is the last taken by the game: the long one
              while (now() - s < ns) {}
              wr(n + 40, rd(n + 40) + 1);
              fnxf_job_take::NoteTime(n, now() - s);
            }
          });
        for (auto &x : ts) x.join();
        span[longest] += now() - t0;
        uint32_t seen = 0, back = 0;
        for (uint32_t n = rd(to); n != to && seen < 100; n = rd(n)) { ++seen; bad += rd(n + 40) != 1 || rd(rd(n) + 4) != n; }
        for (uint32_t n = rd(to + 4); n != to && back < 100; n = rd(n + 4)) ++back;
        bad += seen != count || back != count || rd(IN) != IN || rd(IN + 4) != IN || rd(Q + 4) != 0;
        jobs += count;
      }
    }
  std::printf("%llu jobs, %llu wrong, %llu taken before their turn; as the game %.1f us a level, longest first %.1f\n",
              (unsigned long long)jobs, (unsigned long long)bad, (unsigned long long)fnxf_job_take::g_long_moved.load(),
              span[0] / 2000.0 / 1000, span[1] / 2000.0 / 1000);
  return bad != 0;
}
