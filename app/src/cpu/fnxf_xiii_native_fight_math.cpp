// perf/exact-cpu (2026-12-29): the hooks of fnxf_xiii_native_fight_math.h. Together these five functions are 4.5 % of the
// main thread in a fight (profile of build 6). fnxf_xiii_native_fight_math off: the game's own functions, as before; on: a
// function whose input is not an ordinary one still goes to the original. Measured on the console: 0.86 ms a frame less.
// The ray against box test keeps its hook in fnxf_xiii_move_floor_diag.cpp (the cast trace), which calls RayBox below.
#include "fnxf_xiii_native_fight_math.h"

#include <rex/ab_trial.h>
#include <rex/cvar.h>
#include <rex/hook.h>

REXCVAR_DEFINE_BOOL(fnxf_xiii_native_fight_math, true, "fnxf_xiii",
                    "Animation keys, bone matrices and the ray against box test as native code instead of the recompiled "
                    "functions (same results to the bit)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_828B3F90);

namespace fnxf_xiii::fight_math {
#if defined(__aarch64__)
namespace {
inline bool On() { return REXCVAR_GET(fnxf_xiii_native_fight_math) && !RexAbFlipped(kRexAbFightMath); }
}  // namespace
void RayBox(PPCContext &__restrict ctx, uint8_t *base) {
  if (!On() || !TryRayBox(ctx, base)) __imp__sub_828B3F90(ctx, base);
}
#else
void RayBox(PPCContext &__restrict ctx, uint8_t *base) { __imp__sub_828B3F90(ctx, base); }
#endif
}  // namespace fnxf_xiii::fight_math

#if defined(__aarch64__)
#define FNXF_FIGHT_MATH(addr, native)                                                                              \
  REX_EXTERN(__imp__sub_##addr);                                                                                   \
  REX_HOOK_RAW(sub_##addr) {                                                                                       \
    if (!fnxf_xiii::fight_math::On() || !fnxf_xiii::fight_math::native(ctx, base)) __imp__sub_##addr(ctx, base);   \
  }
FNXF_FIGHT_MATH(8292BA60, TryUnpackKey)
FNXF_FIGHT_MATH(82296108, TryQuatToMatrix)
FNXF_FIGHT_MATH(82295E28, TryMatrixToQuat)
FNXF_FIGHT_MATH(827A79F0, TryBoneMatrix)
#endif
