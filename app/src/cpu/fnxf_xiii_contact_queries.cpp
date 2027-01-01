// perf/exact-cpu (2026-12-30): fnxf_xiii_shared_contact_queries, the characters' questions to the physics answered by several threads at
// once when nothing is touched (cpu/fnxf_xiii_contact_queries.h: what, why, and why the answer is the same).
//
// tools/contact_queries.py puts the two calls below into the game's function that moves a character by one step: the first right before
// it takes the lock of the physics, the second right after it has given it back.
//
// Init-only. Switch only.
#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/frame_latency.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

#if defined(__SWITCH__)
#include <switch.h>

#include "fnxf_xiii_contact_queries.h"
#include "fnxf_xiii_once.h"
#include "fnxf_xiii_shared_door.h"
#endif

REXCVAR_DEFINE_BOOL(fnxf_xiii_shared_contact_queries, true, "fnxf_xiii",
                    "CPU: the characters' questions to the physics (does this body touch anything here?) are asked by several threads at "
                    "once when the answer is no, instead of one at a time. Same answers")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(fnxf_xiii_diag_contact_queries, 0, "fnxf_xiii",
                     "Diagnostic (with fnxf_xiii_shared_contact_queries): 1: a [contacts] line in the game log every 10 s, how many questions "
                     "several threads could ask at once and why the others could not; 2: each one is also asked again with the game's "
                     "own code under the game's lock, and the two answers and what they leave are compared")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__) && !defined(FNXF_XIII_MEM_SIM)  // (that build notes every access of the game's own code)

// cpu/fnxf_xiii_native_locks.cpp
fnxf_xiii::SharedDoor *FnxfXiiiLockDoor(const uint8_t *base, uint32_t lock, const uint32_t *&word);
void FnxfXiiiLockHold(const uint8_t *base, uint32_t lock, bool hold);

namespace {

using namespace fnxf_xiii::contact_queries;
using Functions = Calls<PPCContext>;

constexpr uint32_t kWorldLock = 876;    // in the game's object around the physics: the mutex
constexpr uint64_t kRetryNs = 10'000;  // as long as a held game mutex is retried (fnxf_xiii_native_game_locks_spin_us)

enum Outcome : uint32_t { kNothing, kSomething, kHeld, kOther, kOutcomes };
struct {
  std::atomic<uint32_t> count[kOutcomes]{};
  std::atomic<uint32_t> checked{0}, differ{0};
  std::atomic<uint64_t> ticks{0}, longest{0}, since{0}, swaps{0};
  std::atomic<bool> reporting{false};
} g_seen;

// The door of the mutex, for who takes the physics' own lock; null until the first question.
std::atomic<fnxf_xiii::SharedDoor *> g_door{nullptr};

[[gnu::noinline]] void WaitForReaders(fnxf_xiii::SharedDoor &door) {
  const uint64_t start = armGetSystemTick(), budget = armNsToTicks(20'000);
  door.WaitReaders([&](uint32_t) {
    if (armGetSystemTick() - start >= budget) {
      svcSleepThread(10'000);
      return;
    }
    for (int i = 0; i < 16; ++i)
      asm volatile("yield");
  });
}

inline bool On() {
  static std::atomic<int8_t> flag{-1};
  return fnxf_xiii::OnceFlag(flag, [] { return REXCVAR_GET(fnxf_xiii_shared_contact_queries); }) && !RexAbFlipped(kRexAbSharedQueries);
}
inline bool DiagOn() {
  static std::atomic<int8_t> flag{-1};
  return fnxf_xiii::OnceFlag(flag, [] { return REXCVAR_GET(fnxf_xiii_diag_contact_queries) != 0; });
}
inline bool CheckOn() {
  static std::atomic<int8_t> flag{-1};
  return fnxf_xiii::OnceFlag(flag, [] { return REXCVAR_GET(fnxf_xiii_diag_contact_queries) == 2; });
}

// The calling thread's place at the door, kReaders when there is none left.
uint32_t Reader() {
  static std::atomic<uint32_t> taken{0};
  static thread_local uint32_t mine = ~0u;
  if (mine == ~0u) [[unlikely]]
    mine = std::min(taken.fetch_add(1, std::memory_order_relaxed), fnxf_xiii::SharedDoor::kReaders);
  return mine;
}

// ---- fnxf_xiii_diag_contact_queries ----
constexpr uint32_t kPlaces = 16, kPlaceBytes = 96;
struct {
  bool active, nothing;
  uint32_t lock, places, at[kPlaces];
  uint8_t left[kPlaces][kPlaceBytes];
} thread_local t_check{};

// The places of the body's shapes as the native code left them, then made unlike anything the game's code writes.
void Remember(uint8_t *base, uint32_t body) {
  const uint32_t physics = Word(base, kPhysics);
  t_check.places = 0;
  for (uint32_t part = Word(base, body + 16); part && t_check.places < kPlaces; part = Word(base, part + 20)) {
    const uint32_t at = Elements(base, physics + 164) + Word(base, part + 12) * kPlace, k = t_check.places++;
    t_check.at[k] = at;
    std::memcpy(t_check.left[k], base + at, kPlaceBytes);
    std::memset(base + at, 0xEE, kPlaceBytes);
  }
}

void Report() {
  const uint64_t now = armGetSystemTick();
  uint64_t since = g_seen.since.load(std::memory_order_relaxed);
  if (!since) {
    if (g_seen.since.compare_exchange_strong(since, now))
      g_seen.swaps.store(rex::latency::SwapCount(), std::memory_order_relaxed);
    return;
  }
  if (armTicksToNs(now - since) < 10'000'000'000ull || g_seen.reporting.exchange(true))
    return;
  const uint64_t swaps = rex::latency::SwapCount();
  const double frames = double(std::max<uint64_t>(1, swaps - g_seen.swaps.exchange(swaps)));
  g_seen.since.store(now, std::memory_order_relaxed);
  uint32_t n[kOutcomes];
  for (uint32_t i = 0; i < kOutcomes; ++i)
    n[i] = g_seen.count[i].exchange(0, std::memory_order_relaxed);
  const uint32_t asked = std::max(1u, n[kNothing] + n[kSomething]);
  REXLOG_INFO("[contacts] {:.0f} frames: {:.1f} questions a frame answered together (nothing touched), then under the lock {:.2f} for "
              "a shape that may be touched, {:.2f} because it was held, {:.2f} for another reason; {:.2f} us each, the longest {:.0f} us; "
              "{} checked, {} differ",
              frames, n[kNothing] / frames, n[kSomething] / frames, n[kHeld] / frames, n[kOther] / frames,
              double(armTicksToNs(g_seen.ticks.exchange(0))) * 1e-3 / asked, double(armTicksToNs(g_seen.longest.exchange(0))) * 1e-3,
              g_seen.checked.load(std::memory_order_relaxed), g_seen.differ.load(std::memory_order_relaxed));
  g_seen.reporting.store(false);
}
[[gnu::noinline, gnu::cold]] void Count(Outcome o, uint64_t ticks) {
  g_seen.count[o].fetch_add(1, std::memory_order_relaxed);
  if (ticks) {
    g_seen.ticks.fetch_add(ticks, std::memory_order_relaxed);
    uint64_t m = g_seen.longest.load(std::memory_order_relaxed);
    while (ticks > m && !g_seen.longest.compare_exchange_weak(m, ticks, std::memory_order_relaxed)) {
    }
  }
  Report();
}

// The native code runs with the game's lock held, which stays so until the game's own code has run too (End).
[[gnu::noinline, gnu::cold]] uint32_t Checked(PPCContext &ctx, uint8_t *base, uint32_t world, uint32_t mover, uint32_t body, uint32_t second,
                                              const Functions &calls) {
  t_check.lock = Word(base, world + kWorldLock);
  FnxfXiiiLockHold(base, t_check.lock, true);
  const uint64_t t0 = armGetSystemTick();
  t_check.nothing = Ask(ctx, base, mover, body, second, calls);
  Count(t_check.nothing ? kNothing : kSomething, armGetSystemTick() - t0);
  t_check.active = true;
  if (t_check.nothing && Word(base, ctx.r1.u32 + kLayers))
    Remember(base, body);
  else
    t_check.places = 0;
  ctx.r3.u64 = world;
  return 0;
}

}  // namespace

#endif  // __SWITCH__

// The game's function is about to take the lock of the physics (`world`: its object around it) to ask what `body` touches, moved by the
// vector on its stack; `second`: another body of the same mover, or 0. 1: it touches nothing, all that the game's code does under the lock
// is done. 0: that code has to run (r3 is still `world`).
extern "C" uint32_t FnxfXiiiContactQuery(PPCContext &__restrict ctx, uint8_t *base, uint32_t world, uint32_t mover, uint32_t body,
                                         uint32_t second, void (*layers)(PPCContext &__restrict, uint8_t *),
                                         uint64_t (*matrix)(PPCContext &__restrict, uint8_t *, uint64_t, uint64_t, uint64_t),
                                         void (*multiply)(PPCContext &__restrict, uint8_t *),
                                         uint64_t (*bounds)(PPCContext &__restrict, uint8_t *, uint64_t, uint64_t)) {
#if defined(__SWITCH__) && !defined(FNXF_XIII_MEM_SIM)
  if (!On()) [[unlikely]]
    return 0;
  const Functions calls{layers, matrix, multiply, bounds};
  const bool diag = DiagOn();
  if (diag && CheckOn()) [[unlikely]]
    return Checked(ctx, base, world, mover, body, second, calls);
  const uint32_t *held = nullptr;
  fnxf_xiii::SharedDoor *door = FnxfXiiiLockDoor(base, Word(base, world + kWorldLock), held);
  const uint32_t reader = Reader();
  if (!door || reader >= fnxf_xiii::SharedDoor::kReaders) [[unlikely]] {
    if (diag)
      Count(kOther, 0);
    return 0;
  }
  if (g_door.load(std::memory_order_relaxed) != door) [[unlikely]]
    g_door.store(door, std::memory_order_seq_cst);
  const auto taken = [held, base] { return __atomic_load_n(held, __ATOMIC_ACQUIRE) != 0 || InnerHeld(base); };
  if (!door->TryEnter(reader, taken)) [[unlikely]] {
    const uint64_t start = armGetSystemTick(), budget = armNsToTicks(kRetryNs);
    do {
      for (int i = 0; i < 16; ++i)
        asm volatile("yield");
      if (armGetSystemTick() - start >= budget) {  // the game's code waits for it, asleep if need be
        if (diag)
          Count(kHeld, 0);
        return 0;
      }
    } while (taken() || !door->TryEnter(reader, taken));
  }
  const uint64_t t0 = diag ? armGetSystemTick() : 0;
  const bool nothing = Ask(ctx, base, mover, body, second, calls);
  door->Leave(reader);
  if (diag) [[unlikely]]
    Count(nothing ? kNothing : kSomething, armGetSystemTick() - t0);
  ctx.r3.u64 = world;
  return nothing;
#else
  (void)ctx, (void)base, (void)world, (void)mover, (void)body, (void)second, (void)layers, (void)matrix, (void)multiply, (void)bounds;
  return 0;
#endif
}

// The game has just taken `lock` in the one function that takes the physics' own (and a few others): the questions being asked end first.
// The full barrier comes before the look at the door: either it is seen, or the question that made it sees the lock held.
extern "C" void FnxfXiiiContactInnerTaken(uint8_t *base, uint32_t lock) {
#if defined(__SWITCH__) && !defined(FNXF_XIII_MEM_SIM)
  if (lock != Word(base, kPhysics) + kInner)
    return;
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (fnxf_xiii::SharedDoor *door = g_door.load(std::memory_order_acquire))
    WaitForReaders(*door);
#else
  (void)base, (void)lock;
#endif
}

// The game's code has run and has given the lock back; `touched`: what it found.
extern "C" void FnxfXiiiContactQueryEnd(uint8_t *base, uint32_t touched) {
#if defined(__SWITCH__) && !defined(FNXF_XIII_MEM_SIM)
  if (!DiagOn() || !t_check.active) [[likely]]
    return;
  t_check.active = false;
  bool same = !t_check.nothing || touched == 0;
  for (uint32_t i = 0; i < t_check.places; ++i)
    same &= !std::memcmp(t_check.left[i], base + t_check.at[i], kPlaceBytes);
  FnxfXiiiLockHold(base, t_check.lock, false);
  if (!t_check.nothing)
    return;
  g_seen.checked.fetch_add(1, std::memory_order_relaxed);
  if (!same && g_seen.differ.fetch_add(1, std::memory_order_relaxed) < 20)
    REXLOG_WARN("[contacts] a question answered differently: the game's code touched {}, {} shapes in the body", touched, t_check.places);
#else
  (void)base, (void)touched;
#endif
}
