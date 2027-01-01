// perf/exact-cpu (2026-12-30): several threads reading at once what one of the game's mutexes protects, none of them while a thread
// holds the mutex.
//
// Each reading thread has a word of its own, alone in its cache line. A reader says that it is in, then looks at the mutex; a thread that
// has just taken the mutex looks at the words after that. Both have a full barrier between the two steps, so at least one of the two sees
// the other: the reader goes back out before it has read anything, the holder waits until the word is 0 again. What a holder wrote is
// seen by the readers that come after it (its release of the mutex, their look at it), and what a reader wrote by the holders that come
// after it (its word going back to 0).
// sdk/tests/shared_door_test.cpp: real threads; sdk/tests/shared_door_model.py: every interleaving of a model with store buffers.
#pragma once

#include <atomic>
#include <cstdint>

namespace fnxf_xiii {

class SharedDoor {
 public:
  static constexpr uint32_t kReaders = 8;

  // `held()` looks at the mutex (an acquire load): true when a thread has it.
  template <class Held>
  [[nodiscard]] bool TryEnter(uint32_t reader, Held &&held) {
    std::atomic<uint32_t> &in = words_[reader].in;
    in.store(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (!held())
      return true;
    in.store(0, std::memory_order_release);
    return false;
  }
  void Leave(uint32_t reader) { words_[reader].in.store(0, std::memory_order_release); }

  // For the thread that has just taken the mutex: wait(n) is called, n = 0, 1, 2..., as long as a reader is still in.
  template <class Wait>
  void WaitReaders(Wait &&wait) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    for (Word &w : words_)
      for (uint32_t n = 0; w.in.load(std::memory_order_acquire) != 0; ++n)
        wait(n);
  }

 private:
  struct alignas(64) Word {
    std::atomic<uint32_t> in{0};
  };
  Word words_[kReaders];
};

}  // namespace fnxf_xiii
