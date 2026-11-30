// SPDX-License-Identifier: Apache-2.0
// The notices about playback, from the player's state.
#include <string.h>

#include "p3a_err.h"
#include "ui_player.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static p3a_ui_content_t c;

static void test_while_something_plays_there_is_no_standing_notice(void)
{
    ui_player_facts_t f = {.playing = true, .channels = 2, .listing = 1, .playable = 0};
    TEST_ASSERT_EQUAL(UI_PLAYER_NONE, ui_player_standing(&f, &c));
    f.loading = true;
    TEST_ASSERT_EQUAL(UI_PLAYER_NONE, ui_player_standing(&f, &c));
}

static void test_loading_until_every_channel_is_listed_and_the_first_artwork_is_up(void)
{
    ui_player_facts_t f = {.channels = 3, .listing = 3};
    TEST_ASSERT_EQUAL(UI_PLAYER_LOADING, ui_player_standing(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Getting ready", c.title);
    TEST_ASSERT_EQUAL(-1, c.progress);
    // Listed, one found, and it is being loaded.
    f = (ui_player_facts_t){.channels = 3, .listing = 0, .playable = 4, .loading = true};
    TEST_ASSERT_EQUAL(UI_PLAYER_LOADING, ui_player_standing(&f, &c));
    // Between a failed turn and the next attempt: no notice flashes up.
    f.loading = false;
    TEST_ASSERT_EQUAL(UI_PLAYER_NONE, ui_player_standing(&f, &c));
}

static void test_nothing_to_play_says_why(void)
{
    ui_player_facts_t f = {.channels = 1};
    TEST_ASSERT_EQUAL(UI_PLAYER_NOTHING, ui_player_standing(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Nothing to play", c.title);
    TEST_ASSERT_NOT_NULL(strstr(c.text, "Add artworks"));

    f = (ui_player_facts_t){.channels = 2, .no_source = 2};
    ui_player_standing(&f, &c);
    TEST_ASSERT_NOT_NULL(strstr(c.text, "not part of this firmware"));

    f = (ui_player_facts_t){.channels = 3, .no_source = 1, .failed = 2};
    ui_player_standing(&f, &c);
    TEST_ASSERT_EQUAL_STRING("2 of 3 channels could not be loaded", c.text);

    f.card_failed = true;
    ui_player_standing(&f, &c);
    TEST_ASSERT_NOT_NULL(strstr(c.text, "SD card"));
}

static void test_a_remote_channel_says_what_it_is_waiting_for(void)
{
    // Listed, nothing on the card yet, the network is there: it is coming.
    ui_player_facts_t f = {.channels = 1, .wanted = 12, .online = true};
    TEST_ASSERT_EQUAL(UI_PLAYER_LOADING, ui_player_standing(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Downloading artworks", c.text);
    // The same without a network, and a channel that could not even be listed for want of one.
    f.online = false;
    TEST_ASSERT_EQUAL(UI_PLAYER_NOTHING, ui_player_standing(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Waiting for the network", c.text);
    f = (ui_player_facts_t){.channels = 1, .offline = 1};
    TEST_ASSERT_EQUAL(UI_PLAYER_NOTHING, ui_player_standing(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Nothing to play yet", c.title);
    TEST_ASSERT_EQUAL_STRING("Waiting for the network", c.text);
    // A source without its key, and one that asked to wait.
    f = (ui_player_facts_t){.channels = 1, .failed = 1, .need_key = true, .online = true};
    TEST_ASSERT_EQUAL(UI_PLAYER_NOTHING, ui_player_standing(&f, &c));
    TEST_ASSERT_NOT_NULL(strstr(c.text, "needs its key"));
    f = (ui_player_facts_t){.channels = 1, .failed = 1, .rate_limited = true, .online = true};
    TEST_ASSERT_EQUAL(UI_PLAYER_NOTHING, ui_player_standing(&f, &c));
    TEST_ASSERT_NOT_NULL(strstr(c.text, "asked to wait"));
    // A failed card outranks them all: nothing can be downloaded onto it.
    f = (ui_player_facts_t){.channels = 1, .wanted = 3, .online = true, .card_failed = true};
    TEST_ASSERT_EQUAL(UI_PLAYER_NOTHING, ui_player_standing(&f, &c));
    TEST_ASSERT_NOT_NULL(strstr(c.text, "SD card"));
    // And anything playable outranks every one of these words.
    f = (ui_player_facts_t){.channels = 2, .offline = 1, .playable = 1};
    TEST_ASSERT_EQUAL(UI_PLAYER_NONE, ui_player_standing(&f, &c));
}

static void test_a_sources_trouble_is_said_over_the_artwork_by_name(void)
{
    ui_player_facts_t f = {.playing = true, .channels = 2, .playable = 5};
    TEST_ASSERT_EQUAL(UI_SOURCE_FINE, ui_player_source_problem(&f, &c));
    f.wait_asked_by = "klipy";
    TEST_ASSERT_EQUAL(UI_SOURCE_WAIT, ui_player_source_problem(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Klipy", c.title);
    TEST_ASSERT_EQUAL_STRING("Klipy asked to wait. Trying again later", c.text);
    f.no_key_for = "giphy";
    TEST_ASSERT_EQUAL(UI_SOURCE_NO_KEY, ui_player_source_problem(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Giphy needs an API key. Enter it on the web page", c.text);
    // A refused key outranks the rest: it is the one that does not mend itself.
    f.key_refused_by = "giphy";
    TEST_ASSERT_EQUAL(UI_SOURCE_KEY_REFUSED, ui_player_source_problem(&f, &c));
    TEST_ASSERT_EQUAL_STRING("Giphy refused the API key. Check it on the web page", c.text);
    // With nothing playing the standing notice speaks instead.
    f.playing = false;
    TEST_ASSERT_EQUAL(UI_SOURCE_FINE, ui_player_source_problem(&f, &c));
}

static void test_a_failed_request_is_put_in_plain_words(void)
{
    ui_player_problem(P3A_ERR_MISSING, &c);
    TEST_ASSERT_EQUAL_STRING("Not shown", c.title);
    TEST_ASSERT_NOT_NULL(strstr(c.text, "no longer"));
    ui_player_problem(P3A_ERR_CORRUPT, &c);
    TEST_ASSERT_NOT_NULL(strstr(c.text, "damaged"));
    ui_player_problem(P3A_ERR_NOT_PLAYABLE, &c);
    TEST_ASSERT_NOT_NULL(strstr(c.text, "cannot play"));
    ui_player_problem(ESP_ERR_NO_MEM, &c);
    TEST_ASSERT_NOT_NULL(strstr(c.text, "could not be loaded"));
    TEST_ASSERT_NULL(strstr(c.text, "ESP_"));  // never an error code on the screen
}

static void test_the_indicator_is_busy_while_a_person_waits_and_red_briefly_after_a_failure(void)
{
    ui_indicator_t ind = {0};
    ui_player_facts_t f = {.playing = true, .problems = 4};  // failures from before this UI looked
    ui_indicator_update(&ind, &f, 1000);
    TEST_ASSERT_EQUAL(UI_INDICATOR_OFF, ui_indicator_now(&ind, 1000));

    f.asked = true;
    ui_indicator_update(&ind, &f, 2000);
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_now(&ind, 2000));
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_now(&ind, 90000));  // for as long as it takes
    f.asked = false;  // shown
    ui_indicator_update(&ind, &f, 3000);
    TEST_ASSERT_EQUAL(UI_INDICATOR_OFF, ui_indicator_now(&ind, 3000));

    f.asked = true;
    ui_indicator_update(&ind, &f, 4000);
    f.asked = false;
    f.problems = 5;  // it could not be shown
    ui_indicator_update(&ind, &f, 5000);
    TEST_ASSERT_EQUAL(UI_INDICATOR_FAILED, ui_indicator_now(&ind, 5000));
    TEST_ASSERT_EQUAL(UI_INDICATOR_FAILED, ui_indicator_now(&ind, 7999));
    TEST_ASSERT_EQUAL(UI_INDICATOR_OFF, ui_indicator_now(&ind, 8000));

    // Asking again while it is red: busy at once, and no red left over after.
    f.problems = 6;
    ui_indicator_update(&ind, &f, 9000);
    f.asked = true;
    ui_indicator_update(&ind, &f, 9500);
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_now(&ind, 9500));
    f.asked = false;
    ui_indicator_update(&ind, &f, 9800);
    TEST_ASSERT_EQUAL(UI_INDICATOR_OFF, ui_indicator_now(&ind, 9800));
}

// What the player last said lags the panel by a frame or more: the frame
// itself settles whether the wait is over.
static void test_the_indicator_is_gone_from_the_first_frame_of_what_was_asked_for(void)
{
    const uint32_t old = 0x80000007u, wanted = 0x80000008u;
    // Still the artwork from before: the mark stays.
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_on_frame(UI_INDICATOR_BUSY, old, wanted));
    // What was asked for is on this frame, and the player has not said so yet.
    TEST_ASSERT_EQUAL(UI_INDICATOR_OFF, ui_indicator_on_frame(UI_INDICATOR_BUSY, wanted, wanted));
    // A second tap while the first one's artwork is up: that one is waited for no longer.
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_on_frame(UI_INDICATOR_BUSY, wanted, wanted + 1));
    // Nothing on the panel and nobody waited for: two zeros are not a match.
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_on_frame(UI_INDICATOR_BUSY, 0, 0));
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_on_frame(UI_INDICATOR_BUSY, 0, wanted));
    // A picture that is not the scheduler's (a test's) is nobody's wait.
    TEST_ASSERT_EQUAL(UI_INDICATOR_BUSY, ui_indicator_on_frame(UI_INDICATOR_BUSY, 5, wanted));
    // The red mark and no mark are left as they are.
    TEST_ASSERT_EQUAL(UI_INDICATOR_FAILED, ui_indicator_on_frame(UI_INDICATOR_FAILED, wanted, wanted));
    TEST_ASSERT_EQUAL(UI_INDICATOR_OFF, ui_indicator_on_frame(UI_INDICATOR_OFF, old, wanted));
    TEST_ASSERT_EQUAL(UI_INDICATOR_OFF, ui_indicator_on_frame(UI_INDICATOR_OFF, wanted, wanted));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_while_something_plays_there_is_no_standing_notice);
    RUN_TEST(test_loading_until_every_channel_is_listed_and_the_first_artwork_is_up);
    RUN_TEST(test_nothing_to_play_says_why);
    RUN_TEST(test_a_remote_channel_says_what_it_is_waiting_for);
    RUN_TEST(test_a_sources_trouble_is_said_over_the_artwork_by_name);
    RUN_TEST(test_a_failed_request_is_put_in_plain_words);
    RUN_TEST(test_the_indicator_is_busy_while_a_person_waits_and_red_briefly_after_a_failure);
    RUN_TEST(test_the_indicator_is_gone_from_the_first_frame_of_what_was_asked_for);
    return UNITY_END();
}
