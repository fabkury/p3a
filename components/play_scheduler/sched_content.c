// SPDX-License-Identifier: Apache-2.0
// The content task: the one task that fills the scheduler's channels. It
// lists a channel when its time has come (sched_refresh.c says when), keeps
// each remote channel's index on the card so that the channel plays at the
// next boot before the network is there, and downloads the artworks the
// indices name, one transfer at a time (D63).
//
// One pass does at most one thing, in this order: load an index from the
// card, list a channel, save an index, make room on the card, download an
// artwork. Then it looks again. With nothing to do it sleeps until something
// wakes it, or a second. Three exceptions to the order, for a playset new to
// the device (D99, D124):
//  - while the playset has nothing to show, a download goes before the
//    next listing (sched_refresh_download_first), so that its first
//    artwork comes after its first channel is listed, not its last;
//  - a channel the device knows nothing of is listed short, its newest few,
//    before any channel is listed in full (sched_refresh_quick_first);
//  - a channel that holds only its short listing gets a few artworks before
//    the full listings begin (sched_refresh_floor_download).
// So the playset soon has artworks from every channel, not only its first.
//
// The scheduler's lock is taken to choose the work and to put the result
// in, never across the card or the network.

#include <dirent.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "animation_player.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_fetch.h"
#include "p3a_blob.h"
#include "p3a_clock.h"
#include "p3a_err.h"
#include "p3a_event.h"
#include "p3a_evict.h"
#include "p3a_frame.h"
#include "p3a_limits.h"
#include "p3a_mem.h"
#include "p3a_storage.h"
#include "p3a_task.h"
#include "psram_alloc.h"
#include "sched_state.h"
#include "sd_health.h"
#include "sd_path.h"

static const char *TAG = "content";

#define SAVE_AFTER_MS   30000                // an index changed by downloads is saved this long after the first change
#define FAILS_MAX       3                    // downloads of one artwork before it is left alone until the restart
#define FREE_MIN_BYTES  (16ull * 1024 * 1024)  // no download onto a card with less room than this
#define SOURCE_BLOCK_MS (15 * 60 * 1000)     // after a source refuses a download (rate limit, key)
#define PAUSE_MIN_MS    10000                // after a download that failed for another reason; doubles, up to
#define PAUSE_MAX_MS    300000
#define IDLE_MS         1000
#define SLOW_DOWNLOAD_MS 10000               // a download that took this long is logged
#define MEASURE_EVERY   32                   // downloads between two measurements of the card's free space
#define EVICT_RETRY_MS  (10 * 60 * 1000)     // after an eviction that could not free what was wanted
#define STALE_INDEX_S   (60 * 86400)         // the index of a channel no playset has played for this long is dropped

static TaskHandle_t s_task;
static atomic_bool s_net_up, s_busy;
static int64_t s_source_blocked_until[P3A_CHANNEL_SOURCE_END_];
static int64_t s_pause_until;
static uint32_t s_fail_streak;
static uint32_t s_next_channel;
static uint32_t s_unmeasured;     // downloads since the free space was last measured
static int64_t s_evict_not_before;
static char s_url[1024];  // one task: no need for a stack this deep

void sched_content_wake(void)
{
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

bool sched_content_wait_idle(uint32_t timeout_ms)
{
    sched_content_wake();
    for (uint32_t waited = 0; atomic_load(&s_busy); waited += 20) {
        if (waited >= timeout_ms) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return true;
}

static esp_err_t index_path(const char *id, char *out, size_t len)
{
    char dir[128];
    const esp_err_t err = sd_path_get_subdir("channels", dir, sizeof(dir));
    if (err != ESP_OK) {
        return err;
    }
    return snprintf(out, len, "%s/%s.idx", dir, id) < (int)len ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

uint32_t sched_channel_capacity(const playset_channel_t *spec, const p3a_source_ops_t *ops)
{
    p3a_channel_range_t range = {0};
    if (ops->channel_range != NULL) {
        ops->channel_range(&range);
    }
    return playset_value(spec->cache_size, ops->index_capacity ? ops->index_capacity() : SCHED_DEFAULT_CAPACITY,
                         range.capacity_min, range.capacity_max);
}

uint32_t sched_channel_interval(const playset_channel_t *spec, const p3a_source_ops_t *ops)
{
    p3a_channel_range_t range = {0};
    if (ops->channel_range != NULL) {
        ops->channel_range(&range);
    }
    return playset_value(spec->refresh_s, ops->refresh_interval_s ? ops->refresh_interval_s() : 0,
                         range.refresh_min_s, range.refresh_max_s);
}

static bool channel_is_live(const sched_slot_t *ch)
{
    return ch->state == PLAY_CHANNEL_WAITING || ch->state == PLAY_CHANNEL_READY || ch->state == PLAY_CHANNEL_FAILED;
}

// --- an index from the card -------------------------------------------------------

static bool load_one(void)
{
    char id[PLAYSET_CHANNEL_ID_LEN];
    const p3a_source_ops_t *ops = NULL;
    uint32_t at = SCHED_NONE, generation = 0, capacity = 0;
    LOCK();
    for (uint32_t i = 0; i < sched->playset.count && at == SCHED_NONE; i++) {
        sched_slot_t *ch = &sched->channels[i];
        if (!channel_is_live(ch) || ch->load_tried) {
            continue;
        }
        ch->load_tried = true;
        ops = p3a_source_get(sched->playset.channels[i].source);
        if (ops->remote && !ch->has_index) {
            at = i;
            memcpy(id, ch->id, sizeof(id));
            generation = sched->generation;
            capacity = sched_channel_capacity(&sched->playset.channels[i], ops);
        }
    }
    UNLOCK();
    if (at == SCHED_NONE) {
        return false;
    }

    char path[P3A_FS_PATH_MAX];
    p3a_index_t index = {0};
    p3a_index_listing_t listing = {0};
    uint32_t in_file = 0;
    esp_err_t err = index_path(id, path, sizeof(path));
    if (err == ESP_OK) {
        err = p3a_index_create(&index, capacity);
    }
    if (err == ESP_OK) {
        // The file may hold more than this playset wants of the channel: the first `capacity` are taken.
        err = p3a_index_load_shared(&index, path, &listing, &in_file);
    }
    int64_t age_s = -1;  // unknown unless the clock is right
    struct stat st;
    if (err == ESP_OK && p3a_clock_is_set() && stat(path, &st) == 0) {
        age_s = (int64_t)time(NULL) - (int64_t)st.st_mtime;
    }
    if (err == ESP_OK) {
        // What failed before the restart is tried again after it.
        for (uint32_t i = 0; i < index.count; i++) {
            index.records[i].download_fails = 0;
            index.records[i].resolve_fails = 0;
        }
    } else if (err != P3A_ERR_MISSING) {
        ESP_LOGW(TAG, "channel %s: its index on the card could not be read (%s); it is listed afresh", id,
                 p3a_err_to_name(err));
    }

    LOCK();
    sched_slot_t *ch = &sched->channels[at];
    if (err == ESP_OK && generation == sched->generation && !ch->has_index) {
        ch->index = index;
        ch->has_index = true;
        if (ch->state == PLAY_CHANNEL_WAITING) {
            ch->state = PLAY_CHANNEL_READY;
        }
        ch->listing = listing;
        ch->in_file = in_file;
        sched_core_set_available(&sched->core, at, ch->index.available_count);
        sched_refresh_known(&ch->refresh, age_s, sched_now_ms());
        if (listing.cut && listing.listed < capacity) {
            // Last listed for a playset that wanted less of it, and the source had more: listed again now.
            sched_refresh_ask(&ch->refresh, sched_now_ms());
        }
        ESP_LOGI(TAG, "channel %s (%s): %u records known (%u in its file), %u playable", id, ops->name,
                 (unsigned)ch->index.count, (unsigned)in_file, (unsigned)ch->index.available_count);
        sched_start_if_wanted();
    } else {
        p3a_index_destroy(&index);
    }
    UNLOCK();
    sched_changed();
    return true;
}

// --- listing a channel --------------------------------------------------------------

static bool should_abort(void *ctx);

static sched_list_result_t list_result(esp_err_t err)
{
    switch (err) {
    case ESP_OK:               return SCHED_LISTED;
    case P3A_ERR_RATE_LIMITED: return SCHED_LIST_RATE_LIMITED;
    case P3A_ERR_NO_KEY:
    case P3A_ERR_AUTH:         return SCHED_LIST_NO_KEY;
    case P3A_ERR_SD_FAILED:    return SCHED_LIST_CARD;
    default:                   return SCHED_LIST_FAILED;
    }
}

static bool wants_quick(uint32_t i)
{
    const p3a_source_ops_t *ops = p3a_source_get(sched->playset.channels[i].source);
    return ops != NULL && sched_refresh_quick_first(ops->remote, sched->channels[i].has_index,
                                                    sched->channels[i].quick_listed);
}

// `short_only`: only a channel whose first listing is the short one.
static bool list_one(bool short_only)
{
    LOCK();
    uint32_t at = SCHED_NONE;
    const int64_t now = sched_now_ms();
    for (uint32_t i = 0; i < sched->playset.count; i++) {
        sched_slot_t *ch = &sched->channels[i];
        // A listing over the network is optional work: not begun while internal memory is short.
        if (channel_is_live(ch) && ch->load_tried && sched_refresh_due(&ch->refresh, now, atomic_load(&s_net_up)) &&
            (!ch->refresh.needs_network || p3a_mem_level() == P3A_MEM_OK) && (!short_only || wants_quick(i))) {
            at = i;
            break;
        }
    }
    if (at == SCHED_NONE) {
        UNLOCK();
        return false;
    }
    const uint32_t generation = sched->generation;
    const playset_channel_t spec = sched->playset.channels[at];
    const p3a_source_ops_t *ops = p3a_source_get(spec.source);  // checked when the playset was activated
    // The first listing of a channel new to the device is a short one.
    const bool quick = wants_quick(at);
    sched->channels[at].quick_listed = sched->channels[at].quick_listed || quick;
    sched->channels[at].state = PLAY_CHANNEL_LISTING;
    sched_refresh_started(&sched->channels[at].refresh);
    const uint32_t full = sched_channel_capacity(&spec, ops);
    // The channel's file knows artworks this playset does not hold: another playset asked deeper.
    const bool file_knows_more = sched->channels[at].in_file > sched->channels[at].index.count;
    char id[PLAYSET_CHANNEL_ID_LEN];
    memcpy(id, sched->channels[at].id, sizeof(id));
    UNLOCK();
    sched_changed();

    uint32_t listed_for = generation;
    const p3a_channel_ref_t ref = {.kind = spec.kind,
                                   .identifier = spec.identifier,
                                   .offset = spec.offset,
                                   .stop = should_abort,
                                   .stop_ctx = &listed_for};
    p3a_index_t fresh = {0};
    esp_err_t err = p3a_index_create(&fresh, quick && full > SCHED_QUICK_RECORDS ? SCHED_QUICK_RECORDS : full);
    if (err == ESP_OK) {
        err = ops->refresh(&ref, &fresh);
    }
    char path[P3A_FS_PATH_MAX];
    if (err == ESP_OK && file_knows_more && index_path(id, path, sizeof(path)) == ESP_OK) {
        // So that what was downloaded for the deeper playset is not fetched again when this listing reaches it.
        p3a_index_carry_over_file(&fresh, path);
    }

    LOCK();
    sched_slot_t *ch = &sched->channels[at];
    if (generation != sched->generation) {
        p3a_index_destroy(&fresh);  // the playset changed meanwhile
    } else {
        sched_refresh_finished(&ch->refresh, list_result(err), 0, sched_now_ms());
        ch->listings++;
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "channel %s (%s) could not be listed: %s", ch->id, ops->name, p3a_err_to_name(err));
            p3a_index_destroy(&fresh);
            ch->error = err;
            // What it held before, if anything, stays playable.
            ch->state = ch->has_index ? PLAY_CHANNEL_READY : PLAY_CHANNEL_FAILED;
        } else {
            p3a_index_merge_t merge = {0};
            p3a_index_carry_over(&fresh, ch->has_index ? &ch->index : NULL, &merge);
            if (ch->has_index) {
                p3a_index_destroy(&ch->index);
            }
            ch->index = fresh;
            ch->has_index = true;
            ch->listing = (p3a_index_listing_t){.listed = fresh.count, .cut = fresh.count >= fresh.capacity};
            ch->error = ESP_OK;
            ch->state = PLAY_CHANNEL_READY;
            ch->cursor = 0;
            // Short: the rest of it once every channel has a few artworks (sched_refresh_floor_download).
            ch->short_only = quick && full > SCHED_QUICK_RECORDS;
            if (ch->short_only) {
                sched_refresh_ask(&ch->refresh, sched_now_ms());
            }
            if (ops->remote) {
                ch->dirty = true;
                ch->save_at_ms = 0;  // a fresh listing is saved at once
            }
            sched_core_set_available(&sched->core, at, ch->index.available_count);
            ESP_LOGI(TAG, "channel %s (%s): %u records (%u new, %u no longer listed), %u playable", ch->id, ops->name,
                     (unsigned)ch->index.count, (unsigned)merge.added, (unsigned)merge.dropped,
                     (unsigned)ch->index.available_count);
            sched_start_if_wanted();
        }
    }
    UNLOCK();
    sched_changed();
    return true;
}

// --- an index to the card -----------------------------------------------------------

static bool save_one(void)
{
    char id[PLAYSET_CHANNEL_ID_LEN];
    p3a_record_t *copy = NULL;
    uint32_t count = 0, at = 0, generation = 0;
    p3a_index_listing_t listing = {0};
    bool found = false, keep_file = false;
    LOCK();
    const int64_t now = sched_now_ms();
    for (uint32_t i = 0; i < sched->playset.count && !found; i++) {
        sched_slot_t *ch = &sched->channels[i];
        if (!ch->dirty || !ch->has_index || now < ch->save_at_ms) {
            continue;
        }
        // Copied under the lock and written without it: a write to the card
        // can take a long time, and the player's reports wait on this lock.
        count = ch->index.count;
        copy = psram_malloc((size_t)(count > 0 ? count : 1) * sizeof(p3a_record_t));
        if (copy == NULL) {
            break;  // tried again on a later pass
        }
        memcpy(copy, ch->index.records, (size_t)count * sizeof(p3a_record_t));
        memcpy(id, ch->id, sizeof(id));
        listing = ch->listing;
        keep_file = ch->in_file > count;  // another playset asked deeper: what the file knows beyond this is kept
        at = i;
        generation = sched->generation;
        ch->dirty = false;
        found = true;
    }
    UNLOCK();
    if (!found) {
        return false;
    }
    char path[P3A_FS_PATH_MAX];
    esp_err_t err = index_path(id, path, sizeof(path));
    if (err == ESP_OK) {
        err = sd_path_ensure_parent_dirs(path);
    }
    p3a_index_t snapshot = {0};
    if (err == ESP_OK) {
        err = p3a_index_create(&snapshot, count > 0 ? count : 1);
    }
    if (err == ESP_OK) {
        err = p3a_index_set_records(&snapshot, copy, count);
    }
    free(copy);
    uint32_t written = 0;
    if (err == ESP_OK) {
        err = p3a_index_save_shared(&snapshot, &listing, keep_file, path, &written);
    }
    p3a_index_destroy(&snapshot);
    if (err == ESP_OK) {
        LOCK();
        if (generation == sched->generation) {
            sched->channels[at].in_file = written;
        }
        UNLOCK();
    }
    if (err != ESP_OK) {
        // Not tried again by itself: the next change to the index will.
        ESP_LOGW(TAG, "channel %s: its index could not be saved: %s", id, p3a_err_to_name(err));
    }
    return true;
}

// --- old indices ----------------------------------------------------------------------

// The indices of channels that no playset has played for two months are
// deleted. They are caches of what a source lists, and a channel that comes
// back is listed afresh. The active playset's are kept whatever their age.
// Nothing is judged old without a date.
uint32_t play_scheduler_drop_stale_indices(void)
{
    char path[P3A_FS_PATH_MAX];
    if (!p3a_clock_is_set() || p3a_storage_is_handed_over() ||
        sd_path_get_subdir("channels", path, sizeof(path)) != ESP_OK) {
        return 0;
    }
    DIR *dir = opendir(path);
    if (dir == NULL) {
        return 0;
    }
    const size_t base = strlen(path);
    const time_t now = time(NULL);
    uint32_t dropped = 0, seen = 0;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        const size_t len = strlen(e->d_name);
        if (len != PLAYSET_CHANNEL_ID_LEN - 1 + 4 || strcmp(e->d_name + len - 4, ".idx") != 0) {
            continue;  // not an index this code wrote
        }
        bool active = false;
        LOCK();
        for (uint32_t i = 0; i < sched->playset.count && !active; i++) {
            active = strncmp(sched->channels[i].id, e->d_name, PLAYSET_CHANNEL_ID_LEN - 1) == 0;
        }
        UNLOCK();
        struct stat st;
        snprintf(path + base, sizeof(path) - base, "/%s", e->d_name);
        if (!active && stat(path, &st) == 0 && now - st.st_mtime > STALE_INDEX_S && unlink(path) == 0) {
            dropped++;
        }
        if (++seen % 32 == 0) {
            vTaskDelay(1);
        }
    }
    closedir(dir);
    if (dropped > 0) {
        ESP_LOGI(TAG, "%u indices of channels not played for two months were dropped", (unsigned)dropped);
    }
    return dropped;
}

// The content task's turn at it: once per boot, when the date is known.
static bool drop_stale_indices(void)
{
    static bool done;
    if (done || !p3a_clock_is_set()) {
        return false;
    }
    done = true;
    play_scheduler_drop_stale_indices();
    return true;
}

// --- room on the card ---------------------------------------------------------------

typedef struct {
    uint8_t current[P3A_RECORD_BLOB_REF_LEN], pending[P3A_RECORD_BLOB_REF_LEN];
} keep_t;

// What must stay whatever its age: the artwork on the panel and the one
// being loaded. (The user's pins join them with the pin lists.)
static bool keep_blob(const uint8_t ref[P3A_RECORD_BLOB_REF_LEN], void *ctx)
{
    const keep_t *keep = ctx;
    return memcmp(ref, keep->current, P3A_RECORD_BLOB_REF_LEN) == 0 ||
           memcmp(ref, keep->pending, P3A_RECORD_BLOB_REF_LEN) == 0;
}

// Measures the free space when enough has been written since the last
// time, and deletes the oldest blobs when it has fallen below the mark.
static bool make_room(void)
{
    p3a_storage_space_t space = p3a_storage_space();
    if (sd_health_is_failed() || !space.valid) {
        return false;
    }
    if (s_unmeasured >= MEASURE_EVERY) {
        s_unmeasured = 0;
        p3a_storage_space_refresh();
        return true;
    }
    uint64_t start = 0, stop = 0;
    const int64_t now = sched_now_ms();
    if (!p3a_evict_marks(space.total_bytes, &start, &stop) || space.free_bytes >= start || now < s_evict_not_before ||
        !p3a_clock_is_set()) {
        return false;
    }
    keep_t keep = {0};
    LOCK();
    if (sched->playing) {
        memcpy(keep.current, sched->current.blob_ref, sizeof(keep.current));
    }
    if (sched->pending_token != 0) {
        memcpy(keep.pending, sched->pending_record.blob_ref, sizeof(keep.pending));
    }
    UNLOCK();
    const uint64_t need = stop - space.free_bytes;
    p3a_blob_evict_t done = {0};
    const esp_err_t err = p3a_blob_evict(need, P3A_EVICT_MIN_AGE_S, keep_blob, &keep, &done);
    if (err != ESP_OK || done.freed_bytes < need) {
        // The card is full of what may not go yet. Not walked again at once.
        s_evict_not_before = now + EVICT_RETRY_MS;
    }
    p3a_storage_space_refresh();
    // A record whose blob went is found out when it is next played: it is
    // then set aside and fetched again (play_scheduler.c, on_failed).
    return true;
}

// --- downloading an artwork ---------------------------------------------------------

static bool wanted(const p3a_record_t *r)
{
    return !p3a_record_has_blob(r) && (r->flags & (P3A_RECORD_IN_PLACE | P3A_RECORD_GONE)) == 0 &&
           r->download_fails < FAILS_MAX;
}

uint32_t sched_content_wanted(const p3a_index_t *index)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < index->count; i++) {
        n += wanted(&index->records[i]) ? 1 : 0;
    }
    return n;
}

bool sched_content_online(void)
{
    return atomic_load(&s_net_up);
}

static bool should_abort(void *ctx)
{
    const uint32_t generation = *(const uint32_t *)ctx;
    return sched->shut_down || sched->generation != generation || p3a_storage_is_handed_over();
}

// The format of a downloaded file, by its first bytes.
static p3a_format_t format_of(const char *path)
{
    uint8_t head[32];
    FILE *f = fopen(path, "rb");
    const size_t n = f != NULL ? fread(head, 1, sizeof(head), f) : 0;
    if (f != NULL) {
        fclose(f);
    }
    return (p3a_format_t)animation_player_format_of(head, n);
}

// *too_large: the server's file is over what p3a plays, by its own Content-Length or as it came.
static esp_err_t fetch(const p3a_source_ops_t *ops, const p3a_record_t *record, uint32_t generation,
                       uint8_t ref[P3A_RECORD_BLOB_REF_LEN], p3a_format_t *format, bool *too_large, size_t *bytes)
{
    *too_large = false;
    esp_err_t err = ops->url(record, s_url, sizeof(s_url));
    if (err != ESP_OK) {
        return err;
    }
    char dir[128], path[192];
    err = sd_path_get_temporary(dir, sizeof(dir));
    if (err != ESP_OK) {
        return err;
    }
    snprintf(path, sizeof(path), "%s/download.part", dir);
    const http_fetch_request_t req = {.url = s_url,
                                      .user_agent = ops->user_agent ? ops->user_agent : "p3a",
                                      .max_size = P3A_MAX_ARTWORK_BYTES,
                                      .leave_temp = true,  // the blob store moves it into place
                                      .redirect_mode = ops->redirects ? HTTP_FETCH_REDIRECT_MANUAL : HTTP_FETCH_REDIRECT_AUTO,
                                      .max_redirects = 5,
                                      .treat_empty_as_not_found = true,
                                      .wait_on_sdio = true,  // not while the Wi-Fi chip's firmware is being written
                                      .hash_file = true,
                                      .should_abort = should_abort,
                                      .user_ctx = &generation};
    http_fetch_result_t result = {0};
    err = http_fetch_to_file(&req, path, &result);
    *too_large = result.too_large;
    *bytes = result.bytes;
    if (err == ESP_OK) {
        *format = format_of(path);
        // Something that is not a picture (an error page served with 200) is not kept.
        err = *format == P3A_FORMAT_UNKNOWN ? (esp_err_t)P3A_ERR_NOT_PLAYABLE
                                            : p3a_blob_adopt_hashed(path, *format, result.sha256, ref, NULL);
    }
    if (err != ESP_OK) {
        unlink(path);
    }
    return err;
}

// `floor_only`: only for a channel that holds its short listing and has
// fewer artworks than its floor (sched_refresh_floor_download).
static bool download_one(bool floor_only)
{
    const int64_t now = sched_now_ms();
    if (!atomic_load(&s_net_up) || now < s_pause_until || p3a_mem_level() != P3A_MEM_OK || sd_health_is_failed()) {
        return false;
    }
    const p3a_storage_space_t space = p3a_storage_space();
    if (space.valid && space.free_bytes < FREE_MIN_BYTES) {
        return false;
    }
    p3a_record_t record;
    const p3a_source_ops_t *ops = NULL;
    uint32_t at = SCHED_NONE, generation = 0;
    uint8_t source = 0;
    LOCK();
    const uint32_t channels = sched->playset.count;
    for (uint32_t k = 0; k < channels && at == SCHED_NONE; k++) {
        const uint32_t i = (s_next_channel + k) % channels;
        sched_slot_t *ch = &sched->channels[i];
        source = sched->playset.channels[i].source;
        const p3a_source_ops_t *candidate = p3a_source_get(source);
        if (!ch->has_index || candidate == NULL || !candidate->remote || candidate->url == NULL ||
            now < s_source_blocked_until[source] ||
            (floor_only && !sched_refresh_floor_download(ch->short_only, ch->index.available_count))) {
            continue;
        }
        for (uint32_t n = 0; n < ch->index.count; n++) {
            const uint32_t pos = (ch->cursor + n) % ch->index.count;
            if (wanted(&ch->index.records[pos])) {
                record = ch->index.records[pos];
                ch->cursor = pos + 1;
                at = i;
                ops = candidate;
                generation = sched->generation;
                s_next_channel = i + 1;  // the next download is another channel's, if one wants any
                break;
            }
        }
    }
    if (at != SCHED_NONE) {
        sched->downloading = true;
    }
    UNLOCK();
    if (at == SCHED_NONE) {
        return false;
    }
    sched_changed();

    uint8_t ref[P3A_RECORD_BLOB_REF_LEN] = {0};
    p3a_format_t format = P3A_FORMAT_UNKNOWN;
    bool too_large = false;
    const int64_t began = sched_now_ms();
    size_t bytes = 0;
    const esp_err_t err = fetch(ops, &record, generation, ref, &format, &too_large, &bytes);

    LOCK();
    sched->downloading = false;
    sched_slot_t *ch = &sched->channels[at];
    const int32_t pos = generation == sched->generation && ch->has_index ? p3a_index_find_record(&ch->index, &record) : -1;
    p3a_record_t *r = pos >= 0 ? p3a_index_at(&ch->index, (uint32_t)pos) : NULL;
    const int64_t after = sched_now_ms();
    if (err == ESP_OK) {
        if (after - began >= SLOW_DOWNLOAD_MS) {
            // Rare and worth knowing: one transfer at a time, so everything else waited for it.
            ESP_LOGI(TAG, "a download from %s took %u s, %u KB", ops->name, (unsigned)((after - began) / 1000),
                     (unsigned)(bytes / 1024));
        }
        sched->downloads++;
        s_unmeasured++;
        s_fail_streak = 0;
        if (r != NULL) {
            memcpy(r->blob_ref, ref, sizeof(r->blob_ref));
            r->format = (uint8_t)format;
            r->download_fails = 0;
            p3a_index_set_available(&ch->index, (uint32_t)pos, true);
            sched_core_set_available(&sched->core, at, ch->index.available_count);
            sched_start_if_wanted();
        }
    } else if (should_abort(&generation)) {
        // Nobody's fault: the playset changed, or the card is being taken away.
    } else if (too_large) {
        // Over what p3a plays (P3A_MAX_ARTWORK_BYTES): the file will be as large next time. Left
        // alone at once, until the restart, and the other downloads go on without a pause.
        sched->download_failures++;
        if (r != NULL) {
            r->download_fails = FAILS_MAX;
        }
        ESP_LOGW(TAG, "a file from %s is over %u MiB: not asked for again", ops->name,
                 (unsigned)(P3A_MAX_ARTWORK_BYTES >> 20));
    } else if (err == P3A_ERR_MISSING) {
        sched->download_failures++;
        if (r != NULL) {
            r->flags |= P3A_RECORD_GONE;  // the source no longer has it: never asked for again
        }
    } else if (err == P3A_ERR_AUTH && ops->refusal_is_the_artworks) {
        // One picture the server will not give: three such and it is left alone. The others go on.
        sched->download_failures++;
        if (r != NULL && r->download_fails < UINT8_MAX) {
            r->download_fails++;
        }
    } else if (err == P3A_ERR_RATE_LIMITED || err == P3A_ERR_AUTH || err == P3A_ERR_NO_KEY) {
        sched->download_failures++;
        s_source_blocked_until[source] = after + SOURCE_BLOCK_MS;
        ESP_LOGW(TAG, "%s refused a download (%s): none from it for 15 minutes", ops->name, p3a_err_to_name(err));
    } else if (err == P3A_ERR_SD_FAILED || !atomic_load(&s_net_up)) {
        // The card, or the network went away: the artwork is not to blame.
    } else {
        sched->download_failures++;
        if (r != NULL && r->download_fails < UINT8_MAX) {
            r->download_fails++;
        }
        const uint32_t doublings = s_fail_streak < 5 ? s_fail_streak : 5;
        const int64_t pause = (int64_t)PAUSE_MIN_MS << doublings;
        s_pause_until = after + (pause > PAUSE_MAX_MS ? PAUSE_MAX_MS : pause);
        s_fail_streak++;
        ESP_LOGW(TAG, "a download from %s failed: %s", ops->name, p3a_err_to_name(err));
    }
    if (r != NULL && !ch->dirty && !should_abort(&generation)) {
        ch->dirty = true;
        ch->save_at_ms = after + SAVE_AFTER_MS;
    }
    UNLOCK();
    sched_changed();
    return true;
}

// --- the task -------------------------------------------------------------------------

// How many artworks of the active playset could be shown now.
static uint32_t playable_now(void)
{
    uint32_t playable = 0;
    LOCK();
    for (uint32_t i = 0; i < sched->playset.count; i++) {
        const sched_slot_t *ch = &sched->channels[i];
        if (channel_is_live(ch) && ch->has_index) {
            playable += ch->index.available_count;
        }
    }
    UNLOCK();
    return playable;
}

static void content_task(void *arg)
{
    (void)arg;
    for (;;) {
        bool worked = false;
        atomic_store(&s_busy, true);
        if (!sched->shut_down && !p3a_storage_is_handed_over()) {
            worked = load_one() || (sched_refresh_download_first(playable_now()) && download_one(false)) ||
                     list_one(true) || save_one() || download_one(true) || list_one(false) || make_room() ||
                     download_one(false) || drop_stale_indices();
        }
        atomic_store(&s_busy, false);
        if (!worked) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(IDLE_MS));
        }
    }
}

// The network is back: what failed for want of it is tried now.
static void on_net(const p3a_event_t *event, void *ctx)
{
    (void)ctx;
    const bool up = event->type == P3A_EVENT_NET_UP;
    atomic_store(&s_net_up, up);
    if (up) {
        LOCK();
        const int64_t now = sched_now_ms();
        for (uint32_t i = 0; i < sched->playset.count; i++) {
            sched_slot_t *ch = &sched->channels[i];
            if (ch->refresh.needs_network && ch->refresh.failures > 0 && ch->refresh.last == SCHED_LIST_FAILED) {
                sched_refresh_ask(&ch->refresh, now);
            }
        }
        s_pause_until = 0;
        s_fail_streak = 0;
        UNLOCK();
        sched_content_wake();
    }
}

// A setting changed: it may be the key a source was waiting for.
static void on_setting(const p3a_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    LOCK();
    const int64_t now = sched_now_ms();
    bool any = false;
    for (uint32_t i = 0; i < sched->playset.count; i++) {
        sched_slot_t *ch = &sched->channels[i];
        if (ch->refresh.failures > 0 && ch->refresh.last == SCHED_LIST_NO_KEY) {
            sched_refresh_ask(&ch->refresh, now);
            any = true;
        }
    }
    if (any) {
        memset(s_source_blocked_until, 0, sizeof(s_source_blocked_until));
    }
    UNLOCK();
    if (any) {
        sched_content_wake();
    }
}

esp_err_t sched_content_start(void)
{
    p3a_event_subscribe(P3A_EVENT_NET_UP, on_net, NULL);
    p3a_event_subscribe(P3A_EVENT_NET_DOWN, on_net, NULL);
    p3a_event_subscribe(P3A_EVENT_SETTING_CHANGED, on_setting, NULL);
    const p3a_task_config_t config = P3A_TASK_CONFIG("content", content_task, NULL, 8192, P3A_TASK_NETWORK);
    return p3a_task_create(&config, &s_task);
}
