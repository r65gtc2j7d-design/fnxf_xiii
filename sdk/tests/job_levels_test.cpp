// perf/exact-cpu (2026-12-30): app/src/cpu/fnxf_xiii_job_levels.h against the game's own way of sharing its jobs, on the PC, with
// real threads (job_lists.h).
//   clang++ -O2 -std=c++20 -I app/src/cpu sdk/tests/job_levels_test.cpp -lsynchronization -o job_levels_test.exe
//   job_levels_test [frames] [seed]
// A run has some 50 levels, each with jobs for the main thread, for one of the others, for anyone, or none; jobs last from
// nothing to 300 us, and some take out, add or move a job of a later or an earlier level. A single thread runs the same frames
// with the game's loop. Checked at every job: it runs at the level the main thread has set aside, while no job of another
// level does; from the list of one thread, on that thread; from the shared list, on a thread of the level's mask. After every frame:
// the same jobs have run at the same levels, once each, and every list is word for word the same. On the way the threads go
// from our loops to the game's and back, as fnxf_xiii_diag_ab_mask has them do, and at the end they stop when the game tells them.
#include "job_lists.h"

using namespace job_lists;

namespace {

constexpr uint32_t kJobs = 700, kNodes = 0x300000;
int g_bad = 0;
void Check(bool ok, const char *what, uint32_t frame, uint32_t a = 0, uint32_t b = 0) {
  if (!ok && ++g_bad < 20)
    std::printf("  WRONG: %s, frame %u (%X, %X)\n", what, frame, a, b);
}

uint32_t NodeOf(uint32_t k) { return kNodes + k * 64; }
uint32_t Number(uint32_t node) { return (node - kNodes) / 64; }

uint32_t Mix(uint32_t a, uint32_t b, uint32_t c) {
  uint64_t x = (uint64_t(a) << 32 ^ uint64_t(b) << 16 ^ c) * 0x9E3779B97F4A7C15ull;
  x = (x ^ x >> 31) * 0xD6E8FEB86659FD93ull;
  return uint32_t(x >> 32);
}

void Spin(uint32_t us) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
  while (std::chrono::steady_clock::now() < end) {
  }
}

struct Seen {  // of one engine, in one frame
  std::atomic<uint32_t> times[kJobs] = {};
  std::atomic<int> level[kJobs] = {};
};

// `alone`: this many of the levels, out of 8, are the main thread's only; the time a job takes is some of `us`
double Try(uint32_t frames, uint32_t seed, uint32_t alone, uint32_t us, bool changes, bool flips) {
  Game one(false), all(false, true);
  auto seen_one = std::make_unique<Seen>(), seen_all = std::make_unique<Seen>();
  one.first = all.first = 0;
  one.last = all.last = 60;
  std::mt19937 rng(seed);
  std::vector<int> list_of(kJobs);
  uint32_t jobs = 0;
  for (int level = 0; level <= 60; ++level) {
    const uint32_t kind = rng() % 8;
    if (kind == 7)
      continue;  // empty
    uint32_t n = 1 + rng() % 3;
    for (uint32_t i = 0; i < n && rng() % 3 && jobs < kJobs; ++i, ++jobs)
      for (Game *g : {&one, &all})
        g->Add(NodeOf(jobs), level, 0), list_of[jobs] = 0;
    if (kind < alone)
      continue;
    n = rng() % 4 ? 1 + rng() % 40 : 1 + rng() % 4;
    for (uint32_t i = 0; i < n && jobs < kJobs; ++i, ++jobs)
      for (Game *g : {&one, &all})
        g->Add(NodeOf(jobs), level, -1), list_of[jobs] = -1;
    for (int thread = 1; thread < 4; ++thread)
      if (rng() % 24 == 0 && jobs < kJobs) {  // the game was not seen to use these
        for (Game *g : {&one, &all})
          g->Add(NodeOf(jobs), level, thread);
        list_of[jobs++] = thread;
      }
  }
  uint32_t frame = 0;
  std::atomic<int> running{0}, now{-1};
  std::atomic<uint32_t> mask_now{0}, others{0}, changed{0};
  // A job of number k may change the jobs of its own only: k / 8 * 8 + 7 is the one that k, a multiple of 8, plays with. So
  // what the lists become does not hang on which thread is first, but for two put into one list at the same level: those are the same
  // job's, or go to different levels (k % 61).
  auto job = [&](Game &g, uint32_t node, int level) {
    const uint32_t k = Number(node);
    if (&g == &all) {
      running.fetch_add(1);
      Check(now.load() == level, "a job runs outside its level", frame, k, uint32_t(level));
      Check(list_of[k] < 0 ? mask_now.load() >> t_number & 1 : list_of[k] == int(t_number), "a job on the wrong thread", frame, k,
            t_number);
      const uint32_t r = Mix(seed, frame, k + 5000);
      Spin(r % 50 == 0 ? us * 20 : r % 4 == 0 ? us : 0);
      if (r % 997 == 0)
        std::this_thread::sleep_for(std::chrono::microseconds(300));  // its core taken by something else
      others.fetch_add(t_number != 0);
    } else if (list_of[k] >= 0 && changes) {
      // (the single thread takes list 0 and the shared one only: see below)
    }
    Seen &seen = &g == &one ? *seen_one : *seen_all;
    seen.times[k].fetch_add(1);
    seen.level[k] = level;
    if (changes && k % 8 == 0 && k + 7 < jobs) {
      const uint32_t r = Mix(seed, frame, k), other = NodeOf(k + 7), to = k / 8 % 61;
      if (r % 12 == 0 && list_of[k + 7] <= 0) {
        changed.fetch_add(&g == &all);
        const bool in = g.In(other) && g.W(other);
        const int where = int(g.W(other + 24));
        // not one that others may be taking right now: whether it runs would hang on who is first, in the game too
        if (where != level) {
          if (in && (r >> 8) % 3 == 0) {
            g.Remove(other);
          } else {
            const int target = int(to) == level ? int((to + 1) % 61) : int(to);
            g.S(other + 24, uint32_t(target));
            in ? g.Move(other, target, list_of[k + 7]) : g.Add(other, target, list_of[k + 7]);
          }
        }
      }
    }
    if (&g == &all)
      running.fetch_sub(1);
  };
  one.job = all.job = job;
  // (where a job is, for the changes above: the game keeps it in the node, +24)
  for (Game *g : {&one, &all})
    for (int level = 0; level <= 60; ++level)
      for (int list = -1; list < 4; ++list) {
        const uint32_t head = g->HeadOf(uint32_t(level), list);
        for (uint32_t node = g->W(head + 4); node != head; node = g->W(node + 4))
          g->S(node + 24, uint32_t(level));
      }
  all.prepared = [&](Game &, int level, uint32_t mask) {
    Check(running.load() == 0, "a level starts before the last one is over", frame, uint32_t(level));
    mask_now = mask;
    now = level;
  };
  all.Start();
  double spent = 0;
  uint32_t flipped = 0;
  for (; frame < frames; ++frame) {
    if (flips && Mix(seed, frame, 77) % 5 == 0) {
      all.Follow(!all.doors.Ours());
      ++flipped;
    }
    // the reference: one thread, and what is in the others' lists by hand at the same level
    for (int l = one.first; l <= one.last; ++l) {
      if (!one.Prepare(uint32_t(l)))
        continue;
      for (int list : {0, 1, 2, 3, -1})
        while (const uint32_t node = one.Take(uint32_t(l), list))
          one.job(one, node, l);
    }
    const auto t0 = std::chrono::steady_clock::now();
    all.Frame();
    spent += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    now = -1;
    Check(running.load() == 0, "a job still runs after the frame", frame);
    for (uint32_t k = 0; k < jobs; ++k) {
      const uint32_t a = seen_one->times[k].exchange(0), b = seen_all->times[k].exchange(0);
      Check(a == b, "not run as many times", frame, k, a << 16 | b);
      Check(!a || seen_one->level[k] == seen_all->level[k], "not at the same level", frame, k);
      Check(changes || a == 1, "not once", frame, k, a);
    }
    for (uint32_t level = 0; level <= 60; ++level)
      for (int list = -1; list < 4; ++list) {
        const uint32_t head = one.HeadOf(level, list);
        std::vector<uint32_t> x, y;
        uint32_t last = head;
        for (uint32_t n = one.W(head + 4); n != head; n = one.W(n + 4))
          x.push_back(n);
        bool whole = true;
        for (uint32_t n = all.W(head + 4); n != head; last = n, n = all.W(n + 4)) {
          whole = whole && all.W(n) == last;
          y.push_back(n);
        }
        whole = whole && all.W(head) == last;
        if (changes) {  // two jobs may have been added to one list by two threads
          std::sort(x.begin(), x.end());
          std::sort(y.begin(), y.end());
        }
        Check(x == y && whole, "not the same list", frame, level, uint32_t(list));
      }
  }
  if (all.ours && flips)
    all.Follow(seed % 2);
  all.Stop();
  const auto c = all.doors.TakeCounts();
  const double f = double(std::max<uint64_t>(1, c.runs));
  std::printf("  %u jobs, %u frames, %.3f ms each; a frame of ours: %.1f shared levels, %.1f wake-ups, %.1f ahead of time, %.1f late, %.1f too "
              "short; %u jobs by the others, %u changes, %u times to the other loops and back\n",
              jobs, frames, spent / frames, double(c.shared) / f, double(c.wakes) / f, double(c.early) / f, double(c.late) / f,
              double(c.short_ones) / f, others.load(), changed.load(), flipped);
  return spent / frames;
}

}  // namespace

int main(int argc, char **argv) {
  const uint32_t frames = argc > 1 ? uint32_t(std::atoi(argv[1])) : 1000, seed = argc > 2 ? uint32_t(std::atoi(argv[2])) : 1;
  for (uint32_t i = 0; i < 12; ++i)
    Try(frames, seed * 1000 + i, 1 + i % 6, i % 3 == 0 ? 0 : i % 3 == 1 ? 3 : 15, i & 1, i & 2);
  std::printf(g_bad ? "%d WRONG\n" : "all as in the game\n", g_bad);
  return g_bad != 0;
}
