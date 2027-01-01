// perf/exact-cpu (2026-12-29): the hooks of fnxf_xiii_native_scene_loops.h (2.1 % of the main thread in a fight, profile
// of build 4). fnxf_xiii_native_scene_loops off: the game's own functions, as before.
#include "fnxf_xiii_native_scene_loops.h"

#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>

REXCVAR_DEFINE_BOOL(fnxf_xiii_native_scene_loops, true, "fnxf_xiii",
                    "The walk over the sorted draw list's buckets and the texture slot table as native code instead "
                    "of the recompiled functions (same results to the bit)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
inline bool On() { return REXCVAR_GET(fnxf_xiii_native_scene_loops) && !RexAbFlipped(kRexAbSceneLoops); }
}  // namespace

REX_EXTERN(__imp__sub_827E0E80);
REX_EXTERN(__imp__sub_8280E9B0);
REX_EXTERN(__imp__sub_823DC388);
REX_EXTERN(sub_826C3E50);
REX_EXTERN(sub_82984A88);
REX_EXTERN(sub_827E0958);
REX_EXTERN(sub_827E0C88);

REX_HOOK_RAW(sub_827E0E80) {
  if (!On() || !fnxf_xiii::scene_loops::TryBuckets<sub_82984A88, sub_827E0958, sub_827E0C88>(ctx, base))
    __imp__sub_827E0E80(ctx, base);
}
REX_HOOK_RAW(sub_8280E9B0) {
  if (!On() || !fnxf_xiii::scene_loops::TryFillSlots(ctx, base)) __imp__sub_8280E9B0(ctx, base);
}
REX_HOOK_RAW(sub_823DC388) {
  if (!On() || !fnxf_xiii::scene_loops::TryBindSlots<sub_826C3E50>(ctx, base)) __imp__sub_823DC388(ctx, base);
}
