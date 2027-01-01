// perf/exact-cpu (2026-12-30): app/src/cpu/fnxf_xiii_effect_take.h and the calls tools/effect_take.py puts into the game's code, on
// lists of effects made at random.
//
// Alone: each of the game's four functions that empty a list runs twice from the same memory and registers, once with its own code
// (the call answers "the game's code is to do it"), once with the native take. The functions they call are counted and not run, and
// leave other values in the registers a function may change. The two runs must make the same calls, with every register equal at each
// of them, and leave the same memory and the same registers.
// "threads": four threads empty the same lists, each turn by the native code or by the game's at random (a trial changes side in the
// middle of a phase): every effect to one thread, each thread's in the order of the list, the next phase only once all are done.
//
//   python tools/game_functions.py --gen TREE --out game.inc 8274B6A8 8274B7E0 8274D028 8274D3B8 --registers --stub 8274AFC0 8274B028 8274C630
//     8274D228 827F8C18 827520D8 82752160 82226FB0 827F9158 82756FF8 82757418 82757010 82757058 82757460
//     (TREE: the generated code once tools/effect_take.py has run)
//   clang++ (flags of tools/args_difftest/build.py, -I of game.inc) sdk/tests/effect_take_test.cpp -o ett.exe
//   ett.exe ROUNDS SEED [threads]
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

#define NOMINMAX
#include <windows.h>

#include "fnxf_xiii_init.h"

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

static void Stub(PPCContext &ctx, u8 *base, u32 a);
static void GameIndirect(PPCContext &ctx, u8 *base, u32 a) { Stub(ctx, base, a); }
#define GAME_STUB(a) Stub(ctx, base, a)
// guest_atomic_lock_mode 0, the only one the native take is for
#undef REX_CHECK_GLOBAL_LOCK
#undef REX_ENTER_GLOBAL_LOCK
#undef REX_LEAVE_GLOBAL_LOCK
#define REX_CHECK_GLOBAL_LOCK() u64(0x8000)
#define REX_ENTER_GLOBAL_LOCK() ((void)0)
#define REX_LEAVE_GLOBAL_LOCK() ((void)0)
static u32 g_traps = 0;
#define ppc_trap(c, b, type) ((void)++g_traps)
#include "game.inc"

#include "cpu/fnxf_xiii_effect_take.h"

namespace et = fnxf_xiii::effect_take;

constexpr u32 H = 0x40000000, kAll = 0x40000, kStack = 0x50000000, kStackSize = 0x10000, kData = 0x82C08000;
constexpr u32 kManager = H + 0x100, kBarrier = H + 0x800, kViews = H + 0x900, kView = H + 0xA00, kFound = H + 0xC00, kHolder = H + 0xD00,
              kVtable = H + 0x1000, kNodes = H + 0x2000, kObjects = H + 0x8000, kRow = H + 0x3F000;
constexpr u32 kHeads[] = {0x82C086DC, 0x82C086E0, 0x82C086E8, 0x82C086F0, 0x82C086F4};

static u8 *base;
static std::mt19937_64 rng;
static u32 Rand(u32 n) { return u32(rng() % n); }
static void W(u32 a, u32 v) { v = et::Swap(v); std::memcpy(base + a, &v, 4); }
static u32 R(u32 a) { u32 v; std::memcpy(&v, base + a, 4); return et::Swap(v); }

// ---- alone
struct Call {
  u32 what;
  PPCContext ctx;
};
static std::vector<Call> *g_calls;
static u64 g_noise, g_turn;
static int g_native, g_takes, g_begins;
static u32 g_wrong;

static u64 Noise() {
  g_noise = g_noise * 6364136223846793005ull + 1442695040888963407ull;
  return g_noise ^ g_noise >> 31;
}

static void Alone(PPCContext &ctx, u32 a) {
  Call c;
  c.what = a;
  std::memcpy(&c.ctx, &ctx, sizeof ctx);
  g_calls->push_back(c);
  const u32 r4 = ctx.r4.u32;
  for (auto *r : {&ctx.r0, &ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10, &ctx.r11, &ctx.r12})
    r->u64 = Noise();
  switch (a) {
    case 0x8274AFC0u: ctx.r3.u64 = (Noise() & ~0xFFull) | (Noise() % 4 != 0); break;  // the one that prepares the list
    case 0x827520D8u: ctx.r3.u64 = kView + 0x40 * (r4 % 4); break;
    case 0x827F9158u: ctx.r3.u64 = kFound; break;
    case 0x82000014u: ctx.r3.u64 = kHolder + 0x40; break;
    case 0x82000018u: ctx.r3.u64 = kHolder + 0x80; break;
    default: break;
  }
}

// ---- threads
constexpr int kThreads = 4, kMany = 600;
static std::atomic<u32> g_arrived, g_phase, g_run, g_effects_done;
static std::atomic<int> g_taken[kMany];
static std::atomic<bool> g_bad;
static u32 g_list_length;
static thread_local u32 t_last;
static thread_local u64 t_noise;
static bool g_threads;

static u32 Mine() { return u32((t_noise = t_noise * 6364136223846793005ull + 1442695040888963407ull) >> 40); }

static void Threads(PPCContext &ctx, u32 a) {
  if (a == 0x82000100u + 216 || a == 0x82000100u + 204 || a == 0x8274C630u) {
    const u32 object = a == 0x8274C630u ? ctx.r4.u32 : ctx.r3.u32, i = (object - kObjects) / 0x200;
    if (i >= g_list_length || g_taken[i].fetch_add(1) != 0 || (t_last != ~0u && i <= t_last))
      g_bad = true;
    t_last = i;
    for (u32 k = Mine() % 64; k; --k)
      _mm_pause();
    g_effects_done.fetch_add(1);
  }
  ctx.r3.u64 = 0;
  for (auto *r : {&ctx.r0, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10, &ctx.r11, &ctx.r12})
    r->u64 = Mine();
}

static void Stub(PPCContext &ctx, u8 *, u32 a) { g_threads ? Threads(ctx, a) : Alone(ctx, a); }

extern "C" uint64_t FnxfXiiiEffectTake(PPCContext &__restrict, uint8_t *b, uint32_t head) {
  if (g_threads ? Mine() % 3 == 0 : !g_native)
    return ~uint64_t(0);
  if (!g_threads)
    ++g_takes;
  const u64 took = et::Take(b, head);
#ifndef EFFECT_TAKE_NO_CARD
  b[head >> 12] = 0;
#endif
  return took;
}
extern "C" void FnxfXiiiEffectBegin(PPCContext &__restrict, uint8_t *b, uint32_t node, uint32_t phase) {
  if (g_threads)
    return;
  ++g_begins;
  u32 v;
  std::memcpy(&v, b + node + 4, 4);
  if (et::Swap(v) - kObjects >= 0x30000 || phase > 4)
    ++g_wrong;
}

static void Fill(PPCContext &ctx) {
  auto *p = reinterpret_cast<u64 *>(&ctx);
  for (size_t i = 0; i < sizeof ctx / 8; ++i)
    p[i] = Noise();
}

// The registers the game sees (the rest of the context is the recompiler's own).
static bool Same(const PPCContext &a, const PPCContext &b, const char *&what) {
#define SAME(x)                                 \
  if (std::memcmp(&a.x, &b.x, sizeof a.x)) {    \
    what = #x;                                  \
    return false;                               \
  }
  SAME(r0) SAME(r1) SAME(r2) SAME(r3) SAME(r4) SAME(r5) SAME(r6) SAME(r7) SAME(r8) SAME(r9) SAME(r10) SAME(r11) SAME(r12) SAME(r13)
  SAME(r14) SAME(r15) SAME(r16) SAME(r17) SAME(r18) SAME(r19) SAME(r20) SAME(r21) SAME(r22) SAME(r23) SAME(r24) SAME(r25) SAME(r26)
  SAME(r27) SAME(r28) SAME(r29) SAME(r30) SAME(r31) SAME(lr) SAME(ctr) SAME(msr) SAME(f0) SAME(f1) SAME(f13) SAME(f31) SAME(v0) SAME(v127)
  SAME(reserve_valid)
#undef SAME
  return true;
}

static void World() {
  for (u32 a = H; a < H + kAll; a += 8) {
    const u64 v = rng();
    std::memcpy(base + a, &v, 8);
  }
  for (u32 a = kData; a < kData + 0x1000; a += 4)
    W(a, Rand(1000));
  const u32 effects = Rand(4) == 0 ? Rand(2) : Rand(14);
  // the nodes and the effects anywhere, not in the order of the list
  std::vector<u32> nodes(64), objects(64);
  for (u32 i = 0; i < 64; ++i) nodes[i] = kNodes + 16 * i, objects[i] = kObjects + 0x200 * i;
  std::shuffle(nodes.begin(), nodes.end(), rng);
  std::shuffle(objects.begin(), objects.end(), rng);
  u32 first[5];
  for (u32 l = 0; l < 5; ++l) {
    const u32 n = l == 0 ? effects : Rand(6), from = l * 12;
    first[l] = n ? nodes[from] : 0;
    for (u32 i = 0; i < n && i < 12; ++i) {
      W(nodes[from + i], i + 1 < n && i + 1 < 12 ? nodes[from + i + 1] : 0);
      W(nodes[from + i] + 4, objects[from + i]);
    }
  }
  for (u32 o : objects) {
    W(o, kVtable);
    W(o + 176, Rand(3) ? H + 0x3000 : 0);
  }
  for (u32 k = 0; k < 256; k += 4) W(kVtable + k, 0x82000100u + k);
  W(kVtable + 20, 0x82000014u);
  W(kVtable + 24, 0x82000018u);
  W(kManager + 68, first[0]);
  W(kManager + 80, first[Rand(5)]);
  W(kManager + 92, first[Rand(5)]);
  W(kManager + 76, kVtable), W(kManager + 88, kVtable);
  W(kManager + 192, kViews);
  W(kManager + 204, kBarrier);
  W(kManager + 212, kHolder);
  base[kManager + 261] = u8(Rand(2));
  W(kViews + 36, Rand(4));
  for (u32 v = 0; v < 4; ++v) {
    base[kView + 0x40 * v + 8] = u8(Rand(4) != 0);
    base[kView + 0x40 * v + 20] = u8(Rand(2));
    W(kView + 0x40 * v + 12, kHolder);
    W(kView + 0x40 * v + 16, kHolder);
  }
  W(kHolder, kVtable), W(kHolder + 0x40, kVtable), W(kHolder + 0x80, kVtable);
  const u32 row = Rand(5);
  for (u32 i = 0; i < row; ++i) W(kRow + 4 * i, objects[i]);
  W(kFound, kFound + 0x20), W(kFound + 12, kRow), W(kFound + 16, kRow + 4 * row);
  W(kFound + 0x20, kFound + 0x30), W(kFound + 0x30 + 16, kRow + 4 * row);
  // the word each list starts from: what another thread put there, or nothing
  for (u32 l = 0; l < 5; ++l) W(kHeads[l], first[Rand(5)] * (Rand(4) != 0));
  W(0x82C086EC, kHolder);
}

static void Run(u32 f, PPCContext &ctx) {
  switch (f) {
    case 0: ctx.r3.u64 = __fast_sub_8274B6A8(ctx, base, ctx.r3.u64, ctx.r4.u64, ctx.r5.u64, ctx.lr); break;
    case 1: ctx.r3.u64 = __fast_sub_8274B7E0(ctx, base, ctx.r3.u64, ctx.r4.u64, ctx.r5.u64, ctx.r6.u64, ctx.lr); break;
    case 2: ctx.r3.u64 = __fast_sub_8274D028(ctx, base, ctx.r3.u64, ctx.r4.u64, ctx.r5.u64, ctx.r6.u64, ctx.lr); break;
    default: __imp__sub_8274D3B8(ctx, base);
  }
}

static int TestAlone(u64 rounds) {
  static u8 before[kAll + 0x1000 + kStackSize], after[kAll + 0x1000 + kStackSize + 0x200];
  const auto keep = [&](u8 *to) {
    std::memcpy(to, base + H, kAll), std::memcpy(to + kAll, base + kData, 0x1000), std::memcpy(to + kAll + 0x1000, base + kStack, kStackSize);
  };
  const auto put = [&](const u8 *from) {
    std::memcpy(base + H, from, kAll), std::memcpy(base + kData, from + kAll, 0x1000), std::memcpy(base + kStack, from + kAll + 0x1000, kStackSize);
  };
  u64 calls = 0, taken = 0, empty = 0;
  for (u64 round = 0; round < rounds; ++round) {
    World();
    keep(before);
    const u32 f = u32(round % 4);
    std::vector<Call> made[2];
    PPCContext end[2];
    const u64 noise = rng();
    static u8 cards[2][0x100000];
    for (int native = 0; native < 2; ++native) {
      put(before);
      std::memset(base + (H >> 12), 0xFF, 0x100), std::memset(base + (kData >> 12), 0xFF, 1), std::memset(base + (kStack >> 12), 0xFF, 0x10);
      PPCContext ctx;
      g_noise = noise;
      Fill(ctx);
      ctx.task_touched = nullptr;
      ctx.r1.u64 = kStack + 0xF000;
      ctx.r13.u64 = kStack + 0x100;
      ctx.r3.u64 = kManager;
      ctx.reserve_valid = 0;
      ctx.lr = 0x82001234;
      ctx.msr = 0x9030;
      g_calls = &made[native];
      g_native = native;
      Run(f, ctx);
      std::memcpy(&end[native], &ctx, sizeof ctx);
      if (!native)
        keep(after);
      std::memcpy(cards[native], base + (H >> 12), 0x40), cards[native][0x40] = base[kData >> 12];
    }
    const char *what = "";
    bool same = made[0].size() == made[1].size();
    size_t at = 0;
    for (; same && at < made[0].size(); ++at)
      if (made[0][at].what != made[1][at].what || !Same(made[0][at].ctx, made[1][at].ctx, what))
        same = false;
    if (same && !Same(end[0], end[1], what))
      same = false;
    if (same && (std::memcmp(after, base + H, kAll) || std::memcmp(after + kAll, base + kData, 0x1000) ||
                 std::memcmp(after + kAll + 0x1000, base + kStack, kStackSize)))
      same = false, what = "memory";
    if (same && std::memcmp(cards[0], cards[1], 0x41))
      same = false, what = "cards";
    if (!same) {
      std::printf("round %llu, function %u: different (%s, call %zu of %zu / %zu)\n", (unsigned long long)round, f, what, at, made[0].size(),
                  made[1].size());
      return 1;
    }
    calls += made[0].size();
    for (auto &c : made[0]) taken += c.what > 0x82000100u && c.what < 0x82000200u;
    empty += made[0].size() < 3;
  }
  std::printf("%llu rounds, %llu calls, %llu effects, %d native takes, %d begun, %llu nearly empty; %u wrong, %u traps\n", (unsigned long long)rounds,
              (unsigned long long)calls, (unsigned long long)taken, g_takes, g_begins, (unsigned long long)empty, g_wrong, g_traps);
  return g_wrong != 0;
}

static int TestThreads(u64 rounds) {
  g_threads = true;
  for (u32 i = 0; i < kMany; ++i) {
    W(kObjects + 0x200 * i, kVtable);
    base[kObjects + 0x200 * i + 460] = 0;
  }
  for (u32 k = 0; k < 256; k += 4) W(kVtable + k, 0x82000100u + k);
  W(kManager + 204, kBarrier);
  std::vector<std::thread> threads;
  std::atomic<u32> ready{0};
  u64 effects = 0;
  static std::atomic<u32> results;
  for (int t = 0; t < kThreads; ++t)
    threads.emplace_back([&, t] {
      t_noise = 1000 + t;
      for (u64 round = 0; round < rounds; ++round) {
        while (g_run.load(std::memory_order_acquire) != u32(round) + 1) _mm_pause();
        PPCContext ctx;
        std::memset(&ctx, 0, sizeof ctx);
        ctx.r1.u64 = kStack + 0x3000 * (t + 1);
        ctx.r13.u64 = kStack + 0x100;
        ctx.r3.u64 = kManager;
        ctx.r6.u64 = 1;
        ctx.lr = 0x82001234;
        t_last = ~0u;
        Run(u32(round % 3), ctx);
        results.fetch_add(ctx.r3.u32);
        ready.fetch_add(1, std::memory_order_release);
      }
    });
  int bad = 0;
  for (u64 round = 0; round < rounds; ++round) {
    const u32 n = Rand(8) == 0 ? Rand(3) : 1 + Rand(kMany - 1);
    g_list_length = n;
    // the list is in the order of the effects, its nodes anywhere
    const u32 step = 7;
    for (u32 i = 0; i < n; ++i) {
      const auto node = [&](u32 k) { return kNodes + 16 * (k * step % kMany); };
      W(node(i), i + 1 < n ? node(i + 1) : 0);
      W(node(i) + 4, kObjects + 0x200 * i);
      g_taken[i] = 0;
    }
    W(kHeads[round % 3], n ? kNodes : 0);
    results = 0;
    g_effects_done = 0;
    ready = 0;
    g_run.store(u32(round) + 1, std::memory_order_release);
    while (ready.load(std::memory_order_acquire) != kThreads) _mm_pause();
    for (u32 i = 0; i < n; ++i) bad += g_taken[i] != 1;
    bad += g_bad || g_effects_done != n || results != n || R(kHeads[round % 3]) != 0;
    effects += n;
    if (bad) {
      std::printf("round %llu, %u effects: done %u, returned %u, bad %d\n", (unsigned long long)round, n, g_effects_done.load(), results.load(), bad);
      break;
    }
  }
  if (bad) std::fflush(stdout), std::_Exit(1);
  for (auto &t : threads) t.join();
  std::printf("%d threads, %llu lists, %llu effects, each one once\n", kThreads, (unsigned long long)rounds, (unsigned long long)effects);
  return 0;
}

int main(int argc, char **argv) {
  const u64 rounds = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : 10000;
  rng.seed(argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1);
  base = static_cast<u8 *>(VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS));
  for (auto [a, n] : {std::pair<u32, u32>{0, 0x100000}, {H, 0x100000}, {kStack, kStackSize + 0x10000}, {kData & ~0xFFFFu, 0x10000}})
    if (!VirtualAlloc(base + a, n, MEM_COMMIT, PAGE_READWRITE))
      return 2;
  return argc > 3 ? TestThreads(rounds) : TestAlone(rounds);
}
