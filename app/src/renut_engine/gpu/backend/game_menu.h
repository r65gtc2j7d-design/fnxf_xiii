// perf/exact-cpu (2026-12-31): the settings menu in play (nx_shaders/settings_menu.h), drawn over the picture right before the
// present, as the achievement popup is. Closed, it costs a load a present.
#pragma once

#include <cstdint>

namespace plume {
class RenderCommandList;
}

namespace renut::gpu {
struct VideoState;

namespace game_menu {

// Before the device goes; caller holds s.mutex and has waited for the GPU.
void ShutdownLocked(VideoState &s);
// In PresentLocked with the back buffer bound.
bool DrawLocked(VideoState &s, plume::RenderCommandList *cmd, uint32_t out_w, uint32_t out_h);

}  // namespace game_menu
}  // namespace renut::gpu
