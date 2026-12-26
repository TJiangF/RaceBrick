#include "track_img.h"
#include "extflash.h"
#include "storage_layout.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <math.h>
#include <string.h>
#include <stddef.h>

static const char *TAG = "trackimg";

#define SAT_MAGIC       0x54415452u   /* 'RTAT' header */
#define SAT_SB_MAGIC    0x52424932u   /* 'RBI2' region superblock */
#define SAT_VER         3u            /* v3 adds stable track UUID */
#define SAT_VER_LEGACY  2u            /* old slot-keyed headers */
#define SAT_SLOTS       EXT_IMG_SLOTS
#define SAT_SLOT_SIZE   EXT_IMG_SLOT_SIZE
#define SAT_HDR_BYTES   256u
#define SAT_MAX_W       320
#define SAT_MAX_H       320
#define SAT_MAX_PIXELS  (SAT_MAX_W * SAT_MAX_H)
#define IMG_CACHE_ENTRIES 16

typedef struct {
    uint32_t magic;
    uint16_t ver;
    int16_t  track_slot;
    uint16_t w, h;
    uint32_t len;
    float    x0, y0, x1, y1;
    uint32_t hash;
    rb_uuid_t track_uuid;
} sat_hdr_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    int16_t  track_slot;
    uint16_t w, h;
    uint32_t len;
    float    x0, y0, x1, y1;
    uint32_t hash;
} sat_hdr_v2_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t slots;
    uint32_t slot_size;
    uint32_t capacity;
    uint32_t hash;
} sat_sb_t;

typedef struct {
    bool valid;
    rb_uuid_t uuid;
    int track_slot;
    uint16_t *pixels;
    int w, h;
    float x0, y0, x1, y1;
    uint32_t used;
} img_cache_t;

_Static_assert(sizeof(sat_hdr_t) <= SAT_HDR_BYTES, "satellite header too large");
_Static_assert(sizeof(sat_hdr_v2_t) == 36, "legacy satellite header layout changed");

static bool s_ready, s_store_ok;
static uint32_t s_gen;
static SemaphoreHandle_t s_lock;
static sat_hdr_t s_idx[SAT_SLOTS];
static uint8_t s_idx_state[SAT_SLOTS];   /* 1 = valid, 2 = empty/invalid */
static bool s_idx_loaded;
static uint16_t *s_pal_scratch;
static img_cache_t s_cache[IMG_CACHE_ENTRIES];
static uint32_t s_cache_tick;

static void lock(void) {
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}
static void unlock(void) {
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
}

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static uint32_t slot_off(int slot) {
    return EXT_IMG_BASE + EXT_IMG_SB_SIZE + (uint32_t)slot * SAT_SLOT_SIZE;
}

static bool sb_valid(void) {
    sat_sb_t sb;
    if (!ext_flash_read(EXT_IMG_BASE, &sb, sizeof(sb))) return false;
    if (sb.magic != SAT_SB_MAGIC || sb.ver != SAT_VER_LEGACY) return false; /* SB stays v2 */
    if (sb.slots != SAT_SLOTS || sb.slot_size != SAT_SLOT_SIZE) return false;
    return sb.hash == fnv((const uint8_t *)&sb, (int)offsetof(sat_sb_t, hash));
}

/* Header magic/version stay readable across SAT_VER bumps; the region SB is
 * independent and remains at SAT_VER_LEGACY. */
static bool store_init_locked(void) {
    if (s_ready) return s_store_ok;
    s_ready = true;
    if (!storage_layout_init()) {
        ESP_LOGW(TAG, "external storage unavailable; satellite images disabled");
        s_store_ok = false;
        return false;
    }
    if (!sb_valid()) {
        sat_sb_t sb;
        memset(&sb, 0, sizeof(sb));
        sb.magic = SAT_SB_MAGIC;
        sb.ver = SAT_VER_LEGACY;
        sb.slots = SAT_SLOTS;
        sb.slot_size = SAT_SLOT_SIZE;
        sb.capacity = SAT_SLOTS * SAT_SLOT_SIZE;
        sb.hash = fnv((const uint8_t *)&sb, (int)offsetof(sat_sb_t, hash));
        uint8_t buf[512];
        memset(buf, 0xFF, sizeof(buf));
        memcpy(buf, &sb, sizeof(sb));
        if (!ext_flash_erase_sector(EXT_IMG_BASE) ||
            !ext_flash_write(EXT_IMG_BASE, buf, sizeof(buf)) || !ext_flash_flush()) {
            ESP_LOGE(TAG, "image region init failed");
            s_store_ok = false;
            return false;
        }
        ESP_LOGI(TAG, "formatted satellite image store: %d x %u KiB in racing area",
                 SAT_SLOTS, (unsigned)(SAT_SLOT_SIZE / 1024));
    }
    s_store_ok = true;
    return true;
}

static bool hdr_ok(const sat_hdr_t *h) {
    return h->magic == SAT_MAGIC &&
           (h->ver == SAT_VER || h->ver == SAT_VER_LEGACY) &&
           h->track_slot >= 0 && h->w > 0 && h->h > 0 &&
           h->w <= SAT_MAX_W && h->h <= SAT_MAX_H &&
           h->len > 6 && h->len <= SAT_SLOT_SIZE - SAT_HDR_BYTES &&
           isfinite(h->x0) && isfinite(h->y0) &&
           isfinite(h->x1) && isfinite(h->y1) &&
           h->x1 > h->x0 && h->y1 > h->y0;
}

static bool parse_hdr_buf(const uint8_t *buf, int buflen, sat_hdr_t *out) {
    if (!buf || !out || buflen < 6) return false;
    uint32_t magic;
    uint16_t ver;
    memcpy(&magic, buf, sizeof(magic));
    memcpy(&ver, buf + 4, sizeof(ver));
    if (magic != SAT_MAGIC) return false;
    if (ver == SAT_VER) {
        if (buflen < (int)sizeof(sat_hdr_t)) return false;
        memcpy(out, buf, sizeof(*out));
        return out->ver == SAT_VER && hdr_ok(out);
    }
    if (ver == SAT_VER_LEGACY) {
        sat_hdr_v2_t old;
        if (buflen < (int)sizeof(old)) return false;
        memcpy(&old, buf, sizeof(old));
        memset(out, 0, sizeof(*out));
        out->magic = old.magic;
        out->ver = SAT_VER_LEGACY;
        out->track_slot = old.track_slot;
        out->w = old.w; out->h = old.h;
        out->len = old.len;
        out->x0 = old.x0; out->y0 = old.y0; out->x1 = old.x1; out->y1 = old.y1;
        out->hash = old.hash;
        rb_uuid_clear(&out->track_uuid);
        return hdr_ok(out);
    }
    return false;
}

static void idx_ensure_locked(void) {
    if (s_idx_loaded) return;
    for (int i = 0; i < SAT_SLOTS; i++) {
        uint8_t raw[sizeof(sat_hdr_t)];
        sat_hdr_t h;
        s_idx_state[i] = 2;
        memset(&h, 0, sizeof(h));
        if (ext_flash_read(slot_off(i), raw, sizeof(raw)) &&
            parse_hdr_buf(raw, (int)sizeof(raw), &h)) {
            s_idx[i] = h;
            s_idx_state[i] = 1;
        }
    }
    s_idx_loaded = true;
}

/* Find the physical satellite slot for a track (UUID primary, legacy slot
 * fallback).  Returns header copy in out when requested. */
static int idx_find_phys_locked(int track_slot, const rb_uuid_t *uuid, sat_hdr_t *out) {
    idx_ensure_locked();
    bool want_uuid = uuid && !rb_uuid_is_zero(uuid);
    if (want_uuid) {
        int first = -1;
        for (int i = 0; i < SAT_SLOTS; i++) {
            if (s_idx_state[i] != 1) continue;
            const sat_hdr_t *h = &s_idx[i];
            if (h->ver != SAT_VER || rb_uuid_is_zero(&h->track_uuid)) continue;
            if (!rb_uuid_equal(&h->track_uuid, uuid)) continue;
            if (h->track_slot == track_slot) {
                if (out) *out = *h;
                return i;
            }
            if (first < 0) first = i;
        }
        if (first >= 0) {
            if (out) *out = s_idx[first];
            return first;
        }
        /* legacy zero-UUID image originally bound by store slot */
        for (int i = 0; i < SAT_SLOTS; i++) {
            if (s_idx_state[i] != 1) continue;
            const sat_hdr_t *h = &s_idx[i];
            if (!rb_uuid_is_zero(&h->track_uuid)) continue;
            if (h->track_slot == track_slot) {
                if (out) *out = *h;
                return i;
            }
        }
        return -1;
    }
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (s_idx_state[i] != 1) continue;
        if (s_idx[i].track_slot == track_slot) {
            if (out) *out = s_idx[i];
            return i;
        }
    }
    return -1;
}

/* ---------------- multi-track PSRAM decode cache ---------------- */
static bool cache_entry_match(const img_cache_t *e, int track_slot,
                              const rb_uuid_t *uuid) {
    if (!e || !e->valid) return false;
    bool want_uuid = uuid && !rb_uuid_is_zero(uuid);
    if (want_uuid) {
        if (!rb_uuid_is_zero(&e->uuid))
            return rb_uuid_equal(&e->uuid, uuid);
        return e->track_slot == track_slot;   /* legacy slot-keyed image */
    }
    return e->track_slot == track_slot;
}

static img_cache_t *cache_find_locked(int track_slot, const rb_uuid_t *uuid) {
    for (int i = 0; i < IMG_CACHE_ENTRIES; i++) {
        if (cache_entry_match(&s_cache[i], track_slot, uuid)) {
            s_cache[i].used = ++s_cache_tick;
            return &s_cache[i];
        }
    }
    return NULL;
}

static void cache_remove_locked(int track_slot, const rb_uuid_t *uuid) {
    for (int i = 0; i < IMG_CACHE_ENTRIES; i++) {
        if (!s_cache[i].valid) continue;
        bool match = cache_entry_match(&s_cache[i], track_slot, uuid);
        bool want_uuid = uuid && !rb_uuid_is_zero(uuid);
        if (!match && want_uuid && rb_uuid_is_zero(&s_cache[i].uuid) &&
            s_cache[i].track_slot == track_slot)
            match = true;
        if (!match) continue;
        free(s_cache[i].pixels);
        s_cache[i].pixels = NULL;
        s_cache[i].valid = false;
    }
}

static void cache_remove_legacy_slot_locked(int track_slot) {
    for (int i = 0; i < IMG_CACHE_ENTRIES; i++) {
        img_cache_t *e = &s_cache[i];
        if (!e->valid || !rb_uuid_is_zero(&e->uuid)) continue;
        if (e->track_slot != track_slot) continue;
        free(e->pixels);
        e->pixels = NULL;
        e->valid = false;
    }
}

static void cache_clear_locked(void) {
    for (int i = 0; i < IMG_CACHE_ENTRIES; i++) {
        free(s_cache[i].pixels);
        s_cache[i].pixels = NULL;
        s_cache[i].valid = false;
    }
}

static img_cache_t *cache_put_locked(int track_slot, const rb_uuid_t *hdr_uuid,
                                     uint16_t *pixels, int w, int h,
                                     float x0, float y0, float x1, float y1) {
    img_cache_t *dst = NULL;
    for (int i = 0; i < IMG_CACHE_ENTRIES; i++) {
        if (!s_cache[i].valid) { dst = &s_cache[i]; break; }
    }
    if (!dst) {
        uint32_t oldest = 0xFFFFFFFFu;
        for (int i = 0; i < IMG_CACHE_ENTRIES; i++) {
            if (s_cache[i].used < oldest) { oldest = s_cache[i].used; dst = &s_cache[i]; }
        }
    }
    if (!dst) return NULL;
    free(dst->pixels);
    memset(dst, 0, sizeof(*dst));
    dst->valid = true;
    if (hdr_uuid) dst->uuid = *hdr_uuid; else rb_uuid_clear(&dst->uuid);
    dst->track_slot = track_slot;
    dst->pixels = pixels;
    dst->w = w; dst->h = h;
    dst->x0 = x0; dst->y0 = y0; dst->x1 = x1; dst->y1 = y1;
    dst->used = ++s_cache_tick;
    return dst;
}

static bool decode_pal16(const uint8_t *b, int len, uint16_t **out_px,
                         int *ow, int *oh) {
    if (!b || len < 6 || !out_px) return false;
    int w = b[0] | (b[1] << 8);
    int h = b[2] | (b[3] << 8);
    int pc = b[4] | (b[5] << 8);
    if (w <= 0 || h <= 0 || w > SAT_MAX_W || h > SAT_MAX_H ||
        w * h > SAT_MAX_PIXELS || pc <= 0 || pc > 16) return false;
    const uint8_t *p = b + 6, *end = b + len;
    if (p + pc * 2 > end) return false;
    uint16_t pal[16];
    for (int i = 0; i < pc; i++) {
        pal[i] = (uint16_t)(p[0] | (p[1] << 8));
        p += 2;
    }
    size_t npix = (size_t)w * (size_t)h;
    uint16_t *px = (uint16_t *)heap_caps_malloc(npix * sizeof(uint16_t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!px) return false;
    int n = w * h, k = 0;
    while (p < end && k < n) {
        uint8_t v = *p++;
        int run = (v >> 4) + 1;
        int col = v & 0x0F;
        if ((v >> 4) == 15) {
            if (p >= end) { free(px); return false; }
            run = 16 + (*p++);
        }
        uint16_t c = col < pc ? pal[col] : 0;
        if (k + run > n) run = n - k;
        for (int i = 0; i < run; i++) px[k++] = c;
    }
    if (k != n) { free(px); return false; }
    *out_px = px;
    *ow = w;
    *oh = h;
    return true;
}

/* ---------------- public API ---------------- */
uint32_t track_img_generation(void) { return s_gen; }

void track_img_invalidate(void) {
    lock();
    cache_clear_locked();
    unlock();
}

bool track_img_clear_legacy_slot(int track_slot) {
    if (track_slot < 0) return false;
    lock();
    if (!store_init_locked()) { unlock(); return false; }
    idx_ensure_locked();
    bool any = false;
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (s_idx_state[i] != 1) continue;
        if (!rb_uuid_is_zero(&s_idx[i].track_uuid)) continue;
        if (s_idx[i].track_slot != track_slot) continue;
        if (!ext_flash_erase_sector(slot_off(i))) { unlock(); return false; }
        s_idx_state[i] = 2;
        any = true;
    }
    if (any) { ext_flash_flush(); s_gen++; }
    cache_remove_legacy_slot_locked(track_slot);
    unlock();
    if (any) ESP_LOGI(TAG, "cleared legacy satellite image track=%d", track_slot);
    return true;
}

bool track_img_clear_for(int track_slot, const rb_uuid_t *uuid) {
    lock();
    if (!store_init_locked()) { unlock(); return false; }
    idx_ensure_locked();
    bool want_uuid = uuid && !rb_uuid_is_zero(uuid);
    bool any = false;
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (s_idx_state[i] != 1) continue;
        const sat_hdr_t *h = &s_idx[i];
        bool match = false;
        if (want_uuid) {
            if (!rb_uuid_is_zero(&h->track_uuid) &&
                rb_uuid_equal(&h->track_uuid, uuid))
                match = true;
            else if (rb_uuid_is_zero(&h->track_uuid) &&
                     h->track_slot == track_slot)
                match = true;
        } else {
            if (h->track_slot == track_slot) match = true;
        }
        if (!match) continue;
        if (!ext_flash_erase_sector(slot_off(i))) { unlock(); return false; }
        s_idx_state[i] = 2;
        any = true;
    }
    if (any) { ext_flash_flush(); s_gen++; }
    cache_remove_locked(track_slot, uuid);
    unlock();
    if (any) ESP_LOGI(TAG, "cleared satellite track=%d uuid_bound=%d",
                      track_slot, want_uuid ? 1 : 0);
    return true;
}

bool track_img_clear(int track_slot) {
    if (track_slot < 0) return false;
    return track_img_clear_for(track_slot, NULL);
}

static bool reassign_locked(const rb_uuid_t *uuid, int old_track_slot,
                            int new_track_slot) {
    if (new_track_slot < 0) return true;
    if (old_track_slot == new_track_slot) return true;
    if (!store_init_locked()) return false;
    idx_ensure_locked();
    bool want_uuid = uuid && !rb_uuid_is_zero(uuid);
    if (want_uuid) {
        sat_hdr_t hd;
        int phys = idx_find_phys_locked(old_track_slot, uuid, &hd);
        if (phys < 0) return true;   /* no image to move */
        if (hd.ver == SAT_VER && hd.track_slot == new_track_slot &&
            rb_uuid_equal(&hd.track_uuid, uuid))
            return true;
        sat_hdr_t nh = hd;
        nh.magic = SAT_MAGIC;
        nh.ver = SAT_VER;
        nh.track_slot = (int16_t)new_track_slot;
        nh.track_uuid = *uuid;
        if (!ext_flash_write(slot_off(phys), &nh, sizeof(nh)) ||
            !ext_flash_flush())
            return false;
        s_idx[phys] = nh;
        s_idx_state[phys] = 1;
        s_gen++;
        cache_remove_locked(old_track_slot, uuid);
        cache_remove_locked(new_track_slot, uuid);
        ESP_LOGI(TAG, "reassigned satellite uuid track %d -> %d (slot %d)",
                 old_track_slot, new_track_slot, phys);
        return true;
    }
    /* legacy slot-only wrapper */
    int phys = -1;
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (s_idx_state[i] == 1 && s_idx[i].track_slot == old_track_slot) {
            phys = i; break;
        }
    }
    if (phys < 0) return true;
    sat_hdr_t nh = s_idx[phys];
    nh.track_slot = (int16_t)new_track_slot;
    if (!ext_flash_write(slot_off(phys), &nh, sizeof(nh)) ||
        !ext_flash_flush())
        return false;
    s_idx[phys] = nh;
    s_gen++;
    cache_remove_locked(old_track_slot, NULL);
    cache_remove_locked(new_track_slot, NULL);
    ESP_LOGI(TAG, "reassigned satellite track %d -> %d (slot %d)",
             old_track_slot, new_track_slot, phys);
    return true;
}

bool track_img_reassign(int old_track_slot, int new_track_slot) {
    if (old_track_slot < 0 || new_track_slot < 0 ||
        old_track_slot == new_track_slot) return true;
    lock();
    bool ok = reassign_locked(NULL, old_track_slot, new_track_slot);
    unlock();
    return ok;
}

bool track_img_reassign_for(const rb_uuid_t *uuid,
                            int old_track_slot, int new_track_slot) {
    if (old_track_slot < 0 || new_track_slot < 0 ||
        old_track_slot == new_track_slot) return true;
    lock();
    bool ok = reassign_locked(uuid, old_track_slot, new_track_slot);
    unlock();
    return ok;
}

bool track_img_clear_all(void) {
    lock();
    if (!store_init_locked()) { unlock(); return false; }
    idx_ensure_locked();
    bool ok = true;
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (!ext_flash_erase_sector(slot_off(i))) ok = false;
        s_idx_state[i] = 2;
    }
    ext_flash_flush();
    cache_clear_locked();
    s_gen++;
    unlock();
    ESP_LOGI(TAG, "cleared all satellite slots ok=%d", ok);
    return ok;
}

static bool save_locked(int track_slot, const rb_uuid_t *uuid,
                        const uint8_t *pal16, int len,
                        float x0, float y0, float x1, float y1) {
    if (!pal16 || len < 6 || track_slot < 0 ||
        len > (int)(SAT_SLOT_SIZE - SAT_HDR_BYTES) ||
        !isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1) ||
        x1 <= x0 || y1 <= y0) return false;
    int w = pal16[0] | (pal16[1] << 8);
    int h = pal16[2] | (pal16[3] << 8);
    int pc = pal16[4] | (pal16[5] << 8);
    if (w <= 0 || h <= 0 || w > SAT_MAX_W || h > SAT_MAX_H ||
        w * h > SAT_MAX_PIXELS || pc <= 0 || pc > 16) return false;
    if (!store_init_locked()) return false;
    idx_ensure_locked();
    int old_slot = idx_find_phys_locked(track_slot, uuid, NULL);
    int slot = -1;
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (i == old_slot) continue;
        if (s_idx_state[i] != 1) { slot = i; break; }
    }
    if (slot < 0) slot = old_slot;
    if (slot < 0) { ESP_LOGW(TAG, "satellite store full"); return false; }
    sat_hdr_t hd;
    memset(&hd, 0, sizeof(hd));
    hd.magic = SAT_MAGIC;
    hd.ver = SAT_VER;
    hd.track_slot = (int16_t)track_slot;
    if (uuid) hd.track_uuid = *uuid; else rb_uuid_clear(&hd.track_uuid);
    hd.w = (uint16_t)w;
    hd.h = (uint16_t)h;
    hd.len = (uint32_t)len;
    hd.x0 = x0; hd.y0 = y0; hd.x1 = x1; hd.y1 = y1;
    hd.hash = fnv(pal16, len);
    uint32_t base = slot_off(slot);
    if (!ext_flash_erase_sector(base) ||
        !ext_flash_write(base + SAT_HDR_BYTES, pal16, len) ||
        !ext_flash_write(base, &hd, sizeof(hd)) ||
        !ext_flash_flush()) {
        ESP_LOGE(TAG, "save slot=%d failed", slot);
        return false;
    }
    s_idx[slot] = hd;
    s_idx_state[slot] = 1;
    s_gen++;
    if (old_slot >= 0 && old_slot != slot) {
        if (ext_flash_erase_sector(slot_off(old_slot))) {
            s_idx_state[old_slot] = 2;
            ext_flash_flush();
        }
    }
    cache_remove_locked(track_slot, uuid);
    ESP_LOGI(TAG, "saved track=%d uuid_bound=%d slot=%d old=%d %dx%d len=%d",
             track_slot, (uuid && !rb_uuid_is_zero(uuid)) ? 1 : 0,
             slot, old_slot, w, h, len);
    return true;
}

bool track_img_save_for(int track_slot, const rb_uuid_t *uuid,
                        const uint8_t *pal16, int len,
                        float x0, float y0, float x1, float y1) {
    lock();
    bool ok = save_locked(track_slot, uuid, pal16, len, x0, y0, x1, y1);
    unlock();
    return ok;
}

bool track_img_save(int track_slot, const uint8_t *pal16, int len,
                    float x0, float y0, float x1, float y1) {
    return track_img_save_for(track_slot, NULL, pal16, len, x0, y0, x1, y1);
}

bool track_img_info_for(int track_slot, const rb_uuid_t *uuid,
                        int *w, int *h,
                        float *x0, float *y0, float *x1, float *y1) {
    if (track_slot < 0) return false;
    lock();
    if (!store_init_locked()) { unlock(); return false; }
    sat_hdr_t hd;
    int slot = idx_find_phys_locked(track_slot, uuid, &hd);
    unlock();
    if (slot < 0) return false;
    if (w) *w = hd.w;
    if (h) *h = hd.h;
    if (x0) *x0 = hd.x0;
    if (y0) *y0 = hd.y0;
    if (x1) *x1 = hd.x1;
    if (y1) *y1 = hd.y1;
    return true;
}

bool track_img_info(int track_slot, int *w, int *h,
                    float *x0, float *y0, float *x1, float *y1) {
    return track_img_info_for(track_slot, NULL, w, h, x0, y0, x1, y1);
}

bool track_img_get_for(int track_slot, const rb_uuid_t *uuid,
                       const uint16_t **pixels, int *w, int *h,
                       float *x0, float *y0, float *x1, float *y1) {
    if (!pixels || track_slot < 0) return false;
    lock();
    if (!store_init_locked()) { unlock(); return false; }
    img_cache_t *e = cache_find_locked(track_slot, uuid);
    if (!e) {
        sat_hdr_t hd;
        int slot = idx_find_phys_locked(track_slot, uuid, &hd);
        if (slot < 0) { unlock(); return false; }
        int max_pal = (int)(SAT_SLOT_SIZE - SAT_HDR_BYTES);
        if (!s_pal_scratch)
            s_pal_scratch = (uint16_t *)heap_caps_malloc(
                SAT_SLOT_SIZE - SAT_HDR_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_pal_scratch || hd.len > (uint32_t)max_pal) { unlock(); return false; }
        if (!ext_flash_read(slot_off(slot) + SAT_HDR_BYTES, s_pal_scratch,
                            (int)hd.len) ||
            fnv((const uint8_t *)s_pal_scratch, (int)hd.len) != hd.hash) {
            ESP_LOGW(TAG, "hash/read mismatch track=%d", track_slot);
            unlock();
            return false;
        }
        uint16_t *px = NULL;
        int dw = 0, dh = 0;
        if (!decode_pal16((const uint8_t *)s_pal_scratch, (int)hd.len,
                          &px, &dw, &dh) ||
            dw != hd.w || dh != hd.h) {
            free(px);
            unlock();
            return false;
        }
        e = cache_put_locked(track_slot, &hd.track_uuid, px, dw, dh,
                             hd.x0, hd.y0, hd.x1, hd.y1);
        if (!e) { free(px); unlock(); return false; }
    }
    *pixels = e->pixels;
    *w = e->w; *h = e->h;
    *x0 = e->x0; *y0 = e->y0; *x1 = e->x1; *y1 = e->y1;
    unlock();
    return true;
}

bool track_img_get(int track_slot, const uint16_t **pixels, int *w, int *h,
                   float *x0, float *y0, float *x1, float *y1) {
    return track_img_get_for(track_slot, NULL, pixels, w, h, x0, y0, x1, y1);
}

bool track_img_prefetch_for(int track_slot, const rb_uuid_t *uuid) {
    const uint16_t *px = NULL;
    int w = 0, h = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool ok = track_img_get_for(track_slot, uuid, &px, &w, &h, &x0, &y0, &x1, &y1);
    if (ok) ESP_LOGI(TAG, "prefetched track=%d image %dx%d into PSRAM", track_slot, w, h);
    return ok;
}

bool track_img_prefetch(int track_slot) {
    return track_img_prefetch_for(track_slot, NULL);
}
