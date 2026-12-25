#include "app.h"
#include "gfx.h"
#include "lcd.h"
#include "util.h"
#include "battery.h"
#include "gps.h"
#include "buzzer.h"
#include "speech_pcm.h"
#include "i18n.h"
#include "font_extra.h"
#include "mpu6050.h"
#include "rowing.h"
#include "row_store.h"
#include "tstore.h"
#include "nav.h"
#include "rf_switch.h"
#include "btmap.h"
#include "netcfg.h"
#include "ws2812.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "log_store.h"
#include "race_store.h"
#include "math.h"
#include "string.h"
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <stddef.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

app_t g;
volatile bool g_ui_freeze = false;

/* ================= records ================= */
/* Section bests are accumulated by the engine over every lap, so they cover
 * the whole race and not just the first MAX_LAPS trace slots. */
static void section_best_from_engine(const engine_t *e, histrec_t *r) {
    for (int i = 0; i < MAX_SECTIONS; i++) {
        if (i < r->nsec) {
            r->secValid[i] = e->secValid[i];
            r->secBest[i] = e->secBest[i];
            r->secBestLap[i] = e->secBestLap[i];
        } else {
            r->secValid[i] = false;
            r->secBest[i] = 0;
            r->secBestLap[i] = 0;
        }
    }
}

static void record_from_engine(const char *date, float duration, int mode) {
    if (!g.log || g.engine.nLaps == 0) return;
    if (g.nlog >= HISTORY_RECORDS) {
        memmove(&g.log[0], &g.log[1], sizeof(histrec_t) * (HISTORY_RECORDS - 1));
        g.nlog = HISTORY_RECORDS - 1;
    }
    histrec_t *r = &g.log[g.nlog++];
    memset(r, 0, sizeof(*r));
    snprintf(r->trackName, sizeof(r->trackName), "%s", g.engine.track->name);
    snprintf(r->date, sizeof(r->date), "%s", date);
    r->mode = mode;
    r->duration = duration;
    int lapCount = g.engine.lapLogN;
    if (lapCount < 0) lapCount = 0;
    if (lapCount > HISTORY_LAPS) lapCount = HISTORY_LAPS;
    r->lapCount = lapCount;
    r->vehicle = (g.sessionVehicle & 0x0F) |
                 (g.engine.track->reverse ? 0x100 : 0);
    r->hasBest = g.engine.hasBestLap;
    r->bestTime = g.engine.bestTime;
    r->bestIndex = g.engine.bestIndex;
    for (int i = 0; i < lapCount; i++) {
        r->lapTime[i] = g.engine.lapLogTime[i];
        r->lapIndex[i] = g.engine.lapLogIndex[i];
    }
    r->nsec = g.engine.track->nsec;
    for (int i = 0; i < r->nsec; i++) r->sections[i] = g.engine.track->sections[i];
    section_best_from_engine(&g.engine, r);
    /* Only the first MAX_LAPS laps keep a trace, so fall back to the fastest
     * stored lap when the race best sits outside those slots. */
    const lap_t *best = NULL;
    if (g.engine.hasBestLap && g.engine.bestIndex >= 1 &&
        g.engine.bestIndex <= g.engine.nLaps) {
        best = &g.engine.laps[g.engine.bestIndex - 1];
    } else {
        for (int i = 0; i < g.engine.nLaps; i++) {
            if (!best || (g.engine.laps[i].time > 0 &&
                          g.engine.laps[i].time < best->time)) best = &g.engine.laps[i];
        }
    }
    if (best) {
        int nt = best->nTrace;
        if (nt < 0) nt = 0;
        if (nt > TRACE_MAX) nt = TRACE_MAX;
        r->nTrace = nt;
        memcpy(r->trace, best->trace, sizeof(pt_t) * nt);
    }
    if (!log_store_save(r)) ESP_LOGW("app", "race log flash save failed");
}

bool app_rec_reserve(int need) {
    if (need <= g.rec_cap) return true;
    int cap = g.rec_cap > 0 ? g.rec_cap : REC_INITIAL;
    while (cap < need) {
        if (cap > 1000000) { cap = 1000000; break; }
        cap *= 2;
    }
    if (need > cap) return false;   /* practical PSRAM ceiling */
    pt_t *p = (pt_t *)heap_caps_malloc(sizeof(pt_t) * (size_t)cap,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    if (g.rec_pts && g.rec_n > 0) memcpy(p, g.rec_pts, sizeof(pt_t) * (size_t)g.rec_n);
    free(g.rec_pts);
    g.rec_pts = p;
    g.rec_cap = cap;
    return true;
}

void app_rec_reset(void) {
    g.rec_n = 0;
    g.rec_dist = 0;
    g.rec_flash = 0;
    g.rec_flash_time = 0;
    g.rec_flash_lap = 0;
    g.rec_flash_color = 1;
    g.rec_disp_hdg = 0;
    g.rec_lap_n = 0;
    g.rec_lap_sel = 0;
    g.rec_sel_cursor = 0;
    g.rec_last_fix_seq = 0;
    g.rec_prev_fix_us = 0;
    g.rec_lap_start_us = 0;
    g.rec_lap_samples = 0;
    g.rec_lap_bad_fix = false;
    if (g.rec_cap <= 0) app_rec_reserve(REC_INITIAL);
}

void app_record_race(int mode) {
    if (!g.engine_valid || g.engine.logged) return;
    race_store_end(&g.engine);
    g.engine.logged = true;
    char date[20];
    snprintf(date, sizeof(date), "REC %02d", g.nlog + 1);
    record_from_engine(date, g.engine.time, mode);
}

/* ================= seed (js/app.js seedTracks/seedHistory) ================= */
static void seed_tracks(void) {
    for (int i = 0; i < TRACK_DEF_COUNT; i++) track_build_def(&g.tracks[i], i);
    /* sections from seedTracks() */
    g.tracks[0].nsec = 3; g.tracks[0].sections[0] = 0.26f; g.tracks[0].sections[1] = 0.55f; g.tracks[0].sections[2] = 0.8f;
    g.tracks[1].nsec = 2; g.tracks[1].sections[0] = 0.4f;  g.tracks[1].sections[1] = 0.72f;
    g.tracks[2].nsec = 2; g.tracks[2].sections[0] = 0.33f; g.tracks[2].sections[1] = 0.66f;
    g.ntracks = 1;   /* keep a single simulated sample track; real tracks are recorded */
}


/* ================= navigation ================= */
static int track_sort_cmp(const void *a, const void *b) {
    const track_t *ta = (const track_t *)a;
    const track_t *tb = (const track_t *)b;
    /* Highest revision first = most recently updated track. Equal revisions
     * are ordered by name as requested. */
    if (ta->revision != tb->revision)
        return ta->revision < tb->revision ? 1 : -1;
    int c = strcasecmp(ta->name, tb->name);
    if (c) return c;
    return strcmp(ta->name, tb->name);
}

void app_sort_tracks(void) {
    if (g.ntracks > 1) qsort(g.tracks, (size_t)g.ntracks, sizeof(g.tracks[0]), track_sort_cmp);
}

void app_go(scid_t id, int dir) {
    if (id != g.cur && g.cur != SC_CONFIRM) {
        /* Navigating to a screen already in the history must trim the
         * history instead of pushing a second copy. Otherwise "return to
         * Race Menu" leaves the finished race below it and Back re-enters
         * the timer (and repeated copies can also evict Home). */
        int existing = -1;
        for (int i = 0; i < g.back_n; i++) {
            if (g.back[i] == id) { existing = i; break; }
        }
        if (existing >= 0) {
            g.back_n = existing;
        } else {
            if (g.back_n >= (int)(sizeof(g.back) / sizeof(g.back[0]))) {
                memmove(&g.back[0], &g.back[1], sizeof(g.back[0]) * (sizeof(g.back) / sizeof(g.back[0]) - 1));
                g.back_n = (int)(sizeof(g.back) / sizeof(g.back[0])) - 1;
            }
            g.back[g.back_n++] = g.cur;
        }
    }
    g.prev_cur = g.cur;
    g.cur = id;
    g.dir = dir;
    g.screenT = 0;
    screens_enter(id);
}

void app_back(void) {
    if (g.back_n > 0) {
        scid_t dest = g.back[--g.back_n];
        g.prev_cur = g.cur;
        g.cur = dest;
        g.dir = -1;
        g.screenT = 0;
        screens_enter(dest);
        return;
    }
    app_go_home_to(0);
}

void app_go_home_to(int idx) {
    /* Home is a single-column 4-item list (SPORTS / NAV / MEDIA / SET).
     * Returning to the navigation root selects item `idx` and clears the
     * back stack so no finished workflow stays underneath it. */
    g.homeIndex = (idx >= 0 && idx < 4) ? idx : 0;
    app_go(SC_HOME, 1);
    g.back_n = 0;
}

void app_toast(const char *msg) {
    strncpy(g.toastMsg, msg, sizeof(g.toastMsg) - 1);
    g.toastMsg[sizeof(g.toastMsg) - 1] = 0;
    g.toastT = 1.4f;
}

/* ================= overlay (confirm modal) ================= */
void app_push_confirm(const char *text, const char *yes, const char *no,
                      action_fn on_yes, action_fn on_no) {
    if (g.set_snd_confirm) buzzer_play_id(SND_CONFIRM);
    g.overlay_active = true;
    g.overlay = SC_CONFIRM;
    strncpy(g.confirm_text, text, sizeof(g.confirm_text) - 1);
    g.confirm_text[sizeof(g.confirm_text) - 1] = 0;
    strncpy(g.confirm_yes, yes ? yes : "YES", sizeof(g.confirm_yes) - 1);
    strncpy(g.confirm_no, no ? no : "NO", sizeof(g.confirm_no) - 1);
    g.confirm_sel = 0;
    g.confirm_on_yes = on_yes;
    g.confirm_on_no = on_no;
}

void app_pop_overlay(void) {
    g.overlay_active = false;
    g.overlay = SC_COUNT;
}

static void confirm_choose(bool yes) {
    action_fn cb = yes ? g.confirm_on_yes : g.confirm_on_no;
    app_pop_overlay();
    if (cb) cb();
}

/* ================= event dispatch ================= */
static void confirm_handle(const event_t *ev) {
    if (ev->type == EV_PRESS && ev->button == BTN_HOME) { confirm_choose(false); return; }
    if ((ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_REPEAT)) {
        int dir = 0;
        if (ev->button == BTN_UP || ev->button == BTN_LEFT) dir = -1;
        else if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) dir = 1;
        if (dir) {
            g.confirm_sel = (g.confirm_sel + dir + 2) % 2;
            return;
        }
    }
    if (ev->type != EV_PRESS && ev->type != EV_DOUBLE) return;
    if (ev->button == BTN_PUSH) confirm_choose(g.confirm_sel == 0);
    else if (ev->button == BTN_BACK) confirm_choose(false);
}

/* HOME is ignored while a race / recording / timing session is running so a
 * stray tap cannot wipe the active state. */
static bool home_nav_blocked(void) {
    switch (g.cur) {
    case SC_RACING:
    case SC_RACING_RECORDED:
    case SC_NEW_TRACK_MARK_START:
    case SC_SECTION_MARKING:
    case SC_REC_PREVIEW:
    case SC_ROWING_TRAIN:
        return true;
    default:
        return false;
    }
}

void app_dispatch(const event_t *ev) {
    if (netcfg_transfer_active()) return;
    if (ev->type == EV_PRESS && ev->button == BTN_HOME) {
        if (g.overlay_active) { confirm_handle(ev); return; }   /* cancel / no */
        if (home_nav_blocked()) return;
        app_go_home_to(0);
        return;
    }
    if (g.overlay_active) confirm_handle(ev);
    else screens_handle(ev);
}

void app_update(float dt) {
    if (g.rec_flash > 0) {
        g.rec_flash -= dt;
        if (g.rec_flash < 0) g.rec_flash = 0;
    }
    if (g.perf_edit_anim > 0) {
        g.perf_edit_anim -= dt * 8.0f;
        if (g.perf_edit_anim < 0) g.perf_edit_anim = 0;
    }
    g.now += dt * 1000.0f;
    g.screenT += dt;
    if (g.toastT > 0) g.toastT -= dt;
    /* chime when GPS reaches a 3D fix */
    int fx = gps_get()->fix_type;
    if (fx >= 2 && g.prev_fix < 2 && g.set_snd_fix) buzzer_play_id(SND_FIX);
    g.prev_fix = fx;
    gnss_update(&g.gnss, dt);
    screens_update(dt);
}

/* ================= chrome ================= */
/* No top clock / LED bar / bottom status bar: pages use the full 240 px.
 * The LED effects live on the real WS2812 strip (ledfx_update), and the
 * per-page status is a compact overlay for screens that need it. */
static void render_status_overlay(void) {
    if (!g.status[0] || g.cur == SC_NAV || g.cur == SC_PHONE || g.cur == SC_MEDIA ||
        g.cur == SC_ROWING_TRAIN) return;
    int w = gfx_text_w(g.status, 0) + 10;
    if (w > UI_W - 8) w = UI_W - 8;
    int x = 4, y = UI_H - 18;
    gfx_pxbox(x, y, w, 17, PAL.line, 1, PAL.statusbg);
    gfx_text(x + 5, y + 2, g.status, g.statusColor, 0);
}

static void draw_multiline_center(int cx, int y, const char *s, uint16_t c, int scale, int lineH) {
    char line[64];
    int n = 0;
    for (const char *p = s;; p++) {
        if (*p == '\n' || *p == 0) {
            line[n] = 0;
            gfx_text_center(cx, y, line, c, scale);
            y += lineH;
            n = 0;
            if (*p == 0) break;
        } else if (n < 63) {
            line[n++] = *p;
        }
    }
}

static void hsv2rgb(float h, float s, float v, uint8_t *r, uint8_t *g, uint8_t *b) {
    h = fmodf(h, 360.0f); if (h < 0) h += 360.0f;
    float c = v * s;
    float x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float rr, gg, bb;
    if (h < 60) { rr = c; gg = x; bb = 0; }
    else if (h < 120) { rr = x; gg = c; bb = 0; }
    else if (h < 180) { rr = 0; gg = c; bb = x; }
    else if (h < 240) { rr = 0; gg = x; bb = c; }
    else if (h < 300) { rr = x; gg = 0; bb = c; }
    else { rr = c; gg = 0; bb = x; }
    *r = (uint8_t)((rr + m) * 255);
    *g = (uint8_t)((gg + m) * 255);
    *b = (uint8_t)((bb + m) * 255);
}


static float vdot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static void vcross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}
static bool vnorm(float v[3]) {
    float n = sqrtf(vdot(v, v));
    if (n < 1e-5f) return false;
    v[0] /= n; v[1] /= n; v[2] /= n;
    return true;
}

/* Real boot reference: subtract the measured gravity/bias vector and build a
 * gravity-level vehicle frame. Accelerometer alone cannot know yaw, so the
 * in-plane forward direction is the configured chip-long axis projected onto
 * the horizontal plane. */
void app_apply_imu_reference(const imu6_t *mean) {
    g.i_ox = mean->ax; g.i_oy = mean->ay; g.i_oz = mean->az;
    g.i_ogx = mean->gx; g.i_ogy = mean->gy; g.i_ogz = mean->gz;

    float up[3] = { mean->ax, mean->ay, mean->az };
    bool ok = vnorm(up);
    g.i_vaxis = 0;
    float am = fabsf(up[0]);
    if (fabsf(up[1]) > am) { am = fabsf(up[1]); g.i_vaxis = 1; }
    if (fabsf(up[2]) > am) { g.i_vaxis = 2; }
    if (!ok) {
        g.i_frame_ok = false;
        return;
    }

    /* Pick a board axis that is not parallel to gravity. */
    int longAxis = IMU_GM_LONG_AXIS;
    float fwd[3] = {0, 0, 0};
    for (int tries = 0; tries < 3; tries++) {
        fwd[0] = fwd[1] = fwd[2] = 0;
        fwd[longAxis] = IMU_GM_LONG_SIGN;
        float d = vdot(fwd, up);
        for (int k = 0; k < 3; k++) fwd[k] -= d * up[k];
        if (vnorm(fwd)) break;
        longAxis = (longAxis + 1) % 3;
    }
    if (!vnorm(fwd)) { g.i_frame_ok = false; return; }

    float lat[3] = {0, 0, 0};
    lat[IMU_GM_LAT_AXIS] = IMU_GM_LAT_SIGN;
    float d = vdot(lat, up);
    for (int k = 0; k < 3; k++) lat[k] -= d * up[k];
    vnorm(lat);

    float right[3];
    vcross(fwd, up, right);
    if (!vnorm(right)) { g.i_frame_ok = false; return; }
    if (vdot(right, lat) < 0) {
        right[0] = -right[0]; right[1] = -right[1]; right[2] = -right[2];
    }
    float worldUp[3];
    vcross(right, fwd, worldUp);
    if (vdot(worldUp, up) < 0) {
        right[0] = -right[0]; right[1] = -right[1]; right[2] = -right[2];
        vcross(right, fwd, worldUp);
    }
    vnorm(worldUp);

    g.i_fwd[0] = fwd[0]; g.i_fwd[1] = fwd[1]; g.i_fwd[2] = fwd[2];
    g.i_right[0] = right[0]; g.i_right[1] = right[1]; g.i_right[2] = right[2];
    g.i_up[0] = worldUp[0]; g.i_up[1] = worldUp[1]; g.i_up[2] = worldUp[2];
    g.i_frame_ok = true;
    /* 赛艇桨频检测器用同一个重力参考预置，消除起步瞬态 */
    rowing_set_gravity_ref(mean->ax, mean->ay, mean->az);
    ESP_LOGI("imu", "orientation: gravity=(%.2f,%.2f,%.2f) vaxis=%d", up[0], up[1], up[2], g.i_vaxis);
}

bool app_imu_axes(float ax, float ay, float az, float *right, float *forward, float *up) {
    if (!g.i_frame_ok) return false;
    float c[3] = { ax - g.i_ox, ay - g.i_oy, az - g.i_oz };
    *right = vdot(c, g.i_right);
    *forward = vdot(c, g.i_fwd);
    *up = vdot(c, g.i_up);
    return true;
}

/* Navigation progress: rainbow LEDs breathe; the number of bright LEDs grows
 * as the phone-reported remaining distance shrinks. */
static bool ledfx_nav_progress(void) {
    if (!btmap_nav_active()) return false;
    int rem = btmap_nav_remain();
    int total = btmap_nav_total();
    if (rem < 0 || total <= 0) return false;
    float p = 1.0f - (float)rem / (float)total;
    if (p < 0) p = 0;
    if (p > 1) p = 1;
    float t = (float)esp_timer_get_time() / 1000000.0f;
    float breath = 0.28f + 0.72f * (0.5f + 0.5f * sinf(t * 4.2f));
    float lit = p * LED_COUNT;
    for (int i = 0; i < LED_COUNT; i++) {
        uint8_t r, g, b;
        hsv2rgb(t * 55.0f + i * 36.0f, 1.0f, 1.0f, &r, &g, &b);
        float level;
        float d = (float)i + 0.5f;
        if (d <= lit) level = breath;
        else if (d < lit + 1.0f) level = breath * (lit + 1.0f - d);
        else level = 0.06f * breath;
        ws2812_set(i, (uint8_t)(r * level), (uint8_t)(g * level), (uint8_t)(b * level));
    }
    return true;
}

static void ledfx_rainbow(float speed) {
    float base = g.now / 1000.0f * speed;
    for (int i = 0; i < LED_COUNT; i++) {
        float hue = base + i * 36.0f;
        uint8_t r, gg, b;
        hsv2rgb(hue, 1.0f, 1.0f, &r, &gg, &b);
        ws2812_set(i, r, gg, b);
    }
}

static void ledfx_white_bar(float fraction, bool blink) {
    if (fraction < 0) fraction = 0;
    if (fraction > 1) fraction = 1;
    int lit = (int)(fraction * LED_COUNT + 0.5f);
    /* Slow breathing (about 2 s period) while a value is being adjusted. */
    uint8_t v = 255;
    if (blink) {
        float t = g.now / 1000.0f;
        float breath = 0.18f + 0.82f * (0.5f + 0.5f * sinf(t * 3.0f));
        v = (uint8_t)(255.0f * breath);
    }
    for (int i = 0; i < LED_COUNT; i++)
        ws2812_set(i, i < lit ? v : 0, i < lit ? v : 0, i < lit ? v : 0);
}

static bool ledfx_media_progress(void) {
    int pos = 0, dur = 0;
    if (!btmap_media_progress(&pos, &dur)) return false;
    float p = dur > 0 ? (float)pos / (float)dur : 0;
    if (p < 0) p = 0;
    if (p > 1) p = 1;
    int lit = (int)(p * LED_COUNT + 0.5f);
    bool playing = btmap_media_playing();
    uint16_t accent = btmap_album_accent565();
    uint8_t ar = 0, ag = 255, ab = 255;
    if (btmap_album_black_dominant()) {
        /* Mostly-black cover: use white LEDs. */
        ar = ag = ab = 255;
    } else if (accent) {
        ar = (uint8_t)(((accent >> 11) & 31) * 255 / 31);
        ag = (uint8_t)(((accent >> 5) & 63) * 255 / 63);
        ab = (uint8_t)((accent & 31) * 255 / 31);
    }
    for (int i = 0; i < LED_COUNT; i++) {
        if (i < lit) {
            uint8_t v = playing ? 255 : 80;
            ws2812_set(i, (uint8_t)((int)ar * v / 255),
                          (uint8_t)((int)ag * v / 255),
                          (uint8_t)((int)ab * v / 255));
        } else {
            ws2812_set(i, 0, 0, 0);
        }
    }
    return true;
}

static bool ledfx_gps_alert(void) {
    bool blue = g.gps_3d_blue_t > 0.0f;
    bool red = g.gps_3d_red_t > 0.0f;
    if (!blue && !red) return false;
    bool on = fmodf(g.now * 0.001f, 0.40f) < 0.20f;
    if (on) {
        uint8_t cr = blue ? 0 : 255;
        uint8_t cg = 0;
        uint8_t cb = blue ? 255 : 0;
        for (int i = 0; i < LED_COUNT; i++) ws2812_set(i, cr, cg, cb);
    }
    return true;
}

static bool ledfx_lap_flash(void) {
    if (g.rec_flash <= 0) return false;
    float elapsed = 2.0f - g.rec_flash;
    bool on = fmodf(elapsed, 0.40f) < 0.20f;
    if (on) {
        uint8_t cr = 255, cg = 255, cb = 0;
        if (g.rec_flash_color == 0) { cr = 0; }
        else if (g.rec_flash_color == 2) { cr = 255; cg = 0; cb = 255; }
        else { cr = 255; cg = 255; cb = 0; }
        for (int i = 0; i < LED_COUNT; i++) ws2812_set(i, cr, cg, cb);
    }
    return true;
}

/* per-screen WS2812 effects, kept in sync with the on-screen LED bar */
static void ledfx_update(void) {
    ws2812_set_brightness(g.set_ledbright);
    for (int i = 0; i < LED_COUNT; i++) ws2812_set(i, 0, 0, 0);

    switch (g.cur) {
    case SC_IMU_CALIB: {
        /* boot progress bar: light the LEDs one by one as calibration advances */
        float p = g.imu_progress / IMU_CALIB_MS;
        if (p < 0) p = 0; if (p > 1) p = 1;
        if (g.imu_phase == 1) p = 1;
        int lit = (int)(p * LED_COUNT + 0.5f);
        for (int i = 0; i < LED_COUNT; i++) {
            if (i < lit) ws2812_set(i, 255, 255, 255);
            else         ws2812_set(i, 0, 0, 0);
        }
        break;
    }
    case SC_HOME:
        ledfx_rainbow(70.0f);                    /* 2x slower than before */
        break;
    case SC_SETTINGS:
        if (g.set_edit) {
            float p = 0;
            if (g.sel == 0) p = g.set_brightness / 100.0f;
            else if (g.sel == 2) p = g.set_ledbright / 100.0f;
            else if (g.sel == 8) p = (g.perf_trig_g100 - 5) / 45.0f;
            ledfx_white_bar(p, true);
        } else {
            ledfx_rainbow(70.0f);
        }
        break;
    case SC_SOUND:
        if (g.sel == 0) ledfx_white_bar(g.set_sound_vol / 100.0f, true);
        break;
    case SC_MEDIA:
        ledfx_media_progress();
        break;
    case SC_BTN_DEBUG: {
        /* Hardware bring-up: chase one LED at a time so a broken pixel or
         * broken data/power segment can be identified by position. */
        int idx = (int)(g.now / 500.0f) % LED_COUNT;
        for (int i = 0; i < LED_COUNT; i++)
            ws2812_set(i, i == idx ? 255 : 0, i == idx ? 255 : 0, i == idx ? 255 : 0);
        break;
    }
    case SC_NAV:
    case SC_PHONE:
        ledfx_nav_progress();
        break;
    case SC_RACING:
    case SC_NEW_TRACK_MARK_START:
        if (ledfx_gps_alert()) break;
        ledfx_lap_flash();
        break;
    case SC_ROWING_TRAIN:
        if (g.row_state == 1 && ledfx_gps_alert()) break;
        row_ui_leds();
        break;
    case SC_RACING_RECORDED:
        if (ledfx_gps_alert()) break;
        if (ledfx_lap_flash()) break;
        for (int i = 0; i < LED_COUNT; i++) {
            if (g.leds[i] == 1) ws2812_set(i, 255, 0, 0);       /* slower -> red */
            else if (g.leds[i] == 2) ws2812_set(i, 0, 255, 0);  /* faster -> green */
            else if (g.leds[i] == 3) ws2812_set(i, 255, 255, 0); /* neutral -> yellow */
        }
        break;
    default: break;
    }
    ws2812_show();
}

static void render_battery(void) {
    int mv = battery_mv();
    bool wifi = netcfg_connected();
    uint16_t wc = wifi ? PAL.green : PAL.red;
    int y = 4;   /* global battery/WiFi indicator: top-right */

    if (mv <= 0) {
        const char *s = "WIFI";
        int w = gfx_text_w(s, 0) + 6;
        int x = UI_W - 4 - w;
        gfx_pxbox(x, y, w, 16, PAL.line, 1, PAL.panel);
        gfx_text(x + 3, y + 2, s, wc, 0);
        return;
    }

    char v[12], s[24];
    u_fmt_f(v, sizeof v, mv / 1000.0f, 2);
    int pct = (mv - 3300) * 100 / (4200 - 3300);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    snprintf(s, sizeof s, "%sV %d%%", v, pct);
    int tw = gfx_text_w(s, 0);
    int w = tw + 16;
    int x = UI_W - 4 - w;
    gfx_pxbox(x, y, w, 16, PAL.line, 1, PAL.panel);
    gfx_vline(x + 4, y + 10, 4, wc);
    gfx_vline(x + 7, y + 8, 6, wc);
    gfx_vline(x + 10, y + 6, 8, wc);
    uint16_t c = mv < 3400 ? PAL.red : (mv < 3600 ? PAL.orange : PAL.green);
    gfx_text(x + 14, y + 2, s, c, 0);
}

int app_perf_clear_ms, app_perf_screens_ms, app_perf_chrome_ms;

static void render_toast(void) {
    if (g.toastT <= 0 || !g.toastMsg[0]) return;
    int w = gfx_text_w(g.toastMsg, 1) + 18;
    if (w > UI_W - 20) w = UI_W - 20;
    int x = (UI_W - w) / 2;
    /* Temporarily replaces the bottom status pill area so it never covers
     * list rows, confirm buttons or page hints. */
    int h = 16, y = UI_H - 18;
    gfx_pxbox(x, y, w, h, PAL.cyan, 1, PAL.surface);
    gfx_text_center(UI_W / 2, y + 2, g.toastMsg, PAL.white, 1);
}

static void render_overlay(void) {
    gfx_dim(0, CONTENT_Y, UI_W, CONTENT_H, PAL.devicebg);
    int w = UI_W - 40, h = 140;
    int x = (UI_W - w) / 2, y = CONTENT_Y + (CONTENT_H - h) / 2;
    gfx_pxbox(x, y, w, h, PAL.cyan, 1, PAL.panel);
    draw_multiline_center(UI_W / 2, y + 18, g.confirm_text, PAL.white, 1, 16);
    int bw = 110, bh = 30, by = y + h - bh - 22;
    int bx1 = UI_W / 2 - bw - 8, bx2 = UI_W / 2 + 8;
    uint16_t b1 = (g.confirm_sel == 0) ? PAL.cyan : PAL.line;
    uint16_t b2 = (g.confirm_sel == 1) ? PAL.cyan : PAL.line;
    gfx_pxbox(bx1, by, bw, bh, b1, 1, (g.confirm_sel == 0) ? PAL.seltint : PAL.panel);
    gfx_pxbox(bx2, by, bw, bh, b2, 1, (g.confirm_sel == 1) ? PAL.seltint : PAL.panel);
    gfx_text_center(bx1 + bw / 2, by + (bh - 11) / 2, g.confirm_yes, (g.confirm_sel == 0) ? PAL.cyan : PAL.dim, 1);
    gfx_text_center(bx2 + bw / 2, by + (bh - 11) / 2, g.confirm_no, (g.confirm_sel == 1) ? PAL.cyan : PAL.dim, 1);
    gfx_text_center(UI_W / 2, y + h - 14, "ROTATE SELECT - PUSH OK - BACK NO", PAL.dim, 0);
}

void app_render(void) {
    static scid_t last_screen = SC_COUNT;
    bool home_static = (g.cur == SC_HOME && last_screen == SC_HOME &&
                        screens_home_cache_valid());
    if (!home_static) {
        int64_t t0 = esp_timer_get_time();
        gfx_reset_view();
        gfx_clear(PAL.stage);
        app_perf_clear_ms = (int)((esp_timer_get_time() - t0) / 1000);

        int64_t t1 = esp_timer_get_time();
        gfx_set_offset(0, CONTENT_Y);
        gfx_set_scale(UI_SCALE);
        gfx_set_clip(0, CONTENT_Y, UI_W, CONTENT_H);
        screens_render();

        if (g.overlay_active) render_overlay();
        app_perf_screens_ms = (int)((esp_timer_get_time() - t1) / 1000);
    } else {
        app_perf_clear_ms = 0;
        app_perf_screens_ms = 0;
        if (g.overlay_active) {
            gfx_reset_view();
            gfx_set_scale(UI_SCALE);
            gfx_set_offset(0, CONTENT_Y);
            gfx_set_clip(0, CONTENT_Y, UI_W, CONTENT_H);
            render_overlay();
        }
    }

    int64_t t2 = esp_timer_get_time();
    gfx_reset_view();
    gfx_set_scale(UI_SCALE);
    gfx_set_offset(0, CONTENT_Y);
    gfx_set_clip(0, CONTENT_Y, UI_W, CONTENT_H);
    screens_chrome();
    if (netcfg_transfer_active()) {
        const int bw = 220, bh = 46;
        int bx = (UI_W - bw) / 2, by = (UI_H - bh) / 2;
        gfx_pxbox(bx, by, bw, bh, PAL.yellow, 1, PAL.statusbg);
        gfx_text_center(bx + bw / 2, by + 10, "PHONE TRANSFER", PAL.yellow, 1);
        gfx_text_center(bx + bw / 2, by + 24, "PLEASE WAIT", PAL.white, 1);
    }
    bool phone_img = (g.cur == SC_PHONE && g.entered && btmap_has_frame());
    if (!phone_img) {
        render_status_overlay();
        render_battery();
    }
    render_toast();
    gfx_reset_view();
    ledfx_update();
    app_perf_chrome_ms = (int)((esp_timer_get_time() - t2) / 1000);
    last_screen = g.cur;
}

/* ================= persistent settings (NVS) ================= */
static void settings_load(void) {
    nvs_handle_t h;
    if (nvs_open("rb", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v;
    if (nvs_get_i32(h, "theme", &v) == ESP_OK) g.theme_light = v ? 1 : 0;
    if (nvs_get_i32(h, "uistyle", &v) == ESP_OK) g.ui_style = v ? 1 : 0;
    if (nvs_get_i32(h, "lang", &v) == ESP_OK) g.set_lang = v ? 1 : 0;
    if (nvs_get_i32(h, "bl", &v) == ESP_OK) g.set_brightness = v;
    if (nvs_get_i32(h, "ledcol", &v) == ESP_OK) g.set_ledcolor = v;
    if (nvs_get_i32(h, "ledbr", &v) == ESP_OK) g.set_ledbright = v;
    if (nvs_get_i32(h, "wifi", &v) == ESP_OK) g.set_wifi = v ? 1 : 0;
    if (nvs_get_i32(h, "bt2", &v) == ESP_OK) g.set_bt = v ? 1 : 0;
    if (nvs_get_i32(h, "rfant", &v) == ESP_OK) g.set_rfant = v ? 1 : 0;
    if (g.set_rfant < 0 || g.set_rfant > 1) g.set_rfant = 0;
    /* Rev.C: default buzzer OFF; old sndvol is migrated only after the user
     * changes it (sndv2 exists). */
    if (nvs_get_i32(h, "sndv2", &v) == ESP_OK) g.set_sound_vol = v;
    else g.set_sound_vol = 0;
    if (nvs_get_i32(h, "sndcfm", &v) == ESP_OK) g.set_snd_confirm = v ? 1 : 0;
    if (nvs_get_i32(h, "sndcal", &v) == ESP_OK) g.set_snd_calib = v ? 1 : 0;
    if (nvs_get_i32(h, "sndfix", &v) == ESP_OK) g.set_snd_fix = v ? 1 : 0;
    if (nvs_get_i32(h, "gpshz", &v) == ESP_OK) g.gps_rate_hz = v;
    if (nvs_get_i32(h, "mblack", &v) == ESP_OK) g.media_black_pct = v;
    if (nvs_get_i32(h, "mnear", &v) == ESP_OK) g.media_near_black = v;
    if (g.media_black_pct < 0) g.media_black_pct = 0;
    if (g.media_black_pct > 100) g.media_black_pct = 100;
    if (g.media_near_black < 0) g.media_near_black = 0;
    if (g.media_near_black > 100) g.media_near_black = 100;
    if (nvs_get_i32(h, "navmode", &v) == ESP_OK) g.nav_mode = v;
    if (nvs_get_i32(h, "navsat", &v) == ESP_OK) g.nav_sat = v;
    if (nvs_get_i32(h, "navzidx", &v) == ESP_OK) g.nav_zoom = v;
    else if (nvs_get_i32(h, "navzoom", &v) == ESP_OK) {
        /* migrate old percentage zoom (100 = 1x) to the new level index */
        g.nav_zoom = v >= 300 ? 0 : v >= 175 ? 1 : v >= 75 ? 2 : v >= 40 ? 3 : 4;
    }
    if (nvs_get_i32(h, "navfull", &v) == ESP_OK) g.nav_full = v ? 1 : 0;
    if (nvs_get_i32(h, "ptrig", &v) == ESP_OK) g.perf_trig_g100 = v;
    if (nvs_get_i32(h, "pmode", &v) == ESP_OK) g.perf_mode = v < 0 ? 0 : (v > 2 ? 2 : v);
    if (nvs_get_i32(h, "pa", &v) == ESP_OK) g.perf_speed_a = v;
    if (nvs_get_i32(h, "pb", &v) == ESP_OK) g.perf_speed_b = v;
    nvs_close(h);
}

void app_save_settings(void) {
    nvs_handle_t h;
    if (nvs_open("rb", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "theme", g.theme_light);
    nvs_set_i32(h, "uistyle", g.ui_style);
    nvs_set_i32(h, "lang", g.set_lang);
    nvs_set_i32(h, "bl", g.set_brightness);
    nvs_set_i32(h, "ledcol", g.set_ledcolor);
    nvs_set_i32(h, "ledbr", g.set_ledbright);
    nvs_set_i32(h, "wifi", g.set_wifi);
    nvs_set_i32(h, "bt2", g.set_bt);
    nvs_set_i32(h, "rfant", g.set_rfant);
    nvs_set_i32(h, "sndvol", g.set_sound_vol);
    nvs_set_i32(h, "sndv2", g.set_sound_vol);
    nvs_set_i32(h, "sndcfm", g.set_snd_confirm);
    nvs_set_i32(h, "sndcal", g.set_snd_calib);
    nvs_set_i32(h, "sndfix", g.set_snd_fix);
    nvs_set_i32(h, "gpshz", g.gps_rate_hz);
    nvs_set_i32(h, "mblack", g.media_black_pct);
    nvs_set_i32(h, "mnear", g.media_near_black);
    nvs_set_i32(h, "navmode", g.nav_mode);
    nvs_set_i32(h, "navsat", g.nav_sat);
    nvs_set_i32(h, "navzidx", g.nav_zoom);
    nvs_set_i32(h, "navfull", g.nav_full);
    nvs_set_i32(h, "ptrig", g.perf_trig_g100);
    nvs_set_i32(h, "pmode", g.perf_mode);
    nvs_set_i32(h, "pa", g.perf_speed_a);
    nvs_set_i32(h, "pb", g.perf_speed_b);
    nvs_commit(h);
    nvs_close(h);
}

/* ================= boot ================= */

static bool keep_migrated_log(const histrec_t *r, int *vehicle) {
    if (!r) return false;
    if (strcmp(r->trackName, "DS Karting") == 0 && r->lapCount == 8) {
        *vehicle = 1; return true;
    }
    if (strcmp(r->trackName, "DS Karting") == 0 && r->lapCount == 3) {
        *vehicle = 0; return true;
    }
    if (strcmp(r->trackName, "Y") == 0 && r->lapCount == 2 && r->duration > 120.0f) {
        *vehicle = 3; return true;
    }
    return false;
}

static int migrated_reverse(const char *name) {
    for (int i = 0; i < g.ntracks; i++)
        if (strcmp(g.tracks[i].name, name) == 0) return g.tracks[i].reverse ? 1 : 0;
    return 0;
}

void app_migrate_records_once(void) {
    nvs_handle_t h;
    if (nvs_open("maint", NVS_READWRITE, &h) != ESP_OK) return;
    uint8_t done = 0;
    if (nvs_get_u8(h, "race_cleanup_v1", &done) == ESP_OK && done) {
        nvs_close(h);
        return;
    }
    histrec_t *keep = (histrec_t *)heap_caps_malloc(
        sizeof(histrec_t) * HISTORY_RECORDS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!keep) { nvs_close(h); return; }
    int nk = 0;
    for (int i = 0; i < g.nlog; i++) {
        int veh = 0;
        if (!keep_migrated_log(&g.log[i], &veh)) continue;
        histrec_t r = g.log[i];
        r.vehicle = (veh & 0x0F) |
                    (migrated_reverse(r.trackName) ? 0x100 : 0);
        keep[nk++] = r;
    }
    log_store_clear();
    for (int i = 0; i < nk; i++) log_store_save(&keep[i]);
    free(keep);
    g.nlog = log_store_load(g.log, HISTORY_RECORDS);

    int raw_n = race_store_count();
    for (int slot = 0; slot < raw_n; slot++) {
        race_hdr_t rh;
        if (!race_store_info(slot, &rh)) continue;
        if (rh.lap_count == 0 || rh.sample_count == 0) race_store_delete(slot);
    }
    nvs_set_u8(h, "race_cleanup_v1", 1);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI("maint", "race records migrated: %d logs kept, empty sessions removed", nk);
}


static int recover_vehicle(const char *name, int laps) {
    if (strcmp(name, "DS Karting") == 0 && laps == 8) return 1;
    if (strcmp(name, "DS Karting") == 0 && laps == 3) return 0;
    if (strcmp(name, "Y") == 0 && laps == 2) return 3;
    return -1;
}

void app_recover_logs_once(void) {
    nvs_handle_t h;
    if (nvs_open("maint", NVS_READWRITE, &h) != ESP_OK) return;
    uint8_t done = 0;
    if (nvs_get_u8(h, "race_recover_v1", &done) == ESP_OK && done) {
        nvs_close(h);
        return;
    }
    int made = 0;
    int raw_n = race_store_count();
    for (int slot = 0; slot < raw_n; slot++) {
        race_hdr_t rh;
        if (!race_store_info(slot, &rh) || rh.lap_count == 0) continue;
        int veh = recover_vehicle(rh.track_name, rh.lap_count);
        if (veh < 0) continue;
        histrec_t r;
        memset(&r, 0, sizeof(r));
        snprintf(r.trackName, sizeof(r.trackName), "%s", rh.track_name);
        strcpy(r.date, "REC");
        r.mode = rh.mode;
        r.duration = rh.duration_ms / 1000.0f;
        r.lapCount = rh.lap_count > HISTORY_LAPS ? HISTORY_LAPS : rh.lap_count;
        r.vehicle = (veh & 0x0F) |
                    (migrated_reverse(rh.track_name) ? 0x100 : 0);
        int best_lap = 0;
        float best_time = 0;
        for (int i = 0; i < r.lapCount; i++) {
            r.lapTime[i] = rh.lap_time[i];
            r.lapIndex[i] = i + 1;
            if (r.lapTime[i] > 0 && (best_time <= 0 || r.lapTime[i] < best_time)) {
                best_time = r.lapTime[i];
                best_lap = i + 1;
            }
        }
        if (best_lap > 0) {
            r.hasBest = true;
            r.bestTime = best_time;
            r.bestIndex = best_lap;
            track_t *tr = NULL;
            for (int i = 0; i < g.ntracks; i++)
                if (strcmp(g.tracks[i].name, rh.track_name) == 0) { tr = &g.tracks[i]; break; }
            int total = 0;
            for (uint32_t i = 0; i < rh.sample_count; i++) {
                race_sample_t sm;
                if (!race_store_read_sample(slot, (int)i, &sm)) break;
                if (sm.lap == best_lap && (sm.flags & 1)) total++;
            }
            int step = total > TRACE_MAX ? (total + TRACE_MAX - 1) / TRACE_MAX : 1;
            int seen = 0, n = 0;
            for (uint32_t i = 0; i < rh.sample_count && n < TRACE_MAX; i++) {
                race_sample_t sm;
                if (!race_store_read_sample(slot, (int)i, &sm)) break;
                if (sm.lap != best_lap || !(sm.flags & 1)) continue;
                if ((seen++ % step) != 0) continue;
                double lat = sm.lat_e7 / 1e7, lon = sm.lon_e7 / 1e7;
                if (tr && tr->geo && tr->nscale > 1e-9f) {
                    r.trace[n++] = track_geo_to_norm(tr, lat, lon);
                } else {
                    pt_t q = { (float)lon, (float)lat };
                    r.trace[n++] = q;
                }
            }
            r.nTrace = n;
        }
        if (log_store_save(&r)) made++;
    }
    g.nlog = log_store_load(g.log, HISTORY_RECORDS);
    nvs_set_u8(h, "race_recover_v1", 1);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI("maint", "recovered %d Race Logs from raw sessions", made);
}

typedef struct {
    uint32_t count;
    perf_record_t rec[PERF_REC_MAX];
} perf_blob_t;

static void perf_records_load(void) {
    nvs_handle_t h;
    if (nvs_open("rb", NVS_READONLY, &h) != ESP_OK) return;
    perf_blob_t *blob = (perf_blob_t *)heap_caps_malloc(
        sizeof(perf_blob_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (blob) {
        size_t len = sizeof(*blob);
        if (nvs_get_blob(h, "perfrec2", blob, &len) == ESP_OK &&
            len >= offsetof(perf_blob_t, rec) && blob->count <= PERF_REC_MAX) {
            g.perf_rec_n = (int)blob->count;
            if (g.perf_rec_n > 0 && g.perf_records)
                memcpy(g.perf_records, blob->rec,
                       sizeof(perf_record_t) * (size_t)g.perf_rec_n);
        }
        free(blob);
    }
    nvs_close(h);
}

static void perf_records_save(void) {
    nvs_handle_t h;
    if (nvs_open("rb", NVS_READWRITE, &h) != ESP_OK) return;
    perf_blob_t *blob = (perf_blob_t *)heap_caps_calloc(
        1, sizeof(perf_blob_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (blob) {
        blob->count = (uint32_t)g.perf_rec_n;
        if (g.perf_rec_n > 0)
            memcpy(blob->rec, g.perf_records,
                   sizeof(perf_record_t) * (size_t)g.perf_rec_n);
        nvs_set_blob(h, "perfrec2", blob, sizeof(*blob));
        nvs_commit(h);
        free(blob);
    }
    nvs_close(h);
}

void app_perf_record_add(int mode, int speed_a, int speed_b,
                         float seconds, float distance_m,
                         const perf_sample_t *samples, int sample_count) {
    if (!g.perf_records) return;
    if (g.perf_rec_n >= PERF_REC_MAX) {
        memmove(&g.perf_records[1], &g.perf_records[0],
                sizeof(perf_record_t) * (PERF_REC_MAX - 1));
        g.perf_rec_n = PERF_REC_MAX - 1;
    } else {
        memmove(&g.perf_records[1], &g.perf_records[0],
                sizeof(perf_record_t) * (size_t)g.perf_rec_n);
        g.perf_rec_n++;
    }
    perf_record_t *r = &g.perf_records[0];
    memset(r, 0, sizeof(*r));
    r->mode = (uint8_t)mode;
    r->speed_a = (int16_t)speed_a;
    r->speed_b = (int16_t)speed_b;
    r->seconds = seconds;
    r->distance_m = distance_m;
    r->timestamp = (uint32_t)time(NULL);
    snprintf(r->car, sizeof(r->car), "unknown");
    if (samples && sample_count > 0) {
        if (sample_count > PERF_CURVE_POINTS) sample_count = PERF_CURVE_POINTS;
        r->sample_count = (uint16_t)sample_count;
        memcpy(r->samples, samples, sizeof(perf_sample_t) * (size_t)sample_count);
    }
    perf_records_save();
}

bool app_perf_rename(int index, const char *car) {
    if (!g.perf_records || index < 0 || index >= g.perf_rec_n) return false;
    snprintf(g.perf_records[index].car, sizeof(g.perf_records[index].car), "%s",
             car && car[0] ? car : "unknown");
    perf_records_save();
    return true;
}

void app_init(void) {
    memset(&g, 0, sizeof(g));
    g.seed = esp_random();
    u_srand(g.seed);
    g.simSpeed = 1.0f;
    g.set_brightness = START_BRIGHTNESS;
    g.set_ledcolor = 0;
    g.set_ledbright = START_LED_BRIGHT;
    g.set_sound_vol = START_SOUND_VOL;
    g.set_bt = 1;
    g.set_rfant = 0;   /* internal antenna by default (GPIO8 low) */
    g.set_snd_confirm = true; g.set_snd_calib = true; g.set_snd_fix = true;
    g.gps_rate_hz = 10;
    g.media_black_pct = 50;
    g.media_near_black = 40;
    g.nav_mode = 0;
    g.nav_sat = 60;
    g.nav_zoom = NAV_ZOOM_DEFAULT;
    g.nav_full = 0;
    g.perf_trig_g100 = START_PERF_TRIG;
    g.perf_speed_a = 60;
    g.perf_speed_b = 160;
    g.theme_light = START_THEME_LIGHT ? 1 : 0;
    g.ui_style = 0;
    g.set_lang = 1;
    /* load persisted settings */
    esp_err_t nv = nvs_flash_init();
    if (nv == ESP_ERR_NVS_NO_FREE_PAGES || nv == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    settings_load();
    rf_switch_set(g.set_rfant ? 1 : 0);   /* apply persisted antenna choice */
    font_extra_load();
    g.perf_records = (perf_record_t *)heap_caps_malloc(
        sizeof(perf_record_t) * PERF_REC_MAX,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    perf_records_load();
    btmap_set_color_tuning(g.media_near_black, g.media_black_pct);
    theme_set_style(g.ui_style);
    theme_set(g.theme_light);
    i18n_set_lang(g.set_lang);
    gfx_set_font(g.ui_style);
    lcd_set_brightness(g.set_brightness);
    ws2812_init();
    ws2812_set_brightness(g.set_ledbright);
    buzzer_set_volume(g.set_sound_vol);
    mpu_init(&g.imu);
    g.imu_ok = mpu6050_init();
    if (g.imu_ok) {
        /* Treat the boot pose as the IMU zero point: average a few samples and
         * keep them as the offset. This removes gravity + mounting angle, so the
         * live values become driving G (0 at rest, whatever the board is tilted). */
        float sx = 0, sy = 0, sz = 0, rx = 0, ry = 0, rz = 0, tp;
        int n = 0;
        for (int i = 0; i < 16; i++) {
            float ax, ay, az, gx, gy, gz;
            if (mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp)) {
                sx += ax; sy += ay; sz += az; rx += gx; ry += gy; rz += gz; n++;
            }
            vTaskDelay(pdMS_TO_TICKS(6));
        }
        if (n) {
            imu6_t mean = { sx / n, sy / n, sz / n, rx / n, ry / n, rz / n };
            app_apply_imu_reference(&mean);
            ESP_LOGI("imu", "boot zero: a(%d,%d,%d)mg  r(%d,%d,%d)mdps  vaxis=%d",
                     (int)(g.i_ox * 1000), (int)(g.i_oy * 1000), (int)(g.i_oz * 1000),
                     (int)(g.i_ogx * 1000), (int)(g.i_ogy * 1000), (int)(g.i_ogz * 1000),
                     g.i_vaxis);
        }
    }
    gnss_init(&g.gnss);
    if (!g.rec_lap_data) {
        g.rec_lap_data = (reclap_t *)heap_caps_malloc(sizeof(reclap_t) * REC_FUSION_LAPS,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!g.log) {
        g.log = (histrec_t *)heap_caps_malloc(sizeof(histrec_t) * HISTORY_RECORDS,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!g.log) ESP_LOGE("main", "race log RAM alloc failed");
    }
    if (!g.tracks) {
        g.tracks = (track_t *)heap_caps_malloc(sizeof(track_t) * MAX_TRACKS,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!g.tracks) {
            ESP_LOGE("main", "track table alloc failed");
            return;
        }
    }
    seed_tracks();
    g.tracks[0].store_slot = -1;   /* seed sample until a flash track exists */
    /* Load tracks from external flash; if empty, persist the built-in sample
     * once so the external-flash path is exercised on first boot. */
    if (tstore_begin()) {
        if (tstore_count() == 0) {
            if (tstore_save(0, &g.tracks[0])) {
                g.tracks[0].store_slot = 0;
                ESP_LOGI("tstore", "external flash sample track saved: %s",
                         g.tracks[0].name);
            }
        }
        g.ntracks = 0;
        int head_slots[TSTORE_EXT_SLOTS];
        int nheads = tstore_head_slots(head_slots, TSTORE_EXT_SLOTS);
        for (int k = 0; k < nheads && g.ntracks < MAX_TRACKS; k++) {
            int s = head_slots[k];
            if (tstore_load(s, &g.tracks[g.ntracks])) {
                g.tracks[g.ntracks].store_slot = s;
                g.ntracks++;
            }
        }
        app_sort_tracks();
        if (g.ntracks > 0) {
            track_t *verify = (track_t *)malloc(sizeof(track_t));
            if (verify) {
                if (tstore_load(0, verify) && verify->N == TRK_N) {
                    ESP_LOGI("tstore", "flash track verify OK: slot=0 points=%d len=%.1fm",
                             verify->N, (double)verify->lengthM);
                }
                free(verify);
            }
        }
    }
    /* Give legacy raw sessions stable UUIDs/track revision references without
     * touching their 16-byte telemetry stream. */
    race_store_migrate();
    race_store_hash_migrate();

    if (g.log) {
        /* histrec is deliberately device-local: it powers the on-device
         * RACE LOG list/detail preview. It is not uploaded to the App/Cloud. */
        g.nlog = log_store_load(g.log, HISTORY_RECORDS);
    }
    nav_start();
    nav_set_mode(g.nav_mode, g.nav_sat);
    nav_set_zoom_level(g.nav_zoom);
    g.nav_zoom = nav_zoom_level();
    nav_set_fullscreen(g.nav_full != 0);
    /* 赛艇：IMU 采集任务（100Hz）+ 训练记录存储 + UI 缓冲 */
    rowing_init();
    row_store_init();
    row_ui_init();
    /* bring the module up in its 1 Hz idle mode; a GNSS page bumps it later */
    gps_set_rate(1);
    app_go(SC_IMU_CALIB, 1);
#if RB_BOOT_VOICE
    /* bench: play the test phrase once at boot so the amp/speaker path can be
     * checked without a console. Set RB_BOOT_VOICE to 0 in config.h to drop it. */
    buzzer_play_pcm8(kSpeechPcm, SPEECH_PCM_LEN, SPEECH_PCM_RATE, 1.0f);
#endif
}

/* ================= autoplay demo ================= */
#if !BTN_ENABLE
typedef struct { btn_id_t btn; float releaseAt; bool active; } pending_t;
static pending_t s_auto;
static scid_t s_auto_last = SC_COUNT;
static float s_auto_t = 0;
static int s_auto_step = 0;
static int s_settings_tours = 0;
static bool s_hist_visited = false;

static void auto_release_check(void) {
    if (s_auto.active && g.now >= s_auto.releaseAt) {
        input_release(s_auto.btn);
        s_auto.active = false;
    }
}
static void auto_tap(btn_id_t b) {
    if (s_auto.active) return;
    input_press(b);
    s_auto.btn = b; s_auto.releaseAt = g.now + 130.0f; s_auto.active = true;
}
static void auto_hold(btn_id_t b, float ms) {
    if (s_auto.active) return;
    input_press(b);
    s_auto.btn = b; s_auto.releaseAt = g.now + ms; s_auto.active = true;
}

void app_autopilot(float dt) {
    (void)dt;
    auto_release_check();
    if (s_auto_last != g.cur) { s_auto_last = g.cur; s_auto_t = 0; s_auto_step = 0; return; }
    s_auto_t += dt;
    if (s_auto.active) return;
    if (g.overlay_active) {
        if (s_auto_t > 1.4f) { auto_tap(BTN_OK); s_auto_t = 0; }
        return;
    }
    switch (g.cur) {
    case SC_IMU_CALIB:
        if (s_auto_t > 4.0f) { auto_tap(BTN_OK); s_auto_t = 0; }
        break;
    case SC_HOME:
        s_settings_tours = 0;
        s_hist_visited = false;
        if (s_auto_t > 2.0f) {
            if (g.demoCycle % 3 == 0) { auto_tap(BTN_OK); }
            else if (g.demoCycle % 3 == 1) { auto_tap(BTN_DOWN); }
            else { auto_tap(BTN_UP); }
            g.demoCycle++;
            s_auto_t = 0;
        }
        break;
    case SC_MODE_SELECT:
        if (s_auto_t > 1.6f) { auto_tap(BTN_OK); s_auto_t = 0; }
        break;
    case SC_NEW_TRACK_MARK_START:
        if (s_auto_t > 2.4f) { auto_tap(BTN_PUSH); s_auto_t = 0; }
        break;
    case SC_RACING:
        if (s_auto_t > 5.0f) {
            if (s_auto_step < 3) { auto_tap(BTN_UP); s_auto_step++; }
            else { auto_hold(BTN_BACK, 900.0f); }
            s_auto_t = 0;
        }
        break;
    case SC_RACING_RECORDED:
        if (s_auto_t > 5.0f) { auto_tap(BTN_BACK); s_auto_t = 0; }
        break;
    case SC_FLASH:
        if (s_auto_t > 3.0f) { auto_tap(BTN_BACK); s_auto_t = 0; }
        break;
    case SC_LAP_SELECT:
        if (s_auto_t > 2.0f) { auto_tap(BTN_OK); s_auto_t = 0; }
        break;
    case SC_SECTION_MARKING:
        if (s_auto_t > 2.0f) { auto_tap(BTN_OK); s_auto_t = 0; }
        break;
    case SC_VEHICLE_SELECT:
        if (s_auto_t > 1.6f) { auto_tap(BTN_OK); s_auto_t = 0; }
        break;
    case SC_TRACK_NAMING:
        if (s_auto_t > 1.6f) { auto_tap(BTN_OK); s_auto_t = 0; }
        break;
    case SC_TRACK_LIST:
        if (s_auto_t > 1.6f) { auto_tap(BTN_OK); s_auto_t = 0; }
        break;
    case SC_HISTORY:
        if (s_hist_visited) { if (s_auto_t > 1.2f) { auto_tap(BTN_BACK); s_auto_t = 0; } break; }
        if (s_auto_step == 0 && s_auto_t > 1.4f) { auto_tap(BTN_OK); s_auto_step = 1; s_auto_t = 0; }
        else if (s_auto_step == 1 && s_auto_t > 2.4f) { auto_tap(BTN_OK); s_auto_step = 2; s_auto_t = 0; }
        break;
    case SC_HISTORY_DETAIL:
        if (s_auto_t > 3.0f) { s_hist_visited = true; auto_tap(BTN_BACK); s_auto_t = 0; }
        break;
    case SC_TRACK_EDIT:
        if (s_auto_step == 0 && s_auto_t > 1.4f) { auto_tap(BTN_OK); s_auto_step = 1; s_auto_t = 0; }
        else if (s_auto_step == 1 && s_auto_t > 1.6f) { auto_tap(BTN_OK); s_auto_step = 2; s_auto_t = 0; }
        else if (s_auto_step == 2 && s_auto_t > 1.2f) { auto_tap(BTN_BACK); s_auto_step = 3; s_auto_t = 0; }
        else if (s_auto_step == 3 && s_auto_t > 1.2f) { auto_tap(BTN_BACK); s_auto_step = 4; s_auto_t = 0; }
        break;
    case SC_SETTINGS:
        if (s_settings_tours > 0) {
            if (s_auto_t > 1.0f) { auto_tap(BTN_BACK); s_settings_tours = 0; s_auto_t = 0; }
            break;
        }
        /* note: sel starts on BRIGHTNESS (row 0); move down first so the demo
         * never touches the backlight while we are testing brightness = 0 */
        if (s_auto_step == 0 && s_auto_t > 1.4f) { auto_tap(BTN_OK); s_auto_step = 1; s_auto_t = 0; }
        else if (s_auto_step == 1 && s_auto_t > 0.8f) { auto_tap(BTN_DOWN); s_auto_step = 2; s_auto_t = 0; }  /* LED COLOR */
        else if (s_auto_step == 2 && s_auto_t > 0.8f) { auto_tap(BTN_DOWN); s_auto_step = 3; s_auto_t = 0; }  /* THEME */
        else if (s_auto_step == 3 && s_auto_t > 1.0f) { auto_tap(BTN_PUSH); s_auto_step = 4; s_auto_t = 0; }  /* toggle theme */
        else if (s_auto_step >= 4 && s_auto_step <= 7 && s_auto_t > 0.6f) { auto_tap(BTN_DOWN); s_auto_step++; s_auto_t = 0; } /* -> GNSS */
        else if (s_auto_step == 8 && s_auto_t > 1.0f) { s_settings_tours = 1; auto_tap(BTN_OK); s_auto_step = 9; s_auto_t = 0; }
        break;
    case SC_GPS_DEBUG:
        if (s_auto_step == 0 && s_auto_t > 2.0f) { auto_tap(BTN_DOWN); s_auto_step = 1; s_auto_t = 0; } /* sub-page */
        else if (s_auto_step == 1 && s_auto_t > 2.0f) { auto_tap(BTN_BACK); s_auto_step = 2; s_auto_t = 0; }
        break;
    default:
        break;
    }
}
#else
void app_autopilot(float dt) { (void)dt; }
#endif
