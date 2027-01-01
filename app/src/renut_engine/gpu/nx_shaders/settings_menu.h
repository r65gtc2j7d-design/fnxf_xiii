// perf/exact-cpu (2026-12-31): the boot menu's settings, changed while the game runs (boot_menu_switch.cpp, at its end): L3 + R3
// opens the menu, B or L3 + R3 closes and saves it (fnxf_xiii_settings.ini). backend/game_menu.cpp draws it. It shows only what
// applies at once and does something in the mode and at the resolution in use: the frame rate (60, 40, 30, 20, 15), the
// frame generation (1280x720 in hand, once chosen in the boot menu) and the upscaler where the picture is enlarged. In the language chosen for the game.
#pragma once

#include <cstdint>

#include "renut_engine/gpu/nx_shaders/prepass_screen.h"

namespace renut::nxs {

// The controller as read, before the game sees it (npad buttons, the left stick). True: the game gets nothing of it.
bool GameMenuPad(uint64_t held, int32_t left_x, int32_t left_y);
// 0: closed; else a number that changes with what is to be drawn.
uint32_t GameMenuVersion();
// What to draw; its version.
uint32_t GameMenuContent(MenuText &out);

}  // namespace renut::nxs
