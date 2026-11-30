// SPDX-License-Identifier: Apache-2.0
// Whose artwork a request is: what is remembered, and what is forgotten.
#include <string.h>

#include "sched_asked.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static sched_asked_t asked;

static void test_a_request_is_remembered_with_its_source(void)
{
    memset(&asked, 0, sizeof(asked));
    TEST_ASSERT_EQUAL(-1, sched_asked_source(&asked, 0x80000001u));
    sched_asked_note(&asked, 0x80000001u, 3, 0);
    sched_asked_note(&asked, 0x80000002u, 0, 0);  // source 0 is a source like any other
    sched_asked_note(&asked, 0xFFFFFFFFu, 255, 0);
    TEST_ASSERT_EQUAL(3, sched_asked_source(&asked, 0x80000001u));
    TEST_ASSERT_EQUAL(0, sched_asked_source(&asked, 0x80000002u));
    TEST_ASSERT_EQUAL(255, sched_asked_source(&asked, 0xFFFFFFFFu));
    TEST_ASSERT_EQUAL(-1, sched_asked_source(&asked, 0x80000003u));
    TEST_ASSERT_EQUAL(-1, sched_asked_source(&asked, 1));  // somebody else's request
}

static void test_token_zero_is_nobodys(void)
{
    memset(&asked, 0, sizeof(asked));
    TEST_ASSERT_EQUAL(-1, sched_asked_source(&asked, 0));  // empty slots do not answer for it
    sched_asked_note(&asked, 0, 7, 0);
    TEST_ASSERT_EQUAL(-1, sched_asked_source(&asked, 0));
}

static void test_the_last_eight_are_kept(void)
{
    memset(&asked, 0, sizeof(asked));
    for (uint32_t n = 1; n <= 20; n++) {
        sched_asked_note(&asked, n, (uint8_t)(n + 100), 0);
        for (uint32_t back = 0; back < SCHED_ASKED_SLOTS && back < n; back++) {
            TEST_ASSERT_EQUAL((int)(n - back + 100), sched_asked_source(&asked, n - back));
        }
        if (n > SCHED_ASKED_SLOTS) {
            TEST_ASSERT_EQUAL(-1, sched_asked_source(&asked, n - SCHED_ASKED_SLOTS));
        }
    }
}

// The artwork on the panel stays known however many requests fail under
// it, and the newest requests stay known beside it.
static void test_the_one_on_the_panel_is_never_forgotten(void)
{
    memset(&asked, 0, sizeof(asked));
    sched_asked_note(&asked, 1, 42, 0);
    for (uint32_t n = 2; n <= 1000; n++) {
        sched_asked_note(&asked, n, (uint8_t)n, 1);
        TEST_ASSERT_EQUAL(42, sched_asked_source(&asked, 1));
        // The newest seven: one slot of the eight is the kept one's.
        for (uint32_t back = 0; back < SCHED_ASKED_SLOTS - 1 && n - back >= 2; back++) {
            TEST_ASSERT_EQUAL((int)(uint8_t)(n - back), sched_asked_source(&asked, n - back));
        }
    }
    // Another takes the panel: the old one goes like any other.
    for (uint32_t n = 1001; n <= 1020; n++) {
        sched_asked_note(&asked, n, 9, 1000);
        TEST_ASSERT_EQUAL((int)(uint8_t)1000, sched_asked_source(&asked, 1000));
    }
    TEST_ASSERT_EQUAL(-1, sched_asked_source(&asked, 1));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_request_is_remembered_with_its_source);
    RUN_TEST(test_token_zero_is_nobodys);
    RUN_TEST(test_the_last_eight_are_kept);
    RUN_TEST(test_the_one_on_the_panel_is_never_forgotten);
    return UNITY_END();
}
