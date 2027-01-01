// perf/exact-cpu (2026-12-29): the two ways the main thread and the four vfx-qix-effect threads wait for each other,
// as native code. Used by fnxf_xiii_spin_barrier.cpp; a header of its own so that tools/test_effect_sync.cpp runs the
// same code on a PC. No game type here: guest words are big-endian at base + address.
//
// Measured in the chapter 1 fight (2026-12-29, [syncwait]): four phases a frame; the main thread waits 2.04 ms a frame
// for them, an effect thread is in them 1.70 ms, 0.62 ms of it at the start barrier.
//
// Arbiter: Wait(word, raw, ns) sleeps while the word holds raw (may return early); Wake(word) wakes every sleeper.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

namespace fnxf_xiii::effect_sync {

using Word = std::atomic<uint32_t>;
inline uint32_t Swap(uint32_t v) { return __builtin_bswap32(v); }

// ---- The game's wait queue (sub_8278F2F0 waits, sub_8278F400 wakes) ----
//
// The game builds it from a critical section and four manual-reset events. The guest words, as the game keeps them:
//   +8 threads waiting   +12 wake number   +16 (byte) woken once   +20 threads a wake waits for (0: none)
//   +24, +28 places in the two histories at +32 and +96   +92, +156 wakes that found nobody   +180 threads left to go
// The game's rules, all kept:
//   a thread begins to wait only once every thread of the last wake has left (event +168);
//   a wake with +20 set first waits until that many threads wait (event +176);
//   a woken thread goes on when the wake number is no longer the one it began with and threads are left to go.
// Left out: a waiting thread's own wait for the others to have come (event +172). No wake can be given before they
// have (the rule above), so it only added a sleep. The events stay created and closed by the game, unused.
template <typename Arbiter>
class WaitQueue {
 public:
  static void Wait(uint8_t *base, uint32_t object) {
    Guest g{base, object};
    Slot &slot = SlotOf(object);
    std::unique_lock<std::mutex> lock(slot.mutex);
    while (int32_t(g.Load(180)) > 0) {
      const uint32_t raw = g.At(180).load(std::memory_order_relaxed);
      ++slot.leaving_waiters;
      lock.unlock();
      Arbiter::Wait(g.At(180), raw, kNetNs);
      lock.lock();
      --slot.leaving_waiters;
    }
    const uint32_t waiting = g.Load(8) + 1;
    g.Store(8, waiting);
    const uint32_t number = g.At(12).load(std::memory_order_relaxed);
    const bool tell = slot.full_waiters && waiting == g.Load(20);
    lock.unlock();
    if (tell)
      Arbiter::Wake(g.At(8));
    for (uint32_t seen = number;;) {
      while (g.At(12).load(std::memory_order_acquire) == seen)
        Arbiter::Wait(g.At(12), seen, kNetNs);
      lock.lock();
      if (int32_t(g.Load(180)) > 0 && g.At(12).load(std::memory_order_relaxed) != number)
        break;
      seen = g.At(12).load(std::memory_order_relaxed);
      lock.unlock();
    }
    g.Store(8, g.Load(8) - 1);
    const uint32_t left = g.Load(180) - 1;
    g.Store(180, left);
    const bool open = left == 0 && slot.leaving_waiters;
    lock.unlock();
    if (open)
      Arbiter::Wake(g.At(180));
  }

  // sub_8278F400(object, all): the game only calls it with all = 1.
  static void WakeAll(uint8_t *base, uint32_t object) {
    Guest g{base, object};
    Slot &slot = SlotOf(object);
    std::unique_lock<std::mutex> lock(slot.mutex);
    if (const uint32_t expected = g.Load(20)) {
      while (g.Load(8) != expected || g.Load(180) != 0) {
        const uint32_t raw = g.At(8).load(std::memory_order_relaxed);
        ++slot.full_waiters;
        lock.unlock();
        Arbiter::Wait(g.At(8), raw, kNetNs);
        lock.lock();
        --slot.full_waiters;
      }
    }
    const uint32_t waiting = g.Load(8);
    if (int32_t(waiting) <= 0) {
      g.Store(156, g.Load(156) + 1);
      return;
    }
    const uint32_t at = g.Load(28);
    g.Store((at + 24) * 4, waiting);
    g.Store(28, uint32_t(int32_t(at + 1) % 8));
    g.Store(180, waiting);
    base[object + 16] = 1;
    g.Card(16);
    g.Card(12);
    g.At(12).store(Swap(g.Load(12) + 1), std::memory_order_release);
    lock.unlock();
    Arbiter::Wake(g.At(12));
  }

 private:
  static constexpr int64_t kNetNs = 100'000'000;  // a sleeper looks again unwoken (a net; no wake is expected lost)

  struct Guest {
    uint8_t *base;
    uint32_t object;
    Word &At(uint32_t offset) const { return *reinterpret_cast<Word *>(base + object + offset); }
    uint32_t Load(uint32_t offset) const { return Swap(At(offset).load(std::memory_order_relaxed)); }
    // the page mark of every recompiled store (tools/store_cards.py)
    void Card(uint32_t offset) const { base[(object + offset) >> 12] = 0; }
    void Store(uint32_t offset, uint32_t v) const {
      At(offset).store(Swap(v), std::memory_order_relaxed);
      Card(offset);
    }
  };

  // The lock is the host's, one per queue (two queues that share a slot only share the lock: the counts then make
  // a wake call that finds nobody). Everything else is in the guest's words.
  struct alignas(64) Slot {
    std::mutex mutex;
    uint32_t leaving_waiters = 0, full_waiters = 0;
  };
  static Slot &SlotOf(uint32_t object) {
    static Slot slots[16];
    return slots[((object >> 4) ^ (object >> 9)) & 15];
  }
};

// ---- The start of a phase (sub_8274AFC0 then sub_8274B028) ----
//
// The first of the n threads to come (Arm returns 1) sets the phase's list up; the barrier then holds every thread until
// all n have come. Each takes items off the list with a compare-and-swap until it is empty. With `early`, a thread is
// held only until the first one has set the list up, not until the slowest has been woken.
//
// Why the game cannot tell: past the original barrier any thread may be held up for any time before its next
// instruction, so "one thread has worked while another has not begun" already happens. What must hold is that nobody
// reads the list before it is set up (kReady below) and that the barrier's words are not used again before all n have
// passed: the next phase is only given out when all n are done with this one, and in the one phase that has more barriers
// after this one (`more`), a thread comes to the next one only after the words are free again (Arm's first wait).
//
// The words: +48 armed, +32 threads still to pass (with the two marks), +36 kReady once the list is set up.
constexpr uint32_t kEarly = 0x40000000, kMore = 0x20000000, kReady = 0x80000000;

struct StartState {  // one per thread
  uint32_t first = 0;    // the object this thread armed, between Arm and Pass
  uint32_t passed = 0;   // the object whose early start (kMore) this thread passed last
};

// WaitWhile(word, keep): returns once keep(value) is false.
template <typename Arbiter, typename WaitWhile>
uint32_t ArmEarly(Word &armed, Word &count, uint32_t object, uint32_t n, bool early, bool more, StartState &state,
                  WaitWhile &&wait) {
  if (state.passed == object)
    wait(count, [](uint32_t v) { return (v & kEarly) != 0; });
  state.passed = 0;
  uint32_t expected = 0;
  if (armed.compare_exchange_strong(expected, Swap(1u), std::memory_order_seq_cst)) {
    state.first = early ? object : 0;
    count.store(Swap(early ? n | kEarly | (more ? kMore : 0) : n), std::memory_order_seq_cst);
    Arbiter::Wake(count);
    return 1;
  }
  state.first = 0;
  wait(count, [](uint32_t v) { return v == 0; });
  return 0;
}

// The barrier when the first thread chose the early start; false: the game's barrier is to be used.
template <typename Arbiter, typename WaitWhile>
bool PassEarly(Word &armed, Word &count, Word &leave, uint32_t object, StartState &state, WaitWhile &&wait) {
  const uint32_t mode = Swap(count.load(std::memory_order_acquire));
  if (!(mode & kEarly))
    return false;
  if (state.first == object) {
    state.first = 0;
    leave.store(Swap(kReady), std::memory_order_seq_cst);
    Arbiter::Wake(leave);
  } else {
    wait(leave, [](uint32_t v) { return v == 0; });
  }
  if (mode & kMore)
    state.passed = object;
  uint32_t raw = count.load(std::memory_order_relaxed);
  while (!count.compare_exchange_weak(raw, Swap(Swap(raw) - 1), std::memory_order_seq_cst, std::memory_order_relaxed)) {
  }
  if (((Swap(raw) - 1) & 0xFFFF) == 0) {  // the last to pass: the words as the game's barrier leaves them
    leave.store(0, std::memory_order_seq_cst);
    armed.store(0, std::memory_order_seq_cst);
    count.store(0, std::memory_order_seq_cst);
    if (mode & kMore)
      Arbiter::Wake(count);
  }
  return true;
}

}  // namespace fnxf_xiii::effect_sync
