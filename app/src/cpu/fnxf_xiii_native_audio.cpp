// fnxf_xiii (2026-10-24): the game audio mixer's two state-variable filter loops (sub_829C7260, one channel, and
// sub_829C7178, interleaved channels) as native loops (fnxf_xiii_native_audio.h). The mixer's thread was 45-69% of a
// core in the 2026-10-24 profile (second battle); these two were a fifth of its samples, with the hottest single code
// line of the thread in the first.
//
// Proven on ARM under qemu-aarch64 against the originals compiled with the Switch compiler and flags (the generated
// code after tools/post_codegen_switch.py, store cards on; the same instructions as the console ELF's, scheduling
// aside): 300,000 trials each, the whole PPCContext, the guest memory window with its store cards and the FPCR the
// same after the call, over ordinary and special inputs (denormals, infinities, quiet and signalling NaNs with
// payloads), 0 to 199 samples (0 to 39 frames of 1 to 8 channels, totals not a whole number of frames), every mode
// and invalid ones, the output over the input, flush to zero on and off before the call. The harness is in
// tools/native_audio_test/.
//
// fnxf_xiii_native_audio off: the game's own functions, as before. AArch64 (the Switch) only.
#include "fnxf_xiii_native_audio.h"
#include "fnxf_xiii_native_audio_fast.h"
#include <rex/ab_trial.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include <atomic>
REXCVAR_DECLARE(bool, log_diagnostics);  // fnxf_xiii (2026-10-25): sdk/src/system/xobject.cpp

REXCVAR_DEFINE_BOOL(fnxf_xiii_native_audio, true, "fnxf_xiii",
                    "The game audio mixer's two filter loops as native code instead of the recompiled ones (the same "
                    "results)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// perf/exact-cpu (2026-12-28): the mixer's thread was 77-81% of a core in the first chapter's fight, and the main thread
// waited 3 ms a slow frame for the audio engine. On the console, 128 frames: 7260 10.05 -> 5.50 us, 7310 11.55 -> 7.21,
// 7178 (six channels) 38.38 -> 16.20, 49D8 12.12 -> 4.25, BFF28 8.10 -> 4.34, BFA90 (one to one) 4.71 -> 0.73; the same
// output bits (40,000 random trials each, tools/native_audio_test/; a NaN stays a NaN but may have another sign).
REXCVAR_DEFINE_BOOL(fnxf_xiii_native_audio_fast, true, "fnxf_xiii",
                    "The game audio mixer's hottest loops (filters, resampler, channel mixes) in faster native code (the "
                    "same results, checked as they run where rounding could differ)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// perf/exact-cpu (2026-12-31): tools/reverb_loop.py puts the other loop in the recompiled function. Its proof: 1,445,000 samples of random
// sounds and settings on the PC, not one bit apart (sdk/tests/reverb_loop_test.cpp).
REXCVAR_DEFINE_BOOL(fnxf_xiii_fast_reverb, true, "fnxf_xiii",
                    "The game's reverberation with its fields held in registers instead of read again at every sample "
                    "(the same results)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
extern "C" {
bool g_fnxf_xiii_fast_reverb = false;
void FnxfXiiiReverbStart() { g_fnxf_xiii_fast_reverb = REXCVAR_GET(fnxf_xiii_fast_reverb); }
}

#if defined(__aarch64__)
REX_EXTERN(__imp__sub_829C7310);
REX_EXTERN(__imp__sub_829C49D8);
REX_EXTERN(__imp__sub_829BFF28);
REX_EXTERN(__imp__sub_829BFA90);

REX_EXTERN(__imp__sub_829C7260);
REX_EXTERN(__imp__sub_829C7178);

namespace {
std::atomic<bool> g_logged{false};
inline void LogOnce() {
  if (!g_logged.load(std::memory_order_relaxed) && !g_logged.exchange(true))
    if (REXCVAR_GET(log_diagnostics)) REXLOG_INFO("[audio] native: the mixer's filter loops (fnxf_xiii_native_audio)");
}
}  // namespace

extern "C" REX_FUNC(sub_829C7260) {
  if (!REXCVAR_GET(fnxf_xiii_native_audio)) {
    __imp__sub_829C7260(ctx, base);
    return;
  }
  LogOnce();
  if (REXCVAR_GET(fnxf_xiii_native_audio_fast) && !RexAbFlipped(kRexAbAudioFast))
    fnxf_xiii::native_audio::FilterMono(ctx, base, fnxf_xiii::native_audio::fast::MonoBlocks{});
  else
    fnxf_xiii::native_audio::FilterMono(ctx, base);
}

extern "C" REX_FUNC(sub_829C7178) {
  if (!REXCVAR_GET(fnxf_xiii_native_audio)) {
    __imp__sub_829C7178(ctx, base);
    return;
  }
  LogOnce();
  if (REXCVAR_GET(fnxf_xiii_native_audio_fast) && !RexAbFlipped(kRexAbAudioFast))
    fnxf_xiii::native_audio::FilterInterleaved(ctx, base, fnxf_xiii::native_audio::fast::InterleavedBlocks{});
  else
    fnxf_xiii::native_audio::FilterInterleaved(ctx, base);
}

extern "C" REX_FUNC(sub_829C7310) {
  if (REXCVAR_GET(fnxf_xiii_native_audio_fast) && !RexAbFlipped(kRexAbAudioFast))
    fnxf_xiii::native_audio::fast::FilterStereo(ctx, base);
  else
    __imp__sub_829C7310(ctx, base);
}

extern "C" REX_FUNC(sub_829C49D8) {
  if (REXCVAR_GET(fnxf_xiii_native_audio_fast) && !RexAbFlipped(kRexAbAudioFast))
    fnxf_xiii::native_audio::fast::ResampleStereo16(ctx, base);
  else
    __imp__sub_829C49D8(ctx, base);
}

extern "C" REX_FUNC(sub_829BFF28) {
  if (REXCVAR_GET(fnxf_xiii_native_audio_fast) && !RexAbFlipped(kRexAbAudioFast))
    fnxf_xiii::native_audio::fast::Mix2To6(ctx, base);
  else
    __imp__sub_829BFF28(ctx, base);
}

extern "C" REX_FUNC(sub_829BFA90) {
  if (REXCVAR_GET(fnxf_xiii_native_audio_fast) && !RexAbFlipped(kRexAbAudioFast))
    fnxf_xiii::native_audio::fast::Mix(ctx, base);
  else
    __imp__sub_829BFA90(ctx, base);
}

#endif  // __aarch64__
