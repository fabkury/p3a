// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 p3a Contributors

/**
 * @file p3a_backlight.h
 * @brief From a brightness setting (0 to 100) to the backlight's PWM duty. Pure.
 *
 * Measured on the dev unit by eye, 2026-12-09 (Fab, ledger of that date), with
 * the board's PWM (10 bits, 5 kHz, output inverted: more duty is brighter):
 *  - below about 455 the backlight is off; what is still seen is room light
 *    passing through the panel;
 *  - from there to about 490 it is lit and flickers; 495 and above hold steady;
 *  - the light grows with the duty above 455, about in proportion (540 looked
 *    some four times as bright as 480).
 *
 * So 0 is off (duty 0), 1 is the lowest steady level with a margin (510), 100
 * is full (1023), and between them each step multiplies the light above the
 * threshold by the same factor, so that the steps look even. The board
 * package's own curve put a floor of 47% (481) under every setting: settings
 * 0 to 22 all gave that one flickering level, and 0 never turned the light off.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define P3A_BACKLIGHT_DUTY_MAX       1023  // 10 bits
#define P3A_BACKLIGHT_DUTY_THRESHOLD 455   // where the light starts
#define P3A_BACKLIGHT_DUTY_LOWEST    510   // brightness 1: lit and steady

/** The duty for a brightness in percent; values outside 0 to 100 are clamped. */
uint32_t p3a_backlight_duty(int percent);

#ifdef __cplusplus
}
#endif
