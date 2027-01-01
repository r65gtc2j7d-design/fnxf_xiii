// perf/exact-cpu (2026-12-29): three loops of the scene drawing whose recompiled form spends its time on nothing:
//  - sub_827E0E80 sorts a list into 4,096 buckets, then walks every bucket from the last to the first: nearly all are
//    empty, each costs a load, a compare and a branch. Here 16 at a time are tested.
//  - sub_8280E9B0 fills up to 16 texture slots from a vector of 36-byte entries, and checks the index against the
//    vector's size three times an entry, with a division each.
//  - sub_823DC388 hands the 16 slots to Direct3D, one call of 72 instructions each, most of them for an empty slot. Here
//    in one loop; only a slot whose old texture needs a command written goes through Direct3D's own function.
//
// Exact: the same guest reads that matter, the same guest writes in the same order, the same calls with the same
// arguments. A bucket is read again right before its use, so one filled by a call made for a later bucket is seen as the
// original sees it. An input the short form does not cover (an index outside its vector, a slot past the table) goes to
// the original before anything is written. tools/native_fight_math_test compares both.
#pragma once

#include <rex/ppc.h>

#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fnxf_xiii::scene_loops {

[[gnu::always_inline]] inline uint32_t Load(const uint8_t *base, uint32_t ea) {
  return __builtin_bswap32(*(const volatile uint32_t *)(base + ea));
}
[[gnu::always_inline]] inline void Card(uint8_t *base, uint32_t ea) {
#if !defined(REX_STORE_CARDS_OFF)
  base[ea >> 12] = 0;  // the page's store card (tools/store_cards.py)
#endif
}
[[gnu::always_inline]] inline void Store(uint8_t *base, uint32_t ea, uint32_t v) {
  *(volatile uint32_t *)(base + ea) = __builtin_bswap32(v);
  Card(base, ea);
}

// True when the 16 words at p are all zero.
[[gnu::always_inline]] inline bool Empty16(const uint8_t *p) {
#if defined(__aarch64__)
  const uint8x16x4_t v = vld1q_u8_x4(p);
  const uint8x16_t o = vorrq_u8(vorrq_u8(v.val[0], v.val[1]), vorrq_u8(v.val[2], v.val[3]));
  const uint64x2_t w = vreinterpretq_u64_u8(o);
  return (vgetq_lane_u64(w, 0) | vgetq_lane_u64(w, 1)) == 0;
#else
  uint64_t v[8], o = 0;
  std::memcpy(v, p, 64);
  for (uint64_t x : v) o |= x;
  return o == 0;
#endif
}

// clear, insert, draw: the game's memset, the function that files one entry and the one that draws one.
template <void (*clear)(PPCContext &, uint8_t *), void (*insert)(PPCContext &, uint8_t *), void (*draw)(PPCContext &, uint8_t *)>
bool TryBuckets(PPCContext &__restrict ctx, uint8_t *base) {
  const uint32_t self = ctx.r3.u32, list = ctx.r4.u32, index = ctx.r5.u32;
  const uint32_t first = Load(base, self + 32), count = uint32_t(int32_t(Load(base, self + 36) - first) >> 2);
  const uint32_t sp = ctx.r1.u32, frame = sp - 128;
  const uint64_t lr = ctx.lr;
  *(volatile uint32_t *)(base + frame) = __builtin_bswap32(sp);
  Store(base, self + 164, 0);
  if (index >= count) return true;
  ctx.r1.u32 = frame;
  ctx.r3.u64 = Load(base, self + 16);
  ctx.r4.u64 = 0;
  ctx.r5.u64 = 16384;
  Store(base, self + 48, Load(base, first + index * 4));
  ctx.lr = 0x827E0EF0;
  clear(ctx, base);
  for (uint32_t i = 0;; ++i) {
    const uint32_t begin = Load(base, list + 12);
    if (i >= uint32_t(int32_t(Load(base, list + 16) - begin) >> 2)) break;
    ctx.r3.u64 = self;
    ctx.r4.u64 = Load(base, begin + i * 4);
    ctx.lr = 0x827E0F20;
    insert(ctx, base);
  }
  for (int32_t at = 16384 - 64; at >= 0; at -= 64) {
    // Nothing is called between 16 buckets that are all empty: the original finds the same zeros.
    if (Empty16(base + uint32_t(Load(base, self + 16) + at))) continue;
    for (int32_t k = 60; k >= 0; k -= 4) {
      uint32_t e = Load(base, Load(base, self + 16) + at + k);
      while (e) {
        const uint32_t before = Load(base, e + 280), after = Load(base, e + 284);
        if (before) {
          ctx.r3.u64 = self;
          ctx.r4.u64 = before;
          ctx.lr = 0x827E0F68;
          draw(ctx, base);
        }
        ctx.r3.u64 = self;
        ctx.r4.u64 = e;
        ctx.lr = 0x827E0F74;
        draw(ctx, base);
        if (after) {
          ctx.r3.u64 = self;
          ctx.r4.u64 = after;
          ctx.lr = 0x827E0F88;
          draw(ctx, base);
        }
        e = Load(base, e + 288);
      }
    }
  }
  ctx.r1.u32 = sp;
  ctx.lr = lr;
  return true;
}

constexpr uint32_t kSlots = 0x82C0D368, kSlotCount = 16;  // {byte set, texture, 0, sampler} each

// What the original writes under the stack pointer: r30 and r31, which hold nothing of the caller's in this recompilation.
[[gnu::always_inline]] inline bool Frame(PPCContext &__restrict ctx, uint8_t *base) {
  *(volatile uint64_t *)(base + ctx.r1.u32 - 16) = 0;
  *(volatile uint64_t *)(base + ctx.r1.u32 - 8) = 0;
  return true;
}

inline bool TryFillSlots(PPCContext &__restrict ctx, uint8_t *base) {
  const uint32_t begin = Load(base, ctx.r3.u32 + 16), end = Load(base, ctx.r3.u32 + 20), textures = ctx.r4.u32;
  const int32_t bytes = int32_t(end - begin);
  if (bytes < 36) return Frame(ctx, base);  // no entry
  if (bytes > 36 * 64) return false;
  const uint32_t count = uint32_t(bytes) / 36;
  // Every slot inside the table, and the table apart from what is read: no store can change a later read.
  const auto apart = [](uint32_t a, uint32_t n) { return a + n <= kSlots || a >= kSlots + kSlotCount * 16; };
  if (!apart(begin, uint32_t(bytes)) || !apart(ctx.r3.u32, 24)) return false;
  for (uint32_t i = 0, e = begin; i < count; ++i, e += 36) {
    if (Load(base, e) >= kSlotCount) return false;
    if (textures && !apart(textures + Load(base, e + 32) * 4, 4)) return false;
  }
  for (uint32_t i = 0, e = begin; i < count; ++i, e += 36) {
    const uint32_t slot = kSlots + Load(base, e) * 16;
    const uint32_t texture = textures ? Load(base, textures + Load(base, e + 32) * 4) : Load(base, e + 28);
    const uint32_t sampler = Load(base, e + 8);
    *(volatile uint32_t *)(base + slot + 8) = 0;
    if (texture) {
      *(volatile uint32_t *)(base + slot + 4) = __builtin_bswap32(texture);
      *(volatile uint32_t *)(base + slot + 12) = __builtin_bswap32(sampler);
      *(volatile uint8_t *)(base + slot) = 1;
    } else {
      *(volatile uint8_t *)(base + slot) = 0;
      *(volatile uint32_t *)(base + slot + 4) = 0;
      *(volatile uint32_t *)(base + slot + 12) = 0;
    }
  }
  static_assert(kSlots >> 12 == (kSlots + kSlotCount * 16 - 1) >> 12);
  Card(base, kSlots);
  return Frame(ctx, base);
}

[[gnu::always_inline]] inline uint64_t Load64(const uint8_t *base, uint32_t ea) {
  return __builtin_bswap64(*(const volatile uint64_t *)(base + ea));
}
[[gnu::always_inline]] inline void Or64(uint8_t *base, uint32_t ea, uint64_t bits) {
  *(volatile uint64_t *)(base + ea) = __builtin_bswap64(Load64(base, ea) | bits);
  Card(base, ea);
}

constexpr uint32_t kDevice = 0x82C0D318;  // the pointer to the game's Direct3D device

// setTexture: Direct3D's function for one slot (device, slot, texture, r6, sampler, dirty bit).
template <void (*setTexture)(PPCContext &, uint8_t *)>
bool TryBindSlots(PPCContext &__restrict ctx, uint8_t *base) {
  const uint32_t declaration = ctx.r3.u32, sp = ctx.r1.u32, frame = sp - 128;
  const uint64_t lr = ctx.lr;
  *(volatile uint32_t *)(base + frame) = __builtin_bswap32(sp);
  ctx.r1.u32 = frame;
  for (uint32_t i = 0; i < kSlotCount; ++i) {
    const uint32_t entry = kSlots + i * 16;
    const uint32_t handle = Load(base, entry + 4), texture = handle ? handle + 32 : 0;
    const uint32_t extra = Load(base, entry + 8), sampler = Load(base, entry + 12), device = Load(base, kDevice);
    const uint64_t bit = 1ull << (63 - (32 + ((95 - i) * 21846 >> 16)));
    const uint32_t holder = device + (i + 3159) * 4, old = Load(base, holder);
    const uint32_t fence = old ? Load(base, device + 10908) : 0;
    if (old && !fence && (Load(base, device + 10912) & Load(base, old))) {
      ctx.r3.u64 = device;
      ctx.r4.u64 = i;
      ctx.r5.u64 = texture;
      ctx.r6.u64 = extra;
      ctx.r7.u64 = sampler;
      ctx.r8.u64 = bit;
      ctx.lr = 0x823DC3F4;
      setTexture(ctx, base);
      continue;
    }
    *(volatile uint32_t *)(base + frame - 144) = __builtin_bswap32(frame);  // the frame of the call that is not made
    if (texture) {
      const uint32_t at = Load(base, texture + 24) + extra, size = Load(base, texture + 28);
      Store(base, device + (17 - i + 222) * 8, (((at >> 20) + 512) & 0x1000) + (at & 0x1FFFFFFF));
      Store(base, device + (17 - i) * 8 + 1780, size - extra);
      Or64(base, device + 24, bit);
    }
    if (fence) Store(base, old + 8, fence);
    Store(base, holder, texture);
    base[device + i + 12704] = uint8_t(sampler >> 2);
    Card(base, device + i + 12704);
    if (sampler >> 2 && sampler >> 2 != base[device + i + 12008]) Or64(base, device + 16, 0x80000);
  }
  const uint32_t vertices = declaration ? Load(base, declaration + 4) : 0, device = Load(base, kDevice);
  Store(base, device + 11992, vertices);
  Or64(base, device + 16, 0x80000);
  ctx.r3.u64 = device;
  ctx.r4.u64 = vertices;
  ctx.r1.u32 = sp;
  ctx.lr = lr;
  return true;
}

}  // namespace fnxf_xiii::scene_loops
