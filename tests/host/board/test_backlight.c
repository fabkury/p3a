// SPDX-License-Identifier: Apache-2.0
// The brightness curve (p3a_backlight.h), on the levels measured on the dev unit.
#include "p3a_backlight.h"
#include "unity.h"

#include <math.h>

void setUp(void) {}
void tearDown(void) {}

static void test_zero_is_off_and_a_hundred_is_full(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, p3a_backlight_duty(0));
    TEST_ASSERT_EQUAL_UINT32(0, p3a_backlight_duty(-5));
    TEST_ASSERT_EQUAL_UINT32(1023, p3a_backlight_duty(100));
    TEST_ASSERT_EQUAL_UINT32(1023, p3a_backlight_duty(250));
}

static void test_one_is_the_lowest_steady_level(void)
{
    TEST_ASSERT_EQUAL_UINT32(P3A_BACKLIGHT_DUTY_LOWEST, p3a_backlight_duty(1));
    TEST_ASSERT_TRUE(P3A_BACKLIGHT_DUTY_LOWEST >= 495);  // 480 flickered, 495 did not
}

// Every setting gives its own level: the old curve gave settings 0 to 22 one level.
static void test_every_step_is_brighter_than_the_one_before(void)
{
    for (int p = 1; p < 100; p++) {
        TEST_ASSERT_TRUE_MESSAGE(p3a_backlight_duty(p + 1) > p3a_backlight_duty(p), "a step that changes nothing");
    }
}

// Even steps: the light above the threshold grows by about the same factor each step.
static void test_the_steps_are_even(void)
{
    const double t = P3A_BACKLIGHT_DUTY_THRESHOLD;
    const double first = (p3a_backlight_duty(26) - t) / (p3a_backlight_duty(1) - t);
    const double last = (p3a_backlight_duty(100) - t) / (p3a_backlight_duty(75) - t);
    TEST_ASSERT_TRUE_MESSAGE(fabs(first - last) < 0.15, "the low steps and the high steps grow alike");
    TEST_ASSERT_UINT32_WITHIN(3, 629, p3a_backlight_duty(50));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_zero_is_off_and_a_hundred_is_full);
    RUN_TEST(test_one_is_the_lowest_steady_level);
    RUN_TEST(test_every_step_is_brighter_than_the_one_before);
    RUN_TEST(test_the_steps_are_even);
    return UNITY_END();
}
