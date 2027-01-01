// perf/exact-cpu (2026-12-29): the two calls tools/ui_walk.py puts into the generated code (see fnxf_xiii_ui_walk.h).
#include "fnxf_xiii_ui_walk.h"

#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include <atomic>

REXCVAR_DEFINE_BOOL(fnxf_xiii_native_ui_walk, true, "fnxf_xiii",
                    "The size of an interface animation's elements added up once per animation started instead of once "
                    "per object it makes (same results, the guest's stack included)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(fnxf_xiii_native_ui_walk_verify, false, "fnxf_xiii",
                    "Diagnostic: the sum of fnxf_xiii_native_ui_walk is also made again each time and compared; a [uiwalk] "
                    "line in the game log")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
using fnxf_xiii::ui_walk::Walk;
thread_local Walk t_walk{};
std::atomic<uint32_t> g_walks{0}, g_kept{0}, g_differ{0}, g_elements{0};

inline bool On() { return REXCVAR_GET(fnxf_xiii_native_ui_walk) && !RexAbFlipped(kRexAbUiWalk); }

void Verify(const uint8_t *base, const Walk &w, uint32_t cursor) {
  const Walk now = fnxf_xiii::ui_walk::Add(base, w.head, cursor);
  if (now.count != w.count || now.first != w.first || now.cursor != w.cursor)
    g_differ.fetch_add(1, std::memory_order_relaxed);
}

void Count(const Walk &w, bool kept) {
  g_elements.fetch_add(uint32_t(w.count), std::memory_order_relaxed);
  if (kept)
    g_kept.fetch_add(1, std::memory_order_relaxed);
  const uint32_t n = g_walks.fetch_add(1, std::memory_order_relaxed) + 1;
  if (n % 64 == 0)
    REXLOG_INFO("[uiwalk] {} walks, {} kept from the one before, {} differ; {:.1f} elements on average", n,
                g_kept.load(std::memory_order_relaxed), g_differ.load(std::memory_order_relaxed),
                double(g_elements.load(std::memory_order_relaxed)) / n);
}
}  // namespace

// An animation starts: its movie may not be the last one's, even at the same address.
extern "C" void FnxfXiiiUiWalkForget() { t_walk.valid = false; }

// The lookup's frame is made, its loop is next: 0 to run the loop, or 1 << 32 with the loop's result. `size` is the game's
// size function (the element, 0, the return address), `lr` the return address the loop gives it.
extern "C" uint64_t FnxfXiiiUiWalk(PPCContext &__restrict ctx, uint8_t *base, uint32_t head, uint32_t cursor, uint64_t lr,
                                   uint64_t (*size)(PPCContext &__restrict, uint8_t *, uint64_t, uint64_t, uint64_t)) {
  if (!On())
    return 0;
  Walk &w = t_walk;
  const bool kept = w.valid && w.head == head;
  if (!kept)
    w = fnxf_xiii::ui_walk::Add(base, head, cursor);
  if (REXCVAR_GET(fnxf_xiii_native_ui_walk_verify)) [[unlikely]] {
    if (kept)
      Verify(base, w, cursor);
    Count(w, kept);
  }
  for (int32_t i = w.first; i < w.count; ++i)
    size(ctx, base, fnxf_xiii::ui_walk::Word(base, head + 16 + uint32_t(i) * 4), 0, lr);
  return uint64_t(1) << 32 | w.cursor;
}
