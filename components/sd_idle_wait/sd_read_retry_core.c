// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 p3a Contributors
// The pure half of the SD read retry (D107). See sd_read_retry_core.h.

#include "sd_read_retry_core.h"

#include <stddef.h>

// R1 card status (SD Physical Layer Simplified Specification, 4.10.1):
// bits 12..9 the current state, bit 8 READY_FOR_DATA.
#define R1_STATE(r1)        (((r1) >> 9) & 0xFu)
#define R1_STATE_TRANSFER   4u
#define R1_READY_FOR_DATA   (1u << 8)

bool sd_r1_ready_in_transfer(uint32_t r1)
{
    return R1_STATE(r1) == R1_STATE_TRANSFER && (r1 & R1_READY_FOR_DATA) != 0;
}

esp_err_t sd_read_retry_run(const sd_read_retry_io_t *io, sd_read_retry_outcome_t *out)
{
    sd_read_retry_outcome_t o = {0};
    o.first = io->read(io->ctx);
    o.result = o.first;
    if (o.first == ESP_ERR_TIMEOUT) {
        const int64_t t0 = io->now_us(io->ctx);
        for (;;) {
            uint32_t r1 = 0;
            const bool ready = io->status(io->ctx, &r1) == ESP_OK && sd_r1_ready_in_transfer(r1);
            const int64_t waited = io->now_us(io->ctx) - t0;
            if (ready) {
                o.waited_us = waited;
                o.retried = true;
                o.result = io->read(io->ctx);
                break;
            }
            if (waited >= SD_READ_RETRY_WAIT_US) {
                o.waited_us = waited;
                break;
            }
            io->sleep(io->ctx);
        }
    }
    if (out != NULL) {
        *out = o;
    }
    return o.result;
}
