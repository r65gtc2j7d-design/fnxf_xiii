// perf/exact-cpu (2026-12-30): the AArch64 forms of vrefp / vrsqrtefp in rex/ppc/vmx_fp.h against the ones they replace, on
// every 32-bit input: vmx_est::re_word / rsqrte_word (one word, behind the *_splat_ps forms of tools/vec_splats.py) and the
// vector forms with one table load a lane. Runs on a PC: the NEON intrinsics are simde's models of the instructions.
//
//   clang++ -O2 -std=c++23 -march=x86-64-v2 -Isdk/include -Isdk/thirdparty/simde -Isdk/thirdparty/simde/simde
//           -Iout/host/include sdk/tests/vec_splats_test.cpp sdk/src/core/ppc_estimates.cpp
//           -o out/tools/vec_splats_test.exe
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/arm/neon.h>
#define REX_VMX_FP_NEON 1
#include <rex/ppc/vmx_fp.h>

using namespace rex::ppc;

namespace {

// vrsqrtefp as it was: three tables, a load for each and each lane.
simde__m128 OldRsqrte(simde__m128 x) {
  uint32x4_t v;
  std::memcpy(&v, &x, 16);
  const uint32x4_t sign = vandq_u32(v, vdupq_n_u32(0x80000000u));
  const uint32x4_t exp = vandq_u32(vshrq_n_u32(v, 23), vdupq_n_u32(0xFF));
  const uint32x4_t man = vandq_u32(v, vdupq_n_u32(0x7FFFFF));
  const uint32x4_t seg = vorrq_u32(vshlq_n_u32(vandq_u32(exp, vdupq_n_u32(1)), 4), vshrq_n_u32(man, 19));
  uint32_t s[4], b[4], l[4], c[4];
  std::memcpy(s, &seg, 16);
  for (int i = 0; i < 4; ++i) b[i] = vmx_est::kRsqrtBase[s[i]], l[i] = vmx_est::kRsqrtSlope[s[i]], c[i] = vmx_est::kRsqrtRound[s[i]];
  const uint32x4_t base = vld1q_u32(b), slope = vld1q_u32(l), round = vld1q_u32(c);
  const uint32x4_t key = vandq_u32(vshrq_n_u32(man, 9), vdupq_n_u32(0x3FF));
  const uint32x4_t extra = vandq_u32(
      vshlq_u32(round, vnegq_s32(vreinterpretq_s32_u32(vandq_u32(key, vdupq_n_u32(7))))), vdupq_n_u32(1));
  const uint32x4_t rman = vsubq_u32(vsubq_u32(base, vshrq_n_u32(vmulq_u32(slope, key), 2)), extra);
  uint32x4_t r = vorrq_u32(vshlq_n_u32(vshrq_n_u32(vsubq_u32(vdupq_n_u32(380), exp), 1), 23), rman);
  r = vbslq_u32(vtstq_u32(v, vdupq_n_u32(0x80000000u)), vdupq_n_u32(0x7FC00000u), r);
  r = vbslq_u32(vceqzq_u32(exp), vorrq_u32(sign, vdupq_n_u32(0x7F800000u)), r);
  const uint32x4_t special = vceqq_u32(exp, vdupq_n_u32(0xFF));
  const uint32x4_t inf = vbslq_u32(vtstq_u32(v, vdupq_n_u32(0x80000000u)), vdupq_n_u32(0x7FC00000u), vdupq_n_u32(0));
  const uint32x4_t inf_or_nan = vbslq_u32(vceqzq_u32(man), inf, vorrq_u32(v, vdupq_n_u32(0x400000)));
  r = vbslq_u32(special, inf_or_nan, r);
  simde__m128 out;
  std::memcpy(&out, &r, 16);
  return out;
}

std::atomic<uint64_t> g_failures{0}, g_checked{0};

void Fail(const char* what, uint32_t in, uint32_t got, uint32_t want) {
  if (g_failures++ < 16) std::printf("FAILED %s(%08X): %08X, was %08X\n", what, in, got, want);
}

void Part(uint32_t part, uint32_t parts) {
  const uint64_t groups = uint64_t(1) << 30, lo = groups * part / parts, hi = groups * (part + 1) / parts;
  uint64_t n = 0;
  for (uint64_t g = lo; g < hi; ++g) {
    uint32_t in[4], old_rsqrte[4], new_rsqrte[4], new_re[4], splat[4];
    for (uint32_t i = 0; i < 4; ++i) in[i] = (uint32_t(g) * 4 + i) * 0x9E3779B1u;  // every value once, in any lane
    simde__m128 x, r;
    std::memcpy(&x, in, 16);
    r = OldRsqrte(x), std::memcpy(old_rsqrte, &r, 16);
    r = vmx_rsqrte_ps(x), std::memcpy(new_rsqrte, &r, 16);
    r = vmx_re_ps(x), std::memcpy(new_re, &r, 16);
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t v = in[i], old_re = hw_est::EstimateReciprocal(v);
      if (new_rsqrte[i] != old_rsqrte[i]) Fail("vmx_rsqrte_ps", v, new_rsqrte[i], old_rsqrte[i]);
      if (new_re[i] != old_re) Fail("vmx_re_ps", v, new_re[i], old_re);
      if (vmx_est::rsqrte_word(v) != old_rsqrte[i]) Fail("rsqrte_word", v, vmx_est::rsqrte_word(v), old_rsqrte[i]);
      if (vmx_est::re_word(v) != old_re) Fail("re_word", v, vmx_est::re_word(v), old_re);
      n += 4;
    }
    if (!(g & 0xFFFF)) {  // the splat forms themselves
      const uint32_t s[4] = {in[0], in[0], in[0], in[0]};
      std::memcpy(&x, s, 16);
      r = vmx_rsqrte_splat_ps(x), std::memcpy(splat, &r, 16);
      for (uint32_t w : splat)
        if (w != old_rsqrte[0]) Fail("vmx_rsqrte_splat_ps", in[0], w, old_rsqrte[0]);
      r = vmx_re_splat_ps(x), std::memcpy(splat, &r, 16);
      for (uint32_t w : splat)
        if (w != hw_est::EstimateReciprocal(in[0])) Fail("vmx_re_splat_ps", in[0], w, hw_est::EstimateReciprocal(in[0]));
      n += 8;
    }
  }
  g_checked += n;
}

}  // namespace

int main() {
  constexpr uint32_t kThreads = 7;
  std::vector<std::thread> threads;
  for (uint32_t i = 0; i < kThreads; ++i) threads.emplace_back(Part, i, kThreads);
  for (auto& t : threads) t.join();
  std::printf("%llu results compared, %llu different\n", (unsigned long long)g_checked.load(),
              (unsigned long long)g_failures.load());
  return g_failures ? 1 : 0;
}
