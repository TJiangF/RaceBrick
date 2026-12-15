#include "log_store.h"
#include "extflash.h"
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LOG_MAGIC 0x524C4F47u  /* 'RLOG' */
#define LOG_VER   2            /* v2 = HISTORY_LAPS laps per record */
#define LOG_LAPS_V1 16         /* v1 records on flash were written with 16 */
static const char *TAG = "logstore";
static int s_count = -1;
static SemaphoreHandle_t s_lock;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t hash;
    histrec_t rec;
} log_rec_t;

/* v1 layout, kept so records written before the lap-count bump stay readable. */
typedef struct {
    char  trackName[12];
    char  date[20];
    int   mode;
    float duration;
    int   lapCount;
    float lapTime[LOG_LAPS_V1];
    int   lapIndex[LOG_LAPS_V1];
    float bestTime; int bestIndex; bool hasBest;
    int   vehicle;
    int   nsec;
    float sections[MAX_SECTIONS];
    float secBest[MAX_SECTIONS];
    int   secBestLap[MAX_SECTIONS];
    bool  secValid[MAX_SECTIONS];
    pt_t  trace[TRACE_MAX];
    int   nTrace;
} histrec_v1_t;

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t reserved;
    uint32_t hash;
    histrec_v1_t rec;
} log_rec_v1_t;

_Static_assert(sizeof(log_rec_t) <= LOG_SLOT_SIZE, "race log record exceeds slot");
_Static_assert(sizeof(log_rec_v1_t) <= LOG_SLOT_SIZE, "v1 race log record exceeds slot");

/* log_rec_t is ~2 KiB. Keeping two of them on the 3.5 KiB main-task stack
 * overflowed when KEEP RACE LOG? called log_store_save(). Use BSS scratch. */
static log_rec_t    s_io;
static log_rec_v1_t s_io1;
static log_rec_t    s_tx;
static histrec_t    s_tmp;

/* Cached first free slot. log_store_save() used to walk every occupied slot
 * and read its full 2 KiB record to find room, so a save cost ~2.4 ms per
 * stored record (600 ms with a full 256-slot log). The scan now happens once
 * and the result is cached; a save only validates the cached slot. */
static int s_next_free = -1;            /* -1 = unknown, needs a scan */

static void log_lock(void) {
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}

static void log_unlock(void) {
    if (s_lock) xSemaphoreGiveRecursive(s_lock);
}

static uint32_t fnv(const uint8_t *p, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static uint32_t slot_addr(int slot) {
    return LOG_BASE + (uint32_t)slot * LOG_SLOT_SIZE;
}

static void v1_to_v2(const histrec_v1_t *o, histrec_t *n) {
    memset(n, 0, sizeof(*n));
    memcpy(n, o, offsetof(histrec_v1_t, lapTime));
    for (int i = 0; i < LOG_LAPS_V1; i++) {
        n->lapTime[i] = o->lapTime[i];
        n->lapIndex[i] = o->lapIndex[i];
    }
    memcpy((char *)n + offsetof(histrec_t, bestTime),
           (const char *)o + offsetof(histrec_v1_t, bestTime),
           sizeof(histrec_v1_t) - offsetof(histrec_v1_t, bestTime));
}

/* Read one slot, accepting both the v1 (16 laps) and v2 layouts. */
static bool read_rec(uint32_t addr, histrec_t *out) {
    if (!ext_flash_read(addr, &s_io, sizeof(s_io))) return false;
    if (s_io.magic != LOG_MAGIC) return false;
    if (s_io.ver == LOG_VER) {
        if (s_io.hash != fnv((const uint8_t *)&s_io, (int)offsetof(log_rec_t, hash))) return false;
        if (out) *out = s_io.rec;
        return true;
    }
    if (s_io.ver == 1) {
        if (!ext_flash_read(addr, &s_io1, sizeof(s_io1))) return false;
        if (s_io1.hash != fnv((const uint8_t *)&s_io1, (int)offsetof(log_rec_v1_t, hash))) return false;
        if (out) v1_to_v2(&s_io1.rec, out);
        return true;
    }
    return false;
}

/* Cheap occupancy probe: reads only the magic (one 512 B block) instead of
 * the whole 2 KiB record. A record whose hash is damaged still counts as
 * occupied, so it is never silently overwritten. */
static bool slot_occupied(uint32_t addr) {
    uint32_t magic = 0;
    if (!ext_flash_read(addr, &magic, sizeof(magic))) return false;
    return magic == LOG_MAGIC;
}

static int find_free_slot(void) {
    for (int i = 0; i < LOG_SLOTS; i++)
        if (!slot_occupied(slot_addr(i))) return i;
    return -1;
}

static bool write_rec(uint32_t addr, const histrec_t *rec) {
    memset(&s_tx, 0, sizeof(s_tx));
    s_tx.magic = LOG_MAGIC;
    s_tx.ver = LOG_VER;
    s_tx.rec = *rec;
    s_tx.hash = fnv((const uint8_t *)&s_tx, (int)offsetof(log_rec_t, hash));
    if (!ext_flash_erase_sector(addr)) return false;
    return ext_flash_write(addr, &s_tx, sizeof(s_tx));
}

int log_store_capacity(void) { return LOG_SLOTS; }
int log_store_slot_size(void) { return (int)LOG_SLOT_SIZE; }
uint32_t log_store_used_bytes(void) { return (uint32_t)log_store_count() * LOG_SLOT_SIZE; }
uint32_t log_store_total_bytes(void) { return (uint32_t)LOG_SLOTS * LOG_SLOT_SIZE; }

int log_store_count(void) {
    log_lock();
    if (s_count >= 0) { log_unlock(); return s_count; }
    int n = 0;
    for (int i = 0; i < LOG_SLOTS; i++) {
        if (read_rec(slot_addr(i), NULL)) n++;
    }
    s_count = n;
    log_unlock();
    return n;
}

int log_store_load(histrec_t *out, int cap) {
    log_lock();
    if (!out || cap <= 0) { log_unlock(); return 0; }
    int total = 0, free_slot = -1;
    for (int i = 0; i < LOG_SLOTS; i++) {
        if (read_rec(slot_addr(i), NULL)) total++;
        else if (free_slot < 0) free_slot = i;
    }
    s_next_free = free_slot;              /* free: the counting pass already read every slot */
    int skip = total > cap ? total - cap : 0;
    int n = 0;
    for (int i = 0; i < LOG_SLOTS; i++) {
        if (!read_rec(slot_addr(i), &s_tmp)) continue;
        if (skip) { skip--; continue; }
        out[n++] = s_tmp;
    }
    s_count = total;
    ESP_LOGI(TAG, "loaded %d/%d logs, %u/%u KiB used", n, total,
             (unsigned)((uint32_t)total * LOG_SLOT_SIZE / 1024),
             (unsigned)((uint32_t)LOG_SLOTS * LOG_SLOT_SIZE / 1024));
    log_unlock();
    return n;
}



bool log_store_delete(int index) {
    log_lock();
    if (index < 0) { log_unlock(); return false; }
    int seen = 0;
    bool ok = false;
    for (int i = 0; i < LOG_SLOTS; i++) {
        if (!read_rec(slot_addr(i), NULL)) continue;
        if (seen++ == index) {
            ok = ext_flash_erase_sector(slot_addr(i));
            if (ok && (s_next_free < 0 || i < s_next_free)) s_next_free = i;
            break;
        }
    }
    if (ok) s_count = -1;
    log_unlock();
    return ok;
}

bool log_store_clear(void) {
    log_lock();
    bool ok = true;
    for (int i = 0; i < LOG_SLOTS; i++) {
        if (!ext_flash_erase_sector(slot_addr(i))) ok = false;
    }
    s_count = 0;
    s_next_free = 0;
    log_unlock();
    return ok;
}

int log_store_rename(const char *old_name, const char *new_name) {
    log_lock();
    if (!old_name || !new_name || !new_name[0]) { log_unlock(); return 0; }
    int changed = 0;
    for (int i = 0; i < LOG_SLOTS; i++) {
        if (!read_rec(slot_addr(i), &s_tmp)) continue;
        if (strcmp(s_tmp.trackName, old_name) != 0) continue;
        snprintf(s_tmp.trackName, sizeof(s_tmp.trackName), "%s", new_name);
        if (write_rec(slot_addr(i), &s_tmp)) changed++;   /* also upgrades v1 -> v2 */
    }
    if (changed) { s_count = -1; log_store_count(); }
    log_unlock();
    return changed;
}

bool log_store_save(const histrec_t *rec_in) {
    log_lock();
    if (!rec_in) { log_unlock(); return false; }
    if (s_next_free < 0) s_next_free = find_free_slot();
    int slot = s_next_free;
    if (slot >= LOG_SLOTS || slot_occupied(slot_addr(slot))) {
        s_next_free = find_free_slot();   /* cache went stale (record added behind our back) */
        slot = s_next_free;
    }
    if (slot < 0) {
        ESP_LOGW(TAG, "race log flash is full");
        log_unlock();
        return false;
    }
    if (!write_rec(slot_addr(slot), rec_in)) {
        ESP_LOGE(TAG, "write slot %d failed", slot);
        s_next_free = -1;
        log_unlock();
        return false;
    }
    s_next_free = slot + 1;
    if (s_next_free >= LOG_SLOTS) s_next_free = -1;
    if (s_count < 0) log_store_count();
    if (s_count < LOG_SLOTS) s_count++;
    ESP_LOGI(TAG, "saved '%s' to slot %d (%d bytes)", s_tx.rec.trackName, slot, (int)sizeof(s_tx));
    log_unlock();
    return true;
}
