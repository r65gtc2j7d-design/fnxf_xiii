// perf/exact-cpu (2026-12-30): app/src/cpu/fnxf_xiii_contact_queries.h against the game's own code, on physics worlds made at random.
//
// In each world the same question is asked twice, from the same memory:
//   - the game's code (its text, taken out of the generated tree): it may call the exact tests, which are counted here and not run;
//   - the native code. "Nothing" must mean that the game's code called none of these tests, and the other way round; then the whole
//     memory must be the same, byte for byte, but for the stack below the caller, the pool's free block and where the pool looks next.
//     When it says "not known", the game's code runs after it, and the memory must be the same as if it had run alone.
// With "step": the game's whole function that moves a character by one step, with the two calls tools/contact_queries.py puts there, the
// first answering "not known" always, then as in the game. The same calls behind the lock, with the same arguments, the same memory and
// the same registers after it; whatever a function may leave in the volatile registers is different in the two runs.
//
//   python tools/game_functions.py --gen app/generated/default --out game.inc 828A80B8 82404AA0 --stub 828C11B8 828BE8A8 828B87A8 828A96B0
//     828AD548 8222C6E0 8243DA78 82402450 824185E0 823E4F10 82418B10 824033A8 828A6F80 824031B0 82402820 828A6AF8 828A6AB8 824A4F00
//     828FC0E0 828FC0E8
//   clang++ (flags of tools/args_difftest/build.py, -I of game.inc) sdk/tests/contact_queries_test.cpp -o cqt.exe
//   cqt.exe out/default_image.bin ROUNDS SEED [step]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <vector>

#define NOMINMAX
#include <windows.h>

#define SIMDE_ARM_NEON_A32V7_ENABLE_NATIVE_ALIASES  // the header's NEON names
#define SIMDE_ARM_NEON_A64V8_ENABLE_NATIVE_ALIASES
#include "fnxf_xiii_init.h"

#include <simde/arm/neon.h>

static uint32_t g_tests = 0, g_unexpected = 0;
static void Stub(PPCContext &ctx, uint8_t *base, uint32_t a);
static void GameIndirect(PPCContext &ctx, uint8_t *base, uint32_t a) { a == 0x828A96C8u ? (void)++g_tests : Stub(ctx, base, a); }
#define GAME_STUB(a) Stub(ctx, base, a)
#include "game.inc"

#include "cpu/fnxf_xiii_contact_queries.h"

namespace cq = fnxf_xiii::contact_queries;
using u8 = uint8_t;
using u32 = uint32_t;

constexpr u32 H = 0x40000000, kHeap = 0x59000, kAll = 0xC0000, kStack = 0x50000000, kStackSize = 0x10000;
constexpr u32 M = H + 0x100, kHolder = H + 0x800, kRecordsAt = H + 0xA00, kTree = H + 0xB00, kChunks = H + 0xC00, kBody = H + 0xD00,
              kParts = H + 0xE00, kSets = H + 0xF00, kRecords = H + 0x2000, kShapes = H + 0x8000, kPlaces = H + 0x12000,
              kNodes = H + 0x20000, kChunk = H + 0x40000, kChunkSize = 0x18400, kArena = H + 0x80000;
constexpr u32 kCards = kAll >> 12;
constexpr u32 kSp = kStack + 0xF000, kStep = kSp + 96, kMask = kSp + 80, kOut = kSp + 120;

static u8 *base;
static std::mt19937_64 rng;
static u32 Rand(u32 n) { return u32(rng() % n); }
static bool Chance(double p) { return double(rng() >> 11) * 0x1p-53 < p; }
static double Real(double lo, double hi) { return lo + (hi - lo) * double(rng() >> 11) * 0x1p-53; }
static void W(u32 a, u32 v) { cq::PutWord(base, a, v); }
static void H2(u32 a, u32 v) { v = __builtin_bswap16(uint16_t(v)); std::memcpy(base + a, &v, 2); }
static void F(u32 a, float v) { u32 w; std::memcpy(&w, &v, 4); W(a, w); }
static float G(u32 a) { const u32 w = cq::Word(base, a); float v; std::memcpy(&v, &w, 4); return v; }

static double g_scale;  // of this world: 1, or near the smallest floats
static float Odd() {
  switch (Rand(7)) {
    case 0: return 0.0f;
    case 1: return -0.0f;
    case 2: return INFINITY;
    case 3: return -INFINITY;
    case 4: return std::numeric_limits<float>::quiet_NaN();
    case 5: return 1e-42f;
    default: return -3e-41f;
  }
}

// What earlier calls have left on the stack: other words in each run, so that code reading any of them gives other results.
static void Leftovers(u32 below) {
  static uint64_t x = 88172645463325252ull;
  for (u32 at = below - 0x4000; at < below; at += 8) {
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    std::memcpy(base + at, &x, 8);
  }
}

struct Box { float lo[3], hi[3]; };
static std::vector<Box> g_leaves;
static u32 g_node;
static std::vector<u32> g_order;
static int g_used;
static double g_strict;

// A tree over leaves [a, b): the nodes in the order of the walk, at shuffled places; `past` is what comes after them.
static u32 Tree(u32 a, u32 b, int past, const std::function<void(u32, u32, bool)> &leaf) {
  const u32 at = g_order[g_used++], node = kNodes + at * 64;
  Box u = g_leaves[a];
  for (u32 i = a; i < b; ++i)
    for (int k = 0; k < 3; ++k) {
      if (g_leaves[i].lo[k] < u.lo[k]) u.lo[k] = g_leaves[i].lo[k];
      if (g_leaves[i].hi[k] > u.hi[k]) u.hi[k] = g_leaves[i].hi[k];
    }
  for (int k = 0; k < 3; ++k) F(node + 4 * k, u.lo[k]), F(node + 16 + 4 * k, u.hi[k]);
  W(node + 12, u32(rng())), W(node + 28, u32(rng()));  // the fourth element: anything
  if (b - a == 1) {
    leaf(node, a, true);
    H2(node + 40, u32(past)), H2(node + 42, u32(past));
    return at;
  }
  H2(node + 36, 0x8000 | Rand(0x8000));
  H2(node + 42, u32(past));
  const u32 mid = a + 1 + Rand(b - a - 1);
  // the second half's first node is known once it is made: it is made first
  const u32 second = Tree(mid, b, past, leaf);
  const u32 first = Tree(a, mid, int(second), leaf);
  H2(node + 40, first);
  return at;
}

static void World() {
  for (u32 i = 0; i < kHeap; i += 8) {
    const uint64_t r = 0xD1D1D1D1D1D1D1D1ull;
    std::memcpy(base + H + i, &r, 8);
  }
  g_scale = Chance(0.15) ? 1e-37 : Chance(0.1) ? 1e30 : 1.0;
  const double s = g_scale;
  const u32 shapes = 1 + Rand(Chance(0.3) ? 200 : 20), body = 1 + Rand(8), parts = 1 + (Chance(0.2) ? Rand(3) : 0);
  // the physics
  W(M + 76, kHolder);
  W(kHolder + 144 + 4, kArena);
  W(M + 132, kShapes), W(M + 144, kShapes), W(M + 148, kShapes + shapes * 160);
  W(M + 164, kPlaces), W(M + 176, kPlaces), W(M + 180, kPlaces + shapes * 112);
  W(M + 332, kTree);
  W(M + 536, 0);
  base[cq::kOwnLocks] = u8(Rand(4) ? 1 : Rand(2) * 0x5A);  // 1 in the game
  W(M + 428, kChunks), W(M + 432, kChunks + 8);
  const u32 used = Chance(0.5) ? 0 : (1u << Rand(31)) - 1;  // a pool with some blocks taken
  W(kChunks, kChunk), W(kChunks + 4, __builtin_bswap32(used));
  W(M + 428 + 12, 32 - u32(__builtin_popcount(used))), W(M + 428 + 16, 0);
  // the shapes
  for (u32 i = 0; i < shapes; ++i) {
    const u32 c = kShapes + i * 160;
    for (u32 k = 0; k < 160; k += 4) W(c + k, u32(rng()));
    for (u32 r = 0; r < 4; ++r)
      for (u32 k = 0; k < 4; ++k) F(c + 16 * r + 4 * k, r == 3 ? (k == 3 ? 1.0f : float(Real(-0.3, 0.3) * s)) : r == k ? 1.0f : k == 3 ? 0.0f : float(Real(-0.2, 0.2)));
    base[c + 74] = u8(Chance(0.95) ? Rand(9) : Rand(256));
    static const u8 flags[] = {0x18, 0x18, 0x38, 0x19, 0x08, 0x10, 0x00, 0x1A, 0xF8, 0xD9};
    base[c + 75] = flags[Chance(g_strict) ? 3 + Rand(4) : Rand(10)];
    W(c + 80, Chance(0.5) ? 0 : 100 + Rand(6));
    for (u32 k = 0; k < 32; k += 4) F(c + 96 + k, Chance(0.02) ? Odd() : float(Real(0.05, 0.6) * s));
    if (base[c + 74] == 7 && Chance(0.8))  // two corners
      for (u32 k = 0; k < 3; ++k) F(c + 96 + 4 * k, float(Real(-0.6, -0.05) * s));
    if (Chance(0.5)) H2(c + 156, 0);
  }
  for (u32 i = 0; i < shapes * 112; i += 4) W(kPlaces + i, u32(rng()));
  // the body
  W(kBody + 8, body), W(kBody + 12, kRecordsAt), W(kRecordsAt, kRecords);
  double at[3];
  for (int k = 0; k < 3; ++k) at[k] = Real(-20, 20) * s, F(kRecords + body * 112 + 4 * k, Chance(0.01) ? Odd() : float(at[k]));
  F(kRecords + body * 112 + 12, float(Real(-1, 1)));
  double q[4], n = 0;
  for (double &x : q) x = Real(-1, 1), n += x * x;
  for (int k = 0; k < 4; ++k) F(kRecords + body * 112 + 16 + 4 * k, Chance(0.005) ? Odd() : float(q[k] / std::sqrt(n)));
  W(kBody + 16, kParts);
  W(kSets, kShapes);
  u32 mine[4];
  for (u32 p = 0; p < parts; ++p) {
    mine[p] = Rand(shapes);
    W(kParts + 32 * p + 12, mine[p]), W(kParts + 32 * p + 16, kSets), W(kParts + 32 * p + 20, p + 1 < parts ? kParts + 32 * (p + 1) : 0);
  }
  std::memset(base + kStack, 0xA5, kStackSize);
  for (int k = 0; k < 4; ++k) F(kStep + 4 * k, Chance(0.01) ? Odd() : float(Real(-0.05, 0.05) * s));
  W(kMask, Chance(g_strict) ? u32(rng()) & u32(rng()) & u32(rng()) : u32(rng()) | u32(rng()));
  // the tree, around where the body's shapes are going to be
  W(kTree + 4, kNodes);
  const u32 leaves = Chance(0.03) ? 0 : 1 + Rand(Chance(0.3) ? 250 : 40);
  if (!leaves) {
    W(kTree + 24, u32(-1 - int(Rand(5))));
    return;
  }
  // the bounds the game itself gives the first shape
  PPCContext ctx{};
  ctx.fpscr.InitHost();
  float lo[3], hi[3];
  {
    static u8 keep[kHeap], stack[kStackSize];
    std::memcpy(keep, base + H, kHeap), std::memcpy(stack, base + kStack, kStackSize);
    W(kTree + 24, u32(-1));
    ctx.r1.u64 = kSp, ctx.r3.u64 = kOut, ctx.r4.u64 = kBody, ctx.r5.u64 = kStep, ctx.r6.u64 = kMask, ctx.r7.u64 = 0;
    __imp__sub_828A80B8(ctx, base);
    for (int k = 0; k < 3; ++k) lo[k] = G(kPlaces + mine[0] * 112 + 64 + 4 * k), hi[k] = G(kPlaces + mine[0] * 112 + 80 + 4 * k);
    std::memcpy(base + H, keep, kHeap), std::memcpy(base + kStack, stack, kStackSize);
  }
  g_leaves.assign(leaves, {});
  const double range = Chance(0.5) ? 1.5 : 8;
  for (Box &b : g_leaves)
    for (int k = 0; k < 3; ++k) {
      const double c = Chance(0.9) ? at[k] + Real(-range, range) * s : Real(-30, 30) * s, h = Real(0, 0.8) * s;
      b.lo[k] = float(c - h), b.hi[k] = float(c + h);
      if (Chance(0.12)) {  // it touches the body's bounds exactly, or misses them by next to nothing
        const float edge = Chance(0.5) ? hi[k] : lo[k];
        const float x = Chance(0.4) ? edge : Chance(0.5) ? std::nextafterf(edge, INFINITY) : std::nextafterf(edge, -INFINITY);
        (edge == hi[k] ? b.lo[k] : b.hi[k]) = x;
      }
      if (Chance(0.002)) b.lo[k] = Odd();
      if (Chance(0.002)) b.hi[k] = Odd();
    }
  g_order.resize(2 * leaves);
  for (u32 i = 0; i < g_order.size(); ++i) g_order[i] = i;
  std::shuffle(g_order.begin(), g_order.end(), rng);
  g_used = 0;
  const u32 root = Tree(0, leaves, -1 - int(Rand(3)), [&](u32 node, u32, bool) {
    H2(node + 36, Rand(shapes));
    H2(node + 46, Chance(g_strict * 0.5) ? body : Rand(12) - 1);
    base[node + 56] = u8(Chance(0.9) ? Rand(32) : Rand(256));
  });
  W(kTree + 24, root);
}

// How many leaves the box met, and which filter stopped them (the body's last shape, as the query left it): what the worlds exercise.
static long g_met[5];
static void Census() {
  u32 part = kParts;
  while (cq::Word(base, part + 20)) part = cq::Word(base, part + 20);
  const u32 place = kPlaces + cq::Word(base, part + 12) * 112;
  const u32 own = cq::Word(base, kShapes + cq::Word(base, part + 12) * 160 + 80), mask = cq::Word(base, kMask);
  for (int next = int(cq::Word(base, kTree + 24)); next >= 0;) {
    const u32 node = kNodes + u32(next) * 64;
    bool apart = false;
    for (int k = 0; k < 3; ++k) {
      const float a = G(place + 80 + 4 * k) - G(node + 4 * k), b = G(node + 16 + 4 * k) - G(place + 64 + 4 * k);
      apart |= 0 > (a < b ? a : b);
    }
    if (!apart && cq::Half(base, node + 36) < 0x8000) {
      const u32 shape = kShapes + cq::Half(base, node + 36) * 160, layer = base[node + 56], flags = base[shape + 75];
      ++g_met[0];
      if (cq::SignedHalf(base, node + 46) == int(cq::Word(base, kBody + 8))) ++g_met[1];
      else if ((layer & 32) || !(mask >> (layer & 31) & 1)) ++g_met[2];
      else if ((flags & 1) || (flags & 0x18) != 0x18) ++g_met[3];
      else if (own && own == cq::Word(base, shape + 80)) ++g_met[4];
    }
    next = cq::SignedHalf(base, node + (apart ? 42 : 40));
  }
}

// ---- the whole step ----
constexpr u32 kWorldObject = H + 0x1000, kMutex = H + 0x1400, kMover = H + 0x1500, kCharacter = H + 0x1600, kTable = H + 0x1D00, kKeptAt = H + 0x1E80,
              kVector = H + 0x1F00, kBody2 = H + 0xD80, kParts2 = H + 0xE80, kGetter = 0x82345678u, kFrame = kSp - 736;
struct Seen { uint64_t at, arg[3]; u32 vec[4]; };  // compared as bytes: no padding
static_assert(sizeof(Seen) == 48);
static bool g_native, g_held;
static int g_inner, g_pool;  // the physics' own lock and those of the pools of answers: how often each is held
static std::vector<Seen> g_calls;
static std::mt19937_64 g_noise;
static u32 g_masks[2], g_answers[3], g_asked, g_answered;

static void Trash(PPCContext &ctx) {  // the volatile registers but r3
  PPCRegister *const r[] = {&ctx.r0, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10, &ctx.r11, &ctx.r12, &ctx.ctr,
                            &ctx.f0, &ctx.f1, &ctx.f2, &ctx.f3, &ctx.f4, &ctx.f5, &ctx.f6, &ctx.f7, &ctx.f8, &ctx.f9, &ctx.f10, &ctx.f11, &ctx.f12, &ctx.f13};
  for (PPCRegister *x : r) x->u64 = g_noise();
  PPCVRegister *const v[] = {&ctx.v0, &ctx.v1, &ctx.v2, &ctx.v3, &ctx.v4, &ctx.v5, &ctx.v6, &ctx.v7, &ctx.v8, &ctx.v9, &ctx.v10, &ctx.v11, &ctx.v12, &ctx.v13};
  for (PPCVRegister *x : v)
    for (int k = 0; k < 4; ++k) x->u32[k] = u32(g_noise());
  if (g_noise() & 1) ctx.fpscr.enableFlushModeUnconditional(); else ctx.fpscr.disableFlushModeUnconditional();
}

static void Stub(PPCContext &ctx, uint8_t *b, uint32_t a) {
  const uint64_t r3 = ctx.r3.u32, r4 = ctx.r4.u32, r5 = ctx.r5.u32;
  auto seen = [&](int n, bool vec) {
    Seen s{a, {n > 0 ? r3 : 0, n > 1 ? r4 : 0, n > 2 ? r5 : 0}, {}};
    if (vec) std::memcpy(s.vec, b + u32(r4), 16);
    g_calls.push_back(s);
  };
  switch (a) {
    case 0x828C11B8u: case 0x828BE8A8u: case 0x828B87A8u: ++g_tests; return;
    case 0x828FC0E0u: case 0x828FC0E8u:  // the physics' own lock, only while the byte says so
      if (!b[cq::kOwnLocks] || ((r3 == M + cq::kInner ? g_inner : g_pool) += a == 0x828FC0E0u ? 1 : -1) < 0) ++g_unexpected;
      break;
    case 0x8222C6E0u:  // the lock taken: as the game's class leaves it
      if (r3 != kWorldObject || g_held) ++g_unexpected;
      g_held = true;
      W(kMutex + 4, 0x4C4F434Bu), W(kMutex + 8, 1), W(kMutex + 16, 77);
      break;
    case 0x8243DA78u:
      if (r3 != kMutex || !g_held || cq::Word(b, kMutex + 8)) ++g_unexpected;
      g_held = false;
      break;
    case 0x82402450u:  // the layers a body can touch
      if (r4 != kMover || (r5 != kBody && r5 != kBody2)) ++g_unexpected;
      W(u32(r3), g_masks[r5 == kBody2]);
      break;
    case 0x824185E0u: seen(1, false); ctx.r3.u64 = kCharacter; break;
    case kGetter: seen(1, false); ctx.r3.u64 = g_answers[0] ? kCharacter : 0; break;
    case 0x823E4F10u: seen(1, false); ctx.r3.u64 = g_answers[1]; break;
    case 0x82418B10u: seen(2, false); ctx.r3.u64 = g_answers[2]; break;
    case 0x824033A8u: seen(3, true); break;
    case 0x828A6F80u:  // a body put somewhere
      seen(2, true);
      std::memcpy(b + cq::Word(b, cq::Word(b, u32(r3) + 12)) + cq::Word(b, u32(r3) + 8) * 112, b + u32(r4), 12);
      break;
    default: ++g_unexpected; return;
  }
  Trash(ctx);
}

extern "C" uint32_t FnxfXiiiContactQuery(PPCContext &__restrict ctx, uint8_t *b, uint32_t world, uint32_t mover, uint32_t body, uint32_t second,
                                         void (*layers)(PPCContext &__restrict, uint8_t *),
                                         uint64_t (*matrix)(PPCContext &__restrict, uint8_t *, uint64_t, uint64_t, uint64_t),
                                         void (*multiply)(PPCContext &__restrict, uint8_t *),
                                         uint64_t (*bounds)(PPCContext &__restrict, uint8_t *, uint64_t, uint64_t)) {
  if (!g_native) return 0;
  ++g_asked;
  const uint64_t lr = ctx.lr;
  const bool nothing = cq::Ask(ctx, b, mover, body, second, cq::Calls<PPCContext>{layers, matrix, multiply, bounds});
  Trash(ctx);
  ctx.r3.u64 = world, ctx.lr = lr;
  return nothing ? ++g_answered, 1 : 0;
}
extern "C" void FnxfXiiiContactQueryEnd(uint8_t *, uint32_t) {}

static void StepWorld() {
  World();
  // `World` has put the mask and the step where the question alone wants them
  g_masks[0] = Chance(0.05) ? 0 : cq::Word(base, kMask), g_masks[1] = Chance(0.2) ? 0 : u32(rng()) & u32(rng());
  std::memcpy(base + kVector, base + kStep, 16);
  if (Chance(0.1)) std::memset(base + kVector, 0, 16);
  std::memset(base + kStack, 0xA5, kStackSize);
  for (u32 &a : g_answers) a = Rand(3) != 0;
  for (u32 i = 0; i < 0x1000; i += 4) W(H + 0x1000 + i, i >= 0xF00 && i < 0xF10 ? cq::Word(base, H + 0x1000 + i) : u32(rng()));
  W(0x82BF0000u - 14316, kWorldObject);
  W(kWorldObject + 876, kMutex), W(kMutex + 8, 0);
  // the mover, its two bodies, what it has kept
  W(kMover + 44, Chance(0.8) ? kBody : kBody2);
  F(kMover + 56, float(Real(-1, 1)));
  W(kMover + 68, Chance(0.9) ? 0 : kKeptAt), W(kMover + 160, 0);
  W(kKeptAt + 4, H + 0x1E00), W(kKeptAt + 8, 1 + Rand(4)), W(kKeptAt + 16, 2 + Rand(3));
  std::memcpy(base + kBody2, base + kBody, 32);
  W(kBody2 + 8, 9), W(kBody2 + 16, kParts2);
  W(kParts2 + 12, Rand((cq::Word(base, M + 148) - kShapes) / 160)), W(kParts2 + 16, kSets), W(kParts2 + 20, 0);
  std::memcpy(base + kRecords + 9 * 112, base + kRecords + cq::Word(base, kBody + 8) * 112, 112);
  W(kCharacter, kTable), W(kTable + 292, kGetter);
}

static int Steps(long rounds) {
  std::vector<u8> before(kHeap), after(kHeap), stack(kStackSize);
  long bad = 0, answered = 0, asked = 0, kept = 0, twice = 0, two = 0;
  for (long r = 0; r < rounds; ++r) {
    g_strict = Real(0, 1.1);
    StepWorld();
    std::memcpy(before.data(), base + H, kHeap);
    const u32 second = Chance(0.7) ? 0 : kBody2, again = Rand(2), flag = u32(rng()), r7 = u32(rng());
    const float time = float(Real(0, 0.1));
    std::vector<Seen> calls;
    PPCContext start{}, end{}, last{};  // before both, after the first and after the second
    for (int i = 14; i < 32; ++i) (&start.r0)[i].u64 = rng();
    for (int i = 14; i < 32; ++i) (&start.f0)[i].u64 = rng();
    bool ok = true;
    for (int native = 0; native < 2; ++native) {
      if (native) {
        after.assign(base + H, base + H + kHeap), stack.assign(base + kStack, base + kStack + kStackSize);
        std::memcpy(base + H, before.data(), kHeap);
        std::memset(base + kStack, 0xA5, kStackSize);
        calls = g_calls;
      }
      PPCContext ctx = start;
      g_native = native, g_held = false, g_calls.clear(), g_tests = 0;
      g_noise.seed(rng());
      ctx.fpscr.InitHost();
      Trash(ctx);
      ctx.r1.u64 = kSp, ctx.r3.u64 = kMover, ctx.r4.u64 = kVector, ctx.r5.u64 = 0, ctx.r6.u64 = again, ctx.r7.u64 = r7, ctx.r8.u64 = flag;
      ctx.r9.u64 = kBody, ctx.r10.u64 = second, ctx.f1.f64 = time, ctx.lr = 0x82405500u;
      const u32 had = g_answered;
      Leftovers(kFrame);
      sub_82404AA0(ctx, base);
      if (g_held || g_inner || g_pool) ok = false;
      if (native) {
        ok &= g_calls.size() == calls.size() && !std::memcmp(g_calls.data(), calls.data(), calls.size() * sizeof(Seen));
        ok &= ctx.r3.u32 == end.r3.u32 && ctx.r1.u64 == end.r1.u64;
        for (int i = 14; i < 32; ++i) ok &= (&ctx.r0)[i].u64 == (&end.r0)[i].u64 && (&ctx.f0)[i].u64 == (&end.f0)[i].u64;
        twice += g_answered - had > 1;
      }
      (native ? last : end) = ctx;
    }
    kept += cq::Word(before.data(), kMover - H + 68) != 0, two += second != 0;
    // the pool (the native code takes no block), the lock the native code does not take
    for (u32 at : {M + 428 + 16, kMutex + 4, kMutex + 16, kMutex + 20}) std::memcpy(after.data() + (at - H), base + at, 4);
    std::memcpy(after.data() + (kChunk - H), base + kChunk, kChunkSize);
    ok &= !std::memcmp(after.data(), base + H, kHeap);
    // the function's own frame and all above
    ok &= !std::memcmp(stack.data() + (kFrame - kStack), base + kFrame, kStack + kStackSize - kFrame);
    ok &= !g_unexpected;
    if (!ok && ++bad <= 10) {
      printf("round %ld: differs (%zu calls and %zu, unexpected %u, r3 %u and %u)\n", r, calls.size(), g_calls.size(), g_unexpected, end.r3.u32, last.r3.u32);
      for (size_t i = 0; i < calls.size() && i < g_calls.size(); ++i)
        if (std::memcmp(&calls[i], &g_calls[i], sizeof(Seen))) printf("  call %zu: %08X and %08X\n", i, u32(calls[i].at), u32(g_calls[i].at));
      for (u32 i = 0, k = 0; i < kHeap && k < 6; i += 4)
        if (std::memcmp(after.data() + i, base + H + i, 4)) printf("  +%05X game %08X native %08X\n", i, cq::Word(after.data(), i), cq::Word(base, H + i)), ++k;
      for (u32 i = kFrame - kStack, k = 0; i < kStackSize && k < 6; i += 4)
        if (std::memcmp(stack.data() + i, base + kStack + i, 4)) printf("  frame+%d game %08X native %08X\n", int(i - (kFrame - kStack)), cq::Word(stack.data(), i), cq::Word(base, kStack + i)), ++k;
      g_unexpected = 0;
    }
  }
  asked = g_asked, answered = g_answered;
  printf("%ld steps (%ld with a second body, %ld with something kept): %ld questions, %ld answered at once, %ld steps with two of them; %ld differ\n", rounds, two, kept, asked,
         answered, twice, bad);
  return bad != 0;
}

int main(int argc, char **argv) {
  if (argc < 4) return puts("cqt.exe IMAGE ROUNDS SEED"), 2;
  base = static_cast<u8 *>(VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE));
  auto commit = [](u32 at, size_t n) { return VirtualAlloc(base + at, n, MEM_COMMIT, PAGE_READWRITE) != nullptr; };
  FILE *f = fopen(argv[1], "rb");
  fseek(f, 0, SEEK_END);
  const long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (!base || !commit(0, 0x100000) || !commit(0x82000000, size_t(size) + 0x10000) || !commit(H, kAll) || !commit(kStack - 0x10000, kStackSize + 0x20000) ||
      fread(base + 0x82000000u, 1, size_t(size), f) != size_t(size))
    return puts("no memory or no image"), 2;
  W(0x82C174B0u, M);
  rng.seed(strtoull(argv[3], nullptr, 10));
  const long rounds = atol(argv[2]);
  if (argc > 4) return Steps(rounds);
  std::vector<u8> before(kHeap), game(kHeap), cards0(kCards), cards1(kCards);
  u8 *const cards = base + (H >> 12);  // the store cards of these pages
  long nothing = 0, met = 0, bad = 0, more = 0, empty = 0;
  const cq::Calls<PPCContext> calls{nullptr, __fast_sub_828A7138, sub_82226FB0, __fast_sub_828C1BC0};
  for (long r = 0; r < rounds; ++r) {
    g_strict = Real(0, 1.1);
    World();
    std::memcpy(before.data(), base + H, kHeap);
    std::memset(cards, 1, kCards);
    PPCContext ctx{};
    auto ask = [&] {  // the game's own code, in either float mode as it finds it
      ctx.fpscr.InitHost();
      if (Chance(0.5)) ctx.fpscr.enableFlushModeUnconditional(); else ctx.fpscr.disableFlushModeUnconditional();
      Leftovers(kSp);
      ctx.r1.u64 = kSp, ctx.r3.u64 = kOut, ctx.r4.u64 = kBody, ctx.r5.u64 = kStep, ctx.r6.u64 = kMask, ctx.r7.u64 = 0;
      g_tests = 0;
      __imp__sub_828A80B8(ctx, base);
      return g_tests;
    };
    const u32 tests = ask();
    const u32 result = cq::Word(base, kOut);
    std::memcpy(game.data(), base + H, kHeap);
    std::memcpy(cards0.data(), cards, kCards);
    std::memcpy(base + H, before.data(), kHeap);
    std::memset(cards, 1, kCards);
    u8 caller[0x800];
    std::memcpy(caller, base + kSp, sizeof(caller));
    ctx.fpscr.InitHost();
    if (Chance(0.5)) ctx.fpscr.enableFlushModeUnconditional(); else ctx.fpscr.disableFlushModeUnconditional();
    ctx.r1.u64 = kSp, ctx.lr = 0x82404B24u;
    g_tests = 0;
    Leftovers(kSp);
    const bool none = cq::Nothing(ctx, base, M, kBody, kStep, cq::Word(base, kMask), calls);
    bool ok = none == (tests == 0) && g_tests == 0 && ctx.r1.u64 == kSp && !std::memcmp(caller, base + kSp, sizeof(caller)) && !g_unexpected && !result;
    std::memcpy(cards1.data(), cards, kCards);
    if (!none && ask() != tests) ok = false;
    // the pool: its block, and where it looks next (the native code takes none)
    std::memcpy(game.data() + (M - H) + 428 + 16, base + M + 428 + 16, 4);
    std::memcpy(game.data() + (kChunk - H), base + kChunk, kChunkSize);
    ok &= !std::memcmp(game.data(), base + H, kHeap);
    // every page the native code wrote has its card (the game's run marks more: its stack, the pool)
    if (none)
      for (u32 p = (kPlaces - H) >> 12; p <= (kPlaces - H + 0x7000) >> 12; ++p) ok &= cards0[p] == cards1[p];
    none ? (++nothing, Census()) : (void)++met;
    more += none && cq::Word(base, kParts + 20) != 0;
    empty += int(cq::Word(base, kTree + 24)) < 0;
    if (!ok && ++bad <= 10) {
      printf("round %ld: native %s, the game's code ran %u tests (unexpected %u, result %08X)\n", r, none ? "nothing" : "not known", tests, g_unexpected, result);
      for (u32 i = 0, k = 0; i < kHeap && k < 8; i += 4)
        if (std::memcmp(game.data() + i, base + H + i, 4)) printf("  +%05X game %08X native %08X\n", i, __builtin_bswap32(*(u32 *)(game.data() + i)), cq::Word(base, H + i)), ++k;
      g_unexpected = 0;
    }
  }
  printf("%ld worlds: %ld with nothing met (%ld of a body of several shapes, %ld with an empty tree), %ld with something; %ld differ\n", rounds, nothing, more, empty, met, bad);
  printf("in those with nothing met, %ld leaves met by the box, stopped by: the body's own %ld, the layer %ld, the flags %ld, the same whole %ld\n",
         g_met[0], g_met[1], g_met[2], g_met[3], g_met[4]);
  return bad != 0;
}

#include "../src/core/ppc_estimates.cpp"
REX_EXTERN(__imp__RtlEnterCriticalSection) { ++g_unexpected; }
REX_EXTERN(__imp__RtlLeaveCriticalSection) { ++g_unexpected; }
extern "C" void rex_spin_hint() {}
namespace rex::syscount {
void CensusSite(unsigned) {}
void Census(unsigned, unsigned __int64) {}
}  // namespace rex::syscount
