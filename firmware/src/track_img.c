#include "track_img.h"
#include "extflash.h"
#include "storage_layout.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <math.h>
#include <string.h>
#include <stddef.h>

static const char *TAG = "trackimg";

#define SAT_MAGIC       0x54415452u   /* 'RTAT' header */
#define SAT_SB_MAGIC    0x52424932u   /* 'RBI2' region superblock */
#define SAT_VER         2
#define SAT_SLOTS       EXT_IMG_SLOTS
#define SAT_SLOT_SIZE   EXT_IMG_SLOT_SIZE
#define SAT_HDR_BYTES   256u
#define SAT_MAX_W       320
#define SAT_MAX_H       320
#define SAT_MAX_PIXELS  (SAT_MAX_W * SAT_MAX_H)

typedef struct {
    uint32_t magic;
    uint16_t ver;
    int16_t  track_slot;
    uint16_t w, h;
    uint32_t len;
    float    x0, y0, x1, y1;
    uint32_t hash;
} sat_hdr_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t slots;
    uint32_t slot_size;
    uint32_t capacity;
    uint32_t hash;
} sat_sb_t;

_Static_assert(sizeof(sat_hdr_t) <= SAT_HDR_BYTES, "satellite header too large");

static bool s_ready, s_store_ok;
static uint16_t *s_img;
static int s_img_slot = -2;
static int s_img_w, s_img_h;
static float s_x0, s_y0, s_x1, s_y1;
static uint8_t *s_pal;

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
    if (sb.magic != SAT_SB_MAGIC || sb.ver != SAT_VER) return false;
    if (sb.slots != SAT_SLOTS || sb.slot_size != SAT_SLOT_SIZE) return false;
    return sb.hash == fnv((const uint8_t *)&sb, (int)offsetof(sat_sb_t, hash));
}

static bool store_init(void) {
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
        sb.ver = SAT_VER;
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
    return h->magic == SAT_MAGIC && h->ver == SAT_VER &&
           h->track_slot >= 0 && h->w > 0 && h->h > 0 &&
           h->w <= SAT_MAX_W && h->h <= SAT_MAX_H &&
           h->len > 6 && h->len <= SAT_SLOT_SIZE - SAT_HDR_BYTES &&
           isfinite(h->x0) && isfinite(h->y0) &&
           isfinite(h->x1) && isfinite(h->y1) &&
           h->x1 > h->x0 && h->y1 > h->y0;
}

static bool read_hdr(int slot, sat_hdr_t *h) {
    if (!store_init() || slot < 0 || slot >= SAT_SLOTS) return false;
    return ext_flash_read(slot_off(slot), h, sizeof(*h)) && hdr_ok(h);
}

static int find_slot(int track_slot, bool create) {
    if (!store_init()) return -1;
    int empty = -1;
    for (int i = 0; i < SAT_SLOTS; i++) {
        sat_hdr_t h;
        if (!read_hdr(i, &h)) {
            if (empty < 0) empty = i;
            continue;
        }
        if (h.track_slot == track_slot) return i;
    }
    return create ? empty : -1;
}

static bool decode_pal16(const uint8_t *b, int len, uint16_t *out, int *ow, int *oh) {
    if (len < 6) return false;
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
    int n = w * h, k = 0;
    while (p < end && k < n) {
        uint8_t v = *p++;
        int run = (v >> 4) + 1;
        int col = v & 0x0F;
        if ((v >> 4) == 15) {
            if (p >= end) return false;
            run = 16 + (*p++);
        }
        uint16_t c = col < pc ? pal[col] : 0;
        if (k + run > n) run = n - k;
        for (int i = 0; i < run; i++) out[k++] = c;
    }
    if (k != n) return false;
    *ow = w;
    *oh = h;
    return true;
}

void track_img_invalidate(void) {
    s_img_slot = -2;
}

bool track_img_clear(int track_slot) {
    if (track_slot < 0) return false;
    if (!store_init()) return false;
    int slot = find_slot(track_slot, false);
    if (slot < 0) return true;
    if (!ext_flash_erase_sector(slot_off(slot)) || !ext_flash_flush()) return false;
    if (s_img_slot == track_slot) track_img_invalidate();
    ESP_LOGI(TAG, "cleared track=%d satellite slot=%d", track_slot, slot);
    return true;
}

bool track_img_reassign(int old_track_slot, int new_track_slot) {
    if (old_track_slot < 0 || new_track_slot < 0 ||
        old_track_slot == new_track_slot) return true;
    if (!store_init()) return false;
    int slot = find_slot(old_track_slot, false);
    if (slot < 0) return true;
    int dst = find_slot(new_track_slot, false);
    if (dst >= 0 && dst != slot) {
        if (!ext_flash_erase_sector(slot_off(dst))) return false;
    }
    sat_hdr_t hd;
    if (!read_hdr(slot, &hd)) return false;
    hd.track_slot = (int16_t)new_track_slot;
    if (!ext_flash_write(slot_off(slot), &hd, sizeof(hd)) || !ext_flash_flush()) return false;
    if (s_img_slot == old_track_slot || s_img_slot == new_track_slot)
        track_img_invalidate();
    ESP_LOGI(TAG, "reassigned satellite track %d -> %d", old_track_slot, new_track_slot);
    return true;
}

bool track_img_clear_all(void) {
    if (!store_init()) return false;
    bool ok = true;
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (!ext_flash_erase_sector(slot_off(i))) ok = false;
    }
    ext_flash_flush();
    track_img_invalidate();
    ESP_LOGI(TAG, "cleared all satellite slots ok=%d", ok);
    return ok;
}

bool track_img_save(int track_slot, const uint8_t *pal16, int len,
                    float x0, float y0, float x1, float y1) {
    if (!store_init() || !pal16 || len < 6 || track_slot < 0 ||
        len > (int)(SAT_SLOT_SIZE - SAT_HDR_BYTES) ||
        !isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1) ||
        x1 <= x0 || y1 <= y0) return false;
    int w = pal16[0] | (pal16[1] << 8);
    int h = pal16[2] | (pal16[3] << 8);
    int pc = pal16[4] | (pal16[5] << 8);
    if (w <= 0 || h <= 0 || w > SAT_MAX_W || h > SAT_MAX_H ||
        w * h > SAT_MAX_PIXELS || pc <= 0 || pc > 16) return false;
    int old_slot = find_slot(track_slot, false);
    int slot = -1;
    for (int i = 0; i < SAT_SLOTS; i++) {
        if (i == old_slot) continue;
        sat_hdr_t probe;
        if (!read_hdr(i, &probe)) { slot = i; break; }
    }
    if (slot < 0) slot = old_slot;
    if (slot < 0) { ESP_LOGW(TAG, "satellite store full"); return false; }
    sat_hdr_t hd;
    memset(&hd, 0, sizeof(hd));
    hd.magic = SAT_MAGIC;
    hd.ver = SAT_VER;
    hd.track_slot = (int16_t)track_slot;
    hd.w = (uint16_t)w;
    hd.h = (uint16_t)h;
    hd.len = (uint32_t)len;
    hd.x0 = x0; hd.y0 = y0; hd.x1 = x1; hd.y1 = y1;
    hd.hash = fnv(pal16, len);
    uint32_t base = slot_off(slot);
    if (!ext_flash_erase_sector(base)) return false;
    bool ok = ext_flash_write(base + SAT_HDR_BYTES, pal16, len) &&
              ext_flash_write(base, &hd, sizeof(hd)) &&
              ext_flash_flush();
    if (!ok) { ESP_LOGE(TAG, "save slot=%d failed", slot); return false; }
    if (old_slot >= 0 && old_slot != slot)
        ext_flash_erase_sector(slot_off(old_slot));
    ext_flash_flush();
    if (s_img_slot == track_slot) track_img_invalidate();
    ESP_LOGI(TAG, "saved track=%d slot=%d old=%d %dx%d len=%d",
             track_slot, slot, old_slot, w, h, len);
    return true;
}

bool track_img_prefetch(int track_slot) {
    const uint16_t *px = NULL;
    int w = 0, h = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool ok = track_img_get(track_slot, &px, &w, &h, &x0, &y0, &x1, &y1);
    if (ok) ESP_LOGI(TAG, "prefetched track=%d image %dx%d into PSRAM", track_slot, w, h);
    return ok;
}

bool track_img_info(int track_slot, int *w, int *h,
                    float *x0, float *y0, float *x1, float *y1) {
    int slot = find_slot(track_slot, false);
    sat_hdr_t hd;
    if (slot < 0 || !read_hdr(slot, &hd)) return false;
    if (w) *w = hd.w;
    if (h) *h = hd.h;
    if (x0) *x0 = hd.x0;
    if (y0) *y0 = hd.y0;
    if (x1) *x1 = hd.x1;
    if (y1) *y1 = hd.y1;
    return true;
}

bool track_img_get(int track_slot, const uint16_t **pixels, int *w, int *h,
                   float *x0, float *y0, float *x1, float *y1) {
    if (!pixels || track_slot < 0) return false;
    if (s_img_slot == track_slot) {
        *pixels = s_img; *w = s_img_w; *h = s_img_h;
        *x0 = s_x0; *y0 = s_y0; *x1 = s_x1; *y1 = s_y1;
        return true;
    }
    s_img_slot = -2;
    int slot = find_slot(track_slot, false);
    if (slot < 0) return false;
    sat_hdr_t hd;
    if (!read_hdr(slot, &hd)) return false;
    if (!s_img) {
        s_img = heap_caps_malloc(SAT_MAX_PIXELS * sizeof(uint16_t),
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_pal = heap_caps_malloc(SAT_SLOT_SIZE - SAT_HDR_BYTES,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_img || !s_pal) return false;
    if (!ext_flash_read(slot_off(slot) + SAT_HDR_BYTES, s_pal, (int)hd.len))
        return false;
    if (fnv(s_pal, (int)hd.len) != hd.hash) {
        ESP_LOGW(TAG, "hash mismatch track=%d", track_slot);
        return false;
    }
    int dw = 0, dh = 0;
    if (!decode_pal16(s_pal, (int)hd.len, s_img, &dw, &dh)) return false;
    s_img_w = dw; s_img_h = dh;
    s_x0 = hd.x0; s_y0 = hd.y0; s_x1 = hd.x1; s_y1 = hd.y1;
    s_img_slot = track_slot;
    *pixels = s_img; *w = s_img_w; *h = s_img_h;
    *x0 = s_x0; *y0 = s_y0; *x1 = s_x1; *y1 = s_y1;
    return true;
}
