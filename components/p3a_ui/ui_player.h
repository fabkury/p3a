// SPDX-License-Identifier: Apache-2.0
// What the screen should say about playback, worked out from the player's
// state. Pure: host-tested (tests/host/ui/test_ui_player.c). Private to the
// UI.
//
// Nobody tells the UI "now show Loading". The scheduler says what is true
// (these channels are being listed, nothing is playable, that request
// failed) and the notices follow. In 1.x four writers called
// set_channel_message() and an arbitration rule decided which call won.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "p3a_ui_hooks.h"

#ifdef __cplusplus
extern "C" {
#endif

// The player's state, reduced to what the notices depend on.
typedef struct {
    bool playing;         // an artwork is on the panel
    bool loading;         // a request is with the player
    uint32_t channels;    // in the active playset
    uint32_t listing;     // of them, not yet listed
    uint32_t offline;     // of them, not yet listed and waiting for the network to be
    uint32_t wanted;      // artworks listed that are still to be downloaded
    bool online;          // the network is up
    bool need_key;        // a channel's source has no key, or its key was refused
    bool rate_limited;    // a channel's source asked to wait
    const char *key_refused_by;  // the name of a source that refused its key ("giphy"); NULL for none
    const char *no_key_for;      // of a source that has no key
    const char *wait_asked_by;   // of a source that asked to wait
    uint32_t failed;      // of them, could not be listed
    uint32_t no_source;   // of them, from a source this firmware lacks
    uint32_t playable;    // artworks that could be chosen now
    bool card_failed;     // a channel could not be listed because of the card
    bool asked;           // a person asked for something and is waiting for it
    int problem;          // why the last thing a person asked for was not shown; 0 for none
    uint32_t problems;    // how many such since boot
} ui_player_facts_t;

typedef enum {
    UI_PLAYER_NONE = 0,   // no notice: something plays, or will in a moment
    UI_PLAYER_LOADING,
    UI_PLAYER_NOTHING,
} ui_player_standing_t;

// Which standing notice the facts call for, and its words.
ui_player_standing_t ui_player_standing(const ui_player_facts_t *facts, p3a_ui_content_t *out);

// A source's trouble, said over an artwork that is playing (when nothing
// plays, the standing notice says it). A refused key stays up until it is
// put right: nothing else tells a person why a channel never shows. The
// others are said once and go.
typedef enum {
    UI_SOURCE_FINE = 0,
    UI_SOURCE_KEY_REFUSED,  // stays
    UI_SOURCE_NO_KEY,       // UI_SOURCE_PROBLEM_TTL_MS, UI_SOURCE_PROBLEM_PER_BOOT
    UI_SOURCE_WAIT,         // the same
} ui_source_problem_t;

ui_source_problem_t ui_player_source_problem(const ui_player_facts_t *facts, p3a_ui_content_t *out);

#define UI_SOURCE_PROBLEM_TTL_MS   20000
#define UI_SOURCE_PROBLEM_PER_BOOT 2

// The words for a request that could not be shown.
void ui_player_problem(int problem, p3a_ui_content_t *out);

// The processing indicator: a small mark in the corner that says "I heard
// you" while what a person asked for is loading, and turns red for a moment
// when it could not be shown. (The words of a failure are the banner's.)
typedef enum {
    UI_INDICATOR_OFF = 0,
    UI_INDICATOR_BUSY,
    UI_INDICATOR_FAILED,
} ui_indicator_show_t;

typedef struct {
    bool busy;
    int64_t failed_until_ms;
    uint32_t problems_seen;
    bool primed;  // the first facts only set the baseline: a failure from before is not flashed
} ui_indicator_t;

// The player's state changed.
void ui_indicator_update(ui_indicator_t *indicator, const ui_player_facts_t *facts, int64_t now_ms);

// What to draw now.
ui_indicator_show_t ui_indicator_now(const ui_indicator_t *indicator, int64_t now_ms);

// What to draw on one frame. `show` is what the player's state last said,
// and it lags: word that what was asked for is on the panel comes after
// that artwork's first frame is drawn. So the frame is asked too: `on_panel`
// is the request whose artwork this frame shows and `awaited` the request
// the person is waiting to see (0 for none, either). Once that artwork is
// on the frame the wait is over, whatever `show` still says. The red mark
// is not held back: it speaks of a request that never reached the panel.
ui_indicator_show_t ui_indicator_on_frame(ui_indicator_show_t show, uint32_t on_panel, uint32_t awaited);

#define UI_INDICATOR_FAILED_MS     3000
#define UI_PLAYER_PROBLEM_TTL_MS   8000
#define UI_PLAYER_LOADING_AFTER_MS 1500  // how long the panel may be dark before "getting ready" is said

#ifdef __cplusplus
}
#endif
