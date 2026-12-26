#include "staging.h"
#include "storage_layout.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stddef.h>

static const char *TAG = "staging";

#define STG_MAGIC   0x52425347u /* 'RBSG' */
#define STG_VER     1u
#define STG_META_A  0x0000u
#define STG_META_B  0x1000u
#define STG_DATA_OFF 0x4000u
#define STG_PAGE    4096u

_Static_assert(sizeof(stg_meta_t) <= STG_PAGE, "stg_meta_t too large");

static const esp_partition_t *s_part;
static SemaphoreHandle_t s_lock;
static bool s_ready;
static stg_meta_t s_meta;
static uint32_t s_buf_len;
static uint32_t s_buf_page;      /* page index currently buffered */
static bool s_buf_dirty;
static uint8_t s_page[STG_PAGE];
static uint8_t s_io[STG_PAGE];
static uint32_t s_pages;         /* total data pages */
static uint32_t s_seq;           /* monotonic metadata sequence (A/B rotation) */

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static uint32_t meta_hash(const stg_meta_t *m) {
    return fnv((const uint8_t *)m, (int)offsetof(stg_meta_t, hash));
}

static void lock(void) {
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}
static void unlock(void) {
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
}

static bool meta_valid(const stg_meta_t *m) {
    if (m->magic != STG_MAGIC || m->ver != STG_VER) return false;
    if (m->hash != meta_hash(m)) return false;
    if (m->state > STG_STATE_DONE || m->pool > STG_POOL_ROW) return false;
    if (m->hdr_len > STG_HDR_MAX || m->data_bytes > s_pages * STG_PAGE) return false;
    if (m->data_pages > s_pages) return false;
    return true;
}

static bool meta_read_at(uint32_t off, stg_meta_t *out) {
    if (!s_part) return false;
    if (esp_partition_read(s_part, off, out, sizeof(*out)) != ESP_OK) return false;
    if (out->capacity != s_pages * STG_PAGE && out->magic == STG_MAGIC) {
        /* capacity mismatch after partition resize: rescale bytes? treat invalid */
    }
    return meta_valid(out);
}

static bool meta_write(void) {
    if (!s_part) return false;
    s_meta.magic = STG_MAGIC;
    s_meta.ver = STG_VER;
    s_meta.seq = ++s_seq;
    s_meta.capacity = s_pages * STG_PAGE;
    s_meta.hash = meta_hash(&s_meta);
    memset(s_io, 0xFF, sizeof(s_io));
    memcpy(s_io, &s_meta, sizeof(s_meta));
    uint32_t off = (s_meta.seq & 1u) ? STG_META_B : STG_META_A;
    if (esp_partition_erase_range(s_part, off, STG_PAGE) != ESP_OK) return false;
    return esp_partition_write(s_part, off, s_io, STG_PAGE) == ESP_OK;
}

bool staging_init(void) {
    lock();
    if (s_ready) { unlock(); return true; }
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                      ESP_PARTITION_SUBTYPE_ANY, PART_STAGING_NAME);
    if (!s_part) {
        ESP_LOGW(TAG, "no '%s' partition", PART_STAGING_NAME);
        unlock();
        return false;
    }
    if (s_part->size <= STG_DATA_OFF + STG_PAGE) {
        ESP_LOGE(TAG, "staging partition too small: %u", (unsigned)s_part->size);
        s_part = NULL;
        unlock();
        return false;
    }
    s_pages = (uint32_t)((s_part->size - STG_DATA_OFF) / STG_PAGE);
    stg_meta_t *a = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    stg_meta_t *b = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool va = a && meta_read_at(STG_META_A, a);
    bool vb = b && meta_read_at(STG_META_B, b);
    if (!va && !vb) {
        memset(&s_meta, 0, sizeof(s_meta));
        s_meta.state = STG_STATE_EMPTY;
        s_meta.capacity = s_pages * STG_PAGE;
        s_seq = 0;
        meta_write();
        ESP_LOGI(TAG, "formatted staging: %u pages, %u KiB",
                 (unsigned)s_pages, (unsigned)(s_pages * 4));
    } else if (va && (!vb || a->seq >= b->seq)) {
        s_meta = *a;
        s_seq = a->seq;
    } else {
        s_meta = *b;
        s_seq = b->seq;
    }
    free(a);
    free(b);
    s_ready = true;
    unlock();
    return true;
}

bool staging_available(void) { return s_ready && s_part != NULL; }
uint32_t staging_capacity(void) { return s_pages * STG_PAGE; }

uint32_t staging_free_bytes(void) {
    lock();
    uint32_t used = s_meta.data_bytes + s_buf_len;
    uint32_t cap = s_pages * STG_PAGE;
    unlock();
    return used < cap ? cap - used : 0;
}

/* write the buffered page to internal flash (erases first) */
static bool flush_page(void) {
    if (!s_buf_dirty || s_buf_len == 0) return true;
    uint32_t addr = STG_DATA_OFF + s_buf_page * STG_PAGE;
    for (uint32_t i = s_buf_len; i < STG_PAGE; i++) s_page[i] = 0xFF;
    if (esp_partition_erase_range(s_part, addr, STG_PAGE) != ESP_OK) return false;
    if (esp_partition_write(s_part, addr, s_page, STG_PAGE) != ESP_OK) return false;
    s_meta.data_bytes += s_buf_len;
    if (s_buf_page + 1 > s_meta.data_pages) s_meta.data_pages = s_buf_page + 1;
    s_buf_len = 0;
    s_buf_dirty = false;
    s_buf_page++;
    return true;
}

bool staging_begin(uint8_t pool, const void *hdr, uint32_t hdr_len) {
    if (!staging_init()) return false;
    if (hdr_len > STG_HDR_MAX) return false;
    lock();
    memset(&s_meta, 0, sizeof(s_meta));
    s_meta.state = STG_STATE_REC;
    s_meta.pool = pool;
    s_meta.hdr_len = hdr_len;
    if (hdr && hdr_len) memcpy(s_meta.hdr, hdr, hdr_len);
    s_buf_len = 0; s_buf_page = 0; s_buf_dirty = false;
    bool ok = meta_write();
    unlock();
    return ok;
}

bool staging_append(const void *data, uint32_t len) {
    if (!s_ready || s_meta.state != STG_STATE_REC || !data || !len) return false;
    lock();
    uint32_t cap = s_pages * STG_PAGE;
    if (s_meta.data_bytes + s_buf_len + len > cap) {
        unlock();
        return false;
    }
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0) {
        uint32_t room = STG_PAGE - s_buf_len;
        uint32_t take = len < room ? len : room;
        memcpy(s_page + s_buf_len, p, take);
        s_buf_len += take;
        p += take;
        len -= take;
        s_buf_dirty = true;
        if (s_buf_len == STG_PAGE) {
            if (!flush_page() || !meta_write()) {
                unlock();
                return false;
            }
        }
    }
    unlock();
    return true;
}

bool staging_flush(void) {
    if (!s_ready) return false;
    lock();
    bool ok = true;
    if (s_buf_dirty) {
        if (!flush_page()) ok = false;
    }
    if (ok) ok = meta_write();
    unlock();
    return ok;
}

bool staging_finish(void) {
    if (!s_ready) return false;
    lock();
    bool ok = true;
    if (s_buf_dirty && !flush_page()) ok = false;
    if (ok) {
        s_meta.state = STG_STATE_DONE;
        ok = meta_write();
    }
    unlock();
    return ok;
}

bool staging_clear(void) {
    if (!s_ready) return false;
    lock();
    memset(&s_meta, 0, sizeof(s_meta));
    s_meta.state = STG_STATE_EMPTY;
    s_buf_len = 0; s_buf_page = 0; s_buf_dirty = false;
    bool ok = meta_write();
    unlock();
    return ok;
}

bool staging_get_meta(stg_meta_t *out) {
    if (!s_ready || !out) return false;
    lock();
    *out = s_meta;
    unlock();
    return true;
}

bool staging_state(uint8_t *pool, uint16_t *state, uint32_t *bytes) {
    if (!s_ready) return false;
    lock();
    if (pool) *pool = s_meta.pool;
    if (state) *state = s_meta.state;
    if (bytes) *bytes = s_meta.data_bytes;
    unlock();
    return true;
}

bool staging_set_ext(uint32_t ext_off, uint32_t ext_bytes, uint32_t ext_blocks) {
    if (!s_ready) return false;
    lock();
    s_meta.ext_off = ext_off;
    s_meta.ext_bytes = ext_bytes;
    s_meta.ext_blocks = ext_blocks;
    bool ok = meta_write();
    unlock();
    return ok;
}

bool staging_set_aux(const uint32_t aux[4]) {
    if (!s_ready || !aux) return false;
    lock();
    memcpy(s_meta.aux, aux, sizeof(s_meta.aux));
    bool ok = meta_write();
    unlock();
    return ok;
}

bool staging_update_hdr(const void *hdr, uint32_t hdr_len) {
    if (!s_ready || !hdr || hdr_len > STG_HDR_MAX) return false;
    lock();
    s_meta.hdr_len = hdr_len;
    memcpy(s_meta.hdr, hdr, hdr_len);
    bool ok = meta_write();
    unlock();
    return ok;
}

bool staging_reset_data(void) {
    if (!s_ready) return false;
    lock();
    if (s_buf_dirty) {
        if (!flush_page()) { unlock(); return false; }
    }
    s_meta.data_bytes = 0;
    s_meta.data_pages = 0;
    s_buf_len = 0; s_buf_page = 0; s_buf_dirty = false;
    bool ok = meta_write();
    unlock();
    return ok;
}

bool staging_read(uint32_t off, void *buf, uint32_t len) {
    if (!s_ready || !s_part || !buf) return false;
    if (off + len > s_meta.data_bytes) return false;
    return esp_partition_read(s_part, STG_DATA_OFF + off, buf, (int)len) == ESP_OK;
}

bool staging_read_meta_at(uint32_t off, void *buf, uint32_t len) {
    if (!s_ready || !s_part || !buf) return false;
    return esp_partition_read(s_part, STG_DATA_OFF + off, buf, (int)len) == ESP_OK;
}
