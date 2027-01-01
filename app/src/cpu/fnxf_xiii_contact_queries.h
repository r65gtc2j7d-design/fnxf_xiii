// perf/exact-cpu (2026-12-30): "does this body touch anything here?", answered by several threads at once when the answer is no.
//
// The characters move in small steps, and before each the game asks its physics for what the character's body touches there (57 to 62 times
// a frame in a fight). Each time it holds the lock of the whole physics world, 7 us on average, and four threads ask at the same time: in
// a fight recorded on the console (30 frames of 24.2 ms) the main thread waits 0.62 ms a frame for that lock in this level of jobs, the
// other three 2.03 ms together, and up to 1.7 and 5.5 ms in the frames of 29 to 31 ms.
//
// Nearly every answer is "nothing": 229 of the 233 questions of the four frames recorded in full find no shape that passes the filters, so
// none of the exact tests runs. Such a question reads the world and writes, outside its thread's stack:
//   - the place of the body's own shapes (their matrix and bounds), which nothing but the exact tests reads;
//   - a counter it puts back, the top of a scratch area it puts back, a block for the results taken from a pool and given back.
// So two of them do not depend on each other. Here the body is placed with the game's own functions, and the tree of the world is walked
// under a lock that lets the readers in together and keeps every holder of the game's lock out (fnxf_xiii_shared_door.h). At the first shape
// that passes the filters, all of it is left and the game's own code runs under the game's lock, as before: it writes the same places again.
//
// The same as one of the orders the game's threads could have had: each question is alone with the world's writers, and two questions
// side by side write different places (each its own body's) and read nothing the other writes.
// sdk/tests/contact_queries_test.cpp runs this header against the game's code, on worlds made at random.
#pragma once

#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace fnxf_xiii::contact_queries {

// The game's functions a question needs, handed over by the generated code (tools/contact_queries.py): the app's sources do not name them.
template <class Ctx>
struct Calls {
  void (*layers)(Ctx &__restrict, uint8_t *);                                    // r3 where, r4 the controller, r5 the body: what it collides with
  uint64_t (*matrix)(Ctx &__restrict, uint8_t *, uint64_t, uint64_t, uint64_t);  // where, the body, the return address: its rotation and position
  void (*multiply)(Ctx &__restrict, uint8_t *);                                  // r3 where, r4 and r5 two matrices
  uint64_t (*bounds)(Ctx &__restrict, uint8_t *, uint64_t, uint64_t);            // where, the return address; r4 the shape, r5 its matrix
};

inline uint32_t Word(const uint8_t *base, uint32_t ea) {
  uint32_t v;
  std::memcpy(&v, base + ea, 4);
  return __builtin_bswap32(v);
}
inline uint32_t Half(const uint8_t *base, uint32_t ea) {
  uint16_t v;
  std::memcpy(&v, base + ea, 2);
  return __builtin_bswap16(v);
}
inline int32_t SignedHalf(const uint8_t *base, uint32_t ea) { return int16_t(Half(base, ea)); }
inline void PutWord(uint8_t *base, uint32_t ea, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + ea, &v, 4);
}

// Vectors: an element of the game's is the same lane here.
using V = float32x4_t;
inline V Load(const uint8_t *base, uint32_t ea) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(base + ea))); }
inline void Store(uint8_t *base, uint32_t ea, V v) { vst1q_u8(base + ea, vrev32q_u8(vreinterpretq_u8_f32(v))); }
#if defined(__aarch64__)
// (asm volatile: after the write of the float mode)
inline V Add(V a, V b) { V d; asm volatile("fadd %0.4s, %1.4s, %2.4s" : "=w"(d) : "w"(a), "w"(b)); return d; }
inline V Sub(V a, V b) { V d; asm volatile("fsub %0.4s, %1.4s, %2.4s" : "=w"(d) : "w"(a), "w"(b)); return d; }
inline V Min(V a, V b) { return vminq_f32(a, b); }
#else  // the test on a PC: as the generated code has them there (rex/ppc/vmx_fp.h)
template <class To, class From>
inline To Same(From v) { To r; std::memcpy(&r, &v, 16); return r; }
inline V Add(V a, V b) { return Same<V>(simde_mm_add_ps(Same<simde__m128>(a), Same<simde__m128>(b))); }
inline V Sub(V a, V b) { return Same<V>(simde_mm_sub_ps(Same<simde__m128>(a), Same<simde__m128>(b))); }
inline V Min(V a, V b) { return Same<V>(simde_mm_min_ps(Same<simde__m128>(a), Same<simde__m128>(b))); }
#endif

// The store cards of the generated code (tools/store_cards.py).
inline void Card(uint8_t *base, uint32_t ea) { base[ea >> 12] = 0; }
inline void Copy(uint8_t *base, uint32_t to, uint32_t from, uint32_t vectors) {
  Card(base, to);
  Card(base, to + 16 * vectors - 16);
  for (uint32_t i = 0; i < vectors; ++i)
    vst1q_u8(base + to + 16 * i, vld1q_u8(base + from + 16 * i));
}

constexpr uint32_t kShape = 160, kPlace = 112, kNode = 64;  // sizes: a shape, its place in the world, a node of the tree

// The physics world: +132 its shapes and +164 their places (an array: +0 its elements, +12 and +16 its first and its end), +332 the tree.
inline uint32_t Elements(const uint8_t *base, uint32_t array) {
  const uint32_t first = Word(base, array + 12);
  return first && Word(base, array + 16) != first ? Word(base, array) : 0;
}

struct Question {
  uint32_t shapes;    // all the world's
  uint32_t layers;    // a bit for each layer the body collides with
  int32_t body;       // the body's number
  uint32_t excluded;  // what the body is a part of (0: nothing)
};

// A leaf of the tree whose box meets the body's: does the game go on to the exact tests?
[[gnu::always_inline]] inline bool Passes(const uint8_t *base, uint32_t node, const Question &q) {
  if (SignedHalf(base, node + 46) == q.body)
    return false;
  const uint32_t layer = base[node + 56];
  if ((layer & 32) || !(q.layers >> (layer & 31) & 1))
    return false;
  const uint32_t shape = q.shapes + uint32_t(SignedHalf(base, node + 36)) * kShape;
  if ((base[shape + 75] & 0x19) != 0x18)
    return false;
  return !(q.excluded && q.excluded == Word(base, shape + 80));
}

// The walk of the tree: true when no leaf that meets the box passes. A node: +0 and +16 its box, +36 a leaf's shape (from 0x8000: not a
// leaf), +40 the next node when the boxes meet, +42 when they do not; negative: the end.
inline bool NothingMet(const uint8_t *base, uint32_t tree, V low, V high, const Question &q) {
  const uint32_t nodes = Word(base, tree + 4);
  int32_t next = int32_t(Word(base, tree + 24));
  while (next >= 0) {
    const uint32_t node = nodes + (uint32_t(next) << 6);
    const V least = Min(Sub(high, Load(base, node)), Sub(Load(base, node + 16), low));
    const uint64_t apart = vget_lane_u64(vreinterpret_u64_u16(vmovn_u32(vcltq_f32(least, vdupq_n_f32(0.0f)))), 0);
    const int32_t past = SignedHalf(base, node + 42);
    if (apart << 16) {  // (the fourth element does not count)
      next = past;
      continue;
    }
    if (Half(base, node + 36) < 0x8000) {
      if (Passes(base, node, q)) [[unlikely]]
        return false;
    } else if (past >= 0) {
      __builtin_prefetch(base + nodes + (uint32_t(past) << 6));  // the walk comes to it after this branch
    }
    next = SignedHalf(base, node + 40);
  }
  return true;
}

constexpr uint32_t kFrame = 336;  // below the caller's: what the game's functions leave there is as uncertain as before
constexpr uint32_t kOwn = 96, kMoved = 160, kPlaced = 224, kBounds = 288;

// The question for a body moved by the vector at `step`: true when it touches nothing, its shapes left in their places as the game does.
// False: not known, the game's own code has to run. ctx.r1 is the frame of the function that asks.
template <class Ctx>
bool Nothing(Ctx &__restrict ctx, uint8_t *base, uint32_t physics, uint32_t body, uint32_t step, uint32_t layers, const Calls<Ctx> &calls) {
  const uint32_t sp = ctx.r1.u32, frame = sp - kFrame;
  const uint64_t lr = ctx.lr;
  PutWord(base, frame, sp);
  ctx.r1.u32 = frame;
  calls.matrix(ctx, base, frame + kOwn, body, lr);
  Question q;
  q.layers = layers;
  q.body = int32_t(Word(base, body + 8));
  bool nothing = true;
  for (uint32_t part = Word(base, body + 16); part && nothing; part = Word(base, part + 20)) {
    // the body's matrix, moved
    ctx.fpscr.enableFlushMode();
    const V moved = Add(Load(base, frame + kOwn + 48), Load(base, step));
    for (uint32_t i = 0; i < 48; i += 16)
      vst1q_u8(base + frame + kMoved + i, vld1q_u8(base + frame + kOwn + i));
    Store(base, frame + kMoved + 48, vsetq_lane_f32(1.0f, moved, 3));
    // the shape's place in the world, and its bounds
    const uint32_t places = Elements(base, physics + 164), number = Word(base, part + 12);
    q.shapes = Elements(base, physics + 132);
    const uint32_t shape = q.shapes + number * kShape, place = places + number * kPlace;
    ctx.r3.u64 = frame + kPlaced;
    ctx.r4.u64 = frame + kMoved;
    ctx.r5.u64 = shape;
    ctx.lr = lr;
    calls.multiply(ctx, base);
    Copy(base, place, frame + kPlaced, 4);
    ctx.r4.u64 = shape;
    ctx.r5.u64 = place;
    calls.bounds(ctx, base, frame + kBounds, lr);
    Copy(base, place + 64, frame + kBounds, 2);
    // what is there
    const uint32_t tree = Word(base, physics + 332);
    q.excluded = Word(base, Word(base, Word(base, part + 16)) + number * kShape + 80);
    ctx.fpscr.enableFlushMode();
    nothing = NothingMet(base, tree, Load(base, frame + kBounds), Load(base, frame + kBounds + 16), q);
  }
  ctx.r1.u32 = sp;
  ctx.lr = lr;
  return nothing;
}

// The game's function that moves a character by one step (tools/contact_queries.py), between taking the lock of the physics and giving it
// back.
constexpr uint32_t kPhysics = 0x82C10000u + 0x74B0u;   // the game's pointer to its physics
constexpr uint32_t kOwnLocks = 0x82AA0000u + 0x5130u;  // a byte: the physics takes a lock of its own as well (InnerHeld)
constexpr uint32_t kMainBody = 44, kKept = 68;         // in a character's mover: its body, what that body touched last
constexpr uint32_t kMask = 80, kLayers = 84, kStep = 96, kResult = 120;  // the stack of the game's function

// The physics' own lock, a critical section taken in 12 of its functions while the byte at kOwnLocks is set (it is), always through one
// function of the game (kInner: its address less the physics'). The questions change nothing but the places of the body's shapes, but who
// holds this lock may change what they read, with or without the mutex: a question goes in only while nobody has either.
constexpr uint32_t kInner = 504, kInnerCount = 16;  // its count, in the host's order: -1 while it is free
inline bool InnerHeld(const uint8_t *base) {
  return __atomic_load_n(reinterpret_cast<const int32_t *>(base + Word(base, kPhysics) + kInner + kInnerCount), __ATOMIC_ACQUIRE) != -1;
}

// All it does there, for a body that touches nothing; false: not known, its own code has to run.
template <class Ctx>
bool Ask(Ctx &ctx, uint8_t *base, uint32_t mover, uint32_t body, uint32_t second, const Calls<Ctx> &calls) {
  if (Word(base, mover + kKept) != 0 || (second && Word(base, mover + kMainBody) == body)) [[unlikely]]
    return false;
  const uint32_t sp = ctx.r1.u32;
  ctx.r3.u64 = sp + kLayers;
  ctx.r4.u64 = mover;
  ctx.r5.u64 = body;
  calls.layers(ctx, base);
  const uint32_t layers = Word(base, sp + kLayers);
  if (!layers)
    return true;
  PutWord(base, sp + kMask, layers);
  PutWord(base, sp + kResult, 0);
  return Nothing(ctx, base, Word(base, kPhysics), body, sp + kStep, layers, calls);
}

}  // namespace fnxf_xiii::contact_queries
