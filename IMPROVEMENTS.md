# Improvements

Keys go in `/switch/fnxf_xiii/fnxf_xiii.toml`. Gains are milliseconds per game image in the chapter 1 fight (about 21 ms an image at the end, so
0.1 ms is about 0.2 FPS), **measured** on the console unless marked *estimated*. "Together" means the gain was measured only with others.

Classes:
- **Exact**: same results as before, checked as described in the section below.
- **Unproven**: works in chapter 1, not proven identical everywhere. Off by default.
- **Feature**: not an optimisation.

## CPU: recompiled code (build time)

| Change | Where | Class | Gain |
|---|---|---|---|
| Direct calls between recompiled functions that have no hook | `tools/post_codegen_switch.py` | Exact | together, note 1 |
| Call arguments passed in registers | `args_in_registers`, `app/args_in_registers_exclude.txt` | Exact | together, note 1 |
| Vector registers as local variables | `tools/vec_locals.py` | Exact | together, note 2 |
| The game's constants built into the code | `tools/ro_loads.py` (undo: `-DREX_RO_CONSTANTS_OFF`) | Exact | together, note 3 |
| Vector reciprocals and inverse square roots computed once | `tools/vec_splats.py` (undo: `-DREX_VEC_SPLATS_OFF`) | Exact, all 2^32 inputs | together, note 3 |
| Fewer floating-point mode changes | `tools/float_modes.py` | Exact, 44,495 functions compared | together, note 3 |
| Stack pointer kept in a register and passed as an argument | `tools/sp_args.py`, `tools/stack_forward.py` | Exact | 0.1 to 0.3 ms *estimated* |
| The game's own `dcbt` prefetches restored | `tools/dcbt_prefetch.py` | Exact | not measured alone |
| Hot functions placed side by side | `FNXF_XIII_HOT_ORDER=ON`, `app/hot_order.txt` | Exact | together, note 2 |

## CPU: native code and threads

| Change | Key | Default | Class | Gain |
|---|---|---|---|---|
| Fight maths: animation keys, bones, ray against box | `fnxf_xiii_native_fight_math` | on | Exact | 0.86 ± 0.16 ms |
| Taking a task from the queue | `fnxf_xiii_native_job_queue` | on | Exact | 0.24 ± 0.12 ms |
| Sharing tasks between threads | `fnxf_xiii_native_job_levels` | on | Exact | none visible |
| Scene drawing loops | `fnxf_xiii_native_scene_loops` | on | Exact | together, note 2 |
| Effect queue, effects taken in one step | `fnxf_xiii_native_effect_queue` and others | on | Exact | together, notes 2 and 3 |
| Free game locks taken without a call | `fnxf_xiii_native_game_locks_short` | on | Exact | together, note 2 |
| Interface animation sizes added up once | `fnxf_xiii_native_ui_walk` | on | Exact | together, note 2 |
| Memory of each task asked for ahead of time | `fnxf_xiii_task_prefetch`, `fnxf_xiii_effect_prefetch` | 2 | Exact | 0.33 ± 0.13 ms (tasks alone) |
| Helper threads may use core 0 while the main thread waits | `fnxf_xiii_job_helpers_main_core` | on | Exact (scheduling) | +7 to 8 % FPS |
| Draw state compared without branches | `fnxf_xiii_renut_capture_lines` | on | Exact | part of 0.44 ± 0.12 ms |
| Sound updates on another core | `fnxf_xiii_job_split` | off | Unproven outside chapter 1 | 1.03 ± 0.17 ms |
| Fourth core | see below | off | Exact (scheduling) | about +5 % FPS |

## CPU: system and audio

| Change | Key | Default | Class | Gain |
|---|---|---|---|---|
| Guest memory window on 2 MB blocks | `fnxf_xiii_window_blocks` | on | Exact | not measured alone |
| Program code on 2 MB blocks | `fnxf_xiii_code_blocks` | on | Exact | not measured alone |
| Queue and dequeue of the window on a helper thread | `fnxf_xiii_async_present` | on | Exact | not measured alone |
| Events wait on an address | `thread_event_address_wait` | on | Exact | not measured alone |
| The handle table has its own lock | `kernel_handle_lookup_own_lock` | on | Exact | not measured alone |
| Faster native audio mixing | `fnxf_xiii_native_audio_fast` | on | Exact | together, note 1 |
| Reverb loop | `fnxf_xiii_fast_reverb` | on | Exact | not measured alone |
| Cache of decoded sounds, 64 MB, blocks reused | `audio_xma_cache`, `audio_xma_cache_mb` | on, 64 | Exact | 59 to 60 % of sounds reused |
| The render thread no longer reads the SD card every second | `fnxf_xiii_diag_stall_file` brings it back | off | Exact | removes 2 to 5 stalls of 30 to 162 ms per run |

## GPU

| Change | Key | Default | Class | Gain |
|---|---|---|---|---|
| MSAA targets compressed | `fnxf_xiii_deko3d_ms_compression` | 7 | Exact, seven formats | together, note 2 |
| Shadow cascades drawn straight into the texture the game reads | `fnxf_xiii_deko3d_shadow_words_direct` | on | Exact | together |
| Both shadow cascades in one image | `fnxf_xiii_deko3d_shadow_pairs` | on | Exact | not measured alone |
| MSAA samples 0 and 1 copied by one draw | `fnxf_xiii_deko3d_resolve_pairs` | on | Exact | 0.749 to 0.489 ms a pair (GPU at 307 MHz) |
| Depth restore skipped when the image already holds it | `fnxf_xiii_deko3d_depth_restore_skip` | on | Exact, 430 comparisons | 0.128 ± 0.021 ms (corridor) |
| Depth resolve drawn only if something reads it | `fnxf_xiii_deko3d_depth_later` | on | Exact, 430 comparisons | 0.070 ± 0.024 ms (corridor) |
| GPU page formats not set again | `fnxf_xiii_gpu_kind_cache` | on | Exact | 0.27 ± 0.13 ms |
| Plain copy to the screen when the gamma ramp is neutral | `fnxf_xiii_deko3d_present_copy` | on | Exact | together, note 2 |
| Lanczos weights read from a table | `fnxf_xiii_lanczos_table` | off | Unproven | 0.051 ± 0.023 ms (corridor) |
| Shadow filter with four grouped reads | `fnxf_xiii_deko3d_shadow_gather` | off | **Changes pixels** (0.40 % of the places compared) | 0.049 ± 0.022 ms (corridor) |
| Shadow words read in place | `fnxf_xiii_deko3d_shadow_words_view` | 0 | **Changes the picture** | 0.113 ± 0.024 ms (corridor) |

Note 1, all together: 26.1 to 33.9 FPS in the fight (+30 %), with core 0 lent to the helper threads and a new PGO profile.
Note 2, version 26 against 11: 34.71 to 36.47 FPS in the fight, 46.85 to 50.05 in the corridor, GPU 22.16 to 18.96 ms.
Note 3, version 34 against 33: 40.6 to 43.7 FPS in the fight.

## Fourth core

A program started from another title only gets cores 0 to 2. From a HOME-menu forwarder whose NPDM allows cores 0 to 3, these two lines use core 3
for the audio mix's neighbours and one of the game's threads:

```
switch_audio_thread_cores = 8
switch_guest_thread_cores = "829E0338:4,82795650:E,82793F78:F"
```

Core 3 also serves the system. It is already busy up to 88 % of the time. Do not add work to it: when it is full, the
console stops answering over the network and sounds go missing. The forwarder is not part of the patch.

## Features

- **In-game settings menu** (`backend/game_menu.cpp`, `nx_shaders/settings_menu.h`): both sticks pressed together. Closed, it costs one read an image.
  It uses the language of the boot menu and lists only what applies at once: frame rate, frame generation (when it can be used), upscaler (when the
  picture is enlarged). The boot menu (hold A at the start) keeps every setting.
- **40 FPS** (`fnxf_xiii_frame_interval = 5`, or `handheld_interval = 5` in the settings file): the game's limiter and the display's swap interval take
  1 and 2 refreshes in turn. On a 60 Hz screen this is not perfectly even. The spacing on the screen itself was not measured.
- **Frame generation** (`fnxf_xiii_frame_generation`, or `framegen = off|light` in the settings file; off by default; `render/fgen.cpp`).
  Needs a frame interval of 2 and a scene target of the output's size.

  - It uses the game's motion vectors and depth. (A heavier mode that also searched for motion in the pictures was removed: it went over the frame's time.)
  - Method: each surface is written where it is half way between the two frames (nearest wins, atomic minimum), then both frames are read
    along its motion. Outlines blend four neighbouring motions.
  - Measured at 1280x720, MSAA 2x, one launch: 60 shown a second for 30 rendered. GPU per game image: 29.2 and 29.9 ms
    in two fights, 5 % of the images over the limit of 33.3 ms. Over the whole run 1.4 % of the added pictures never reached the screen.
  - Added delay: about 17 ms (*estimated*).
  - Background (`fnxf_xiii_frame_generation_steady`, default 7): the background flickered when the camera turned. An object that has just come into view
    now moves with the camera, whose motion is found from the draws' matrices. Copies of one mesh are matched by their place in the world, not by the
    order they are drawn in. Where both frames agree, the picture is read from one frame with a sharper filter.
    Beside a nearer surface, the background is read from the frame where nothing is next to it (it drew a ghost outline around heads). `0` gives the older behaviour.
  - Turned on and off in play when `fnxf_xiii_frame_generation_ready` is set (`framegen_ready = yes`; the boot menu sets it once generation was chosen).
  - Still draws (`fnxf_xiii_frame_generation_still`, on by default): a draw whose position did not change between two frames, or that writes no
    motion, keeps its ordinary shaders; its zero motion is written by blending, and the camera gives the rest. The game's scenery is skinned with bones
    that do not move, so the bones are compared too. Same run, alternating blocks: -1.56 ms GPU (+/- 0.16), -0.35 ms on the render thread.
  - Pictures are given to the display once the GPU has finished them (`fnxf_xiii_present_ready`). `fnxf_xiii_diag_shown` counts the refreshes each one stays.
  - Known defects: a few stray pixels can show near a character's hair when the camera turns fast.


  The interface is found as AMD FidelityFX Frame Interpolation finds it (difference with the picture before the interface), and the
  search in the pictures follows the idea of FidelityFX Optical Flow (both MIT, Copyright (C) 2024 Advanced Micro Devices, Inc.). The code was
  written for this port; AMD's is not included.

## Tried, no gain

Audio mixer on core 3; higher thread priorities; main thread alone on its core; clang instead of GCC; `-O2`; plain reads of guest memory (-2.8 %);
longest tasks first; prefetch from another core; early sends to the GPU; pixel programs limited to 32 registers; front-to-back order; FSR 3.1
in place of MSAA (27.1 FPS in the corridor, 25.1 in the fight).

Dropped as unsafe, because the threads share memory: characters computed without waiting for each other (29 conflicting pairs of
places), and a second task beside physics (710 pairs).

## Known defect, already in 1.0.2

Smoke is cut by a straight horizontal line at the ground. It shows with the original program too. Not compared with an Xbox 360.

## Projects read for ideas

nfsmw-nx (StevensND), NFS-Carbon-NX (zofo007), GTA4NX (kabba536), deadpool-nx (BanhMi93P), Dunwall and Lazarus (VibePorter), fh2-recompiled-nx
(santiagax99), Transformers3DOTM-NX (mzy1996), FF XIII-2 for Switch 2 (wesleyxdz with recomp-nx and RAMIEL), F3NX (YottaImoto), jc2nx (Vasin228),
cvhd-recomp (rashevskyv), nfscarbon-nx (Kaays).

## How "identical" was checked

- Recompiled code: old and new versions of the game's functions run side by side on a PC with random inputs, registers and memory compared.
- Native replacements: compared with the game's own code on a PC, and for some of them in the running game.
- GPU changes: old and new results compared byte by byte on the console (shadow maps, depth copies, MSAA samples), or by still captures.
- PPC tests on the console: 170,445 run, 0 failures, 3 already-known differences.
