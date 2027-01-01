// The forms tools/float_modes.py writes (rex/ppc/diet_ops.h: WidenAnyMode, NarrowAnyMode, RoundAnyMode) against the plain
// expressions evaluated with the flush mode off: the same bits with the mode off and with it on, and the mode left as it was.
//   widen   every one of the 2^32 singles
//   ops     random singles (a third of them denormal, the rest near the limits or anywhere): + - * / and the fused forms, rounded
//           to single and stored; and random doubles that are not denormal for the store and frsp
// And what the pass calls neutral, with nothing in place of the plain expression: sqrt of a single, integer to float, float to
// integer, comparisons and fsel of values that are not denormal doubles, the moves.
//
//   clang++ -O2 -std=c++23 -march=x86-64-v3 -ffp-contract=off -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -Isdk/include
//           -Isdk/thirdparty/simde -Isdk/thirdparty/simde/simde sdk/tests/float_modes_test.cpp -o float_modes_test.exe
//   float_modes_test [part = 0] [parts = 1] [random triples = 40000000] [control]
// "control" uses the plain expressions in the forms' place: the run must then report differences.
#include <bit>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <rex/ppc/diet_ops.h>
#include <simde/x86/sse2.h>

namespace {
using P = rex::platform::FPSCRPlatform;
#if defined(__aarch64__)
#define OPAQUE(x) __asm__ __volatile__("" : "+w"(x))
#else
#define OPAQUE(x) __asm__ __volatile__("" : "+x"(x))
#endif
void SetFlush(bool on) {
  auto csr = P::getcsr();
  csr = on ? decltype(csr)(csr | decltype(csr)(P::FlushMask)) : decltype(csr)(csr & ~decltype(csr)(P::FlushMask));
  P::setcsr(csr);
}
bool control = false;
uint64_t compared = 0, different = 0;
void Check(const char *what, uint64_t want, uint64_t off, uint64_t on, uint64_t a, uint64_t b, uint64_t c) {
  compared += 2;
  if (want == off && want == on) [[likely]]
    return;
  if (different++ < 20)
    std::printf("%s a %016llx b %016llx c %016llx: %016llx, mode off %016llx, on %016llx\n", what, (unsigned long long)a, (unsigned long long)b,
                (unsigned long long)c, (unsigned long long)want, (unsigned long long)off, (unsigned long long)on);
}
template <class T> uint64_t Bits(T v) {
  if constexpr (sizeof(T) == 8) return std::bit_cast<uint64_t>(v);
  else return std::bit_cast<uint32_t>(v);
}
// PLAIN and FORM: expressions of the doubles a, b, c.
#define TEST(WHAT, PLAIN, FORM)                                                          \
  {                                                                                      \
    const auto run = [&](bool on, bool form) {                                           \
      double a = a_, b = b_, c = c_;                                                     \
      SetFlush(on);                                                                      \
      OPAQUE(a); OPAQUE(b); OPAQUE(c);                                                   \
      uint64_t r;                                                                        \
      if (form && !control) { auto x = FORM; OPAQUE(x); r = Bits(x); }                   \
      else { auto x = PLAIN; OPAQUE(x); r = Bits(x); }                                   \
      const bool kept = bool(P::getcsr() & P::FlushMask) == on;                          \
      SetFlush(false);                                                                   \
      return kept ? r : ~r;                                                              \
    };                                                                                   \
    Check(WHAT, run(false, false), run(false, true), run(true, true), Bits(a_), Bits(b_), Bits(c_)); \
  }
// the same expression in both modes
#define SAME(WHAT, PLAIN) TEST(WHAT, PLAIN, PLAIN)

uint64_t state = 0x9E3779B97F4A7C15ull;
uint64_t Next() {
  state ^= state << 13; state ^= state >> 7; state ^= state << 17;
  return state;
}
double RandomSingle() {  // as lfs gives it, denormal singles kept
  const uint64_t r = Next();
  uint32_t b = uint32_t(r);
  switch (r >> 60) {
    case 0: case 1: case 2: case 3: b &= 0x807FFFFF; break;                             // denormal
    case 4: b = (b & 0x800FFFFF) | 0x00800000; break;                                   // just above
    case 5: b = (b & 0x80FFFFFF) | 0x7E000000; break;                                   // huge
    case 6: b &= 0x80000000; break;                                                     // zero
    case 7: b = (b & 0x80000007); break;                                                // the smallest
    case 8: b = (b & 0x807FFFFF) | uint32_t(0x1F + (r >> 40 & 3)) << 23; break;         // products near 2^-126 ... 2^-190
    case 9: b = (b & 0x807FFFFF) | uint32_t(0x3F + (r >> 40 & 3)) << 23; break;
    case 10: b |= 0x7F800000; break;                                                    // NaN and infinity
    default: break;
  }
  SetFlush(false);
  float f = std::bit_cast<float>(b);
  OPAQUE(f);
  double d = f;
  OPAQUE(d);
  return d;
}
double RandomDouble() {  // no denormal double
  const uint64_t r = Next(), m = Next() & 0x800FFFFFFFFFFFFFull;
  switch (r >> 61) {
    case 0: return std::bit_cast<double>(m | uint64_t(0x380 + (r & 1)) << 52);          // around 2^-126
    case 1: return std::bit_cast<double>(m | uint64_t(0x369 + (r % 24)) << 52);         // the denormal singles
    case 2: return std::bit_cast<double>((m & 0x8000000000000000ull) | 0x380FFFFFE0000000ull | (r & 0x3FFFFFFF));
    case 3: return std::bit_cast<double>(m & 0x8000000000000000ull);
    case 4: return std::bit_cast<double>(m | uint64_t(0x7FF) << 52);
    default: return std::bit_cast<double>(m | uint64_t(1 + (r % 0x7FE)) << 52);
  }
}
}  // namespace

int main(int argc, char **argv) {
  const uint64_t part = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : 0, parts = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
  const uint64_t count = (argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 40000000) / parts;
  control = argc > 4;
  state += part * 0xD1342543DE82EF95ull;
  // every single, by blocks in each mode
  const uint64_t first = (part << 32) / parts, last = ((part + 1) << 32) / parts;
  static uint64_t want[1 << 16];
  for (uint64_t at = first; at < last; at += 1 << 16) {
    const uint32_t n = uint32_t(last - at < (1 << 16) ? last - at : 1 << 16);
    SetFlush(false);
    for (uint32_t i = 0; i < n; ++i) {
      float f = std::bit_cast<float>(uint32_t(at + i));
      OPAQUE(f);
      double d = double(f);
      OPAQUE(d);
      want[i] = Bits(d);
    }
    for (int on = 0; on < 2; ++on) {
      SetFlush(on);
      for (uint32_t i = 0; i < n; ++i) {
        float f = std::bit_cast<float>(uint32_t(at + i));
        OPAQUE(f);
        double d = control ? double(f) : rex::ppc::WidenAnyMode(f);
        OPAQUE(d);
        ++compared;
        if (Bits(d) != want[i] && different++ < 20)
          std::printf("widen %08llx: %016llx, mode %d %016llx\n", (unsigned long long)(at + i), (unsigned long long)want[i], on, (unsigned long long)Bits(d));
      }
      if (bool(P::getcsr() & P::FlushMask) != bool(on)) ++different, std::printf("the mode is not as it was\n");
    }
    SetFlush(false);
  }
  std::printf("every single: %llu compared, %llu different\n", (unsigned long long)compared, (unsigned long long)different);
  for (uint64_t i = 0; i < count; ++i) {
    double a_ = RandomSingle(), b_ = RandomSingle(), c_ = RandomSingle();
    TEST("fadds", double(float(a + b)), rex::ppc::RoundAnyMode(a + b));
    TEST("fsubs", double(float(a - b)), rex::ppc::RoundAnyMode(a - b));
    TEST("fmuls", double(float(a * b)), rex::ppc::RoundAnyMode(a * b));
    TEST("fdivs", double(float(a / b)), rex::ppc::RoundAnyMode(a / b));
    TEST("fmadds", double(float(std::fma(a, b, c))), rex::ppc::RoundAnyMode(std::fma(a, b, c)));
    TEST("fmsubs", double(float(std::fma(a, b, -c))), rex::ppc::RoundAnyMode(std::fma(a, b, -c)));
    TEST("stfs of a single", float(a), rex::ppc::NarrowAnyMode(a));
    TEST("stfs of a product", float(a * b), rex::ppc::NarrowAnyMode(a * b));
    TEST("frsp of a single", double(float(a)), a);
    SAME("fsqrts", double(float(sqrt(a))));
    SAME("fadd", a + b);
    SAME("fmul", a * b);
    SAME("fdiv", a / b);
    SAME("compare", double(int(a < b) + 2 * int(a > b) + 4 * int(a == b) + 8 * int(__builtin_isunordered(a, b))));
    SAME("fsel", __builtin_isgreaterequal(a, 0.0) ? b : c);
    SAME("fctiwz", double(rex::ppc::fctiwz(a)));
    SAME("fctidz", double(rex::ppc::fctidz(a)));
    a_ = RandomDouble(), b_ = RandomDouble();
    TEST("stfs", float(a), rex::ppc::NarrowAnyMode(a));
    TEST("frsp", double(float(a)), rex::ppc::RoundAnyMode(a));
    SAME("compare doubles", double(int(a < b) + 2 * int(a > b) + 4 * int(a == b) + 8 * int(__builtin_isunordered(a, b))));
    a_ = std::bit_cast<double>(Next());
    SAME("fcfid", double(std::bit_cast<int64_t>(a)));
    SAME("frsp of fcfid", double(float(double(std::bit_cast<int64_t>(a)))));
  }
  std::printf("%llu compared, %llu different\n", (unsigned long long)compared, (unsigned long long)different);
  return different != 0;
}
