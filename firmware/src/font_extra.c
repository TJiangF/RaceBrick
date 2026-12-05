#include "font_extra.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "fontex";
typedef struct { uint32_t cp; uint8_t bits[32]; } font_extra_entry_t;

static font_extra_entry_t *s_entries;
static int s_count;
static uint32_t s_missing[FONT_EXTRA_MISSING_MAX];
static int s_missing_count;
static SemaphoreHandle_t s_lock;

static void ensure_lock(void) {
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
}

void font_extra_load(void) {
    ensure_lock();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_count = 0;
    if (!s_entries) s_entries = (font_extra_entry_t *)heap_caps_malloc(
        sizeof(font_extra_entry_t) * FONT_EXTRA_MAX,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    nvs_handle_t h;
    if (nvs_open("rb", NVS_READONLY, &h) == ESP_OK) {
        size_t cap = sizeof(font_extra_entry_t) * FONT_EXTRA_MAX;
        size_t len = cap;
        if (s_entries && nvs_get_blob(h, "fontx", s_entries, &len) == ESP_OK &&
            len <= cap && len % sizeof(font_extra_entry_t) == 0) {
            s_count = (int)(len / sizeof(font_extra_entry_t));
        }
        nvs_close(h);
    }
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "loaded %d extra glyphs", s_count);
}

bool font_extra_has(uint32_t cp) {
    ensure_lock();
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_entries) for (int i = 0; i < s_count; i++) if (s_entries[i].cp == cp) { ok = true; break; }
    xSemaphoreGive(s_lock);
    return ok;
}

bool font_extra_get(uint32_t cp, uint8_t bits[32]) {
    ensure_lock();
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_entries) for (int i = 0; i < s_count; i++) {
        if (s_entries[i].cp == cp) { memcpy(bits, s_entries[i].bits, 32); ok = true; break; }
    }
    xSemaphoreGive(s_lock);
    return ok;
}

bool font_extra_add(uint32_t cp, const uint8_t bits[32]) {
    ensure_lock();
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_entries) s_entries = (font_extra_entry_t *)heap_caps_malloc(
        sizeof(font_extra_entry_t) * FONT_EXTRA_MAX,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int slot = -1;
    if (s_entries) {
        for (int i = 0; i < s_count; i++) if (s_entries[i].cp == cp) { slot = i; break; }
    }
    if (slot < 0 && s_count < FONT_EXTRA_MAX) slot = s_count++;
    if (slot >= 0) {
        s_entries[slot].cp = cp;
        memcpy(s_entries[slot].bits, bits, 32);
        nvs_handle_t h;
        if (nvs_open("rb", NVS_READWRITE, &h) == ESP_OK) {
            ok = nvs_set_blob(h, "fontx", s_entries,
                              (size_t)s_count * sizeof(font_extra_entry_t)) == ESP_OK;
            if (ok) ok = nvs_commit(h) == ESP_OK;
            nvs_close(h);
        }
        for (int i = 0; i < s_missing_count; i++) {
            if (s_missing[i] == cp) {
                memmove(&s_missing[i], &s_missing[i + 1],
                        (size_t)(s_missing_count - i - 1) * sizeof(uint32_t));
                s_missing_count--;
                break;
            }
        }
    }
    xSemaphoreGive(s_lock);
    return ok;
}

void font_extra_missing_add(uint32_t cp) {
    ensure_lock();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool have = false;
    if (s_entries) for (int i = 0; i < s_count; i++) if (s_entries[i].cp == cp) { have = true; break; }
    if (cp >= 0x80 && !have) {
        bool queued = false;
        for (int i = 0; i < s_missing_count; i++) if (s_missing[i] == cp) { queued = true; break; }
        if (!queued) {
            if (s_missing_count >= FONT_EXTRA_MISSING_MAX) {
                memmove(&s_missing[0], &s_missing[1],
                        (FONT_EXTRA_MISSING_MAX - 1) * sizeof(uint32_t));
                s_missing_count = FONT_EXTRA_MISSING_MAX - 1;
            }
            s_missing[s_missing_count++] = cp;
        }
    }
    xSemaphoreGive(s_lock);
}

int font_extra_missing_count(void) {
    ensure_lock();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_missing_count;
    xSemaphoreGive(s_lock);
    return n;
}

uint32_t font_extra_missing_get(int index) {
    ensure_lock();
    uint32_t cp = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (index >= 0 && index < s_missing_count) cp = s_missing[index];
    xSemaphoreGive(s_lock);
    return cp;
}
