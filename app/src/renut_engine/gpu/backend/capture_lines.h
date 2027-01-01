// perf/exact-cpu (2026-12-30, fnxf_xiii_renut_capture_lines): what a draw keeps of the device (backend/queued.cpp, CaptureDelta), written
// without a branch per line compared.
//
// About 260 draws a frame in a fight, and for each one 39 lines of the device are compared with those of the draw before: 3.4 % of the
// main thread (profile of version 24), 70 % of it in the compares. They went four lines at a time, each four with a reduction to a
// general register and a branch on it. About 5 lines of the 39 differ, now here, now there: such a branch is often guessed wrong, and
// it is known only once its eight loads are in.
// Here the 39 answers become the bits of one word, and only the lines that differ are gone through. They and the groups of constants
// are copied as whole lines in place, instead of through memcpy with a size it has to sort out each time.
//
// The delta is the same, byte for byte (sdk/tests/capture_lines_test.cpp, against the code it replaces).
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__) && !defined(FNXF_CAPTURE_LINES_TEST)
#include <arm_neon.h>
#endif

namespace renut::gpu::capture_lines {

// The device (queued.cpp checks these against its own): the float constants, by groups that the game marks; the rest by lines of
// 64 bytes, of which the render thread reads three spans.
constexpr uint32_t kVertexF = 0x780, kPixelF = 0x1780, kTail = 0x2780, kSize = 0x3258;
constexpr uint32_t kFetch = 0x480, kPackets = kTail, kPacketsEnd = 0x2A80, kBound = 0x2EC0;
constexpr uint32_t kLine = 64, kLines = 39, kLastBytes = kSize % kLine;  // the last line: 24 bytes of it
constexpr uint32_t kRoundSize = (kSize + kLine - 1) / kLine * kLine;

struct Header {  // DeltaHeader
  uint64_t chunks[2];
  uint64_t vs, ps;
};

// Where the k-th line is.
struct Places {
  uint16_t at[kLines];
};
constexpr Places MakePlaces() {
  Places p{};
  uint32_t k = 0;
  for (uint32_t at = kFetch; at < kVertexF; at += kLine)
    p.at[k++] = uint16_t(at);
  for (uint32_t at = kPackets; at < kPacketsEnd; at += kLine)
    p.at[k++] = uint16_t(at);
  for (uint32_t at = kBound; at < kSize; at += kLine)
    p.at[k++] = uint16_t(at);
  return p;
}
constexpr Places kPlaces = MakePlaces();
static_assert(kPlaces.at[11] == 0x740 && kPlaces.at[12] == 0x2780 && kPlaces.at[23] == 0x2A40 && kPlaces.at[24] == 0x2EC0 &&
              kPlaces.at[36] == 0x31C0 && kPlaces.at[38] == 0x3240);
// The numbers of the lines among all the device's (constants left out), as the header has them.
constexpr uint32_t kFetchNumber = kFetch / kLine, kPacketsNumber = kVertexF / kLine;
constexpr uint32_t kBoundNumber = kPacketsNumber + (kBound - kTail) / kLine;

#if defined(__aarch64__) || defined(FNXF_CAPTURE_LINES_TEST)

[[gnu::always_inline]] inline uint32x4_t LineDiff(const uint8_t *a, const uint8_t *b) {
  const uint8x16x4_t x = vld1q_u8_x4(a), y = vld1q_u8_x4(b);
  return vreinterpretq_u32_u8(vorrq_u8(vorrq_u8(veorq_u8(x.val[0], y.val[0]), veorq_u8(x.val[1], y.val[1])),
                                       vorrq_u8(veorq_u8(x.val[2], y.val[2]), veorq_u8(x.val[3], y.val[3]))));
}
// Bits 0 to 3: which of the four are not zero.
[[gnu::always_inline]] inline uint64_t FourBits(uint32x4_t d0, uint32x4_t d1, uint32x4_t d2, uint32x4_t d3) {
  static constexpr uint32_t kBits[4] = {1, 2, 4, 8};
  const uint32x4_t any = vpmaxq_u32(vpmaxq_u32(d0, d1), vpmaxq_u32(d2, d3));
  return vaddvq_u32(vandq_u32(vtstq_u32(any, any), vld1q_u32(kBits)));
}
// Bit k: the k-th line differs.
inline uint64_t Differ(const uint8_t *device, const uint8_t *shadow) {
  uint64_t lines = 0;
  for (uint32_t k = 0; k < 36; k += 4) {  // four lines in a row each time: 12 of each span
    const uint8_t *const a = device + kPlaces.at[k], *const b = shadow + kPlaces.at[k];
    lines |= FourBits(LineDiff(a, b), LineDiff(a + 64, b + 64), LineDiff(a + 128, b + 128), LineDiff(a + 192, b + 192)) << k;
  }
  const uint8_t *const a = device + kPlaces.at[36], *const b = shadow + kPlaces.at[36];
  const uint8x16_t last = vorrq_u8(veorq_u8(vld1q_u8(a + 128), vld1q_u8(b + 128)),
                                   vcombine_u8(veor_u8(vld1_u8(a + 144), vld1_u8(b + 144)), vdup_n_u8(0)));
  static_assert(kLastBytes == 24);
  return lines | FourBits(LineDiff(a, b), LineDiff(a + 64, b + 64), vreinterpretq_u32_u8(last), vdupq_n_u32(0)) << 36;
}

// The groups of constants the game marked (bit 63 - group), in order.
[[gnu::always_inline]] inline uint8_t *Groups(uint8_t *to, const uint8_t *from, uint64_t marked) {
  while (marked) {
    const uint32_t group = uint32_t(std::countl_zero(marked));
    vst1q_u8_x4(to, vld1q_u8_x4(from + group * kLine));
    to += kLine;
    marked &= ~(uint64_t(1) << 63 >> group);
  }
  return to;
}

// What differs between the device and `shadow` (kRoundSize bytes) goes to both `shadow` and `out` (kRoom bytes): the header, the lines,
// the groups. Returns the end of it. The last line is copied whole; what follows its 24 bytes in `out` is written over or not read.
constexpr size_t kRoom = sizeof(Header) + kSize + kLine;
inline uint8_t *Write(const uint8_t *device, uint8_t *shadow, uint64_t vs, uint64_t ps, uint8_t *out, uint32_t *count) {
  const uint64_t lines = Differ(device, shadow);
  uint8_t *to = out + sizeof(Header);
  uint32_t n = 0;
  for (uint64_t left = lines; left; left &= left - 1, ++n) {
    const uint32_t at = kPlaces.at[std::countr_zero(left)];
    const uint8x16x4_t line = vld1q_u8_x4(device + at);
    vst1q_u8_x4(shadow + at, line);
    vst1q_u8_x4(to, line);
    to += kLine;
  }
  to -= (lines >> (kLines - 1)) * (kLine - kLastBytes);
  to = Groups(to, device + kVertexF, vs);
  to = Groups(to, device + kPixelF, ps);
  const uint64_t head = lines & 0xFFFFFF, bound = lines >> 24;
  static_assert(kPacketsNumber == kFetchNumber + 12 && kBoundNumber < 64);
  const Header h{{head << kFetchNumber | bound << kBoundNumber, bound >> (64 - kBoundNumber)}, vs, ps};
  std::memcpy(out, &h, sizeof(h));
  *count = n;
  return to;
}

#endif

}  // namespace renut::gpu::capture_lines
