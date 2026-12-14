// SPDX-License-Identifier: Apache-2.0
// Whether a connection is kept and reused. See fetch_keep.h. Pure.

#include "fetch_keep.h"

#include <stddef.h>
#include <string.h>

static bool starts_with_nocase(const char *text, const char *prefix)
{
    for (; *prefix != '\0'; text++, prefix++) {
        char c = *text;
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != *prefix) {
            return false;
        }
    }
    return true;
}

bool fetch_keep_key(const char *url, int rx_size, int tx_size, fetch_keep_key_t *out)
{
    if (url == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char *at;
    if (starts_with_nocase(url, "https://")) {
        out->tls = true;
        out->port = 443;
        at = url + 8;
    } else if (starts_with_nocase(url, "http://")) {
        out->port = 80;
        at = url + 7;
    } else {
        return false;
    }
    const size_t authority = strcspn(at, "/?#");
    // A name and password before the host are not part of it.
    for (size_t i = 0; i < authority; i++) {
        if (at[i] == '@') {
            return false;  // not used by p3a; such a request keeps to itself
        }
    }
    size_t host_len = authority;
    const char *port = NULL;
    if (authority > 0 && at[0] == '[') {
        // An IPv6 address in brackets; a port may follow the bracket.
        const char *close = memchr(at, ']', authority);
        if (close == NULL) {
            return false;
        }
        host_len = (size_t)(close - at) + 1;
        if (host_len < authority) {
            if (at[host_len] != ':') {
                return false;
            }
            port = at + host_len + 1;
        }
    } else {
        const char *colon = memchr(at, ':', authority);
        if (colon != NULL) {
            host_len = (size_t)(colon - at);
            port = colon + 1;
        }
    }
    if (host_len == 0 || host_len >= sizeof(out->host)) {
        return false;
    }
    if (port != NULL) {
        const char *end = at + authority;
        uint32_t value = 0;
        if (port == end) {
            return false;
        }
        for (const char *p = port; p < end; p++) {
            if (*p < '0' || *p > '9') {
                return false;
            }
            value = value * 10 + (uint32_t)(*p - '0');
            if (value > 65535) {
                return false;
            }
        }
        if (value == 0) {
            return false;
        }
        out->port = (uint16_t)value;
    }
    for (size_t i = 0; i < host_len; i++) {
        char c = at[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        out->host[i] = c;
    }
    out->rx_size = rx_size;
    out->tx_size = tx_size;
    return true;
}

bool fetch_keep_same(const fetch_keep_key_t *a, const fetch_keep_key_t *b)
{
    return a->tls == b->tls && a->port == b->port && a->rx_size == b->rx_size && a->tx_size == b->tx_size &&
           strcmp(a->host, b->host) == 0;
}

bool fetch_keep_usable(const fetch_keep_key_t *kept, int64_t idle_ms, const fetch_keep_key_t *wanted, bool post)
{
    if (idle_ms < 0 || !fetch_keep_same(kept, wanted)) {
        return false;
    }
    return idle_ms < (post ? FETCH_KEEP_IDLE_POST_MS : FETCH_KEEP_IDLE_MS);
}

bool fetch_keep_free_retry(bool reused, bool post, bool answer_began, bool retried_already)
{
    return reused && !post && !answer_began && !retried_already;
}

bool fetch_keep_worth(bool succeeded, bool body_complete, bool server_keeps, bool memory_ok)
{
    return succeeded && body_complete && server_keeps && memory_ok;
}
