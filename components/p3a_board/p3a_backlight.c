// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 p3a Contributors
// From a brightness setting to the backlight's duty. See p3a_backlight.h. Pure.

#include "p3a_backlight.h"

#include <math.h>

uint32_t p3a_backlight_duty(int percent)
{
    if (percent <= 0) {
        return 0;  // off
    }
    if (percent >= 100) {
        return P3A_BACKLIGHT_DUTY_MAX;
    }
    // The light above the threshold, from the lowest steady level to full, in equal ratios.
    const double low = P3A_BACKLIGHT_DUTY_LOWEST - P3A_BACKLIGHT_DUTY_THRESHOLD;
    const double high = P3A_BACKLIGHT_DUTY_MAX - P3A_BACKLIGHT_DUTY_THRESHOLD;
    const double light = low * pow(high / low, (double)(percent - 1) / 99.0);
    return (uint32_t)(P3A_BACKLIGHT_DUTY_THRESHOLD + light + 0.5);
}
