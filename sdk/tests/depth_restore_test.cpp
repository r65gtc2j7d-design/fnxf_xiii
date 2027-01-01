// perf/exact-cpu (2026-12-31, fnxf_xiii_deko3d_depth_restore_skip): every 24-bit depth read as a 32-bit float (value / (2^24 - 1),
// rounded to nearest) and written back (times 2^24 - 1, rounded to nearest) is itself, and saturate leaves it as it is.
#include <cmath>
#include <cstdint>
#include <cstdio>
int main() {
  constexpr double kMax = 16777215.0;
  uint32_t bad = 0;
  for (uint32_t v = 0; v <= 0xFFFFFFu; ++v) {
    const float f = float(double(v) / kMax);
    const float s = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    if (s != f || uint32_t(std::floor(double(s) * kMax + 0.5)) != v)
      ++bad;
  }
  std::printf("%u depths, %u changed\n", 0xFFFFFFu + 1u, bad);
  return bad != 0;
}
