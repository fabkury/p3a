// SPDX-License-Identifier: Apache-2.0
#include "p3a_utf8.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_accepts_well_formed_text(void)
{
    TEST_ASSERT_TRUE(p3a_utf8_valid(""));
    TEST_ASSERT_TRUE(p3a_utf8_valid("Work mix"));
    TEST_ASSERT_TRUE(p3a_utf8_valid("Mia \xC2\xB7 Paintings"));          // U+00B7
    TEST_ASSERT_TRUE(p3a_utf8_valid("caf\xC3\xA9"));                     // U+00E9
    TEST_ASSERT_TRUE(p3a_utf8_valid("\xE6\xBC\xA2\xE5\xAD\x97"));        // U+6F22 U+5B57
    TEST_ASSERT_TRUE(p3a_utf8_valid("art \xF0\x9F\x8E\xA8"));            // U+1F3A8
    TEST_ASSERT_TRUE(p3a_utf8_valid("\xC2\x80\xDF\xBF"));                // the ends of two bytes
    TEST_ASSERT_TRUE(p3a_utf8_valid("\xE0\xA0\x80\xED\x9F\xBF\xEE\x80\x80\xEF\xBF\xBF"));
    TEST_ASSERT_TRUE(p3a_utf8_valid("\xF0\x90\x80\x80\xF4\x8F\xBF\xBF"));  // U+10000, U+10FFFF
}

static void test_text_garbled_by_a_code_page_is_still_well_formed(void)
{
    // "·" after three rounds of cp1252: what "Work mix" held. Well-formed,
    // so this check cannot catch it; only the clients can (D125).
    TEST_ASSERT_TRUE(p3a_utf8_valid("\xC3\x83\xC6\x92\xC3\xA2\xE2\x82\xAC\xC5\xA1\xC3\x83\xE2\x80\x9A\xC3\x82\xC2\xB7"));
}

static void test_refuses_malformed_text(void)
{
    TEST_ASSERT_FALSE(p3a_utf8_valid(NULL));
    TEST_ASSERT_FALSE(p3a_utf8_valid("Mia \xB7 Paintings"));            // Latin-1, as a code page sends it
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xE6\xBC\xA2\xE5\xAD-"));          // what Windows PowerShell 5.1 stored
    TEST_ASSERT_FALSE(p3a_utf8_valid("art \xF0YZ\xA8"));
    TEST_ASSERT_FALSE(p3a_utf8_valid("\x80"));                           // a continuation byte alone
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xC2"));                           // cut short by the end
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xE6\xBC"));
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xF0\x9F\x8E"));
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xC0\xAF"));                       // overlong "/"
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xC1\xBF"));
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xE0\x9F\xBF"));                   // overlong, three bytes
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xF0\x8F\xBF\xBF"));               // overlong, four bytes
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xED\xA0\x80"));                   // U+D800, a surrogate
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xED\xBF\xBF"));                   // U+DFFF
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xF4\x90\x80\x80"));               // above U+10FFFF
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xF5\x80\x80\x80"));
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xFE"));
    TEST_ASSERT_FALSE(p3a_utf8_valid("\xFF"));
    TEST_ASSERT_FALSE(p3a_utf8_valid("ok \xC3\x28 then"));               // a lead byte and no continuation
}

static void test_every_single_byte_and_every_lead_byte(void)
{
    char s[5] = {0};
    for (int b = 1; b < 256; b++) {
        s[0] = (char)b;
        s[1] = 0;
        TEST_ASSERT_EQUAL_MESSAGE(b < 0x80, p3a_utf8_valid(s), "one byte alone");
    }
    // Every two-byte form: well-formed exactly when it encodes U+0080 to U+07FF.
    for (int a = 0x80; a < 256; a++) {
        for (int b = 0; b < 256; b++) {
            s[0] = (char)a, s[1] = (char)b, s[2] = 0;
            const bool want = a >= 0xC2 && a <= 0xDF && b >= 0x80 && b <= 0xBF;
            if (b == 0) {
                TEST_ASSERT_FALSE(p3a_utf8_valid(s));
            } else {
                TEST_ASSERT_EQUAL(want, p3a_utf8_valid(s));
            }
        }
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_accepts_well_formed_text);
    RUN_TEST(test_text_garbled_by_a_code_page_is_still_well_formed);
    RUN_TEST(test_refuses_malformed_text);
    RUN_TEST(test_every_single_byte_and_every_lead_byte);
    return UNITY_END();
}
