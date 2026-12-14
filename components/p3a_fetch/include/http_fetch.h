// SPDX-License-Identifier: Apache-2.0
// Copyright 2025-2026 p3a Contributors

/**
 * @file http_fetch.h
 * @brief Shared HTTP fetch/download helper.
 *
 * Every HTTPS request the firmware makes goes through here, with two
 * exceptions by design: the firmware image download (esp_https_ota) and the
 * persistent Makapix MQTT link (esp-mqtt). Adding a fetcher means calling
 * one of the two entry points below, not hand-rolling esp_http_client.
 *
 * In 2.0 this is the component p3a_fetch, in the library layer: below the
 * sources, which list their channels through it, and below the content
 * task, which downloads through it. It does not ask whether the network is
 * up (the network is above it): callers start work on P3A_EVENT_NET_UP and
 * a request made without a network simply fails.
 *
 * What the one core owns: client config + cert bundle, optional POST body,
 * status classification, a unified retry / truncated-read / Retry-After
 * policy (modeled on the original Giphy path), optional manual 3xx-redirect
 * following, an optional SDIO-bus poll-wait, and (for the file variant) an
 * atomic temp-file-then-rename write.
 *
 * Because every fetcher funnels through here, this is also where the
 * process-wide TLS concurrency gate lives: at most
 * CONFIG_HTTP_FETCH_MAX_CONCURRENT_TLS transfers hold a live TLS session at
 * once, so overlapping HTTPS streams can't starve each other on the single
 * Wi-Fi link. Under contention a socket read stalls, lwIP returns EAGAIN,
 * esp_http_client reports end-of-stream, and large downloads could lose every
 * retry as a truncated read; capping concurrency removes that structurally.
 *
 * One connection is kept open after a request that ended well, for the next
 * request to the same host (fetch_keep.h has the rules, D115): a new TLS
 * session costs this device up to 1.6 s. Callers see nothing of it but
 * result->reused.
 *
 * Two sinks, one core:
 *   - http_fetch_to_buffer() — body into a caller-owned buffer (JSON/text APIs)
 *   - http_fetch_to_file()   — body into a file on the SD card (binary artwork)
 *
 * Domain-specific behavior stays in the caller and is injected via callbacks:
 *   - on_rate_limited: caller records the 429 cooldown (e.g. per-museum table)
 *   - should_abort:    caller decides whether to cancel mid-transfer
 *   - progress:        caller reports/render download progress
 * This keeps http_fetch free of any dependency on the fetchers (no cycle).
 *
 * Lifetime: @p req and everything it points to (url, headers, body,
 * user_agent) must remain valid for the duration of the call.
 */

#ifndef HTTP_FETCH_H
#define HTTP_FETCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HTTP_FETCH_GET = 0,
    HTTP_FETCH_POST,
} http_fetch_method_t;

typedef enum {
    HTTP_FETCH_REDIRECT_AUTO = 0,    ///< esp_http_client follows redirects itself
    HTTP_FETCH_REDIRECT_MANUAL,      ///< follow 3xx manually, capturing Location (resets sink per hop)
} http_fetch_redirect_mode_t;

typedef struct {
    const char *name;
    const char *value;
} http_fetch_header_t;

/** Optional per-call outcome detail. May be NULL. */
typedef struct {
    int      http_status;       ///< last HTTP status seen
    size_t   bytes;             ///< bytes delivered to the sink
    int64_t  content_length;    ///< server Content-Length, or -1 if unknown
    int      attempts;          ///< HTTP attempts consumed (across retries+hops)
    bool     buffer_full;       ///< fetch_to_buffer hit buf_size-1 (response too big)
    bool     too_large;         ///< the body is over req->max_size, by its Content-Length or as it came
    bool     aborted;           ///< should_abort fired
    bool     reused;            ///< the last attempt went out on a connection kept from an earlier request
    uint32_t retry_after_sec;   ///< parsed Retry-After on 429 (0 if absent/non-numeric)
    bool     has_sha256;        ///< sha256 below is the delivered body's (hash_file, file or stream sink, success)
    uint8_t  sha256[32];
} http_fetch_result_t;

/** Return true to abort the transfer. Checked once per chunk. */
typedef bool (*http_fetch_should_abort_cb)(void *ctx);

/** Called after each received/written chunk, for both the buffer and file
 *  sinks (caller does its own throttling). content_length is 0 if unknown. */
typedef void (*http_fetch_progress_cb)(size_t total, size_t content_length, void *ctx);

/** Called once on HTTP 429 before returning P3A_ERR_RATE_LIMITED. */
typedef void (*http_fetch_rate_limited_cb)(uint32_t retry_after_sec, void *ctx);

/**
 * Request descriptor. Zero-initialize and set what you need; zeroed fields take
 * sane defaults (GET, 15 s timeout, 4096 rx buffer, 3 attempts, {0,1000,3000}ms
 * backoff, 32 KiB chunks, auto-redirect, no size cap, no SDIO wait).
 */
typedef struct {
    // --- target ---
    const char               *url;             ///< required
    http_fetch_method_t       method;          ///< default GET
    const void               *body;            ///< POST body (streamed via open(len)+write)
    size_t                    body_len;         ///< POST body length

    // --- request shaping ---
    const http_fetch_header_t *headers;        ///< extra request headers
    size_t                    header_count;
    int                       timeout_ms;      ///< 0 -> 15000
    int                       rx_buffer_size;  ///< esp_http_client buffer_size; 0 -> 4096
    int                       tx_buffer_size;  ///< esp_http_client buffer_size_tx; 0 -> IDF default
    const char               *user_agent;      ///< convenience; added as "User-Agent" if non-NULL
    bool                      accept_2xx;      ///< any 2xx counts as success (default: 200 only);
                                               ///< caller inspects result->http_status for the exact code

    // --- redirects ---
    http_fetch_redirect_mode_t redirect_mode;  ///< default AUTO
    int                        max_redirects;  ///< MANUAL only; 0 -> 5

    // --- standardized retry policy ---
    int                        max_attempts;   ///< 0 -> 3
    const uint32_t            *backoff_ms;      ///< NULL -> {0,1000,3000}; else length == max_attempts

    // --- SDIO coordination (poll sdio_bus_is_locked; never acquires) ---
    bool                       wait_on_sdio;
    int                        sdio_wait_max_s; ///< 0 -> 120
    const char                *sdio_requester;  ///< log tag

    // --- size / truncation policy ---
    int64_t                    max_size;             ///< hard cap; 0 -> no cap
    size_t                     min_size;             ///< reject success if bytes < min_size (0 -> none)
    bool                       require_exact_length; ///< reject success if bytes != Content-Length
    bool                       treat_empty_as_not_found; ///< 200 + Content-Length 0 -> P3A_ERR_MISSING
    bool                       allow_empty_body;     ///< a 0-byte body is success (default: treated
                                                     ///< as a truncated read and retried)

    // --- file sink only ---
    size_t                     chunk_size;      ///< 0 -> 32768
    bool                       leave_temp;      ///< write to out_path directly, fsync+close, NO rename
    bool                       hash_file;       ///< file and stream sinks: compute the body's SHA-256 as it is written (needs a result);
                                               ///< p3a_blob_adopt_hashed() then takes the file without reading it again

    // --- callbacks (all receive user_ctx) ---
    http_fetch_should_abort_cb should_abort;
    http_fetch_progress_cb     progress;
    http_fetch_rate_limited_cb on_rate_limited;
    void                      *user_ctx;
} http_fetch_request_t;

/**
 * @brief Fetch an HTTP response body into a caller-owned buffer.
 *
 * The buffer is always NUL-terminated; at most buf_size-1 payload bytes are
 * stored. If the body would exceed buf_size-1, returns ESP_ERR_INVALID_SIZE
 * with result->buffer_full = true and NO retry.
 *
 * @param req       request descriptor (must outlive the call)
 * @param buf       caller-owned destination buffer
 * @param buf_size  size of @p buf in bytes (must be > 0)
 * @param out_len   optional; receives payload byte count (excludes NUL)
 * @param result    optional; receives outcome detail
 * @return ESP_OK, or P3A_ERR_MISSING (404) / P3A_ERR_RATE_LIMITED (429) /
 *         P3A_ERR_AUTH (401/403) / ESP_ERR_INVALID_SIZE /
 *         ESP_ERR_INVALID_STATE (aborted) / ESP_ERR_TIMEOUT (sdio) /
 *         ESP_ERR_INVALID_ARG / ESP_FAIL. The file variant also answers
 *         P3A_ERR_SD_FAILED without trying when the card has failed or is
 *         shared with a computer.
 */
esp_err_t http_fetch_to_buffer(const http_fetch_request_t *req,
                               char *buf, size_t buf_size,
                               size_t *out_len,
                               http_fetch_result_t *result);

/**
 * @brief Download an HTTP response body to a file on the SD card.
 *
 * Writes to "{out_path}.tmp", fsyncs, then atomically renames to out_path on
 * success (unlinks the temp on failure). With req->leave_temp = true, writes
 * directly to out_path with no rename — the caller owns finalization (used by
 * show_url, which sniffs the file then renames to a unique name itself).
 *
 * The caller owns parent-directory creation and the final path/name.
 *
 * @param req       request descriptor (must outlive the call)
 * @param out_path  destination path (or, with leave_temp, the path to write)
 * @param result    optional; receives outcome detail
 * @return ESP_OK or one of the error codes listed for http_fetch_to_buffer
 *         (plus ESP_ERR_NO_MEM if the chunk buffer can't be allocated).
 */
esp_err_t http_fetch_to_file(const http_fetch_request_t *req,
                             const char *out_path,
                             http_fetch_result_t *result);

/**
 * Where a streamed body goes. `restart` (may be NULL) is called before every
 * attempt and every redirect hop, the first included: the body starts over.
 * `write` gets the body in order, in pieces of at most req->chunk_size bytes.
 * An error from either ends the transfer at once, without another attempt,
 * and is what http_fetch_to_stream() returns.
 */
typedef struct {
    esp_err_t (*restart)(void *ctx);
    esp_err_t (*write)(const uint8_t *data, size_t len, void *ctx);
    void *ctx;
} http_fetch_stream_t;

/**
 * @brief Hand an HTTP response body to a function as it arrives.
 *
 * For a body that goes neither into memory nor onto the card: the firmware
 * update writes it to flash. Everything else (retries, redirects, the size
 * rules, the error codes, hash_file) is as for http_fetch_to_file().
 */
esp_err_t http_fetch_to_stream(const http_fetch_request_t *req,
                               const http_fetch_stream_t *stream,
                               http_fetch_result_t *result);

#ifdef __cplusplus
}
#endif

#endif // HTTP_FETCH_H
