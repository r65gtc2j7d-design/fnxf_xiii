// perf/exact-cpu (2026-12-30, fnxf_xiii_native_effect_take): how an effect thread takes the next effect of a phase, apart from the
// console so that sdk/tests/effect_take_test.cpp can run it on the PC with real threads.
//
// The effects of a phase are a list, of which one word of the game's data holds the first node (node +0 the next one, +4 the
// effect); the four threads take them off one by one until there are none. The game:
//   read the word by adding nothing to it, atomically; 0: it is over. Read the node's next. Put it in the word if the word
//   still holds that node; if not, start again.
// The same here, but that the first read is a plain one: the word is written once for each effect instead of twice, and
// instead of the eight full barriers the recompiled form of those two steps has, one before and one after. Between them each step
// needs the one before (the node's address, then what it says to put in the word), and that is order enough. Nothing is put back on
// the list while it is being emptied, so that a node seen twice in the word is not another list.
#pragma once

#include <cstdint>

namespace fnxf_xiii::effect_take {

inline uint32_t Swap(uint32_t v) { return __builtin_bswap32(v); }

// The node after it in the high half, the node in the low one; 0: the list is empty. Guest words are big-endian at base + address.
inline uint64_t Take(uint8_t *base, uint32_t head) {
  auto *const at = reinterpret_cast<uint32_t *>(base + head);
  uint64_t took = 0;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  uint32_t have = __atomic_load_n(at, __ATOMIC_RELAXED);
  while (have) {
    const uint32_t node = Swap(have);
    const uint32_t next = __atomic_load_n(reinterpret_cast<const uint32_t *>(base + node), __ATOMIC_RELAXED);
    if (__atomic_compare_exchange_n(at, &have, next, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      took = uint64_t(Swap(next)) << 32 | node;
      break;
    }
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  return took;
}

}  // namespace fnxf_xiii::effect_take
