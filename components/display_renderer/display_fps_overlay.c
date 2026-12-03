// SPDX-License-Identifier: Apache-2.0
// Copyright 2025-2026 p3a Contributors

/**
 * @file display_fps_overlay.c
 * @brief FPS overlay rendering for display
 */

#include "display_fps_place.h"
#include "display_renderer_priv.h"
#include "frame_trace.h"

// FPS tracking state
static int64_t s_fps_last_time_us = 0;
static uint32_t s_fps_frame_count = 0;
static uint32_t s_fps_current = 0;

// Simple 5x7 bitmap font for digits 0-9 and space
// Each digit is 5 pixels wide, 7 pixels tall, stored as 7 bytes (1 byte per row)
static const uint8_t s_font_5x7[11][7] = {
    // '0'
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},
    // '1'
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    // '2'
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},
    // '3'
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
    // '4'
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},
    // '5'
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    // '6'
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},
    // '7'
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    // '8'
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},
    // '9'
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    // ' ' (space)
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}
};

// Affine map from logical (user-oriented) coordinates to physical buffer
// coordinates: px = base_px + cx_lx*lx + cx_ly*ly, py = base_py + cy_lx*lx +
// cy_ly*ly. Computed once per overlay from the current rotation (see
// fps_rot_xform) so the per-pixel path is a couple of multiply-adds rather than
// a switch.
typedef struct {
    int base_px, cx_lx, cx_ly;
    int base_py, cy_lx, cy_ly;
} fps_rot_xform_t;

// Build the logical->physical transform for the current whole-screen rotation.
// The overlay is composited directly into the physical back buffer, which the
// render pipeline has already rotated; applying the same rotation here keeps the
// counter at the user's top-right corner, correctly oriented. This matches the
// convention used by the pin/reaction overlays (see display_pin_overlay.c). The
// panel is square (P3A_DISPLAY_WIDTH == P3A_DISPLAY_HEIGHT), so a single
// dimension n suffices.
static fps_rot_xform_t fps_rot_xform(display_rotation_t rotation, int n)
{
    switch (rotation) {
        default:
        case DISPLAY_ROTATION_0:   return (fps_rot_xform_t){ 0,     1,  0,   0,     0,  1 };
        case DISPLAY_ROTATION_90:  return (fps_rot_xform_t){ n - 1, 0, -1,   0,     1,  0 };
        case DISPLAY_ROTATION_180: return (fps_rot_xform_t){ n - 1, -1, 0,   n - 1, 0, -1 };
        case DISPLAY_ROTATION_270: return (fps_rot_xform_t){ 0,     0,  1,   n - 1, -1, 0 };
    }
}

// Draw a single pixel at logical (user-oriented) coordinate (lx, ly) with color
// (r, g, b), mapped to physical buffer space through the precomputed transform.
static inline void fps_draw_pixel(uint8_t *buffer, const fps_rot_xform_t *t,
                                  int lx, int ly, uint8_t r, uint8_t g, uint8_t b)
{
    const int N = P3A_DISPLAY_WIDTH;
    if (lx < 0 || lx >= N || ly < 0 || ly >= N) return;

    int x = t->base_px + t->cx_lx * lx + t->cx_ly * ly;
    int y = t->base_py + t->cy_lx * lx + t->cy_ly * ly;

    uint8_t *row = buffer + (size_t)y * g_display_row_stride;
    size_t idx = (size_t)x * 3U;
    row[idx + 0] = b;
    row[idx + 1] = g;
    row[idx + 2] = r;
}

// Draw a character at logical position (x, y) with given colors, scale factor
static void fps_draw_char(uint8_t *buffer, const fps_rot_xform_t *t,
                          int x, int y, int ch_idx, int scale,
                          uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
                          uint8_t bg_r, uint8_t bg_g, uint8_t bg_b)
{
    if (ch_idx < 0 || ch_idx > 10) return;

    for (int row = 0; row < 7; row++) {
        uint8_t bits = s_font_5x7[ch_idx][row];
        for (int col = 0; col < 5; col++) {
            bool pixel_on = (bits >> (4 - col)) & 1;
            uint8_t r = pixel_on ? fg_r : bg_r;
            uint8_t g = pixel_on ? fg_g : bg_g;
            uint8_t b = pixel_on ? fg_b : bg_b;

            // Draw scaled pixel
            for (int sy = 0; sy < scale; sy++) {
                for (int sx = 0; sx < scale; sx++) {
                    fps_draw_pixel(buffer, t, x + col * scale + sx, y + row * scale + sy, r, g, b);
                }
            }
        }
    }
}

// Draw FPS overlay at the viewer's top right, or top left when the clock has
// the top right (display_fps_place.h)
static void fps_draw_overlay(uint8_t *buffer, uint32_t fps, bool at_left)
{
    // Format: "XXX" (up to 3 digits)
    char fps_str[8];
    int len = snprintf(fps_str, sizeof(fps_str), "%lu", (unsigned long)fps);
    if (len < 0 || len >= (int)sizeof(fps_str)) len = 3;
    
    const int scale = 2;  // 2x scale for better visibility
    const int char_w = 5 * scale + scale;  // Character width + spacing
    const int char_h = 7 * scale;
    const int padding = 6;

    // Precompute the logical->physical rotation transform once for the whole
    // overlay; all positions below are in logical (user-oriented) space.
    const fps_rot_xform_t xform = fps_rot_xform(display_renderer_get_rotation(), P3A_DISPLAY_WIDTH);

    // Position at the user's top corner
    int total_width = len * char_w - scale;  // Remove trailing space
    int x = display_fps_left_edge(at_left, P3A_DISPLAY_WIDTH, total_width, padding);
    int y = padding;

    // Draw background rectangle (semi-transparent effect via darker bg)
    int bg_x = x - 4;
    int bg_y = y - 2;
    int bg_w = total_width + 8;
    int bg_h = char_h + 4;

    for (int by = bg_y; by < bg_y + bg_h && by < P3A_DISPLAY_HEIGHT; by++) {
        for (int bx = bg_x; bx < bg_x + bg_w && bx < P3A_DISPLAY_WIDTH; bx++) {
            if (bx >= 0 && by >= 0) {
                fps_draw_pixel(buffer, &xform, bx, by, 0, 0, 0);
            }
        }
    }

    // Draw each digit
    for (int i = 0; i < len; i++) {
        int ch_idx = 10;  // space by default
        if (fps_str[i] >= '0' && fps_str[i] <= '9') {
            ch_idx = fps_str[i] - '0';
        }
        fps_draw_char(buffer, &xform, x + i * char_w, y, ch_idx, scale,
                      255, 255, 255,  // White foreground
                      0, 0, 0);       // Black background
    }
}

#if CONFIG_P3A_FRAME_TRACE
// Jitter work stream (docs/jitter): worst presented-frame lateness over the
// trailing ~10 s in ms, drawn under the FPS number in yellow, plus a red block
// beside it (towards the middle of the screen) for 2 s after a recorded
// stall. Only when show_fps is on.
static void ft_draw_overlay(uint8_t *buffer, bool at_left)
{
    bool stall_recent = false;
    const int32_t worst_us = frame_trace_overlay_worst_us(&stall_recent);
    char str[8];
    int len = snprintf(str, sizeof(str), "%ld", (long)((worst_us + 999) / 1000));
    if (len < 0 || len >= (int)sizeof(str)) len = 1;

    const int scale = 2;
    const int char_w = 5 * scale + scale;
    const int char_h = 7 * scale;
    const int padding = 6;
    const fps_rot_xform_t xform = fps_rot_xform(display_renderer_get_rotation(), P3A_DISPLAY_WIDTH);
    const int total_width = len * char_w - scale;
    const int x = display_fps_left_edge(at_left, P3A_DISPLAY_WIDTH, total_width, padding);
    const int y = padding + char_h + 8;

    for (int by = y - 2; by < y + char_h + 2; by++) {
        for (int bx = x - 4; bx < x + total_width + 4; bx++) {
            fps_draw_pixel(buffer, &xform, bx, by, 0, 0, 0);
        }
    }
    for (int i = 0; i < len; i++) {
        const int ch_idx = (str[i] >= '0' && str[i] <= '9') ? (str[i] - '0') : 10;
        fps_draw_char(buffer, &xform, x + i * char_w, y, ch_idx, scale, 255, 255, 0, 0, 0, 0);
    }
    if (stall_recent) {
        const int sx = at_left ? x + total_width + 4 + 4 : x - 4 - 16;
        for (int by = y; by < y + char_h; by++) {
            for (int bx = sx; bx < sx + 12; bx++) {
                fps_draw_pixel(buffer, &xform, bx, by, 255, 0, 0);
            }
        }
    }
}
#endif

// A source that has nothing new (a still picture) is not asked to draw, so
// nothing would put the counter on the panel, refresh it, or take it off.
// The producer asks here before each frame whether the counter needs one
// drawn for its own sake. Producer task only, like the draw below.
static bool s_fps_drawn_shown;    // whether the last frame drawn carried the counter
static bool s_fps_drawn_left;     // and on which side
static int64_t s_fps_last_draw_us;
static bool s_fps_own_redraw;     // the next frame is drawn for the counter, not by the source

bool display_fps_overlay_due(void)
{
    const bool show = atomic_load(&g_display_show_fps);
    if (show != s_fps_drawn_shown) {
        return true;  // switched on or off since the last frame
    }
    if (show && atomic_load(&g_display_fps_at_left) != s_fps_drawn_left) {
        return true;  // the clock took its corner or gave it back
    }
    if (show && esp_timer_get_time() - s_fps_last_draw_us >= 1000000) {
        s_fps_own_redraw = true;  // once a second, so that a still shows a live "0"
        return true;
    }
    return false;
}

// Update FPS counter and optionally draw overlay
static void fps_update_and_draw(uint8_t *buffer, void *ctx)
{
    (void)ctx;
    int64_t now_us = esp_timer_get_time();
    const bool s_fps_show_cached = atomic_load(&g_display_show_fps);
    const bool at_left = atomic_load(&g_display_fps_at_left);
    s_fps_drawn_shown = s_fps_show_cached;
    s_fps_drawn_left = at_left;
    s_fps_last_draw_us = now_us;

    // Frames the source produced are counted; a redraw made for the counter is not.
    if (s_fps_own_redraw) {
        s_fps_own_redraw = false;
    } else {
        s_fps_frame_count++;
    }

    if (s_fps_last_time_us == 0) {
        s_fps_last_time_us = now_us;
        return;
    }
    
    int64_t elapsed_us = now_us - s_fps_last_time_us;
    if (elapsed_us >= 1000000) {
        // Calculate FPS
        s_fps_current = (uint32_t)((uint64_t)s_fps_frame_count * 1000000ULL / (uint64_t)elapsed_us);
        s_fps_frame_count = 0;
        s_fps_last_time_us = now_us;
    }
    
    // Draw overlay if enabled
    if (s_fps_show_cached && buffer) {
        fps_draw_overlay(buffer, s_fps_current, at_left);
    }
#if CONFIG_P3A_FRAME_TRACE
    if (s_fps_show_cached && buffer) {
        ft_draw_overlay(buffer, at_left);
    }
#endif
}

void display_fps_overlay_register(void)
{
    // Over the UI source too: the counter measures the pipeline, whatever draws.
    display_renderer_add_overlay(fps_update_and_draw, NULL, true);
}
