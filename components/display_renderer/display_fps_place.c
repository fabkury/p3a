// SPDX-License-Identifier: Apache-2.0
// Where the FPS counter goes. See display_fps_place.h. Pure.

#include "display_fps_place.h"

bool display_fps_at_left(bool clock_on, int clock_place)
{
    return clock_on && clock_place == DISPLAY_FPS_CLOCK_TOP_RIGHT;
}

int display_fps_left_edge(bool at_left, int view_width, int width, int padding)
{
    return at_left ? padding : view_width - width - padding;
}
