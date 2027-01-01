/**
 * perf/exact-cpu (2026-12-29): in-run comparison of options that change no result (fnxf_xiii_diag_ab_mask,
 * app/src/renut_engine/gpu/fnxf_xiii_renut_tuning.cpp). Two launches of the same build differ by up to 4 % in a fight;
 * here the options change side every second inside one fight instead, so that difference drops out.
 *
 * A bit set in g_rex_ab_flip turns its option to the other side for now. 0 (always, without the diagnostic): as set.
 */
#pragma once

#include <atomic>
#include <cstdint>

extern std::atomic<uint64_t> g_rex_ab_flip;  // core/threading_switch.cpp

enum RexAbBit : uint64_t {  // the low half: fnxf_xiii_diag_ab_mask, the high half: fnxf_xiii_diag_ab_mask_high
  kRexAbJobHelpers = 1,    // fnxf_xiii_job_helpers_main_core
  kRexAbCoreLoan = 2,      // switch_main_core_loan (must be on at start)
  kRexAbLockSpin = 4,      // fnxf_xiii_native_game_locks_main_spin_us (must be set at start)
  kRexAbKindCache = 8,     // fnxf_xiii_gpu_kind_cache
  kRexAbJobQueue = 16,     // fnxf_xiii_native_job_queue
  kRexAbAudioFast = 32,    // fnxf_xiii_native_audio_fast
  kRexAbHelpersEarly = 64, // the job helpers' core opened after 2 yields instead of 12
  kRexAbEffectEarly = 256, // fnxf_xiii_effect_early_start
  kRexAbFightMath = 512,   // fnxf_xiii_native_fight_math
  kRexAbSoftKicks = 1024,  // fnxf_xiii_deko3d_soft_kicks (must be set at start)
  kRexAbSceneLoops = 2048, // fnxf_xiii_native_scene_loops
  kRexAbShortLocks = 4096, // fnxf_xiii_native_game_locks_short
  kRexAbShadowWords = 8192, // fnxf_xiii_deko3d_shadow_words_direct
  kRexAbUiWalk = 16384, // fnxf_xiii_native_ui_walk
  kRexAbPresentCopy = 32768, // fnxf_xiii_deko3d_present_copy
  kRexAbResolvePairs = 65536, // fnxf_xiii_deko3d_resolve_pairs
  kRexAbXmaCache = 131072, // audio_xma_cache
  kRexAbTaskPrefetch = 262144, // fnxf_xiii_task_prefetch
  kRexAbJobSplit = 524288, // fnxf_xiii_job_split
  kRexAbObjectChain = 1048576, // fnxf_xiii_object_chain
  kRexAbJobSplitView = 2097152, // fnxf_xiii_job_split_view
  kRexAbJobLevels = 4194304, // fnxf_xiii_native_job_levels
  kRexAbCaptureLines = 8388608, // fnxf_xiii_renut_capture_lines
  kRexAbSharedQueries = 16777216, // fnxf_xiii_shared_contact_queries
  kRexAbEffectTake = 33554432, // fnxf_xiii_native_effect_take
  kRexAbEffectPrefetch = 67108864, // fnxf_xiii_effect_prefetch
  kRexAbPrefetchAhead = 134217728, // fnxf_xiii_task_prefetch_ahead
  kRexAbJobLongest = 268435456,  // fnxf_xiii_job_longest_first
  kRexAbLanczosTable = 536870912,  // fnxf_xiii_lanczos_table
  kRexAbVfxSpin = 128,     // the effect threads' barrier tried 1024 times before sleeping instead of 64
  kRexAbPrefetchNear = 1ull << 32,  // fnxf_xiii_task_prefetch_near: 512 instead of what is set
  kRexAbPrefetchEvery = 1ull << 33, // fnxf_xiii_task_prefetch_every: 128 instead of what is set
  kRexAbPrefetchLists = 1ull << 34, // fnxf_xiii_task_prefetch_lists
  kRexAbChainReplays = 1ull << 35,  // fnxf_xiii_renut_chain_reuse_replays
  kRexAbItemL2 = 1ull << 36,        // fnxf_xiii_renut_prefetch_l2
  kRexAbWakeBatch = 1ull << 37,     // fnxf_xiii_renut_wake_batch: 64 instead of what is set
  kRexAbShadowGather = 1ull << 38,  // fnxf_xiii_deko3d_shadow_gather
  kRexAbDepthRestore = 1ull << 39,  // fnxf_xiii_deko3d_depth_restore_skip
  kRexAbDepthLater = 1ull << 40,    // fnxf_xiii_deko3d_depth_later
  kRexAbShadowWordsView = 1ull << 41,  // fnxf_xiii_deko3d_shadow_words_view
  kRexAbMotionStill = 1ull << 42,   // fnxf_xiii_frame_generation_still
  kRexAbMotionNoZero = 1ull << 43,  // a measure only: what stands still writes no motion at all (wrong before what moves)
  kRexAbFgenGather = 1ull << 44,    // fnxf_xiii_frame_generation_gather
};

inline bool RexAbFlipped(uint64_t bit) { return (g_rex_ab_flip.load(std::memory_order_relaxed) & bit) != 0; }
