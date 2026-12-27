#include "tstore.h"
#include "extflash.h"
#include "storage_layout.h"
#include "rb_uuid.h"
#include "race_store.h"
#include "track_img.h"
#include <string.h>
#include <math.h>
#include <stddef.h>
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "tstore";

#define TSTORE_MAGIC 0x52425432u   /* 'RBT2' superblock */
#define TSTORE_VER   2u
#define TDIR_MAGIC   0x54444952u   /* 'TDIR' valid directory entry */
#define TSTORE_SLOT  EXT_TRACK_SLOT_SIZE

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t slots;
    uint32_t data_off;
    uint32_t dir_off;
    uint32_t slot_size;
    uint32_t hash;
} tsb_t;

typedef struct {
    uint32_t magic;
    rb_uuid_t id;
    uint32_t revision;
    uint16_t slot;
    uint16_t flags;
    uint32_t hash;
} tdir_ent_t;

_Static_assert(sizeof(tdir_ent_t) == 32, "track directory entry must be 32 bytes");

/* ---------------- on-flash track record formats ---------------- */
typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t N;
    uint8_t  vehicle, nsec, flags, hasBest;
    char     name[8];
    float    lengthM, lapTarget, start_hdg, line_hdg, best;
    double   glat0, glon0, line_lat, line_lon;
    float    nscale, nox, noy;
    float    sections[MAX_SECTIONS];
    pt_t     points[TRK_N_LEGACY];
    uint32_t hash;
} ts_rec_v1_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t N;
    uint8_t  vehicle, nsec, flags, hasBest;
    char     name[48];
    float    lengthM, widthM, lapTarget, start_hdg, line_hdg, best;
    double   glat0, glon0, line_lat, line_lon;
    float    nscale, nox, noy;
    float    sections[MAX_SECTIONS];
    pt_t     points[TRK_N_LEGACY];
    uint32_t hash;
} ts_rec_v2_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t N;
    uint8_t  vehicle, nsec, flags, hasBest;
    char     name[48];
    float    lengthM, widthM, lapTarget, start_hdg, line_hdg, best, start_offset;
    double   glat0, glon0, line_lat, line_lon;
    float    nscale, nox, noy;
    float    sections[MAX_SECTIONS];
    pt_t     points[TRK_N_LEGACY];
    uint32_t hash;
} ts_rec_v3_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t N;
    uint8_t  vehicle, nsec, flags, hasBest;
    char     name[48];
    float    lengthM, widthM, lapTarget, start_hdg, line_hdg, best, start_offset, start_width;
    double   glat0, glon0, line_lat, line_lon;
    float    nscale, nox, noy;
    float    sections[MAX_SECTIONS];
    pt_t     points[TRK_N_LEGACY];
    uint32_t hash;
} ts_rec_v4_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t N;
    uint8_t  vehicle, nsec, flags, hasBest;
    char     name[48];
    float    lengthM, widthM, lapTarget, start_hdg, line_hdg, best, start_offset, start_width;
    double   glat0, glon0, line_lat, line_lon;
    float    nscale, nox, noy;
    float    sections[MAX_SECTIONS];
    pt_t     points[TRK_N];
    uint32_t hash;
    rb_uuid_t track_id;
    rb_uuid_t revision_id;
    rb_uuid_t parent_revision_id;
    uint32_t revision;
    uint32_t hash5;
} ts_rec_t;

typedef struct {
    rb_uuid_t id;
    uint16_t slot;
    uint32_t revision;
} track_head_t;

typedef struct {
    int slot;
    uint32_t revision;
} track_rev_ref_t;

static ts_rec_t s_rec;
static int s_count;
static int s_cap;
static bool s_ext;
static uint8_t s_used[(EXT_TRACK_ENTRIES + 7) / 8];
static track_head_t *s_heads;
static int s_nheads;
static const esp_partition_t *s_part;
static SemaphoreHandle_t s_lock;
static uint32_t s_data_off = EXT_TRACK_DATA_OFF;

_Static_assert(sizeof(ts_rec_t) <= TSTORE_SLOT, "ts_rec_t exceeds a slot");
_Static_assert(sizeof(ts_rec_t) % 4 == 0, "ts_rec_t must be 4-byte aligned");

static void tstore_lock(void) {
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}
static void tstore_unlock(void) {
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
}

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static uint32_t sb_hash(const tsb_t *s) {
    return fnv((const uint8_t *)s, (int)offsetof(tsb_t, hash));
}
static uint32_t dir_hash(const tdir_ent_t *e) {
    return fnv((const uint8_t *)e, (int)offsetof(tdir_ent_t, hash));
}

static uint32_t slot_off(int slot) {
    return s_data_off + (uint32_t)slot * TSTORE_SLOT;
}

/* ---------------- generic region IO (external or internal storage) ---------------- */
static bool region_read(uint32_t off, void *buf, int n) {
    if (s_ext) return ext_flash_read(off, buf, n);
    return esp_partition_read(s_part, off, buf, n) == ESP_OK;
}
static bool region_write(uint32_t off, const void *buf, int n) {
    if (s_ext) {
        bool ok = ext_flash_write(off, buf, n);
        if (ok) ext_flash_flush();
        return ok;
    }
    return esp_partition_write(s_part, off, buf, n) == ESP_OK;
}
static bool region_erase(uint32_t off, uint32_t len) {
    if (s_ext) {
        for (uint32_t p = off; p < off + len; p += 4096)
            if (!ext_flash_erase_sector(p)) return false;
        return true;
    }
    return esp_partition_erase_range(s_part, off, len) == ESP_OK;
}

static bool write_sb(void) {
    tsb_t s;
    memset(&s, 0, sizeof(s));
    s.magic = TSTORE_MAGIC;
    s.ver = TSTORE_VER;
    s.slots = (uint32_t)s_cap;
    s.data_off = s_data_off;
    s.dir_off = EXT_TRACK_DIR_OFF;
    s.slot_size = TSTORE_SLOT;
    s.hash = sb_hash(&s);
    uint8_t buf[4096];
    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &s, sizeof(s));
    if (!region_erase(EXT_TRACK_BASE, 4096)) return false;
    return region_write(EXT_TRACK_BASE, buf, 4096);
}

static bool read_sb(tsb_t *s) {
    if (!region_read(EXT_TRACK_BASE, s, sizeof(*s))) return false;
    if (s->magic != TSTORE_MAGIC || s->ver != TSTORE_VER) return false;
    if (s->slots != (uint32_t)s_cap || s->data_off != s_data_off ||
        s->dir_off != EXT_TRACK_DIR_OFF || s->slot_size != TSTORE_SLOT) return false;
    return s->hash == sb_hash(s);
}

static bool dir_write_entry(int slot, const tdir_ent_t *e) {
    uint32_t off = EXT_TRACK_DIR_OFF + (uint32_t)slot * sizeof(tdir_ent_t);
    tdir_ent_t w = *e;
    if (e->magic == TDIR_MAGIC) w.hash = dir_hash(&w);
    if (s_ext) return region_write(off, &w, (int)sizeof(w));
    /* internal NOR: read-modify-erase-write 4 KiB page */
    uint32_t page = off & ~0xFFFu;
    uint32_t in = off & 0xFFFu;
    static uint8_t buf[4096];
    if (!region_read(page, buf, 4096)) return false;
    memcpy(buf + in, &w, sizeof(w));
    if (esp_partition_erase_range(s_part, page, 4096) != ESP_OK) return false;
    return esp_partition_write(s_part, page, buf, 4096) == ESP_OK;
}

static bool dir_read_entry(int slot, tdir_ent_t *e) {
    uint32_t off = EXT_TRACK_DIR_OFF + (uint32_t)slot * sizeof(tdir_ent_t);
    if (!region_read(off, e, sizeof(*e))) return false;
    if (e->magic != TDIR_MAGIC || e->slot != (uint16_t)slot || e->revision == 0) return false;
    return e->hash == dir_hash(e);
}

static bool dir_clear_entry(int slot) {
    tdir_ent_t e;
    memset(&e, 0, sizeof(e));
    return dir_write_entry(slot, &e);
}

static bool read_slot(int slot) {
    if (slot < 0 || slot >= s_cap) return false;
    return region_read(slot_off(slot), &s_rec, (int)sizeof(s_rec));
}

static bool write_slot(int slot) {
    if (slot < 0 || slot >= s_cap) return false;
    if (!region_erase(slot_off(slot), 4096)) return false;
    return region_write(slot_off(slot), &s_rec, (int)sizeof(s_rec));
}

static bool slot_used(int slot) {
    return slot >= 0 && slot < s_cap && (s_used[slot >> 3] & (1u << (slot & 7)));
}
static void set_used(int slot, bool used) {
    if (slot < 0 || slot >= s_cap) return;
    if (used) s_used[slot >> 3] |= (uint8_t)(1u << (slot & 7));
    else s_used[slot >> 3] &= (uint8_t)~(1u << (slot & 7));
}

static bool rec_valid(void) {
    if (s_rec.magic != 0x52425452u) return false; /* 'RBTR' record magic */
    if (s_rec.ver >= 1 && s_rec.ver <= 4) {
        if (s_rec.N != TRK_N_LEGACY) return false;
    } else if (s_rec.N != TRK_N) return false;
    if (s_rec.ver == 1) {
        const ts_rec_v1_t *v = (const ts_rec_v1_t *)&s_rec;
        return fnv((const uint8_t *)v, (int)offsetof(ts_rec_v1_t, hash)) == v->hash;
    }
    if (s_rec.ver == 2) {
        const ts_rec_v2_t *v = (const ts_rec_v2_t *)&s_rec;
        return fnv((const uint8_t *)v, (int)offsetof(ts_rec_v2_t, hash)) == v->hash;
    }
    if (s_rec.ver == 3) {
        const ts_rec_v3_t *v = (const ts_rec_v3_t *)&s_rec;
        return fnv((const uint8_t *)v, (int)offsetof(ts_rec_v3_t, hash)) == v->hash;
    }
    if (s_rec.ver == 4) {
        const ts_rec_v4_t *v = (const ts_rec_v4_t *)&s_rec;
        return fnv((const uint8_t *)v, (int)offsetof(ts_rec_v4_t, hash)) == v->hash;
    }
    if (s_rec.ver != 5) return false;
    return fnv((const uint8_t *)&s_rec, (int)offsetof(ts_rec_t, hash5)) == s_rec.hash5;
}

static void head_add(const rb_uuid_t *id, uint32_t revision, int slot) {
    if (!id || rb_uuid_is_zero(id) || revision == 0 || !s_heads) return;
    for (int i = 0; i < s_nheads; i++) {
        if (rb_uuid_equal(&s_heads[i].id, id)) {
            if (revision > s_heads[i].revision) {
                s_heads[i].slot = (uint16_t)slot;
                s_heads[i].revision = revision;
            }
            return;
        }
    }
    if (s_nheads >= (int)EXT_TRACK_ENTRIES) return;
    s_heads[s_nheads].id = *id;
    s_heads[s_nheads].slot = (uint16_t)slot;
    s_heads[s_nheads].revision = revision;
    s_nheads++;
}

static void head_remove_slot(int slot) {
    for (int i = 0; i < s_nheads; i++) {
        if (s_heads[i].slot == (uint16_t)slot) {
            s_heads[i] = s_heads[s_nheads - 1];
            s_nheads--;
            return;
        }
    }
}

static bool ext_available(void) {
    if (!storage_layout_init()) return false;
    uint8_t id[3] = {0};
    return ext_flash_probe(id) && ((id[0] | id[1] | id[2]) != 0);
}

static bool format_region(void) {
    s_cap = EXT_TRACK_MAX_SLOTS;
    if (!write_sb()) return false;
    /* clear directory (all entries invalid) */
    static uint8_t zero[4096];
    memset(zero, 0, sizeof(zero));
    if (!region_erase(EXT_TRACK_DIR_OFF, EXT_TRACK_DIR_SIZE)) return false;
    if (s_ext) {
        for (uint32_t p = 0; p < EXT_TRACK_DIR_SIZE; p += 4096)
            if (!region_write(EXT_TRACK_DIR_OFF + p, zero, 4096)) return false;
    }
    ESP_LOGI(TAG, "formatted track library (%d slots, %s)", s_cap,
             s_ext ? "external racing area" : "internal fallback");
    return true;
}

bool tstore_begin(void) {
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    tstore_lock();
    s_ext = ext_available();
    s_part = NULL;
    if (s_ext) {
        s_cap = EXT_TRACK_MAX_SLOTS;
    } else {
        s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                          ESP_PARTITION_SUBTYPE_ANY, PART_STORAGE_NAME);
        if (!s_part) {
            ESP_LOGE(TAG, "external unavailable and no '%s' partition", PART_STORAGE_NAME);
            tstore_unlock();
            return false;
        }
        s_cap = (int)((s_part->size - EXT_TRACK_DATA_OFF) / TSTORE_SLOT);
        if (s_cap > (int)EXT_TRACK_MAX_SLOTS) s_cap = (int)EXT_TRACK_MAX_SLOTS;
        ESP_LOGW(TAG, "external unavailable, fallback internal storage (%d slots)", s_cap);
    }
    if (!s_heads) {
        s_heads = (track_head_t *)heap_caps_malloc(sizeof(track_head_t) * EXT_TRACK_ENTRIES,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_heads) {
            ESP_LOGE(TAG, "head cache OOM");
            tstore_unlock();
            return false;
        }
    }
    s_count = 0;
    s_nheads = 0;
    memset(s_used, 0, sizeof(s_used));

    tsb_t sb;
    if (!read_sb(&sb)) {
        if (!format_region()) {
            ESP_LOGE(TAG, "track library format failed");
            tstore_unlock();
            return false;
        }
    }
    /* load compact directory (32 KiB max) and rebuild heads */
    int valid_slots = 0;
    uint8_t chunk[4096];
    int per_chunk = (int)(sizeof(chunk) / sizeof(tdir_ent_t));
    for (int base = 0; base < s_cap; base += per_chunk) {
        int n = s_cap - base;
        if (n > per_chunk) n = per_chunk;
        uint32_t off = EXT_TRACK_DIR_OFF + (uint32_t)base * sizeof(tdir_ent_t);
        if (!region_read(off, chunk, n * (int)sizeof(tdir_ent_t))) break;
        for (int k = 0; k < n; k++) {
            tdir_ent_t e;
            memcpy(&e, chunk + k * sizeof(tdir_ent_t), sizeof(e));
            if (e.magic != TDIR_MAGIC || e.slot != (uint16_t)(base + k) ||
                e.revision == 0 || e.hash != dir_hash(&e)) continue;
            set_used(base + k, true);
            valid_slots++;
            head_add(&e.id, e.revision, base + k);
        }
    }
    s_count = s_nheads;
    ESP_LOGI(TAG, "%d tracks (%d slots)/%d (%s)", s_count, valid_slots, s_cap,
             s_ext ? "external racing area" : "internal fallback");
    tstore_unlock();
    return true;
}

bool tstore_using_ext(void) { return s_ext; }

int tstore_find_slot_by_uuid(const rb_uuid_t *id, track_t *out) {
    if (!id || rb_uuid_is_zero(id)) return -1;
    tstore_lock();
    int found = -1;
    for (int i = 0; i < s_nheads; i++) {
        if (!rb_uuid_equal(&s_heads[i].id, id)) continue;
        found = (int)s_heads[i].slot;
        break;
    }
    if (found >= 0 && out) {
        if (!tstore_load(found, out)) found = -1;
    }
    tstore_unlock();
    return found;
}
int tstore_count(void) { return s_count; }
int tstore_capacity(void) { return s_cap; }

int tstore_slots(int *out, int cap) {
    tstore_lock();
    int n = 0;
    for (int i = 0; i < s_nheads && n < cap; i++)
        if (out) out[n++] = s_heads[i].slot;
    tstore_unlock();
    return n;
}
int tstore_head_slots(int *out, int cap) { return tstore_slots(out, cap); }

int tstore_first_free(void) {
    tstore_lock();
    if (!s_ext && !s_part) { tstore_unlock(); return -1; }
    for (int i = 0; i < s_cap; i++) {
        if (!slot_used(i)) { tstore_unlock(); return i; }
    }
    tstore_unlock();
    return -1;
}

bool tstore_save(int slot, track_t *t) {
    tstore_lock();
    if ((!s_ext && !s_part) || slot < 0 || slot >= s_cap || !t) { tstore_unlock(); return false; }
    if (rb_uuid_is_zero(&t->id)) rb_uuid_new(&t->id);
    if (t->revision == 0) t->revision = 1;
    if (rb_uuid_is_zero(&t->rev_id)) rb_uuid_new(&t->rev_id);
    if (t->revision <= 1) rb_uuid_clear(&t->parent_rev_id);
    memset(&s_rec, 0, sizeof(s_rec));
    s_rec.magic = 0x52425452u;
    s_rec.ver = 5;
    s_rec.N = TRK_N;
    s_rec.vehicle = (uint8_t)t->vehicle;
    s_rec.nsec = (uint8_t)t->nsec;
    s_rec.flags = (t->geo ? 1 : 0) | (t->reverse ? 2 : 0);
    s_rec.hasBest = t->hasBest ? 1 : 0;
    snprintf(s_rec.name, sizeof(s_rec.name), "%s", t->name);
    s_rec.lengthM = t->lengthM;
    s_rec.widthM = t->widthM > 0 ? t->widthM : TRACK_WIDTH_M;
    s_rec.lapTarget = t->lapTarget;
    s_rec.start_hdg = t->start_hdg;
    s_rec.line_hdg = t->line_hdg;
    s_rec.best = t->best;
    s_rec.start_offset = t->start_offset;
    s_rec.start_width = t->start_width > 0 ? t->start_width : TRACK_WIDTH_M;
    s_rec.glat0 = t->glat0;
    s_rec.glon0 = t->glon0;
    s_rec.line_lat = t->line_lat;
    s_rec.line_lon = t->line_lon;
    s_rec.nscale = t->nscale;
    s_rec.nox = t->nox;
    s_rec.noy = t->noy;
    for (int i = 0; i < MAX_SECTIONS; i++) s_rec.sections[i] = t->sections[i];
    memcpy(s_rec.points, t->points, sizeof(pt_t) * TRK_N);
    s_rec.track_id = t->id;
    s_rec.revision_id = t->rev_id;
    s_rec.parent_revision_id = t->parent_rev_id;
    s_rec.revision = t->revision;
    s_rec.hash = 0;
    s_rec.hash5 = fnv((const uint8_t *)&s_rec, (int)offsetof(ts_rec_t, hash5));

    if (!write_slot(slot)) {
        ESP_LOGE(TAG, "write slot %d failed", slot);
        tstore_unlock();
        return false;
    }
    tdir_ent_t e;
    memset(&e, 0, sizeof(e));
    e.magic = TDIR_MAGIC;
    e.id = s_rec.track_id;
    e.revision = s_rec.revision;
    e.slot = (uint16_t)slot;
    if (!dir_write_entry(slot, &e)) {
        ESP_LOGE(TAG, "write dir slot %d failed", slot);
        tstore_unlock();
        return false;
    }
    set_used(slot, true);
    for (int i = 0; i < s_nheads; i++) {
        if (s_heads[i].slot == (uint16_t)slot && !rb_uuid_equal(&s_heads[i].id, &t->id)) {
            s_heads[i] = s_heads[s_nheads - 1];
            s_nheads--;
            i--;
        }
    }
    head_add(&s_rec.track_id, s_rec.revision, slot);
    s_count = s_nheads;
    t->store_slot = slot;
    char idbuf[40];
    rb_uuid_format(&t->id, idbuf, sizeof(idbuf));
    ESP_LOGI(TAG, "saved '%s' slot=%d rev=%u id=%s (%d bytes, %s)",
             t->name, slot, (unsigned)t->revision, idbuf, (int)sizeof(s_rec),
             s_ext ? "ext" : "int");
    tstore_unlock();
    return true;
}

static void load_legacy_v234(track_t *t, uint8_t ver, const char *name, size_t name_sz,
                            uint8_t vehicle, uint8_t nsec, uint8_t flags, uint8_t hasBest,
                            float lengthM, float widthM, float lapTarget,
                            float start_hdg, float line_hdg, float best,
                            float start_offset, float start_width,
                            double glat0, double glon0, double line_lat, double line_lon,
                            float nscale, float nox, float noy,
                            const float *sections, const pt_t *points) {
    (void)ver;
    t->lengthM = lengthM;
    t->widthM = widthM > 0 ? widthM : TRACK_WIDTH_M;
    t->lapTarget = lapTarget;
    t->vehicle = vehicle; t->nsec = nsec;
    t->geo = (flags & 1) != 0; t->reverse = (flags & 2) != 0;
    t->hasBest = hasBest != 0;
    size_t n = name_sz < sizeof(t->name) - 1 ? name_sz : sizeof(t->name) - 1;
    memcpy(t->name, name, n);
    t->name[n] = 0;
    t->start_hdg = start_hdg; t->line_hdg = line_hdg; t->best = best;
    t->start_offset = start_offset;
    t->start_width = start_width > 0 ? start_width : TRACK_WIDTH_M;
    t->glat0 = glat0; t->glon0 = glon0;
    t->line_lat = line_lat; t->line_lon = line_lon;
    t->nscale = nscale; t->nox = nox; t->noy = noy;
    for (int i = 0; i < MAX_SECTIONS; i++) t->sections[i] = sections[i];
    for (int i = 0; i < TRK_N; i++) {
        double f = (double)i * TRK_N_LEGACY / TRK_N;
        int i0 = (int)f, i1 = (i0 + 1) % TRK_N_LEGACY;
        float tt = (float)(f - i0);
        t->points[i].x = points[i0].x + (points[i1].x - points[i0].x) * tt;
        t->points[i].y = points[i0].y + (points[i1].y - points[i0].y) * tt;
    }
}

bool tstore_load(int slot, track_t *t) {
    tstore_lock();
    if ((!s_ext && !s_part) || slot < 0 || slot >= s_cap || !t) { tstore_unlock(); return false; }
    if (!read_slot(slot) || !rec_valid()) { tstore_unlock(); return false; }
    memset(t, 0, sizeof(*t));
    t->N = TRK_N;
    if (s_rec.ver == 1) {
        const ts_rec_v1_t *v = (const ts_rec_v1_t *)&s_rec;
        t->lengthM = v->lengthM; t->widthM = TRACK_WIDTH_M; t->lapTarget = v->lapTarget;
        t->vehicle = v->vehicle; t->nsec = v->nsec;
        t->geo = (v->flags & 1) != 0; t->reverse = (v->flags & 2) != 0;
        t->hasBest = v->hasBest != 0;
        snprintf(t->name, sizeof(t->name), "%.*s", (int)sizeof(v->name), v->name);
        t->start_hdg = v->start_hdg; t->line_hdg = v->line_hdg; t->best = v->best;
        t->glat0 = v->glat0; t->glon0 = v->glon0;
        t->line_lat = v->line_lat; t->line_lon = v->line_lon;
        t->nscale = v->nscale; t->nox = v->nox; t->noy = v->noy;
        t->start_width = TRACK_WIDTH_M;
        for (int i = 0; i < MAX_SECTIONS; i++) t->sections[i] = v->sections[i];
        for (int i = 0; i < TRK_N; i++) {
            double f = (double)i * TRK_N_LEGACY / TRK_N;
            int i0 = (int)f, i1 = (i0 + 1) % TRK_N_LEGACY;
            float tt = (float)(f - i0);
            t->points[i].x = v->points[i0].x + (v->points[i1].x - v->points[i0].x) * tt;
            t->points[i].y = v->points[i0].y + (v->points[i1].y - v->points[i0].y) * tt;
        }
    } else if (s_rec.ver == 2) {
        const ts_rec_v2_t *v = (const ts_rec_v2_t *)&s_rec;
        load_legacy_v234(t, 2, v->name, sizeof(v->name), v->vehicle, v->nsec, v->flags,
                         v->hasBest, v->lengthM, v->widthM, v->lapTarget,
                         v->start_hdg, v->line_hdg, v->best, 0.0f, TRACK_WIDTH_M,
                         v->glat0, v->glon0, v->line_lat, v->line_lon,
                         v->nscale, v->nox, v->noy, v->sections, v->points);
    } else if (s_rec.ver == 3) {
        const ts_rec_v3_t *v = (const ts_rec_v3_t *)&s_rec;
        load_legacy_v234(t, 3, v->name, sizeof(v->name), v->vehicle, v->nsec, v->flags,
                         v->hasBest, v->lengthM, v->widthM, v->lapTarget,
                         v->start_hdg, v->line_hdg, v->best, v->start_offset, TRACK_WIDTH_M,
                         v->glat0, v->glon0, v->line_lat, v->line_lon,
                         v->nscale, v->nox, v->noy, v->sections, v->points);
    } else if (s_rec.ver == 4) {
        const ts_rec_v4_t *v = (const ts_rec_v4_t *)&s_rec;
        load_legacy_v234(t, 4, v->name, sizeof(v->name), v->vehicle, v->nsec, v->flags,
                         v->hasBest, v->lengthM, v->widthM, v->lapTarget,
                         v->start_hdg, v->line_hdg, v->best, v->start_offset, v->start_width,
                         v->glat0, v->glon0, v->line_lat, v->line_lon,
                         v->nscale, v->nox, v->noy, v->sections, v->points);
    } else if (s_rec.ver == 5 && s_rec.N == TRK_N_LEGACY) {
        /* legacy 360-point v5 layout */
        t->lengthM = s_rec.lengthM;
        t->widthM = s_rec.widthM > 0 ? s_rec.widthM : TRACK_WIDTH_M;
        t->lapTarget = s_rec.lapTarget;
        t->vehicle = s_rec.vehicle; t->nsec = s_rec.nsec;
        t->geo = (s_rec.flags & 1) != 0; t->reverse = (s_rec.flags & 2) != 0;
        t->hasBest = s_rec.hasBest != 0;
        memcpy(t->name, s_rec.name, sizeof(t->name)); t->name[sizeof(t->name) - 1] = 0;
        t->start_hdg = s_rec.start_hdg; t->line_hdg = s_rec.line_hdg; t->best = s_rec.best;
        t->start_offset = s_rec.start_offset;
        t->start_width = s_rec.start_width > 0 ? s_rec.start_width : TRACK_WIDTH_M;
        t->glat0 = s_rec.glat0; t->glon0 = s_rec.glon0;
        t->line_lat = s_rec.line_lat; t->line_lon = s_rec.line_lon;
        t->nscale = s_rec.nscale; t->nox = s_rec.nox; t->noy = s_rec.noy;
        for (int i = 0; i < MAX_SECTIONS; i++) t->sections[i] = s_rec.sections[i];
        const pt_t *src = s_rec.points;
        for (int i = 0; i < TRK_N; i++) {
            double f = (double)i * TRK_N_LEGACY / TRK_N;
            int i0 = (int)f, i1 = (i0 + 1) % TRK_N_LEGACY;
            float tt = (float)(f - i0);
            t->points[i].x = src[i0].x + (src[i1].x - src[i0].x) * tt;
            t->points[i].y = src[i0].y + (src[i1].y - src[i0].y) * tt;
        }
    } else {
        t->lengthM = s_rec.lengthM;
        t->widthM = s_rec.widthM > 0 ? s_rec.widthM : TRACK_WIDTH_M;
        t->lapTarget = s_rec.lapTarget;
        t->vehicle = s_rec.vehicle; t->nsec = s_rec.nsec;
        t->geo = (s_rec.flags & 1) != 0; t->reverse = (s_rec.flags & 2) != 0;
        t->hasBest = s_rec.hasBest != 0;
        memcpy(t->name, s_rec.name, sizeof(t->name)); t->name[sizeof(t->name) - 1] = 0;
        t->start_hdg = s_rec.start_hdg; t->line_hdg = s_rec.line_hdg; t->best = s_rec.best;
        t->start_offset = s_rec.start_offset;
        t->start_width = s_rec.start_width > 0 ? s_rec.start_width : TRACK_WIDTH_M;
        t->glat0 = s_rec.glat0; t->glon0 = s_rec.glon0;
        t->line_lat = s_rec.line_lat; t->line_lon = s_rec.line_lon;
        t->nscale = s_rec.nscale; t->nox = s_rec.nox; t->noy = s_rec.noy;
        for (int i = 0; i < MAX_SECTIONS; i++) t->sections[i] = s_rec.sections[i];
        memcpy(t->points, s_rec.points, sizeof(pt_t) * TRK_N);
    }
    if (s_rec.ver >= 5) {
        t->id = s_rec.track_id;
        t->rev_id = s_rec.revision_id;
        t->parent_rev_id = s_rec.parent_revision_id;
        t->revision = s_rec.revision;
    } else {
        rb_uuid_clear(&t->id);
        rb_uuid_clear(&t->rev_id);
        rb_uuid_clear(&t->parent_rev_id);
        t->revision = 0;
    }
    if (t->start_width <= 0) t->start_width = TRACK_WIDTH_M;
    if (t->widthM <= 0) t->widthM = TRACK_WIDTH_M;
    track_finalize(t);
    /* Validate geo track length against stored geometry; repair only when it
     * is grossly wrong (e.g. old 180 m bug). Existing tracks differ <0.2%,
     * so their load values stay untouched and no flash/revision is rewritten. */
    if (t->geo && t->nscale > 1e-9f && t->total > 0.0f) {
        float geom = t->total / t->nscale;
        if (geom > 1.0f &&
            (t->lengthM < 1.0f || fabsf(t->lengthM - geom) > 0.01f * geom)) {
            ESP_LOGW(TAG, "track '%s' length %.1f m != geometry %.1f m; using geometry",
                     t->name, (double)t->lengthM, (double)geom);
            t->lengthM = geom;
        }
    }
    tstore_unlock();
    return true;
}

static bool slot_referenced_by_session(int slot) {
    race_hdr_t h;
    int n = race_store_count();
    for (int i = 0; i < n; i++) {
        if (race_store_info(i, &h) && h.track_slot == (uint16_t)slot) return true;
    }
    return false;
}

static void prune_track_revisions(const rb_uuid_t *track_id) {
    if (!track_id || rb_uuid_is_zero(track_id)) return;
    track_rev_ref_t *revs = (track_rev_ref_t *)heap_caps_malloc(
        sizeof(track_rev_ref_t) * (size_t)s_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!revs) return;
    int n = 0;
    for (int i = 0; i < s_cap; i++) {
        if (!slot_used(i)) continue;
        tdir_ent_t e;
        if (!dir_read_entry(i, &e) || !rb_uuid_equal(&e.id, track_id)) continue;
        revs[n].slot = i;
        revs[n].revision = e.revision;
        n++;
    }
    for (int i = 0; i < n; i++) {
        int newer = 0;
        for (int j = 0; j < n; j++)
            if (j != i && revs[j].revision > revs[i].revision) newer++;
        if (newer < 4 || slot_referenced_by_session(revs[i].slot)) continue;
        if (dir_clear_entry(revs[i].slot)) {
            memset(&s_rec, 0xFF, sizeof(s_rec));
            if (region_erase(slot_off(revs[i].slot), 4096)) {
                set_used(revs[i].slot, false);
                head_remove_slot(revs[i].slot);
                s_count = s_nheads;
                ESP_LOGI(TAG, "pruned track revision slot=%d rev=%u",
                         revs[i].slot, (unsigned)revs[i].revision);
            }
        }
    }
    free(revs);
}

bool tstore_commit(int *slot_io, track_t *t) {
    if (!slot_io || !t) return false;
    tstore_lock();
    track_t *old = (track_t *)heap_caps_malloc(sizeof(track_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    track_t *nt = (track_t *)heap_caps_malloc(sizeof(track_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!old || !nt) { free(old); free(nt); tstore_unlock(); return false; }
    int old_slot = *slot_io;
    if (!tstore_load(old_slot, old) || rb_uuid_is_zero(&old->id) ||
        old->revision == 0 || rb_uuid_is_zero(&old->rev_id)) {
        free(old); free(nt); tstore_unlock(); return false;
    }
    *nt = *t;
    nt->id = old->id;
    nt->parent_rev_id = old->rev_id;
    nt->revision = old->revision + 1;
    rb_uuid_new(&nt->rev_id);
    int slot = tstore_first_free();
    if (slot < 0) { free(old); free(nt); tstore_unlock(); return false; }
    nt->store_slot = slot;
    bool ok = tstore_save(slot, nt);
    if (ok) *t = *nt;
    free(old);
    free(nt);
    if (!ok) { tstore_unlock(); return false; }
    prune_track_revisions(&t->id);
    s_count = s_nheads;
    *slot_io = slot;
    tstore_unlock();
    if (slot != old_slot &&
        !track_img_reassign_for(&t->id, old_slot, slot))
        ESP_LOGW(TAG, "satellite image reassign failed %d -> %d", old_slot, slot);
    return true;
}

bool tstore_delete(int slot) {
    tstore_lock();
    if (slot < 0 || slot >= s_cap || !slot_used(slot)) { tstore_unlock(); return false; }
    tdir_ent_t e;
    if (!dir_read_entry(slot, &e)) { tstore_unlock(); return false; }
    rb_uuid_t id = e.id;
    int erased = 0;
    for (int i = 0; i < s_cap; i++) {
        if (!slot_used(i)) continue;
        tdir_ent_t ei;
        if (!dir_read_entry(i, &ei)) continue;
        bool match = (i == slot) || rb_uuid_equal(&ei.id, &id);
        if (!match) continue;
        if (dir_clear_entry(i)) {
            memset(&s_rec, 0xFF, sizeof(s_rec));
            if (region_erase(slot_off(i), 4096)) {
                set_used(i, false);
                head_remove_slot(i);
                erased++;
            }
        }
    }
    s_count = s_nheads;
    tstore_unlock();
    if (erased > 0) track_img_clear_for(slot, &id);
    return erased > 0;
}
