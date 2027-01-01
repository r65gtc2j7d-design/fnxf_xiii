// perf/exact-cpu (2026-12-29): audio_xma_cache (sdk/src/audio/xma_cache.h) on the PC: random sounds played through the cache, against a
// stand-in decoder whose output depends on a frame and on the one before it.
//   clang++ -std=c++20 -O2 -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -I sdk/src/audio tools/xma_cache_test/main.cpp -o xma_cache_test
#include "xma_cache.h"
#include <cstdio>
#include <random>
#include <vector>
using namespace rex::audio::xma_cache;
using V = std::vector<uint8_t>;
int main() {
  uint64_t bad = 0, hits = 0, frames = 0; Counters c;
  for (int seed = 1; seed <= 6; ++seed) {
    std::mt19937_64 r(seed); Cache cache; const size_t budget = size_t(200 + 700 * (seed % 3)) << 10;
    std::vector<std::vector<V>> sounds(40);
    for (auto& s : sounds) { s.resize(5 + r() % 60); for (auto& f : s) { f.resize(3 + r() % 200); for (auto& b : f) b = uint8_t(r() % (seed == 1 ? 2 : 256)); } }
    for (int i = 0; i < 10; ++i) { auto& a = sounds[i]; auto& b = sounds[i + 20]; for (size_t k = 0; k < a.size() && k < b.size() && k < 8; ++k) b[k] = a[k]; }  // same start, different end
    for (int play = 0; play < 6000; ++play) {
      const auto& s = sounds[r() % sounds.size()]; const uint32_t ch = 1 + (r() & 1); const size_t n = r() % 3 ? s.size() : 1 + r() % s.size();
      uint64_t at = Cache::Root(48000, ch), state = 7 * ch; V got(1024 * ch), want(1024 * ch);
      for (size_t k = 0; k < n; ++k) {
        uint64_t h = state * 31 + ch; for (uint8_t b : s[k]) h = h * 1099511628211ull ^ b;
        std::mt19937 g{uint32_t(h ^ h >> 32)}; for (size_t i = 0; i < want.size(); i += 4) { uint32_t v = g(); memcpy(&want[i], &v, 4); }
        state = 5381; for (uint8_t b : s[k]) state = state * 33 ^ b; ++frames;
        if (uint64_t id = cache.Find(at, s[k].data(), s[k].size(), got.data(), got.size())) { ++hits; bad += got != want; at = id; }
        else at = cache.Add(at, s[k].data(), s[k].size(), want.data(), want.size(), budget, c);
      }
    }
    size_t e, b; cache.Size(e, b); if (b > budget) { printf("over budget\n"); ++bad; }
  }
  printf("%llu frames, %llu from the cache, %llu let go, %llu wrong\n", (unsigned long long)frames, (unsigned long long)hits, (unsigned long long)c.evicted.load(), (unsigned long long)bad);
  return bad != 0;
}
