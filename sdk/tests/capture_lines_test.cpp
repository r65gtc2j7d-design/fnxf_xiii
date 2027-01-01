// perf/exact-cpu (2026-12-30): app/src/renut_engine/gpu/backend/capture_lines.h against the code it replaces (CaptureDelta in queued.cpp), on
// devices changed at random: the same bytes kept, the same shadow after, and nothing written past the room.
//   clang++ -O2 -std=c++20 -I sdk/thirdparty/simde -I app/src sdk/tests/capture_lines_test.cpp -o clt.exe && clt.exe ROUNDS SEED
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <utility>
#include <vector>

#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/arm/neon.h>
#define FNXF_CAPTURE_LINES_TEST 1
#include "renut_engine/gpu/backend/capture_lines.h"

namespace lines = renut::gpu::capture_lines;
using u8 = uint8_t;
using u32 = uint32_t;

// As in queued.cpp.
constexpr u32 kUnit = 64, kHeadChunks = lines::kVertexF / kUnit, kTailBytes = lines::kSize - lines::kTail;
u32 Offset(u32 i) { return i < kHeadChunks ? i * kUnit : lines::kTail + (i - kHeadChunks) * kUnit; }
u32 Size(u32 i) { return i < kHeadChunks ? kUnit : std::min(kUnit, kTailBytes - (i - kHeadChunks) * kUnit); }
bool Read(u32 i) {
  const u32 at = Offset(i);
  return !(at < lines::kFetch || (at >= lines::kPacketsEnd && at + 64 <= lines::kBound));
}
u8 *Before(const u8 *bytes, u8 *shadow, uint64_t vs, uint64_t ps, u8 *begin, u32 *count) {
  lines::Header h{};
  u8 *to = begin + sizeof(h);
  const u32 chunks = kHeadChunks + (kTailBytes + kUnit - 1) / kUnit;
  *count = 0;
  for (u32 i = 0; i < chunks; ++i) {
    if (!Read(i) || !std::memcmp(bytes + Offset(i), shadow + Offset(i), Size(i)))
      continue;
    std::memcpy(shadow + Offset(i), bytes + Offset(i), Size(i));
    std::memcpy(to, bytes + Offset(i), Size(i));
    to += Size(i);
    h.chunks[i / 64] |= uint64_t(1) << (i % 64);
    ++*count;
  }
  for (const auto &[dirty, base] : {std::pair{vs, lines::kVertexF}, std::pair{ps, lines::kPixelF}}) {
    uint64_t mask = dirty;
    while (mask) {
      const u32 first = u32(std::countl_zero(mask)), n = u32(std::countl_one(mask << first));
      std::memcpy(to, bytes + base + first * kUnit, n * kUnit);
      to += n * kUnit;
      mask = first + n >= 64 ? 0 : mask & (~uint64_t(0) >> (first + n));
    }
  }
  h.vs = vs;
  h.ps = ps;
  std::memcpy(begin, &h, sizeof(h));
  return to;
}

int main(int argc, char **argv) {
  const int rounds = argc > 1 ? std::atoi(argv[1]) : 100000;
  std::mt19937_64 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  constexpr u32 kDevice = 24000, kGuard = 256;
  alignas(64) static u8 device[kDevice], old_shadow[lines::kRoundSize + kGuard], new_shadow[lines::kRoundSize + kGuard];
  std::vector<u8> a(lines::kRoom + kGuard), b(lines::kRoom + kGuard);
  for (u8 &x : device)
    x = u8(rng());
  std::memcpy(old_shadow, device, lines::kSize);
  std::memcpy(new_shadow, device, lines::kSize);
  uint64_t kept = 0, changed = 0, most = 0;
  for (int r = 0; r < rounds; ++r) {
    const u32 kind = u32(rng() % 100);
    const u32 changes = kind < 5 ? 0 : kind < 85 ? u32(rng() % 12) : kind < 98 ? u32(rng() % 200) : 6000;
    for (u32 i = 0; i < changes; ++i) {
      const u32 at = u32(rng() % (lines::kSize + 64));
      switch (rng() % 3) {
      case 0: device[at] ^= u8(1u << (rng() % 8)); break;  // one bit
      case 1: device[at] = u8(rng()); break;
      default:
        for (u32 q = 0; q < 16; ++q)
          device[(at & ~15u) + q] = u8(rng());
      }
    }
    if (rng() % 8 == 0)  // the last bytes, and those just past them
      device[lines::kSize - 30 + rng() % 60] ^= 0x80;
    uint64_t vs = rng() & rng() & rng(), ps = rng() & rng() & rng() & rng();
    if (rng() % 16 == 0)
      vs = ~uint64_t(0);
    if (rng() % 16 == 0)
      ps = rng() % 2 ? ~uint64_t(0) : 0;
    std::fill(a.begin(), a.end(), 0xA5);
    std::fill(b.begin(), b.end(), 0xA5);
    std::memset(new_shadow + lines::kRoundSize, 0x5A, kGuard);
    u32 na = 0, nb = 0;
    const size_t la = size_t(Before(device, old_shadow, vs, ps, a.data(), &na) - a.data());
    const size_t lb = size_t(lines::Write(device, new_shadow, vs, ps, b.data(), &nb) - b.data());
    bool same = la == lb && na == nb && !std::memcmp(a.data(), b.data(), la) && !std::memcmp(old_shadow, new_shadow, lines::kSize);
    for (u32 q = 0; q < kGuard; ++q)
      same &= b[lines::kRoom + q] == 0xA5 && new_shadow[lines::kRoundSize + q] == 0x5A;
    for (size_t q = lb + 40; q < lines::kRoom; ++q)  // no more than the end of a last line
      same &= b[q] == 0xA5;
    if (!same) {
      std::printf("round %d: DIFFERENT (%zu and %zu bytes, %u and %u lines)\n", r, la, lb, na, nb);
      return 1;
    }
    kept += la;
    changed += na;
    most = std::max<uint64_t>(most, na);
  }
  std::printf("%d draws, %.1f lines and %.0f bytes each on average, %llu lines at most: all the same\n", rounds,
              double(changed) / rounds, double(kept) / rounds, (unsigned long long)most);
}
