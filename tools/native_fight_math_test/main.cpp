// perf/exact-cpu: app/src/cpu/fnxf_xiii_native_fight_math.h against the recompiled originals (build.py): every byte of
// guest memory they may write, r1, r3, r13..r31, v14..v31, v64..v127 and the registers a caller was found to be given.
// The PC build runs the x86 forms of the helpers on both sides; the console build (--switch) is the real one.
#include "harness.h"

#include "../../app/src/cpu/fnxf_xiii_native_fight_math.h"
#include "../../app/src/cpu/fnxf_xiii_native_scene_loops.h"

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__SWITCH__)
#include <switch.h>
#else
#include <windows.h>
namespace rex::syscount {  // the PC build's counters, unused here
void CensusSite(uint32_t) {}
void Census(uint32_t, uint64_t) {}
}
#endif
namespace fm = fnxf_xiii::fight_math;

// The game build's matrix multiply is app/src/cpu/fnxf_xiii_native_vmath.h, which leaves v27..v31 alone.
REX_EXTERN(__imp__sub_82226FB0);
extern "C" REX_FUNC(sub_82226FB0) {
  PPCVRegister v[5];
  memcpy(v, &ctx.v27, sizeof v);
  __imp__sub_82226FB0(ctx, base);
  memcpy(&ctx.v27, v, sizeof v);
}

static uint8_t *g_base;
static FILE *g_file;
static void Say(const char *f, ...) {
  char s[400];
  va_list a;
  va_start(a, f);
  vsnprintf(s, sizeof s, f, a);
  va_end(a);
  fputs(s, stdout);
  if (g_file) fputs(s, g_file), fflush(g_file);
#if defined(__SWITCH__)
  consoleUpdate(nullptr);
#else
  fflush(stdout);
#endif
}
static uint64_t g_seed = 1;
static uint64_t Rnd() {
  g_seed ^= g_seed << 13, g_seed ^= g_seed >> 7, g_seed ^= g_seed << 17;
  return g_seed * 0x2545F4914F6CDD1Dull >> 8;
}
static float U() { return float(Rnd() & 0xFFFFFF) / float(0x800000) - 1.0f; }
static void PutU(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(g_base + ea, &v, 4); }
static void Put(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); PutU(ea, u); }
static float Odd() {  // anything a float can be
  static const uint32_t k[] = {0, 0x80000000, 1, 0x80000001, 0x007FFFFF, 0x00800000, 0x80800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x7F800000,
                               0xFF800000, 0x7FC00000, 0xFFC01234, 0x7F800001, 0xFFABCDEF, 0x3F800000, 0xBF800000, 0x3F000000,
                               0x3727C5AC, 0x3727C5AB, 0x3B4F3E37, 0x5D800000, 0x5DFFFFFF, 0x20000000, 0x1F000000};
  uint32_t u = Rnd() % 3 ? k[Rnd() % (sizeof k / 4)] : uint32_t(Rnd());
  float f;
  memcpy(&f, &u, 4);
  return f;
}

constexpr uint32_t kA = 0x82300000, kB = 0x82301000, kC = 0x82302000, kStack = 0x82310000, kSize = 0x3000;

// How strange the inputs are: 0 ordinary, 1 some odd values, 2 only odd values.
static float Val(int mode, float ordinary) {
  if (mode == 0 || (mode == 1 && Rnd() % 12)) return ordinary;
  return Odd();
}
static void Quat(uint32_t ea, int mode) {
  float q[4], n = 0;
  for (float &x : q) x = U(), n += x * x;
  if (Rnd() % 4 == 0) q[Rnd() % 4] = 0;
  n = 1 / std::sqrt(n + 1e-9f);
  for (int i = 0; i < 4; ++i) Put(ea + 4 * i, Val(mode, q[i] * n));
}
static void Matrix(uint32_t ea, int mode) {
  float q[4], n = 0;
  for (float &x : q) x = U(), n += x * x;
  n = 1 / std::sqrt(n + 1e-9f);
  for (float &x : q) x *= n;
  const float x = q[0], y = q[1], z = q[2], w = q[3];
  float m[12] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 0, 2 * (x * y - z * w), 1 - 2 * (x * x + z * z),
                 2 * (y * z + x * w), 0, 2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y), 0};
  const int shape = Rnd() % 6;
  if (shape == 0) for (float &v : m) v = U() * 4;
  if (shape == 1) for (float &v : m) v = float(int(Rnd() % 3) - 1);
  if (shape == 2) for (int i = 0; i < 12; ++i) m[i] = i % 5 == 0;
  for (int i = 0; i < 12; ++i) Put(ea + 4 * i, Val(mode, m[i]));
  for (int i = 0; i < 4; ++i) Put(ea + 48 + 4 * i, Val(mode, i == 3 ? 1.0f : U() * 100));
}

struct Case {
  const char *name;
  void (*original)(PPCContext &, uint8_t *);
  bool (*native)(PPCContext &, uint8_t *);
  void (*prepare)(PPCContext &, int mode);
  uint32_t given;  // bit n: rn set as the original leaves it
};

static void PrepQuat(PPCContext &c, int mode) {
  Quat(kA + 64, mode);
  c.r3.u64 = Rnd() % 8 ? kB : kA + 64;
  c.r4.u64 = kA + 64 + (Rnd() % 8 ? 0 : Rnd() % 16);
}
static void PrepMat(PPCContext &c, int mode) {
  Matrix(kA + 64, mode);
  c.r3.u64 = Rnd() % 8 ? kB : kA + 64;
  c.r4.u64 = kA + 64;
}
static uint64_t g_walk;
static void PrepKey(PPCContext &c, int mode) {
  uint64_t v = Rnd() << 24 ^ Rnd();
  if (mode == 1) {  // every angle number in turn, the other parts at random or at their ends
    const uint64_t k = g_walk++ & 0x3FFFFF, a = Rnd() % 3 ? Rnd() & 0x1FFFF : Rnd() % 2 ? Rnd() % 4 : 0x1FFFF - Rnd() % 4;
    v = (a | k << 17 | (Rnd() & 15) << 39 | (Rnd() & 31) << 43) << 16 | (Rnd() & 0xFFFF);
  } else if (mode == 2) {  // every first number in turn
    const uint64_t a = g_walk++ & 0x1FFFF, k = Rnd() % 2 ? Rnd() % 9 : 0x3FFFFF - Rnd() % 9;
    v = (a | k << 17 | (Rnd() & 15) << 39) << 16;
  }
  PutU(kA, uint32_t(v >> 32));
  PutU(kA + 4, uint32_t(v));
  c.r3.u64 = Rnd() % 8 ? kB : kA;
  c.r4.u64 = kA;
  c.r5.u64 = Rnd() % 2 ? Rnd() & 0x1FF : 0;
}
static void PrepRay(PPCContext &c, int mode) {
  const int axis = Rnd() % 5;
  for (int i = 0; i < 4; ++i) {
    const float o = U() * 10, m = U() * 10, s = (U() + 1) * 6;
    float d = U();
    if (i == axis) d = Rnd() % 2 ? 0.0f : U() * 0.004f;
    if (axis == 4 && i < 3 && Rnd() % 2) d = m + s * (U() + 1) / 2 - o;  // towards the box
    if (Rnd() % 200 == 0) d *= 1e-3f;
    if (Rnd() % 100 == 0) { const uint32_t k = 0x3B4F3E37; memcpy(&d, &k, 4); }  // its square is the limit itself
    if (i == 3) d = Rnd() % 2 ? 0.0f : 1.0f;
    Put(kA + 4 * i, Val(mode, Rnd() % 16 ? o : m));
    Put(kA + 16 + 4 * i, Val(mode, d));
    Put(kB + 4 * i, Val(mode, m));
    Put(kB + 16 + 4 * i, Val(mode, m + s));
  }
  if (mode == 0 && Rnd() % 2) {  // through an edge or a corner: the ray enters where it leaves, to the last bit or so
    const auto get = [](uint32_t ea) { uint32_t v; memcpy(&v, g_base + ea, 4); v = __builtin_bswap32(v); float f; memcpy(&f, &v, 4); return f; };
    const float by = Rnd() % 2 ? 1.0f : U() + 1.5f;
    for (int i = 0; i < 3; ++i) {
      const float side = get(kB + 4 * i + (Rnd() % 2 ? 16 : 0));
      Put(kA + 16 + 4 * i, (side - get(kA + 4 * i)) * by);
    }
  }
  c.r3.u64 = kA;
  c.r4.u64 = kB;
}
static void PrepBone(PPCContext &c, int mode) {
  for (uint32_t i = 0; i < 0x100; i += 4) Put(kA + 0x400 + i, Val(mode, U() * 3)), Put(kC + i, Val(mode, U() * 3));
  Matrix(kA + 0x400, mode);
  Matrix(kC, mode);
  Quat(kA + 0x400 + 160, mode);
  Quat(kA + 0x400 + 224, mode);
  Quat(kC + 144, mode);
  const int kind = Rnd() % 9;
  g_base[kA + 0x400 + 242] = kind < 4;
  g_base[kA + 0x400 + 243] = uint8_t(kind == 8 ? 0 : Rnd() | 1);
  c.r4.u64 = kA + 0x400;
  c.r5.u64 = Rnd() % 6 ? kB : kA + 0x400 + int(Rnd() % 32) * 16 - 256;
  c.r6.u64 = Rnd() % 6 ? kC : kA + 0x400 + int(Rnd() % 32) * 16 - 256;
}
static const Case kCases[] = {
    {"cle", __imp__sub_8292BA60, fm::TryUnpackKey<PPCContext>, PrepKey, 1 << 4 | 1 << 5 | 1 << 8 | 1 << 9},
    {"quat>mat", __imp__sub_82296108, fm::TryQuatToMatrix<PPCContext>, PrepQuat, 1 << 4 | 1 << 5 | 1 << 6},
    {"mat>quat", __imp__sub_82295E28, fm::TryMatrixToQuat<PPCContext>, PrepMat, 0x7F0},
    {"rayon", __imp__sub_828B3F90, fm::TryRayBox<PPCContext>, PrepRay, 0},
    {"os", __imp__sub_827A79F0, fm::TryBoneMatrix<PPCContext>, PrepBone, 0},
};

static uint8_t g_before[kSize], g_after[kSize];

static bool Kept(const PPCContext &a, const PPCContext &b, uint32_t given, int &which) {
  const PPCRegister *ra = &a.r3, *rb = &b.r3;
  // r3, r0, r1, r2, r4 .. r31 in the context's order
  for (int i = 0; i < 32; ++i) {
    const int n = i == 0 ? 3 : i <= 3 ? i - 1 : i;
    if (n == 0 || (n >= 4 && n <= 12 && !(given >> n & 1))) continue;
    if (ra[i].u64 != rb[i].u64) return which = n, false;
  }
  for (int n = 14; n < 128; ++n)
    if ((n < 32 || n >= 64) && memcmp(&(&a.v0)[n], &(&b.v0)[n], 16)) return which = 1000 + n, false;
  return true;
}

static int g_errors;
static void Compare(const Case &c, int trials, int mode) {
  static PPCContext start, a, b;
  int wrong = 0, wrong_ctx = 0, left = 0, hits = 0;
  for (int t = 0; t < trials; ++t) {
    if (t % 64 == 0) {
      for (uint32_t i = 0; i < sizeof start; i += 8) { const uint64_t r = Rnd() << 20 ^ Rnd(); memcpy(reinterpret_cast<uint8_t *>(&start) + i, &r, 8); }
      start.fpscr = {};
      start.fpscr.InitHost();
    }
    start.r1.u64 = kStack;
    c.prepare(start, mode);
    memcpy(g_before, g_base + kA, kSize);
    a = b = start;
    a.fpscr.InitHost();
    if (t & 1) a.fpscr.enableFlushMode();
    c.original(a, g_base);
    a.fpscr.disableFlushMode();
    memcpy(g_after, g_base + kA, kSize);
    memcpy(g_base + kA, g_before, kSize);
    b.fpscr.InitHost();
    if (t & 1) b.fpscr.enableFlushMode();
    hits += a.r3.u32 == 1;
    const bool done = c.native(b, g_base);
    b.fpscr.disableFlushMode();
    int which = 0;
    if (!done) {  // must have left everything as it was
      ++left;
      b.fpscr = start.fpscr;
      if (memcmp(g_base + kA, g_before, kSize) || memcmp(&b, &start, offsetof(PPCContext, v127) + 16)) {
        if (!wrong++) Say("  %s essai %d: abandon avec des traces\n", c.name, t);
      }
      continue;
    }
    if (memcmp(g_base + kA, g_after, kSize) && !wrong++)
      for (uint32_t i = 0; i < kSize; i += 4)
        if (memcmp(g_base + kA + i, g_after + i, 4)) {
          Say("  %s essai %d: %08X %02X%02X%02X%02X au lieu de %02X%02X%02X%02X\n", c.name, t, kA + i, g_base[kA + i], g_base[kA + i + 1],
              g_base[kA + i + 2], g_base[kA + i + 3], g_after[i], g_after[i + 1], g_after[i + 2], g_after[i + 3]);
          break;
        }
    if (!Kept(a, b, c.given, which) && !wrong_ctx++) Say("  %s essai %d: registre %d\n", c.name, t, which);
  }
  g_errors += wrong + wrong_ctx;
  if (c.given == 0 && c.original == __imp__sub_828B3F90) Say("  touches: %d\n", hits);
  Say("%-9s mode %d: %8d essais, memoire %d, registres %d, laisses a l'original %d\n", c.name, mode, trials, wrong, wrong_ctx, left);
}

#if defined(__SWITCH__)
static double Now() { return armTicksToNs(armGetSystemTick()); }
static void Time(const Case &c) {
  constexpr int kSets = 32;
  static PPCContext in[kSets], ctx;
  static uint8_t mem[kSets][kSize];
  for (int i = 0; i < kSets; ++i) {
    memset(&in[i], 0, sizeof in[i]);
    in[i].fpscr.InitHost();
    in[i].r1.u64 = kStack;
    c.prepare(in[i], 0);
    memcpy(mem[i], g_base + kA, kSize);
  }
  double ns[3];
  for (int k = 0; k < 3; ++k) {  // 0: the loop and copies alone
    double best = 1e18;
    for (int r = 0; r < 60; ++r) {
      double total = 0;
      for (int i = 0; i < kSets; ++i) {
        memcpy(g_base + kA, mem[i], kSize);
        ctx = in[i];
        const double t0 = Now();
        for (int j = 0; j < 40; ++j) {
          ctx.r3 = in[i].r3, ctx.r4 = in[i].r4, ctx.r5 = in[i].r5, ctx.r6 = in[i].r6;
          if (k == 1) c.original(ctx, g_base);
          if (k == 2 && !c.native(ctx, g_base)) c.original(ctx, g_base);
        }
        total += Now() - t0;
        ctx.fpscr.disableFlushMode();
      }
      if (total < best) best = total;
    }
    ns[k] = best / (kSets * 40);
  }
  Say("%-9s ns/appel: original %.0f, natif %.0f, x%.2f\n", c.name, ns[1] - ns[0], ns[2] - ns[0], (ns[1] - ns[0]) / (ns[2] - ns[0]));
}
#endif

// --- the scene loops: guest memory, the stack included, r1, lr and the calls with their arguments ------------------------
REX_EXTERN(__imp__sub_827E0E80);
REX_EXTERN(__imp__sub_827E0958);
REX_EXTERN(__imp__sub_8280E9B0);
REX_EXTERN(__imp__sub_823DC388);
REX_EXTERN(__imp__sub_826C3E50);
constexpr uint32_t kDev = 0x82340000, kTex = 0x82350000, kCommands = 0x82360000;
constexpr uint32_t kSelf = kA, kList = kA + 0x100, kVec = kA + 0x200, kEntries = kA + 0x400, kEntry = 0x300, kBuckets = 0x82320010,
                   kLoop = kA & ~0xFFFFFu, kLoopSize = 0x100000;
static uint64_t g_calls, g_call_count;
static bool g_moves;
static uint32_t GetU(uint32_t ea) { uint32_t v; memcpy(&v, g_base + ea, 4); return __builtin_bswap32(v); }
extern "C" REX_FUNC(__imp__sub_82984A88) { memset(g_base + ctx.r3.u32, ctx.r4.u8, ctx.r5.u32); }
extern "C" REX_FUNC(__imp__sub_827E0C88) {
  for (uint64_t v : {ctx.r3.u64, ctx.r4.u64, ctx.r1.u64, uint64_t(ctx.lr)}) g_calls = (g_calls ^ v) * 0x9E3779B97F4A7C15ull, g_calls ^= g_calls >> 29;
  ++g_call_count;
  // a draw that files another entry: the walk must see it when its bucket comes, and only then
  if (g_moves && g_calls % 3 == 0) PutU(kBuckets + uint32_t(g_calls >> 8 & 0xFFF) * 4, kEntries + 8 * kEntry), PutU(kEntries + 8 * kEntry + 288, 0);
  ctx.r11.u64 = ctx.r4.u64 = ctx.r3.u64 = g_calls;  // what a call may leave in the registers it does not keep
}
extern "C" uint64_t __fast_sub_826CB8F8(PPCContext &__restrict ctx, uint8_t *base, uint64_t r3, uint64_t lr) {
  for (uint64_t v : {r3, ctx.r1.u64, lr}) g_calls = (g_calls ^ v) * 0x9E3779B97F4A7C15ull, g_calls ^= g_calls >> 29;
  ++g_call_count;
  return kCommands + 0x8000;
}
static void PrepBind(PPCContext &c) {
  using namespace fnxf_xiii::scene_loops;
  PutU(kDevice, kDev);
  for (int i = 0; i < 0x40; ++i) PutU(kStack - 0x200 + 8 * i, uint32_t(Rnd()));  // leftovers of the stack: one reaches the commands
  for (int i = 0; i < 16; ++i) {
    PutU(kSlots + 16 * i, uint32_t(Rnd()));
    PutU(kSlots + 16 * i + 4, Rnd() % 2 ? kTex + uint32_t(Rnd() % 32) * 64 : 0);
    PutU(kSlots + 16 * i + 8, Rnd() % 2 ? uint32_t(Rnd()) : 0);
    PutU(kSlots + 16 * i + 12, Rnd() % 2 ? uint32_t(Rnd()) & 0x3FF : Rnd() % 4 ? 0 : uint32_t(Rnd()));
    PutU(kDev + (i + 3159) * 4, Rnd() % 2 ? kTex + uint32_t(Rnd() % 32) * 64 : 0);
    g_base[kDev + 12008 + i] = uint8_t(Rnd());
  }
  for (int i = 0; i < 32 * 16 + 32; ++i) PutU(kTex + 4 * i, uint32_t(Rnd()));
  for (int i = 0; i < 0x780 / 4; ++i) PutU(kDev + 4 * i, uint32_t(Rnd()));
  PutU(kDev + 10908, Rnd() % 3 ? 0 : uint32_t(Rnd()));
  PutU(kDev + 10912, Rnd() % 3 ? 0 : 1u << Rnd() % 32);
  PutU(kDev + 13732, kCommands), PutU(kDev + 13736, kCommands + uint32_t(Rnd() % 6) * 8);
  c.r3.u64 = Rnd() % 4 ? kTex + 0x40 : 0;
}
static void Loops(int trials) {
  using namespace fnxf_xiii::scene_loops;
  static uint8_t before[kLoopSize], after[kLoopSize];
  static PPCContext a, b;
  int wrong = 0, left = 0, same = 0;
  uint64_t calls = 0;
  for (int t = 0; t < trials; ++t) {
    memset(&a, 0, sizeof a);
    a.fpscr.InitHost();
    a.r1.u64 = kStack, a.lr = 0x827D939C;
    const bool walk = t & 1, bind = t % 4 == 2;
    g_moves = t & 2;
    if (walk) {
      const uint32_t n = Rnd() % 5 ? Rnd() % 8 : 0, m = Rnd() % 4 + 1;
      PutU(kSelf + 16, kBuckets), PutU(kSelf + 32, kVec), PutU(kSelf + 36, kVec + 4 * m);
      Put(kSelf + 56, 1000.0f), Put(kSelf + 128, 4.0f), PutU(kSelf + 164, uint32_t(Rnd()));
      for (uint32_t i = 0; i < m; ++i) PutU(kVec + 4 * i, uint32_t(Rnd()));
      PutU(kList + 12, kVec + 0x40), PutU(kList + 16, kVec + 0x40 + 4 * n);
      for (uint32_t i = 0; i < n; ++i) {
        const uint32_t e = kEntries + i * kEntry;
        PutU(kVec + 0x40 + 4 * i, e);
        Put(e + 292, Rnd() % 4 ? (U() + 1) * 520 : Rnd() % 2 ? -1.0f : 1023.75f);
        PutU(e + 280, Rnd() % 3 ? 0 : uint32_t(Rnd())), PutU(e + 284, Rnd() % 3 ? 0 : uint32_t(Rnd()));
      }
      for (uint32_t i = 0; i < 4096; ++i) PutU(kBuckets + 4 * i, uint32_t(Rnd()));
      a.r3.u64 = kSelf, a.r4.u64 = kList, a.r5.u64 = Rnd() % (m + 1);
    } else if (bind) {
      PrepBind(a);
    } else {
      const int n = int(Rnd() % 20) - 2;
      PutU(kSelf + 16, kVec), PutU(kSelf + 20, uint32_t(kVec + 36 * n + int(Rnd() % 36)));
      for (int i = 0; i < 18 * 9; ++i) PutU(kVec + 4 * i, uint32_t(Rnd()));
      for (int i = 0; i < 18; ++i) {
        PutU(kVec + 36 * i, Rnd() % 300 ? Rnd() % 16 : 16 + Rnd() % 4);
        PutU(kVec + 36 * i + 28, Rnd() % 3 ? uint32_t(Rnd()) : 0), PutU(kVec + 36 * i + 32, Rnd() % 32);
        PutU(kEntries + 8 * i, Rnd() % 3 ? uint32_t(Rnd()) : 0);
      }
      for (int i = 0; i < 0x120; i += 4) PutU(kSlots + i, uint32_t(Rnd()));
      a.r3.u64 = kSelf, a.r4.u64 = Rnd() % 2 ? kEntries : 0;
    }
    b = a;
    uint8_t slots[0x120], got[0x120];
    memcpy(slots, g_base + kSlots, sizeof slots), memcpy(before, g_base + kLoop, kLoopSize);
    // the store cards: the pages of this memory and the table's (the PC build has them; the stack's pages have none here)
    uint8_t cards[0x101], cards_native[0x101];
    const auto Cards = [](uint8_t *to) {
#if !defined(__SWITCH__)
      if (to) memcpy(to, g_base + (kLoop >> 12), 0x100), to[0x100] = g_base[kSlots >> 12];
      memset(g_base + (kLoop >> 12), 1, 0x100), g_base[kSlots >> 12] = 1;
#endif
      if (to) to[(kStack - kLoop) >> 12] = to[((kStack - kLoop) >> 12) - 1] = 1;
    };
    memset(cards, 1, sizeof cards), memset(cards_native, 1, sizeof cards), Cards(nullptr);
    g_calls = 1, g_call_count = 0;
    (walk ? __imp__sub_827E0E80 : bind ? __imp__sub_823DC388 : __imp__sub_8280E9B0)(a, g_base);
    a.fpscr.disableFlushMode();
    const uint64_t want = g_calls;
    Cards(cards);
    calls += g_call_count;
    memcpy(got, g_base + kSlots, sizeof got), memcpy(after, g_base + kLoop, kLoopSize);
    memcpy(g_base + kSlots, slots, sizeof slots), memcpy(g_base + kLoop, before, kLoopSize);
    g_calls = 1;
    const bool done = walk ? TryBuckets<__imp__sub_82984A88, __imp__sub_827E0958, __imp__sub_827E0C88>(b, g_base)
                    : bind ? TryBindSlots<__imp__sub_826C3E50>(b, g_base) : TryFillSlots(b, g_base);
    b.fpscr.disableFlushMode();
    Cards(cards_native);
    if (!done) {
      ++left;
      if (memcmp(slots, g_base + kSlots, sizeof slots) || memcmp(before, g_base + kLoop, kLoopSize) || g_calls != 1) ++wrong;
    } else if (memcmp(got, g_base + kSlots, sizeof got) || memcmp(after, g_base + kLoop, kLoopSize) || g_calls != want || a.r1.u64 != b.r1.u64 ||
               memcmp(cards, cards_native, sizeof cards)) {
      if (!wrong++) {
        uint32_t at = 0;
        while (at < kLoopSize && after[at] == g_base[kLoop + at]) ++at;
        Say("  boucles essai %d (%d): appels %d, table %d, cartes %d, memoire %08X\n", t, t % 4, g_calls != want, memcmp(got, g_base + kSlots, sizeof got) != 0,
            memcmp(cards, cards_native, sizeof cards) != 0, kLoop + at);
      }
    } else {
      ++same;
    }
  }
  g_errors += wrong;
  Say("boucles de scene: %d essais, %llu appels, identiques %d, laisses a l'original %d, differences %d\n", trials, (unsigned long long)calls, same, left, wrong);
}

int main(int argc, char **argv) {
  int scale = 1, only = -1;
#if defined(__SWITCH__)
  consoleInit(nullptr);
  g_file = fopen("sdmc:/switch/fight_math_test.txt", "w");
  uint8_t *raw = static_cast<uint8_t *>(aligned_alloc(0x1000, 0xC40000));
  memset(raw, 0, 0xC40000);
  g_base = raw - 0x82000000ull;  // (built without the store cards)
#else
  if (argc > 1) g_seed = strtoull(argv[1], nullptr, 0) * 0x9E3779B97F4A7C15ull | 1;
  if (argc > 2) scale = atoi(argv[2]);
  if (argc > 3) only = atoi(argv[3]);
  g_base = static_cast<uint8_t *>(VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS));
  VirtualAlloc(g_base, 0x100000, MEM_COMMIT, PAGE_READWRITE);
  VirtualAlloc(g_base + 0x82000000, 0xC40000, MEM_COMMIT, PAGE_READWRITE);
#endif
  for (const Constant &k : kConstants)
    for (int i = 0; i < 4; ++i) PutU(k.ea + 4 * i, k.v[i]);
  Say("Calculs de combat natifs contre originaux\n");
  // the constants the key function copies on its first calls
  {
    static PPCContext c;
    memset(&c, 0, sizeof c);
    c.fpscr.InitHost();
    c.r1.u64 = kStack;
    PrepKey(c, 0);
    const bool early = fm::TryUnpackKey(c, g_base);
    __imp__sub_8292BA60(c, g_base);
    c.fpscr.disableFlushMode();
    if (early) ++g_errors, Say("  cle: a repondu avant la copie des constantes\n");
  }
  Loops(6000 * scale);
#if defined(__SWITCH__)
  for (const Case &c : kCases) Time(c);
#endif
  // the key's first number: one rounding gives what the original's two do, for each of its values
  int twice = 0;
  for (uint32_t a = 0; a < 1 << 17; ++a) {
    volatile float w = float(int32_t(a)) * std::bit_cast<float>(0x37000040u);
    for (int i = 0; i < 2; ++i) {
      const float x = w, one = fm::OneLessSquare(x), two = -float(std::fma(double(x), double(x), -1.0));
      if (std::bit_cast<uint32_t>(one) != std::bit_cast<uint32_t>(two)) ++twice;
      w = two;
    }
  }
  Say("arrondi simple de la cle: %d differences\n", twice);
  g_errors += twice;
  for (const Case &c : kCases)
    for (int mode = 0; mode < 3 && (only < 0 || only == &c - kCases); ++mode) Compare(c, (&c == kCases ? 4 : 1) * 100000 * scale, mode);
#if !defined(__SWITCH__)
  // the cards of the pages written, and no other
  int cards = 0;
  for (const Case &c : kCases) {
    static PPCContext a, b;
    for (int t = 0; t < 2000; ++t) {
      uint8_t want[0x40], got[0x40];
      memset(&a, 0, sizeof a);
      a.fpscr.InitHost();
      a.r1.u64 = kStack;
      c.prepare(a, 0);
      b = a;
      const uint32_t first = kA >> 12;
      memcpy(g_before, g_base + kA, kSize);
      memset(g_base + first, 1, 0x40);
      c.original(a, g_base);
      a.fpscr.disableFlushMode();
      memcpy(want, g_base + first, 0x40);
      want[(kStack >> 12) - first] = want[(kStack >> 12) - first - 1] = 1;  // the original's stack scratch
      memcpy(g_base + kA, g_before, kSize);
      memset(g_base + first, 1, 0x40);
      const bool done = c.native(b, g_base);
      b.fpscr.disableFlushMode();
      memcpy(got, g_base + first, 0x40);
      if (done && memcmp(want, got, 0x40)) ++cards;
    }
  }
  Say("cartes de pages: %d differences\n", cards);
  g_errors += cards;
#if !defined(FM_NO_TABLE)
  // the one-lane reciprocal square root estimate against xenia-edge's own interpolation, every key and exponent
  int est = 0;
  for (uint32_t exp = 1; exp < 255; ++exp)
    for (uint32_t key = 0; key < 1 << 14; ++key) {
      namespace e = rex::ppc::vmx_est;
      const uint32_t man = key << 9, seg = ((exp & 1) << 4) | (man >> 19), k = (man >> 9) & 0x3FF;
      const uint32_t r = (((380 - exp) >> 1) << 23) | (e::kRsqrtBase[seg] - ((e::kRsqrtSlope[seg] * k) >> 2) - ((e::kRsqrtRound[seg] >> (k & 7)) & 1));
      const uint32_t x = e::XeniaVRsqrte(exp << 23 | man);
      if ((r ^ x) & 0x7FFFFF) ++est;
    }
  Say("estimation 1/racine: %d differences\n", est);
  g_errors += est;
#endif
#endif
  Say(g_errors ? "ECHEC: %d\n" : "TOUT EST IDENTIQUE\n", g_errors);
#if defined(__SWITCH__)
  fclose(g_file);
  PadState pad;
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&pad);
  while (appletMainLoop()) {
    padUpdate(&pad);
    if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
    consoleUpdate(nullptr);
  }
  consoleExit(nullptr);
#endif
  return g_errors != 0;
}
