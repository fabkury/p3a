// SPDX-License-Identifier: Apache-2.0
// Copyright 2025-2026 p3a Contributors

/**
 * @file http_fetch.c
 * @brief Shared HTTP fetch/download helper — see http_fetch.h.
 *
 * Both public entry points are thin wrappers over do_fetch(), which owns the
 * one copy of: client config, optional POST open()+write(), status
 * classification, the standardized retry/backoff/truncation/Retry-After loop,
 * optional manual 3xx-redirect following, and the optional SDIO poll-wait.
 * The only per-sink difference is how the body is consumed (buffer vs file).
 *
 * The retry/truncation behavior intentionally mirrors the pre-refactor Giphy
 * path (components/giphy/giphy_download.c, components/giphy/giphy_api.c) so the
 * migration is behavior-preserving for the sites that already retried, and a
 * net improvement (the same robustness) for the sites that did not.
 *
 * do_fetch() also owns a process-wide TLS concurrency gate (a counting
 * semaphore) so overlapping HTTPS transfers can't starve each other on the
 * single Wi-Fi link — see the gate section below.
 */

#include "http_fetch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>   // strcasecmp
#include <unistd.h>    // ftruncate, fsync, unlink
#include <errno.h>

#include "sdkconfig.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "mbedtls/sha256.h"
#include "fetch_keep.h"
#include "p3a_err.h"
#include "p3a_event.h"
#include "p3a_job.h"
#include "p3a_mem.h"
#include "p3a_storage.h"
#include "sdio_bus.h"
#include "fs_atomic.h"   // atomic tmp->final finalize (reports to sd_health)
#include "sd_health.h"
#include "sd_repair.h"

static const char *TAG = "http_fetch";

// Belt-and-suspenders: the Kconfig default is 2, but keep the helper buildable
// if the option is ever stripped from a generated sdkconfig.
#ifndef CONFIG_HTTP_FETCH_MAX_CONCURRENT_TLS
#define CONFIG_HTTP_FETCH_MAX_CONCURRENT_TLS 2
#endif

#define HTTP_FETCH_DEFAULT_TIMEOUT_MS   15000
#define HTTP_FETCH_DEFAULT_RX_BUFFER    4096
#define HTTP_FETCH_DEFAULT_ATTEMPTS     3
#define HTTP_FETCH_DEFAULT_CHUNK        (32 * 1024)
// Alignment that lets the ESP32-P4 SD host DMA directly to/from PSRAM (L2 cache line).
#define HTTP_FETCH_SD_DMA_ALIGN         128
#define HTTP_FETCH_DEFAULT_REDIRECTS    5
#define HTTP_FETCH_DEFAULT_SDIO_WAIT_S  120
#define HTTP_FETCH_URL_MAX              2048   // working URL + captured Location (manual redirect);
                                               // GitHub's signed asset addresses are about 900 characters

static const uint32_t s_default_backoff_ms[HTTP_FETCH_DEFAULT_ATTEMPTS] = {0, 1000, 3000};

// ---------------------------------------------------------------------------
// TLS concurrency gate
//
// Every transfer issued through this helper passes through a process-wide
// counting semaphore, so at most CONFIG_HTTP_FETCH_MAX_CONCURRENT_TLS fetches
// hold a live TLS session at once. Overlapping HTTPS streams on the single
// Wi-Fi link were starving large downloads: a socket read stalls past the
// timeout, lwIP returns EAGAIN ("esp_tls_conn_read error, errno=No more
// processes"), esp_http_client maps that to end-of-stream, and the body is
// retried as a truncated read — which big GIFs could lose on every attempt.
// Gating concurrency caps that contention structurally; raising the lwIP recv
// mailboxes only raised the ceiling.
//
// Lazy init: do_fetch() runs from several tasks (download_mgr, giphy refresh,
// museum refresh, show_url) with no shared init point. xSemaphoreCreateCounting
// allocates, so it runs OUTSIDE the critical section; a compare-and-set under a
// spinlock publishes the winner and any racing loser deletes its spare. If the
// allocation fails we degrade to ungated rather than wedging every fetcher.
// ---------------------------------------------------------------------------

static SemaphoreHandle_t s_tls_gate = NULL;
static portMUX_TYPE      s_tls_gate_lock = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t tls_gate(void)
{
    SemaphoreHandle_t gate = s_tls_gate;
    if (gate) return gate;

    SemaphoreHandle_t created =
        xSemaphoreCreateCounting(CONFIG_HTTP_FETCH_MAX_CONCURRENT_TLS,
                                 CONFIG_HTTP_FETCH_MAX_CONCURRENT_TLS);
    if (!created) {
        ESP_LOGE(TAG, "TLS gate alloc failed; proceeding ungated");
        return NULL;
    }
    // The bundle says "Certificate validated" at INFO for every TLS session:
    // in a three-hour soak that was nine lines in ten of the whole log. Its
    // warnings and errors (a certificate that did not validate) stay.
    esp_log_level_set("esp-x509-crt-bundle", ESP_LOG_WARN);

    portENTER_CRITICAL(&s_tls_gate_lock);
    if (s_tls_gate == NULL) {
        s_tls_gate = created;   // publish ours
        created = NULL;
    }
    gate = s_tls_gate;
    portEXIT_CRITICAL(&s_tls_gate_lock);

    if (created) vSemaphoreDelete(created);  // lost the race; drop the spare
    return gate;
}

// ---------------------------------------------------------------------------
// The kept connection (D115; the rules are in fetch_keep.h)
//
// After a request that ended well its client, connection open, goes into
// this one slot instead of being closed. The next fetch takes it out: it
// uses it if the rules allow, and closes it otherwise before it opens its
// own, so that an idle session never stands beside a new one. A client is
// in the slot or in one task's hands, never both, so nothing else guards it.
//
// What closes an idle one: a timer, 20 seconds after its last use, and the
// network going down. Both hand the closing to a job: closing a TLS session
// is not work for the timer task or the event dispatcher.
// ---------------------------------------------------------------------------

static struct {
    esp_http_client_handle_t client;
    fetch_keep_key_t key;
    int64_t since_ms;  // when it was last used
} s_kept;
static portMUX_TYPE s_kept_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_keep_timer;
static bool s_keep_starting;

static int64_t keep_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void client_drop(esp_http_client_handle_t client)
{
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
}

// Takes the kept client out of the slot; NULL when there is none.
static esp_http_client_handle_t kept_take(fetch_keep_key_t *key, int64_t *idle_ms)
{
    const int64_t now = keep_now_ms();
    portENTER_CRITICAL(&s_kept_lock);
    esp_http_client_handle_t client = s_kept.client;
    s_kept.client = NULL;
    *key = s_kept.key;
    *idle_ms = now - s_kept.since_ms;
    portEXIT_CRITICAL(&s_kept_lock);
    return client;
}

static void keep_arm(int64_t in_ms)
{
    if (s_keep_timer != NULL) {
        esp_timer_stop(s_keep_timer);  // an error only says it was not running
        esp_timer_start_once(s_keep_timer, (uint64_t)(in_ms < 100 ? 100 : in_ms) * 1000);
    }
}

// Puts a client into the slot as last used at `since_ms`. With the slot
// taken meanwhile (another task's fetch ended first) this one is closed.
static void kept_put(esp_http_client_handle_t client, const fetch_keep_key_t *key, int64_t since_ms)
{
    portENTER_CRITICAL(&s_kept_lock);
    const bool stored = s_kept.client == NULL;
    if (stored) {
        s_kept.client = client;
        s_kept.key = *key;
        s_kept.since_ms = since_ms;
    }
    portEXIT_CRITICAL(&s_kept_lock);
    if (stored) {
        keep_arm(since_ms + FETCH_KEEP_IDLE_MS - keep_now_ms() + 200);
    } else {
        client_drop(client);
    }
}

// arg: non-NULL to close it whatever its age (the network went down).
static esp_err_t keep_close_job(void *arg)
{
    fetch_keep_key_t key;
    int64_t idle_ms = 0;
    esp_http_client_handle_t client = kept_take(&key, &idle_ms);
    if (client == NULL) {
        return ESP_OK;
    }
    if (arg != NULL || idle_ms >= FETCH_KEEP_IDLE_MS || idle_ms < 0) {
        client_drop(client);
    } else {
        kept_put(client, &key, keep_now_ms() - idle_ms);  // used again since the timer was set
    }
    return ESP_OK;
}

static void keep_timer_cb(void *arg)
{
    (void)arg;
    if (p3a_job_submit(P3A_JOBS_IO, "close the kept connection", keep_close_job, NULL, NULL) != ESP_OK) {
        keep_arm(5000);  // the runner is full: asked again soon
    }
}

static void keep_on_net_down(const p3a_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    p3a_job_submit(P3A_JOBS_IO, "close the kept connection", keep_close_job, (void *)1, NULL);
}

// Once, by whichever fetch comes first: the timer and the subscription.
static void keep_start(void)
{
    portENTER_CRITICAL(&s_kept_lock);
    const bool mine = !s_keep_starting;
    s_keep_starting = true;
    portEXIT_CRITICAL(&s_kept_lock);
    if (!mine) {
        return;
    }
    const esp_timer_create_args_t args = {.callback = keep_timer_cb, .name = "fetch_keep"};
    esp_timer_handle_t timer = NULL;
    if (esp_timer_create(&args, &timer) != ESP_OK) {
        // Without a timer nothing would close an idle connection: none is kept.
        ESP_LOGE(TAG, "no timer for the kept connection; connections are not kept");
        return;
    }
    p3a_event_subscribe(P3A_EVENT_NET_DOWN, keep_on_net_down, NULL);
    s_keep_timer = timer;
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

typedef struct {
    char location[HTTP_FETCH_URL_MAX];
} redir_ctx_t;

// Capture the Location header on a redirect (manual-redirect mode only).
static esp_err_t capture_location_cb(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->user_data &&
        evt->header_key && evt->header_value &&
        strcasecmp(evt->header_key, "Location") == 0) {
        redir_ctx_t *ctx = (redir_ctx_t *)evt->user_data;
        strlcpy(ctx->location, evt->header_value, sizeof(ctx->location));
    }
    return ESP_OK;
}

// How much of a URL may be logged: its scheme and host. Giphy's API key
// travels in the query and Klipy's in the path, and a key is never logged.
static int url_log_len(const char *url)
{
    const char *host = strstr(url, "://");
    host = host != NULL ? host + 3 : url;
    return (int)(host - url) + (int)strcspn(host, "/?#");
}

// Parse a numeric Retry-After (seconds). Mirrors the old ai_parse_retry_after:
// leading spaces skipped, non-positive/non-numeric -> 0, capped at 1 hour.
static uint32_t parse_retry_after(const char *value)
{
    if (!value) return 0;
    while (*value == ' ') value++;
    char *end = NULL;
    long v = strtol(value, &end, 10);
    if (end == value || v <= 0) return 0;
    if (v > 3600) v = 3600;
    return (uint32_t)v;
}

static uint32_t backoff_for(const http_fetch_request_t *req, int attempt)
{
    if (req->backoff_ms) return req->backoff_ms[attempt];
    int idx = (attempt < HTTP_FETCH_DEFAULT_ATTEMPTS) ? attempt : HTTP_FETCH_DEFAULT_ATTEMPTS - 1;
    return s_default_backoff_ms[idx];
}

static void apply_headers(esp_http_client_handle_t client, const http_fetch_request_t *req)
{
    if (req->user_agent) {
        esp_http_client_set_header(client, "User-Agent", req->user_agent);
    }
    for (size_t i = 0; i < req->header_count; i++) {
        if (req->headers[i].name && req->headers[i].value) {
            esp_http_client_set_header(client, req->headers[i].name, req->headers[i].value);
        }
    }
}

// Makes a kept client ready for another request to the same host. The
// headers of the request before go, and "Host" with them: the client sets
// it itself only when the host changes, so it is set here, the way the
// client writes it (the port only when it is not the scheme's own). A
// request without it is answered 404 by servers that serve many names.
static bool client_retarget(esp_http_client_handle_t client, const fetch_keep_key_t *key, const char *url, bool post,
                            int timeout_ms)
{
    char host[FETCH_KEEP_HOST_MAX + 8];
    if (key->port == 80 || key->port == 443) {
        snprintf(host, sizeof(host), "%s", key->host);
    } else {
        snprintf(host, sizeof(host), "%s:%u", key->host, (unsigned)key->port);
    }
    return esp_http_client_delete_all_headers(client) == ESP_OK && esp_http_client_set_url(client, url) == ESP_OK &&
           esp_http_client_set_header(client, "Host", host) == ESP_OK &&
           esp_http_client_set_method(client, post ? HTTP_METHOD_POST : HTTP_METHOD_GET) == ESP_OK &&
           esp_http_client_set_timeout_ms(client, timeout_ms) == ESP_OK &&
           esp_http_client_set_header(client, "User-Agent", "ESP32 HTTP Client/1.0") == ESP_OK;  // the client's own default
}

// Block (poll, never acquire) while the SDIO bus is held by a WiFi-heavy op.
static esp_err_t sdio_wait(const http_fetch_request_t *req)
{
    if (!req->wait_on_sdio || !sdio_bus_is_locked()) return ESP_OK;

    const char *who = req->sdio_requester ? req->sdio_requester : "http_fetch";
    const char *holder = sdio_bus_get_holder();
    ESP_LOGI(TAG, "[%s] SDIO bus locked by %s, waiting...", who, holder ? holder : "unknown");

    int max_wait = req->sdio_wait_max_s ? req->sdio_wait_max_s : HTTP_FETCH_DEFAULT_SDIO_WAIT_S;
    int waited = 0;
    while (sdio_bus_is_locked() && waited < max_wait) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        waited++;
    }
    if (waited >= max_wait) {
        ESP_LOGE(TAG, "[%s] SDIO bus still locked after %ds, aborting", who, max_wait);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Sink: where the body goes (caller buffer vs file)
// ---------------------------------------------------------------------------

typedef enum { SINK_BUFFER, SINK_FILE, SINK_STREAM } sink_kind_t;

typedef struct {
    sink_kind_t kind;
    // buffer sink
    char   *buf;
    size_t  buf_size;
    // file sink
    FILE   *f;
    uint8_t *chunk;
    size_t  chunk_size;
    mbedtls_sha256_context *sha;  // NULL unless the caller asked for the file's hash
    // stream sink (it shares the file sink's chunk and hash)
    const http_fetch_stream_t *stream;
    esp_err_t stream_err;         // what a stream callback refused with
    // output
    size_t  bytes;   // bytes delivered in the current attempt
} fetch_sink_t;

typedef enum {
    BODY_OK = 0,
    BODY_READ_ERR,
    BODY_WRITE_ERR,
    BODY_TOO_LARGE,
    BODY_BUFFER_FULL,
    BODY_ABORTED,
} body_status_t;

// Reset the sink before an attempt/hop. Returns false only on a fatal file error.
static bool sink_reset(fetch_sink_t *s)
{
    s->bytes = 0;
    if (s->sha) {
        // A retry or a redirect starts the body over: so does its hash.
        mbedtls_sha256_free(s->sha);
        mbedtls_sha256_init(s->sha);
        mbedtls_sha256_starts(s->sha, 0);
    }
    if (s->kind == SINK_FILE && s->f) {
        rewind(s->f);
        if (ftruncate(fileno(s->f), 0) != 0) {
            ESP_LOGE(TAG, "Failed to truncate temp file");
            return false;
        }
    }
    if (s->kind == SINK_STREAM && s->stream->restart) {
        s->stream_err = s->stream->restart(s->stream->ctx);
        if (s->stream_err != ESP_OK) {
            return false;
        }
    }
    return true;
}

static body_status_t read_into_buffer(fetch_sink_t *s, esp_http_client_handle_t client,
                                       int64_t content_length,
                                       const http_fetch_request_t *req)
{
    // Read in bounded chunks like read_into_file: esp_http_client_read()
    // loops internally until it fills the requested length or hits EOF, so
    // asking for the whole remaining buffer turns a large download into one
    // blocking call and the progress callback fires only once, at the end
    // (this froze the web UI OTA download display at "Starting download...").
    const size_t max_read = req->chunk_size ? req->chunk_size : HTTP_FETCH_DEFAULT_CHUNK;
    bool read_err = false;
    while (s->bytes < s->buf_size - 1) {
        size_t want = s->buf_size - 1 - s->bytes;
        if (want > max_read) want = max_read;
        int rl = esp_http_client_read(client, s->buf + s->bytes, want);
        if (rl < 0) { read_err = true; break; }
        if (rl == 0) break;
        s->bytes += (size_t)rl;
        if (req->should_abort && req->should_abort(req->user_ctx)) return BODY_ABORTED;
        if (req->progress) {
            req->progress(s->bytes, content_length > 0 ? (size_t)content_length : 0, req->user_ctx);
        }
    }
    if (read_err) return BODY_READ_ERR;
    if (s->bytes >= s->buf_size - 1) {
        // Buffer filled to capacity. That alone doesn't prove truncation: the
        // body may end exactly at capacity (storage.bin is exactly the 4 MB
        // LittleFS partition size). Probe one more byte to tell EOF apart from
        // a genuinely larger body.
        char probe;
        int rl = esp_http_client_read(client, &probe, 1);
        if (rl < 0) return BODY_READ_ERR;
        if (rl > 0) return BODY_BUFFER_FULL;
    }
    return BODY_OK;
}

static body_status_t read_into_file(fetch_sink_t *s, esp_http_client_handle_t client,
                                     int64_t content_length, int64_t max_size,
                                     const http_fetch_request_t *req)
{
    bool read_ok = true;
    while (true) {
        size_t chunk_received = 0;
        while (chunk_received < s->chunk_size) {
            int rl = esp_http_client_read(client, (char *)s->chunk + chunk_received,
                                          s->chunk_size - chunk_received);
            if (rl < 0) { read_ok = false; break; }
            if (rl == 0) break;  // end of data
            chunk_received += (size_t)rl;
        }
        if (!read_ok || chunk_received == 0) break;

        if (req->should_abort && req->should_abort(req->user_ctx)) return BODY_ABORTED;

        if (s->kind == SINK_STREAM) {
            s->stream_err = s->stream->write(s->chunk, chunk_received, s->stream->ctx);
            if (s->stream_err != ESP_OK) {
                return BODY_WRITE_ERR;
            }
        } else {
            size_t written = fwrite(s->chunk, 1, chunk_received, s->f);
            if (written != chunk_received) {
                ESP_LOGE(TAG, "Write error: wrote %zu/%zu bytes", written, chunk_received);
                return BODY_WRITE_ERR;
            }
        }
        s->bytes += chunk_received;
        if (s->sha) {
            mbedtls_sha256_update(s->sha, s->chunk, chunk_received);
        }

        if (max_size > 0 && (int64_t)s->bytes > max_size) return BODY_TOO_LARGE;

        if (req->progress) {
            req->progress(s->bytes, content_length > 0 ? (size_t)content_length : 0, req->user_ctx);
        }

        if (chunk_received < s->chunk_size) break;  // last chunk
    }
    return read_ok ? BODY_OK : BODY_READ_ERR;
}

// ---------------------------------------------------------------------------
// Core: one fetch, with retries + optional manual redirects, into a sink.
// ---------------------------------------------------------------------------

static esp_err_t do_fetch(const http_fetch_request_t *req, fetch_sink_t *sink,
                          http_fetch_result_t *result)
{
    const int     timeout_ms   = req->timeout_ms     ? req->timeout_ms     : HTTP_FETCH_DEFAULT_TIMEOUT_MS;
    const int     rx_buf       = req->rx_buffer_size ? req->rx_buffer_size : HTTP_FETCH_DEFAULT_RX_BUFFER;
    const int     max_attempts = req->max_attempts   ? req->max_attempts   : HTTP_FETCH_DEFAULT_ATTEMPTS;
    const int64_t max_size     = req->max_size;  // 0 => no cap
    const bool    manual_redirect = (req->redirect_mode == HTTP_FETCH_REDIRECT_MANUAL);
    const int     max_redirects   = manual_redirect
                                        ? (req->max_redirects ? req->max_redirects : HTTP_FETCH_DEFAULT_REDIRECTS)
                                        : 0;

    esp_err_t sw = sdio_wait(req);
    if (sw != ESP_OK) return sw;

    // Manual-redirect scratch (working URL + captured Location) is heap-backed
    // and allocated only when needed, so do_fetch keeps a tiny stack footprint.
    // Museum refresh runs on an ~8 KB task stack and these 2 KB of buffers, when
    // placed on the stack, overflowed it during the TLS read. Non-redirect
    // fetches (the common case) allocate nothing here.
    char *work_url = NULL;
    redir_ctx_t *redir = NULL;
    const char *cur_url = req->url;
    if (manual_redirect) {
        work_url = heap_caps_malloc(HTTP_FETCH_URL_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!work_url) work_url = heap_caps_malloc(HTTP_FETCH_URL_MAX, MALLOC_CAP_8BIT);
        redir = heap_caps_malloc(sizeof(redir_ctx_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!redir) redir = heap_caps_malloc(sizeof(redir_ctx_t), MALLOC_CAP_8BIT);
        if (!work_url || !redir) {
            free(work_url);
            free(redir);
            return ESP_ERR_NO_MEM;
        }
        strlcpy(work_url, req->url, HTTP_FETCH_URL_MAX);
        cur_url = work_url;
    }

    esp_err_t fatal = ESP_OK;
    bool      success = false;
    int       last_status = 0;
    int64_t   content_length = -1;
    uint32_t  retry_after = 0;
    int       attempts_used = 0;
    bool      buffer_full = false;
    bool      too_large = false;
    bool      aborted = false;
    const bool post = (req->method == HTTP_FETCH_POST);
    bool      stale_retried = false;  // one request is made again for free at most once
    bool      free_retry = false;     // this pass of the loop is that retry
    bool      last_reused = false;

    keep_start();

    // Hold a TLS-concurrency slot for the duration of the live network work.
    // Acquired here (after the SDIO wait and the redirect-scratch alloc, which
    // do no network and must not hold a slot) and released once below the hop
    // loop. The slot is briefly handed back during inter-attempt backoff sleeps
    // so a retrying transfer doesn't pin a slot while idle. No early returns
    // exist between here and the matching give, so the slot can't leak.
    SemaphoreHandle_t gate = tls_gate();
    if (gate) xSemaphoreTake(gate, portMAX_DELAY);

    for (int hop = 0; hop <= max_redirects && !success && fatal == ESP_OK; hop++) {
        bool got_redirect = false;

        for (int attempt = 0;
             attempt < max_attempts && !success && fatal == ESP_OK && !got_redirect;
             attempt++) {

            if (attempt > 0 && !free_retry) {
                uint32_t delay = backoff_for(req, attempt);
                if (delay) {
                    ESP_LOGW(TAG, "Retrying %.*s in %lums (attempt %d/%d)",
                             url_log_len(cur_url), cur_url, (unsigned long)delay, attempt + 1, max_attempts);
                    // Don't pin a concurrency slot while sleeping on the backoff.
                    if (gate) xSemaphoreGive(gate);
                    vTaskDelay(pdMS_TO_TICKS(delay));
                    if (gate) xSemaphoreTake(gate, portMAX_DELAY);
                }
            }
            if (!sink_reset(sink)) { fatal = ESP_FAIL; break; }
            if (!free_retry) attempts_used++;
            free_retry = false;

            esp_http_client_config_t cfg = {
                .url = cur_url,
                .timeout_ms = timeout_ms,
                .crt_bundle_attach = esp_crt_bundle_attach,
                .buffer_size = rx_buf,
                .buffer_size_tx = req->tx_buffer_size,  // 0 -> IDF default
            };
            if (post) {
                cfg.method = HTTP_METHOD_POST;
            }
            // The same for every client, since a kept one may serve a request of
            // either kind: redirects are never followed by the client itself (they
            // are not anyway, the way it is driven here), and the handler looks at
            // the user data, which is set per request below.
            cfg.disable_auto_redirect = true;
            cfg.event_handler = capture_location_cb;
            if (manual_redirect) {
                redir->location[0] = '\0';
            }

            // The kept connection, if it serves this request; closed if it does not.
            esp_http_client_handle_t client = NULL;
            bool reused = false;
            fetch_keep_key_t key;
            const bool keyed = fetch_keep_key(cur_url, rx_buf, req->tx_buffer_size, &key);
            {
                fetch_keep_key_t kept_key;
                int64_t idle_ms = 0;
                esp_http_client_handle_t kept = kept_take(&kept_key, &idle_ms);
                if (kept != NULL) {
                    if (keyed && fetch_keep_usable(&kept_key, idle_ms, &key, post) &&
                        client_retarget(kept, &key, cur_url, post, timeout_ms)) {
                        client = kept;
                        reused = true;
                    } else {
                        client_drop(kept);
                    }
                }
            }
            if (client == NULL) {
                client = esp_http_client_init(&cfg);
            }
            if (!client) {
                ESP_LOGE(TAG, "Failed to init HTTP client");
                continue;
            }
            esp_http_client_set_user_data(client, manual_redirect ? redir : NULL);
            last_reused = reused;

            apply_headers(client, req);

            size_t open_len = (req->method == HTTP_FETCH_POST) ? req->body_len : 0;
            esp_err_t err = esp_http_client_open(client, open_len);
            if (err != ESP_OK) {
                esp_http_client_cleanup(client);
                if (fetch_keep_free_retry(reused, post, false, stale_retried)) {
                    // The server had closed the kept connection: asked again on a new one.
                    stale_retried = free_retry = true;
                    attempt--;
                    continue;
                }
                ESP_LOGE(TAG, "HTTP open failed: %s", esp_err_to_name(err));
                continue;
            }
            if (req->method == HTTP_FETCH_POST && req->body_len > 0) {
                int w = esp_http_client_write(client, (const char *)req->body, req->body_len);
                if (w != (int)req->body_len) {
                    ESP_LOGE(TAG, "HTTP write %d/%zu failed", w, req->body_len);
                    client_drop(client);
                    continue;
                }
            }

            esp_http_client_fetch_headers(client);
            content_length = esp_http_client_get_content_length(client);
            last_status = esp_http_client_get_status_code(client);
            if (last_status <= 0 && fetch_keep_free_retry(reused, post, false, stale_retried)) {
                // Nothing of an answer came on the kept connection: the server had
                // closed it. Asked again on a new one, and not as an attempt.
                client_drop(client);
                stale_retried = free_retry = true;
                attempt--;
                continue;
            }

            if (last_status == 404) {
                client_drop(client);
                fatal = P3A_ERR_MISSING;
                break;
            }
            if (last_status == 429) {
                char *v = NULL;
                if (esp_http_client_get_header(client, "Retry-After", &v) == ESP_OK && v) {
                    retry_after = parse_retry_after(v);
                }
                if (req->on_rate_limited) req->on_rate_limited(retry_after, req->user_ctx);
                client_drop(client);
                fatal = P3A_ERR_RATE_LIMITED;
                break;
            }
            if (last_status == 401 || last_status == 403) {
                client_drop(client);
                fatal = P3A_ERR_AUTH;
                break;
            }
            if (manual_redirect && last_status >= 300 && last_status < 400) {
                if (redir->location[0] != '\0') {
                    strlcpy(work_url, redir->location, HTTP_FETCH_URL_MAX);
                    got_redirect = true;
                } else {
                    ESP_LOGE(TAG, "Redirect %d with no Location header", last_status);
                    fatal = ESP_FAIL;
                }
                client_drop(client);
                break;  // leave attempt loop; hop loop advances iff got_redirect
            }
            bool status_ok = (last_status == 200) ||
                             (req->accept_2xx && last_status >= 200 && last_status < 300);
            if (!status_ok) {
                ESP_LOGW(TAG, "HTTP status %d for %.*s", last_status, url_log_len(cur_url), cur_url);
                client_drop(client);
                continue;  // retry
            }

            // --- 200 OK (or accepted 2xx) ---
            if (content_length == 0 && req->treat_empty_as_not_found) {
                ESP_LOGW(TAG, "Empty body (200, Content-Length: 0): %.*s", url_log_len(cur_url), cur_url);
                client_drop(client);
                fatal = P3A_ERR_MISSING;
                break;
            }
            if (max_size > 0 && content_length > max_size) {
                ESP_LOGW(TAG, "Response too large: %lld > %lld bytes",
                         (long long)content_length, (long long)max_size);
                client_drop(client);
                too_large = true;
                fatal = ESP_ERR_INVALID_SIZE;
                break;
            }

            body_status_t br = (sink->kind == SINK_BUFFER)
                                   ? read_into_buffer(sink, client, content_length, req)
                                   : read_into_file(sink, client, content_length, max_size, req);

            // Chunked responses carry no Content-Length, so the byte-count
            // truncation check below can't see a premature end-of-stream (the
            // EAGAIN-under-load path surfaces as read==0, indistinguishable
            // from EOF: esp-tls maps an lwIP EAGAIN on a starved socket to a
            // zero-byte read, and esp_http_client takes that as end-of-stream,
            // so a partial chunked body would otherwise be accepted and cached
            // as a corrupt artwork). The parser
            // does know whether the terminating zero-length chunk arrived;
            // capture that before close/cleanup destroy the parser state.
            // Gated on is_chunked: for close-delimited responses (no
            // Content-Length and not chunked) is_complete_data_received()
            // reports false even on success, which would fail every transfer.
            bool chunked_incomplete = esp_http_client_is_chunked_response(client) &&
                                      !esp_http_client_is_complete_data_received(client);

            // Kept for the next request when this one ended well (the checks are
            // those made below) with the whole body read; closed otherwise.
            {
                const bool chunked = esp_http_client_is_chunked_response(client);
                const bool complete = chunked ? !chunked_incomplete
                                              : (content_length > 0 && sink->bytes == (size_t)content_length);
                const bool succeeded = br == BODY_OK && (sink->bytes > 0 || req->allow_empty_body) &&
                                       !(req->min_size > 0 && sink->bytes < req->min_size);
                if (keyed && s_keep_timer != NULL &&
                    fetch_keep_worth(succeeded, complete, esp_http_client_is_persistent_connection(client),
                                     p3a_mem_level() == P3A_MEM_OK)) {
                    esp_http_client_set_user_data(client, NULL);  // the redirect scratch is freed below
                    kept_put(client, &key, keep_now_ms());
                } else {
                    client_drop(client);
                }
            }

            if (br == BODY_ABORTED) {
                ESP_LOGI(TAG, "Transfer aborted by caller: %.*s", url_log_len(cur_url), cur_url);
                aborted = true;
                fatal = ESP_ERR_INVALID_STATE;
                break;
            }
            if (br == BODY_WRITE_ERR) { fatal = ESP_FAIL; break; }
            if (br == BODY_TOO_LARGE) {
                ESP_LOGW(TAG, "Download exceeded %lld bytes, aborting: %.*s",
                         (long long)max_size, url_log_len(cur_url), cur_url);
                too_large = true;
                fatal = ESP_ERR_INVALID_SIZE;
                break;
            }
            if (br == BODY_BUFFER_FULL) {
                ESP_LOGE(TAG, "Response truncated at %zu bytes (buffer full): %.*s",
                         sink->bytes, url_log_len(cur_url), cur_url);
                buffer_full = true;
                fatal = ESP_ERR_INVALID_SIZE;
                break;
            }

            // BODY_OK or BODY_READ_ERR -> truncation check, then final validations.
            bool truncated = (br == BODY_READ_ERR) ||
                             (sink->bytes == 0 && !req->allow_empty_body) ||
                             (content_length > 0 && sink->bytes < (size_t)content_length) ||
                             chunked_incomplete;
            if (truncated) {
                if (chunked_incomplete) {
                    ESP_LOGW(TAG, "Truncated chunked response: got %zu bytes, terminal chunk never arrived: %.*s",
                             sink->bytes, url_log_len(cur_url), cur_url);
                } else {
                    ESP_LOGW(TAG, "Truncated response: got %zu/%lld bytes",
                             sink->bytes, (long long)content_length);
                }
                continue;  // retry
            }
            if (req->min_size > 0 && sink->bytes < req->min_size) {
                ESP_LOGW(TAG, "Response too small: %zu < %zu bytes", sink->bytes, req->min_size);
                fatal = ESP_ERR_INVALID_SIZE;
                break;
            }
            if (req->require_exact_length && content_length > 0 &&
                sink->bytes != (size_t)content_length) {
                ESP_LOGW(TAG, "Length mismatch: got %zu, expected %lld",
                         sink->bytes, (long long)content_length);
                fatal = ESP_ERR_INVALID_SIZE;
                break;
            }
            success = true;
        }  // attempt loop

        if (!got_redirect) break;  // no redirect this hop -> done (success / fatal / exhausted)
    }  // hop loop

    if (gate) xSemaphoreGive(gate);

    free(work_url);
    free(redir);

    if (!success && fatal == ESP_OK && manual_redirect) {
        ESP_LOGE(TAG, "Exhausted %d redirects without success: %.*s", max_redirects, url_log_len(req->url), req->url);
    }

    if (result) {
        result->http_status     = last_status;
        result->bytes           = sink->bytes;
        result->content_length  = content_length;
        result->attempts        = attempts_used;
        result->buffer_full     = buffer_full;
        result->too_large       = too_large;
        result->aborted         = aborted;
        result->reused          = last_reused;
        result->retry_after_sec = retry_after;
    }

    if (fatal != ESP_OK) return fatal;
    if (!success) return ESP_FAIL;
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------

esp_err_t http_fetch_to_buffer(const http_fetch_request_t *req,
                               char *buf, size_t buf_size,
                               size_t *out_len,
                               http_fetch_result_t *result)
{
    if (out_len) *out_len = 0;
    if (result) memset(result, 0, sizeof(*result));
    if (!req || !req->url || !buf || buf_size == 0) return ESP_ERR_INVALID_ARG;

    fetch_sink_t sink = {
        .kind = SINK_BUFFER,
        .buf = buf,
        .buf_size = buf_size,
    };
    esp_err_t err = do_fetch(req, &sink, result);

    // Always NUL-terminate whatever was received (mirrors the old giphy_api path).
    buf[sink.bytes] = '\0';
    if (out_len) *out_len = sink.bytes;
    return err;
}

esp_err_t http_fetch_to_file(const http_fetch_request_t *req,
                             const char *out_path,
                             http_fetch_result_t *result)
{
    if (result) memset(result, 0, sizeof(*result));
    if (!req || !req->url || !out_path || out_path[0] == '\0') return ESP_ERR_INVALID_ARG;
    // No download onto a card that has failed or that a computer has.
    if (sd_health_is_failed() || p3a_storage_is_handed_over()) return P3A_ERR_SD_FAILED;

    const size_t chunk_size = req->chunk_size ? req->chunk_size : HTTP_FETCH_DEFAULT_CHUNK;

    // Cache-line aligned so the SD host can DMA straight from this PSRAM buffer.
    // An unaligned PSRAM buffer makes sdmmc_write_sectors bounce 512 bytes at a
    // time (one SD command per sector: 64 commands per 32 KB chunk), which in
    // the jitter work stream cost 72 ms median / 345 ms p99 per chunk and
    // stalled playback (the H3b bounce path, docs/jitter/REPORT.md). Size is
    // rounded up to the same boundary; fwrite still uses chunk_size.
    const size_t chunk_alloc = (chunk_size + HTTP_FETCH_SD_DMA_ALIGN - 1) & ~(size_t)(HTTP_FETCH_SD_DMA_ALIGN - 1);
    uint8_t *chunk = heap_caps_aligned_alloc(HTTP_FETCH_SD_DMA_ALIGN, chunk_alloc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!chunk) chunk = heap_caps_aligned_alloc(HTTP_FETCH_SD_DMA_ALIGN, chunk_alloc, MALLOC_CAP_8BIT);
    if (!chunk) {
        ESP_LOGE(TAG, "Failed to allocate %zu-byte chunk buffer", chunk_size);
        return ESP_ERR_NO_MEM;
    }

    // leave_temp: write straight to out_path (caller finalizes). Otherwise write
    // to "{out_path}.tmp" and atomically rename on success.
    char temp_path[512];
    const char *write_path;
    if (req->leave_temp) {
        write_path = out_path;
    } else {
        int n = snprintf(temp_path, sizeof(temp_path), "%s.tmp", out_path);
        if (n < 0 || n >= (int)sizeof(temp_path)) {
            ESP_LOGE(TAG, "Path too long: %s", out_path);
            free(chunk);
            return ESP_FAIL;
        }
        write_path = temp_path;
    }

    FILE *f = fopen(write_path, "wb");
    if (!f && (errno == ENOENT || errno == EACCES)) {
        // The directory may be one the card overwrote (sd_repair): heal it
        // and try the open once more.
        if (sd_repair_heal_for_write(out_path) == ESP_OK) {
            ESP_LOGW(TAG, "Directory repaired, retrying open: %s", write_path);
            f = fopen(write_path, "wb");
        }
    }
    if (!f) {
        int open_errno = errno;
        ESP_LOGE(TAG, "Failed to open %s (errno=%d)", write_path, open_errno);
        sd_health_report_write_failure(write_path, open_errno);
        free(chunk);
        return ESP_FAIL;
    }

    mbedtls_sha256_context sha;
    const bool hashing = req->hash_file && result != NULL;
    if (hashing) {
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts(&sha, 0);
    }
    fetch_sink_t sink = {
        .kind = SINK_FILE,
        .f = f,
        .chunk = chunk,
        .chunk_size = chunk_size,
        .sha = hashing ? &sha : NULL,
    };
    esp_err_t err = do_fetch(req, &sink, result);
    if (hashing) {
        if (err == ESP_OK) {
            mbedtls_sha256_finish(&sha, result->sha256);
            result->has_sha256 = true;
        }
        mbedtls_sha256_free(&sha);
    }

    fflush(f);
    fsync(fileno(f));
    fclose(f);
    free(chunk);

    if (err != ESP_OK) {
        unlink(write_path);
        return err;
    }
    if (req->leave_temp) {
        return ESP_OK;  // file is at out_path; caller takes it from here
    }

    return fs_atomic_rename(temp_path, out_path, NULL);
}

esp_err_t http_fetch_to_stream(const http_fetch_request_t *req,
                               const http_fetch_stream_t *stream,
                               http_fetch_result_t *result)
{
    if (result) memset(result, 0, sizeof(*result));
    if (!req || !req->url || !stream || !stream->write) return ESP_ERR_INVALID_ARG;

    const size_t chunk_size = req->chunk_size ? req->chunk_size : HTTP_FETCH_DEFAULT_CHUNK;
    uint8_t *chunk = heap_caps_malloc(chunk_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!chunk) chunk = heap_caps_malloc(chunk_size, MALLOC_CAP_8BIT);
    if (!chunk) {
        ESP_LOGE(TAG, "Failed to allocate %zu-byte chunk buffer", chunk_size);
        return ESP_ERR_NO_MEM;
    }

    mbedtls_sha256_context sha;
    const bool hashing = req->hash_file && result != NULL;
    if (hashing) {
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts(&sha, 0);
    }
    fetch_sink_t sink = {
        .kind = SINK_STREAM,
        .chunk = chunk,
        .chunk_size = chunk_size,
        .sha = hashing ? &sha : NULL,
        .stream = stream,
    };
    esp_err_t err = do_fetch(req, &sink, result);
    if (hashing) {
        if (err == ESP_OK) {
            mbedtls_sha256_finish(&sha, result->sha256);
            result->has_sha256 = true;
        }
        mbedtls_sha256_free(&sha);
    }
    free(chunk);
    // What the consumer refused with says more than "the transfer failed".
    return (err != ESP_OK && sink.stream_err != ESP_OK) ? sink.stream_err : err;
}
