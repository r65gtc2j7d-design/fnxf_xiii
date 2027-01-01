// perf/exact-cpu (2026-12-29): the game builds an interface animation's objects one by one; for each, a function looks its
// definition up in the movie's data. That data has no index: the definitions come after every placed element, so the
// function first adds up the size of all of them, one call each, to know where the definitions begin. The same sum over
// the same data for every object made (a fight's messages: part of its slow frames).
//
// Here the sum is made once per animation started. The elements' data is only read by these functions: what they write
// is the new object (fnxf_xiii_native_ui_walk_verify adds everything up again each time and counts the differences).
//
// Exact, the guest's stack included: every size call of the loop writes the same words of the same frame, so what the
// loop leaves there is the last call's, and for the words written per track the last call's whose element has tracks.
// Those last calls are still made (Walk::first onwards).
//
// The game's three functions are named in tools/ui_walk.py only: tools/args_exclude.py takes every address written in
// the app's sources out of args_in_registers, and these keep it.
#pragma once

#include <cstdint>

namespace fnxf_xiii::ui_walk {

[[gnu::always_inline]] inline uint32_t Word(const uint8_t *base, uint32_t ea) {
  return __builtin_bswap32(*(const volatile uint32_t *)(base + ea));
}

// What the game's size function returns for an element: the element's size, its tracks included.
inline uint32_t Size(const uint8_t *base, uint32_t element) {
  const uint32_t tracks = element + 112;
  int32_t count = int32_t(Word(base, element + 96));
  uint32_t at = ((uint32_t(count) << 2) + tracks + 15) & ~15u;
  for (int32_t i = 0; i < count; ++i, count = int32_t(Word(base, element + 96))) {
    const uint32_t keys = at + 32, track = Word(base, tracks + uint32_t(i) * 4), n = Word(base, track + 16);
    at = ((n << 2) + keys + 15) & ~15u;
    if (n) {
      const uint32_t last = Word(base, keys + (n << 2) - 4), values = Word(base, last + 8);
      at = (((values << 2) + last + 31) & ~15u) + (values << 5);
    }
  }
  return at - element;
}

struct Walk {
  bool valid;
  uint32_t head;    // the element table's: a count, then (16 bytes further) the pointers
  int32_t count;    // elements walked
  int32_t first;    // the first call the original still makes
  uint32_t cursor;  // where the definitions begin, before alignment
};

// The game's loop over the elements. The table holds at least one element.
inline Walk Add(const uint8_t *base, uint32_t head, uint32_t cursor) {
  Walk w{true, head, 0, -1, cursor};
  do {
    const uint32_t element = Word(base, head + 16 + uint32_t(w.count) * 4);
    if (int32_t(Word(base, element + 96)) > 0)
      w.first = w.count;
    w.cursor += Size(base, element);
    switch (Word(base, element)) {
    case 0:
      w.cursor += 16;
      break;
    case 4:
      w.cursor += (Word(base, w.cursor) + 1) << 4;
      break;
    case 5:
    case 6:
      w.cursor += 48;
      break;
    default:
      break;
    }
    ++w.count;
  } while (w.count < int32_t(Word(base, head)));
  if (w.first < 0)
    w.first = w.count - 1;
  return w;
}

}  // namespace fnxf_xiii::ui_walk
