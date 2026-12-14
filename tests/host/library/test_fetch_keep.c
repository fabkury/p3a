// SPDX-License-Identifier: Apache-2.0
// Whether a connection is kept between requests, and who may use it.
#include <string.h>

#include "fetch_keep.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static fetch_keep_key_t key(const char *url)
{
    fetch_keep_key_t k;
    TEST_ASSERT_TRUE_MESSAGE(fetch_keep_key(url, 4096, 0, &k), url);
    return k;
}

static void test_the_key_is_the_scheme_the_host_and_the_port(void)
{
    fetch_keep_key_t k = key("https://vault.makapix.club/a/b.webp?x=1");
    TEST_ASSERT_EQUAL_STRING("vault.makapix.club", k.host);
    TEST_ASSERT_EQUAL(443, k.port);
    TEST_ASSERT_TRUE(k.tls);
    TEST_ASSERT_EQUAL(4096, k.rx_size);

    k = key("HTTP://Example.ORG");
    TEST_ASSERT_EQUAL_STRING("example.org", k.host);
    TEST_ASSERT_EQUAL(80, k.port);
    TEST_ASSERT_FALSE(k.tls);

    k = key("http://192.168.4.20:8080/file");
    TEST_ASSERT_EQUAL_STRING("192.168.4.20", k.host);
    TEST_ASSERT_EQUAL(8080, k.port);

    k = key("https://host?query=a:b/c");
    TEST_ASSERT_EQUAL_STRING("host", k.host);
    TEST_ASSERT_EQUAL(443, k.port);

    k = key("https://[2001:db8::1]:8443/x");
    TEST_ASSERT_EQUAL_STRING("[2001:db8::1]", k.host);
    TEST_ASSERT_EQUAL(8443, k.port);
    k = key("https://[::1]/x");
    TEST_ASSERT_EQUAL_STRING("[::1]", k.host);
    TEST_ASSERT_EQUAL(443, k.port);
}

static void test_what_cannot_be_read_keeps_to_itself(void)
{
    fetch_keep_key_t k;
    static const char *const bad[] = {
        "ftp://host/file", "host/file", "", "https://", "https:///path", "https://:443/", "https://host:/x",
        "https://host:0/x", "https://host:65536/x", "https://host:44a/x", "https://host:-1/", "https://user:pw@host/x",
        "https://[::1/x", "https://[::1]x/", "https://[::1]:/",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_FALSE_MESSAGE(fetch_keep_key(bad[i], 4096, 0, &k), bad[i]);
    }
    TEST_ASSERT_FALSE(fetch_keep_key(NULL, 4096, 0, &k));
    TEST_ASSERT_FALSE(fetch_keep_key("https://host/", 4096, 0, NULL));

    // A host as long as the field allows, and one character more.
    char url[200] = "https://";
    memset(url + 8, 'a', FETCH_KEEP_HOST_MAX - 1);
    strcpy(url + 8 + FETCH_KEEP_HOST_MAX - 1, "/x");
    TEST_ASSERT_TRUE(fetch_keep_key(url, 4096, 0, &k));
    TEST_ASSERT_EQUAL(FETCH_KEEP_HOST_MAX - 1, strlen(k.host));
    memset(url + 8, 'a', FETCH_KEEP_HOST_MAX);
    strcpy(url + 8 + FETCH_KEEP_HOST_MAX, "/x");
    TEST_ASSERT_FALSE(fetch_keep_key(url, 4096, 0, &k));
}

static void test_a_connection_serves_its_own_host_only(void)
{
    const fetch_keep_key_t kept = key("https://makapix.club/api/player/rpc");
    fetch_keep_key_t other = key("https://MAKAPIX.club:443/other?page=2");
    TEST_ASSERT_TRUE(fetch_keep_usable(&kept, 0, &other, false));
    other = key("https://vault.makapix.club/x");
    TEST_ASSERT_FALSE(fetch_keep_usable(&kept, 0, &other, false));
    other = key("http://makapix.club/x");
    TEST_ASSERT_FALSE(fetch_keep_usable(&kept, 0, &other, false));
    other = key("https://makapix.club:8443/x");
    TEST_ASSERT_FALSE(fetch_keep_usable(&kept, 0, &other, false));
    // The client's buffers are fixed when it is made: another size, another client.
    TEST_ASSERT_TRUE(fetch_keep_key("https://makapix.club/x", 8192, 0, &other));
    TEST_ASSERT_FALSE(fetch_keep_usable(&kept, 0, &other, false));
    TEST_ASSERT_TRUE(fetch_keep_key("https://makapix.club/x", 4096, 2048, &other));
    TEST_ASSERT_FALSE(fetch_keep_usable(&kept, 0, &other, false));
}

static void test_a_get_may_use_it_for_twenty_seconds_and_a_post_for_five(void)
{
    const fetch_keep_key_t k = key("https://makapix.club/x");
    TEST_ASSERT_TRUE(fetch_keep_usable(&k, FETCH_KEEP_IDLE_MS - 1, &k, false));
    TEST_ASSERT_FALSE(fetch_keep_usable(&k, FETCH_KEEP_IDLE_MS, &k, false));
    TEST_ASSERT_TRUE(fetch_keep_usable(&k, FETCH_KEEP_IDLE_POST_MS - 1, &k, true));
    TEST_ASSERT_FALSE(fetch_keep_usable(&k, FETCH_KEEP_IDLE_POST_MS, &k, true));
    TEST_ASSERT_FALSE(fetch_keep_usable(&k, -1, &k, false));  // a clock that went back: not trusted
}

static void test_only_a_get_that_had_no_answer_on_a_kept_connection_is_made_again_for_free(void)
{
    TEST_ASSERT_TRUE(fetch_keep_free_retry(true, false, false, false));
    TEST_ASSERT_FALSE(fetch_keep_free_retry(false, false, false, false));  // a new connection failed: an attempt
    TEST_ASSERT_FALSE(fetch_keep_free_retry(true, true, false, false));    // a POST: the server may have acted
    TEST_ASSERT_FALSE(fetch_keep_free_retry(true, false, true, false));    // the server answered: it is alive
    TEST_ASSERT_FALSE(fetch_keep_free_retry(true, false, false, true));    // once
}

static void test_it_is_kept_only_after_a_request_that_ended_well(void)
{
    TEST_ASSERT_TRUE(fetch_keep_worth(true, true, true, true));
    TEST_ASSERT_FALSE(fetch_keep_worth(false, true, true, true));
    TEST_ASSERT_FALSE(fetch_keep_worth(true, false, true, true));  // bytes of the old answer would lead the next
    TEST_ASSERT_FALSE(fetch_keep_worth(true, true, false, true));  // "Connection: close"
    TEST_ASSERT_FALSE(fetch_keep_worth(true, true, true, false));  // memory is short
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_the_key_is_the_scheme_the_host_and_the_port);
    RUN_TEST(test_what_cannot_be_read_keeps_to_itself);
    RUN_TEST(test_a_connection_serves_its_own_host_only);
    RUN_TEST(test_a_get_may_use_it_for_twenty_seconds_and_a_post_for_five);
    RUN_TEST(test_only_a_get_that_had_no_answer_on_a_kept_connection_is_made_again_for_free);
    RUN_TEST(test_it_is_kept_only_after_a_request_that_ended_well);
    return UNITY_END();
}
