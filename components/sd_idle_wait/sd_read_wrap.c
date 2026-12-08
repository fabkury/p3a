// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 p3a Contributors

/**
 * @file sd_read_wrap.c
 * @brief The one link-time wrap of sdmmc_read_sectors() (GNU ld --wrap).
 *
 * Two things want it, and ld takes one wrap per symbol, so both live here:
 * the read retry (CONFIG_P3A_SD_READ_RETRY, D107) and the frame trace's
 * timing of each read (CONFIG_P3A_FRAME_TRACE; frame_trace_wraps.c keeps the
 * write and flash wraps). With the retry on, each try is timed on its own.
 * Linked when either option is set (CMakeLists.txt).
 */

#include "esp_err.h"
#include "esp_private/sdmmc_common.h"
#include "frame_trace.h"
#include "sd_read_retry.h"
#include "sdkconfig.h"

esp_err_t __real_sdmmc_read_sectors(sdmmc_card_t *card, void *dst, size_t start_block, size_t block_count);

static esp_err_t traced_read(sdmmc_card_t *card, void *dst, size_t start_block, size_t block_count)
{
    const int64_t t0 = frame_trace_now_us();
    const esp_err_t err = __real_sdmmc_read_sectors(card, dst, start_block, block_count);
    frame_trace_mark_span(FT_MARK_SD_READ, t0, (uint32_t)(block_count * 512));
    (void)t0;   // the mark compiles to nothing without the trace
    return err;
}

esp_err_t __wrap_sdmmc_read_sectors(sdmmc_card_t *card, void *dst, size_t start_block, size_t block_count)
{
#if CONFIG_P3A_SD_READ_RETRY
    if (!host_is_spi(card)) {
        return sd_read_with_retry(card, dst, start_block, block_count, traced_read);
    }
#endif
    return traced_read(card, dst, start_block, block_count);
}
