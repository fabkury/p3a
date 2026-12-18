// SPDX-License-Identifier: Apache-2.0
#include "p3a_utf8.h"

#include <stddef.h>
#include <stdint.h>

bool p3a_utf8_valid(const char *text)
{
    if (text == NULL) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)text;
    while (*p != 0) {
        const uint8_t c = *p;
        if (c < 0x80) {
            p++;
            continue;
        }
        // The lead byte says how many continuation bytes follow, and the
        // first of them has a narrower range where an overlong form, a
        // surrogate or a code point above U+10FFFF would otherwise slip in
        // (RFC 3629, section 4).
        int more;
        uint8_t lo = 0x80, hi = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) {
            more = 1;
        } else if (c == 0xE0) {
            more = 2, lo = 0xA0;
        } else if (c == 0xED) {
            more = 2, hi = 0x9F;
        } else if (c >= 0xE1 && c <= 0xEF) {
            more = 2;
        } else if (c == 0xF0) {
            more = 3, lo = 0x90;
        } else if (c == 0xF4) {
            more = 3, hi = 0x8F;
        } else if (c >= 0xF1 && c <= 0xF3) {
            more = 3;
        } else {
            return false;  // a continuation byte where a character starts, 0xC0, 0xC1, or 0xF5 and above
        }
        p++;
        for (int i = 0; i < more; i++, p++) {
            if (*p < lo || *p > hi) {
                return false;  // includes the terminator: a sequence cut short
            }
            lo = 0x80, hi = 0xBF;
        }
    }
    return true;
}
