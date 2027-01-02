#include "app.h"
#include "input.h"
#include "gfx.h"
#include "lcd.h"
#include "util.h"
#include "battery.h"
#include "gps.h"
#include "buzzer.h"
#include "audio.h"
#include "music.h"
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
#include "cloud_sync.h"
#include "splash_fx.h"
#include "netcfg.h"
#include "ml307c.h"
#include "discovery.h"
#include "ws2812.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "log_store.h"
#include "race_store.h"
#include "storage_layout.h"
#include "staging.h"
#include "perf_store.h"
#include "track_img.h"
#include "track_sat.h"
#include "math.h"
#include "string.h"
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <stddef.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

app_t g;
volatile bool g_ui_freeze = false;

/* ================= boot IMU-CALIB diagnostics ================= */
/* RTC_NOINIT survives software resets (and watchdog resets) without NVS wear.
 * Cold power may leave garbage/invalid magic; current boot is still recorded. */
#define BOOT_CAL_MAGIC 0x42434C32u
typedef struct {
    uint32_t magic;
    uint32_t seq;
    int32_t  last_reset_reason;
    int32_t  last_entered;
    int32_t  last_completed;
    int32_t  last_skip_key;
    char     last_skip_reason[24];
    char     last_complete_via[12];
    int64_t  last_screen_ms;
    int32_t  this_reset_reason;
    int32_t  this_entered;
    int32_t  this_completed;
    int32_t  this_skip_key;
    char     this_skip_reason[24];
    char     this_complete_via[12];
    int64_t  this_enter_us;
    int64_t  this_enter_ms;
    int64_t  this_leave_us;
    int64_t  this_screen_ms;
    int32_t  this_ignored;
    int32_t  this_last_ignored_key;
} boot_cal_rtc_t;

static RTC_NOINIT_ATTR boot_cal_rtc_t s_bootcal;
static bool s_bootcal_ready;

static const char *bootcal_key_name(int k) {
    switch (k) {
    case BTN_UP: return "UP";
    case BTN_DOWN: return "DOWN";
    case BTN_LEFT: return "LEFT";
    case BTN_RIGHT: return "RIGHT";
    case BTN_PUSH: return "PUSH";
    case BTN_BACK: return "BACK";
    case BTN_HOME: return "HOME";
    default: return "-";
    }
}

static const char *bootcal_reset_name(int r) {
    switch (r) {
    case 1: return "poweron";
    case 2: return "ext";
    case 3: return "sw";
    case 4: return "panic";
    case 5: return "int_wdt";
    case 6: return "task_wdt";
    case 7: return "wdt";
    case 8: return "deepsleep";
    case 9: return "brownout";
    default: return "other";
    }
}

static void boot_cal_begin(void) {
    if (s_bootcal_ready) return;
    s_bootcal_ready = true;
    boot_cal_rtc_t prev;
    bool have = (s_bootcal.magic == BOOT_CAL_MAGIC);
    if (have) prev = s_bootcal;
    else memset(&prev, 0, sizeof prev);
    memset(&s_bootcal, 0, sizeof s_bootcal);
    s_bootcal.magic = BOOT_CAL_MAGIC;
    s_bootcal.seq = have ? prev.seq + 1 : 1;
    if (have) {
        s_bootcal.last_reset_reason = prev.this_reset_reason;
        s_bootcal.last_entered = prev.this_entered;
        s_bootcal.last_completed = prev.this_completed;
        s_bootcal.last_skip_key = prev.this_skip_key;
        snprintf(s_bootcal.last_skip_reason, sizeof s_bootcal.last_skip_reason,
                 "%s", prev.this_skip_reason[0] ? prev.this_skip_reason : "-");
        snprintf(s_bootcal.last_complete_via, sizeof s_bootcal.last_complete_via,
                 "%s", prev.this_complete_via[0] ? prev.this_complete_via : "-");
        s_bootcal.last_screen_ms = prev.this_screen_ms;
    } else {
        s_bootcal.last_reset_reason = -1;
        s_bootcal.last_entered = -1;
        s_bootcal.last_completed = -1;
        s_bootcal.last_skip_key = -1;
        snprintf(s_bootcal.last_skip_reason, sizeof s_bootcal.last_skip_reason, "no_rtc_prev");
        snprintf(s_bootcal.last_complete_via, sizeof s_bootcal.last_complete_via, "-");
        s_bootcal.last_screen_ms = -1;
    }
    s_bootcal.this_reset_reason = (int32_t)esp_reset_reason();
    s_bootcal.this_skip_key = -1;
    s_bootcal.this_last_ignored_key = -1;
    ESP_LOGI("bootcal",
             "begin seq=%u reset=%d(%s) last(entered=%d completed=%d skip=%s(%d) reason=%s screen_ms=%lld)",
             (unsigned)s_bootcal.seq, (int)s_bootcal.this_reset_reason,
             bootcal_reset_name((int)s_bootcal.this_reset_reason),
             (int)s_bootcal.last_entered, (int)s_bootcal.last_completed,
             bootcal_key_name((int)s_bootcal.last_skip_key),
             (int)s_bootcal.last_skip_key, s_bootcal.last_skip_reason,
             (long long)s_bootcal.last_screen_ms);
}

void app_boot_cal_enter(void) {
    boot_cal_begin();
    int64_t now = esp_timer_get_time();
    s_bootcal.this_entered = 1;
    s_bootcal.this_completed = 0;
    s_bootcal.this_skip_key = -1;
    s_bootcal.this_skip_reason[0] = 0;
    s_bootcal.this_complete_via[0] = 0;
    s_bootcal.this_enter_us = now;
    s_bootcal.this_enter_ms = now / 1000;
    s_bootcal.this_leave_us = 0;
    s_bootcal.this_screen_ms = 0;
    int sd = 0, fd = 0, lb = -1, lr = 0, lt = 0;
    input_boot_diag(&sd, &fd, &lb, &lr, &lt);
    ESP_LOGI("bootcal",
             "ENTER IMU_CALIB reset=%d(%s) uptime=%lldms lock_rem=%dms scan_drop=%d flush_drop=%d last_drop=%s",
             (int)s_bootcal.this_reset_reason,
             bootcal_reset_name((int)s_bootcal.this_reset_reason),
             (long long)(now / 1000), lr, sd, fd, bootcal_key_name(lb));
}

void app_boot_cal_leave(int to_screen) {
    if (!s_bootcal_ready || !s_bootcal.this_entered || s_bootcal.this_leave_us != 0) return;
    int64_t now = esp_timer_get_time();
    s_bootcal.this_leave_us = now;
    s_bootcal.this_screen_ms = (now - s_bootcal.this_enter_us) / 1000;
    if (!s_bootcal.this_completed && s_bootcal.this_skip_key < 0) {
        s_bootcal.this_skip_key = -1;
        snprintf(s_bootcal.this_skip_reason, sizeof s_bootcal.this_skip_reason,
                 "left_to_%d", to_screen);
    }
    ESP_LOGI("bootcal", "LEAVE IMU_CALIB to=%d completed=%d via=%s skip=%s(%d) reason=%s screen_ms=%lld",
             to_screen, (int)s_bootcal.this_completed,
             s_bootcal.this_complete_via[0] ? s_bootcal.this_complete_via : "-",
             bootcal_key_name((int)s_bootcal.this_skip_key),
             (int)s_bootcal.this_skip_key,
             s_bootcal.this_skip_reason[0] ? s_bootcal.this_skip_reason : "-",
             (long long)s_bootcal.this_screen_ms);
}

void app_boot_cal_complete(const char *how) {
    if (!s_bootcal_ready) return;
    s_bootcal.this_completed = 1;
    snprintf(s_bootcal.this_complete_via, sizeof s_bootcal.this_complete_via,
             "%s", how && *how ? how : "unknown");
    ESP_LOGI("bootcal", "COMPLETE via=%s since_enter=%lldms ns=%d",
             s_bootcal.this_complete_via,
             s_bootcal.this_enter_us ? (long long)((esp_timer_get_time() - s_bootcal.this_enter_us) / 1000) : 0,
             g.imu_ns);
}

void app_boot_cal_skip(btn_id_t key, const char *reason) {
    if (!s_bootcal_ready) return;
    s_bootcal.this_completed = 0;
    s_bootcal.this_skip_key = (int32_t)key;
    snprintf(s_bootcal.this_skip_reason, sizeof s_bootcal.this_skip_reason,
             "%s", reason && *reason ? reason : "skip");
    ESP_LOGW("bootcal", "SKIP key=%s(%d) reason=%s since_enter=%lldms",
             bootcal_key_name((int)key), (int)key, s_bootcal.this_skip_reason,
             s_bootcal.this_enter_us ? (long long)((esp_timer_get_time() - s_bootcal.this_enter_us) / 1000) : 0);
}

void app_boot_cal_ignored(btn_id_t key) {
    if (!s_bootcal_ready) return;
    s_bootcal.this_ignored++;
    s_bootcal.this_last_ignored_key = (int32_t)key;
    ESP_LOGI("bootcal", "IGNORED key=%s during boot input lock", bootcal_key_name((int)key));
}

void app_boot_cal_report(char *out, int cap) {
    if (!out || cap <= 0) return;
    boot_cal_begin();
    int sd = 0, fd = 0, lb = -1, lr = 0, lt = 0;
    input_boot_diag(&sd, &fd, &lb, &lr, &lt);
    snprintf(out, (size_t)cap,
             "boot_cal seq=%u this(reset=%d/%s entered=%d completed=%d via=%s skip=%s(%d) reason=%s enter_ms=%lld screen_ms=%lld ignored=%d last_ign=%s) lock=%d/%dms scan_drop=%d flush_drop=%d last_drop=%s | last(reset=%d/%s entered=%d completed=%d via=%s skip=%s(%d) reason=%s screen_ms=%lld)",
             (unsigned)s_bootcal.seq,
             (int)s_bootcal.this_reset_reason,
             bootcal_reset_name((int)s_bootcal.this_reset_reason),
             (int)s_bootcal.this_entered, (int)s_bootcal.this_completed,
             s_bootcal.this_complete_via[0] ? s_bootcal.this_complete_via : "-",
             bootcal_key_name((int)s_bootcal.this_skip_key),
             (int)s_bootcal.this_skip_key,
             s_bootcal.this_skip_reason[0] ? s_bootcal.this_skip_reason : "-",
             (long long)s_bootcal.this_enter_ms,
             (long long)s_bootcal.this_screen_ms,
             (int)s_bootcal.this_ignored,
             bootcal_key_name((int)s_bootcal.this_last_ignored_key),
             lr, lt, sd, fd, bootcal_key_name(lb),
             (int)s_bootcal.last_reset_reason,
             bootcal_reset_name((int)s_bootcal.last_reset_reason),
             (int)s_bootcal.last_entered, (int)s_bootcal.last_completed,
             s_bootcal.last_complete_via[0] ? s_bootcal.last_complete_via : "-",
             bootcal_key_name((int)s_bootcal.last_skip_key),
             (int)s_bootcal.last_skip_key, s_bootcal.last_skip_reason,
             (long long)s_bootcal.last_screen_ms);
}

/* ================= records ================= */
/* Raw sessions in the external racing pool are the single source of truth.
 * app_reload_logs() rebuilds the PSRAM summary cache from them. */
void app_reload_logs(void) {
    if (g.log) {
        log_store_free_all(g.log, g.nlog);
        g.log = NULL;
    }
    g.nlog = 0;
    int n = log_store_load_all(&g.log);
    g.nlog = n;
    if (n > 0 && !g.log) g.nlog = 0;
}

bool app_tracks_reserve(int need) {
    if (need <= g.tracks_cap && g.tracks) return true;
    int cap = g.tracks_cap > 0 ? g.tracks_cap : 16;
    while (cap < need) cap *= 2;
    track_t *p = (track_t *)heap_caps_malloc(sizeof(track_t) * (size_t)cap,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    if (g.tracks && g.ntracks > 0)
        memcpy(p, g.tracks, sizeof(track_t) * (size_t)g.ntracks);
    free(g.tracks);
    g.tracks = p;
    g.tracks_cap = cap;
    return true;
}

static void record_from_engine(const char *date, float duration, int mode) {
    (void)date; (void)duration; (void)mode;
    app_reload_logs();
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
    if (g.rec_lap_checked && g.rec_lap_checked_cap > 0)
        memset(g.rec_lap_checked, 0, sizeof(bool) * (size_t)g.rec_lap_checked_cap);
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
    int vcode = (g.sessionVehicle & 0x0F) |
                ((g.engine.track && g.engine.track->reverse) ? VEH_REVERSE_FLAG : 0);
    race_store_set_active_vehicle(vcode);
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
    if (g.cur == SC_SOUND && id != SC_SOUND) music_stop();
    if (g.cur == SC_IMU_CALIB && id != SC_IMU_CALIB) app_boot_cal_leave((int)id);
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
    if (id == SC_IMU_CALIB) app_boot_cal_enter();
}

void app_back(void) {
    if (g.back_n > 0) {
        scid_t dest = g.back[--g.back_n];
        if ((int)dest < 0 || dest >= SC_COUNT || dest == SC_CONFIRM) {
            app_go_home_to(0);
            return;
        }
        if (g.cur == SC_SOUND && dest != SC_SOUND) music_stop();
        if (g.cur == SC_IMU_CALIB && dest != SC_IMU_CALIB) app_boot_cal_leave((int)dest);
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
    /* Home is a single-column 4-item list
     * (SPORTS / NAVIGATION / MEDIA / SETTINGS); RACING lives in Sports.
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
    if (screens_slate_active()) return;
    if (screens_save_busy()) return;   /* ignore all input incl. HOME while saving */
    if (input_boot_locked()) {
        if (ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_DOUBLE ||
            ev->type == EV_TRIPLE)
            app_boot_cal_ignored(ev->button);
        return;
    }
    if (ev->type == EV_PRESS && ev->button == BTN_HOME) {
        if (g.overlay_active) { confirm_handle(ev); return; }   /* cancel / no */
        if (home_nav_blocked()) return;
        if (g.cur == SC_IMU_CALIB) app_boot_cal_skip(BTN_HOME, "home_key");
        app_go_home_to(0);
        return;
    }
    if (g.overlay_active) confirm_handle(ev);
    else screens_handle(ev);
}

/* Cold-boot New Year FX deferred replay: boot_splash() could not play
 * because RTC was invalid and no usable NVS date; after 4G/GPS sets a valid
 * clock, play once while still in the early boot/calibration/home window.
 * Power-save never replays; UI/calibration state is untouched. */
static void splash_fx_deferred_check(void) {
    if (!splash_fx_defer_pending()) return;
    int64_t up_ms = esp_timer_get_time() / 1000;
    if (up_ms > 120000LL) {
        splash_fx_defer_clear();
        ESP_LOGI("splashfx", "deferred expired uptime=%lldms screen=%d",
                 (long long)up_ms, (int)g.cur);
        return;
    }
    if (g.power_save) return;
    if (g.cur != SC_IMU_CALIB && g.cur != SC_HOME) return;
    if (!splash_fx_rtc_valid()) return;
    if (splash_fx_newyear_active()) {
        if (g.overlay_active) return;
        splash_fx_defer_clear();
        ESP_LOGI("splashfx", "deferred replay start uptime=%lldms screen=%d",
                 (long long)up_ms, (int)g.cur);
        splash_fx_play();
        ESP_LOGI("splashfx", "deferred replay done uptime=%lldms screen=%d",
                 (long long)(esp_timer_get_time() / 1000), (int)g.cur);
    } else {
        splash_fx_defer_clear();
        ESP_LOGI("splashfx", "deferred cleared inactive uptime=%lldms screen=%d",
                 (long long)up_ms, (int)g.cur);
    }
}

void app_update(float dt) {
    splash_fx_time_poll();
    {
        char cm[48];
        if (cloud_sync_take_toast(cm, sizeof cm)) app_toast(cm);
    }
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
    /* MIC TEST workflow (SOUND item 5): poll engine, toast phase changes. */
    {
        static int s_mic_prev = 0;
        int ph = audio_mic_test_phase();
        float prog = audio_mic_test_progress();
        int pct = (int)(prog * 20.0f + 0.5f) * 5;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        g.mic_test_phase = ph;
        g.mic_test_pct = pct;
        if (ph != s_mic_prev) {
            if (ph == AUDIO_TEST_REC) app_toast("MIC TEST REC");
            else if (ph == AUDIO_TEST_PLAY) app_toast("MIC TEST PLAY");
            else if (ph == AUDIO_TEST_DONE) app_toast("MIC TEST DONE");
            else if (ph == AUDIO_TEST_FAIL) app_toast("MIC TEST FAIL");
            s_mic_prev = ph;
        }
    }
    /* Latch new 4G speed-test results into app state (worker task computes). */
    static uint32_t s_4g_seq;
    ml307c_speedtest_t tr;
    if (ml307c_speedtest_get(&tr) && tr.seq != 0 && tr.seq != s_4g_seq) {
        s_4g_seq = tr.seq;
        g.fourg_testing = tr.running;
        g.fourg_test_state = tr.running ? 1 : (tr.ok ? 2 : 3);
        g.fourg_test_kbps10 = tr.nav_kbps10;
        g.fourg_test_ttfb_ms = tr.nav_ttfb_ms;
        g.fourg_test_total_ms = tr.nav_total_ms;
        g.fourg_test_bytes = tr.nav_bytes;
        g.fourg_test_csq = tr.csq;
        snprintf(g.fourg_test_msg, sizeof g.fourg_test_msg, "%s", tr.msg);
        if (!tr.running) app_toast(tr.ok ? tr.msg : "4G TEST FAIL");
    }
    /* chime when GPS reaches a 3D fix */
    int fx = gps_get()->fix_type;
    if (fx >= 2 && g.prev_fix < 2 && g.set_snd_fix) buzzer_play_id(SND_FIX);
    g.prev_fix = fx;
    gnss_update(&g.gnss, dt);
    screens_update(dt);
    track_sat_poll();   /* main-task apply/save/refresh for satellite fetch */
    splash_fx_deferred_check();
}

/* ================= chrome ================= */
/* No top clock / LED bar / bottom status bar: pages use the full 240 px.
 * The LED effects live on the real WS2812 strip (ledfx_update), and the
 * per-page status is a compact overlay for screens that need it. */
static void render_status_overlay(void) {
    if (!g.status[0] || g.cur == SC_NAV || g.cur == SC_PHONE || g.cur == SC_MEDIA ||
        g.cur == SC_ROWING_TRAIN || g.cur == SC_HOME ||
        g.cur == SC_TRACK_LIST || g.cur == SC_TRACK_EDIT) return;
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
    /* While playing, breathe smoothly over ~2 s from near 0 to 100% of the
     * configured LED BRIGHT (the global ws2812_set_brightness() below then
     * scales that peak to the exact Settings percentage: 30% -> 30% peak).
     * Paused keeps the static dim level. */
    uint8_t v = 80;
    if (playing) {
        float t = (float)esp_timer_get_time() / 1000000.0f;
        float breath = 0.5f - 0.5f * cosf(t * 3.14159265f);   /* 2.0 s period */
        if (breath < 0.02f) breath = 0.02f;
        v = (uint8_t)(breath * 255.0f + 0.5f);
    }
    for (int i = 0; i < LED_COUNT; i++) {
        if (i < lit) {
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

void lap_flash_led_rgb(uint8_t color, uint8_t *r, uint8_t *g, uint8_t *b) {
    uint8_t cr = 255, cg = 255, cb = 0;   /* 1 = yellow (slower/equal) */
    if (color == 0) { cr = 0; cg = 255; cb = 0; }          /* green: faster */
    else if (color == 2) { cr = 255; cg = 0; cb = 255; }   /* magenta: session best */
    if (r) *r = cr;
    if (g) *g = cg;
    if (b) *b = cb;
}

bool lap_flash_led_on(float rec_flash) {
    if (rec_flash <= 0.0f) return false;
    float elapsed = 2.0f - rec_flash;
    return fmodf(elapsed, 0.40f) < 0.20f;   /* 0.2 s on / 0.2 s off */
}

static bool ledfx_lap_flash(void) {
    if (g.rec_flash <= 0) return false;
    if (lap_flash_led_on(g.rec_flash)) {
        uint8_t cr, cg, cb;
        lap_flash_led_rgb(g.rec_flash_color, &cr, &cg, &cb);
        for (int i = 0; i < LED_COUNT; i++) ws2812_set(i, cr, cg, cb);
    }
    return true;
}

/* Diff LED bar: red (slow, left 4..0) / green (fast, right 5..9) only;
 * neutral is all-off (no yellow). Shared by SC_RACING and
 * SC_RACING_RECORDED when GPS alert / lap flash are inactive. */
static void ledfx_diff_bar(void) {
    for (int i = 0; i < LED_COUNT; i++) {
        if (g.leds[i] == 1) ws2812_set(i, 255, 0, 0);       /* slower -> red */
        else if (g.leds[i] == 2) ws2812_set(i, 0, 255, 0);  /* faster -> green */
        else ws2812_set(i, 0, 0, 0);                        /* neutral/off (no yellow) */
    }
}

/* per-screen WS2812 effects, kept in sync with the on-screen LED bar */
static void ledfx_update(void) {
    ws2812_set_brightness(app_effective_led_brightness());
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
            /* Root row 0 = BRIGHTNESS; DISPLAY row 3 = LED BRIGHT;
             * DRIVE & SENSORS row 1 = LAUNCH G. */
            if (g.settings_cat == 0 && g.sel == 0) p = g.set_brightness / 100.0f;
            else if (g.settings_cat == 1 && g.sel == 3) p = g.set_ledbright / 100.0f;
            else if (g.settings_cat == 4 && g.sel == 1) p = (g.perf_trig_g100 - 5) / 45.0f;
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
        if (ledfx_gps_alert()) break;
        if (ledfx_lap_flash()) break;
        ledfx_diff_bar();
        break;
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
        ledfx_diff_bar();
        break;
    default: break;
    }
    ws2812_show();
}

/* Top-right chrome: [4G pill] [WiFi logo] [battery icon + percent].
 * All widths are shared with app_top_chrome_left() so page titles and
 * top-right text stay clear on 360x240 and 320x240 logical canvases. */
#define CHROME_Y 4
#define CHROME_MARGIN 4
#define CHROME_GAP 4
#define WIFI_LOGO_W 17
#define WIFI_LOGO_H 13

static int battery_pct_from_mv(int mv) {
    if (mv <= 0) return -1;
    int pct = (mv - 3300) * 100 / (4200 - 3300);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

static void battery_pct_text(char *out, size_t cap) {
    int pct = battery_pct_from_mv(battery_mv());
    if (pct < 0) snprintf(out, cap, "--%%");
    else snprintf(out, cap, "%d%%", pct);
}

static int battery_pill_width(void) {
    /* Fit the current percentage text exactly ("9%" / "96%" / "100%") so the
     * right padding after '%' is always just 3 px instead of a blank digit.
     * Left pad 4 + battery icon 14 + gap 2 + percent text + right pad 3. */
    char s[8];
    battery_pct_text(s, sizeof s);
    return 4 + 14 + 2 + gfx_text_w(s, 0) + 3;
}

static int fourg_pill_width(void) {
    return 3 + gfx_text_w("4G", 0) + 2 + 9 + 3;
}

int app_top_chrome_left(void) {
    int bw = battery_pill_width();
    int batt_left = UI_W - CHROME_MARGIN - bw;
    int wifi_left = batt_left - CHROME_GAP - WIFI_LOGO_W;
    return wifi_left - CHROME_GAP - fourg_pill_width();
}

static int fourg_bars(int csq, bool online) {
    if (csq >= 0 && csq <= 31)
        return csq >= 28 ? 5 : csq >= 22 ? 4 : csq >= 16 ? 3
             : csq >= 10 ? 2 : csq >= 4 ? 1 : 0;
    if (online) return 3;   /* linked, CSQ not polled yet */
    return 0;
}

uint32_t app_chrome_key(void) {
    uint32_t h = 2166136261u;
    #define KH(v) do { h ^= (uint32_t)(v); h *= 16777619u; } while (0)
    int pct = battery_pct_from_mv(battery_mv());
    KH(pct + 1);                         /* 0 = unknown (mv<=0) */
    KH(netcfg_connected() ? 2 : netcfg_running() ? 1 : 0);
    ml307c_state_t st = ml307c_state();
    KH((int)st);
    KH(fourg_bars(ml307c_csq(), st == ML307C_ONLINE));
    KH(g.power_save ? 1 : 0);
    #undef KH
    return h;
}

/* 4G status pill: "4G" text + 5 CSQ signal bars; green=online, yellow=
 * probing/configuring/connecting, red=offline, grey=off/no module/off. */
static void render_4g_pill(int right_edge, int y) {
    ml307c_state_t st = ml307c_state();
    int csq = ml307c_csq();
    bool online = (st == ML307C_ONLINE);
    bool busy = (st == ML307C_PROBING || st == ML307C_CONFIGURING ||
                 st == ML307C_CONNECTING);
    uint16_t col = online ? PAL.green
                 : busy ? PAL.yellow
                 : (st == ML307C_OFFLINE ? PAL.red : PAL.dim);
    int bars = fourg_bars(csq, online);
    const char *txt = "4G";
    int tw = gfx_text_w(txt, 0);
    int w = fourg_pill_width();
    int x = right_edge - w;
    if (x < 2) x = 2;
    gfx_pxbox(x, y, w, 16, PAL.line, 1, PAL.panel);
    gfx_text(x + 3, y + 2, txt, col, 0);
    int bx = x + 3 + tw + 2;
    for (int i = 0; i < 5; i++) {
        int bh = 2 + i * 2;     /* 2..10 px, baseline y+12 */
        gfx_vline(bx + i * 2, y + 12 - bh, bh, i < bars ? col : PAL.line2);
    }
}

static uint16_t wifi_logo_color(void) {
    if (netcfg_connected()) return PAL.green;
    if (!netcfg_running()) return PAL.dim;   /* off / power save */
    return PAL.red;                          /* enabled, not connected */
}

/* Standard WiFi fan (3 arcs + dot) drawn as a small logical bitmap so it
 * scales cleanly on both 320x240 and 480x320 panels. */
static const char *const WIFI_LOGO[WIFI_LOGO_H] = {
    "......#####......",
    "...###########...",
    "..####.....####..",
    ".###....#....###.",
    ".#...#######...#.",
    "...####...####...",
    "...##.......##...",
    "......#####......",
    ".....#######.....",
    ".................",
    ".......###.......",
    ".......###.......",
    ".......###.......",
};

static void draw_wifi_logo(int x, int y, uint16_t col) {
    for (int r = 0; r < WIFI_LOGO_H; r++) {
        const char *row = WIFI_LOGO[r];
        for (int c = 0; c < WIFI_LOGO_W; c++)
            if (row[c] == '#') gfx_pixel(x + c, y + r, col);
    }
}

static void draw_battery_icon(int x, int y, int pct, uint16_t col) {
    /* Body x..x+11 / y..y+8, terminal nub 2x5 on the right. */
    gfx_rect(x, y, 12, 9, col);
    gfx_fill(x + 12, y + 2, 2, 5, col);
    if (pct >= 0) {
        int fw = (pct * 10 + 50) / 100;
        if (pct > 0 && fw < 1) fw = 1;
        if (fw > 10) fw = 10;
        if (fw > 0) gfx_fill(x + 1, y + 2, fw, 5, col);
    }
}

static void render_battery(void) {
    int mv = battery_mv();
    int pct = battery_pct_from_mv(mv);
    int y = CHROME_Y;

    /* Battery pill: icon + percentage (no voltage), colored by percentage. */
    int bw = battery_pill_width();
    int bx = UI_W - CHROME_MARGIN - bw;
    uint16_t bc = pct < 0 ? PAL.dim
                : pct < 15 ? PAL.red
                : pct < 30 ? PAL.orange : PAL.green;
    gfx_pxbox(bx, y, bw, 16, PAL.line, 1, PAL.panel);
    draw_battery_icon(bx + 4, y + 4, pct, bc);
    char s[8];
    battery_pct_text(s, sizeof s);
    gfx_text(bx + 20, y + 2, s, bc, 0);

    /* Independent WiFi logo to the left of the battery pill. */
    int wx = bx - CHROME_GAP - WIFI_LOGO_W;
    draw_wifi_logo(wx, y + 1, wifi_logo_color());

    /* 4G pill to the left of the WiFi logo. */
    render_4g_pill(wx - CHROME_GAP, y);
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

static uint32_t static_screen_key(scid_t id, bool *cacheable) {
    uint32_t h = 2166136261u;
    #define KH(v) do { h ^= (uint32_t)(v); h *= 16777619u; } while (0)
    if (screens_save_busy()) {
        /* Save progress page only needs a full redraw when the percentage or
         * theme changes; skipping unchanged frames keeps the save loop fast. */
        race_save_info_t si;
        race_store_save_get_info(&si);
        *cacheable = true;
        KH(g.theme_light); KH(g.ui_style); KH(g.set_lang);
        KH(si.percent / 4); KH(si.samples); KH(id);
        return h;
    }
    if (id == SC_SETTINGS) {
        *cacheable = true;
        KH(app_chrome_key());
        KH(g.sel); KH(g.entered); KH(g.set_edit);
        KH(g.settings_cat); KH(g.settings_sel);
        for (int si = 0; si < 5; si++) KH(g.settings_cat_sel[si]);
        KH(g.power_save);
        KH(g.audio_out);
        KH(g.set_brightness); KH(g.set_ledbright);
        KH(g.set_bt); KH(g.gps_rate_hz); KH(g.perf_trig_g100);
        KH(g.theme_light); KH(g.ui_style); KH(g.set_lang);
        KH(rf_switch_get());
        KH(g.fourg_testing); KH(g.fourg_test_state);
        KH(g.fourg_test_kbps10); KH(g.fourg_test_ttfb_ms);
        KH(g.fourg_test_csq);
        return h;
    }
    if (id == SC_FLASH) {
        *cacheable = true;
        KH(app_chrome_key());
        KH(g.theme_light); KH(g.ui_style); KH(g.set_lang);
        KH(tstore_count()); KH(tstore_capacity()); KH(tstore_using_ext());
        KH(perf_store_count());
        KH(race_store_count()); KH(race_store_used_bytes());
        KH(row_store_count()); KH(row_store_used_bytes());
        KH(storage_layout_ready()); KH(storage_layout_ext_size());
        KH(storage_layout_moto_bytes());
        return h;
    }
    if (id == SC_ACCOUNT) {
        *cacheable = true;
        KH(app_chrome_key());
        KH(g.theme_light); KH(g.ui_style); KH(g.set_lang);
        KH(g.power_save);
        KH(cloud_sync_bound_known() ? 1 : 0);
        KH(cloud_sync_bound() ? 1 : 0);
        const char *acct = cloud_sync_account();
        for (const char *p = acct; p && *p; p++) KH((uint8_t)*p);
        KH((int64_t)cloud_sync_last_sync_time());
        KH(cloud_sync_pending_count());
        KH(cloud_sync_track_ui_gen());
        KH(netcfg_connected() ? 1 : 0);
        KH(ml307c_online() ? 1 : 0);
        return h;
    }
    if (id == SC_SOUND) {
        *cacheable = true;
        KH(app_chrome_key());
        KH(g.sel); KH(screens_sound_edit_active());
        KH(g.set_sound_vol); KH(g.set_snd_confirm);
        KH(g.set_snd_calib); KH(g.set_snd_fix);
        KH(g.theme_light); KH(g.ui_style); KH(g.set_lang);
        KH(g.mic_test_phase); KH(g.mic_test_pct);
        KH(music_available() ? 1 : 0);
        const music_hdr_t *mh = music_header();
        KH(mh ? mh->data_crc32 : 0);
        KH(music_is_playing() ? 1 : 0);
        KH(music_progress_pct());
        KH(music_position_ms() / 1000u);   /* 1 Hz elapsed-time refresh, not per-frame */
        return h;
    }
    if (id == SC_TRACK_LIST || id == SC_TRACK_EDIT) {
        /* Static cache while the Tracks page is idle (only re-render when the
         * selection, track table, satellite generation or theme changes). */
        *cacheable = true;
        KH(app_chrome_key());
        KH(id); KH(id == SC_TRACK_LIST ? g.cursor : g.sel);
        KH(g.ntracks); KH(tstore_count()); KH(tstore_capacity());
        KH(g.theme_light); KH(g.ui_style); KH(g.set_lang);
        KH(track_img_generation());
        KH(cloud_sync_track_ui_gen());
        for (int i = 0; i < g.ntracks; i++) {
            const track_t *t = &g.tracks[i];
            KH(t->store_slot); KH(t->revision);
            KH(t->id.b[0]); KH(t->id.b[7]); KH(t->id.b[15]);
            KH((uint8_t)t->name[0]); KH((uint8_t)t->name[1]);
            KH((uint8_t)t->name[2]); KH((uint8_t)t->name[3]);
        }
        return h;
    }
    #undef KH
    *cacheable = false;
    return 0;
}

bool app_render(void) {
    static scid_t last_screen = SC_COUNT;
    static bool s_static_valid;
    static scid_t s_static_id = SC_COUNT;
    static uint32_t s_static_key;
    static bool s_static_overlay_prev;
    static bool s_static_toast_prev;
    if (screens_slate_active()) {
        /* Full-screen clap slate: no chrome, status pill, battery, toast or
         * overlay; only the slate is drawn. Force a full redraw afterwards. */
        gfx_reset_view();
        gfx_set_scale(UI_SCALE);
        gfx_set_offset(0, CONTENT_Y);
        gfx_set_clip(0, CONTENT_Y, UI_W, CONTENT_H);
        gfx_clear(RGB565(0xff, 0xff, 0xff));
        screens_render();
        gfx_reset_view();
        ledfx_update();
        last_screen = SC_COUNT;
        s_static_valid = false;
        s_static_id = SC_COUNT;
        s_static_overlay_prev = g.overlay_active;
        s_static_toast_prev = false;
        app_perf_clear_ms = 0;
        app_perf_screens_ms = 0;
        app_perf_chrome_ms = 0;
        return true;
    }
    bool had_toast = (g.toastT > 0 && g.toastMsg[0]);
    bool saving = screens_save_busy();
    bool home_static = (g.cur == SC_HOME && last_screen == SC_HOME &&
                        screens_home_cache_valid() &&
                        !saving &&
                        !g.overlay_active && !s_static_overlay_prev &&
                        !had_toast && !s_static_toast_prev);
    bool key_ok = false;
    uint32_t skey = static_screen_key(g.cur, &key_ok);
    bool static_skip = (!home_static && key_ok && s_static_valid &&
                        s_static_id == g.cur && s_static_key == skey &&
                        !g.overlay_active && !s_static_overlay_prev &&
                        !had_toast && !s_static_toast_prev &&
                        !netcfg_transfer_active());
    if (static_skip) {
        app_perf_clear_ms = 0;
        app_perf_screens_ms = 0;
    } else if (!home_static) {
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
    if (!static_skip && key_ok) {
        s_static_valid = true;
        s_static_id = g.cur;
        s_static_key = skey;
    } else if (!key_ok) {
        s_static_valid = false;
    }
    s_static_overlay_prev = g.overlay_active;
    s_static_toast_prev = had_toast;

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
    if (!saving) {
        if (!phone_img) {
            render_status_overlay();
            render_battery();
        }
        render_toast();
    }
    gfx_reset_view();
    ledfx_update();
    app_perf_chrome_ms = (int)((esp_timer_get_time() - t2) / 1000);
    last_screen = g.cur;
    return !static_skip;
}

/* ================= persistent settings (NVS) ================= */
static bool s_nvs_ready;

static bool ensure_nvs(void) {
    if (s_nvs_ready) return true;
    esp_err_t nv = nvs_flash_init();
    if (nv == ESP_ERR_NVS_NO_FREE_PAGES || nv == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nv = nvs_flash_init();
    }
    s_nvs_ready = (nv == ESP_OK);
    return s_nvs_ready;
}

static void settings_load(void) {
    nvs_handle_t h;
    if (!ensure_nvs() || nvs_open("rb", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v;
    if (nvs_get_i32(h, "theme", &v) == ESP_OK) g.theme_light = v ? 1 : 0;
    if (nvs_get_i32(h, "uistyle", &v) == ESP_OK) g.ui_style = v ? 1 : 0;
    if (nvs_get_i32(h, "lang", &v) == ESP_OK) g.set_lang = v ? 1 : 0;
    if (nvs_get_i32(h, "bl", &v) == ESP_OK) g.set_brightness = v;
    if (nvs_get_i32(h, "ledbr", &v) == ESP_OK) g.set_ledbright = v;
    if (nvs_get_i32(h, "wifi", &v) == ESP_OK) g.set_wifi = v ? 1 : 0;
    if (nvs_get_i32(h, "bt2", &v) == ESP_OK) g.set_bt = v ? 1 : 0;
    if (nvs_get_i32(h, "psave", &v) == ESP_OK) g.power_save = v ? 1 : 0;
    if (nvs_get_i32(h, "outmode", &v) == ESP_OK) g.audio_out = v ? 1 : 0;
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
    /* Encoder mode: 0=auto (4 edges/detent + legacy 2-edge auto-detect),
     * 2 or 4 = manual override. Applied on the main task after NVS is ready. */
    int enc_mode = 0;
    if (nvs_get_i32(h, "encedges", &v) == ESP_OK) {
        if (v == 2 || v == 4) enc_mode = (int)v;
    }
    input_set_encoder_mode(enc_mode);
    nvs_close(h);
}

void app_save_settings(void) {
    nvs_handle_t h;
    if (!ensure_nvs() || nvs_open("rb", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "theme", g.theme_light);
    nvs_set_i32(h, "uistyle", g.ui_style);
    nvs_set_i32(h, "lang", g.set_lang);
    nvs_set_i32(h, "bl", g.set_brightness);
    nvs_set_i32(h, "ledbr", g.set_ledbright);
    nvs_set_i32(h, "wifi", g.set_wifi);
    nvs_set_i32(h, "bt2", g.set_bt);
    nvs_set_i32(h, "psave", g.power_save ? 1 : 0);
    nvs_set_i32(h, "outmode", g.audio_out ? 1 : 0);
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
    nvs_set_i32(h, "encedges", input_encoder_nvs_value());
    nvs_commit(h);
    nvs_close(h);
}

/* ================= power save ================= */
bool app_power_save_boot_pref(void) {
    if (!ensure_nvs()) return false;
    nvs_handle_t h;
    int32_t v = 0;
    bool on = false;
    if (nvs_open("rb", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_i32(h, "psave", &v) == ESP_OK && v != 0) on = true;
        nvs_close(h);
    }
    return on;
}

int app_effective_brightness(void) {
    return g.power_save ? POWER_SAVE_BRIGHTNESS : g.set_brightness;
}

int app_effective_led_brightness(void) {
    return g.power_save ? POWER_SAVE_LED_BRIGHTNESS : g.set_ledbright;
}

int app_ui_fps(void) {
    if (g.power_save) return POWER_SAVE_FPS;
    if (g.cur == SC_RACING || g.cur == SC_RACING_RECORDED ||
        g.cur == SC_NEW_TRACK_MARK_START)
        return RACE_UI_FPS;
    return UI_FRAME_HZ;
}

void app_apply_lighting(void) {
    lcd_set_brightness(app_effective_brightness());
    ws2812_set_brightness(app_effective_led_brightness());
}

void app_set_power_save(bool on, bool persist) {
    bool was = g.power_save;
    g.power_save = on;
    if (on) {
        nav_set_active(false);
        btmap_set_enabled(false);
        netcfg_power_off();
        ml307c_suspend();
        g.fourg_testing = false;
        if (g.fourg_test_state == 1) g.fourg_test_state = 3;
    } else {
        ml307c_start();
        netcfg_power_on();
        discovery_start();
        btmap_set_enabled(g.set_bt != 0);
    }
    app_apply_lighting();
    if (persist) app_save_settings();
    char wst[48];
    netcfg_status(wst, sizeof wst);
    ESP_LOGI("power",
             "save=%d (was %d) brightness=%d(saved %d,duty %u) led=%d(saved %d) fps=%d "
             "wifi=%d('%s') bt=%d('%s') 4g=%s(%s) csq=%d",
             g.power_save ? 1 : 0, was ? 1 : 0,
             app_effective_brightness(), g.set_brightness,
             (unsigned)lcd_brightness_duty(app_effective_brightness()),
             app_effective_led_brightness(), g.set_ledbright,
             app_ui_fps(), netcfg_running() ? 1 : 0, wst,
             btmap_enabled() ? 1 : 0, btmap_state(),
             ml307c_state_name(ml307c_state()), ml307c_model(), ml307c_csq());
}

/* ================= boot ================= */
/* Legacy 16MB-flash migration functions are intentionally no-ops in the new
 * storage layout (old card data is not migrated; cloud/admin restore uses the
 * track/session import endpoints). */
void app_migrate_records_once(void) {}
void app_recover_logs_once(void) {}

static void perf_records_load(void) {
    if (g.perf_records) {
        free(g.perf_records);
        g.perf_records = NULL;
    }
    g.perf_rec_n = 0;
    g.perf_rec_cap = 0;
    int n = perf_store_load(&g.perf_records);
    if (n > 0 && g.perf_records) {
        g.perf_rec_n = n;
        g.perf_rec_cap = n;
    }
}

void app_perf_record_add(int mode, int speed_a, int speed_b,
                         float seconds, float distance_m,
                         const perf_sample_t *samples, int sample_count) {
    perf_record_t r;
    memset(&r, 0, sizeof(r));
    r.mode = (uint8_t)mode;
    r.speed_a = (int16_t)speed_a;
    r.speed_b = (int16_t)speed_b;
    r.seconds = seconds;
    r.distance_m = distance_m;
    r.timestamp = (uint32_t)time(NULL);
    snprintf(r.car, sizeof(r.car), "unknown");
    if (samples && sample_count > 0) {
        if (sample_count > PERF_CURVE_POINTS) sample_count = PERF_CURVE_POINTS;
        r.sample_count = (uint16_t)sample_count;
        memcpy(r.samples, samples, sizeof(perf_sample_t) * (size_t)sample_count);
    }
    if (!perf_store_add(&r)) {
        ESP_LOGW("perf", "perf record store full");
        return;
    }
    perf_records_load();
}

bool app_perf_rename(int index, const char *car) {
    if (!g.perf_records || index < 0 || index >= g.perf_rec_n) return false;
    snprintf(g.perf_records[index].car, sizeof(g.perf_records[index].car), "%s",
             car && car[0] ? car : "unknown");
    perf_store_update(index, &g.perf_records[index]);
    return true;
}

void app_init(void) {
    boot_cal_begin();
    memset(&g, 0, sizeof(g));
    g.seed = esp_random();
    u_srand(g.seed);
    g.simSpeed = 1.0f;
    g.set_brightness = START_BRIGHTNESS;
    g.set_ledbright = START_LED_BRIGHT;
    g.set_sound_vol = START_SOUND_VOL;
    g.audio_out = 0;   /* default HEADPHONE (preserves previous tuned output) */
    g.set_bt = 1;
    g.power_save = false;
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
    ensure_nvs();
    settings_load();
    rf_switch_set(g.set_rfant ? 1 : 0);   /* apply persisted antenna choice */
    storage_layout_init();
    storage_layout_summary_init();
    music_init();
    staging_init();
    font_extra_load();
    perf_store_init();
    perf_records_load();
    btmap_set_color_tuning(g.media_near_black, g.media_black_pct);
    theme_set_style(g.ui_style);
    theme_set(g.theme_light);
    i18n_set_lang(g.set_lang);
    gfx_set_font(g.ui_style);
    ws2812_init();
    app_apply_lighting();
    buzzer_set_volume(g.set_sound_vol);
    buzzer_set_output_mode(g.audio_out ? BUZZER_OUT_SPEAKER : BUZZER_OUT_HEADPHONE);
    mpu_init(&g.imu);
    g.imu_ok = mpu6050_init();
    ESP_LOGI("imu", "IMU sensor: chip=%s ok=%d", mpu6050_chip_name(), g.imu_ok ? 1 : 0);
    if (g.imu_ok) {
        /* Treat the boot pose as the IMU zero point: average 24 settled
         * frames (8 ms apart, after init's 100 ms wait + discarded frames).
         * Retry once if the mean magnitude is clearly invalid. */
        imu6_t mean;
        bool got = false;
        float mag = 0.0f;
        int nused = 0;
        for (int attempt = 0; attempt < 2; attempt++) {
            if (attempt > 0) {
                for (int i = 0; i < 8; i++) {
                    float ax, ay, az, gx, gy, gz, tp;
                    mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp);
                    vTaskDelay(pdMS_TO_TICKS(8));
                }
            }
            double sx = 0, sy = 0, sz = 0, rx = 0, ry = 0, rz = 0;
            int n = 0;
            for (int i = 0; i < 24; i++) {
                float ax, ay, az, gx, gy, gz, tp;
                if (mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp)) {
                    sx += ax; sy += ay; sz += az;
                    rx += gx; ry += gy; rz += gz;
                    n++;
                }
                vTaskDelay(pdMS_TO_TICKS(8));
            }
            if (n < 12) {
                ESP_LOGW("imu", "boot zero sample failed attempt %d (n=%d)", attempt + 1, n);
                continue;
            }
            mean.ax = (float)(sx / n); mean.ay = (float)(sy / n); mean.az = (float)(sz / n);
            mean.gx = (float)(rx / n); mean.gy = (float)(ry / n); mean.gz = (float)(rz / n);
            mag = sqrtf(mean.ax * mean.ax + mean.ay * mean.ay + mean.az * mean.az);
            nused = n;
            bool valid = (mag >= 0.5f && mag <= 3.0f);
            ESP_LOGI("imu", "boot zero attempt %d: n=%d a(%.3f,%.3f,%.3f) |a|=%.3f g(%.1f,%.1f,%.1f)%s",
                     attempt + 1, n, (double)mean.ax, (double)mean.ay, (double)mean.az,
                     (double)mag, (double)mean.gx, (double)mean.gy, (double)mean.gz,
                     valid ? "" : " INVALID");
            if (valid || attempt == 1) { got = true; break; }
        }
        if (got) {
            app_apply_imu_reference(&mean);
            ESP_LOGI("imu", "boot zero: a(%d,%d,%d)mg |a|=%.3f r(%d,%d,%d)mdps vaxis=%d n=%d",
                     (int)(g.i_ox * 1000), (int)(g.i_oy * 1000), (int)(g.i_oz * 1000),
                     (double)mag,
                     (int)(g.i_ogx * 1000), (int)(g.i_ogy * 1000), (int)(g.i_ogz * 1000),
                     g.i_vaxis, nused);
        } else {
            ESP_LOGE("imu", "boot zero failed; calibration will use fallback reference");
        }
    }
    gnss_init(&g.gnss);
    if (!g.tracks) app_tracks_reserve(16);
    if (!g.tracks) {
        ESP_LOGE("main", "track table alloc failed");
        return;
    }
    seed_tracks();
    g.tracks[0].store_slot = -1;   /* seed sample until a flash track exists */
    if (tstore_begin()) {
        if (tstore_count() == 0) {
            if (tstore_save(0, &g.tracks[0])) {
                g.tracks[0].store_slot = 0;
                ESP_LOGI("tstore", "external racing-area sample track saved: %s",
                         g.tracks[0].name);
            }
        }
        g.ntracks = 0;
        int nheads = tstore_count();
        int *head_slots = (int *)heap_caps_malloc(sizeof(int) * (size_t)(nheads > 0 ? nheads : 1),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (head_slots) {
            int got = tstore_head_slots(head_slots, nheads);
            if (got > 0 && !app_tracks_reserve(got)) got = 0;
            for (int k = 0; k < got; k++) {
                int s = head_slots[k];
                if (tstore_load(s, &g.tracks[g.ntracks])) {
                    g.tracks[g.ntracks].store_slot = s;
                    g.ntracks++;
                }
            }
            free(head_slots);
        }
        app_sort_tracks();
    }
    /* Initialize raw racing + rowing stores, then recover any pending staging
     * session left by a reset/power loss before deriving Race Logs. */
    race_store_migrate();
    row_store_init();
    /* Recover any un-moved staging session (or external in-progress record)
     * before deriving Race Logs / rowing list. */
    {
        uint8_t pool = STG_POOL_NONE;
        uint16_t st = STG_STATE_EMPTY;
        if (staging_available() && staging_state(&pool, &st, NULL) && st != STG_STATE_EMPTY) {
            if (pool == STG_POOL_RACE) race_store_recover_pending();
            else if (pool == STG_POOL_ROW) row_store_recover_pending();
        }
        if (race_store_has_pending()) race_store_recover_pending();
        if (row_store_has_pending()) row_store_recover_pending();
    }
    app_reload_logs();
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
    input_flush();   /* drop any startup/button-task noise queued during app_init */
#if RB_BOOT_VOICE
    /* Non-blocking boot voice: silent when stored volume is 0 (safe default
     * for plugged-in earphones), otherwise plays at the user's volume capped
     * to 60% via the playback task (no 3.9 s main-loop block). */
    if (g.set_sound_vol > 0) {
        float cap = g.set_sound_vol > 60 ? 60.0f / (float)g.set_sound_vol : 1.0f;
        buzzer_play_pcm8(kSpeechPcm, SPEECH_PCM_LEN, SPEECH_PCM_RATE, cap);
    }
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
        else if (s_auto_step == 1 && s_auto_t > 0.8f) { auto_tap(BTN_DOWN); s_auto_step = 2; s_auto_t = 0; }  /* next row */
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
