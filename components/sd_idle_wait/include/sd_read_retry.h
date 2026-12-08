// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 p3a Contributors

/**
 * @file sd_read_retry.h
 * @brief One more try of an SD read that timed out (D107, O25).
 *
 * With CONFIG_P3A_SD_READ_RETRY (default y) every sdmmc_read_sectors() goes
 * through sd_read_with_retry(), linked over the IDF's function with
 * --wrap=sdmmc_read_sectors beside fix 8's wrap (sd_idle_wait.c). The rule is
 * sd_read_retry_core.h. Each retry is logged once and counted; the counts are
 * in GET /api/v2/status (storage.read_retries, storage.read_recovered).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef esp_err_t (*sd_read_fn_t)(sdmmc_card_t *card, void *dst, size_t start_block, size_t block_count);

/**
 * Reads with @p read and, if it timed out, waits for the card and reads with
 * it once more. The wrap passes the IDF's own read; the device test passes
 * one that fails on purpose.
 */
esp_err_t sd_read_with_retry(sdmmc_card_t *card, void *dst, size_t start_block, size_t block_count,
                             sd_read_fn_t read);

typedef struct {
    uint32_t retried;     // reads made a second time since boot
    uint32_t recovered;   // of those, the ones the second read saved
} sd_read_retry_stats_t;

sd_read_retry_stats_t sd_read_retry_stats(void);

#ifdef __cplusplus
}
#endif
