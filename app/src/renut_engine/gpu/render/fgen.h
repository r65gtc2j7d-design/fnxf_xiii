// perf/exact-cpu (2026-12-31, fnxf_xiii_frame_generation): a generated image between two of the game's, off by default. The
// game keeps its pace (30 images a second); the display shows, at its own 60, the generated image and then the game's.
// Not an exact option: half of what is shown is made up. render/fgen.cpp.
#pragma once

#include <cstdint>

#include <plume_render_interface.h>

#include "renut_engine/gpu/render/fsr3.h"

namespace renut::gpu {
struct VideoState;
struct HostSurface;
}

namespace renut::gpu::fgen {

// 0 off, 1 the light one (the game's motion vectors), 2 the complete one (and the motion seen in the pictures). Read as it stands: the menu in play changes it.
int Mode();
// Whether the frames draw motion vectors for it: on, and the run's start made the scene's shaders for it (the boot menu's
// Frame generation row, once: fnxf_xiii_frame_generation_ready).
bool InRun();
int PresentKind(bool generated);  // RexSwitchPresentKind's: the image about to be presented, with a generated one before it or being it
bool Ready();   // the shaders are made: it can be turned on
bool Steady();  // fnxf_xiii_frame_generation_steady + 1

// The finished picture, before the interface is drawn over it: kept with the scene's motion. Between two draws; the
// caller binds everything again. False: nothing recorded.
bool CaptureLocked(VideoState &s, HostSurface *picture, const Fsr3SceneInputs &scene);

// At the present: whether an image can be made between the last present and this one.
bool ReadyLocked(uint32_t out_w, uint32_t out_h);
// fnxf_xiii_diag_frame_generation 2: the generated image stays in the place of the game's.
bool OnlyGenerated();
// Draws it into the bound back buffer (its size as given to ReadyLocked); 'shown' the picture presented (its bindless
// slot), with the interface.
bool DrawLocked(VideoState &s, plume::RenderCommandList *cmd, uint32_t shown);
// Once a present, after it: 'generated' an image was shown before it.
void NotePresentedLocked(bool generated);

}  // namespace renut::gpu::fgen
