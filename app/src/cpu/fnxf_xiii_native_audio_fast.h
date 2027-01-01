// perf/exact-cpu (2026-12-28): the game audio mixer's hottest loops, faster, with the same output bits
// (fnxf_xiii_native_audio_fast; the console harness is tools/native_audio_test/).
//
// The state-variable filters (829C7260 one channel, 829C7310 two, 829C7178 any number). Each sample depends on the
// one before it, so what counts is the latency of the chain low -> high -> band -> low. The recompiled code computes a
// PowerPC single-precision operation in double and rounds the result, which puts two fcvt between every two
// operations. Here the chain runs in single precision, and the double computation of each step runs beside it, off the
// chain, only to compare: rounding twice (to double, then to single) can differ from rounding once in rare cases, and
// those are found, not assumed away. A block of samples is written out only when every step's result had the bits the
// original computation gives; by induction the whole block is then the original's. Otherwise (and when a NaN shows up)
// the block is done again by the original arithmetic. The subtraction needs no check: float(double(a) - double(b)) is
// the correctly rounded a - b (53 >= 2 * 24 + 2).
//
// The others (829C49D8 the stereo resampler, 829BFF28 stereo to six channels, 829BFA90 the general mix) only lose the
// trips of every value through the PowerPC context and the guest stack. A product or a sum of two singles rounded from
// double is the correctly rounded one, so those run in single precision; the fused ones stay in double. All three are
// reached through pointers only (no direct call in the game), so nothing reads their volatile registers after them.
#pragma once

#if defined(__aarch64__)
#include <arm_neon.h>

#include <cmath>
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>
#include <rex/ppc/intrinsics.h>

#include "fnxf_xiii_native_audio.h"

namespace fnxf_xiii::native_audio::fast {

// The game's constants 1/32768 and 1.0 (the console harness puts them elsewhere: its guest window is small).
#ifndef FNXF_XIII_AUDIO_PCM_SCALE
#define FNXF_XIII_AUDIO_PCM_SCALE (0x82160000u + 1724)
#define FNXF_XIII_AUDIO_ONE (0x82000000u + 7204)
#endif
#ifndef FNXF_XIII_AUDIO_COUNT_REDO
#define FNXF_XIII_AUDIO_COUNT_REDO() ((void)0)  // the harness counts the blocks done again
#endif

constexpr uint32_t kBlock = 32;  // frames checked, then written, at a time

inline float32x4_t Load4(const uint8_t *base, uint32_t ea) {
  return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(base + ea)));
}
inline float32x2_t Load2(const uint8_t *base, uint32_t ea) {
  return vreinterpret_f32_u8(vrev32_u8(vld1_u8(base + ea)));
}
inline void Store4(uint8_t *base, uint32_t ea, float32x4_t v) {
  vst1q_u8(base + ea, vrev32q_u8(vreinterpretq_u8_f32(v)));
}
inline void Store2(uint8_t *base, uint32_t ea, float32x2_t v) {
  vst1_u8(base + ea, vrev32_u8(vreinterpret_u8_f32(v)));
}
inline void StoreS(uint8_t *base, uint32_t ea, float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  u = __builtin_bswap32(u);
  std::memcpy(base + ea, &u, 4);
}
// the store cards of [ea, ea + bytes)
inline void Cards(uint8_t *base, uint32_t ea, uint32_t bytes) {
  for (uint32_t p = ea >> 12, e = (ea + bytes - 1) >> 12;; ++p) {
    base[p] = 0;
    if (p == e)
      break;
  }
}
// The differing bits of two singles, gathered in a vector register's first lane.
inline uint32x2_t Diff(float a, float b) {
  uint32x2_t r;
  asm("eor %0.8b, %1.8b, %2.8b" : "=w"(r) : "w"(a), "w"(b));
  return r;
}

enum Mode { kLow, kBand, kHigh, kNotch };
inline Mode ModeOf(int32_t m) { return m == 0 ? kLow : m == 1 ? kBand : m == 2 ? kHigh : kNotch; }

// One block of W channels (1, 2 or 4), n frames, x and y in host order; low and band are updated. False: a step's
// bits differ from the original computation's, or a NaN: the caller runs the block again, nothing was written.
template <Mode M> inline bool Block1(const float *x, float *y, uint32_t n, float f, float q, float &low_io, float &band_io) {
  float low = low_io, band = band_io;
  double low_d = low, band_d = band;
  const double fd = f, qd = q;
  uint32x2_t bad = vdup_n_u32(0);
  for (uint32_t i = 0; i < n; ++i) {
    const float h = x[i] - low;
    const float t = __builtin_fmaf(q, band, -h);  // t = -high
    const float b = __builtin_fmaf(-t, f, band);
    const float l = __builtin_fmaf(b, f, low);
    const double t_d = t, b_d = b, l_d = l;
    bad = vorr_u32(bad, Diff(t, float(__builtin_fma(qd, band_d, -double(h)))));
    bad = vorr_u32(bad, Diff(b, float(__builtin_fma(-t_d, fd, band_d))));
    bad = vorr_u32(bad, Diff(l, float(__builtin_fma(b_d, fd, low_d))));
    y[i] = M == kLow ? l : M == kBand ? b : M == kHigh ? -t : l - t;
    low = l, band = b, low_d = l_d, band_d = b_d;
  }
  if (vget_lane_u32(bad, 0) != 0 || low != low) {
    FNXF_XIII_AUDIO_COUNT_REDO();
    return false;
  }
  low_io = low, band_io = band;
  return true;
}

template <Mode M>
inline bool Block2(const float *x, float *y, uint32_t n, float f, float q, float32x2_t &low_io, float32x2_t &band_io) {
  float32x2_t low = low_io, band = band_io;
  float64x2_t low_d = vcvt_f64_f32(low), band_d = vcvt_f64_f32(band);
  const float64x2_t fd = vdupq_n_f64(f), qd = vdupq_n_f64(q);
  uint32x2_t bad = vdup_n_u32(0);
  const auto diff = [](float32x2_t a, float64x2_t b) {
    return veor_u32(vreinterpret_u32_f32(a), vreinterpret_u32_f32(vcvt_f32_f64(b)));
  };
  for (uint32_t i = 0; i < n; ++i) {
    const float32x2_t v = vld1_f32(x + 2 * i);
    // low - x is -(x - low) except that both give +0 when they are equal: the check below has the original's sign
    const float32x2_t t = vfma_n_f32(vsub_f32(low, v), band, q);
    const float32x2_t b = vfms_n_f32(band, t, f);
    const float32x2_t l = vfma_n_f32(low, b, f);
    const float64x2_t t_d = vcvt_f64_f32(t), b_d = vcvt_f64_f32(b), l_d = vcvt_f64_f32(l);
    const float64x2_t h_d = vcvt_f64_f32(vneg_f32(vsub_f32(v, low)));
    bad = vorr_u32(bad, diff(t, vfmaq_f64(h_d, band_d, qd)));
    bad = vorr_u32(bad, diff(b, vfmsq_f64(band_d, t_d, fd)));
    bad = vorr_u32(bad, diff(l, vfmaq_f64(low_d, b_d, fd)));
    vst1_f32(y + 2 * i, M == kLow ? l : M == kBand ? b : M == kHigh ? vneg_f32(t) : vsub_f32(l, t));
    low = l, band = b, low_d = l_d, band_d = b_d;
  }
  bad = vorr_u32(bad, vmvn_u32(vceq_f32(low, low)));
  if (vget_lane_u64(vreinterpret_u64_u32(bad), 0) != 0) {
    FNXF_XIII_AUDIO_COUNT_REDO();
    return false;
  }
  low_io = low, band_io = band;
  return true;
}

template <Mode M>
inline bool Block4(const float *x, float *y, uint32_t n, float f, float q, float32x4_t &low_io, float32x4_t &band_io) {
  float32x4_t low = low_io, band = band_io;
  const float64x2_t fd = vdupq_n_f64(f), qd = vdupq_n_f64(q);
  uint32x4_t bad = vdupq_n_u32(0);
  const auto lo = [](float32x4_t a) { return vcvt_f64_f32(vget_low_f32(a)); };
  const auto hi = [](float32x4_t a) { return vcvt_high_f64_f32(a); };
  const auto diff = [](float32x4_t a, float64x2_t l, float64x2_t h) {
    return veorq_u32(vreinterpretq_u32_f32(a), vreinterpretq_u32_f32(vcvt_high_f32_f64(vcvt_f32_f64(l), h)));
  };
  float64x2_t ll = lo(low), lh = hi(low), bl = lo(band), bh = hi(band);
  for (uint32_t i = 0; i < n; ++i) {
    const float32x4_t v = vld1q_f32(x + 4 * i);
    const float32x4_t t = vfmaq_n_f32(vsubq_f32(low, v), band, q);
    const float32x4_t b = vfmsq_n_f32(band, t, f);
    const float32x4_t l = vfmaq_n_f32(low, b, f);
    const float32x4_t h = vnegq_f32(vsubq_f32(v, low));
    const float64x2_t tl = lo(t), th = hi(t), nbl = lo(b), nbh = hi(b), nll = lo(l), nlh = hi(l);
    bad = vorrq_u32(bad, diff(t, vfmaq_f64(lo(h), bl, qd), vfmaq_f64(hi(h), bh, qd)));
    bad = vorrq_u32(bad, diff(b, vfmsq_f64(bl, tl, fd), vfmsq_f64(bh, th, fd)));
    bad = vorrq_u32(bad, diff(l, vfmaq_f64(ll, nbl, fd), vfmaq_f64(lh, nbh, fd)));
    vst1q_f32(y + 4 * i, M == kLow ? l : M == kBand ? b : M == kHigh ? vnegq_f32(t) : vsubq_f32(l, t));
    low = l, band = b, ll = nll, lh = nlh, bl = nbl, bh = nbh;
  }
  bad = vorrq_u32(bad, vmvnq_u32(vceqq_f32(low, low)));
  if (vmaxvq_u32(bad) != 0) {
    FNXF_XIII_AUDIO_COUNT_REDO();
    return false;
  }
  low_io = low, band_io = band;
  return true;
}

#define FNXF_XIII_BY_MODE(mode, call) \
  ((mode) == kLow ? call<kLow> : (mode) == kBand ? call<kBand> : (mode) == kHigh ? call<kHigh> : call<kNotch>)

// Reading a block of inputs before writing its outputs gives what sample by sample gives, unless an output lands on
// an input still to be read.
inline bool InputsSafe(uint32_t in, uint32_t out, uint64_t bytes) {
  return out <= in || uint64_t(out) >= uint64_t(in) + bytes;
}
inline bool Overlap(uint32_t a, uint64_t an, uint32_t b, uint64_t bn) {
  return uint64_t(a) < uint64_t(b) + bn && uint64_t(b) < uint64_t(a) + an;
}

// -------------------------------------------------------------------------------- 829C7260, one channel
// One block (n <= kBlock) from in to out. False: nothing done.
inline bool Mono(uint8_t *base, uint32_t in, uint32_t out, uint32_t n, Mode mode, float f, float q, float &low, float &band) {
  float x[kBlock], y[kBlock];
  uint32_t i = 0;
  for (; i + 4 <= n; i += 4)
    vst1q_f32(x + i, Load4(base, in + 4 * i));
  for (; i < n; ++i)
    x[i] = LoadF(base, in + 4 * i);
  if (!FNXF_XIII_BY_MODE(mode, Block1)(x, y, n, f, q, low, band))
    return false;
  for (i = 0; i + 4 <= n; i += 4)
    Store4(base, out + 4 * i, vld1q_f32(y + i));
  for (; i < n; ++i)
    StoreS(base, out + 4 * i, y[i]);
  Cards(base, out, 4 * n);
  return true;
}

// FilterMono's blocks: up to the first one that fails, never the last sample.
struct MonoBlocks {
  uint32_t operator()(uint8_t *base, uint32_t in, uint32_t out, uint32_t n, int32_t mode, float f, float q, double &low_d,
                      double &band_d) const {
    if (n < 2 || !InputsSafe(in, out, uint64_t(n) * 4))
      return 0;
    float low = float(low_d), band = float(band_d);
    uint32_t i = 0;
    while (n - i > 1) {
      const uint32_t k = n - i - 1 < kBlock ? n - i - 1 : kBlock;
      if (!Mono(base, in + 4 * i, out + 4 * i, k, ModeOf(mode), f, q, low, band))
        break;
      i += k;
    }
    if (i != 0)
      low_d = low, band_d = band;
    return i;
  }
};

// -------------------------------------------------------------------------------- W channels of a frame of `stride` bytes
inline bool Pair(uint8_t *base, uint32_t in, uint32_t out, uint32_t stride, uint32_t n, Mode mode, float f, float q,
                 float32x2_t &low, float32x2_t &band) {
  float x[2 * kBlock], y[2 * kBlock];
  for (uint32_t i = 0; i < n; ++i)
    vst1_f32(x + 2 * i, Load2(base, in + stride * i));
  if (!FNXF_XIII_BY_MODE(mode, Block2)(x, y, n, f, q, low, band))
    return false;
  for (uint32_t i = 0; i < n; ++i)
    Store2(base, out + stride * i, vld1_f32(y + 2 * i));
  Cards(base, out, stride * (n - 1) + 8);
  return true;
}
inline bool Quad(uint8_t *base, uint32_t in, uint32_t out, uint32_t stride, uint32_t n, Mode mode, float f, float q,
                 float32x4_t &low, float32x4_t &band) {
  float x[4 * kBlock], y[4 * kBlock];
  for (uint32_t i = 0; i < n; ++i)
    vst1q_f32(x + 4 * i, Load4(base, in + stride * i));
  if (!FNXF_XIII_BY_MODE(mode, Block4)(x, y, n, f, q, low, band))
    return false;
  for (uint32_t i = 0; i < n; ++i)
    Store4(base, out + stride * i, vld1q_f32(y + 4 * i));
  Cards(base, out, stride * (n - 1) + 16);
  return true;
}
inline bool Single(uint8_t *base, uint32_t in, uint32_t out, uint32_t stride, uint32_t n, Mode mode, float f, float q,
                   float &low, float &band) {
  float x[kBlock], y[kBlock];
  for (uint32_t i = 0; i < n; ++i)
    x[i] = LoadF(base, in + stride * i);
  if (!FNXF_XIII_BY_MODE(mode, Block1)(x, y, n, f, q, low, band))
    return false;
  for (uint32_t i = 0; i < n; ++i)
    StoreS(base, out + stride * i, y[i]);
  Cards(base, out, stride * (n - 1) + 4);
  return true;
}

// The original arithmetic for one channel of a block (the forms of FilterInterleaved, native_audio.h).
inline void Slow(uint8_t *base, uint32_t in, uint32_t out, uint32_t stride, uint32_t n, Mode mode, float f, float q,
                 float &low, float &band) {
  const double fd = ToD(f), qd = ToD(q);
  for (uint32_t i = 0; i < n; ++i) {
    const double h = ToD(FsubS(LoadF(base, in + stride * i), low));
    const double hi = ToD(FnegS(ToS(Fnmsub(ToD(band), qd, h))));
    const double b = ToD(ToS(Fmadd(hi, fd, ToD(band))));
    const double l = ToD(ToS(Fmadd(b, fd, ToD(low))));
    band = ToS(b), low = ToS(l);
    StoreF(base, out + stride * i, mode == kLow ? l : mode == kBand ? b : mode == kHigh ? hi : ToD(ToS(FaddD(l, hi))));
  }
}

// `frames` frames of `channels` interleaved channels, the states in guest memory (one low and one band per channel).
inline void Channels(uint8_t *base, uint32_t in, uint32_t out, uint32_t low_p, uint32_t band_p, uint32_t channels,
                     uint32_t frames, Mode mode, float f, float q) {
  const uint32_t stride = channels * 4;
  uint32_t c = 0;
  for (; c + 4 <= channels; c += 4) {
    float32x4_t low = Load4(base, low_p + 4 * c), band = Load4(base, band_p + 4 * c);
    for (uint32_t i = 0; i < frames;) {
      const uint32_t n = frames - i < kBlock ? frames - i : kBlock;
      if (!Quad(base, in + 4 * c + stride * i, out + 4 * c + stride * i, stride, n, mode, f, q, low, band)) {
        float l[4], b[4];
        vst1q_f32(l, low), vst1q_f32(b, band);
        for (uint32_t k = 0; k < 4; ++k)
          Slow(base, in + 4 * (c + k) + stride * i, out + 4 * (c + k) + stride * i, stride, n, mode, f, q, l[k], b[k]);
        low = vld1q_f32(l), band = vld1q_f32(b);
      }
      i += n;
    }
    Store4(base, low_p + 4 * c, low), Store4(base, band_p + 4 * c, band);
  }
  for (; c + 2 <= channels; c += 2) {
    float32x2_t low = Load2(base, low_p + 4 * c), band = Load2(base, band_p + 4 * c);
    for (uint32_t i = 0; i < frames;) {
      const uint32_t n = frames - i < kBlock ? frames - i : kBlock;
      if (!Pair(base, in + 4 * c + stride * i, out + 4 * c + stride * i, stride, n, mode, f, q, low, band)) {
        float l[2], b[2];
        vst1_f32(l, low), vst1_f32(b, band);
        for (uint32_t k = 0; k < 2; ++k)
          Slow(base, in + 4 * (c + k) + stride * i, out + 4 * (c + k) + stride * i, stride, n, mode, f, q, l[k], b[k]);
        low = vld1_f32(l), band = vld1_f32(b);
      }
      i += n;
    }
    Store2(base, low_p + 4 * c, low), Store2(base, band_p + 4 * c, band);
  }
  if (c < channels) {
    float low = LoadF(base, low_p + 4 * c), band = LoadF(base, band_p + 4 * c);
    for (uint32_t i = 0; i < frames;) {
      const uint32_t n = frames - i < kBlock ? frames - i : kBlock;
      if (!Single(base, in + 4 * c + stride * i, out + 4 * c + stride * i, stride, n, mode, f, q, low, band))
        Slow(base, in + 4 * c + stride * i, out + 4 * c + stride * i, stride, n, mode, f, q, low, band);
      i += n;
    }
    StoreS(base, low_p + 4 * c, low), StoreS(base, band_p + 4 * c, band);
  }
  Cards(base, low_p, stride), Cards(base, band_p, stride);
}

// FilterInterleaved's blocks: every frame but the last. Channel after channel, not frame after frame as the original:
// only when nothing overlaps (the output may be the input).
struct InterleavedBlocks {
  uint32_t operator()(uint8_t *base, uint32_t in, uint32_t out, uint32_t low, uint32_t band, uint32_t channels,
                      uint32_t frames, int32_t mode, float f, float q) const {
    if (frames < 2 || channels == 0 || channels > 64)
      return 0;
    const uint64_t bytes = uint64_t(channels) * frames * 4, state = uint64_t(channels) * 4;
    if ((in != out && Overlap(in, bytes, out, bytes)) || Overlap(low, state, band, state) || Overlap(low, state, in, bytes) ||
        Overlap(low, state, out, bytes) || Overlap(band, state, in, bytes) || Overlap(band, state, out, bytes))
      return 0;
    Channels(base, in, out, low, band, channels, frames - 1, ModeOf(mode), f, q);
    return frames - 1;
  }
};

// -------------------------------------------------------------------------------- 829C7310, two channels
// The fields of 829C7260's structure; [r3+16] counts the samples of both channels.
template <class Ctx> void FilterStereo(Ctx &ctx, uint8_t *base) {
  const uint32_t s = ctx.r3.u32;
  const uint32_t f_bits = LoadU(base, s + 28), q_bits = LoadU(base, s + 32);
  const uint32_t low_p = LoadU(base, s + 8), band_p = LoadU(base, s + 12), total = LoadU(base, s + 16);
  ctx.fpscr.disableFlushMode();
  const double fd = AsFloat(f_bits), qd = AsFloat(q_bits);
  uint32_t in = LoadU(base, s + 0);
  double low0 = LoadF(base, low_p);
  const uint32_t out0 = LoadU(base, s + 4);
  double band0 = LoadF(base, band_p), low1 = LoadF(base, low_p + 4);
  const uint32_t raw_mode = LoadU(base, s + 24);
  double band1 = LoadF(base, band_p + 4);
  uint64_t r9 = out0;
  uint32_t out = out0;
  if (total != 0) {
    uint32_t frames = ((total - 1) >> 1) + 1;
    const Mode mode = ModeOf(int32_t(raw_mode));
    r9 = uint64_t(in) - uint64_t(out0);
    ctx.r8.s64 = 12;
    // every block but the last frame, which leaves the registers as the original does
    if (frames > 1 && InputsSafe(in, out, uint64_t(frames) * 8)) {
      float32x2_t low = vset_lane_f32(float(low1), vdup_n_f32(float(low0)), 1);
      float32x2_t band = vset_lane_f32(float(band1), vdup_n_f32(float(band0)), 1);
      while (frames > 1) {
        const uint32_t n = frames - 1 < kBlock ? frames - 1 : kBlock;
        if (!Pair(base, in, out, 8, n, mode, AsFloat(f_bits), AsFloat(q_bits), low, band))
          break;  // the rest by the original arithmetic
        in += 8 * n, out += 8 * n, frames -= n;
      }
      low0 = vget_lane_f32(low, 0), low1 = vget_lane_f32(low, 1);
      band0 = vget_lane_f32(band, 0), band1 = vget_lane_f32(band, 1);
    }
    for (; frames != 0; --frames, in += 8, out += 8) {
      const double x0 = LoadF(base, in), x1 = LoadF(base, uint32_t(r9) + out + 4);
      const double h0 = ToD(ToS(FsubD(x0, low0))), h1 = ToD(ToS(FsubD(x1, low1)));
      const double t0 = Fnmsub(qd, band0, h0), t1 = Fnmsub(qd, band1, h1);  // the operand order of the Switch build
      double g0 = ToD(ToS(t0 != t0 ? t0 : -t0)), g1 = ToD(ToS(t1 != t1 ? t1 : -t1));
      band0 = ToD(ToS(Fmadd(fd, g0, band0)));
      band1 = ToD(ToS(Fmadd(fd, g1, band1)));
      low0 = ToD(ToS(Fmadd(fd, band0, low0)));
      low1 = ToD(ToS(Fmadd(fd, band1, low1)));
      double y0 = low0, y1 = low1;
      if (mode == kBand)
        y0 = band0, y1 = band1;
      else if (mode == kHigh)
        y0 = g0, y1 = g1;
      else if (mode == kNotch)
        y0 = g0 = double(float(low0 + g0)), y1 = g1 = double(float(low1 + g1));
      StoreF(base, out, y0);
      StoreF(base, out + 4, y1);
      if (frames == 1)
        ctx.f6.f64 = h0, ctx.f5.f64 = h1, ctx.f9.f64 = g0, ctx.f8.f64 = g1;
    }
  }
  StoreF(base, low_p, low0);
  StoreF(base, low_p + 4, low1);
  StoreF(base, band_p, band0);
  StoreF(base, band_p + 4, band1);
  ctx.r5.u64 = band_p, ctx.r6.u64 = low_p, ctx.r7.u64 = raw_mode, ctx.r9.u64 = r9, ctx.r10.u64 = in;
  ctx.f7.f64 = qd, ctx.f10.f64 = low1, ctx.f11.f64 = low0, ctx.f12.f64 = band1, ctx.f13.f64 = band0;
}

// -------------------------------------------------------------------------------- 829C49D8, the stereo resampler
// 16-bit stereo input, linear interpolation, singles out. [r3+0] input, [r3+4] output, [r3+8] history (its last two
// samples at +8), [r3+12] phase, [r3+16] step, [r3+24] input samples, [r3+28] output samples, [r3+36] position.
template <class Ctx> void ResampleStereo16(Ctx &ctx, uint8_t *base) {
  const uint32_t s = ctx.r3.u32;
  const uint32_t src = LoadU(base, s + 0), dst = LoadU(base, s + 4), hist = LoadU(base, s + 8) + 16;
  const uint32_t count = LoadU(base, s + 24), want = LoadU(base, s + 28);
  ctx.fpscr.disableFlushMode();
  const float step = LoadF(base, s + 16);
  float phase = LoadF(base, s + 12);
  uint32_t pos = LoadU(base, s + 36);
  const int32_t whole = int32_t(uint32_t(rex::ppc::fctiwz(double(step))));
  const float frac = step - float(whole);
  const float scale = LoadF(base, FNXF_XIII_AUDIO_PCM_SCALE);
  const float one = LoadF(base, FNXF_XIII_AUDIO_ONE);
  const uint32_t advance = uint32_t(whole) << 1;
  const auto pcm = [base](uint32_t ea) {
    uint16_t u;
    std::memcpy(&u, base + ea, 2);
    return float(int16_t(__builtin_bswap16(u)));
  };
  const auto next = [&] {
    // the phase stays below one: one step back at most in practice, any number as in the original
    pos += advance;
    const float p = phase + frac, back = p - one;
    const bool over = !(p < one);
    phase = over ? back : p;
    pos += over ? 2u : 0u;
    while (over && !(phase < one)) {
      phase = phase - one;
      pos += 2;
    }
  };
  if (count != 0) {
    const float r = pcm(src + 2) * scale, l = pcm(src) * scale;
    StoreF(base, hist + 4, r);
    StoreF(base, hist, l);
  }
  uint32_t done = 0, out = dst;
  while (int32_t(pos) < 2 && done < want) {  // the first ones start in the history
    const uint32_t a = hist + (pos << 2);
    const float l0 = LoadF(base, a - 8), r0 = LoadF(base, a - 4), l1 = LoadF(base, a), r1 = LoadF(base, a + 4);
    StoreF(base, out, double(float(std::fma(double(l1 - l0), double(phase), double(l0)))));
    StoreF(base, out + 4, double(float(std::fma(double(r1 - r0), double(phase), double(r0)))));
    next();
    done += 2, out += 8;
  }
  while (done < want) {
    const int16x4_t raw = vreinterpret_s16_u8(vrev16_u8(vld1_u8(base + uint32_t(src + ((pos - 2) << 1)))));
    const int32x4_t v = vmovl_s16(raw);
    const int32x2_t s0 = vget_low_s32(v), s1 = vget_high_s32(v);
    const float64x2_t a = vcvt_f64_f32(vcvt_f32_s32(s0)), d = vcvt_f64_f32(vcvt_f32_s32(vsub_s32(s1, s0)));
    const float32x2_t y = vmul_n_f32(vcvt_f32_f64(vfmaq_n_f64(a, d, double(phase))), scale);
    Store2(base, out, y);
    base[out >> 12] = 0;
    base[(out + 4) >> 12] = 0;
    next();
    done += 2, out += 8;
  }
  if (int32_t(pos) < int32_t(count - 2))
    pos = count - 2;
  StoreS(base, s + 12, phase);
  const uint32_t rest = pos - count;
  {
    const uint32_t be = __builtin_bswap32(rest);
    std::memcpy(base + (s + 36), &be, 4);
  }
  Cards(base, s + 12, 28);
  // the two samples before the next position, kept as the next call's history
  int32_t i = int32_t(rest - 2);
  const int32_t first = int32_t(0u - count);
  for (; i < first; ++i)
    StoreF(base, hist + (uint32_t(i) << 2), ToD(LoadF(base, hist + ((uint32_t(i) + count) << 2))));
  for (; i < 0; ++i)
    StoreF(base, hist + (uint32_t(i) << 2), pcm(src + ((uint32_t(i) + count) << 1)) * scale);
}

// -------------------------------------------------------------------------------- 829BFF28, stereo to six channels
// [r3+0] input, [r3+4] output, [r3+8] the 6 x 2 gains, [r3+12] their change per frame or 0, [r3+20] input samples,
// [r3+32] add to the output.
template <bool Ramp, bool Add>
inline void Mix2To6Loop(uint8_t *base, uint32_t in, uint32_t out, uint32_t frames, const float *gain, const float *change) {
  float32x4x2_t g = vld2q_f32(gain);       // left's and right's gains of outputs 0-3
  float32x2x2_t h = vld2_f32(gain + 8);    // of 4 and 5
  const float32x4x2_t dg = vld2q_f32(change);
  const float32x2x2_t dh = vld2_f32(change + 8);
  float64x2_t r01 = vcvt_f64_f32(vget_low_f32(g.val[1])), r23 = vcvt_high_f64_f32(g.val[1]), r45 = vcvt_f64_f32(h.val[1]);
  for (; frames != 0; --frames, in += 8, out += 24) {
    const float32x2_t x = Load2(base, in);
    const float64x2_t right = vdupq_lane_f64(vget_high_f64(vcvt_f64_f32(x)), 0);
    const float32x4_t a = vmulq_lane_f32(g.val[0], x, 0);
    const float32x2_t b = vmul_lane_f32(h.val[0], x, 0);
    float32x4_t y = vcvt_high_f32_f64(vcvt_f32_f64(vfmaq_f64(vcvt_f64_f32(vget_low_f32(a)), r01, right)),
                                      vfmaq_f64(vcvt_high_f64_f32(a), r23, right));
    float32x2_t z = vcvt_f32_f64(vfmaq_f64(vcvt_f64_f32(b), r45, right));
    if constexpr (Add) {
      y = vaddq_f32(y, Load4(base, out));
      z = vadd_f32(z, Load2(base, out + 16));
    }
    Store4(base, out, y);
    Store2(base, out + 16, z);
    base[out >> 12] = 0;
    base[(out + 20) >> 12] = 0;
    if constexpr (Ramp) {
      g.val[0] = vaddq_f32(dg.val[0], g.val[0]);
      g.val[1] = vaddq_f32(dg.val[1], g.val[1]);
      h.val[0] = vadd_f32(dh.val[0], h.val[0]);
      h.val[1] = vadd_f32(dh.val[1], h.val[1]);
      r01 = vcvt_f64_f32(vget_low_f32(g.val[1])), r23 = vcvt_high_f64_f32(g.val[1]), r45 = vcvt_f64_f32(h.val[1]);
    }
  }
}
template <class Ctx> void Mix2To6(Ctx &ctx, uint8_t *base) {
  const uint32_t s = ctx.r3.u32;
  const uint32_t gains = LoadU(base, s + 8), changes = LoadU(base, s + 12), in = LoadU(base, s + 0), out = LoadU(base, s + 4);
  const uint32_t count = LoadU(base, s + 20);
  const bool add = LoadU(base, s + 32) != 0;
  ctx.fpscr.disableFlushMode();
  float g[12], d[12] = {};
  for (uint32_t i = 0; i < 12; i += 4)
    vst1q_f32(g + i, Load4(base, gains + 4 * i));
  if (changes != 0)
    for (uint32_t i = 0; i < 12; i += 4)
      vst1q_f32(d + i, Load4(base, changes + 4 * i));
  if (count == 0)
    return;
  const uint32_t frames = ((count - 1) >> 1) + 1;
  if (changes != 0)
    add ? Mix2To6Loop<true, true>(base, in, out, frames, g, d) : Mix2To6Loop<true, false>(base, in, out, frames, g, d);
  else
    add ? Mix2To6Loop<false, true>(base, in, out, frames, g, d) : Mix2To6Loop<false, false>(base, in, out, frames, g, d);
}

// -------------------------------------------------------------------------------- 829BFA90, the general mix
// [r3+0] input, [r3+4] output, [r3+8] gains (a row of input channels per output channel), [r3+12] their change per
// frame or 0, [r3+20] input samples, [r3+24] input channels, [r3+28] output channels, [r3+32] add to the output,
// [r3+36] one to one: every sample by the first gain.
template <class Ctx> void Mix(Ctx &ctx, uint8_t *base) {
  const uint32_t s = ctx.r3.u32;
  const bool one_to_one = LoadU(base, s + 36) != 0, add = LoadU(base, s + 32) != 0;
  uint32_t in = LoadU(base, s + 0), out = LoadU(base, s + 4);
  const uint32_t gains = LoadU(base, s + 8), changes = LoadU(base, s + 12);
  const uint32_t ins = one_to_one ? 1 : LoadU(base, s + 24), outs = one_to_one ? 1 : LoadU(base, s + 28);
  const uint32_t frames = ins ? LoadU(base, s + 20) / ins : 0;
  if (frames == 0 || outs == 0)
    return;
  ctx.fpscr.disableFlushMode();
  uint32_t k = 0;
  if (ins == 1 && outs == 1 && !Overlap(gains, 4, out, uint64_t(frames) * 4) &&
      !(changes != 0 && Overlap(changes, 4, out, uint64_t(frames) * 4)) && InputsSafe(in, out, uint64_t(frames) * 4)) {
    const float gain = LoadF(base, gains);
    const float change = changes != 0 ? LoadF(base, changes) : 0.0f;
    const float64x2_t gd = vdupq_n_f64(gain);
    for (; k + 4 <= frames; k += 4) {
      float32x4_t g = vdupq_n_f32(gain);
      if (changes != 0) {
        const uint32_t idx[4] = {k, k + 1, k + 2, k + 3};
        const float32x4_t t = vcvtq_f32_u32(vld1q_u32(idx));
        g = vcvt_high_f32_f64(vcvt_f32_f64(vfmaq_n_f64(gd, vcvt_f64_f32(vget_low_f32(t)), double(change))),
                              vfmaq_n_f64(gd, vcvt_high_f64_f32(t), double(change)));
      }
      float32x4_t y = vmulq_f32(Load4(base, in + 4 * k), g);
      if (add)
        y = vaddq_f32(y, Load4(base, out + 4 * k));
      Store4(base, out + 4 * k, y);
      base[(out + 4 * k) >> 12] = 0;
      base[(out + 4 * k + 12) >> 12] = 0;
    }
    in += 4 * k, out += 4 * k;
  }
  for (; k < frames; ++k, in += ins * 4, out += outs * 4) {
    const float x0 = LoadF(base, in);
    const double t = double(float(double(k)));
    uint32_t g = gains, d = changes;
    for (uint32_t o = 0; o < outs; ++o) {
      float y;
      if (changes == 0) {
        y = LoadF(base, g) * x0;
        for (uint32_t i = 1; i < ins; ++i)
          y = float(std::fma(double(LoadF(base, in + 4 * i)), double(LoadF(base, g + 4 * i)), double(y)));
      } else {
        y = float(std::fma(double(LoadF(base, d)), t, double(LoadF(base, g)))) * x0;
        for (uint32_t i = 1; i < ins; ++i) {
          const float w = float(std::fma(double(LoadF(base, d + 4 * i)), t, double(LoadF(base, g + 4 * i))));
          y = float(std::fma(double(w), double(LoadF(base, in + 4 * i)), double(y)));
        }
      }
      if (add)
        y = LoadF(base, out + 4 * o) + y;
      StoreS(base, out + 4 * o, y);
      base[(out + 4 * o) >> 12] = 0;
      g += ins * 4, d += ins * 4;
    }
  }
}

}  // namespace fnxf_xiii::native_audio::fast
#endif  // __aarch64__
