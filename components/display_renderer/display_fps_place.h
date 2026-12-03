// SPDX-License-Identifier: Apache-2.0
// Where the FPS counter goes. Pure: host-tested
// (tests/host/display/test_fps_place.c). Private to the renderer.
//
// The counter's home is the viewer's top right corner, which is also the
// clock's default place. The clock is the UI's, a layer above, so the
// renderer cannot ask it where it is; it reads the same two settings the
// clock does and steps aside, to the top left, when they put the clock in
// its corner. No other place of the clock reaches the counter: the widest
// clock in the top middle ends 190 pixels short of the screen's edge.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// The `clock_position` setting's value for the top right: places are
// numbered along the rows from the top left, three to a row.
#define DISPLAY_FPS_CLOCK_TOP_RIGHT 2

// True when the counter goes to the top left: the clock is switched on
// (`clock_enabled`) and set to the top right (`clock_position`). Whether the
// clock is drawn yet (it waits for the time) is not asked: a counter that
// moved when the time arrived would be a surprise.
bool display_fps_at_left(bool clock_on, int clock_place);

// The left edge, in the viewer's pixels, of something `width` wide that
// keeps `padding` from the side of a screen `view_width` wide it is on.
int display_fps_left_edge(bool at_left, int view_width, int width, int padding);

#ifdef __cplusplus
}
#endif
