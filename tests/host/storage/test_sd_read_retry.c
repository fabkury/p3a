// SPDX-License-Identifier: Apache-2.0
// The SD read retry's rule (D107), against a fake card and a fake clock.
#include "sd_read_retry_core.h"
#include "unity.h"

#include <string.h>

// R1 statuses: the two the soak's card gave around its one timeout
// (RUN-20261128-01, uart.log), and plain ones.
#define R1_SENDING      0x00000B00u   // state 5 (data), ready for data: still sending
#define R1_BACK_ILLEGAL 0x00400900u   // state 4 (transfer), ready, illegal command flagged
#define R1_TRANSFER     0x00000900u   // state 4, ready
#define R1_PROGRAMMING  0x00000E00u   // state 7 (programming), not ready
#define R1_TRANSFER_BUSY 0x00000800u  // state 4, not ready for data

typedef struct {
    esp_err_t reads[4];     // what each read returns, in turn
    int read_calls;
    uint32_t statuses[64];  // what each CMD13 returns, in turn; the last one repeats
    int status_count;
    esp_err_t status_err;   // returned by every CMD13 when not ESP_OK
    int status_calls;
    int64_t now;
    int sleeps;
} fake_t;

static fake_t f;

static esp_err_t fake_read(void *ctx)
{
    fake_t *x = ctx;
    return x->reads[x->read_calls++];
}

static esp_err_t fake_status(void *ctx, uint32_t *r1)
{
    fake_t *x = ctx;
    const int i = x->status_calls < x->status_count ? x->status_calls : x->status_count - 1;
    x->status_calls++;
    if (x->status_err != ESP_OK) {
        return x->status_err;
    }
    *r1 = x->statuses[i];
    return ESP_OK;
}

static int64_t fake_now(void *ctx)
{
    return ((fake_t *)ctx)->now;
}

static void fake_sleep(void *ctx)
{
    fake_t *x = ctx;
    x->sleeps++;
    x->now += 1000;   // one tick at 1000 Hz
}

static const sd_read_retry_io_t io = {fake_read, fake_status, fake_now, fake_sleep, &f};

void setUp(void)
{
    memset(&f, 0, sizeof(f));
    f.status_count = 1;
    f.statuses[0] = R1_TRANSFER;
}
void tearDown(void) {}

static void test_r1_decoding(void)
{
    TEST_ASSERT_FALSE(sd_r1_ready_in_transfer(R1_SENDING));
    TEST_ASSERT_TRUE(sd_r1_ready_in_transfer(R1_BACK_ILLEGAL));
    TEST_ASSERT_TRUE(sd_r1_ready_in_transfer(R1_TRANSFER));
    TEST_ASSERT_FALSE(sd_r1_ready_in_transfer(R1_PROGRAMMING));
    TEST_ASSERT_FALSE(sd_r1_ready_in_transfer(R1_TRANSFER_BUSY));
    TEST_ASSERT_FALSE(sd_r1_ready_in_transfer(0));
}

static void test_a_good_read_is_made_once(void)
{
    f.reads[0] = ESP_OK;
    sd_read_retry_outcome_t out;
    TEST_ASSERT_EQUAL(ESP_OK, sd_read_retry_run(&io, &out));
    TEST_ASSERT_EQUAL(1, f.read_calls);
    TEST_ASSERT_EQUAL(0, f.status_calls);
    TEST_ASSERT_FALSE(out.retried);
    TEST_ASSERT_EQUAL(ESP_OK, out.first);
}

static void test_other_errors_are_not_retried(void)
{
    static const esp_err_t others[] = {ESP_ERR_INVALID_CRC, ESP_ERR_INVALID_RESPONSE, ESP_ERR_INVALID_SIZE,
                                       ESP_ERR_NO_MEM, ESP_FAIL};
    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        setUp();
        f.reads[0] = others[i];
        sd_read_retry_outcome_t out;
        TEST_ASSERT_EQUAL(others[i], sd_read_retry_run(&io, &out));
        TEST_ASSERT_EQUAL(1, f.read_calls);
        TEST_ASSERT_EQUAL(0, f.status_calls);
        TEST_ASSERT_FALSE(out.retried);
    }
}

// The soak's case: the card is still sending for a while, then is back.
static void test_a_timeout_waits_for_the_card_and_reads_again(void)
{
    f.reads[0] = ESP_ERR_TIMEOUT;
    f.reads[1] = ESP_OK;
    f.status_count = 19;
    for (int i = 0; i < 18; i++) {
        f.statuses[i] = R1_SENDING;
    }
    f.statuses[18] = R1_BACK_ILLEGAL;
    f.now = 40229342000;
    sd_read_retry_outcome_t out;
    TEST_ASSERT_EQUAL(ESP_OK, sd_read_retry_run(&io, &out));
    TEST_ASSERT_EQUAL(2, f.read_calls);
    TEST_ASSERT_EQUAL(19, f.status_calls);
    TEST_ASSERT_EQUAL(18, f.sleeps);
    TEST_ASSERT_TRUE(out.retried);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, out.first);
    TEST_ASSERT_EQUAL(ESP_OK, out.result);
    TEST_ASSERT_EQUAL_INT64(18000, out.waited_us);
}

static void test_a_card_ready_at_once_is_read_again_without_sleeping(void)
{
    f.reads[0] = ESP_ERR_TIMEOUT;
    f.reads[1] = ESP_OK;
    sd_read_retry_outcome_t out;
    TEST_ASSERT_EQUAL(ESP_OK, sd_read_retry_run(&io, &out));
    TEST_ASSERT_EQUAL(2, f.read_calls);
    TEST_ASSERT_EQUAL(0, f.sleeps);
    TEST_ASSERT_TRUE(out.retried);
}

static void test_only_one_retry(void)
{
    f.reads[0] = ESP_ERR_TIMEOUT;
    f.reads[1] = ESP_ERR_TIMEOUT;
    f.reads[2] = ESP_OK;   // never asked for
    sd_read_retry_outcome_t out;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, sd_read_retry_run(&io, &out));
    TEST_ASSERT_EQUAL(2, f.read_calls);
    TEST_ASSERT_TRUE(out.retried);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, out.result);
}

static void test_the_second_reads_own_error_is_returned(void)
{
    f.reads[0] = ESP_ERR_TIMEOUT;
    f.reads[1] = ESP_ERR_INVALID_CRC;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_CRC, sd_read_retry_run(&io, NULL));
    TEST_ASSERT_EQUAL(2, f.read_calls);
}

static void test_a_card_that_never_comes_back_is_given_up(void)
{
    f.reads[0] = ESP_ERR_TIMEOUT;
    f.reads[1] = ESP_OK;   // never asked for
    f.statuses[0] = R1_SENDING;
    sd_read_retry_outcome_t out;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, sd_read_retry_run(&io, &out));
    TEST_ASSERT_EQUAL(1, f.read_calls);
    TEST_ASSERT_FALSE(out.retried);
    TEST_ASSERT_EQUAL_INT64(SD_READ_RETRY_WAIT_US, out.waited_us);
    TEST_ASSERT_EQUAL(SD_READ_RETRY_WAIT_US / 1000, f.sleeps);
}

static void test_a_status_that_fails_counts_as_not_ready(void)
{
    f.reads[0] = ESP_ERR_TIMEOUT;
    f.status_err = ESP_ERR_TIMEOUT;
    sd_read_retry_outcome_t out;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, sd_read_retry_run(&io, &out));
    TEST_ASSERT_EQUAL(1, f.read_calls);
    TEST_ASSERT_FALSE(out.retried);
    TEST_ASSERT_EQUAL(SD_READ_RETRY_WAIT_US / 1000 + 1, f.status_calls);
}

static void test_a_card_busy_programming_is_waited_for(void)
{
    f.reads[0] = ESP_ERR_TIMEOUT;
    f.reads[1] = ESP_OK;
    f.status_count = 4;
    f.statuses[0] = R1_PROGRAMMING;
    f.statuses[1] = R1_TRANSFER_BUSY;
    f.statuses[2] = R1_TRANSFER_BUSY;
    f.statuses[3] = R1_TRANSFER;
    TEST_ASSERT_EQUAL(ESP_OK, sd_read_retry_run(&io, NULL));
    TEST_ASSERT_EQUAL(3, f.sleeps);
    TEST_ASSERT_EQUAL(2, f.read_calls);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_r1_decoding);
    RUN_TEST(test_a_good_read_is_made_once);
    RUN_TEST(test_other_errors_are_not_retried);
    RUN_TEST(test_a_timeout_waits_for_the_card_and_reads_again);
    RUN_TEST(test_a_card_ready_at_once_is_read_again_without_sleeping);
    RUN_TEST(test_only_one_retry);
    RUN_TEST(test_the_second_reads_own_error_is_returned);
    RUN_TEST(test_a_card_that_never_comes_back_is_given_up);
    RUN_TEST(test_a_status_that_fails_counts_as_not_ready);
    RUN_TEST(test_a_card_busy_programming_is_waited_for);
    return UNITY_END();
}
