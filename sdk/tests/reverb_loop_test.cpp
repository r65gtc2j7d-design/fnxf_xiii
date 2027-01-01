// perf/exact-cpu (2026-12-31): tools/reverb_loop.py: the loop of 829CA770 as the pass writes it against the game's own, which the same
// function runs when g_fnxf_xiii_fast_reverb is false. Random objects, buffers, positions, steps of the mix; then the whole memory (the
// object, the buffers, the stack) and what the function returns must be the same, bit for bit, call after call on the same object.
//   reverb.inc: the text between the pass's first mark and the end of 829CA770, from the generated file.
//   clang++ (flags of tools/args_difftest/build.py, -I of reverb.inc) sdk/tests/reverb_loop_test.cpp -o rv.exe ; rv.exe ROUNDS SEED
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
#define NOMINMAX
#include <windows.h>
#include "fnxf_xiii_init.h"

extern "C" { bool g_fnxf_xiii_fast_reverb = false; }
namespace rex::syscount { void CensusSite(unsigned) {} }
// the two calls before the loop (filters of the input, a step of the parameters): not run here
#define __fast_sub_829C7AA0(...) ((void)0)
#define __fast_sub_829C7538(...) ((void)0)
#define __fast_sub_829CA770 Reverb
#include "reverb.inc"
#undef __fast_sub_829CA770

using u8 = uint8_t;
using u32 = uint32_t;
constexpr u32 kObject = 0x40000000, kSpace = 0x40000, kBuffers = 0x40050000, kStack = 0x40060000, kAll = 0x70000;
static std::mt19937_64 rng;
static u32 Rand(u32 n) { return u32(rng() % n); }
static void W(u8 *b, u32 a, u32 v) { v = __builtin_bswap32(v); std::memcpy(b + a, &v, 4); }
static u32 G(u8 *b, u32 a) { u32 v; std::memcpy(&v, b + a, 4); return __builtin_bswap32(v); }
static float Any(int kind) {
  const float x = float(double(int64_t(rng())) * 0x1p-63);
  if (kind == 0) return x;
  if (kind == 1) return std::ldexp(x, int(Rand(60)) - 30);
  if (kind == 2) return std::ldexp(x, -120 - int(Rand(30)));                 // down to the denormals
  if (kind == 3) return Rand(4) ? 0.0f : -0.0f;
  return std::ldexp(x, int(Rand(250)) - 125);
}
static void F(u8 *b, u32 a, float f) { u32 v; std::memcpy(&v, &f, 4); W(b, a, v); }

int main(int argc, char **argv) {
  const u32 rounds = argc > 1 ? atoi(argv[1]) : 1000;
  rng.seed(argc > 2 ? atoi(argv[2]) : 1);
  u8 *base = static_cast<u8 *>(VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS));
  VirtualAlloc(base + kObject, kAll, MEM_COMMIT, PAGE_READWRITE);
  VirtualAlloc(base, 0x100000, MEM_COMMIT, PAGE_READWRITE);  // the cards
  std::vector<u8> before(kAll), game(kAll), cards(kAll >> 12);
  u32 differ = 0, native = 0, nans = 0, cards_missing = 0, refused = 0;
  uint64_t samples = 0;
  for (u32 round = 0; round < rounds; ++round) {
    const int kind = Rand(5);
    for (u32 a = 0; a < kSpace; a += 4)
      F(base, kObject + a, Any(kind));
    for (u32 a = 0; a < 0x8000; a += 4)
      F(base, kBuffers + a, Any(Rand(2) ? kind : 0));
    for (u32 a = 0; a < 0x4000; a += 4)
      W(base, kStack + a, u32(rng()));
    // the positions: inside their lines, but for one now and then
    for (const auto &[at, most] : kLimits)
      W(base, kObject + at, Rand(most + 1));
    for (const u32 at : kPositions)
      W(base, kObject + at, Rand(8192));
    const bool bad = Rand(16) == 0;
    if (bad) {
      const auto &[at, most] = kLimits[Rand(u32(std::size(kLimits)))];
      W(base, kObject + at, most + 1 + Rand(8));
    }
    if (kind != 3)
      F(base, kObject, std::fabs(Any(0)));
    for (u32 call = 0; call < 3; ++call) {
      const u32 count = 1 + Rand(call ? 300 : 40);
      const u32 in = kBuffers + 4 * Rand(1000), aux = Rand(3) ? kBuffers + 0x2000 + 4 * Rand(1000) : in,
                out = Rand(3) ? kBuffers + 0x4000 + 4 * Rand(1000) : Rand(2) ? in : aux;
      const float step = Rand(3) == 0 ? 0.0f : float(double(int64_t(rng())) * 0x1p-63 * 0.05);
      const u32 sp = kStack + 0x2000 + 16 * Rand(64);
      std::memcpy(before.data(), base + kObject, kAll);
      double f1[2];
      uint64_t r3[2];
      u32 sp_after[2];
      std::vector<u8> seen[2];
      for (int run = 0; run < 2; ++run) {
        std::memcpy(base + kObject, before.data(), kAll);
        std::memset(base + (kObject >> 12), 1, kAll >> 12);
        g_fnxf_xiii_fast_reverb = run == 1;
        static PPCContext ctx;
        ctx = PPCContext{};
        ctx.r1.u64 = sp;
        r3[run] = Reverb(ctx, base, kObject, in, aux, out, count, double(step), 0x82001234);
        f1[run] = ctx.f1.f64;
        sp_after[run] = ctx.r1.u32;
        seen[run].assign(base + (kObject >> 12), base + (kObject >> 12) + (kAll >> 12));
        if (!run)
          std::memcpy(game.data(), base + kObject, kAll);
      }
      samples += count;
      if (std::isnan(f1[0])) ++nans;
      if (std::memcmp(game.data(), base + kObject, kAll) || std::memcmp(&f1[0], &f1[1], 8) || r3[0] != r3[1] || sp_after[0] != sp_after[1]) {
        ++differ;
        if (differ < 6) {
          u32 a = 0;
          while (a < kAll && game[a] == base[kObject + a]) ++a;
          printf("round %u call %u kind %d count %u: at %05X game %08X, here %08X; f1 %g %g\n", round, call, kind, count, a,
                 a < kAll ? __builtin_bswap32(*reinterpret_cast<u32 *>(&game[a & ~3u])) : 0, a < kAll ? G(base, kObject + (a & ~3u)) : 0, f1[0], f1[1]);
        }
      }
      for (u32 p = 0; p < (kAll >> 12); ++p)
        if (!seen[0][p] && seen[1][p]) ++cards_missing;
      // which of the two ran: the native one marks the object's every page
      u32 marked = 0;
      for (u32 p = 0; p < 50; ++p) marked += !seen[1][p];
      marked == 50 ? ++native : ++refused;
    }
  }
  printf("%u calls, %llu samples: %u differ; %u by the new loop, %u by the game's (a position outside its line); NaN %u, pages not marked %u\n",
         rounds * 3, (unsigned long long)samples, differ, native, refused, nans, cards_missing);
  return differ || cards_missing;
}
