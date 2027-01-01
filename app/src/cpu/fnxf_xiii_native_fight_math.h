// perf/exact-cpu (2026-12-29): five of the game's heaviest fight functions written by hand, bit for bit the recompiled
// ones: the animation key unpacking (sub_8292BA60), quaternion to matrix (sub_82296108), matrix to quaternion
// (sub_82295E28), the ray against box test (sub_828B3F90) and a bone's world matrix (sub_827A79F0).
//
// Where the time goes in the recompiled code: values handed from one vector instruction to the next through the
// context or the guest stack, floating point mode switches (a write of FPCR each) between the scalar and the vector
// parts, four candidates computed where one is used, constants loaded and byte-swapped again at every call.
//
// How it stays exact:
//  - the same roundings in the same order; what is left out is only what no output depends on;
//  - a function returns false, having written nothing, for anything unusual: a NaN in a result, an infinity where it
//    could make one, a rounding mode that is not the usual one, a shape of input it does not handle. The caller then
//    runs the original. So no NaN's sign or payload is ever decided here;
//  - scalar code that the original runs with denormals kept runs here with them flushed only where the possible values
//    are known and none is a denormal (the key has 43 bits; its smallest non-zero quantities are above 1e-10).
// Constants are the values in the game's read-only data. tools/native_fight_math_test compares both on the PC, and on the
// console with --switch.
//
// Lanes: guest element k is lane k here (each 32-bit word reversed on load); the generated code keeps it in lane 3 - k.
#pragma once

#include <rex/ppc.h>
#include <rex/ppc/estimates.h>
#include <rex/ppc/vmx_fp.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fnxf_xiii::fight_math {

typedef float V __attribute__((vector_size(16)));
typedef int32_t I __attribute__((vector_size(16)));
typedef uint8_t B __attribute__((vector_size(16)));

#define FM_INLINE [[gnu::always_inline]] inline
#define FM_SHUF(a, b, ...) __builtin_shufflevector(a, b, __VA_ARGS__)

FM_INLINE V LoadV(const uint8_t *base, uint32_t ea) {
  B b;
  std::memcpy(&b, base + (ea & ~0xFu), 16);
  return (V)FM_SHUF(b, b, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
}
FM_INLINE void StoreV(uint8_t *base, uint32_t ea, V v) {
  B b = (B)v;
  b = FM_SHUF(b, b, 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
  ea &= ~0xFu;
  std::memcpy(base + ea, &b, 16);
#if !defined(REX_STORE_CARDS_OFF)
  base[ea >> 12] = 0;  // the page's store card (tools/store_cards.py)
#endif
}
// a * b + c, one rounding. The result is hidden from the compiler: GCC turns a negated one into FNMADD / FMSUB, which
// give +0 where the exact cancellation negated gives -0 (seen on the console: fight_math_test, 2026-12-29).
FM_INLINE float Fused(float a, float b, float c) {
  float r = __builtin_fmaf(a, b, c);
#if defined(__aarch64__)
  asm("" : "+w"(r));
#endif
  return r;
}
FM_INLINE V Splat(float f) { return V{f, f, f, f}; }

// a * b + c as the recompiled vmaddfp of this host (one rounding on AArch64, two elsewhere: the PC only runs the tests).
FM_INLINE V Madd(V a, V b, V c) {
#if defined(__aarch64__)
  float32x4_t r = vfmaq_f32((float32x4_t)c, (float32x4_t)a, (float32x4_t)b);
  asm("" : "+w"(r));  // as in Fused
  return (V)r;
#else
  return a * b + c;
#endif
}
FM_INLINE float Madd(float a, float b, float c) {
#if defined(__aarch64__)
  return Fused(a, b, c);
#else
  return a * b + c;
#endif
}
// The largest lane; a NaN when there is one.
FM_INLINE float MaxLane(V v) {
#if defined(__aarch64__)
  return vmaxvq_f32((float32x4_t)v);
#else
  float m = v[0];
  for (int i = 0; i < 4; ++i) {
    if (v[i] != v[i]) return v[i];
    if (v[i] > m) m = v[i];
  }
  return m;
#endif
}
FM_INLINE V MaxV(V a, V b) {
#if defined(__aarch64__)
  return (V)vmaxq_f32((float32x4_t)a, (float32x4_t)b);
#else
  V r;
  for (int i = 0; i < 4; ++i) r[i] = a[i] != a[i] ? a[i] : b[i] != b[i] ? b[i] : a[i] > b[i] ? a[i] : b[i];
  return r;
#endif
}
FM_INLINE V MinV(V a, V b) { return -MaxV(-a, -b); }
FM_INLINE V AbsV(V a) { return (V)((I)a & 0x7FFFFFFF); }
FM_INLINE bool NoNan(V sum) {
  const float m = MaxLane(sum);
  return m == m;
}
// Vector mode, and nothing that reads memory after this point moved before it (the arithmetic depends on those reads).
template <class Ctx> FM_INLINE void VectorMode(Ctx &ctx) {
  ctx.fpscr.enableFlushMode();
  asm volatile("" ::: "memory");
}

FM_INLINE V Yzx(V v) { return FM_SHUF(v, v, 1, 2, 0, 3); }
FM_INLINE V Zxy(V v) { return FM_SHUF(v, v, 2, 0, 1, 3); }

struct M3 { V r0, r1, r2; };

// The rotation of a quaternion, w lanes 0.
FM_INLINE M3 QuatToMatrix(V q) {
  const V d = q + q, w = Splat(q[3]);
  const V q1 = Yzx(q), q2 = Zxy(q), d1 = Yzx(d), d2 = Zxy(d);
  // the diagonal: 1 - q1 d1 - q2 d2 as -((q1 d1 - 1) + q2 d2)
  const V diag = -Madd(q2, d2, Madd(q1, d1, Splat(-1.0f)));
  const V minus = -Madd(d2, w, -(q1 * d));  // xy - zw, yz - xw, zx - yw
  const V plus = Madd(q2, d, d1 * w);       // zx + yw, xy + zw, yz + xw
  const V zero{};
  M3 m;
  // (diag0, plus1, minus2, 0), (minus0, diag1, plus2, 0), (plus0, minus1, diag2, 0)
  m.r0 = FM_SHUF(FM_SHUF(diag, plus, 0, 5, 0, 5), FM_SHUF(minus, zero, 2, 4, 2, 4), 0, 1, 4, 5);
  m.r1 = FM_SHUF(FM_SHUF(minus, diag, 0, 5, 0, 5), FM_SHUF(plus, zero, 2, 4, 2, 4), 0, 1, 4, 5);
  m.r2 = FM_SHUF(FM_SHUF(plus, minus, 0, 5, 0, 5), FM_SHUF(diag, zero, 2, 4, 2, 4), 0, 1, 4, 5);
  return m;
}

// vrsqrtefp of one positive normal value: vmx_rsqrte_ps's table, one lane.
FM_INLINE float RsqrtEstimate(float x) {
#if defined(REX_VMX_FP_NEON)
  const uint32_t v = std::bit_cast<uint32_t>(x), exp = v >> 23, man = v & 0x7FFFFF;
  const uint32_t seg = ((exp & 1) << 4) | (man >> 19), key = (man >> 9) & 0x3FF;
  namespace est = rex::ppc::vmx_est;
  const uint32_t r = est::kRsqrtBase[seg] - ((est::kRsqrtSlope[seg] * key) >> 2) - ((est::kRsqrtRound[seg] >> (key & 7)) & 1);
  return std::bit_cast<float>((((380 - exp) >> 1) << 23) | r);
#else
  return ((V)rex::ppc::vmx_rsqrte_ps(simde_mm_set1_ps(x)))[0];
#endif
}

struct QuatPick {
  bool y_over_x, z_largest, positive;  // the original's three comparisons
};

// The quaternion of the rotation in m0..m2. The original computes the four candidates and picks one; here the pick
// comes first. False: a NaN, or a value the estimate's table does not cover.
FM_INLINE bool MatrixToQuat(V m0, V m1, V m2, V &out, QuatPick &pick) {
  const float a = m0[0], b = m1[1], c = m2[2];
  // p = (m12, m20, m01), n = (m21, m02, m10)
  const V p = FM_SHUF(FM_SHUF(m1, m2, 2, 4, 2, 4), m0, 0, 1, 5, 5);
  const V n = FM_SHUF(FM_SHUF(m2, m0, 1, 6, 1, 6), m1, 0, 1, 4, 4);
  const V d = p - n, s = p + n;
  const float trace = (a + b) + c;
  pick.y_over_x = b > a;
  pick.z_largest = c > a && c > b;
  pick.positive = trace > 0.0f;
  float u;
  V cand;
  if (pick.positive) {
    u = trace + 1.0f;
    cand = d;
    cand[3] = u;
  } else if (pick.z_largest) {
    u = ((c - a) - b) + 1.0f;
    cand = FM_SHUF(s, d, 1, 0, 0, 6);
    cand[2] = u;
  } else if (pick.y_over_x) {
    u = ((b - c) - a) + 1.0f;
    cand = FM_SHUF(s, d, 2, 2, 0, 5);
    cand[1] = u;
  } else {
    u = ((a - b) - c) + 1.0f;
    cand = FM_SHUF(s, d, 2, 2, 1, 4);
    cand[0] = u;
  }
  if (!(u >= 0x1p-126f && u <= 0x1.fffffep127f)) [[unlikely]] return false;
  const float e = RsqrtEstimate(u);
  const float t = Madd(u * 0.5f, e * e, -0.5f);  // one Newton step: e + e * -(u/2 e e - 1/2)
  const float r = Madd(e, -t, e);
  out = cand * Splat(r * 0.5f);
  return NoNan(out);
}

// p * q (the game's order), with the signs of zero of the original's negated forms.
FM_INLINE V QuatMul(V p, V q) {
  V r = Madd(Splat(q[3]), p, Splat(p[3]) * q);
  r = Madd(Yzx(p), Zxy(q), r);
  r = -Madd(Zxy(p), Yzx(q), -r);
  const V pq = p * q;
  const float hi = -Madd(p[2], q[2], -pq[3]), lo = Madd(p[0], q[0], pq[1]);
  r[3] = hi - lo;
  return r;
}

// sub_82296108(out r3, q r4)
template <class Ctx> FM_INLINE bool TryQuatToMatrix(Ctx &ctx, uint8_t *base) {
  VectorMode(ctx);
  const M3 m = QuatToMatrix(LoadV(base, ctx.r4.u32));
  if (!NoNan(m.r0 + m.r1 + m.r2)) [[unlikely]] return false;
  const uint32_t out = ctx.r3.u32;
  StoreV(base, out, m.r0);
  StoreV(base, out + 16, m.r1);
  StoreV(base, out + 32, m.r2);
  StoreV(base, out + 48, V{0.0f, 0.0f, 0.0f, 1.0f});
  ctx.r4.s64 = -2113929216;
  ctx.r5.s64 = 48;
  ctx.r6.s64 = 32;
  return true;
}

// The original leaves its comparisons in v28..v30 and a mask in v31, which the 360's calling convention does not
// name as scratch: kept.
template <class Ctx> FM_INLINE void LeavePick(Ctx &ctx, const QuatPick &pick) {
  const auto set = [](auto &v, bool on) {
    const uint32_t m = 0u - uint32_t(on);
    v.u32[0] = v.u32[1] = v.u32[2] = v.u32[3] = m;
  };
  set(ctx.v28, pick.y_over_x);
  set(ctx.v29, pick.z_largest);
  set(ctx.v30, pick.positive);
  ctx.v31.u32[0] = 0xFFFFFFFFu;
  ctx.v31.u32[1] = ctx.v31.u32[2] = ctx.v31.u32[3] = 0;
}

// sub_82295E28(out r3, m r4)
template <class Ctx> FM_INLINE bool TryMatrixToQuat(Ctx &ctx, uint8_t *base) {
  VectorMode(ctx);
  const uint32_t in = ctx.r4.u32;
  V q;
  QuatPick pick;
  if (!MatrixToQuat(LoadV(base, in), LoadV(base, in + 16), LoadV(base, in + 32), q, pick)) [[unlikely]] return false;
  StoreV(base, ctx.r3.u32, q);
  LeavePick(ctx, pick);
  constexpr int64_t k = -2113929216;
  ctx.r4.s64 = k + 7204;
  ctx.r5.s64 = k + 3776;
  ctx.r6.s64 = k + 3344;
  ctx.r7.s64 = k;
  ctx.r8.s64 = k;
  ctx.r9.s64 = k + 3792;
  ctx.r10.s64 = k;
  return true;
}

// -(x x - 1). The original rounds it to double and then to single; for every value the key can give, once is the same
// (all 2^17 of them checked by the test, and what they give put through again).
FM_INLINE float OneLessSquare(float x) { return -Fused(x, x, -1.0f); }

// sub_8292BA60(out r3, key r4, flag r5): a rotation packed in 43 bits (the key's top 48, less 5): the angle's cosine
// part in 17, two angles in 22 as n * n + k, four sign bits.
template <class Ctx> FM_INLINE bool TryUnpackKey(Ctx &ctx, uint8_t *base) {
  uint32_t ready;
  std::memcpy(&ready, base + 0x82C17C90u, 4);
  // the original copies the four constants below on its first calls; another rounding mode would change the scalar part
  if ((__builtin_bswap32(ready) & 15) != 15 || ctx.fpscr.guest_round != 0) [[unlikely]] return false;
  VectorMode(ctx);
  uint64_t raw;
  std::memcpy(&raw, base + ctx.r4.u32, 8);
  const uint64_t bits = uint64_t(int64_t(__builtin_bswap64(raw)) >> 16) & 0x7FFFFFFFFFFull;
  constexpr float kHalfPi = 0x1.921fb6p+0f;
  float w = float(int32_t(bits & 0x1FFFF)) * std::bit_cast<float>(0x37000040u);
  if (ctx.r5.u32 & 0xFF) w = OneLessSquare(w);
  const int32_t k = int32_t(bits >> 17) & 0x3FFFFF;
  const int32_t n = int32_t(__builtin_sqrtf(float(k)));
  const float phi = -Fused(float(n), std::bit_cast<float>(0x3A001002u), -1.0f) * kHalfPi;
  const float theta = n ? float(k - n * n) / float(2 * n) * kHalfPi : 0.0f;
  const float square = OneLessSquare(w);
  if (square < 0.0f) [[unlikely]] return false;  // the root of a negative: a NaN
  const float scale = __builtin_sqrtf(square);

  // sines of (-theta, pi/2 - theta, phi, phi - pi/2)
  const V x{-theta, kHalfPi - theta, phi, phi - kHalfPi};
  const V x2 = x * x, x3 = x * x2, x5 = x2 * x3, x7 = x2 * x5, x9 = x2 * x7;
  V y = Madd(x3, Splat(std::bit_cast<float>(0xBE2AAAA4u)), x);
  y = Madd(x5, Splat(std::bit_cast<float>(0x3C08873Eu)), y);
  y = Madd(x7, Splat(std::bit_cast<float>(0xB94FB21Fu)), y);
  y = Madd(x9, Splat(std::bit_cast<float>(0x362E9C14u)), y);
  const float cos_phi = -y[3];
  V r{cos_phi * y[1], y[2], -(cos_phi * y[0]), 0.0f};
  r = r * Splat(scale);
  r[3] = w;
  // bit 42 negates w and every component whose own bit (41, 40, 39) is clear; without it, those whose bit is set
  const uint32_t s = uint32_t(bits >> 39);  // x 4, y 2, z 1, w 8
  const uint32_t all = 0u - (s >> 3);
  const uint32_t f = s ^ all;
  const I sign{int32_t(f << 29 & 0x80000000u), int32_t(f << 30 & 0x80000000u), int32_t(f << 31), int32_t(all & 0x80000000u)};
  StoreV(base, ctx.r3.u32, (V)((I)r ^ sign));
  ctx.r4.s64 = int64_t(ctx.r1.s64) - 96;
  ctx.r5.s64 = int64_t(ctx.r1.s64) - 64;
  ctx.r8.u64 = bits;
  ctx.r9.s64 = int64_t(ctx.r1.s64) - 96;
  return true;
}

// Floats as integers in the same order (denormals apart, both zeros equal), whatever the flush mode.
FM_INLINE I Order(V v) {
  const I s = (I)v >> 31;
  return (((I)v & 0x7FFFFFFF) ^ s) - s;
}
FM_INLINE bool AnyOf3(I m) { return (m[0] | m[1] | m[2]) != 0; }

// sub_828B3F90(ray r3: origin, direction; box r4: min, max): 1 when the ray meets the box.
template <class Ctx> FM_INLINE bool TryRayBox(Ctx &ctx, uint8_t *base) {
  VectorMode(ctx);
  const V o = LoadV(base, ctx.r3.u32), dir = LoadV(base, ctx.r3.u32 + 16);
  const V lo = LoadV(base, ctx.r4.u32), hi = LoadV(base, ctx.r4.u32 + 16);
  const V to_lo = lo - o, to_hi = hi - o;
  constexpr V zero{};
  // nothing below can make a NaN or an infinity from values under 2^60
  V size = MaxV(MaxV(AbsV(to_lo), AbsV(to_hi)), AbsV(dir));
  size[3] = 0.0f;
  if (!(MaxLane(size) < 0x1p60f)) [[unlikely]] return false;
  // the origin in the box
  V outside = MaxV(to_lo, -to_hi);
  outside[3] = 0.0f;
  if (!(MaxLane(outside) > 0.0f)) {
    ctx.r3.s64 = 1;
    return true;
  }
  // no direction: the squared length, added up in the original's two orders
  const V sq = dir * dir;
  const V turned = FM_SHUF(dir, dir, 1, 2, 3, 0);
  const V part = Madd(turned, turned, sq);
  const V length = FM_SHUF(part, part, 2, 3, 0, 1) + part;
  const float longest = MaxLane(length);  // a NaN (in w) compares false, as there
  ctx.r3.s64 = 0;
  if (0x1.0c6f7ap-20f > longest) return true;
  // lanes the ray does not move in (w never counts): the origin must be between the planes
  I flat = sq < Splat(std::bit_cast<float>(0x3727C5ACu));
  flat[3] = 0;
  if (AnyOf3(flat) && AnyOf3(flat & ((Order(o) < Order(lo)) | (Order(o) > Order(hi))))) return true;
  flat[3] = -1;
  // Both planes behind the origin in a lane it moves in: the far distance is not positive, so the answer is no.
  const I dir_sign = (I)dir & int32_t(0x80000000u);
  const V ahead = MaxV((V)((I)to_lo ^ dir_sign), (V)((I)to_hi ^ dir_sign));
  if (AnyOf3((ahead <= zero) & ~flat)) return true;
  // 1 / dir: the 360's estimate and the original's two Newton steps
  const V one = Splat(1.0f);
  const V div = (V)(((I)dir & ~flat) | ((I)one & flat));
  V inv;
  {
    const auto est = [](float f) { return std::bit_cast<float>(rex::ppc::hw_est::EstimateReciprocal(std::bit_cast<uint32_t>(f))); };
    inv = V{est(div[0]), est(div[1]), est(div[2]), 1.0f};
  }
  inv = Madd(inv, -Madd(div, inv, -one), inv);
  inv = Madd(inv, -Madd(div, inv, -one), inv);
  const V t_lo = to_lo * inv, t_hi = to_hi * inv;
  const V first = (V)((I)MinV(t_lo, t_hi) & ~flat);                                       // 0 in the flat lanes
  const V last = (V)(((I)MaxV(t_lo, t_hi) & ~flat) | ((I)Splat(0x1.fffffep127f) & flat));  // FLT_MAX in them
  const float enter = MaxLane(MaxV(first, zero)), leave = -MaxLane(-last);
  ctx.r3.s64 = enter < leave;
  return true;
}

// sub_827A79F0(object r4, out r5, parent r6): the object's world matrix from its local one and its parent's: rows at
// out, transposed product with object + 64 at out + 64, scale at out + 128, rotation at out + 144.
template <class Ctx> FM_INLINE bool TryBoneMatrix(Ctx &ctx, uint8_t *base) {
  const uint32_t obj = ctx.r4.u32, out = ctx.r5.u32, parent = ctx.r6.u32;
  // The original reads object + 64 .. + 127 after its writes at out .. out + 159, everything else before them: reading it
  // all first is the same only when those two are apart.
  if (out - obj < 128 || obj - out < 96 || ((obj | out | parent) & 15)) [[unlikely]] return false;
  VectorMode(ctx);
  M3 local;
  V place;
  if (base[obj + 242]) {
    local = {LoadV(base, obj), LoadV(base, obj + 16), LoadV(base, obj + 32)};
    place = LoadV(base, obj + 48);
  } else if (base[obj + 243] & 1) {
    local = QuatToMatrix(QuatMul(LoadV(base, obj + 224), LoadV(base, obj + 160)));
    place = LoadV(base, obj + 128);
  } else {
    return false;
  }
  V turn;
  QuatPick pick;
  if (!MatrixToQuat(local.r0, local.r1, local.r2, turn, pick)) [[unlikely]] return false;
  turn = QuatMul(LoadV(base, parent + 144), turn);
  const M3 rot = QuatToMatrix(turn);
  const V scale = LoadV(base, parent + 128) * LoadV(base, obj + 192);
  const V r0 = rot.r0 * Splat(scale[0]), r1 = rot.r1 * Splat(scale[1]), r2 = rot.r2 * Splat(scale[2]);
  const V xz = Madd(LoadV(base, parent + 32), Splat(place[2]), LoadV(base, parent) * Splat(place[0]));
  const V yw = Madd(LoadV(base, parent + 48), Splat(place[3]), LoadV(base, parent + 16) * Splat(place[1]));
  const V r3 = xz + yw;
  const auto row = [&](uint32_t ea) {
    const V a = LoadV(base, ea);
    V t = r0 * Splat(a[0]);
    t = Madd(Splat(a[1]), r1, t);
    t = Madd(Splat(a[2]), r2, t);
    return Madd(Splat(a[3]), r3, t);
  };
  const V p0 = row(obj + 64), p1 = row(obj + 80), p2 = row(obj + 96), p3 = row(obj + 112);
  if (!NoNan((((r0 + r1) + (r2 + r3)) + ((p0 + p1) + (p2 + p3))) + (scale + turn))) [[unlikely]] return false;
  StoreV(base, out + 128, scale);
  StoreV(base, out + 144, turn);
  StoreV(base, out, r0);
  StoreV(base, out + 16, r1);
  StoreV(base, out + 32, r2);
  StoreV(base, out + 48, r3);
  const V a = FM_SHUF(p0, p2, 0, 4, 1, 5), b = FM_SHUF(p0, p2, 2, 6, 3, 7);
  const V c = FM_SHUF(p1, p3, 0, 4, 1, 5), d = FM_SHUF(p1, p3, 2, 6, 3, 7);
  StoreV(base, out + 64, FM_SHUF(a, c, 0, 4, 1, 5));
  StoreV(base, out + 80, FM_SHUF(a, c, 2, 6, 3, 7));
  StoreV(base, out + 96, FM_SHUF(b, d, 0, 4, 1, 5));
  StoreV(base, out + 112, FM_SHUF(b, d, 2, 6, 3, 7));
  LeavePick(ctx, pick);
  ctx.r3.s64 = ctx.r1.s64 - 368 + 224;
  return true;
}

#undef FM_SHUF
#undef FM_INLINE

}  // namespace fnxf_xiii::fight_math
