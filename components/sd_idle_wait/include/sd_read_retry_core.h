// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 p3a Contributors

/**
 * @file sd_read_retry_core.h
 * @brief The pure half of the SD read retry (D107): when to read again.
 *
 * The IDF's SD host gives a read up at a fixed 100 ms and never tries it
 * again. A card can be slower than that once in a long while under write
 * load (once in 553,711 reads of the 27-hour soak, ledger 2026-11-30); its
 * data then arrives just after the request has ended, and a read sent before
 * the card is done is refused as an illegal command. So a read that timed out
 * waits until the card says it is back in transfer state and ready, and is
 * made once more. Once: a card that misses twice in a row is not having a
 * slow moment, and the failure goes up as it always did.
 *
 * No IDF includes: the hardware is reached through sd_read_retry_io_t, which
 * the device half (sd_read_retry.c) fills and the host test fakes.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// How long a read that timed out waits for the card before it is given up
// without a second try. The soak's card was ready about 20 ms after the miss.
#define SD_READ_RETRY_WAIT_US (500 * 1000)

typedef struct {
    esp_err_t (*read)(void *ctx);                    // the read itself
    esp_err_t (*status)(void *ctx, uint32_t *r1);    // CMD13: the card's R1 status
    int64_t (*now_us)(void *ctx);
    void (*sleep)(void *ctx);                        // one scheduler tick
    void *ctx;
} sd_read_retry_io_t;

typedef struct {
    esp_err_t first;      // what the first read returned
    esp_err_t result;     // what the call returns
    bool retried;         // a second read was made
    int64_t waited_us;    // from the miss to the card being ready (or to giving up)
} sd_read_retry_outcome_t;

/** True when an R1 status says the card is in transfer state and ready for data. */
bool sd_r1_ready_in_transfer(uint32_t r1);

/**
 * Reads; on ESP_ERR_TIMEOUT asks the card's status, once per sleep, until it
 * is ready in transfer state, then reads once more. Any other error, or a
 * card not ready within SD_READ_RETRY_WAIT_US, is returned as it came.
 * @p out may be NULL.
 */
esp_err_t sd_read_retry_run(const sd_read_retry_io_t *io, sd_read_retry_outcome_t *out);

#ifdef __cplusplus
}
#endif
