// SPDX-License-Identifier: Apache-2.0
// Where the FPS counter goes: out of the clock's way.
#include "display_fps_place.h"
#include "ui_clock.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_the_counter_leaves_the_top_right_only_to_a_clock_that_is_there(void)
{
    for (int place = 0; place < 9; place++) {
        TEST_ASSERT_FALSE(display_fps_at_left(false, place));  // a clock that is off is in nobody's way
        TEST_ASSERT_EQUAL(place == UI_CLOCK_TOP_RIGHT, display_fps_at_left(true, place));
    }
    TEST_ASSERT_FALSE(display_fps_at_left(true, -1));
    TEST_ASSERT_FALSE(display_fps_at_left(true, 99));
    // The renderer's number for the corner is the clock's own.
    TEST_ASSERT_EQUAL(UI_CLOCK_TOP_RIGHT, DISPLAY_FPS_CLOCK_TOP_RIGHT);
}

static void test_it_keeps_the_same_distance_from_either_side(void)
{
    TEST_ASSERT_EQUAL(720 - 34 - 6, display_fps_left_edge(false, 720, 34, 6));
    TEST_ASSERT_EQUAL(6, display_fps_left_edge(true, 720, 34, 6));
    // Wider, it grows away from the side it is on.
    TEST_ASSERT_EQUAL(720 - 46 - 6, display_fps_left_edge(false, 720, 46, 6));
    TEST_ASSERT_EQUAL(6, display_fps_left_edge(true, 720, 46, 6));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_the_counter_leaves_the_top_right_only_to_a_clock_that_is_there);
    RUN_TEST(test_it_keeps_the_same_distance_from_either_side);
    return UNITY_END();
}
