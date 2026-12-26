#include "perf_store.h"
#include "storage_layout.h"
#include "staging.h"
#include "extflash.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <string.h>
#include <stddef.h>

static const char *TAG = "perfstore";

#define PERF_SB_MAGIC 0x52504632u /* 'RPF2' */
#define PERF_SL_MAGIC 0x52504652u /* 'RPFR' */
#define PERF_VER      2u
#define PERF_DIR_HDR  512u

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t count;
    uint32_t slots;
    uint32_t slot_size;
    uint32_t hash;
} perf_sb_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t hash;
    perf_record_t rec;
} perf_slot_t;

_Static_assert(sizeof(perf_slot_t) <= EXT_PERF_SLOT_SIZE, "perf slot too large");
_Static_assert(sizeof(perf_sb_t) <= PERF_DIR_HDR, "perf sb too large");

static bool s_ready, s_ok;
static int s_count;

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
static uint32_t sb_hash(const perf_sb_t *s) { return fnv((const uint8_t *)s, (int)offsetof(perf_sb_t, hash)); }
static uint32_t sl_hash(const perf_slot_t *s) { return fnv((const uint8_t *)s, (int)offsetof(perf_slot_t, hash)); }

static uint32_t slot_addr(int slot) {
    return EXT_PERF_DATA_OFF + (uint32_t)slot * EXT_PERF_SLOT_SIZE;
}

static bool sb_write(void) {
    perf_sb_t s;
    memset(&s, 0, sizeof(s));
    s.magic = PERF_SB_MAGIC;
    s.ver = PERF_VER;
    s.count = (uint32_t)s_count;
    s.slots = EXT_PERF_SLOTS;
    s.slot_size = EXT_PERF_SLOT_SIZE;
    s.hash = sb_hash(&s);
    uint8_t buf[PERF_DIR_HDR];
    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, &s, sizeof(s));
    if (!ext_flash_erase_sector(EXT_PERF_DIR_OFF)) return false;
    return ext_flash_write(EXT_PERF_DIR_OFF, buf, sizeof(buf)) && ext_flash_flush();
}

static bool sb_read(perf_sb_t *s) {
    if (!ext_flash_read(EXT_PERF_DIR_OFF, s, sizeof(*s))) return false;
    if (s->magic != PERF_SB_MAGIC || s->ver != PERF_VER) return false;
    if (s->slots != EXT_PERF_SLOTS || s->slot_size != EXT_PERF_SLOT_SIZE) return false;
    return s->hash == sb_hash(s);
}

int perf_store_init(void) {
    if (s_ready) return s_ok ? (int)EXT_PERF_SLOTS : 0;
    s_ready = true;
    s_ok = false;
    if (!storage_layout_init() || !storage_layout_summary_init()) return 0;
    perf_sb_t sb;
    if (!sb_read(&sb)) {
        s_count = 0;
        if (!sb_write()) {
            ESP_LOGW(TAG, "perf store init failed");
            return 0;
        }
        ESP_LOGI(TAG, "formatted perf record store: %u slots", (unsigned)EXT_PERF_SLOTS);
    } else {
        s_count = (int)sb.count;
        if (s_count < 0 || s_count > (int)EXT_PERF_SLOTS) s_count = 0;
    }
    s_ok = true;
    return (int)EXT_PERF_SLOTS;
}

int perf_store_count(void) {
    perf_store_init();
    return s_ok ? s_count : 0;
}

static bool read_slot(int slot, perf_record_t *out) {
    if (slot < 0 || slot >= (int)EXT_PERF_SLOTS) return false;
    perf_slot_t *p = (perf_slot_t *)heap_caps_malloc(sizeof(perf_slot_t),
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    bool ok = ext_flash_read(slot_addr(slot), p, (int)sizeof(*p)) &&
              p->magic == PERF_SL_MAGIC && p->ver == PERF_VER &&
              p->hash == sl_hash(p);
    if (ok && out) *out = p->rec;
    free(p);
    return ok;
}

static bool write_slot(int slot, const perf_record_t *rec) {
    if (slot < 0 || slot >= (int)EXT_PERF_SLOTS) return false;
    perf_slot_t *p = (perf_slot_t *)heap_caps_calloc(1, sizeof(perf_slot_t),
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    p->magic = PERF_SL_MAGIC;
    p->ver = PERF_VER;
    p->rec = *rec;
    p->hash = sl_hash(p);
    uint32_t base = slot_addr(slot);
    bool ok = ext_flash_erase_sector(base) &&
              ext_flash_write(base, p, (int)((sizeof(*p) + 3u) & ~3u)) &&
              ext_flash_flush();
    free(p);
    return ok;
}

int perf_store_load(perf_record_t **out) {
    if (out) *out = NULL;
    if (!out || perf_store_init() == 0) return 0;
    int n = s_count;
    if (n <= 0) return 0;
    perf_record_t *arr = (perf_record_t *)heap_caps_malloc(
        sizeof(perf_record_t) * (size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!arr) return 0;
    int k = 0;
    for (int i = n - 1; i >= 0; i--) {   /* newest first */
        if (!read_slot(i, &arr[k])) continue;
        k++;
    }
    if (k == 0) { free(arr); arr = NULL; }
    *out = arr;
    return k;
}

bool perf_store_add(const perf_record_t *rec) {
    if (!rec || perf_store_init() == 0) return false;
    if (s_count >= (int)EXT_PERF_SLOTS) {
        ESP_LOGW(TAG, "perf store full (%u slots)", (unsigned)EXT_PERF_SLOTS);
        return false;
    }
    if (!write_slot(s_count, rec)) return false;
    s_count++;
    return sb_write();
}

bool perf_store_update(int index_newest, const perf_record_t *rec) {
    if (!rec || perf_store_init() == 0) return false;
    if (index_newest < 0 || index_newest >= s_count) return false;
    int slot = s_count - 1 - index_newest;
    return write_slot(slot, rec);
}
