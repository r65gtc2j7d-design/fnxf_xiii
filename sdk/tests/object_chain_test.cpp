// perf/exact-cpu (2026-12-30): app/src/cpu/fnxf_xiii_object_chain.h against the game's own way of running its job lists, on the
// PC, with real threads (job_lists.h).
//   clang++ -O2 -std=c++20 -I app/src/cpu sdk/tests/object_chain_test.cpp -lsynchronization -o object_chain_test.exe
//   object_chain_test [frames] [seed]
// Three parts. 1: nothing added or taken out: every job once a frame, an object's in the order of their levels, and at the end
// of each frame every list word for word as the game leaves it. 2: jobs that take out, move and add jobs of their own object on
// the way: each object runs the same jobs at the same levels as the game's way with the same changes. 3: another thread adds
// and takes out jobs at any time: a job that stays in its list runs once in every frame, none runs twice.
// Each part twice: with the game's loops, and with those of app/src/cpu/fnxf_xiii_job_levels.h (job_levels_test.cpp has the rest).
#include "job_lists.h"

using namespace job_lists;

namespace {

struct Ran {
  uint32_t node;
  int level;
  bool operator<(const Ran &o) const { return level != o.level ? level < o.level : node < o.node; }
  bool operator==(const Ran &o) const { return node == o.node && level == o.level; }
};

uint32_t Mix(uint32_t a, uint32_t b, uint32_t c) {
  uint64_t x = (uint64_t(a) << 32 ^ uint64_t(b) << 16 ^ c) * 0x9E3779B97F4A7C15ull;
  x = (x ^ x >> 31) * 0xD6E8FEB86659FD93ull;
  return uint32_t(x >> 32);
}

int g_bad = 0;
void Check(bool ok, const char *what, uint32_t frame, uint32_t a = 0, uint32_t b = 0) {
  if (!ok && ++g_bad < 20)
    std::printf("  WRONG: %s, frame %u (%X, %X)\n", what, frame, a, b);
}

void Spin(uint32_t us) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
  while (std::chrono::steady_clock::now() < end) {
  }
}

struct Logs {  // what each object ran, in order
  std::vector<Ran> of[kMaxObjects];
  std::mutex m[kMaxObjects];
  void Put(uint32_t node, int level) {
    const uint32_t k = node >= kExtra ? (node - kExtra) / 64 % kMaxObjects : (node - kObjects) / kStep;
    std::lock_guard g(m[k]);
    of[k].push_back({node, level});
  }
  void Clear() {
    for (auto &v : of)
      v.clear();
  }
};

bool SameLists(const Game &a, const Game &b, bool order) {
  for (uint32_t level = 0; level < 500; ++level) {
    const uint32_t head = a.HeadOf(level, -1);
    std::vector<uint32_t> x, y;
    for (uint32_t n = a.W(head + 4), last = head; n != head; last = n, n = a.W(n + 4)) {
      x.push_back(n);
      if (a.W(n) != last)
        return false;
    }
    for (uint32_t n = b.W(head + 4), last = head; n != head; last = n, n = b.W(n + 4)) {
      y.push_back(n);
      if (b.W(n) != last)
        return false;
    }
    if (a.W(head) != (x.empty() ? head : x.back()) || b.W(head) != (y.empty() ? head : y.back()))
      return false;
    if (!order) {
      std::sort(x.begin(), x.end());
      std::sort(y.begin(), y.end());
    }
    if (x != y)
      return false;
  }
  return true;
}

// Parts 1 and 2: the game's way (one thread runs all) and the objects' rows (four threads), the same changes.
void Compare(uint32_t frames, uint32_t seed, bool changes, bool ours) {
  Game game(false), rows(true, ours);
  Logs seen[2];
  std::mt19937 rng(seed);
  const uint32_t n = 2 + rng() % 120;
  for (uint32_t k = 0; k < n; ++k) {
    const bool all = k % 11 != 5;
    game.Object(k, all);
    rows.Object(k, all);
  }
  uint32_t frame = 0;
  std::atomic<uint32_t> changed{0};
  auto job = [&](Game &g, uint32_t node, int level) {
    seen[&g == &rows].Put(node, level);
    if (&g == &rows)
      Spin(node >= kExtra ? 1 : ((node - kObjects) / kStep) % 40 == 7 ? 60 : 1);
    if (!changes || node >= kExtra)
      return;
    const uint32_t k = (node - kObjects) / kStep;
    int s = 0;
    for (uint32_t t = 0; t < 4; ++t)
      if (g.NodeOf(k, t) == node)
        s = int(t);
    const uint32_t r = Mix(seed, frame, k * 8 + uint32_t(s));
    if (r % 400)
      return;
    changed.fetch_add(&g == &rows);
    const uint32_t extra = kExtra + (k + kMaxObjects * uint32_t(s)) * 64;
    switch ((r / 400) % 5) {
      case 0:  // a later job of this object taken out
        if (s < 3 && g.In(g.NodeOf(k, uint32_t(s) + 1)))
          g.Remove(g.NodeOf(k, uint32_t(s) + 1));
        break;
      case 1:  // or put back
        if (s < 3 && !g.In(g.NodeOf(k, uint32_t(s) + 1)))
          g.Add(g.NodeOf(k, uint32_t(s) + 1), kLevel[s + 1]);
        break;
      case 2:  // or moved to a level between or after
        if (s < 3 && g.In(g.NodeOf(k, 3)))
          g.Move(g.NodeOf(k, 3), (r / 2000) % 2 ? 242 : 247);
        break;
      case 3:  // a new job, at any level
        if (!g.W(extra)) {
          g.S(extra + 12, g.Body(k));
          g.S(extra + 16, kFunction[(r / 2000) % 4]);
          g.Add(extra, g.first + int((r / 8000) % 51));
        }
        break;
      default:  // or this very one
        g.Remove(node);
        break;
    }
  };
  game.job = rows.job = job;
  rows.Start();
  uint32_t mixed = 0;
  for (; frame < frames; ++frame) {
    if (changes && frame % 8 == 7)  // between two frames all goes back to normal
      for (Game *g : {&game, &rows})
        for (uint32_t k = 0; k < n; ++k) {
          for (uint32_t s = 0; s < 4; ++s) {
            const uint32_t extra = kExtra + (k + kMaxObjects * s) * 64, node = g->NodeOf(k, s);
            if (g->W(extra)) {
              if (g->In(extra))
                g->Remove(extra);
              g->S(extra, 0);
            }
            if (g->In(node))
              g->Remove(node);
            if (s < 2 || k % 11 != 5)
              g->Add(node, kLevel[s]);
          }
        }
    const uint32_t before = changed;
    game.Frame();
    rows.Frame();
    for (uint32_t k = 0; k < kMaxObjects; ++k) {
      auto &a = seen[0].of[k], &b = seen[1].of[k];
      // (a job added to level 220 is another object's to the rows: its own, not k's)
      int last = 0;
      for (const Ran &r : b)
        if (r.node < kExtra || r.level != kLevel[0]) {
          Check(r.level >= last, "an object's jobs out of order", frame, r.node, uint32_t(last << 16 | r.level));
          last = r.level;
        }
      std::sort(a.begin(), a.end());
      std::sort(b.begin(), b.end());
      Check(a == b, "not the same jobs", frame, k, uint32_t(a.size() << 16 | b.size()));
    }
    Check(SameLists(game, rows, !changes), "not the same lists", frame);
    seen[0].Clear();
    seen[1].Clear();
    mixed += changed != before;
  }
  rows.Stop();
  std::printf("%s, %s loops: %u objects, %u frames, %u in rows, %u levels the game's way after a change, %u frames with changes; refused:"
              " %u other jobs, %u functions, %u few, %u not found, %u twice\n",
              changes ? "changes" : "no change", ours ? "our" : "the game's", n, frames, rows.used, rows.slow, mixed, rows.refused[kOther],
              rows.refused[kFunctionOther], rows.refused[kFew], rows.refused[kUnknown], rows.refused[kTwice]);
}

void Asynchronous(uint32_t frames, uint32_t seed, bool ours) {
  Game rows(true, ours);
  std::mt19937 rng(seed);
  const uint32_t n = 40 + rng() % 40, moving = 12;  // the last ones come and go
  for (uint32_t k = 0; k < n; ++k)
    rows.Object(k, true);
  std::vector<std::atomic<uint32_t>> ran(n * 4);
  rows.job = [&](Game &g, uint32_t node, int) {
    const uint32_t k = (node - kObjects) / kStep;
    for (uint32_t s = 0; s < 4; ++s)
      if (g.NodeOf(k, s) == node)
        ran[k * 4 + s].fetch_add(1);
    Spin(k == 3 ? 40 : 1);
  };
  rows.Start();
  std::atomic<bool> stop{false};
  uint32_t moves = 0;
  std::thread other([&] {
    std::mt19937 r(seed + 1);
    while (!stop) {
      const uint32_t k = n - 1 - r() % moving;
      const bool in = rows.In(rows.NodeOf(k, 0));
      for (uint32_t i = 0; i < 4; ++i, ++moves) {  // a whole object, its last job first in and its first job first out
        const uint32_t node = rows.NodeOf(k, in ? i : 3 - i);
        in ? rows.Remove(node) : rows.Add(node, kLevel[in ? i : 3 - i]);
      }
      Spin(r() % 3 ? r() % 2000 : 0);
    }
  });
  for (uint32_t frame = 0; frame < frames; ++frame) {
    rows.Frame();
    for (uint32_t i = 0; i < n * 4; ++i) {
      const uint32_t times = ran[i].exchange(0);
      if (i / 4 < n - moving)
        Check(times == 1, "a job that stays did not run once", frame, i, times);
      // one of the others may be taken out and added again after it ran, as in the game
    }
  }
  stop = true;
  other.join();
  rows.Stop();
  std::printf("another thread, %s loops: %u objects, %u frames, %u in rows, %u levels the game's way after a change, %u additions and "
              "removals; refused: %u not found, %u twice\n",
              ours ? "our" : "the game's", n, frames, rows.used, rows.slow, moves, rows.refused[kUnknown], rows.refused[kTwice]);
}

}  // namespace

int main(int argc, char **argv) {
  const uint32_t frames = argc > 1 ? uint32_t(std::atoi(argv[1])) : 2000, seed = argc > 2 ? uint32_t(std::atoi(argv[2])) : 1;
  for (uint32_t i = 0; i < 8; ++i) {
    const bool ours = i % 2;
    Compare(frames, seed * 100 + i / 2, false, ours);
    Compare(frames, seed * 100 + i / 2, true, ours);
    Asynchronous(frames, seed * 100 + i / 2, ours);
  }
  std::printf(g_bad ? "%d WRONG\n" : "all as in the game\n", g_bad);
  return g_bad != 0;
}
