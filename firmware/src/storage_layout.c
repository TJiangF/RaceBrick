#include "storage_layout.h"
#include "extflash.h"
#include "esp_log.h"
#include <string.h>
#include <stddef.h>

static const char *TAG = "layout";
static bool s_ready;
static uint32_t s_size;
static uint32_t s_moto_bytes;

#define MOTO_MAGIC 0x52424D32u /* 'RBM2' */
typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t nominal_size;
    uint32_t actual_size;
    uint32_t base;
    uint32_t hash;
} moto_sb_t;

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static bool moto_magic_ok(void) {
    moto_sb_t s;
    if (!ext_flash_read(EXT_MOTO_BASE, &s, sizeof(s))) return false;
    if (s.magic != MOTO_MAGIC || s.ver != STORAGE_LAYOUT_VER) return false;
    return s.hash == fnv((const uint8_t *)&s, (int)offsetof(moto_sb_t, hash));
}

static bool write_moto_magic(void) {
    moto_sb_t s;
    memset(&s, 0, sizeof(s));
    s.magic = MOTO_MAGIC;
    s.ver = STORAGE_LAYOUT_VER;
    s.nominal_size = EXT_MOTO_SIZE;
    s.actual_size = s_moto_bytes;
    s.base = EXT_MOTO_BASE;
    s.hash = fnv((const uint8_t *)&s, (int)offsetof(moto_sb_t, hash));
    if (!ext_flash_erase_sector(EXT_MOTO_BASE)) return false;
    if (!ext_flash_write(EXT_MOTO_BASE, &s, sizeof(s))) return false;
    return ext_flash_flush();
}

bool storage_layout_init(void) {
    if (s_ready) return true;
    uint8_t id[3] = {0};
    if (!ext_flash_probe(id)) {
        ESP_LOGW(TAG, "external SD NAND unavailable; fallback internal storage");
        return false;
    }
    s_size = ext_flash_size();
    if (s_size < EXT_ROW_BASE + EXT_ROW_SIZE) {
        ESP_LOGE(TAG, "SD NAND too small: %u bytes (need >= 192MiB)",
                 (unsigned)s_size);
        return false;
    }
    uint32_t avail_moto = s_size > EXT_MOTO_BASE ? s_size - EXT_MOTO_BASE : 0;
    s_moto_bytes = avail_moto > EXT_MOTO_SIZE ? EXT_MOTO_SIZE : avail_moto;
    if (!moto_magic_ok()) {
        if (!write_moto_magic())
            ESP_LOGW(TAG, "moto reserved marker write failed");
        else
            ESP_LOGI(TAG, "new external storage layout initialized (%u MiB card, moto reserved %u MiB)",
                     (unsigned)(s_size >> 20), (unsigned)(s_moto_bytes >> 20));
    } else {
        ESP_LOGI(TAG, "external storage layout v%u OK: %u MiB card, racing 128 + rowing 64 + moto %u MiB",
                 STORAGE_LAYOUT_VER, (unsigned)(s_size >> 20),
                 (unsigned)(s_moto_bytes >> 20));
    }
    s_ready = true;
    return true;
}

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t raw_index_entries;
    uint32_t perf_slots;
    uint32_t perf_slot_size;
    uint32_t hash;
} sum_sb_t;

static bool sum_hash_ok(const sum_sb_t *s) {
    return s->magic == SUMMARY_SB_MAGIC && s->ver == STORAGE_LAYOUT_VER &&
           s->raw_index_entries == EXT_RAW_INDEX_ENTRIES &&
           s->perf_slots == EXT_PERF_SLOTS &&
           s->perf_slot_size == EXT_PERF_SLOT_SIZE &&
           s->hash == fnv((const uint8_t *)s, (int)offsetof(sum_sb_t, hash));
}

bool storage_layout_summary_init(void) {
    if (!s_ready) return false;
    sum_sb_t s;
    if (ext_flash_read(EXT_SUMMARY_BASE, &s, sizeof(s)) && sum_hash_ok(&s)) return true;
    /* format summary region metadata: superblock + invalid perf directory */
    memset(&s, 0, sizeof(s));
    s.magic = SUMMARY_SB_MAGIC;
    s.ver = STORAGE_LAYOUT_VER;
    s.raw_index_entries = EXT_RAW_INDEX_ENTRIES;
    s.perf_slots = EXT_PERF_SLOTS;
    s.perf_slot_size = EXT_PERF_SLOT_SIZE;
    s.hash = fnv((const uint8_t *)&s, (int)offsetof(sum_sb_t, hash));
    uint8_t buf[4096];
    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &s, sizeof(s));
    if (!ext_flash_erase_sector(EXT_SUMMARY_BASE) ||
        !ext_flash_write(EXT_SUMMARY_BASE, buf, sizeof(buf)))
        return false;
    memset(buf, 0, sizeof(buf));
    for (uint32_t p = 0; p < EXT_PERF_DIR_SIZE; p += 4096) {
        if (!ext_flash_write(EXT_PERF_DIR_OFF + p, buf, 4096)) return false;
    }
    ext_flash_flush();
    ESP_LOGI(TAG, "formatted summary/index/perf metadata");
    return true;
}

bool storage_layout_ready(void) { return s_ready; }
uint32_t storage_layout_ext_size(void) { return s_size; }
uint32_t storage_layout_moto_bytes(void) { return s_moto_bytes; }

bool storage_layout_format_all(void) {
    if (!ext_flash_init()) return false;
    uint8_t zero[16] = {0};
    static const uint32_t sbases[] = {
        EXT_TRACK_BASE, EXT_IMG_BASE, EXT_SUMMARY_BASE,
        EXT_LEGACY_LOG_BASE, EXT_RAW_BASE, EXT_ROW_BASE, EXT_MOTO_BASE,
    };
    bool ok = true;
    for (unsigned i = 0; i < sizeof(sbases) / sizeof(sbases[0]); i++) {
        /* invalidate each superblock; each module re-formats its own region */
        if (!ext_flash_erase_sector(sbases[i])) ok = false;
        if (!ext_flash_write(sbases[i], zero, sizeof(zero))) ok = false;
        if (!ext_flash_flush()) ok = false;
    }
    /* clear moto marker too; re-init writes it */
    s_ready = false;
    return ok && storage_layout_init();
}
