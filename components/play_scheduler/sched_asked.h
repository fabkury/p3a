// SPDX-License-Identifier: Apache-2.0
// Whose artwork each of the scheduler's last requests to the player is:
// the request's token and its record's source. Pure: host-tested
// (tests/host/player/test_sched_asked.c). Private to the component.
//
// It exists for the display's task, which draws a source's mark under its
// artwork from the artwork's very first frame: that frame is drawn before
// the player has reported anything, so the answer must be there before the
// request is made, and reading it must wait for nothing.
//
// One writer at a time (the scheduler, under its lock); any number of
// readers, on any task, without a lock.
//
// Eight requests are remembered. Between a request and its artwork's first
// frame at most three newer ones can be alive in the player (one loaded and
// waiting, one being loaded, one not yet started), so the token that reaches
// the panel is always among them. The one already on the panel may be far
// older (many requests can fail under it), so the writer names it and its
// entry is passed over.
#pragma once

#include <stdatomic.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SCHED_ASKED_SLOTS 8

typedef struct {
    _Atomic uint64_t slots[SCHED_ASKED_SLOTS];  // token << 8 | source; 0 for none
    uint32_t next;                              // the writer's
} sched_asked_t;

// Remembers that the request `token` (not 0) is for an artwork of `source`.
// `keep` is the token on the panel now (0 for none): its entry stays.
void sched_asked_note(sched_asked_t *asked, uint32_t token, uint8_t source, uint32_t keep);

// The source of the request `token`, or -1 when it is not remembered.
int sched_asked_source(sched_asked_t *asked, uint32_t token);

#ifdef __cplusplus
}
#endif
