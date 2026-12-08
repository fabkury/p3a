// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 p3a Contributors

/**
 * @file sd_read_retry.c
 * @brief The device half of the SD read retry (D107): the card, the clock,
 *        the log line and the counts. The rule is sd_read_retry_core.c.
 */

#include "sd_read_retry.h"
#include "sd_read_retry_core.h"

#include "esp_log.h"
#include "esp_private/sdmmc_common.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "frame_trace.h"

static const char *TAG = "sd_read_retry";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static sd_read_retry_stats_t s_stats;

typedef struct {
    sdmmc_card_t *card;
    void *dst;
    size_t start_block;
    size_t block_count;
    sd_read_fn_t read;
} read_ctx_t;

static esp_err_t io_read(void *ctx)
{
    const read_ctx_t *c = ctx;
    return c->read(c->card, c->dst, c->start_block, c->block_count);
}

static esp_err_t io_status(void *ctx, uint32_t *r1)
{
    const read_ctx_t *c = ctx;
    return sdmmc_send_cmd_send_status(c->card, r1);
}

static int64_t io_now_us(void *ctx)
{
    (void)ctx;
    return esp_timer_get_time();
}

static void io_sleep(void *ctx)
{
    (void)ctx;
    vTaskDelay(1);   // one CMD13 per tick, as fix 8 polls
}

esp_err_t sd_read_with_retry(sdmmc_card_t *card, void *dst, size_t start_block, size_t block_count,
                             sd_read_fn_t read)
{
    read_ctx_t ctx = {card, dst, start_block, block_count, read};
    const sd_read_retry_io_t io = {io_read, io_status, io_now_us, io_sleep, &ctx};
    sd_read_retry_outcome_t out;
    const esp_err_t err = sd_read_retry_run(&io, &out);
    if (out.first != ESP_ERR_TIMEOUT) {
        return err;
    }
    const int ms = (int)(out.waited_us / 1000);
    if (!out.retried) {
        ESP_LOGE(TAG, "read of %u sector(s) at %u timed out, and the card was not ready after %d ms: not read again",
                 (unsigned)block_count, (unsigned)start_block, ms);
        return err;
    }
    portENTER_CRITICAL(&s_lock);
    s_stats.retried++;
    if (err == ESP_OK) {
        s_stats.recovered++;
    }
    portEXIT_CRITICAL(&s_lock);
    frame_trace_mark_span(FT_MARK_USER, esp_timer_get_time() - out.waited_us, 0x5D2E0000u | ((uint32_t)ms & 0xFFFFu));
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "read of %u sector(s) at %u timed out; the card was ready again after %d ms and the second read worked",
                 (unsigned)block_count, (unsigned)start_block, ms);
    } else {
        ESP_LOGE(TAG, "read of %u sector(s) at %u timed out; the card was ready again after %d ms, the second read failed too (%s)",
                 (unsigned)block_count, (unsigned)start_block, ms, esp_err_to_name(err));
    }
    return err;
}

sd_read_retry_stats_t sd_read_retry_stats(void)
{
    portENTER_CRITICAL(&s_lock);
    const sd_read_retry_stats_t s = s_stats;
    portEXIT_CRITICAL(&s_lock);
    return s;
}
