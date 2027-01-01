// The sound cache (src/audio/xma_cache.h) against a plain model: what it gives back is what was put in, whatever block it is kept in,
// and it stays in its budget. Frames of random sizes, asked for again at random, many times over the budget.
#include <cstdio>
#include <cstdlib>
#include <random>
#include <unordered_map>
#include <vector>

#include "../src/audio/xma_cache.h"

int main() {
  using namespace rex::audio::xma_cache;
  std::mt19937 rng(35);
  Cache cache;
  Counters counters;
  constexpr size_t kBudget = 3u << 20;
  std::vector<uint8_t> bits(4096), pcm(2048), out(2048);
  auto make = [&](uint32_t n, size_t &size, size_t &pcm_bytes) {
    std::mt19937 r(n);
    size = 40 + r() % 1400;
    pcm_bytes = r() % 3 ? 1024 : 2048;
    for (size_t i = 0; i < size; ++i) bits[i] = uint8_t(r());
    for (size_t i = 0; i < pcm_bytes; ++i) pcm[i] = uint8_t(r() >> 3);
  };
  size_t found = 0, wrong = 0, most = 0;
  for (uint32_t k = 0; k < 400000; ++k) {
    const uint32_t n = rng() % (rng() % 2 ? 1500 : 60000);
    size_t size, pcm_bytes;
    make(n, size, pcm_bytes);
    const uint64_t root = Cache::Root(n % 4, 1 + (pcm_bytes == 2048));
    if (cache.Find(root, bits.data(), size, out.data(), pcm_bytes)) {
      ++found;
      wrong += std::memcmp(out.data(), pcm.data(), pcm_bytes) != 0;
    } else {
      cache.Add(root, bits.data(), size, pcm.data(), pcm_bytes, kBudget, counters);
    }
    size_t entries, bytes;
    cache.Size(entries, bytes);
    most = bytes > most ? bytes : most;
  }
  std::printf("%zu found, %zu wrong, %llu let go, %zu bytes at most of %zu\n", found, wrong,
              (unsigned long long)counters.evicted.load(), most, kBudget);
  return wrong || most > kBudget || !found || !counters.evicted ? 1 : 0;
}
