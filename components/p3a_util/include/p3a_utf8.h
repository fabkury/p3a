// SPDX-License-Identifier: Apache-2.0
// Whether text is well-formed UTF-8. Text that a person names things with
// (a playset, a channel, a pin list) arrives from browsers, scripts and
// servers, and is kept as the bytes it came as. A client that sent its own
// code page (Windows PowerShell 5.1 does, D125) would leave bytes that no
// later reader can decode; such text is refused where it enters instead.
//
// Host-testable: no IDF includes.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// True for a NUL-terminated string of well-formed UTF-8 (RFC 3629): no
// stray continuation bytes, no truncated sequences, no overlong forms, no
// surrogates (U+D800 to U+DFFF), nothing above U+10FFFF. The empty string
// and plain ASCII are well-formed; NULL is not.
bool p3a_utf8_valid(const char *text);

#ifdef __cplusplus
}
#endif
