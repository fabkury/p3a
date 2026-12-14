// SPDX-License-Identifier: Apache-2.0
// Whether a connection is kept between two requests, and whether the next
// request may use it. Pure: no IDF includes, the caller passes the time;
// host-tested (tests/host/library/test_fetch_keep.c). Private to p3a_fetch.
//
// Why: a new TLS session costs this device from 0.4 s to 1.6 s of work
// before the first byte, by the host's certificate chain (measured on
// 2026-12-14; docs/2.0-architecture-review/ideas.md, idea 7). A channel's
// listing is twenty requests to one host, back to back, and a channel's
// artworks come one after another from one host too.
//
// The rules (D115):
//
//   - One connection is kept, to whichever host was asked last. A request
//     to another host, or one that wants other buffer sizes, closes it.
//   - It is kept only after a request that ended well: the whole body
//     read, and the server did not say it closes the connection. Never
//     while memory is short.
//   - A GET may use it for 20 seconds after it was last used. A server may
//     have closed it meanwhile, which shows only when the request is made:
//     a GET that fails on a kept connection before any of the answer came
//     is made once more on a new connection, and that is not one of the
//     request's attempts.
//   - A POST is not repeated for free: the server may have acted on it.
//     So a POST uses a kept connection only within 5 seconds, when a
//     server has had no reason to close it (the pages of a listing come
//     back to back), and a failure counts as an attempt as it always did.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FETCH_KEEP_IDLE_MS      20000
#define FETCH_KEEP_IDLE_POST_MS 5000
#define FETCH_KEEP_HOST_MAX     96

// What must be the same for a connection to serve a request.
typedef struct {
    char host[FETCH_KEEP_HOST_MAX];  // lower case
    uint16_t port;
    bool tls;
    int rx_size, tx_size;  // the client's buffers, fixed when it is made
} fetch_keep_key_t;

// Reads the key out of a URL. False for anything but http and https, a
// host that is missing or too long, or a port that is not one: such a
// request is made on its own connection, as before.
bool fetch_keep_key(const char *url, int rx_size, int tx_size, fetch_keep_key_t *out);

bool fetch_keep_same(const fetch_keep_key_t *a, const fetch_keep_key_t *b);

// Whether a request may go out on the kept connection, last used
// `idle_ms` ago.
bool fetch_keep_usable(const fetch_keep_key_t *kept, int64_t idle_ms, const fetch_keep_key_t *wanted, bool post);

// The request failed. Whether it is made once more on a new connection
// without spending an attempt. `answer_began`: a status line had arrived.
bool fetch_keep_free_retry(bool reused, bool post, bool answer_began, bool retried_already);

// Whether the connection is kept after a request.
bool fetch_keep_worth(bool succeeded, bool body_complete, bool server_keeps, bool memory_ok);

#ifdef __cplusplus
}
#endif
