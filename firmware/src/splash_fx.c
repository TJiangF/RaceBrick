#include "splash_fx.h"
#include "config.h"
#include "gfx.h"
#include "lcd.h"
#include "theme.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "splashfx";

/* Valid local time threshold: 2025-01-01 00:00:00 UTC (RTC synced). */
#define FX_TIME_VALID_MIN 1735689600LL
#define FX_FRAME_MS 33
#define FX_PI 3.14159265f
#define FX_NVS_NS "rb"
#define FX_NVS_KEY "utc"
#define FX_TIME_SAVE_INTERVAL 1800LL   /* 30 min */
#define FX_BOOT_REPLAY_MAX_MS 120000LL

#define FX_BURSTS 5
#define FX_PART_BURST 36
#define FX_PARTICLES (FX_BURSTS * FX_PART_BURST)
#define FX_STARS 56

/* RGB565 palette (night sky + bright pixel fireworks). */
#define FX_C_BG       RGB565(4, 6, 22)
#define FX_C_BG_GLOW  RGB565(10, 12, 36)
#define FX_C_GROUND   RGB565(2, 3, 10)
#define FX_C_BUILD    RGB565(3, 5, 14)
#define FX_C_WINDOW   RGB565(40, 38, 30)
#define FX_C_WHITE    RGB565(255, 255, 255)
#define FX_C_GOLD     RGB565(255, 214, 84)
#define FX_C_AMBER    RGB565(255, 150, 48)
#define FX_C_CYAN     RGB565(120, 238, 255)
#define FX_C_RED      RGB565(255, 86, 86)
#define FX_C_VIOLET   RGB565(198, 122, 255)
#define FX_C_GREEN    RGB565(120, 255, 146)
#define FX_C_TEXT     RGB565(255, 246, 210)
#define FX_C_BRAND    RGB565(120, 230, 245)
#define FX_C_SHADOW   RGB565(2, 4, 14)

typedef struct {
    int16_t x, y;
    uint8_t phase;
    uint8_t kind;      /* 0 dim, 1 normal, 2 bright */
} fx_star_t;

typedef struct {
    int16_t ox, oy;    /* burst centre (logical coords) */
    int16_t vx, vy;    /* initial velocity (logical px/s) */
    uint16_t born_ms;  /* explode time */
    uint16_t life_ms;
    uint16_t color;
    uint8_t size;      /* 1 or 2 logical px */
} fx_particle_t;

typedef struct {
    int16_t bx, by;    /* burst centre */
    int16_t sx;        /* rocket launch x at bottom */
    uint16_t launch_ms, explode_ms, life_ms;
    uint16_t c1, c2;
} fx_burst_t;

/* Static small BSS: 180*16 + 56*6 + 5*16 ~= 3.3 KB (< 4 KB budget). */
static fx_particle_t s_parts[FX_PARTICLES];
static fx_star_t s_stars[FX_STARS];
static fx_burst_t s_bursts[FX_BURSTS];
static bool s_prepared;
static volatile bool s_hold;
static volatile int64_t s_hold_until_us;
static bool s_saved_loaded;
static bool s_saved_ok;
static int64_t s_saved_utc;
static bool s_deferred;

/* Burst layout fractions of logical UI_W x UI_H and timeline (ms). */
static const struct {
    float fx, fy;
    uint16_t launch_ms, explode_ms, life_ms;
    uint16_t c1, c2;
} FX_DEFS[FX_BURSTS] = {
    { 0.18f, 0.43f,    0,  420, 1150, FX_C_GOLD,   FX_C_AMBER  },
    { 0.50f, 0.30f,  300,  760, 1150, FX_C_CYAN,   FX_C_WHITE  },
    { 0.82f, 0.44f,  600, 1080, 1150, FX_C_RED,    FX_C_GOLD   },
    { 0.33f, 0.30f,  900, 1380, 1100, FX_C_VIOLET, FX_C_CYAN   },
    { 0.68f, 0.46f, 1200, 1660, 1100, FX_C_GREEN,  FX_C_WHITE  },
};

static bool fx_tm_utc8(time_t now, struct tm *out) {
    time_t lt = now + 8 * 3600;
    return gmtime_r(&lt, out) != NULL;
}

static bool fx_tm_in_window(const struct tm *tm) {
    int m = tm->tm_mon + 1;
    int d = tm->tm_mday;
    return (m == 12 && d == 31) || (m == 1 && (d == 1 || d == 2));
}

static bool fx_nvs_read_saved(int64_t *out) {
    if (out) *out = 0;
    nvs_handle_t h;
    if (nvs_open(FX_NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    int64_t v = 0;
    esp_err_t e = nvs_get_i64(h, FX_NVS_KEY, &v);
    nvs_close(h);
    if (e != ESP_OK) return false;
    if (out) *out = v;
    return true;
}

static bool fx_nvs_write_saved(int64_t epoch) {
    if (epoch < FX_TIME_VALID_MIN) return false;
    nvs_handle_t h;
    if (nvs_open(FX_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_i64(h, FX_NVS_KEY, epoch);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "utc save failed err=%d", (int)e);
        return false;
    }
    s_saved_utc = epoch;
    s_saved_ok = true;
    s_saved_loaded = true;
    return true;
}

static void fx_saved_load(void) {
    if (s_saved_loaded) return;
    s_saved_loaded = true;
    int64_t v = 0;
    if (fx_nvs_read_saved(&v)) {
        s_saved_utc = v;
        s_saved_ok = v >= FX_TIME_VALID_MIN;
    } else {
        s_saved_utc = 0;
        s_saved_ok = false;
    }
}

static void fx_effective_now(int64_t *epoch, const char **src) {
    int64_t now = (int64_t)time(NULL);
    if (now >= FX_TIME_VALID_MIN) {
        if (epoch) *epoch = now;
        if (src) *src = "rtc";
        return;
    }
    fx_saved_load();
    if (s_saved_ok) {
        if (epoch) *epoch = s_saved_utc;
        if (src) *src = "nvs";
        return;
    }
    if (epoch) *epoch = 0;
    if (src) *src = "none";
}

static int fx_year_at(int64_t epoch, bool valid) {
    struct tm tm;
    if (valid && fx_tm_utc8((time_t)epoch, &tm)) {
        int y = tm.tm_year + 1900;
        if (tm.tm_mon == 0 && tm.tm_mday <= 2) return y;  /* Jan 1-2 */
        return y + 1;                                     /* Dec / upcoming */
    }
    return 2027;   /* forced preview when no valid RTC/NVS time */
}

static bool fx_same_utc8_day(int64_t a, int64_t b) {
    struct tm ma, mb;
    if (!fx_tm_utc8((time_t)a, &ma) || !fx_tm_utc8((time_t)b, &mb)) return false;
    return ma.tm_year == mb.tm_year && ma.tm_mon == mb.tm_mon &&
           ma.tm_mday == mb.tm_mday;
}

bool splash_fx_rtc_valid(void) {
    return (int64_t)time(NULL) >= FX_TIME_VALID_MIN;
}

const char *splash_fx_time_source(void) {
    const char *src = "none";
    fx_effective_now(NULL, &src);
    return src;
}

void splash_fx_time_poll(void) {
    int64_t now = (int64_t)time(NULL);
    if (now < FX_TIME_VALID_MIN) return;
    fx_saved_load();
    bool need = !s_saved_ok;
    if (!need) {
        int64_t diff = now - s_saved_utc;
        if (diff < 0) diff = -diff;
        need = (diff >= FX_TIME_SAVE_INTERVAL) ||
               !fx_same_utc8_day(now, s_saved_utc);
    }
    if (!need) return;
    int64_t prev = s_saved_utc;
    bool had_prev = s_saved_ok;
    if (fx_nvs_write_saved(now)) {
        ESP_LOGI(TAG, "utc saved epoch=%lld (prev=%lld delta=%llds date_change=%d)",
                 (long long)now, (long long)(had_prev ? prev : 0),
                 (long long)(had_prev && prev > 0
                                 ? (now >= prev ? now - prev : prev - now) : 0),
                 (had_prev && prev > 0 && !fx_same_utc8_day(now, prev)) ? 1 : 0);
    }
}

void splash_fx_defer_arm(void) { s_deferred = true; }
bool splash_fx_defer_pending(void) { return s_deferred; }
void splash_fx_defer_clear(void) { s_deferred = false; }

bool splash_fx_newyear_active(void) {
    int64_t eff = 0;
    fx_effective_now(&eff, NULL);
    if (eff < FX_TIME_VALID_MIN) return false;
    struct tm tm;
    if (!fx_tm_utc8((time_t)eff, &tm)) return false;
    return fx_tm_in_window(&tm);
}

int splash_fx_newyear_year(void) {
    int64_t eff = 0;
    fx_effective_now(&eff, NULL);
    return fx_year_at(eff, eff >= FX_TIME_VALID_MIN);
}

void splash_fx_status(char *out, int cap) {
    if (!out || cap <= 0) return;
    int64_t rtc = (int64_t)time(NULL);
    bool rtc_ok = rtc >= FX_TIME_VALID_MIN;
    int64_t saved = 0;
    bool saved_present = fx_nvs_read_saved(&saved);
    bool saved_ok = saved_present && saved >= FX_TIME_VALID_MIN;
    int64_t eff = rtc_ok ? rtc : (saved_ok ? saved : 0);
    const char *src = rtc_ok ? "rtc" : (saved_ok ? "nvs" : "none");
    bool valid = eff >= FX_TIME_VALID_MIN;
    char saved_s[24];
    if (saved_present && saved > 0) snprintf(saved_s, sizeof saved_s, "%lld", (long long)saved);
    else snprintf(saved_s, sizeof saved_s, "--");
    struct tm tm;
    if (valid && fx_tm_utc8((time_t)eff, &tm)) {
        snprintf(out, (size_t)cap,
                 "valid=1 local=%04d-%02d-%02d %02d:%02d UTC+8 active=%d year=%d window=12-31..01-02 saved=%s src=%s deferred=%d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, fx_tm_in_window(&tm) ? 1 : 0,
                 fx_year_at(eff, true), saved_s, src, s_deferred ? 1 : 0);
    } else {
        snprintf(out, (size_t)cap,
                 "valid=0 local=-- active=0 year=%d window=12-31..01-02 saved=%s src=none deferred=%d",
                 fx_year_at(0, false), saved_s, s_deferred ? 1 : 0);
    }
}

#ifdef ROW_DEBUG
void splash_fx_dbg_timefallback(char *out, int cap) {
    if (!out || cap <= 0) return;
    int64_t rtc = (int64_t)time(NULL);
    bool rtc_ok = rtc >= FX_TIME_VALID_MIN;
    int64_t saved = 0;
    bool saved_present = fx_nvs_read_saved(&saved);
    bool saved_ok = saved_present && saved >= FX_TIME_VALID_MIN;
    int64_t eff = rtc_ok ? rtc : (saved_ok ? saved : 0);
    const char *src = rtc_ok ? "rtc" : (saved_ok ? "nvs" : "none");
    bool valid = eff >= FX_TIME_VALID_MIN;
    bool active = false;
    struct tm tm;
    if (valid && fx_tm_utc8((time_t)eff, &tm)) active = fx_tm_in_window(&tm);
    char saved_s[24], local_s[24];
    if (saved_present && saved > 0) snprintf(saved_s, sizeof saved_s, "%lld", (long long)saved);
    else snprintf(saved_s, sizeof saved_s, "--");
    if (valid && fx_tm_utc8((time_t)eff, &tm)) {
        snprintf(local_s, sizeof local_s, "%04d-%02d-%02d %02d:%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    } else snprintf(local_s, sizeof local_s, "--");
    snprintf(out, (size_t)cap,
             "rtc_valid=%d rtc=%lld saved=%s saved_ok=%d src=%s effective=%lld local=%s active=%d year=%d deferred=%d",
             rtc_ok ? 1 : 0, (long long)rtc, saved_s, saved_ok ? 1 : 0, src,
             (long long)eff, local_s, active ? 1 : 0,
             fx_year_at(eff, valid), s_deferred ? 1 : 0);
}

void splash_fx_dbg_savetime(char *out, int cap) {
    if (!out || cap <= 0) return;
    int64_t now = (int64_t)time(NULL);
    if (now < FX_TIME_VALID_MIN) {
        snprintf(out, (size_t)cap, "ok=0 saved=-- rtc=%lld invalid", (long long)now);
        return;
    }
    bool ok = fx_nvs_write_saved(now);
    int64_t saved = 0;
    bool present = fx_nvs_read_saved(&saved);
    char saved_s[24];
    if (present && saved > 0) snprintf(saved_s, sizeof saved_s, "%lld", (long long)saved);
    else snprintf(saved_s, sizeof saved_s, "--");
    snprintf(out, (size_t)cap, "ok=%d saved=%s epoch=%lld",
             ok ? 1 : 0, saved_s, (long long)now);
}

void splash_fx_dbg_nvsclear(char *out, int cap) {
    if (!out || cap <= 0) return;
    nvs_handle_t h;
    esp_err_t e = ESP_ERR_NOT_FOUND;
    if (nvs_open(FX_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        e = nvs_erase_key(h, FX_NVS_KEY);
        if (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND) nvs_commit(h);
        nvs_close(h);
    }
    s_saved_loaded = true;
    s_saved_ok = false;
    s_saved_utc = 0;
    snprintf(out, (size_t)cap, "saved=-- erased=%d (ram cache cleared)",
             (e == ESP_OK) ? 1 : 0);
}
#endif

/* Direct logical->physical block write into the RGB565 framebuffer. Speeds
 * up the per-frame particle pass and keeps the 4/3 (480x320) mapping equal to
 * gfx's round_mul_43 fast path. */
static inline int fx_scale_px(int v) {
#if UI_W > 320
    return v >= 0 ? (v * 8 + 3) / 6 : -(((-v) * 8 + 3) / 6);
#else
    return v;
#endif
}

static inline void fx_fill_rect_logical(uint16_t *fb, int lx, int ly,
                                        int lw, int lh, uint16_t c) {
    if (!fb) return;
    int x0 = fx_scale_px(lx);
    int y0 = fx_scale_px(ly);
    int x1 = fx_scale_px(lx + lw);
    int y1 = fx_scale_px(ly + lh);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > LCD_W) x1 = LCD_W;
    if (y1 > LCD_H) y1 = LCD_H;
    uint32_t v32 = (uint32_t)c | ((uint32_t)c << 16);
    for (int y = y0; y < y1; y++) {
        uint16_t *row = fb + (size_t)y * LCD_W;
        int x = x0;
        if (x & 1) row[x++] = c;
        int pairs = (x1 - x) >> 1;
        if (pairs > 0) {
            uint32_t *p32 = (uint32_t *)(row + x);
            for (int k = 0; k < pairs; k++) p32[k] = v32;
            x += pairs << 1;
        }
        if (x < x1) row[x] = c;
    }
}

static inline void fx_fill_logical(uint16_t *fb, int lx, int ly, int sz,
                                   uint16_t c) {
    fx_fill_rect_logical(fb, lx, ly, sz, sz, c);
}

static uint16_t fx_dim(uint16_t c, float f) {
    if (f <= 0.0f) return 0;
    if (f >= 1.0f) return c;
    int r = (c >> 11) & 0x1F;
    int g = (c >> 5) & 0x3F;
    int b = c & 0x1F;
    r = (int)(r * f);
    g = (int)(g * f);
    b = (int)(b * f);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void fx_prepare(void) {
    if (s_prepared) return;
    uint32_t rng = 0x5EED2027u;
    for (int i = 0; i < FX_STARS; i++) {
        rng = rng * 1664525u + 1013904223u;
        s_stars[i].x = (int16_t)((rng >> 16) % (uint32_t)UI_W);
        rng = rng * 1664525u + 1013904223u;
        s_stars[i].y = (int16_t)((rng >> 16) % (uint32_t)(UI_H - 46));
        s_stars[i].phase = (uint8_t)((rng >> 8) & 7);
        s_stars[i].kind = (uint8_t)((rng >> 4) % 3);
    }
    for (int b = 0; b < FX_BURSTS; b++) {
        fx_burst_t *bd = &s_bursts[b];
        bd->bx = (int16_t)(FX_DEFS[b].fx * (float)UI_W);
        bd->by = (int16_t)(FX_DEFS[b].fy * (float)UI_H);
        bd->sx = (int16_t)(bd->bx + ((b & 1) ? 14 : -14));
        if (bd->sx < 12) bd->sx = 12;
        if (bd->sx > UI_W - 12) bd->sx = UI_W - 12;
        bd->launch_ms = FX_DEFS[b].launch_ms;
        bd->explode_ms = FX_DEFS[b].explode_ms;
        bd->life_ms = FX_DEFS[b].life_ms;
        bd->c1 = FX_DEFS[b].c1;
        bd->c2 = FX_DEFS[b].c2;
        for (int j = 0; j < FX_PART_BURST; j++) {
            fx_particle_t *p = &s_parts[b * FX_PART_BURST + j];
            uint32_t h = (uint32_t)(b * 2654435761u) ^
                         ((uint32_t)j * 40503u + 12345u);
            h ^= h >> 13;
            h *= 2654435761u;
            h ^= h >> 16;
            float u1 = (float)(h & 0xFFFFu) / 65535.0f;
            float u2 = (float)((h >> 16) & 0xFFFFu) / 65535.0f;
            float ang = (float)j * (2.0f * FX_PI / (float)FX_PART_BURST) +
                        (u1 - 0.5f) * 0.30f;
            float ring = (j % 7 == 0) ? 0.45f : (0.82f + u2 * 0.52f);
            float spd = 24.0f + 40.0f * ring;
            p->ox = bd->bx;
            p->oy = bd->by;
            p->vx = (int16_t)(cosf(ang) * spd);
            p->vy = (int16_t)(sinf(ang) * spd);
            p->born_ms = bd->explode_ms;
            p->life_ms = (uint16_t)((float)bd->life_ms * (0.72f + 0.28f * u2));
            p->color = (j % 5 == 0) ? FX_C_WHITE : ((j & 1) ? bd->c2 : bd->c1);
            p->size = (j % 7 == 0) ? 2 : 3;
        }
    }
    s_prepared = true;
}

/* Background colour at a logical pixel (matching fx_draw_background_*). */
static uint16_t fx_bg_color(int lx, int ly) {
    if (ly >= UI_H - 10) return FX_C_GROUND;
    int bw = UI_W / 12;
    for (int i = 0; i < 12; i++) {
        int h = 4 + ((i * 7 + 3) % 11);
        int x = i * bw;
        int y = UI_H - 10 - h;
        if (lx >= x && lx < x + bw - 1 && ly >= y && ly < UI_H - 10) {
            if ((i * 5) % 4 == 0 && h > 5 &&
                lx == x + bw / 3 && ly == y + 2)
                return FX_C_WINDOW;
            return FX_C_BUILD;
        }
    }
    int gy = UI_H - 46;
    if (ly >= gy + 24) return fx_dim(FX_C_BG_GLOW, 1.0f);
    if (ly >= gy + 12) return fx_dim(FX_C_BG_GLOW, 0.75f);
    if (ly >= gy) return fx_dim(FX_C_BG_GLOW, 0.55f);
    return FX_C_BG;
}

static void fx_draw_stars(uint16_t *fb) {
    for (int i = 0; i < FX_STARS; i++) {
        const fx_star_t *st = &s_stars[i];
        float base = st->kind == 0 ? 0.55f : (st->kind == 1 ? 0.8f : 1.0f);
        uint16_t c = fx_dim(st->kind == 2 ? FX_C_WHITE : FX_C_CYAN, base);
        fx_fill_logical(fb, st->x, st->y, 1, c);
        if (st->kind == 2) {
            uint16_t d = fx_dim(c, 0.5f);
            fx_fill_logical(fb, st->x - 1, st->y, 1, d);
            fx_fill_logical(fb, st->x + 1, st->y, 1, d);
            fx_fill_logical(fb, st->x, st->y - 1, 1, d);
            fx_fill_logical(fb, st->x, st->y + 1, 1, d);
        }
    }
}

static void fx_draw_background(uint16_t *fb) {
    fx_fill_rect_logical(fb, 0, 0, UI_W, UI_H, FX_C_BG);
    /* Subtle horizon glow bands. */
    int gy = UI_H - 46;
    fx_fill_rect_logical(fb, 0, gy, UI_W, 12, fx_dim(FX_C_BG_GLOW, 0.55f));
    fx_fill_rect_logical(fb, 0, gy + 12, UI_W, 12, fx_dim(FX_C_BG_GLOW, 0.75f));
    fx_fill_rect_logical(fb, 0, gy + 24, UI_W, 12, fx_dim(FX_C_BG_GLOW, 1.0f));
    /* Static pixel skyline silhouette (stars drawn via fx_draw_stars). */
    int bw = UI_W / 12;
    for (int i = 0; i < 12; i++) {
        int h = 4 + ((i * 7 + 3) % 11);
        int x = i * bw;
        int y = UI_H - 10 - h;
        fx_fill_rect_logical(fb, x, y, bw - 1, h, FX_C_BUILD);
        if ((i * 5) % 4 == 0 && h > 5)
            fx_fill_rect_logical(fb, x + bw / 3, y + 2, 1, 1, FX_C_WINDOW);
    }
    fx_fill_rect_logical(fb, 0, UI_H - 10, UI_W, 10, FX_C_GROUND);
}

static inline void fx_dyn_fill(uint16_t *fb, bool erase, int lx, int ly,
                               int sz, uint16_t c) {
    if (erase) {
        uint16_t bg = fx_bg_color(lx + sz / 2, ly + sz / 2);
        fx_fill_logical(fb, lx, ly, sz, bg);
    } else {
        fx_fill_logical(fb, lx, ly, sz, c);
    }
}

static void fx_draw_rockets(uint16_t *fb, int ms, bool erase) {
    for (int b = 0; b < FX_BURSTS; b++) {
        const fx_burst_t *bd = &s_bursts[b];
        if (ms < (int)bd->launch_ms || ms >= (int)bd->explode_ms) continue;
        float u = (float)(ms - (int)bd->launch_ms) /
                  (float)(bd->explode_ms - bd->launch_ms);
        float sx = (float)bd->sx;
        float sy = (float)(UI_H - 12);
        for (int k = 0; k < 7; k++) {
            float uk = u - (float)k * 0.045f;
            if (uk < 0.0f) break;
            float x = sx + ((float)bd->bx - sx) * uk +
                      sinf(uk * 4.5f) * 3.5f * (1.0f - uk);
            float y = sy + ((float)bd->by - sy) * uk;
            uint16_t c = fx_dim(k == 0 ? FX_C_WHITE : bd->c1,
                                k == 0 ? 1.0f : (0.72f - (float)k * 0.10f));
            int sz = k == 0 ? 2 : 1;
            fx_dyn_fill(fb, erase, (int)x, (int)y, sz, c);
        }
    }
}

static void fx_draw_particles(uint16_t *fb, int ms, bool erase) {
    const float gravity = 74.0f;   /* logical px/s^2 */
    /* White-hot flash core at each burst for ~140 ms. */
    for (int b = 0; b < FX_BURSTS; b++) {
        const fx_burst_t *bd = &s_bursts[b];
        int age_ms = ms - (int)bd->explode_ms;
        if (age_ms < 0 || age_ms > 140) continue;
        float f = 1.0f - (float)age_ms / 140.0f;
        int sz = 2 + (int)(f * 5.0f);
        fx_dyn_fill(fb, erase, bd->bx - sz / 2, bd->by - sz / 2, sz,
                    fx_dim(FX_C_WHITE, 0.45f + 0.55f * f));
    }
    for (int i = 0; i < FX_PARTICLES; i++) {
        const fx_particle_t *p = &s_parts[i];
        if (ms < (int)p->born_ms) continue;
        float age = (float)(ms - (int)p->born_ms) / 1000.0f;
        float life = (float)p->life_ms / 1000.0f;
        if (age > life) continue;
        float fade = 1.0f - age / life;
        if (fade < 0.20f && (((ms / 45) + p->color) & 1)) continue; /* sparkle */
        float x = (float)p->ox + (float)p->vx * age;
        float y = (float)p->oy + (float)p->vy * age +
                  0.5f * gravity * age * age;
        if (x < 0.0f || x >= (float)UI_W || y < 0.0f || y >= (float)UI_H) continue;
        uint16_t c = fx_dim(p->color, 0.46f + 0.54f * fade);
        int sz = p->size;
        fx_dyn_fill(fb, erase, (int)x, (int)y, sz, c);
        if (age < 0.55f) {
            /* Short fading streak behind the head (two tail dots). */
            for (int k = 1; k <= 2; k++) {
                float pa = age - 0.030f * (float)k;
                if (pa <= 0.0f) break;
                float px = (float)p->ox + (float)p->vx * pa;
                float py = (float)p->oy + (float)p->vy * pa +
                           0.5f * gravity * pa * pa;
                if (px >= 0.0f && px < (float)UI_W && py >= 0.0f && py < (float)UI_H)
                    fx_dyn_fill(fb, erase, (int)px, (int)py, k == 1 ? 2 : 1,
                                fx_dim(p->color, (0.70f - 0.22f * (float)k) * (0.4f + 0.6f * fade)));
            }
        }
    }
}

static void fx_draw_text(float t_sec) {
    float tf = (t_sec - 0.30f) / 0.45f;
    if (tf <= 0.0f) return;
    if (tf > 1.0f) tf = 1.0f;
    int year = splash_fx_newyear_year();
    char ys[8];
    snprintf(ys, sizeof ys, "%d", year);

    int brand_s = 2;
    int year_s = 5;
    int happy_s = 3;
    int brand_y = 6;
    int year_y = 42;
    int happy_y = 86;
    int cx = UI_W / 2;

    /* RACEBRICK brand (top). */
    uint16_t bc = fx_dim(FX_C_BRAND, 0.45f + 0.55f * tf);
    gfx_text_center(cx + 1, brand_y + 1, "RACEBRICK", FX_C_SHADOW, brand_s);
    gfx_text_center(cx, brand_y, "RACEBRICK", bc, brand_s);

    /* Big year + HAPPY NEW YEAR with drop shadow. */
    uint16_t yc = fx_dim(FX_C_GOLD, 0.35f + 0.65f * tf);
    gfx_text_center(cx + 1, year_y + 1, ys, FX_C_SHADOW, year_s);
    gfx_text_center(cx, year_y, ys, yc, year_s);
    uint16_t hc = fx_dim(FX_C_TEXT, 0.35f + 0.65f * tf);
    gfx_text_center(cx + 1, happy_y + 1, "HAPPY NEW YEAR", FX_C_SHADOW, happy_s);
    gfx_text_center(cx, happy_y, "HAPPY NEW YEAR", hc, happy_s);
}

void splash_fx_draw_frame(float t_sec) {
    fx_prepare();
    int prev_font = gfx_font_is_f1();
    gfx_set_font(0);
    gfx_set_scale(UI_SCALE);
    int ms = (int)(t_sec * 1000.0f + 0.5f);
    if (ms < 0) ms = 0;
    if (ms > SPLASH_FX_DURATION_MS) ms = SPLASH_FX_DURATION_MS;
    float ts = (float)ms / 1000.0f;

    uint16_t *fb = gfx_fb();
    gfx_flush_pending();   /* ensure no deferred clear can wipe direct writes */
    fx_draw_background(fb);
    fx_draw_stars(fb);
    fx_draw_rockets(fb, ms, false);
    fx_draw_particles(fb, ms, false);
    gfx_reset_view();
    gfx_set_offset(0, 0);
    gfx_set_scale(UI_SCALE);
    fx_draw_text(ts);

    gfx_reset_view();
    gfx_set_font(prev_font);
}

/* Erase the previous frame's text boxes (sky area above the horizon) before
 * incremental redraw; stars are redrawn afterwards. */
static void fx_erase_text(uint16_t *fb, float t_prev) {
    float tf = (t_prev - 0.30f) / 0.45f;
    if (tf <= 0.0f) return;
    int cx = UI_W / 2;
    fx_fill_rect_logical(fb, cx - 56, 5, 113, 18, FX_C_BG);
    fx_fill_rect_logical(fb, cx - 62, 41, 125, 38, FX_C_BG);
    fx_fill_rect_logical(fb, cx - 128, 85, 258, 24, FX_C_BG);
}

/* Incremental frame update for animation playback: erase the previous
 * frame's dynamic pixels/boxes, keep the static background, then draw the
 * new frame's dynamic pixels/text. Avoids rewriting the full 480x320
 * framebuffer every frame (~19->~27 fps on ST7796). */
static void fx_render_inc(uint16_t *fb, int prev_ms, int ms, float ts) {
    if (prev_ms >= 0) {
        fx_draw_rockets(fb, prev_ms, true);
        fx_draw_particles(fb, prev_ms, true);
        fx_erase_text(fb, (float)prev_ms / 1000.0f);
    }
    fx_draw_stars(fb);
    fx_draw_rockets(fb, ms, false);
    fx_draw_particles(fb, ms, false);
    gfx_reset_view();
    gfx_set_offset(0, 0);
    gfx_set_scale(UI_SCALE);
    fx_draw_text(ts);
    gfx_reset_view();
}

static void fx_local_str(char *out, size_t cap) {
    int64_t eff = 0;
    fx_effective_now(&eff, NULL);
    struct tm tm;
    if (eff >= FX_TIME_VALID_MIN && fx_tm_utc8((time_t)eff, &tm)) {
        snprintf(out, cap, "%04d-%02d-%02d %02d:%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min);
    } else {
        snprintf(out, cap, "--");
    }
}

void splash_fx_play(void) {
    fx_prepare();
    int64_t t0 = esp_timer_get_time();
    int frames = 0;
    int prev_ms = -1;
    int prev_font = gfx_font_is_f1();
    uint16_t *fb = gfx_fb();
    gfx_set_font(0);
    for (;;) {
        int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
        if (elapsed_ms >= SPLASH_FX_DURATION_MS) break;
        int ms = (int)elapsed_ms;
        if (prev_ms < 0) {
            gfx_flush_pending();
            splash_fx_draw_frame((float)ms / 1000.0f);
        } else {
            fx_render_inc(fb, prev_ms, ms, (float)ms / 1000.0f);
        }
        prev_ms = ms;
        lcd_flush(fb);
        frames++;
        int64_t target_us = t0 + (int64_t)frames * FX_FRAME_MS * 1000LL;
        int64_t now = esp_timer_get_time();
        if (target_us > now) {
            int64_t rem_ms = (target_us - now + 999) / 1000;
            if (rem_ms < 1) rem_ms = 1;
            vTaskDelay(pdMS_TO_TICKS(rem_ms));
        } else {
            vTaskDelay(1);
        }
    }
    /* Final frame: full clean redraw (all bursts faded, title/year/brand). */
    gfx_set_font(0);
    splash_fx_draw_frame((float)SPLASH_FX_DURATION_MS / 1000.0f);
    lcd_flush(fb);
    frames++;
    gfx_set_font(prev_font);
    int64_t dur_ms = (esp_timer_get_time() - t0) / 1000;
    char loc[32];
    fx_local_str(loc, sizeof loc);
    ESP_LOGI(TAG, "active local=%s active=%d year=%d frames=%d dur=%lldms src=%s",
             loc, splash_fx_newyear_active() ? 1 : 0,
             splash_fx_newyear_year(), frames, (long long)dur_ms,
             splash_fx_time_source());
}

void splash_fx_preview(void) {
    splash_fx_play();
    splash_fx_hold(true);
    char loc[32];
    fx_local_str(loc, sizeof loc);
    ESP_LOGI(TAG, "preview local=%s year=%d (window=%d)",
             loc, splash_fx_newyear_year(), splash_fx_newyear_active() ? 1 : 0);
}

void splash_fx_draw_at_ms(int ms) {
    if (ms < 0) ms = 0;
    if (ms > SPLASH_FX_DURATION_MS) ms = SPLASH_FX_DURATION_MS;
    splash_fx_draw_frame((float)ms / 1000.0f);
    lcd_flush(gfx_fb());
    splash_fx_hold(true);
}

void splash_fx_hold(bool on) {
    s_hold = on;
    s_hold_until_us = on ? (esp_timer_get_time() + 30000000LL) : 0;
}

bool splash_fx_holding(void) {
    if (!s_hold) return false;
    if (esp_timer_get_time() >= s_hold_until_us) {
        s_hold = false;
        return false;
    }
    return true;
}
