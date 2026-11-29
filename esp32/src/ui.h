// Touch UI, portrait 240x320. Immediate mode: every frame is drawn into a
// sprite from the current state snapshot, buttons register their hit areas
// while being drawn.
#pragma once

#include "board.h"

namespace ui {

void begin(board::Display& lcd);
void loop();
bool touched();  // raw touch state, for the boot-time "hold for setup" check
// full-screen text page (boot, setup, OTA); lines may be empty
void message(const char* title, const char* const* lines, int count);

}  // namespace ui
