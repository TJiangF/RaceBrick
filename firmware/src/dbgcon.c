/* dbgcon.c — USB Serial/JTAG 命令台，仅台架自测用。
 * UART0 保留给 ML307C 4G 模块（src/ml307c.c），命令台与 shot 帧缓冲全部走
 * ESP32-S3 原生 USB Serial/JTAG。
 * 正常固件不编译（需要 -DROW_DEBUG，见 platformio.ini 的 debug 环境）。 */
#ifndef ROW_DEBUG
typedef int dbgcon_unused_t;
#else
#include "dbgcon.h"
#include "app.h"
#include "gfx.h"
#include "theme.h"
#include "i18n.h"
#include "rowing.h"
#include "row_store.h"
#include "rowsim.h"
#include "input.h"
#include "splash_fx.h"
#include "track_sat.h"
#include "gps.h"
#include "geo.h"
#include "mpu6050.h"
#include "race_store.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_err.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "perf.h"
#include "lcd.h"
#include "config.h"
#if defined(LCD_PANEL_ST7796)
#include "panel_st7796.h"
#endif
#include "sim.h"
#include "log_store.h"
#include "storage_layout.h"
#include "staging.h"
#include "perf_store.h"
#include "tstore.h"
#include "esp_partition.h"
#include "extflash.h"
#include "buzzer.h"
#include "audio.h"
#include "mic.h"
#include "music.h"
#include "ml307c.h"
#include "nav.h"
#include "rf_switch.h"
#include "netcfg.h"
#include "btmap.h"
#include "cloud_sync.h"
#include "driver/gpio.h"
#include "speech_pcm.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <string.h>
#include <math.h>

#define DBG_LINE 160

static char s_line[DBG_LINE];
static char s_raw_line[DBG_LINE];
static int  s_len;
static int  s_hold_btn = -1;
static int64_t s_hold_until;

static const struct { const char *name; btn_id_t id; } BTNS[] = {
    { "up", BTN_UP }, { "down", BTN_DOWN }, { "left", BTN_LEFT },
    { "right", BTN_RIGHT }, { "push", BTN_PUSH }, { "back", BTN_BACK },
    { "home", BTN_HOME },
};

static void mute_level_str(char *out, size_t n) {
    if (PIN_MUTE < 0) snprintf(out, n, "n/a(6.0)");
    else snprintf(out, n, "%d", gpio_get_level(PIN_MUTE));
}

static const struct { const char *name; scid_t id; } SCREENS[] = {
    { "home", SC_HOME }, { "sports", SC_SPORTS_MENU }, { "rowing", SC_ROWING_MENU },
    { "train", SC_ROWING_TRAIN }, { "records", SC_ROWING_RECORDS },
    { "detail", SC_ROWING_RECORD_DETAIL }, { "race", SC_RACE_MENU },
    { "mode", SC_MODE_SELECT }, { "newtrack", SC_NEW_TRACK_MARK_START },
    { "settings", SC_SETTINGS }, { "sound", SC_SOUND }, { "gps", SC_GPS_DEBUG },
    { "imu", SC_IMU_DEBUG }, { "flash", SC_FLASH }, { "perf", SC_PERF },
    { "history", SC_HISTORY },
};

static void cmd_help(void) {
    printf("cmds (USB Serial/JTAG): help | key <up|down|left|right|push|back|home> | hold <btn> <ms>\n"
           "      goto <home|sports|rowing|train|records|detail|race|mode|newtrack|settings|sound|gps|imu|flash|perf|history>\n"
           "      row | store | recdump <idx> | heap | sys | imu | shot | theme <0|1> | perfake [n]\n"
           "      tour [dwell_ms] | bench <screen> [ms] | benchscroll <screen> [ms] | benchall [ms] | perf | fake [laps]\n"
      "      wifi [status] | wifi [set] <ssid> <pass> | wifi off | wifi forget <ssid> | lcdbench [n]\n"
           "      bl [0..100] | lcdgamma [default|<28 hex>] | lcdreg <cmdhex> [params...]\n"
      "      reboot\n"
           "      laplog | savelog | logdump [n] | logdel <idx>\n"
           "      sdretry | sdprobe | nandprobe | sdtest | beep [hz] [ms] | song | voice [gain] | amp | mute <0|1>\n"
           "      mic [samples] | rfsw [0|1] | ml307 [at_cmd]\n"
      "      4g status | 4g test | 4g nettest [nav] | 4g navtest | 4g nav4g <0|1>\n"
      "      4g navstatus | 4g reset | 4g at <cmd> | navfake <lat> <lon> | navfake off\n"
           "      simrow <spm> [ratio] [yaw_deg] | simrow off\n"
           "      gpsfake <lat> <lon> <kmh> [turn_deg_s] | gpsfake off\n"
           "      fix <0|1|2>\n"
           "      micstat | audio | audio idle [quiet|mid|fast] | micrec [sec] | micplay [gain] | micloop [sec] | micdump [off] [cnt]\n"
           "      tone <hz> <ms> [vol] | vol [0..100]\n"
           "      music play|stop|status|verify | music upload <bytes> <crc32>\n"
           "      outmode [headphone|speaker] | ledbright [0..100] | arttest | artdemo [96|192|off] | uistyle [0|1] | lang [0|1]\n"
           "      slate [preview|off|<8hex>] | gt0test | perftrigtest | perfui <0|1|2|3>\n"
           "      racebigtest <laps> <samples_per_lap> [delete] | racebigtest del <slot>\n"
           "      racebigsave <laps> <samples_per_lap>\n"
           "      histdetail <log_idx> [lap] | histanalysis <log_idx> [lap]\n"
           "      histmatch | trackrename <slot> <new name> | trackrename restore\n"
           "      time | timesync | cloud time\n"
           "      tracklen [all|slot] | tracklentest\n"
           "      trackdetail <slot> [0|1] | tdir <0|1> | trackdetail restore\n"
           "      cloud status|trackstatus|synctracks [force]|applyblocked|register|state|upload <slot>|build <slot>|enqueue <slot>|retry|clear [all]|route [auto|wifi|4g]|pause [0|1]|mark <slot> <0-3|uploaded|pending|failed>\n"
           "      trackfield | trackrefresh | trackupload [slot|status]\n"
           "      powersave [0|1] | wifi status | 4g status | sys | heapcheck\n"
           "      enc [auto|2|4] | enctest\n"
           "      splashfx [preview|at <ms>|off|timefallback|savetime|nvsclear|settime <epoch|invalid>]\n"
           "      gps [status|baud <rate>|listen <ms>|scan|raw]\n"
           "      racestat | racetest25 | deltatest | leddiff [delta]\n"
           "      tracksat [slot|status|test]\n"
           "      laptest | lapflash <0|1|2> [ms] | lapflash off\n"
           "      hinttest\n");
}

static void cmd_row(void) {
    rowing_live_t r;
    rowing_get(&r);
    printf("ROW ok=%d fs=%.0f samples=%u fail=%u spm=%.2f avg=%.2f strokes=%d moving=%d\n",
           r.ok, (double)r.fs, (unsigned)r.samples, (unsigned)r.read_fail,
           (double)r.spm, (double)r.spm_avg, r.stroke_count, r.moving);
    printf("    axis=(%.3f,%.3f,%.3f) ok=%d sign=%+.0f peak_ref=%.2f surge=%+.2f force=%.0f%%\n",
           (double)r.axis[0], (double)r.axis[1], (double)r.axis[2], r.axis_ok,
           (double)r.sign, (double)r.peak_ref, (double)r.surge, (double)r.force_pct);
    if (r.last.valid) {
        printf("    last: period=%.3f spm=%.2f on=%.3f pk=%.3f end=%.3f rec=%.3f "
               "check=%.2f peak=%.2f drive=%.3f peak%%=%d\n",
               (double)r.last.period, (double)r.last.spm,
               (double)(r.last.t_on - r.last.t_catch),
               (double)(r.last.t_peak - r.last.t_catch),
               (double)(r.last.t_end - r.last.t_catch),
               (double)(r.last.t_rec - r.last.t_catch),
               (double)r.last.check, (double)r.last.peak, (double)r.last.drive_s,
               r.last.peak_pct);
        printf("    curve:");
        for (int i = 0; i < STROKE_CURVE_PTS; i += 2) printf(" %2d", r.last.curve[i]);
        printf("\n");
    }
    printf("    train: state=%d panel=%d gps=%d time=%.1f dist=%.1f speed=%.2f max=%.2f "
           "spm=%.1f avg=%.1f max=%.1f strokes=%d fix=%u/%u\n",
           g.row_state, g.row_panel, g.row_gps, (double)g.row_time, (double)g.row_dist,
           (double)g.row_speed, (double)g.row_max_speed, (double)g.row_spm,
           (double)g.row_avg_spm, (double)g.row_max_spm, g.row_strokes,
           (unsigned)g.row_fix_ok, (unsigned)g.row_fix_all);
    printf("    sim=%d screen=%d dev=%+.2f dev_ok=%d pts=%d\n",
           rowing_sim_active(), (int)g.cur, (double)(g.row_dev * 57.29578f),
           g.row_dev_ok, g.row_n);
}

static void cmd_store(void) {
    printf("STORE count=%d used=%u KB cap=%u KB active=%d full=%d\n",
           row_store_count(), (unsigned)(row_store_used_bytes() / 1024),
           (unsigned)(row_store_capacity_bytes() / 1024),
           row_store_active(), row_store_stream_full());
    for (int i = 0; i < row_store_count() && i < 8; i++) {
        row_hdr_t h;
        if (row_store_info(i, &h))
            printf("  [%d] '%s' dur=%.1fs dist=%.0fm ents=%u avg_spm=%.1f max_v=%.2f gps=%d\n",
                   i, h.name, (double)h.duration_ms / 1000.0, (double)h.distance_m,
                   (unsigned)h.ent_count, (double)h.avg_spm, (double)h.max_speed_ms, h.has_gps);
    }
}

static void cmd_recdump(int idx) {
    row_hdr_t h;
    if (!row_store_info(idx, &h)) { printf("recdump %d: no such record\n", idx); return; }
    row_iter_t it;
    if (!row_store_iter_begin(idx, &it)) { printf("recdump %d: iter failed\n", idx); return; }
    int ns = 0, nk = 0;
    row_sample_dec_t s; row_stroke_t k;
    double lat0 = 0, lon0 = 0, lat1 = 0, lon1 = 0;
    uint32_t t0 = 0, t1 = 0;
    float vmax = 0, vsum = 0;
    int spm_max = 0, f_max = 0;
    int type;
    bool first = true;
    while ((type = row_store_iter_next(&it, &s, &k)) >= 0) {
        if (type == ROW_ENT_SAMPLE) {
            if (first) { lat0 = s.lat; lon0 = s.lon; t0 = s.t_ms; first = false; }
            lat1 = s.lat; lon1 = s.lon; t1 = s.t_ms;
            ns++;
            if (s.speed_ms > vmax) vmax = s.speed_ms;
            vsum += s.speed_ms;
            if (s.spm > spm_max) spm_max = s.spm;
            if (s.force_pct > f_max) f_max = s.force_pct;
        } else {
            nk++;
        }
    }
    printf("RECDUMP[%d] '%s' dur=%ums dist=%.1fm samples=%d strokes=%d\n",
           idx, h.name, (unsigned)h.duration_ms, (double)h.distance_m, ns, nk);
    printf("   t=%u..%u  lat %.6f..%.6f  lon %.6f..%.6f\n",
           (unsigned)t0, (unsigned)t1, lat0, lat1, lon0, lon1);
    printf("   vmax=%.2f vavg=%.2f spm_max=%d force_max=%d%%\n",
           (double)vmax, ns ? (double)(vsum / ns) : 0.0, spm_max, f_max);
}

/* Binary framebuffer dump: "SHOT <label> BEGIN <w> <h>\n" + raw RGB565 +
 * "\nSHOT END\n". Logs are muted for the duration so nothing interleaves. */
static uint32_t fb_hash(const uint16_t *fb) {
    uint32_t h = 2166136261u;
    const uint8_t *p = (const uint8_t *)fb;
    for (int i = 0; i < LCD_W * LCD_H * 2; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* USB Serial/JTAG driver's TX ring is 1 KiB, and xRingbufferSend() needs the
 * whole buffer to fit in one send. Stream in small chunks so the 307 KB ST7796
 * framebuffer actually goes out. */
#define USB_DBG_CHUNK 512
static size_t usb_write_all(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    size_t done = 0;
    while (done < len) {
        size_t chunk = len - done;
        if (chunk > USB_DBG_CHUNK) chunk = USB_DBG_CHUNK;
        int n = usb_serial_jtag_write_bytes(p + done, chunk, pdMS_TO_TICKS(1000));
        if (n <= 0) break;
        done += (size_t)n;
    }
    return done;
}

static void shot_labeled(const char *label) {
    const uint16_t *fb = gfx_fb();
    if (!fb) { printf("SHOT %s EMPTY\n", label); return; }
    esp_log_level_t prev = esp_log_level_get("*");
    esp_log_level_set("*", ESP_LOG_NONE);
    uint32_t h0 = fb_hash(fb);
    printf("SHOT %s BEGIN %d %d\n", label, LCD_W, LCD_H);
    fflush(stdout);
    size_t fb_len = (size_t)LCD_W * LCD_H * 2;
    size_t sent = usb_write_all(fb, fb_len);
    size_t end_sent = usb_write_all("\nSHOT END\n", 10);
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(2000));
    uint32_t h1 = fb_hash(fb);
    esp_log_level_set("*", prev);
    if (sent != fb_len || end_sent != 10)
        printf("SHOT %s SEND_FAIL %u/%u end=%u\n", label,
               (unsigned)sent, (unsigned)fb_len, (unsigned)end_sent);
    printf("FBHASH %s before=%08lx after=%08lx %s\n", label,
           (unsigned long)h0, (unsigned long)h1, h0 == h1 ? "stable" : "CHANGED");
}

static void cmd_shot(const char *label) {
    shot_labeled((label && label[0]) ? label : "cur");
}

static const struct { const char *name; scid_t id; } TOUR[] = {
    { "home", SC_HOME }, { "race", SC_RACE_MENU }, { "navmenu", SC_NAV_MENU },
    { "trackedit", SC_TRACK_EDIT }, { "settings", SC_SETTINGS },
    { "mode", SC_MODE_SELECT }, { "markstart", SC_NEW_TRACK_MARK_START },
    { "account", SC_ACCOUNT },
    { "lapsel", SC_REC_LAP_SELECT }, { "recprev", SC_REC_PREVIEW },
    { "racing", SC_RACING }, { "racingrec", SC_RACING_RECORDED },
    { "lapselect", SC_LAP_SELECT }, { "section", SC_SECTION_MARKING },
    { "vehicle", SC_VEHICLE_SELECT }, { "naming", SC_TRACK_NAMING },
    { "tracklist", SC_TRACK_LIST }, { "history", SC_HISTORY },
    { "histdetail", SC_HISTORY_DETAIL }, { "gps", SC_GPS_DEBUG },
    { "location", SC_LOCATION }, { "sound", SC_SOUND }, { "imu", SC_IMU_DEBUG },
    { "btn", SC_BTN_DEBUG }, { "flash", SC_FLASH }, { "trackstart", SC_TRACK_START },
    { "trackdetail", SC_TRACK_DETAIL }, { "perf", SC_PERF },
    { "wifi", SC_WIFI_SETUP }, { "nav", SC_NAV }, { "phone", SC_PHONE },
    { "media", SC_MEDIA }, { "cover", SC_COVER_TEST }, { "colortune", SC_COLOR_TUNE },
    { "sports", SC_SPORTS_MENU }, { "rowing", SC_ROWING_MENU },
    { "rowtrain", SC_ROWING_TRAIN }, { "rowrec", SC_ROWING_RECORDS },
    { "rowdetail", SC_ROWING_RECORD_DETAIL }, { "imucalib", SC_IMU_CALIB },
};

/* Tour / bench run as a per-frame job so the UI keeps rendering between
 * steps: dbgcon_poll() is called once per frame from the main loop. */
typedef enum { JOB_NONE, JOB_TOUR, JOB_BENCH } job_t;
static job_t   s_job;
static int     s_job_idx;
static int     s_job_idx_end;
static int     s_job_dwell_ms;
static int     s_job_measure_ms;
static int     s_job_stage;      /* 0 settle, 1 measure, 2 second tour dump */
static bool    s_job_twice;
static bool    s_job_scroll;
static int     s_job_frames;
static int64_t s_job_t0;
static int64_t s_job_scroll_next;

static void job_begin(int idx, int end, int dwell_ms, int measure_ms, job_t kind) {
    s_job = kind;
    s_job_idx = idx;
    s_job_idx_end = end;
    s_job_dwell_ms = dwell_ms < 20 ? 20 : dwell_ms;
    s_job_measure_ms = measure_ms < 200 ? 200 : measure_ms;
    s_job_stage = 0;
    s_job_frames = 0;
    s_job_t0 = esp_timer_get_time();
    app_go(TOUR[idx].id, 1);
}

static void job_step(void) {
    int64_t now = esp_timer_get_time();
    int64_t elapsed_ms = (now - s_job_t0) / 1000;
    s_job_frames++;
    if (s_job == JOB_BENCH && s_job_scroll && s_job_stage == 1 && now >= s_job_scroll_next) {
        s_job_scroll_next = now + 150000;
        input_press(BTN_DOWN);
        input_release(BTN_DOWN);
    }
    if (s_job_stage == 0) {
        if (elapsed_ms < s_job_dwell_ms || s_job_frames < 3) return;
        if (s_job == JOB_TOUR) {
            char mb[200];
            screens_dbg_map(mb, sizeof mb);
            printf("MAPDBG %s %s\n", TOUR[s_job_idx].name, mb);
            shot_labeled(TOUR[s_job_idx].name);
            if (s_job_twice) {
                s_job_stage = 2;
                s_job_frames = 0;
                s_job_t0 = now;
                return;
            }
        } else {
            perf_reset();
            s_job_stage = 1;
            s_job_frames = 0;
            s_job_t0 = now;
            if (s_job_scroll) s_job_scroll_next = now + 50000;
            return;
        }
    } else if (s_job_stage == 2) {
        if (elapsed_ms < 1500 || s_job_frames < 3) return;
        char lbl[32];
        snprintf(lbl, sizeof lbl, "%s_b", TOUR[s_job_idx].name);
        char mb[200];
        screens_dbg_map(mb, sizeof mb);
        printf("MAPDBG %s %s\n", lbl, mb);
        shot_labeled(lbl);
    } else {
        if (s_job_stage == 1 && s_job_scroll && s_job_scroll_next == 0) s_job_scroll_next = now;
        if (elapsed_ms < s_job_measure_ms) return;
        perf_frame_t f;
        perf_snapshot_avg(&f);
        printf("BENCH %s screen=%d frames=%d fps=%d render=%dms (clear=%d screens=%d chrome=%d) "
               "flush=%dms bytes=%d\n",
               TOUR[s_job_idx].name, f.screen, f.frames, f.fps, f.render_ms, f.clear_ms,
               f.screens_ms, f.chrome_ms, f.flush_ms, f.flush_bytes);
    }
    s_job_idx++;
    if (s_job_idx >= s_job_idx_end) {
        printf("%s END\n", s_job == JOB_TOUR ? "TOUR" : "BENCH");
        s_job = JOB_NONE;
        return;
    }
    s_job_stage = 0;
    s_job_frames = 0;
    s_job_t0 = now;
    app_go(TOUR[s_job_idx].id, 1);
}

static void cmd_tour(int dwell_ms, bool twice) {
    s_job_twice = twice;
    job_begin(0, (int)(sizeof(TOUR) / sizeof(TOUR[0])), dwell_ms, 0, JOB_TOUR);
}

static void cmd_bench(const char *name, int ms) {
    for (unsigned i = 0; i < sizeof(TOUR) / sizeof(TOUR[0]); i++) {
        if (!strcmp(name, TOUR[i].name)) {
            s_job_scroll = false;
            job_begin((int)i, (int)i + 1, 250, ms, JOB_BENCH);
            return;
        }
    }
    printf("unknown screen '%s'\n", name);
}

static void cmd_bench_scroll(const char *name, int ms) {
    for (unsigned i = 0; i < sizeof(TOUR) / sizeof(TOUR[0]); i++) {
        if (!strcmp(name, TOUR[i].name)) {
            s_job_scroll = true;
            s_job_scroll_next = 0;
            job_begin((int)i, (int)i + 1, 250, ms, JOB_BENCH);
            return;
        }
    }
    printf("unknown screen '%s'\n", name);
}

static void cmd_bench_all(int ms) {
    s_job_scroll = false;
    job_begin(0, (int)(sizeof(TOUR) / sizeof(TOUR[0])), 250, ms, JOB_BENCH);
}

/* 台架用：造一条内置赛道 + 跑一段模拟圈速，让依赖赛道/圈速的页面有数据可画。 */
static void cmd_fake(int laps) {
    if (!g.tracks) { printf("fake: no track storage\n"); return; }
    track_build_def(&g.tracks[0], 0);
    g.ntracks = 1;
    g.sessionTrack = g.tracks[0];
    g.sessionTrack_valid = true;
    engine_init(&g.engine, &g.tracks[0], true, &g.imu);
    g.engine.useSensors = false;
    g.engine.running = true;
    g.engine_valid = true;
    int target = laps > 0 ? laps : 6;
    for (int i = 0; i < 60000 && g.engine.lapLogN < target; i++)
        engine_update(&g.engine, 0.01f);
    printf("fake track='%s' N=%d len=%.0fm traceLaps=%d logLaps=%d best=L%d %.3f\n",
           g.tracks[0].name, g.tracks[0].N, (double)g.tracks[0].lengthM,
           g.engine.nLaps, g.engine.lapLogN, g.engine.bestIndex,
           (double)g.engine.bestTime);
}

static void cmd_perf(void) {
    perf_frame_t f;
    perf_snapshot(&f);
    printf("PERF screen=%d fps=%d render=%dms flush=%dms bytes=%d\n",
           f.screen, f.fps, f.render_ms, f.flush_ms, f.flush_bytes);
}

static void cmd_heap(void) {
    printf("HEAP free=%u min=%u psram_free=%u psram_min=%u\n",
           (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    printf("     row_pts n=%d cap=%d  view_pts n=%d view_series n=%d\n",
           g.row_n, g.row_cap, g.row_view_n, g.row_view_n2);
}

static void cmd_storinfo(void) {
    uint32_t ptotal = 0, pused = 0;
#if 0
#endif
    const esp_partition_t *pa = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                                         ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    const esp_partition_t *ps = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                         ESP_PARTITION_SUBTYPE_ANY, PART_STORAGE_NAME);
    const esp_partition_t *pg = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                         ESP_PARTITION_SUBTYPE_ANY, PART_STAGING_NAME);
    printf("STORINFO layout=%d ext=%uMB moto=%uMB part_app=%uK storage=%uK staging=%uK\n",
           storage_layout_ready() ? 1 : 0,
           (unsigned)(storage_layout_ext_size() / (1024u * 1024u)),
           (unsigned)(storage_layout_moto_bytes() / (1024u * 1024u)),
           (unsigned)((pa ? pa->size : 0) / 1024u),
           (unsigned)((ps ? ps->size : 0) / 1024u),
           (unsigned)((pg ? pg->size : 0) / 1024u));
    stg_meta_t *mp = (stg_meta_t *)heap_caps_malloc(sizeof(stg_meta_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mp && staging_get_meta(mp))
        printf("  staging: state=%u pool=%u data=%u ext_off=0x%06X ext_bytes=%u ext_blocks=%u cap=%u\n",
               (unsigned)mp->state, (unsigned)mp->pool, (unsigned)mp->data_bytes,
               (unsigned)mp->ext_off, (unsigned)mp->ext_bytes, (unsigned)mp->ext_blocks,
               (unsigned)mp->capacity);
    if (pg && mp) {
        esp_partition_read(pg, 0, mp, sizeof(*mp));
        uint32_t am = mp->magic, ah = mp->hash;
        uint16_t av = mp->ver, ast = mp->state;
        uint32_t aseq = mp->seq;
        esp_partition_read(pg, 0x1000, mp, sizeof(*mp));
        printf("  stg raw A: magic=%08x ver=%u state=%u seq=%u hash=%08x | B: magic=%08x ver=%u state=%u seq=%u hash=%08x\n",
               (unsigned)am, (unsigned)av, (unsigned)ast, (unsigned)aseq, (unsigned)ah,
               (unsigned)mp->magic, (unsigned)mp->ver, (unsigned)mp->state, (unsigned)mp->seq, (unsigned)mp->hash);
    }
    free(mp);
    printf("  tracks: %d/%d (%s) img_slots=%d\n", tstore_count(), tstore_capacity(),
           tstore_using_ext() ? "ext" : "int", (int)EXT_IMG_SLOTS);
    printf("  race: count=%d used=%uKB free=%uKB pending=%d stream_full=%d\n",
           race_store_count(), (unsigned)(race_store_used_bytes() / 1024u),
           (unsigned)(race_store_free_bytes() / 1024u),
           race_store_has_pending() ? 1 : 0, race_store_stream_full() ? 1 : 0);
    printf("  row: count=%d used=%uKB free=%uKB pending=%d stream_full=%d\n",
           row_store_count(), (unsigned)(row_store_used_bytes() / 1024u),
           (unsigned)(row_store_free_bytes() / 1024u),
           row_store_has_pending() ? 1 : 0, row_store_stream_full() ? 1 : 0);
    printf("  perf: count=%d/%d logs=%d\n", perf_store_count(), (int)EXT_PERF_SLOTS,
           log_store_count());
}

static void cmd_rawwalk(void) {
    typedef struct { uint32_t magic; uint16_t ver,res; uint32_t count,used_blocks,active_off,active_blocks,active_bytes,active_samples,hash; } rsb_t;
    typedef struct { uint32_t magic; uint16_t ver, valid; uint32_t id; uint16_t track_slot; uint8_t mode, sample_size; char track_name[12]; char date[20]; uint32_t start_epoch, duration_ms, sample_count; uint16_t rate, r0; uint32_t lap_count, lap_off, lap_bytes, samples_off, span, end_epoch; uint8_t st,flags,veh,rev; uint32_t rv,rw; } rh_t;
    typedef struct { uint32_t off, span, start_epoch, crc; } rdir_t;
    rsb_t sb;
    if (!ext_flash_read(EXT_RAW_BASE, &sb, sizeof(sb))) { printf("rawwalk: read sb failed\n"); return; }
    printf("RAW SB magic=%08x ver=%u count=%u used_blocks=%u active_off=0x%06X ablocks=%u abytes=%u asamples=%u\n",
           (unsigned)sb.magic, sb.ver, (unsigned)sb.count, (unsigned)sb.used_blocks,
           (unsigned)sb.active_off, (unsigned)sb.active_blocks,
           (unsigned)sb.active_bytes, (unsigned)sb.active_samples);
    int n = (int)sb.count;
    if (n > 16) n = 16;
    for (int i = 0; i < n; i++) {
        rdir_t e;
        if (!ext_flash_read(EXT_RAW_INDEX_OFF + (uint32_t)i * sizeof(e), &e, sizeof(e))) continue;
        rh_t h;
        bool hok = ext_flash_read(e.off, &h, sizeof(h));
        printf("  idx[%d] off=0x%06X span=%u epoch=%u crc=%08x | hdr=%d magic=%08x ver=%u valid=%u name='%.12s' samples=%u laps=%u span=%u lap_off=0x%X lap_bytes=%u\n",
               i, (unsigned)e.off, (unsigned)e.span, (unsigned)e.start_epoch, (unsigned)e.crc,
               hok ? 1 : 0, (unsigned)h.magic, h.ver, h.valid, h.track_name,
               (unsigned)h.sample_count, (unsigned)h.lap_count,
               (unsigned)h.span, (unsigned)h.lap_off, (unsigned)h.lap_bytes);
    }
    if (sb.active_off) {
        rh_t h;
        bool hok = ext_flash_read(sb.active_off, &h, sizeof(h));
        printf("  active hdr=%d valid=%u samples=%u laps=%u name='%.12s'\n",
               hok ? 1 : 0, h.valid, (unsigned)h.sample_count,
               (unsigned)h.lap_count, h.track_name);
    }
}

static void cmd_genrace(int laps, int per_lap) {
    if (laps < 1) laps = 1;
    if (laps > 1000) laps = 1000;
    if (per_lap < 1) per_lap = 6;
    if (per_lap > 50) per_lap = 50;
    if (!race_store_begin(0, "GEN", 1, NULL, NULL, 0)) {
        printf("genrace: begin failed (full?)\n");
        return;
    }
    float *times = (float *)calloc((size_t)laps, sizeof(float));
    uint64_t t_us = 1000000000ULL;
    uint32_t seq = 1;
    for (int l = 1; l <= laps; l++) {
        float lt = 0;
        for (int k = 0; k < per_lap; k++) {
            t_us += 100000ULL;
            race_store_sample(31.2 + l * 0.0001 + k * 0.00001, 121.4 + k * 0.00001,
                              40.0f + l, l, true, seq++, t_us, 1.5f, 10, 2);
            lt += 0.1f;
        }
        if (times) times[l - 1] = lt;
    }
    race_store_end_newtrack(laps, times, (float)laps * (float)per_lap * 0.1f);
    free(times);
    app_reload_logs();
    printf("genrace: laps=%d per=%d race_count=%d logs=%d pending=%d\n",
           laps, per_lap, race_store_count(), g.nlog, race_store_has_pending() ? 1 : 0);
}

static void cmd_genlogs(int count, int laps) {
    if (count < 1) count = 1;
    if (count > 600) count = 600;
    if (laps < 1) laps = 1;
    if (laps > 64) laps = 64;
    int made = 0;
    for (int n = 0; n < count; n++) {
        if (!race_store_begin(0, "BULK", 1, NULL, NULL, 0)) break;
        float times[64];
        uint64_t t_us = 1000000000ULL;
        uint32_t seq = 1;
        for (int l = 1; l <= laps; l++) {
            times[l - 1] = 9.5f + (float)((n + l) % 7) * 0.01f;
            for (int k = 0; k < 2; k++) {
                t_us += 100000ULL;
                race_store_sample(31.2, 121.4, 30.0f, l, true, seq++, t_us, 1.2f, 9, 2);
            }
        }
        race_store_end_newtrack(laps, times, (float)laps * 9.5f);
        made++;
    }
    app_reload_logs();
    printf("genlogs: made=%d race_count=%d logs=%d pending=%d free=%uKB\n",
           made, race_store_count(), g.nlog, race_store_has_pending() ? 1 : 0,
           (unsigned)(race_store_free_bytes() / 1024u));
}

static void cmd_genrow(int count, int samples) {
    if (count < 1) count = 1;
    if (count > 500) count = 500;
    if (samples < 1) samples = 3;
    if (samples > 4000) samples = 4000;
    int made = 0;
    for (int n = 0; n < count; n++) {
        char name[32];
        snprintf(name, sizeof name, "GEN%03d", n);
        if (!row_store_begin(name, (uint32_t)(1700000000u + n), true)) break;
        for (int k = 0; k < samples; k++)
            row_store_sample((uint32_t)(k * 100), 31.2 + k * 0.00001, 121.4,
                             2.5f, 24, 50, true);
        if (!row_store_end((float)samples * 0.25f, 24.0f, 26.0f, 2.5f, 3.0f,
                           (uint32_t)(samples * 100)))
            break;
        made++;
    }
    g.row_rec_n = row_store_count();
    printf("genrow: made=%d count=%d pending=%d free=%uKB\n", made,
           row_store_count(), row_store_has_pending() ? 1 : 0,
           (unsigned)(row_store_free_bytes() / 1024u));
}

static void cmd_racedrop(int samples) {
    if (!race_store_begin(0, "DROP", 1, NULL, NULL, 0)) {
        printf("racedrop: begin failed\n");
        return;
    }
    uint64_t t_us = 1000000000ULL;
    for (int k = 0; k < samples; k++) {
        t_us += 100000ULL;
        race_store_sample(31.2, 121.4 + k * 0.00001, 30.0f, 1 + k / 10,
                          true, (uint32_t)(k + 1), t_us, 1.2f, 9, 2);
    }
    staging_flush();
    printf("racedrop: staged %d samples, restarting without end...\n", samples);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

static void cmd_rowdrop(int samples) {
    if (!row_store_begin("RDROP", 1700000000u, true)) {
        printf("rowdrop: begin failed\n");
        return;
    }
    for (int k = 0; k < samples; k++)
        row_store_sample((uint32_t)(k * 100), 31.2, 121.4 + k * 0.00001,
                         2.5f, 24, 50, true);
    staging_flush();
    printf("rowdrop: staged %d samples, restarting without end...\n", samples);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

static int wifi_next_arg(char **pp, char *out, int cap) {
    char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) { *pp = p; if (cap > 0) out[0] = 0; return 0; }
    int n = 0;
    if (*p == '"' || *p == '\'') {
        char q = *p++;
        while (*p && *p != q) { if (n < cap - 1) out[n++] = *p; p++; }
        if (*p == q) p++;
        out[n] = 0;
    } else {
        while (*p && *p != ' ' && *p != '\t') { if (n < cap - 1) out[n++] = *p; p++; }
        out[n] = 0;
    }
    *pp = p;
    return n;
}

static void wifi_print_status(void) {
    char st[96];
    netcfg_status(st, sizeof st);
    printf("WIFI status='%s' ap='%s' sta='%s' ip='%s' connected=%d desired=%d\n",
           st, netcfg_ap_ssid(), netcfg_sta_ssid(), netcfg_ip(),
           netcfg_connected() ? 1 : 0, netcfg_wifi_desired() ? 1 : 0);
    int n = netcfg_wifi_saved_count();
    printf("WIFI saved=%d", n);
    for (int i = 0; i < n; i++) {
        char ssid[33];
        if (netcfg_wifi_saved_get(i, ssid, sizeof ssid)) printf(" '%s'", ssid);
    }
    printf("\n");
}

static void cmd_wifi(void) {
    const char *raw = s_raw_line;
    const char *p = raw;
    while (*p == ' ' || *p == '\t') p++;
    if (!strncmp(p, "wifi", 4)) p += 4; else p += strlen(p);
    while (*p == ' ' || *p == '\t') p++;
    char *pp = (char *)p;
    char a1[33] = {0}, a2[65] = {0};
    int n1 = wifi_next_arg(&pp, a1, sizeof a1);
    if (n1 == 0 || !strcasecmp(a1, "status")) { wifi_print_status(); return; }
    if (!strcasecmp(a1, "off")) {
        bool ok = netcfg_wifi_stop();
        printf("wifi off -> %d\n", ok ? 1 : 0);
        wifi_print_status();
        return;
    }
    if (!strcasecmp(a1, "forget")) {
        char ss[33] = {0};
        if (wifi_next_arg(&pp, ss, sizeof ss) == 0) {
            printf("usage: wifi forget <ssid>\n");
            return;
        }
        bool ok = netcfg_wifi_forget(ss);
        printf("wifi forget '%s' -> %d\n", ss, ok ? 1 : 0);
        wifi_print_status();
        return;
    }
    if (!strcasecmp(a1, "set")) {
        if (wifi_next_arg(&pp, a1, sizeof a1) == 0) {
            printf("usage: wifi set <ssid> <pass>\n");
            return;
        }
    }
    int n2 = wifi_next_arg(&pp, a2, sizeof a2);
    while (*pp == ' ' || *pp == '\t') pp++;
    if (n2 == 0 || *pp) {
        printf("usage: wifi [status] | wifi [set] <ssid> <pass> | wifi off | wifi forget <ssid>\n"
               "       quote args with spaces: wifi set \"My SSID\" \"pass word\"\n");
        return;
    }
    bool ok = netcfg_wifi_connect(a1, a2);
    printf("wifi set ssid='%s' pass_len=%u started=%d\n", a1,
           (unsigned)strlen(a2), ok ? 1 : 0);
}

static void cb_dbg_confirm_yes(void) { app_toast("CONFIRM YES"); }
static void cb_dbg_confirm_no(void) { app_toast("CONFIRM NO"); }

static void print_power_status(void) {
    char wst[64];
    netcfg_status(wst, sizeof wst);
    int eff_b = app_effective_brightness();
    int eff_l = app_effective_led_brightness();
    ml307c_status_t st4;
    ml307c_get_status(&st4);
    printf("POWER save=%d brightness=%d(saved=%d duty=%u/1023) led=%d(saved=%d) fps=%d\n",
           g.power_save ? 1 : 0, eff_b, g.set_brightness,
           (unsigned)lcd_brightness_duty(eff_b),
           eff_l, g.set_ledbright, app_ui_fps());
    printf("    wifi=%d(%s) st='%s' ap='%s' sta='%s' ip='%s'\n",
           netcfg_running() ? 1 : 0, netcfg_connected() ? "connected" : "not-connected",
           wst, netcfg_ap_ssid(), netcfg_sta_ssid(), netcfg_ip());
    printf("    bt=%d(%s) 4g=%s model=%s online=%d csq=%d AT=%d 4g_uart=%d\n",
           btmap_enabled() ? 1 : 0, btmap_state(),
           ml307c_state_name(st4.state), st4.model, st4.online ? 1 : 0,
           st4.csq, st4.at_ok ? 1 : 0, ml307c_uart_ready() ? 1 : 0);
}

static void cmd_tracklen(const char *arg) {
    int *slots = (int *)heap_caps_malloc(sizeof(int) * (size_t)TSTORE_EXT_SLOTS,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    track_t *t = (track_t *)heap_caps_malloc(sizeof(track_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!slots || !t) {
        printf("TRACKLEN oom\n");
        free(slots); free(t);
        return;
    }
    int n = tstore_slots(slots, TSTORE_EXT_SLOTS);
    if (arg && strcmp(arg, "all") != 0) {
        int want = atoi(arg);
        n = (want >= 0 && want < TSTORE_EXT_SLOTS) ? tstore_load(want, t) ? 1 : 0 : 0;
        if (n) slots[0] = want;
    }
    int shown = 0;
    for (int i = 0; i < n; i++) {
        int slot = slots[i];
        if (!tstore_load(slot, t)) continue;
        float geom = track_geometry_perimeter(t);
        float diff = (geom > 0.001f) ? (t->lengthM - geom) / geom * 100.0f : 0.0f;
        if (!t->geo || t->nscale <= 1e-9f) {
            printf("TRACKLEN slot=%d name='%s' len=%.1fm geom=%.1f(norm) diff=%+.2f%% pts=%d geo=%d\n",
                   slot, t->name, (double)t->lengthM, (double)geom, (double)diff,
                   t->N, t->geo ? 1 : 0);
        } else {
            printf("TRACKLEN slot=%d name='%s' len=%.1fm geom=%.1fm diff=%+.2f%% pts=%d geo=%d\n",
                   slot, t->name, (double)t->lengthM, (double)geom, (double)diff,
                   t->N, t->geo ? 1 : 0);
        }
        shown++;
    }
    printf("TRACKLEN done=%d\n", shown);
    free(slots);
    free(t);
}

static void cmd_tracklentest(void) {
    track_t *a = (track_t *)heap_caps_malloc(sizeof(track_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    track_t *b = (track_t *)heap_caps_malloc(sizeof(track_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    pt_t *mix = (pt_t *)heap_caps_malloc(sizeof(pt_t) * TRK_N,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!a || !b || !mix) {
        printf("TRACKLENTEST oom\n");
        free(a); free(b); free(mix);
        return;
    }
    bool ok = true;
    /* 1) known closed square 100x100 m -> 400 m */
    pt_t sq[4] = { {0, 0}, {100, 0}, {100, 100}, {0, 100} };
    track_build_geo(a, sq, 4, 31.0, 121.0, "TSQ", 0);
    float e1 = fabsf(a->lengthM - 400.0f) / 400.0f * 100.0f;
    printf("TRACKLENTEST square100 len=%.2f geom=%.2f err=%.3f%% pts=%d\n",
           (double)a->lengthM, (double)track_geometry_perimeter(a),
           (double)e1, a->N);
    if (e1 >= 1.0f) ok = false;
    /* 2) rectangle 120x60 m -> 360 m */
    pt_t rc[4] = { {0, 0}, {120, 0}, {120, 60}, {0, 60} };
    track_build_geo(b, rc, 4, 31.0, 121.0, "TRC", 0);
    float e2 = fabsf(b->lengthM - 360.0f) / 360.0f * 100.0f;
    printf("TRACKLENTEST rect120x60 len=%.2f geom=%.2f err=%.3f%% pts=%d\n",
           (double)b->lengthM, (double)track_geometry_perimeter(b),
           (double)e2, b->N);
    if (e2 >= 1.0f) ok = false;
    /* 3) track_build_from_points with source track: must inherit ~400 m, not 180 */
    track_build_from_points(b, a->points, a->N, a, "TNEW", 0);
    float e3 = fabsf(b->lengthM - 400.0f) / 400.0f * 100.0f;
    bool bug180 = fabsf(b->lengthM - 180.0f) < 10.0f;
    printf("TRACKLENTEST from_points len=%.2f geom=%.2f err=%.3f%% bug180=%d geo=%d pts=%d\n",
           (double)b->lengthM, (double)track_geometry_perimeter(b),
           (double)e3, bug180 ? 1 : 0, b->geo ? 1 : 0, b->N);
    if (e3 >= 1.0f || bug180 || !b->geo || b->glat0 != 31.0) ok = false;
    /* 4) fusion-like: average two slightly different traces, then build with source */
    for (int i = 0; i < TRK_N; i++) {
        float dx = 0.003f * cosf((float)i * 0.05f);
        float dy = 0.003f * sinf((float)i * 0.05f);
        mix[i] = a->points[i];
        if (i >= TRK_N / 2) { mix[i].x += dx; mix[i].y += dy; }
    }
    track_build_from_points(b, mix, TRK_N, a, "TFUSE", 0);
    float e4 = fabsf(b->lengthM - 400.0f) / 400.0f * 100.0f;
    printf("TRACKLENTEST fuse len=%.2f geom=%.2f err=%.3f%% pts=%d\n",
           (double)b->lengthM, (double)track_geometry_perimeter(b),
           (double)e4, b->N);
    if (e4 >= 1.0f) ok = false;   /* mixed trace intentionally perturbed */
    printf("TRACKLENTEST ok=%d\n", ok ? 1 : 0);
    free(a); free(b); free(mix);
}

static track_t *dbg_find_track_slot(int slot) {
    for (int i = 0; i < g.ntracks; i++)
        if (g.tracks[i].store_slot == slot) return &g.tracks[i];
    return NULL;
}

static track_t *dbg_find_track_id(const rb_uuid_t *id) {
    if (!id || rb_uuid_is_zero(id)) return NULL;
    for (int i = 0; i < g.ntracks; i++)
        if (!rb_uuid_is_zero(&g.tracks[i].id) && rb_uuid_equal(&g.tracks[i].id, id))
            return &g.tracks[i];
    return NULL;
}

static track_t *s_td_saved_track;
static bool s_td_saved_valid;
static int s_td_mod_slot = -1;
static int s_td_mod_old_rev;

static void cmd_trackdetail_sel(int slot, int rev_mode) {
    track_t *t = dbg_find_track_slot(slot);
    if (!t) { printf("TRACKDETAIL slot=%d not found\n", slot); return; }
    if (rev_mode >= 0) {
        if (s_td_mod_slot >= 0) {
            track_t *prev = dbg_find_track_slot(s_td_mod_slot);
            if (prev) prev->reverse = s_td_mod_old_rev;
        }
        s_td_mod_slot = slot;
        s_td_mod_old_rev = t->reverse;
        t->reverse = rev_mode ? 1 : 0;
    }
    if (!s_td_saved_valid) {
        s_td_saved_track = g.engine.track;
        s_td_saved_valid = true;
    }
    g.engine.track = t;
    app_go(SC_TRACK_DETAIL, 1);
    printf("TRACKDETAIL slot=%d name='%s' reverse=%d (RAM only)\n",
           slot, t->name, t->reverse ? 1 : 0);
}

static void cmd_trackdetail_restore(void) {
    if (s_td_mod_slot >= 0) {
        track_t *prev = dbg_find_track_slot(s_td_mod_slot);
        if (prev) prev->reverse = s_td_mod_old_rev;
        s_td_mod_slot = -1;
    }
    if (s_td_saved_valid) {
        g.engine.track = s_td_saved_track;
        s_td_saved_valid = false;
    }
    app_go(SC_HOME, 1);
    printf("TRACKDETAIL restore\n");
}

static void cmd_gt0test(void) {
    if (race_store_active()) { printf("GT0TEST busy active\n"); return; }
    int before = race_store_count();
    bool ok = true;
    if (!race_store_begin(-1, "GT0TEST", 0, NULL, NULL, 0)) {
        printf("GT0TEST begin failed\n");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(35));
    const uint64_t t0_fix = 3600000000ULL;   /* arbitrary GNSS time-of-day us */
    race_store_mark_t0(t0_fix);
    race_store_sample_g(31.2, 121.4, 36.0f, 1, true, 9001, t0_fix,
                        1.5f, 10, 2, 500, -1200);
    race_store_sample_g(31.20001, 121.40001, 36.0f, 1, true, 9002,
                        t0_fix + 120000ULL, 1.5f, 10, 2, -250, 750);
    float lap = 0.120f;
    race_store_end_newtrack(1, &lap, 0.120f);
    int slot = race_store_count() - 1;
    race_hdr_t h;
    memset(&h, 0, sizeof h);
    race_sample_v4_t a, b;
    race_sample_v2_t v2;
    memset(&a, 0, sizeof a); memset(&b, 0, sizeof b); memset(&v2, 0, sizeof v2);
    bool hi = race_store_info(slot, &h);
    bool ra = race_store_read_sample_v4(slot, 0, &a);
    bool rb = race_store_read_sample_v4(slot, 1, &b);
    bool rv2 = race_store_read_sample_v2(slot, 0, &v2);
    char cmsg[160] = "";
    int cc = cloud_sync_dbg_check_payload(slot, cmsg, sizeof cmsg);
    char csvrow[256] = "";
    bool csv_ok = netcfg_dbg_first_csv_row(slot, csvrow, sizeof csvrow) &&
                  strstr(csvrow, ",0.500,-1.200") != NULL;
    if (!hi || h.sample_size != RACE_SAMPLE_V4_SIZE ||
        h.reserved_w != RACE_T0_MAGIC || h.reserved_v < 20 ||
        !ra || !rb || a.t_ms != 0 || b.t_ms != 120 ||
        a.g_lat_mg != 500 || a.g_long_mg != -1200 ||
        b.g_lat_mg != -250 || b.g_long_mg != 750 || !rv2 || cc != 0 || !csv_ok)
        ok = false;
    bool del = race_store_delete(slot);
    app_reload_logs();
    int after = race_store_count();
    /* Legacy 24-byte session readability + G=0 check. */
    int lslot = -1;
    race_hdr_t lh;
    race_sample_v4_t lv;
    for (int i = 0; i < race_store_count(); i++) {
        if (race_store_info(i, &lh) && lh.sample_size == RACE_SAMPLE_V3_SIZE) {
            lslot = i;
            break;
        }
    }
    bool legacy_ok = true;
    if (lslot >= 0) {
        memset(&lv, 0, sizeof lv);
        legacy_ok = race_store_read_sample_v4(lslot, 0, &lv) &&
                    lv.g_lat_mg == 0 && lv.g_long_mg == 0;
    }
    /* Simulated GNSS crossing: normal crossing and outlap-ending crossing
     * should both set engine.race_t0_fix_us for the first data-start lap_event. */
    bool cross_norm = false, cross_out = false;
    {
        int *tslots = (int *)heap_caps_malloc(sizeof(int) * 16, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        engine_t *eng = (engine_t *)heap_caps_malloc(sizeof(engine_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        int nt = (tslots && tr && eng) ? tstore_slots(tslots, 16) : 0;
        if (nt > 0 && tstore_load(tslots[0], tr) && tr->geo && tr->nscale > 1e-9f) {
            geo_ref_t ref = { tr->glat0, tr->glon0 };
            float mx = 0, my = 0;
            geo_meters(&ref, tr->line_lat, tr->line_lon, &mx, &my);
            float h = tr->line_hdg;
            double lat0, lon0, lat1, lon1;
            geo_from_meters(&ref, mx - 10.0f * cosf(h), my - 10.0f * sinf(h), &lat0, &lon0);
            geo_from_meters(&ref, mx + 10.0f * cosf(h), my + 10.0f * sinf(h), &lat1, &lon1);
            engine_init(eng, tr, false, &g.imu);
            engine_update_gnss(eng, 1.0f, lat0, lon0, 20.0f, true, 7001, 1000000ULL);
            engine_update_gnss(eng, 1.0f, lat1, lon1, 20.0f, true, 7002, 2000000ULL);
            cross_norm = eng->lap_event && eng->race_t0_fix_us > 1000000ULL &&
                         eng->race_t0_fix_us <= 2000000ULL;
            engine_init(eng, tr, false, &g.imu);
            engine_update_gnss(eng, 1.0f, lat1, lon1, 20.0f, true, 7101, 3000000ULL);
            engine_update_gnss(eng, 1.0f, lat0, lon0, 20.0f, true, 7102, 4000000ULL);
            engine_update_gnss(eng, 1.0f, lat1, lon1, 20.0f, true, 7103, 5000000ULL);
            cross_out = eng->lap_event && !eng->outlap_pending &&
                        eng->race_t0_fix_us > 4000000ULL &&
                        eng->race_t0_fix_us <= 5000000ULL;
        }
        free(tslots); free(tr); free(eng);
    }
    if (!cross_norm || !cross_out) ok = false;
    printf("GT0TEST ok=%d slot=%d size=%u magic=%d off=%lums tms=(%lu,%lu) "
           "g=(%d,%d)/(%d,%d) v2=%d csvrow=%d payload=(%s) del=%d count=%d->%d "
           "legacy_ok=%d lslot=%d cross=(%d,%d)\n",
           ok ? 1 : 0, slot, h.sample_size,
           race_hdr_t0_valid(&h) ? 1 : 0, (unsigned long)h.reserved_v,
           (unsigned long)a.t_ms, (unsigned long)b.t_ms,
           a.g_lat_mg, a.g_long_mg, b.g_lat_mg, b.g_long_mg,
           rv2 ? 1 : 0, csv_ok ? 1 : 0, cmsg, del ? 1 : 0, before, after,
           legacy_ok ? 1 : 0, lslot, cross_norm ? 1 : 0, cross_out ? 1 : 0);
}

static bool perftrig_check(perf_trig_t *t, bool accel, float start, float th,
                          float spd, float g, int64_t ms, bool want,
                          const char *tag, bool *ok, int *cases)
{
    bool got = perf_trig_step(t, accel, start, th, spd, g, ms);
    (*cases)++;
    if (got != want) {
        printf("PERFTRIGTEST fail case='%s' t=%lld spd=%.2f g=%+.2f got=%d want=%d phase=%s\n",
               tag, (long long)ms, (double)spd, (double)g, got ? 1 : 0,
               want ? 1 : 0, perf_trig_phase_name(t->phase));
        *ok = false;
    }
    return got;
}

static void cmd_perftrigtest(void) {
    perf_trig_t t;
    bool ok = true;
    int cases = 0;
    const float th = 0.15f;

    /* A: stationary with low G, fresh G rise triggers. */
    perf_trig_reset(&t);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 0, false, "A-still0", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 100, false, "A-still100", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 200, false, "A-confirm", &ok, &cases);
    if (t.phase != PERF_TRIG_READY) { printf("PERFTRIGTEST fail A-phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 0, th, 0, 0.20f, 216, true, "A-trigger", &ok, &cases);

    /* B: moving/high G, stop with residual high G, G low then fresh rise. */
    perf_trig_reset(&t);
    perftrig_check(&t, true, 0, th, 15, 0.20f, 0, false, "B-moving1", &ok, &cases);
    perftrig_check(&t, true, 0, th, 15, 0.20f, 100, false, "B-moving2", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 200, false, "B-stop-high1", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 300, false, "B-stop-high2", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 400, false, "B-stop-high3", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 500, false, "B-old-high", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 516, false, "B-baseline", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 532, true, "B-trigger", &ok, &cases);

    /* C: speed leaves +/-1 km/h tolerance -> reset, old high G cannot trigger
     *    after re-stop. (1.2 km/h is now outside; 1.0 is covered in D/H.) */
    perf_trig_reset(&t);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 0, false, "C-stop-high", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 100, false, "C-stop-high2", &ok, &cases);
    perftrig_check(&t, true, 0, th, 1.2f, 0.20f, 150, false, "C-move1p2", &ok, &cases);
    if (t.phase != PERF_TRIG_WAIT_SPEED) { printf("PERFTRIGTEST fail C-reset phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 0, th, 0, 0.20f, 166, false, "C-restop", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 300, false, "C-old-high1", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 366, false, "C-old-high2", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 400, false, "C-old-high3", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 416, false, "C-baseline", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 432, true, "C-trigger", &ok, &cases);

    /* D: G high during debounce does not trigger at confirmation; speed
     *    jitter 0.9/1.0 km/h stays still (inclusive ±1.0), 1.1 resets. */
    perf_trig_reset(&t);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 0, false, "D-low0", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 100, false, "D-high-debounce", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 200, false, "D-high-confirm1", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 216, false, "D-high-confirm2", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 232, false, "D-low-after", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 248, true, "D-trigger", &ok, &cases);

    perf_trig_reset(&t);
    perftrig_check(&t, true, 0, th, 0.9f, 0.05f, 0, false, "D-jit-still", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0.9f, 0.05f, 200, false, "D-jit-confirm", &ok, &cases);
    if (t.phase != PERF_TRIG_READY) { printf("PERFTRIGTEST fail D-jit phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 0, th, 1.0f, 0.05f, 216, false, "D-jit-1p0-still", &ok, &cases);
    if (t.phase != PERF_TRIG_READY) { printf("PERFTRIGTEST fail D-jit-1p0 phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 0, th, 1.1f, 0.20f, 232, false, "D-jit-1p1-reset", &ok, &cases);
    if (t.phase != PERF_TRIG_WAIT_SPEED) { printf("PERFTRIGTEST fail D-jit-1p1 phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 0, th, 0, 0.20f, 248, false, "D-restop-high", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 448, false, "D-restop-old", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.05f, 464, false, "D-restop-base", &ok, &cases);
    perftrig_check(&t, true, 0, th, 0, 0.20f, 480, true, "D-restop-trig", &ok, &cases);

    /* E: 100-0 symmetric: brake G triggers only after start speed hold. */
    perf_trig_reset(&t);
    perftrig_check(&t, false, 100, th, 120, 0.05f, 0, false, "E-hold0", &ok, &cases);
    perftrig_check(&t, false, 100, th, 120, 0.05f, 100, false, "E-hold100", &ok, &cases);
    perftrig_check(&t, false, 100, th, 120, 0.05f, 200, false, "E-confirm", &ok, &cases);
    if (t.phase != PERF_TRIG_READY) { printf("PERFTRIGTEST fail E-phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, false, 100, th, 120, -0.20f, 216, true, "E-trigger", &ok, &cases);

    /* F: below start speed never triggers; stale negative G ignored until
     *    start speed re-held and G crosses down freshly. */
    perf_trig_reset(&t);
    perftrig_check(&t, false, 100, th, 80, -0.20f, 0, false, "F-slow1", &ok, &cases);
    if (t.phase != PERF_TRIG_WAIT_SPEED) { printf("PERFTRIGTEST fail F-wait phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, false, 100, th, 120, -0.20f, 100, false, "F-fast-high", &ok, &cases);
    perftrig_check(&t, false, 100, th, 120, -0.20f, 300, false, "F-old-neg1", &ok, &cases);
    perftrig_check(&t, false, 100, th, 120, -0.20f, 350, false, "F-old-neg2", &ok, &cases);
    perftrig_check(&t, false, 100, th, 99.4f, -0.20f, 366, false, "F-drop-reset", &ok, &cases);
    if (t.phase != PERF_TRIG_WAIT_SPEED) { printf("PERFTRIGTEST fail F-reset phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, false, 100, th, 120, 0.05f, 400, false, "F-rehold0", &ok, &cases);
    perftrig_check(&t, false, 100, th, 120, 0.05f, 600, false, "F-rehold-confirm", &ok, &cases);
    perftrig_check(&t, false, 100, th, 120, -0.20f, 616, true, "F-trigger", &ok, &cases);

    /* G: custom accelerating 20-100 holds the configured start speed; speed 0
     *    or far from 20 must not trigger/reset, then hold + low->high G does. */
    perf_trig_reset(&t);
    perftrig_check(&t, true, 20, th, 20, 0.05f, 0, false, "G-custom-hold0", &ok, &cases);
    perftrig_check(&t, true, 20, th, 20, 0.05f, 200, false, "G-confirm", &ok, &cases);
    if (t.phase != PERF_TRIG_READY) { printf("PERFTRIGTEST fail G-phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 20, th, 20, 0.20f, 216, true, "G-trigger", &ok, &cases);

    perf_trig_reset(&t);
    perftrig_check(&t, true, 20, th, 0, 0.20f, 0, false, "G-zero-start", &ok, &cases);
    if (t.phase != PERF_TRIG_WAIT_SPEED) { printf("PERFTRIGTEST fail G-zero-phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 20, th, 20, 0.20f, 16, false, "G-hold-high", &ok, &cases);
    perftrig_check(&t, true, 20, th, 20, 0.20f, 216, false, "G-old-high1", &ok, &cases);
    perftrig_check(&t, true, 20, th, 22, 0.20f, 232, false, "G-far-reset", &ok, &cases);
    if (t.phase != PERF_TRIG_WAIT_SPEED) { printf("PERFTRIGTEST fail G-far-phase=%s\n", perf_trig_phase_name(t.phase)); ok = false; }
    perftrig_check(&t, true, 20, th, 20, 0.05f, 248, false, "G-rehold0", &ok, &cases);
    perftrig_check(&t, true, 20, th, 20, 0.05f, 448, false, "G-rehold-confirm", &ok, &cases);
    perftrig_check(&t, true, 20, th, 20, 0.20f, 464, true, "G-rehold-trig", &ok, &cases);

    /* H: accel start=0 tolerance boundaries (|speed| <= 1.0 valid incl. the
     *    1.0 edge and negative values; |speed| > 1.0 resets to WAIT_SPEED). */
    {
        static const float good_spd[] = { 0.0f, 0.9f, 1.0f, -0.9f, -1.0f };
        for (unsigned i = 0; i < sizeof(good_spd) / sizeof(good_spd[0]); i++) {
            char tag[32];
            perf_trig_reset(&t);
            snprintf(tag, sizeof tag, "H-ok%.1f-still", (double)good_spd[i]);
            perftrig_check(&t, true, 0, th, good_spd[i], 0.05f, 0, false, tag, &ok, &cases);
            snprintf(tag, sizeof tag, "H-ok%.1f-confirm", (double)good_spd[i]);
            perftrig_check(&t, true, 0, th, good_spd[i], 0.05f, 200, false, tag, &ok, &cases);
            if (t.phase != PERF_TRIG_READY) {
                printf("PERFTRIGTEST fail H-ok%.1f phase=%s\n", (double)good_spd[i],
                       perf_trig_phase_name(t.phase));
                ok = false;
            }
            snprintf(tag, sizeof tag, "H-ok%.1f-trig", (double)good_spd[i]);
            perftrig_check(&t, true, 0, th, good_spd[i], 0.20f, 216, true, tag, &ok, &cases);
        }
        static const float bad_spd[] = { 1.1f, -1.1f };
        for (unsigned i = 0; i < sizeof(bad_spd) / sizeof(bad_spd[0]); i++) {
            char tag[32];
            perf_trig_reset(&t);
            snprintf(tag, sizeof tag, "H-bad%.1f-wait", (double)bad_spd[i]);
            perftrig_check(&t, true, 0, th, bad_spd[i], 0.05f, 0, false, tag, &ok, &cases);
            if (t.phase != PERF_TRIG_WAIT_SPEED) {
                printf("PERFTRIGTEST fail H-bad%.1f phase=%s\n", (double)bad_spd[i],
                       perf_trig_phase_name(t.phase));
                ok = false;
            }
            snprintf(tag, sizeof tag, "H-bad%.1f-hold", (double)bad_spd[i]);
            perftrig_check(&t, true, 0, th, bad_spd[i], 0.05f, 250, false, tag, &ok, &cases);
            if (t.phase != PERF_TRIG_WAIT_SPEED) {
                printf("PERFTRIGTEST fail H-bad%.1f-hold phase=%s\n", (double)bad_spd[i],
                       perf_trig_phase_name(t.phase));
                ok = false;
            }
        }
    }

    printf("PERFTRIGTEST ok=%d cases=%d zero_kmh=%.1f accel_tol_kmh=%.1f decel_tol_kmh=%.1f debounce_ms=%d\n",
           ok ? 1 : 0, cases, (double)PERF_ZERO_KMH,
           (double)PERF_ACCEL_START_TOL_KMH, (double)PERF_DECEL_START_TOL_KMH,
           PERF_STILL_DEBOUNCE_MS);
}

static float *s_bigsave_lt = NULL;
static int *s_bigsave_li = NULL;
static float *s_bigsave_old_lt;
static int *s_bigsave_old_li;
static int s_bigsave_old_n, s_bigsave_old_cap;
static bool s_bigsave_old_valid, s_bigsave_old_logged;
static float s_bigsave_old_time;

static void racebigsave_restore_engine(void) {
    if (!s_bigsave_lt && !s_bigsave_li) return;
    free(s_bigsave_lt);
    free(s_bigsave_li);
    s_bigsave_lt = NULL;
    s_bigsave_li = NULL;
    g.engine.lapLogTime = s_bigsave_old_lt;
    g.engine.lapLogIndex = s_bigsave_old_li;
    g.engine.lapLogN = s_bigsave_old_n;
    g.engine.lapLogCap = s_bigsave_old_cap;
    g.engine.time = s_bigsave_old_time;
    g.engine.logged = s_bigsave_old_logged;
    g.engine_valid = s_bigsave_old_valid;
}

static void cmd_racebigsave(int laps, int spl) {
    if (race_store_active() || screens_save_busy()) {
        printf("RACEBIGSAVE busy active/saving\n");
        return;
    }
    if (laps < 1) laps = 1;
    if (laps > 500) laps = 500;
    if (spl < 1) spl = 1;
    if (spl > 2000) spl = 2000;
    long long total = (long long)laps * (long long)spl;
    if (total > 300000) { printf("RACEBIGSAVE too many samples\n"); return; }
    uint32_t expect_bytes = (uint32_t)(total * RACE_SAMPLE_V4_SIZE);
    if (race_store_free_bytes() < expect_bytes + 2u * 1024u * 1024u) {
        printf("RACEBIGSAVE not enough free (%u KB)\n",
               (unsigned)(race_store_free_bytes() / 1024u));
        return;
    }
    racebigsave_restore_engine();
    if (!race_store_begin(0, "TESTBIG", 1, NULL, NULL, 0)) {
        printf("RACEBIGSAVE begin failed\n");
        return;
    }
    int slot = race_store_current_slot();
    int64_t t0 = esp_timer_get_time();
    uint64_t t_us = 3600000000ULL;
    uint32_t seq = 1;
    for (int i = 0; i < (int)total; i++) {
        if (i > 0) t_us += 60000ULL;
        int lap = i / spl + 1;
        float ph = (float)i * 0.01f;
        double lat = 31.2000 + (double)(i % 997) * 0.00001;
        double lon = 121.4000 + (double)(i % 991) * 0.00001;
        float spd = 30.0f + 20.0f * sinf(ph);
        int16_t glat = (int16_t)(600.0f * sinf(ph * 0.7f));
        int16_t glon = (int16_t)(1000.0f * sinf(ph * 0.5f));
        race_store_sample_g(lat, lon, spd, lap, true, seq++, t_us,
                            1.5f, 12, 2, glat, glon);
        if ((i & 63) == 63) vTaskDelay(1);
    }
    int64_t gen_ms = (esp_timer_get_time() - t0) / 1000;
    float *lt = (float *)heap_caps_calloc((size_t)laps, sizeof(float),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int *li = (int *)heap_caps_calloc((size_t)laps, sizeof(int),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!lt || !li) {
        free(lt); free(li);
        race_store_abort();
        printf("RACEBIGSAVE oom engine lap arrays\n");
        return;
    }
    float lap_s = (float)spl * 0.060f;
    for (int i = 0; i < laps; i++) { lt[i] = lap_s; li[i] = i; }
    s_bigsave_old_lt = g.engine.lapLogTime;
    s_bigsave_old_li = g.engine.lapLogIndex;
    s_bigsave_old_n = g.engine.lapLogN;
    s_bigsave_old_cap = g.engine.lapLogCap;
    s_bigsave_old_time = g.engine.time;
    s_bigsave_old_logged = g.engine.logged;
    s_bigsave_old_valid = g.engine_valid;
    s_bigsave_lt = lt;
    s_bigsave_li = li;
    g.engine.lapLogTime = lt;
    g.engine.lapLogIndex = li;
    g.engine.lapLogN = laps;
    g.engine.lapLogCap = laps;
    g.engine.time = (float)total * 0.060f;
    g.engine.logged = false;
    g.engine_valid = true;
    int r = screens_race_save_begin(1);
    if (r != 1) {
        printf("RACEBIGSAVE start failed r=%d slot=%d gen_ms=%lld\n",
               r, slot, (long long)gen_ms);
        if (race_store_active()) race_store_abort();
        racebigsave_restore_engine();
        return;
    }
    printf("RACEBIGSAVE start laps=%d spl=%d samples=%d bytes=%u slot=%d gen_ms=%lld async=1\n",
           laps, spl, (int)total, (unsigned)expect_bytes, slot, (long long)gen_ms);
}

static bool racebig_is_test_slot(int slot, race_hdr_t *out) {
    race_hdr_t h;
    if (slot < 0 || !race_store_info(slot, &h)) return false;
    if (strcmp(h.track_name, "TESTBIG") != 0) return false;
    if (out) *out = h;
    return true;
}

static void racebig_print_stage(const char *tag, int slot, int64_t extra_ms) {
    uint8_t pool = 0;
    uint16_t st = 0;
    uint32_t stbytes = 0;
    staging_state(&pool, &st, &stbytes);
    printf("RACEBIGTEST %s slot=%d race=%d logs=%d pending=%d used_kb=%u free_kb=%u "
           "stg_state=%u stg_bytes=%u ms=%lld\n",
           tag, slot, race_store_count(), g.nlog,
           race_store_has_pending() ? 1 : 0,
           (unsigned)(race_store_used_bytes() / 1024u),
           (unsigned)(race_store_free_bytes() / 1024u),
           (unsigned)st, (unsigned)stbytes, (long long)extra_ms);
}

static void cmd_racebig_del(int slot) {
    race_hdr_t h;
    bool is_test = racebig_is_test_slot(slot, &h);
    bool ok = is_test && race_store_delete(slot);
    if (ok) app_reload_logs();
    if (ok) racebigsave_restore_engine();
    printf("RACEBIGTEST del slot=%d test=%d ok=%d race=%d logs=%d used_kb=%u free_kb=%u pending=%d\n",
           slot, is_test ? 1 : 0, ok ? 1 : 0, race_store_count(), g.nlog,
           (unsigned)(race_store_used_bytes() / 1024u),
           (unsigned)(race_store_free_bytes() / 1024u),
           race_store_has_pending() ? 1 : 0);
}

static void cmd_racebigtest(int laps, int spl, bool del) {
    if (race_store_active()) { printf("RACEBIGTEST busy active\n"); return; }
    if (laps < 1) laps = 1;
    if (laps > 500) laps = 500;
    if (spl < 1) spl = 1;
    if (spl > 2000) spl = 2000;
    long long total = (long long)laps * (long long)spl;
    if (total > 300000) {
        printf("RACEBIGTEST too many samples=%lld (max 300000)\n", total);
        return;
    }
    uint32_t expect_bytes = (uint32_t)(total * RACE_SAMPLE_V4_SIZE);
    if (race_store_free_bytes() < expect_bytes + 2u * 1024u * 1024u) {
        printf("RACEBIGTEST not enough free (%u KB free, need %u KB)\n",
               (unsigned)(race_store_free_bytes() / 1024u),
               (unsigned)((expect_bytes + 2u * 1024u * 1024u) / 1024u));
        return;
    }
    int before_race = race_store_count();
    int before_logs = g.nlog;
    if (!race_store_begin(0, "TESTBIG", 1, NULL, NULL, 0)) {
        printf("RACEBIGTEST begin failed\n");
        return;
    }
    int slot = race_store_current_slot();
    float *times = (float *)calloc((size_t)laps, sizeof(float));
    if (!times) {
        race_store_abort();
        printf("RACEBIGTEST oom times\n");
        return;
    }
    int64_t t0 = esp_timer_get_time();
    uint64_t t_us = 3600000000ULL;
    uint32_t seq = 1;
    const float lap_s = (float)spl * 0.060f;
    for (int l = 1; l <= laps; l++) times[l - 1] = lap_s;
    for (int i = 0; i < (int)total; i++) {
        if (i > 0) t_us += 60000ULL;
        int lap = i / spl + 1;
        float ph = (float)i * 0.01f;
        double lat = 31.2000 + (double)(i % 997) * 0.00001;
        double lon = 121.4000 + (double)(i % 991) * 0.00001;
        float spd = 30.0f + 20.0f * sinf(ph);
        int16_t glat = (int16_t)(600.0f * sinf(ph * 0.7f));
        int16_t glon = (int16_t)(1000.0f * sinf(ph * 0.5f));
        race_store_sample_g(lat, lon, spd, lap, true, seq++, t_us,
                            1.5f, 12, 2, glat, glon);
        if ((i & 63) == 63) vTaskDelay(1);
    }
    int64_t gen_ms = (esp_timer_get_time() - t0) / 1000;
    printf("RACEBIGTEST gen laps=%d spl=%d samples=%d bytes=%u gen_ms=%lld "
           "slot=%d before_race=%d before_logs=%d\n",
           laps, spl, (int)total, (unsigned)expect_bytes, (long long)gen_ms,
           slot, before_race, before_logs);
    racebig_print_stage("gen_state", slot, gen_ms);

    int64_t t1 = esp_timer_get_time();
    race_store_end_newtrack(laps, times, (float)total * 0.060f);
    int64_t end_ms = (esp_timer_get_time() - t1) / 1000;
    free(times);
    race_hdr_t h;
    memset(&h, 0, sizeof(h));
    bool info = race_store_info(slot, &h);
    printf("RACEBIGTEST end_ms=%lld info=%d hdr_samples=%u hdr_span=%u hdr_laps=%u "
           "sample_size=%u pending=%d race=%d\n",
           (long long)end_ms, info ? 1 : 0, (unsigned)h.sample_count,
           (unsigned)h.record_span, (unsigned)h.lap_count,
           (unsigned)h.sample_size, race_store_has_pending() ? 1 : 0,
           race_store_count());
    racebig_print_stage("end_state", slot, end_ms);

    int64_t t2 = esp_timer_get_time();
    app_reload_logs();
    int64_t reload_ms = (esp_timer_get_time() - t2) / 1000;
    printf("RACEBIGTEST reload_ms=%lld race=%d logs=%d pending=%d\n",
           (long long)reload_ms, race_store_count(), g.nlog,
           race_store_has_pending() ? 1 : 0);

    if (del) {
        bool is_test = racebig_is_test_slot(slot, &h);
        bool del_ok = is_test && race_store_delete(slot);
        if (del_ok) app_reload_logs();
        printf("RACEBIGTEST cleanup del=%d test=%d race=%d logs=%d used_kb=%u free_kb=%u pending=%d\n",
               del_ok ? 1 : 0, is_test ? 1 : 0, race_store_count(), g.nlog,
               (unsigned)(race_store_used_bytes() / 1024u),
               (unsigned)(race_store_free_bytes() / 1024u),
               race_store_has_pending() ? 1 : 0);
        racebig_print_stage("clean_state", slot, 0);
    } else {
        printf("RACEBIGTEST kept slot=%d (use racebigtest del %d)\n", slot, slot);
    }
}

static void cmd_time(void) {
    time_t now = time(NULL);
    int64_t ep = (int64_t)now;
    bool valid = ep >= 1672531200LL;
    char ub[32] = "--", lb[32] = "--";
    if (valid) {
        struct tm tm;
        gmtime_r(&now, &tm);
        strftime(ub, sizeof ub, "%Y-%m-%d %H:%M:%S", &tm);
        time_t lt = (time_t)(ep + 8 * 3600);
        gmtime_r(&lt, &tm);
        strftime(lb, sizeof lb, "%Y-%m-%d %H:%M", &tm);
    }
    printf("TIME epoch=%lld valid=%d utc='%s' local='%s' (UTC+8) source=%s last_sync=%lld\n",
           (long long)ep, valid ? 1 : 0, ub, lb, cloud_sync_time_source(),
           (long long)cloud_sync_last_sync_time());
}

static void cmd_sys(void) {
    printf("SYS uptime=%.1fs reset_reason=%d screen=%d panel=%d overlay=%d sel=%d toast='%s'\n",
           (double)esp_timer_get_time() / 1e6, (int)esp_reset_reason(),
           (int)g.cur, g.row_panel, g.overlay_active, g.sel, g.toastMsg);
    print_power_status();
    gps_state_t *gp = gps_get();
    printf("    gps fix=%d sats=%d hdop=%.1f speed=%.1f lat=%.6f lon=%.6f seq=%u\n",
           gp->fix_type, gp->sats_used, (double)gp->hdop, (double)gp->speed_kmh,
           gp->lat, gp->lon, (unsigned)gp->fix_seq);
    float ref_mag = sqrtf(g.i_ox * g.i_ox + g.i_oy * g.i_oy + g.i_oz * g.i_oz);
    printf("    imu_ok=%d imu_chip=%s frame_ok=%d boot_ref=(%.3f,%.3f,%.3f) ref_mag=%.3f\n",
           g.imu_ok, mpu6050_chip_name(), g.i_frame_ok,
           (double)g.i_ox, (double)g.i_oy, (double)g.i_oz,
           (double)ref_mag);
    printf("    imu_phase=%d stable=%d progress=%.0f/%.0f ns=%d\n",
           g.imu_phase, g.imu_stable, (double)g.imu_progress, (double)IMU_CALIB_MS,
           g.imu_ns);
    {
        buzzer_idle_info_t ii;
        buzzer_get_idle_info(&ii);
        printf("    out=%s idle_mode=%d carrier=%dHz res=%dbit saved_outmode=%d\n",
               g.audio_out ? "SPEAKER" : "HEADPHONE", ii.mode, ii.carrier_hz,
               ii.res_bits, g.audio_out);
    }
    {
        char bc[640];
        app_boot_cal_report(bc, sizeof bc);
        printf("    %s\n", bc);
    }
    {
        char cs[320];
        cloud_sync_dbg_status(cs, sizeof cs);
        char *nl = strchr(cs, '\n');
        if (nl) *nl = 0;
        printf("    cloud %s\n", cs);
    }
    char ui[512];
    screens_dbg_ui(ui, sizeof ui);
    printf("    ui: %s\n", ui);
}

static const char *raw_after_words(const char *line, int nwords) {
    const char *p = line ? line : "";
    for (int i = 0; i < nwords; i++) {
        while (*p == ' ' || *p == '\t') p++;
        while (*p && *p != ' ' && *p != '\t') p++;
    }
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static void cmd_4g_status(void) {
    ml307c_status_t st;
    ml307c_get_status(&st);
    printf("4G state=%s online=%d csq=%d baud=%d model=%s mod=%s AT=%s DTU=%s link=%s ip=%s err=%s\n",
           ml307c_state_name(st.state), st.online ? 1 : 0, st.csq, st.baud,
           st.model, ml307c_module_name(st.module),
           st.at_ok ? "ok" : "-", st.dtu, st.link, st.ip,
           st.err[0] ? st.err : "-");
    printf("    int_free=%u int_min=%u dma_free=%u psram_free=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    printf("    g test: state=%d testing=%d kbps=%d.%dKB/s ttfb=%dms bytes=%d csq=%d msg='%s'\n",
           g.fourg_test_state, g.fourg_testing ? 1 : 0,
           g.fourg_test_kbps10 / 10, g.fourg_test_kbps10 % 10,
           g.fourg_test_ttfb_ms, g.fourg_test_bytes, g.fourg_test_csq,
           g.fourg_test_msg);
}

static void cmd_4g_navtest(void);

static void cmd_4g_attest(const char *sub) {
    char *resp = (char *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp) { printf("4G ATTEST oom\n"); return; }
    ml307c_status_t st;
    ml307c_get_status(&st);
    if (!st.online) {
        printf("4G ATTEST failed: offline (%s)\n", ml307c_state_name(st.state));
        free(resp);
        return;
    }
    if (sub && !strcmp(sub, "nav")) {
        free(resp);
        cmd_4g_navtest();
        return;
    }
    int status = 0, total = 0;
    int64_t t0 = esp_timer_get_time();
    int rc = ml307c_http_request("GET", "/healthz", NULL, 0,
                                 resp, 4095, &status, &total, 12000);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    if (rc == 0) {
        int n = total < 4095 ? total : 4095;
        resp[n] = 0;
        printf("4G healthz rc=0 status=%d bytes=%d total=%d time=%dms body='%.100s'\n",
               status, n, total, ms, resp);
    } else {
        printf("4G healthz rc=%d status=%d time=%dms\n", rc, status, ms);
    }
    free(resp);
}

static void cmd_4g_navtest(void) {
    ml307c_status_t st;
    ml307c_get_status(&st);
    if (!st.online) {
        printf("4G NAVTEST failed: offline (%s)\n", ml307c_state_name(st.state));
        return;
    }
    int w = 0, h = 0, status = 0;
    int64_t t0 = esp_timer_get_time();
    int bytes = nav_dbg_fetch_4g(&w, &h, &status);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    printf("4G NAVTEST rc=%d status=%d bytes=%d time=%dms w=%d h=%d frames=%d navstatus=%d\n",
           bytes > 0 ? 0 : -1, status, bytes, ms, w, h, nav_frames(), nav_status());
}

static void cmd_4g_test(void) {
    ml307c_status_t st;
    ml307c_get_status(&st);
    if (!st.online) {
        printf("4G TEST fail: offline (%s)\n", ml307c_state_name(st.state));
        return;
    }
    ml307c_speedtest_t before, r;
    ml307c_speedtest_get(&before);
    if (!ml307c_speedtest_start()) {
        printf("4G TEST fail: busy or offline\n");
        return;
    }
    int64_t t0 = esp_timer_get_time();
    for (;;) {
        ml307c_speedtest_get(&r);
        if (r.valid && r.seq != before.seq && !r.running) break;
        if (esp_timer_get_time() - t0 > 60000000LL) {
            printf("4G TEST fail: timeout\n");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    printf("4G TEST ok=%d health=%d/%dms nav=%d/%dB/%dms ttfb=%dms total=%dms dl=%d.%dKB/s csq=%d seq=%lu msg='%s'\n",
           r.ok ? 1 : 0, r.health_status, r.health_ms, r.nav_status, r.nav_bytes,
           r.nav_total_ms, r.nav_ttfb_ms, r.nav_total_ms, r.nav_kbps10 / 10,
           r.nav_kbps10 % 10, r.csq, (unsigned long)r.seq, r.msg);
}

static void cmd_4g_navstatus(void) {
    printf("4G NAV status=%d http=%d frames=%d bytes=%d age=%dms online=%d force4g=%d\n",
           nav_status(), nav_http_code(), nav_frames(), nav_last_bytes(),
           nav_age_ms(), ml307c_online() ? 1 : 0, nav_force_4g() ? 1 : 0);
}

static void cmd_enc(const char *arg) {
    if (arg && *arg) {
        int mode;
        if (!strcmp(arg, "auto")) mode = 0;
        else if (!strcmp(arg, "2")) mode = 2;
        else if (!strcmp(arg, "4")) mode = 4;
        else {
            printf("usage: enc [auto|2|4]\n");
            return;
        }
        input_set_encoder_mode(mode);
        app_save_settings();
    }
    input_enc_info_t ei;
    input_get_encoder_info(&ei);
    printf("ENC edges=%d auto=%d mode=%s acc=%d burst_net=%d burst_edges=%d count=%d pending=%d\n",
           ei.edges, ei.auto_mode ? 1 : 0,
           ei.auto_mode ? "auto" : (ei.edges == 2 ? "manual2" : "manual4"),
           ei.acc, ei.burst_net, ei.burst_edges, ei.count, ei.pending);
}

static int et_edge(enc_dec_t *d, int *state, int dir, int64_t *t_us, bool locked,
                   bool *sw) {
    static const int cw_next[4]  = { 2, 0, 3, 1 };
    static const int ccw_next[4] = { 1, 3, 0, 2 };
    *state = dir > 0 ? cw_next[*state] : ccw_next[*state];
    *t_us += 5000;   /* 5 ms per quadrature edge */
    enc_result_t r;
    enc_process(d, *state, *t_us, locked, &r);
    if (r.legacy_switch && sw) *sw = true;
    int sum = 0;
    for (int i = 0; i < r.nsteps; i++) sum += r.steps[i];
    return sum;
}

static int et_detent(enc_dec_t *d, int *state, int dir, int64_t *t_us, int nedges,
                     bool locked, bool *sw) {
    int total = 0;
    for (int i = 0; i < nedges; i++)
        total += et_edge(d, state, dir, t_us, locked, sw);
    return total;
}

static void cmd_enctest(void) {
    int fails = 0;
    const int cases = 9;

    /* 1. New board 20-pos encoder (4 edges/detent, auto): 3 CW detents. */
    {
        enc_dec_t d; enc_dec_init(&d, 4, true, 0);
        int state = 0, det_ok = 1, total = 0; int64_t t = 0; bool sw = false;
        for (int k = 0; k < 3; k++) {
            int s = et_detent(&d, &state, +1, &t, 4, false, &sw);
            if (s != 1) det_ok = 0;
            total += s;
        }
        enc_result_t r;
        enc_process(&d, state, t + 150000, false, &r);
        bool ok = det_ok && total == 3 && !sw && !r.legacy_switch &&
                  r.nsteps == 0 && d.edges == 4 && d.acc == 0;
        printf("ENCTEST new4_cw detents=3 steps=%d per_detent_ok=%d switch=%d settle_switch=%d edges=%d ok=%d\n",
               total, det_ok, sw ? 1 : 0, r.legacy_switch ? 1 : 0, d.edges, ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 2. New board CCW 2 detents. */
    {
        enc_dec_t d; enc_dec_init(&d, 4, true, 0);
        int state = 0, det_ok = 1, total = 0; int64_t t = 0; bool sw = false;
        for (int k = 0; k < 2; k++) {
            int s = et_detent(&d, &state, -1, &t, 4, false, &sw);
            if (s != -1) det_ok = 0;
            total += s;
        }
        enc_result_t r;
        enc_process(&d, state, t + 150000, false, &r);
        bool ok = det_ok && total == -2 && !sw && !r.legacy_switch &&
                  d.edges == 4 && d.acc == 0;
        printf("ENCTEST new4_ccw detents=2 steps=%d per_detent_ok=%d switch=%d ok=%d\n",
               total, det_ok, sw ? 1 : 0, ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 3. HOME+rotate -> LEFT/RIGHT, rotate -> UP/DOWN, swallow. */
    {
        bool mod = false;
        bool ok = enc_map_step(+1, true, false, &mod) == BTN_RIGHT && mod
               && enc_map_step(-1, true, false, &mod) == BTN_LEFT && mod
               && enc_map_step(+1, false, false, &mod) == BTN_DOWN && !mod
               && enc_map_step(-1, false, false, &mod) == BTN_UP && !mod
               && enc_map_step(+1, true, true, &mod) == BTN_COUNT && !mod;
        printf("ENCTEST map home_rotate=RIGHT/LEFT rotate=DOWN/UP swallow=1 ok=%d\n", ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 4. Legacy 2-edge encoder, CW: no early switch, silence switches and
     * emits the residual step, then each further detent = 1 step. */
    {
        enc_dec_t d; enc_dec_init(&d, 4, true, 0);
        int state = 0; int64_t t = 0; bool sw = false;
        int s1 = et_detent(&d, &state, +1, &t, 2, false, &sw);
        bool no_early = (s1 == 0 && !sw && d.acc == 2 && d.burst_net == 2 && d.burst_edges == 2);
        enc_result_t r;
        enc_process(&d, state, t + 50000, false, &r);
        no_early = no_early && r.nsteps == 0 && !r.legacy_switch && d.edges == 4;
        enc_process(&d, state, t + 120000, false, &r);
        bool first = (r.legacy_switch && r.nsteps == 1 && r.steps[0] == 1 &&
                      d.edges == 2 && d.acc == 0);
        t += 120000;
        int s2 = et_detent(&d, &state, +1, &t, 2, false, &sw);
        int s3 = et_detent(&d, &state, +1, &t, 2, false, &sw);
        enc_process(&d, state, t + 120000, false, &r);
        bool ok = no_early && first && s2 == 1 && s3 == 1 &&
                  r.nsteps == 0 && !r.legacy_switch && d.edges == 2;
        printf("ENCTEST legacy2_cw no_early=%d first_switch=1 residual_step=1 next=%d,%d edges=%d ok=%d\n",
               no_early ? 1 : 0, s2, s3, d.edges, ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 5. Legacy 2-edge CCW detection + direction. */
    {
        enc_dec_t d; enc_dec_init(&d, 4, true, 0);
        int state = 0; int64_t t = 0; bool sw = false;
        int s1 = et_detent(&d, &state, -1, &t, 2, false, &sw);
        enc_result_t r;
        enc_process(&d, state, t + 120000, false, &r);
        bool ok = s1 == 0 && r.legacy_switch && r.nsteps == 1 && r.steps[0] == -1 &&
                  d.edges == 2 && d.acc == 0 &&
                  enc_map_step(r.steps[0], false, false, NULL) == BTN_UP;
        printf("ENCTEST legacy2_ccw switch=%d step=%d edges=%d ok=%d\n",
               r.legacy_switch ? 1 : 0, r.nsteps ? r.steps[0] : 0, d.edges, ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 6. Manual `enc 4`: 2-edge burst never switches / emits. */
    {
        enc_dec_t d; enc_dec_init(&d, 4, false, 0);
        int state = 0; int64_t t = 0; bool sw = false;
        int s = et_detent(&d, &state, +1, &t, 2, false, &sw);
        enc_result_t r;
        enc_process(&d, state, t + 150000, false, &r);
        bool ok = s == 0 && !sw && !r.legacy_switch && r.nsteps == 0 &&
                  d.edges == 4 && d.acc == 2;
        printf("ENCTEST manual4 no_switch=%d edges=%d acc=%d ok=%d\n",
               r.legacy_switch ? 0 : 1, d.edges, d.acc, ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 7. Manual `enc 2`: every 2 edges = 1 step immediately. */
    {
        enc_dec_t d; enc_dec_init(&d, 2, false, 0);
        int state = 0; int64_t t = 0; bool sw = false;
        int s1 = et_detent(&d, &state, +1, &t, 2, false, &sw);
        int s2 = et_detent(&d, &state, -1, &t, 2, false, &sw);
        bool ok = s1 == 1 && s2 == -1 && !sw && d.edges == 2 && d.acc == 0;
        printf("ENCTEST manual2 step=%d,%d edges=%d ok=%d\n", s1, s2, d.edges, ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 8. Boot lock discards edges and burst (no steps, no switch). */
    {
        enc_dec_t d; enc_dec_init(&d, 4, true, 0);
        int state = 0; int64_t t = 0; bool sw = false;
        int s = et_detent(&d, &state, +1, &t, 4, true, &sw);
        bool locked_ok = (s == 0 && !sw && d.acc == 0 && d.burst_net == 0 &&
                          d.burst_edges == 0 && d.edges == 4);
        int s2 = et_detent(&d, &state, +1, &t, 4, false, &sw);
        bool ok = locked_ok && s2 == 1;
        printf("ENCTEST bootlock discard=%d after_unlock_step=%d ok=%d\n",
               locked_ok ? 1 : 0, s2, ok ? 1 : 0);
        if (!ok) fails++;
    }
    /* 9. input_reset_encoder clears pending/acc but keeps detected mode. */
    {
        input_enc_info_t before, after;
        input_get_encoder_info(&before);
        input_reset_encoder();
        input_get_encoder_info(&after);
        bool ok = before.edges == after.edges && before.auto_mode == after.auto_mode &&
                  after.acc == 0 && after.pending == 0 && after.burst_edges == 0;
        printf("ENCTEST reset_keeps_mode edges=%d auto=%d ok=%d\n",
               after.edges, after.auto_mode ? 1 : 0, ok ? 1 : 0);
        if (!ok) fails++;
    }
    printf("enctest ok=%d cases=%d failures=%d\n", fails == 0 ? 1 : 0, cases, fails);
}

static void cmd_imu(void) {
    if (!mpu6050_present()) {
        printf("IMU not present (chip=%s)\n", mpu6050_chip_name());
        return;
    }
    float sax = 0, say = 0, saz = 0, sgx = 0, sgy = 0, sgz = 0, tp = 0;
    int n = 0;
    for (int i = 0; i < 8; i++) {
        float ax, ay, az, gx, gy, gz, t;
        if (mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &t)) {
            sax += ax; say += ay; saz += az;
            sgx += gx; sgy += gy; sgz += gz; tp = t; n++;
        }
    }
    int16_t rax = 0, ray = 0, raz = 0, rgx = 0, rgy = 0, rgz = 0, rt = 0;
    mpu6050_read_raw_counts(&rax, &ray, &raz, &rgx, &rgy, &rgz, &rt);
    uint8_t acfg = 0, gcfg = 0;
    bool aok = mpu6050_get_accel_config(&acfg);
    bool gok = mpu6050_get_gyro_config(&gcfg);
    if (!n) { printf("IMU read failed\n"); return; }
    float ax = sax / n, ay = say / n, az = saz / n;
    float gx = sgx / n, gy = sgy / n, gz = sgz / n;
    float amag = sqrtf(ax * ax + ay * ay + az * az);
    float gmag = sqrtf(gx * gx + gy * gy + gz * gz);
    static const int arange[] = {2, 4, 8, 16};
    static const int grange[] = {250, 500, 1000, 2000};
    int afs = (acfg >> 3) & 3, gfs = (gcfg >> 3) & 3;
    float ref_mag = sqrtf(g.i_ox * g.i_ox + g.i_oy * g.i_oy + g.i_oz * g.i_oz);
    printf("IMU present=1 chip=%s ok=%d frame_ok=%d phase=%d stable=%d progress=%.0f/%.0f ns=%d\n",
           mpu6050_chip_name(), g.imu_ok, g.i_frame_ok, g.imu_phase, g.imu_stable,
           (double)g.imu_progress, (double)IMU_CALIB_MS, g.imu_ns);
    printf("    raw a=(%d,%d,%d) g=(%d,%d,%d) temp=%.2fC\n",
           rax, ray, raz, rgx, rgy, rgz, (double)tp);
    printf("    avg%d accel=(%.3f,%.3f,%.3f)g |a|=%.3f gyro=(%.1f,%.1f,%.1f)dps |g|=%.2f\n",
           n, (double)ax, (double)ay, (double)az, (double)amag,
           (double)gx, (double)gy, (double)gz, (double)gmag);
    printf("    cfg accel=0x%02X (%s +/-%dg) gyro=0x%02X (%s +/-%ddps)\n",
           acfg, aok ? "ok" : "ERR", arange[afs],
           gcfg, gok ? "ok" : "ERR", grange[gfs]);
    printf("    boot_ref=(%.3f,%.3f,%.3f) ref_mag=%.3f i_ax=%.3f i_gmax=%.3f\n",
           (double)g.i_ox, (double)g.i_oy, (double)g.i_oz, (double)ref_mag,
           (double)g.i_ax, (double)g.i_gmax);
}

static void print_audio_idle(void) {
    buzzer_idle_info_t ii;
    buzzer_get_idle_info(&ii);
    const char *m = ii.mode == BUZZER_IDLE_QUIET ? "quiet" :
                    ii.mode == BUZZER_IDLE_MID ? "mid" : "fast";
    const char *om = buzzer_output_mode() == BUZZER_OUT_SPEAKER ? "SPEAKER" : "HEADPHONE";
    printf("AUDIO idle mode=%s out=%s carrier=%dHz res=%dbit duty=%u(raw=%u) sigout=%d gptimer=%s stage=%d busy=%d gpio=%d task_prio=%d task_state=%d\n",
           m, om, ii.carrier_hz, ii.res_bits, (unsigned)ii.duty, (unsigned)ii.duty_raw,
           ii.sig_out_en ? 1 : 0, ii.timer_running ? "run" : "stop", ii.stage,
           ii.busy ? 1 : 0, ii.gpio_level, ii.task_prio, ii.task_state);
}


static void cmd_music_status(void) {
    char buf[192];
    music_status_text(buf, sizeof buf);
    printf("MUSIC %s\n", buf);
    const music_hdr_t *h = music_header();
    if (h) {
        printf("MUSIC hdr: magic=%08X ver=%u fmt=%u(IMA16K) rate=%lu ch=%u samples=%lu dur=%lums bytes=%lu data_crc=%08lX hdr_crc=%08lX\n",
               (unsigned)h->magic, (unsigned)h->version, (unsigned)h->format,
               (unsigned long)h->sample_rate, (unsigned)h->channels,
               (unsigned long)h->sample_count, (unsigned long)h->duration_ms,
               (unsigned long)h->data_bytes, (unsigned long)h->data_crc32,
               (unsigned long)h->header_crc32);
    }
}

static void cmd_music_upload(uint32_t size, uint32_t expected_crc) {
    if (music_is_playing()) { printf("MUSIC UPLOAD FAILED: playing\n"); return; }
    int ph = audio_mic_test_phase();
    if (audio_is_recording() || ph == AUDIO_TEST_REC || ph == AUDIO_TEST_PLAY) {
        printf("MUSIC UPLOAD FAILED: mic busy\n");
        return;
    }
    const uint32_t card = storage_layout_ext_size();
    const uint32_t moto = storage_layout_moto_bytes();
    if (size < MUSIC_HDR_BYTES + 2 || size > EXT_MUSIC_MAX ||
        EXT_MUSIC_OFFSET + size > moto || EXT_MUSIC_BASE + size > card) {
        printf("MUSIC UPLOAD FAILED: bad size %u (max=%u moto=%u card=%u)\n",
               (unsigned)size, (unsigned)EXT_MUSIC_MAX,
               (unsigned)moto, (unsigned)card);
        return;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *wbuf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *hdr = (uint8_t *)heap_caps_malloc(MUSIC_HDR_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf || !wbuf || !hdr) {
        printf("MUSIC UPLOAD FAILED: oom\n");
        if (buf) free(buf);
        if (wbuf) free(wbuf);
        if (hdr) free(hdr);
        return;
    }
    /* Invalidate the old header first so an interrupted upload reports no song
     * instead of old header + new payload. */
    memset(hdr, 0xFF, MUSIC_HDR_BYTES);
    bool ok = ext_flash_write(EXT_MUSIC_BASE, hdr, MUSIC_HDR_BYTES) && ext_flash_flush();
    if (!ok) {
        printf("MUSIC UPLOAD FAILED: header invalidate write\n");
        free(buf); free(wbuf); free(hdr);
        music_reload();
        return;
    }
    printf("MUSIC UPLOAD READY size=%u crc=%08x base=0x%08X data=0x%08X\n",
           (unsigned)size, (unsigned)expected_crc,
           (unsigned)EXT_MUSIC_BASE, (unsigned)(EXT_MUSIC_BASE + MUSIC_DATA_OFFSET));
    fflush(stdout);
    uint32_t recvd = 0, crc = 0, data_written = 0, wlen = 0;
    uint32_t next_ack = 1024;
    bool hdr_acked = false;
    int last_pct = -1;
    while (recvd < size && ok) {
        uint32_t want = size - recvd;
        if (want > 4096) want = 4096;
        int r = usb_serial_jtag_read_bytes(buf, want, pdMS_TO_TICKS(10000));
        if (r <= 0) {
            printf("MUSIC UPLOAD FAILED: timeout at %u/%u\n", (unsigned)recvd, (unsigned)size);
            ok = false;
            break;
        }
        crc = esp_rom_crc32_le(crc, buf, (uint32_t)r);
        uint8_t *p = buf;
        uint32_t left = (uint32_t)r;
        if (recvd < MUSIC_HDR_BYTES) {
            uint32_t need = MUSIC_HDR_BYTES - recvd;
            uint32_t take = left < need ? left : need;
            memcpy(hdr + recvd, p, take);
            recvd += take;
            p += take;
            left -= take;
        }
        while (left > 0 && ok) {
            uint32_t room = 4096u - wlen;
            uint32_t take = left < room ? left : room;
            memcpy(wbuf + wlen, p, take);
            wlen += take;
            p += take;
            left -= take;
            recvd += take;
            if (wlen == 4096u) {
                if (!ext_flash_write(EXT_MUSIC_BASE + MUSIC_DATA_OFFSET + data_written,
                                     wbuf, 4096)) {
                    printf("MUSIC UPLOAD FAILED: flash write at %u\n",
                           (unsigned)data_written);
                    ok = false;
                    break;
                }
                data_written += 4096u;
                wlen = 0;
            }
        }
        if (!hdr_acked && recvd >= MUSIC_HDR_BYTES) {
            hdr_acked = true;
            printf("MUSIC HDR_OK\n");
            fflush(stdout);
        }
        uint32_t pay = recvd > MUSIC_HDR_BYTES ? recvd - MUSIC_HDR_BYTES : 0;
        if (pay >= next_ack) {
            printf("MUSIC ACK %u\n", (unsigned)next_ack);
            fflush(stdout);
            next_ack += 1024u;
        }
        int pct = (int)(((uint64_t)recvd * 100u) / size);
        if (pct / 10 != last_pct) {
            last_pct = pct / 10;
            printf("MUSIC UPLOAD %d%% (%u/%u)\n", pct, (unsigned)recvd, (unsigned)size);
            fflush(stdout);
        }
    }
    if (ok && wlen > 0) {
        if (!ext_flash_write(EXT_MUSIC_BASE + MUSIC_DATA_OFFSET + data_written,
                             wbuf, (int)wlen)) {
            printf("MUSIC UPLOAD FAILED: flash tail write at %u\n",
                   (unsigned)data_written);
            ok = false;
        } else {
            data_written += wlen;
            wlen = 0;
        }
    }
    if (ok && (recvd != size || data_written + MUSIC_HDR_BYTES != size)) {
        printf("MUSIC UPLOAD FAILED: size mismatch recvd=%u written=%u\n",
               (unsigned)recvd, (unsigned)(data_written + MUSIC_HDR_BYTES));
        ok = false;
    }
    if (!ok) {
        music_reload();
        free(buf); free(wbuf); free(hdr);
        return;
    }
    if (!ext_flash_flush()) {
        printf("MUSIC UPLOAD FAILED: flush\n");
        music_reload(); free(buf); free(wbuf); free(hdr); return;
    }
    if (crc != expected_crc) {
        printf("MUSIC UPLOAD FAILED: blob crc mismatch got=%08x want=%08x\n",
               (unsigned)crc, (unsigned)expected_crc);
        music_reload(); free(buf); free(wbuf); free(hdr); return;
    }
    music_hdr_t h;
    memset(&h, 0, sizeof h);
    memcpy(&h, hdr, sizeof h);
    uint32_t hc = music_crc32_update(0, hdr, offsetof(music_hdr_t, header_crc32));
    bool hdr_ok = (h.magic == MUSIC_MAGIC && h.version == MUSIC_HDR_VER &&
                   h.format == MUSIC_FMT_IMA16K && h.sample_rate == MUSIC_SAMPLE_RATE &&
                   h.channels == 1 && h.data_bytes > 0 && h.sample_count > 0 &&
                   h.duration_ms > 0 && hc == h.header_crc32 &&
                   h.data_bytes == (h.sample_count + 1u) / 2u &&
                   h.data_bytes + MUSIC_HDR_BYTES == size);
    if (!hdr_ok) {
        printf("MUSIC UPLOAD FAILED: bad header (magic=%08x ver=%u fmt=%u rate=%u ch=%u bytes=%u samples=%u hc=%08x want=%08x size=%u)\n",
               (unsigned)h.magic, (unsigned)h.version, (unsigned)h.format,
               (unsigned)h.sample_rate, (unsigned)h.channels,
               (unsigned)h.data_bytes, (unsigned)h.sample_count,
               (unsigned)hc, (unsigned)h.header_crc32, (unsigned)size);
        music_reload(); free(buf); free(wbuf); free(hdr); return;
    }
    if (!ext_flash_write(EXT_MUSIC_BASE, hdr, MUSIC_HDR_BYTES) || !ext_flash_flush()) {
        printf("MUSIC UPLOAD FAILED: header write\n");
        music_reload(); free(buf); free(wbuf); free(hdr); return;
    }
    /* Read back the header bytes and the whole payload CRC. */
    uint8_t *chk = buf;
    bool rd_ok = ext_flash_read(EXT_MUSIC_BASE, chk, MUSIC_HDR_BYTES) &&
                 memcmp(chk, hdr, MUSIC_HDR_BYTES) == 0;
    bool rel = music_reload();
    uint32_t pcrc = 0, pbytes = 0;
    bool vok = rel && music_verify_payload(&pcrc, &pbytes);
    printf("MUSIC UPLOAD %s size=%u blob_crc=%08x hdr_crc=%08x data_crc=%08x payload_bytes=%u readback_crc=%08x hdr_match=%d reload=%d payload_ok=%d err=%s\n",
           (rd_ok && vok) ? "OK" : "VERIFY_FAILED",
           (unsigned)size, (unsigned)crc, (unsigned)h.header_crc32,
           (unsigned)h.data_crc32, (unsigned)pbytes, (unsigned)pcrc,
           rd_ok ? 1 : 0, rel ? 1 : 0, vok ? 1 : 0,
           music_error()[0] ? music_error() : "-");
    fflush(stdout);
    free(buf); free(wbuf); free(hdr);
}

static void dispatch(char *cmd) {
    if (!strcmp(cmd, "help")) { cmd_help(); return; }
    if (!strcmp(cmd, "enc")) {
        char *a = strtok(NULL, " \t");
        cmd_enc(a);
        return;
    }
    if (!strcmp(cmd, "enctest")) { cmd_enctest(); return; }
    if (!strcmp(cmd, "deltatest")) {
        int ok = 1, led_cases = 0, hyst_cases = 0;
        static const struct {
            float d;
            bool best;
            int n;
            int val;
            int start;
        } tc[] = {
            { 0.00f, true,  0, 0, -1 },
            { 0.04f, true,  0, 0, -1 },
            { 0.05f, true,  1, 1, 6 },
            { 0.10f, true,  2, 1, 6 },
            { 0.11f, true,  2, 1, 6 },
            { 0.30f, true,  6, 1, 6 },
            { 0.35f, true,  7, 1, 6 },
            { -0.05f, true, 1, 2, 7 },
            { -0.60f, true, 7, 2, 7 },
            { 0.50f, false, 0, 0, -1 },
        };
        for (unsigned k = 0; k < sizeof(tc) / sizeof(tc[0]); k++) {
            int leds[LED_COUNT];
            int n = engine_diff_leds(tc[k].d, tc[k].best, leds);
            int lit = 0, yellow = 0, bad = 0;
            for (int i = 0; i < LED_COUNT; i++) {
                if (leds[i] == 3) yellow++;
                if (leds[i] == 1 || leds[i] == 2) {
                    lit++;
                    if (leds[i] != tc[k].val) bad++;
                    int pos = (tc[k].val == 1) ? (tc[k].start - (lit - 1))
                                               : (tc[k].start + (lit - 1));
                    if (tc[k].n > 0 && i != pos && leds[i] != 0) {
                        /* pos computed below after knowing order; simpler check
                         * positions by index loop below */
                    }
                } else if (leds[i] != 0) bad++;
            }
            /* verify exact contiguous positions and empty unused LEDs */
            for (int i = 0; i < LED_COUNT; i++) {
                int want = 0;
                if (tc[k].n > 0) {
                    for (int j = 0; j < tc[k].n; j++) {
                        int p = (tc[k].val == 1) ? (tc[k].start - j)
                                                 : (tc[k].start + j);
                        if (i == p) want = tc[k].val;
                    }
                }
                if (leds[i] != want) bad++;
            }
            bool case_ok = (n == tc[k].n && lit == tc[k].n && yellow == 0 && bad == 0);
            if (!case_ok) {
                ok = 0;
                printf("DELTATEST fail led d=%.2f best=%d got_n=%d lit=%d yellow=%d bad=%d\n",
                       (double)tc[k].d, tc[k].best ? 1 : 0, n, lit, yellow, bad);
            }
            led_cases++;
        }

        /* Screen colour boundaries: |shown| <= 0.10 neutral (white surface),
         * 0.11 red, -0.11 green. */
        int color_cases = 0;
        static const struct { float v; int want; } cb[] = {
            {  0.10f, DELTA_COLOR_NEUTRAL },
            { -0.10f, DELTA_COLOR_NEUTRAL },
            {  0.00f, DELTA_COLOR_NEUTRAL },
            {  0.11f, DELTA_COLOR_RED },
            { -0.11f, DELTA_COLOR_GREEN },
        };
        for (unsigned k = 0; k < sizeof(cb) / sizeof(cb[0]); k++) {
            int c = delta_color_for_value(cb[k].v, true);
            if (c != cb[k].want) {
                ok = 0;
                printf("DELTATEST fail color v=%.2f got=%d want=%d\n",
                       (double)cb[k].v, c, cb[k].want);
            }
            color_cases++;
        }

        /* Hysteresis: flicker does not flip every frame; sustained candidate
         * switches only after >= 0.25 s. */
        delta_color_state_t st;
        delta_color_reset(&st);
        static const struct { float t; float v; int want; } hs[] = {
            { 0.00f,  0.00f, DELTA_COLOR_NEUTRAL },
            { 0.10f,  0.12f, DELTA_COLOR_NEUTRAL },   /* red pending */
            { 0.20f,  0.05f, DELTA_COLOR_NEUTRAL },   /* back neutral clears */
            { 0.30f, -0.12f, DELTA_COLOR_NEUTRAL },   /* green pending */
            { 0.40f,  0.00f, DELTA_COLOR_NEUTRAL },   /* cleared */
            { 1.00f,  0.12f, DELTA_COLOR_NEUTRAL },
            { 1.10f,  0.13f, DELTA_COLOR_NEUTRAL },
            { 1.24f,  0.11f, DELTA_COLOR_NEUTRAL },
            { 1.26f,  0.12f, DELTA_COLOR_RED },
            { 1.30f, -0.12f, DELTA_COLOR_RED },       /* green pending */
            { 1.54f, -0.12f, DELTA_COLOR_RED },
            { 1.56f, -0.12f, DELTA_COLOR_GREEN },
            { 1.60f,  0.12f, DELTA_COLOR_GREEN },     /* red pending */
            { 1.84f,  0.12f, DELTA_COLOR_GREEN },
            { 1.86f,  0.12f, DELTA_COLOR_RED },
        };
        for (unsigned k = 0; k < sizeof(hs) / sizeof(hs[0]); k++) {
            int c = delta_color_update(&st, hs[k].v, true, hs[k].t,
                                       DELTA_COLOR_HOLD_S);
            if (c != hs[k].want) {
                ok = 0;
                printf("DELTATEST fail hyst t=%.2f v=%.2f got=%d want=%d\n",
                       (double)hs[k].t, (double)hs[k].v, c, hs[k].want);
            }
            hyst_cases++;
        }
        /* 20 fps rapid jitter around the threshold: neutral must not flicker. */
        delta_color_reset(&st);
        int switches = 0, last = DELTA_COLOR_NEUTRAL;
        for (int f = 0; f < 40; f++) {
            float v = (f % 3 == 0) ? 0.05f : (f % 3 == 1 ? 0.12f : -0.12f);
            int c = delta_color_update(&st, v, true, (float)f * 0.05f,
                                       DELTA_COLOR_HOLD_S);
            if (c != last) { switches++; last = c; }
        }
        if (switches != 0) {
            ok = 0;
            printf("DELTATEST fail flicker switches=%d (want 0)\n", switches);
        }
        /* Reset (new lap / enter race) applies immediately. */
        delta_color_reset(&st);
        int cr = delta_color_update(&st, 0.11f, true, 5.0f, DELTA_COLOR_HOLD_S);
        if (cr != DELTA_COLOR_RED) { ok = 0; printf("DELTATEST fail reset got=%d\n", cr); }
        hyst_cases++;
        printf("DELTATEST ok=%d led_cases=%d color_cases=%d hyst_cases=%d flicker_switches=%d "
               "deadband=%.2fs hold=%.2fs seg=%.2fs max=%d no_yellow=1\n",
               ok ? 1 : 0, led_cases, color_cases, hyst_cases, switches,
               (double)DELTA_DEADBAND_S, (double)DELTA_COLOR_HOLD_S,
               (double)LED_SEG_PER_LED, MAX_LED);
        return;
    }
    if (!strcmp(cmd, "leddiff")) {
        char *a = strtok(NULL, " \t");
        float delta = g.engine.deltaSeg;
        bool best = g.engine.hasBestLap;
        if (a) {
            delta = (float)atof(a);
            best = true;
        }
        int leds[LED_COUNT];
        int n = engine_diff_leds(delta, best, leds);
        int red = 0, green = 0, yellow = 0, off = 0;
        char on_idx[48];
        int p = 0;
        on_idx[0] = 0;
        for (int i = 0; i < LED_COUNT; i++) {
            if (leds[i] == 1) red++;
            else if (leds[i] == 2) green++;
            else if (leds[i] == 3) yellow++;
            else off++;
            if (leds[i] == 1 || leds[i] == 2) {
                p += snprintf(on_idx + p, sizeof(on_idx) - (size_t)p, "%s%d:%c",
                              p ? " " : "", i, leds[i] == 1 ? 'R' : 'G');
            }
        }
        /* g.leds is the last race-frame copy actually driven to WS2812. */
        int gred = 0, ggreen = 0, gyellow = 0;
        for (int i = 0; i < LED_COUNT; i++) {
            if (g.leds[i] == 1) gred++;
            else if (g.leds[i] == 2) ggreen++;
            else if (g.leds[i] == 3) gyellow++;
        }
        char bar[LED_COUNT + 1];
        for (int i = 0; i < LED_COUNT; i++) {
            bar[i] = leds[i] == 1 ? 'R' : (leds[i] == 2 ? 'G' : (leds[i] == 3 ? 'Y' : '0'));
        }
        bar[LED_COUNT] = 0;
        printf("LEDDIFF delta=%.3f best=%d lit=%d red=%d green=%d yellow=%d off=%d on='%s' "
               "bar=%s seg=%.2fs max=%d g_leds=(R%d G%d Y%d)\n",
               (double)delta, best ? 1 : 0, n, red, green, yellow, off, on_idx,
               bar, (double)LED_SEG_PER_LED, MAX_LED, gred, ggreen, gyellow);
        return;
    }
    if (!strcmp(cmd, "hinttest")) {
        screens_dbg_hinttest();
        return;
    }
    if (!strcmp(cmd, "histmatch")) {
        screens_dbg_histmatch();
        return;
    }
    if (!strcmp(cmd, "trackupload")) {
        char *a = strtok(NULL, " \t");
        if (a && !strcmp(a, "status")) {
            printf("TRACKUPLOAD busy=%d\n", cloud_sync_track_upload_busy() ? 1 : 0);
            return;
        }
        int slot = a ? atoi(a) : -1;
        char out[256];
        int rc = cloud_sync_dbg_trackupload(slot, out, sizeof out);
        printf("TRACKUPLOAD rc=%d %s\n", rc, out);
        return;
    }
    if (!strcmp(cmd, "trackrename")) {
        static struct { int slot; rb_uuid_t id; char orig[48]; } s_rn[8];
        static int s_rn_n;
        char *a = strtok(NULL, " \t");
        if (!a) {
            printf("usage: trackrename <slot> <new name> | trackrename restore\n");
            return;
        }
        if (!strcmp(a, "restore")) {
            int restored = 0;
            for (int i = 0; i < s_rn_n; i++) {
                track_t *t = dbg_find_track_slot(s_rn[i].slot);
                if (!t && !rb_uuid_is_zero(&s_rn[i].id))
                    t = dbg_find_track_id(&s_rn[i].id);
                if (!t) continue;
                snprintf(t->name, sizeof(t->name), "%s", s_rn[i].orig);
                if (g.engine.track &&
                    (g.engine.track == t ||
                     (!rb_uuid_is_zero(&s_rn[i].id) &&
                      rb_uuid_equal(&g.engine.track->id, &s_rn[i].id))))
                    snprintf(g.engine.track->name, sizeof(g.engine.track->name),
                             "%s", s_rn[i].orig);
                printf("TRACKRENAME restore slot=%d '%s'\n", s_rn[i].slot, s_rn[i].orig);
                restored++;
            }
            s_rn_n = 0;
            printf("TRACKRENAME restored=%d (RAM only)\n", restored);
            return;
        }
        int slot = atoi(a);
        const char *nm = raw_after_words(s_raw_line, 2);
        if (!nm || !*nm) {
            printf("usage: trackrename <slot> <new name> | trackrename restore\n");
            return;
        }
        track_t *t = dbg_find_track_slot(slot);
        if (!t) { printf("TRACKRENAME slot=%d not found\n", slot); return; }
        int idx = -1;
        for (int i = 0; i < s_rn_n; i++) if (s_rn[i].slot == slot) { idx = i; break; }
        if (idx < 0 && s_rn_n < (int)(sizeof(s_rn) / sizeof(s_rn[0]))) {
            idx = s_rn_n++;
            s_rn[idx].slot = slot;
            s_rn[idx].id = t->id;
            snprintf(s_rn[idx].orig, sizeof(s_rn[idx].orig), "%s", t->name);
        }
        char old[48];
        snprintf(old, sizeof old, "%s", t->name);
        snprintf(t->name, sizeof(t->name), "%s", nm);
        if (g.engine.track && (g.engine.track == t ||
            (!rb_uuid_is_zero(&t->id) && rb_uuid_equal(&g.engine.track->id, &t->id))))
            snprintf(g.engine.track->name, sizeof(g.engine.track->name), "%s", nm);
        printf("TRACKRENAME slot=%d '%s' -> '%s' (RAM only)\n", slot, old, t->name);
        return;
    }
    if (!strcmp(cmd, "trackfield")) {
        char b[192];
        screens_dbg_track_start_fields(b, sizeof b);
        printf("TRACKFIELD cur=%d %s\n", (int)g.cur, b);
        return;
    }
    if (!strcmp(cmd, "trackrefresh")) {
        track_t *t = g.engine.track;
        if (!t) { printf("TRACKREFRESH no engine track\n"); return; }
        if (g.cur != SC_TRACK_START) {
            printf("TRACKREFRESH need SC_TRACK_START (cur=%d)\n", (int)g.cur);
            return;
        }
        if (screens_track_edit_locked()) {
            printf("TRACKREFRESH locked (exit field edit first)\n");
            return;
        }
        track_t *saved = (track_t *)heap_caps_malloc(sizeof(track_t),
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!saved) { printf("TRACKREFRESH oom\n"); return; }
        memcpy(saved, t, sizeof(track_t));
        t->start_width = 22.5f;
        t->start_offset = 3.5f;
        t->reverse = saved->reverse ? 0 : 1;
        if (t->geo && t->nscale > 1e-9f) {
            pt_t q = track_point_at(t, 0.25f);
            geo_ref_t r = { t->glat0, t->glon0 };
            double lat, lon;
            geo_from_meters(&r, (q.x - t->nox) / t->nscale,
                            (q.y - t->noy) / t->nscale, &lat, &lon);
            t->line_lat = lat;
            t->line_lon = lon;
        }
        screens_tracks_changed();   /* same path as a cloud track apply */
        char b[192];
        screens_dbg_track_start_fields(b, sizeof b);
        printf("TRACKREFRESH applied %s\n", b);
        memcpy(t, saved, sizeof(track_t));
        free(saved);
        screens_tracks_changed();
        screens_dbg_track_start_fields(b, sizeof b);
        printf("TRACKREFRESH restored %s\n", b);
        return;
    }
    if (!strcmp(cmd, "laptest")) {
        int ok = 1, color_cases = 0, phase_cases = 0, led_cases = 0;
        static const struct {
            bool best, has_prev;
            float prev, lap;
            uint8_t want;
        } cc[] = {
            { true,  false, 0.0f,  42.0f, 2 },  /* first lap best -> purple */
            { true,  true,  45.0f, 42.0f, 2 },  /* new session best faster -> purple */
            { true,  true,  40.0f, 42.0f, 2 },  /* session best priority -> purple */
            { false, true,  45.0f, 44.0f, 0 },  /* faster than prev -> green */
            { false, true,  45.0f, 45.0f, 1 },  /* equal to prev -> yellow */
            { false, true,  45.0f, 46.0f, 1 },  /* slower than prev -> yellow */
            { false, false, 0.0f,  42.0f, 1 },  /* first lap non-best -> yellow */
            { false, false, 0.0f,  0.0f,  1 },  /* missing time -> yellow */
        };
        for (unsigned k = 0; k < sizeof(cc) / sizeof(cc[0]); k++) {
            uint8_t got = lap_flash_color_pick(cc[k].best, cc[k].has_prev,
                                               cc[k].prev, cc[k].lap);
            if (got != cc[k].want) {
                ok = 0;
                printf("LAPTEST fail color best=%d prev_ok=%d prev=%.2f lap=%.2f got=%u want=%u\n",
                       cc[k].best ? 1 : 0, cc[k].has_prev ? 1 : 0,
                       (double)cc[k].prev, (double)cc[k].lap,
                       (unsigned)got, (unsigned)cc[k].want);
            }
            color_cases++;
        }
        static const struct { float rec; int want; } pc[] = {
            { 2.00f, 0 }, { 1.90f, 0 }, { 1.75f, 1 }, { 1.60f, 1 },
            { 1.50f, 0 }, { 1.25f, 1 }, { 1.00f, 0 }, { 0.00f, 0 },
        };
        for (unsigned k = 0; k < sizeof(pc) / sizeof(pc[0]); k++) {
            int got = lap_flash_phase(pc[k].rec);
            if (got != pc[k].want) {
                ok = 0;
                printf("LAPTEST fail phase rec=%.2f got=%d want=%d\n",
                       (double)pc[k].rec, got, pc[k].want);
            }
            phase_cases++;
        }
        int p100 = lap_flash_phase(2.0f - 0.100f);
        int p400 = lap_flash_phase(2.0f - 0.400f);
        if (p100 == p400) { ok = 0; printf("LAPTEST fail invert p100=%d p400=%d\n", p100, p400); }
        phase_cases++;
        int tile = lap_flash_tile_size();
        if (tile < 20 || tile > 30 || UI_W % tile != 0 || UI_H % tile != 0) {
            ok = 0;
            printf("LAPTEST fail tile=%d UI=%dx%d\n", tile, UI_W, UI_H);
        }
        phase_cases++;
        static const struct { uint8_t c, r, g, b; } lc[] = {
            { 0, 0, 255, 0 }, { 1, 255, 255, 0 }, { 2, 255, 0, 255 },
        };
        for (unsigned k = 0; k < sizeof(lc) / sizeof(lc[0]); k++) {
            uint8_t r = 0, g = 0, b = 0;
            lap_flash_led_rgb(lc[k].c, &r, &g, &b);
            if (r != lc[k].r || g != lc[k].g || b != lc[k].b) {
                ok = 0;
                printf("LAPTEST fail led c=%u got=(%u,%u,%u)\n",
                       (unsigned)lc[k].c, (unsigned)r, (unsigned)g, (unsigned)b);
            }
            led_cases++;
        }
        static const struct { float rec; bool on; } rh[] = {
            { 1.90f, true }, { 1.70f, false }, { 1.50f, true },
            { 1.30f, false }, { 0.30f, true }, { 0.00f, false },
        };
        for (unsigned k = 0; k < sizeof(rh) / sizeof(rh[0]); k++) {
            bool got = lap_flash_led_on(rh[k].rec);
            if (got != rh[k].on) {
                ok = 0;
                printf("LAPTEST fail rhythm rec=%.2f got=%d want=%d\n",
                       (double)rh[k].rec, got ? 1 : 0, rh[k].on ? 1 : 0);
            }
            led_cases++;
        }
        printf("LAPTEST ok=%d color_cases=%d phase_cases=%d led_cases=%d tile=%d inv=%.2fs\n",
               ok ? 1 : 0, color_cases, phase_cases, led_cases, tile, 0.25);
        return;
    }
    if (!strcmp(cmd, "lapflash")) {
        char *a = strtok(NULL, " \t");
        if (!a) {
            printf("usage: lapflash <0|1|2> [ms] | lapflash off\n");
            return;
        }
        if (!strcmp(a, "off")) {
            screens_dbg_lapflash(0, 0, 0);
            printf("LAPFLASH off\n");
            return;
        }
        int color = atoi(a);
        if (color < 0) color = 0;
        if (color > 2) color = 2;
        char *m = strtok(NULL, " \t");
        int ms = m ? atoi(m) : 100;
        if (ms < 0) ms = 0;
        if (ms > 1999) ms = 1999;
        screens_dbg_lapflash(color, ms, 1);
        uint8_t r = 0, g = 0, b = 0;
        lap_flash_led_rgb((uint8_t)color, &r, &g, &b);
        float rec = 2.0f - (float)ms / 1000.0f;
        printf("LAPFLASH color=%d ms=%d phase=%d tile=%d led=(%u,%u,%u) on=%d\n",
               color, ms, lap_flash_phase(rec), lap_flash_tile_size(),
               (unsigned)r, (unsigned)g, (unsigned)b,
               lap_flash_led_on(rec) ? 1 : 0);
        return;
    }
    if (!strcmp(cmd, "tracksat")) {
        char *a = strtok(NULL, " \t");
        if (!a || !strcmp(a, "status")) {
            char b[360];
            track_sat_status(b, sizeof b);
            printf("TRACKSAT %s\n", b);
        } else if (!strcmp(a, "test")) {
            char b[256];
            bool ok = track_sat_selftest(b, sizeof b);
            printf("TRACKSAT TEST ok=%d %s\n", ok ? 1 : 0, b);
        } else {
            int slot = atoi(a);
            bool ok = track_sat_request_slot(slot);
            printf("TRACKSAT trigger slot=%d accepted=%d\n", slot, ok ? 1 : 0);
        }
        return;
    }
    if (!strcmp(cmd, "racestat")) {
        gps_state_t *gp = gps_get();
        printf("RACESTAT gps_fix_seq=%u gps_fix_time_us=%llu fix_type=%d has_pos=%d queue=%d dropped=%lu "
               "race_active=%d race_slot=%d race_samples=%u engine_running=%d lap=%d real=%d\n",
               (unsigned)gp->fix_seq, (unsigned long long)gp->fix_time_us,
               gp->fix_type, gp->has_pos ? 1 : 0,
               gps_fix_queue_count(), (unsigned long)gps_fix_dropped(),
               race_store_active() ? 1 : 0, race_store_current_slot(),
               (unsigned)race_store_active_samples(),
               g.engine.running ? 1 : 0, g.engine.lap, g.engine.real ? 1 : 0);
        return;
    }
    if (!strcmp(cmd, "racetest25")) {
        if (race_store_active() || g.engine.running || g.cur == SC_RACING ||
            g.cur == SC_RACING_RECORDED || g.cur == SC_NEW_TRACK_MARK_START) {
            printf("RACETEST25 busy (race/recording active)\n");
            return;
        }
        gps_fix_queue_clear();
        uint32_t drop0 = gps_fix_dropped();
        const uint64_t base = 1000000ULL;
        const uint32_t seq0 = 90000;
        int injected = 0, drained = 0;
        int order_ok = 1, timing_ok = 1;
        int max_q = 0;
        int64_t t = 0, next_fix_ms = 0, next_render_ms = 0, block_until_ms = -1;
        uint32_t expect_seq = seq0;
        uint64_t expect_time = base;
        while (t <= 1150) {
            while (next_fix_ms <= t && injected < 25) {
                gps_fix_t f;
                memset(&f, 0, sizeof f);
                f.lat = 31.0 + (double)injected * 1e-5;
                f.lon = 121.0 + (double)injected * 1e-5;
                f.speed_kmh = 30.0f;
                f.hacc = 2.0f;
                f.hdop = 1.0f;
                f.course = 0.0f;
                f.fix_type = 2;
                f.fix_quality = 1;
                f.sats_used = 12;
                f.fix_seq = seq0 + (uint32_t)injected;
                f.fix_time_us = base + (uint64_t)injected * 40000ULL;
                f.has_pos = true;
                f.fix_time_valid = true;
                gps_dbg_fix_push(&f);
                injected++;
                next_fix_ms += 40;   /* 25 Hz */
            }
            int q = gps_fix_queue_count();
            if (q > max_q) max_q = q;
            /* 20 fps rendering: every 50 ms a 30 ms render block delays service. */
            if (block_until_ms < 0 && t >= next_render_ms) {
                block_until_ms = t + 30;
                next_render_ms = t + 50;
            }
            bool service = false;
            if (block_until_ms >= 0) {
                if (t >= block_until_ms) { block_until_ms = -1; service = true; }
            } else if ((t % 5) == 0) {
                service = true;
            }
            if (service) {
                gps_fix_t fx;
                while (gps_fix_next(&fx)) {
                    if (fx.fix_seq != expect_seq) order_ok = 0;
                    if (fx.fix_time_us != base + (uint64_t)drained * 40000ULL) timing_ok = 0;
                    expect_seq++;
                    expect_time += 40000ULL;
                    (void)expect_time;
                    drained++;
                }
            }
            t++;
        }
        gps_fix_t fx;
        while (gps_fix_next(&fx)) {
            if (fx.fix_seq != expect_seq) order_ok = 0;
            if (fx.fix_time_us != base + (uint64_t)drained * 40000ULL) timing_ok = 0;
            expect_seq++;
            drained++;
        }
        uint32_t dropped = gps_fix_dropped() - drop0;
        bool ok = (injected == 25 && drained == 25 && order_ok && timing_ok && dropped == 0);

        /* Overflow contract: 40 pushes without drain keep newest 32, drop 8. */
        gps_fix_queue_clear();
        uint32_t d1 = gps_fix_dropped();
        for (int i = 0; i < 40; i++) {
            gps_fix_t f;
            memset(&f, 0, sizeof f);
            f.fix_seq = 1000u + (uint32_t)i;
            f.fix_time_us = 5000000ULL + (uint64_t)i * 40000ULL;
            f.has_pos = true;
            f.fix_time_valid = true;
            gps_dbg_fix_push(&f);
        }
        int kept = gps_fix_queue_count();
        uint32_t odrop = gps_fix_dropped() - d1;
        gps_fix_t first;
        memset(&first, 0, sizeof first);
        bool first_ok = gps_fix_next(&first) && first.fix_seq == 1008u;
        bool ov_ok = (kept == GPS_FIX_QUEUE_LEN && odrop == 8 && first_ok);
        gps_fix_queue_clear();
        gps_dbg_fix_restore_dropped(drop0);
        if (!ov_ok) ok = false;
        printf("RACETEST25 ok=%d injected=%d drained=%d order=%d timing=%d max_q=%d dropped=%lu "
               "overflow={kept=%d dropped=%lu first_seq=%lu ok=%d}\n",
               ok ? 1 : 0, injected, drained, order_ok ? 1 : 0, timing_ok ? 1 : 0,
               max_q, (unsigned long)dropped, kept, (unsigned long)odrop,
               (unsigned long)(first.fix_seq), ov_ok ? 1 : 0);
        return;
    }
    if (!strcmp(cmd, "gps")) {
        char *sub = strtok(NULL, " \t");
        char sbuf[320];
        if (!sub || !strcmp(sub, "status")) {
            gps_dbg_status(sbuf, sizeof sbuf);
            printf("GPS %s\n", sbuf);
        } else if (!strcmp(sub, "baud")) {
            char *a = strtok(NULL, " \t");
            int rate = a ? atoi(a) : 0;
            bool ok = gps_uart_set_baud(rate);
            gps_dbg_status(sbuf, sizeof sbuf);
            printf("GPS baud set=%d ok=%d %s\n", rate, ok ? 1 : 0, sbuf);
        } else if (!strcmp(sub, "listen")) {
            char *a = strtok(NULL, " \t");
            int ms = a ? atoi(a) : 1000;
            if (ms < 50) ms = 50;
            if (ms > 3000) ms = 3000;
            gps_state_t *g = gps_get();
            uint32_t b0 = g->bytes_rx, s0 = g->sentences, c0 = g->crc_errors;
            int64_t t0 = esp_timer_get_time();
            while (esp_timer_get_time() - t0 < (int64_t)ms * 1000) {
                gps_poll();
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            gps_dbg_status(sbuf, sizeof sbuf);
            printf("GPS LISTEN ms=%d delta_bytes=%lu delta_sentences=%lu delta_crc=%lu %s\n",
                   ms, (unsigned long)(g->bytes_rx - b0),
                   (unsigned long)(g->sentences - s0),
                   (unsigned long)(g->crc_errors - c0), sbuf);
        } else if (!strcmp(sub, "scan")) {
            gps_scan_info_t res[8];
            memset(res, 0, sizeof res);
            bool ok = gps_scan_bauds(res, 8);
            for (int i = 0; i < 8 && res[i].baud; i++) {
                printf("GPS SCAN baud=%d bytes=%lu sentences=%lu crc=%lu ubx=%d ok=%d\n",
                       res[i].baud, (unsigned long)res[i].bytes_rx,
                       (unsigned long)res[i].sentences, (unsigned long)res[i].crc_errors,
                       res[i].ubx_reply ? 1 : 0, res[i].ok ? 1 : 0);
            }
            gps_dbg_status(sbuf, sizeof sbuf);
            printf("GPS SCAN result=%s %s\n", ok ? "found" : "not_found", sbuf);
        } else if (!strcmp(sub, "raw")) {
            gps_state_t *g = gps_get();
            printf("GPS RAW n=%d baud=%d\n", g->raw_n, g->baud);
            for (int i = 0; i < g->raw_n; i++)
                printf("  RAW%d '%.90s'\n", i, g->raw[i]);
            if (!g->raw_n) printf("  (no raw NMEA lines)\n");
        } else {
            printf("usage: gps [status|baud <rate>|listen <ms>|scan|raw]\n");
        }
        return;
    }
    if (!strcmp(cmd, "splashfx")) {
        char *a = strtok(NULL, " \t");
        if (!a) {
            char buf[224];
            splash_fx_status(buf, sizeof buf);
            printf("SPLASHFX %s\n", buf);
        } else if (!strcmp(a, "preview")) {
            splash_fx_preview();
            printf("SPLASHFX preview done (final frame held; `splashfx off` to resume UI)\n");
        } else if (!strcmp(a, "at")) {
            char *m = strtok(NULL, " \t");
            int ms = m ? atoi(m) : (SPLASH_FX_DURATION_MS / 2);
            splash_fx_draw_at_ms(ms);
            printf("SPLASHFX at ms=%d\n", ms < 0 ? 0 :
                   (ms > SPLASH_FX_DURATION_MS ? SPLASH_FX_DURATION_MS : ms));
        } else if (!strcmp(a, "off")) {
            splash_fx_hold(false);
            printf("SPLASHFX off\n");
        } else if (!strcmp(a, "timefallback")) {
            char buf[224];
            splash_fx_dbg_timefallback(buf, sizeof buf);
            printf("SPLASHFX timefallback %s\n", buf);
        } else if (!strcmp(a, "savetime")) {
            char buf[128];
            splash_fx_dbg_savetime(buf, sizeof buf);
            printf("SPLASHFX savetime %s\n", buf);
        } else if (!strcmp(a, "nvsclear")) {
            char buf[96];
            splash_fx_dbg_nvsclear(buf, sizeof buf);
            printf("SPLASHFX nvsclear %s\n", buf);
        } else if (!strcmp(a, "settime")) {
            char *m = strtok(NULL, " \t");
            if (!m) {
                printf("usage: splashfx settime <epoch|invalid>\n");
                return;
            }
            int64_t ep = !strcmp(m, "invalid") ? 1000000000LL : strtoll(m, NULL, 10);
            if (ep < 0) ep = 0;
            struct timeval tv;
            tv.tv_sec = (time_t)ep;
            tv.tv_usec = 0;
            int rc = settimeofday(&tv, NULL);
            printf("SPLASHFX settime epoch=%lld rc=%d (NVS unchanged; restore with timesync)\n",
                   (long long)ep, rc);
        } else {
            printf("usage: splashfx [preview|at <ms>|off|timefallback|savetime|nvsclear|settime <epoch|invalid>]\n");
        }
        return;
    }
    if (!strcmp(cmd, "4g")) {
        char *sub = strtok(NULL, " \t");
        if (!sub) {
            printf("usage: 4g status|test|nettest [nav]|navtest|nav4g <0|1>|navstatus|reset|at <cmd>\n");
            return;
        }
        if (!strcmp(sub, "status")) cmd_4g_status();
        else if (!strcmp(sub, "test")) cmd_4g_test();
        else if (!strcmp(sub, "nettest")) {
            char *a = strtok(NULL, " \t");
            cmd_4g_attest(a);
        } else if (!strcmp(sub, "navtest")) {
            cmd_4g_navtest();
        } else if (!strcmp(sub, "nav4g")) {
            char *a = strtok(NULL, " \t");
            int on = a ? atoi(a) : 0;
            nav_set_force_4g(on != 0);
            if (on) {
                app_go(SC_NAV, 1);
                g.entered = true;
                nav_set_active(true);
                nav_refresh();
            }
            printf("4g nav4g %d\n", on ? 1 : 0);
        } else if (!strcmp(sub, "navstatus")) {
            cmd_4g_navstatus();
        } else if (!strcmp(sub, "reset")) {
            ml307c_request_reconnect();
            printf("4g reset requested\n");
        } else if (!strcmp(sub, "at")) {
            const char *at = raw_after_words(s_raw_line, 2);
            char out[512];
            int rc = ml307c_debug_at(*at ? at : "AT", out, sizeof out, 3000);
            printf("4G AT '%s' rc=%d: %s\n", *at ? at : "AT", rc, out);
        } else {
            printf("unknown 4g subcmd '%s'\n", sub);
        }
        return;
    }
    if (!strcmp(cmd, "wifi")) { cmd_wifi(); return; }
    if (!strcmp(cmd, "key") || !strcmp(cmd, "hold")) {
        char *b = strtok(NULL, " \t");
        if (!b) { printf("usage: %s <btn> [ms]\n", cmd); return; }
        int id = -1;
        for (unsigned i = 0; i < sizeof(BTNS) / sizeof(BTNS[0]); i++)
            if (!strcmp(b, BTNS[i].name)) id = (int)BTNS[i].id;
        if (id < 0) { printf("unknown btn '%s'\n", b); return; }
        int ms = 60;
        if (!strcmp(cmd, "hold")) {
            char *m = strtok(NULL, " \t");
            ms = m ? atoi(m) : 1000;
            if (ms < 20) ms = 20;
            if (ms > 10000) ms = 10000;
        }
        input_press((btn_id_t)id);
        s_hold_btn = id;
        s_hold_until = esp_timer_get_time() + (int64_t)ms * 1000;
        printf("%s %s %d ms\n", cmd, b, ms);
        return;
    }
    if (!strcmp(cmd, "goto")) {
        char *n = strtok(NULL, " \t");
        if (!n) { printf("usage: goto <screen>\n"); return; }
        for (unsigned i = 0; i < sizeof(TOUR) / sizeof(TOUR[0]); i++) {
            if (!strcmp(n, TOUR[i].name)) {
                app_go(TOUR[i].id, 1);
                printf("goto %s (%d)\n", n, (int)TOUR[i].id);
                return;
            }
        }
        for (unsigned i = 0; i < sizeof(SCREENS) / sizeof(SCREENS[0]); i++) {
            if (!strcmp(n, SCREENS[i].name)) {
                app_go(SCREENS[i].id, 1);
                printf("goto %s (%d)\n", n, (int)SCREENS[i].id);
                return;
            }
        }
        printf("unknown screen '%s'\n", n);
        return;
    }
    if (!strcmp(cmd, "row")) { cmd_row(); return; }
    if (!strcmp(cmd, "reboot")) {
        printf("rebooting...\n");
        vTaskDelay(pdMS_TO_TICKS(120));
        esp_restart();
        return;
    }
    if (!strcmp(cmd, "store")) { cmd_store(); return; }
    if (!strcmp(cmd, "heap")) { cmd_heap(); return; }
    if (!strcmp(cmd, "shot")) {
        char *a = strtok(NULL, " \t");
        cmd_shot(a);
        return;
    }
    if (!strcmp(cmd, "tour")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        cmd_tour(a ? atoi(a) : 150, b && atoi(b));
        return;
    }
    if (!strcmp(cmd, "bench")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        if (!a) { printf("usage: bench <screen> [ms]\n"); return; }
        cmd_bench(a, b ? atoi(b) : 1500);
        return;
    }
    if (!strcmp(cmd, "benchall")) {
        char *a = strtok(NULL, " \t");
        cmd_bench_all(a ? atoi(a) : 1500);
        return;
    }
    if (!strcmp(cmd, "benchscroll")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        if (!a) { printf("usage: benchscroll <screen> [ms]\n"); return; }
        cmd_bench_scroll(a, b ? atoi(b) : 1500);
        return;
    }
    if (!strcmp(cmd, "perf")) { cmd_perf(); return; }
    if (!strcmp(cmd, "fillbench")) {
        const uint16_t *fb = gfx_fb();
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < 10; i++) gfx_fill(0, 0, LCD_W, LCD_H, (uint16_t)(i * 7));
        int64_t t1 = esp_timer_get_time();
        printf("FILLBENCH full-screen fill %lld us/call\n", (long long)((t1 - t0) / 10));
        t0 = esp_timer_get_time();
        volatile uint32_t acc = 0;
        for (int i = 0; i < 10; i++) {
            const uint64_t *w = (const uint64_t *)(fb + (size_t)i * LCD_W);
            uint64_t h = 1469598103934665603ULL;
            for (int k = 0; k < LCD_W / 4; k++) { h ^= w[k]; h *= 1099511628211ULL; }
            acc += (uint32_t)h;
        }
        t1 = esp_timer_get_time();
        printf("FILLBENCH row hash %lld us/row  (acc %lu)\n",
               (long long)((t1 - t0) / 10), (unsigned long)acc);
        return;
    }
    if (!strcmp(cmd, "sdretry")) {
        ext_flash_retry();
        printf("SDRETRY init=%d size=%u MB\n", ext_flash_init(),
               (unsigned)(ext_flash_size() / (1024u * 1024u)));
        return;
    }
    if (!strcmp(cmd, "sdbench")) { ext_flash_dbg_bench(); return; }
    if (!strcmp(cmd, "sdinfo")) { ext_flash_dbg_info(); return; }
    if (!strcmp(cmd, "sdprobe")) { ext_flash_dbg_probe(); return; }
    if (!strcmp(cmd, "nandprobe")) { ext_flash_dbg_nand(); return; }
    if (!strcmp(cmd, "sdvariants")) { ext_flash_dbg_variants(); return; }
    if (!strcmp(cmd, "sdswap")) { ext_flash_dbg_swap(); return; }
    if (!strcmp(cmd, "sdhold")) { ext_flash_dbg_hold(); return; }
    if (!strcmp(cmd, "sda41")) { ext_flash_dbg_acmd41(); return; }
    if (!strcmp(cmd, "sdpaths")) { ext_flash_dbg_paths(); return; }
    if (!strcmp(cmd, "sdecho")) { ext_flash_dbg_echo(); return; }
    if (!strcmp(cmd, "sdlong")) { ext_flash_dbg_long(); return; }
    if (!strcmp(cmd, "sdpins")) { ext_flash_dbg_pins(); return; }
    if (!strcmp(cmd, "sdwait")) {
        char *a = strtok(NULL, " \t");
        ext_flash_dbg_wait(a ? atoi(a) : 60);
        return;
    }
    if (!strcmp(cmd, "sdspi")) {
        char *a = strtok(NULL, " \t");
        ext_flash_dbg_spimode(a ? atoi(a) : 0);
        return;
    }
    if (!strcmp(cmd, "logbench")) {
        int64_t t0 = esp_timer_get_time();
        int n = log_store_count();
        int64_t t1 = esp_timer_get_time();
        printf("LOGBENCH derived logs=%d in %lld us (raw=%d)\n",
               n, (long long)(t1 - t0), race_store_count());
        return;
    }
    if (!strcmp(cmd, "sdtest")) {
        if (!ext_flash_init()) { printf("SDTEST init failed\n"); return; }
        uint32_t base = 0x01000000u;      /* past the 16 MB store layout */
        static uint8_t w[512], r[512];
        for (int i = 0; i < 512; i++) w[i] = (uint8_t)(i * 7 + 0x5A);
        bool ok = ext_flash_write(base, w, 512) &&
                  ext_flash_read(base, r, 512) && memcmp(w, r, 512) == 0;
        uint8_t p[20], q[20];
        for (int i = 0; i < 20; i++) p[i] = (uint8_t)(0xA0 + i);
        bool ok2 = ext_flash_write(base + 512, p, 20) && ext_flash_flush() &&
                   ext_flash_read(base + 512, q, 20) && memcmp(p, q, 20) == 0;
        uint8_t id[3] = {0};
        ext_flash_read_jedec(id);
        printf("SDTEST size=%u MB cid=%02X%02X%02X block=%s partial=%s\n",
               (unsigned)(ext_flash_size() / (1024u * 1024u)), id[0], id[1], id[2],
               ok ? "OK" : "FAIL", ok2 ? "OK" : "FAIL");
        return;
    }
    if (!strcmp(cmd, "mute")) {
        char *a = strtok(NULL, " \t");
        int lvl = a ? atoi(a) : 1;
        buzzer_set_mute_idle(lvl);
        buzzer_off();
        if (PIN_MUTE < 0)
            printf("MUTE not wired on 6.0 (NS8002 SD tied to GND); logical idle=%d\n",
                   buzzer_mute_idle());
        else
            printf("MUTE idle level=%d (now %d)\n", lvl, gpio_get_level(PIN_MUTE));
        return;
    }
    if (!strcmp(cmd, "voice")) {
        char *a = strtok(NULL, " \t");
        float vgain = a ? (float)atof(a) : 1.0f;
        char ms[16];
        printf("VOICE %d samples @ %d Hz gain=%.2f vol=%d\n",
               SPEECH_PCM_LEN, SPEECH_PCM_RATE, vgain, g.set_sound_vol);
        int64_t t0 = esp_timer_get_time();
        buzzer_play_pcm8(kSpeechPcm, SPEECH_PCM_LEN, SPEECH_PCM_RATE, vgain);
        while (buzzer_busy() && esp_timer_get_time() - t0 < 10000000LL)
            vTaskDelay(pdMS_TO_TICKS(10));
        buzzer_stats_t bs;
        buzzer_get_stats(&bs);
        mute_level_str(ms, sizeof ms);
        printf("VOICE done busy=%d max_update=%dus max_late=%dus late=%d underrun=%d peak=%d mute=%s\n",
               buzzer_busy() ? 1 : 0, bs.max_update_us, bs.max_late_us,
               bs.late_count, bs.underrun, bs.peak, ms);
        return;
    }
    if (!strcmp(cmd, "music")) {
        char *sub = strtok(NULL, " \t");
        if (!sub || !strcmp(sub, "status")) {
            cmd_music_status();
            return;
        }
        if (!strcmp(sub, "play")) {
            if (music_play()) printf("MUSIC play OK\n");
            else printf("MUSIC play FAILED: %s\n", music_error());
            return;
        }
        if (!strcmp(sub, "stop")) {
            music_stop();
            printf("MUSIC stop OK\n");
            return;
        }
        if (!strcmp(sub, "verify")) {
            uint32_t crc = 0, bytes = 0;
            bool ok = music_verify_payload(&crc, &bytes);
            const music_hdr_t *mh = music_header();
            printf("MUSIC verify ok=%d bytes=%u readback_crc=%08x header_data_crc=%08x err=%s\n",
                   ok ? 1 : 0, (unsigned)bytes, (unsigned)crc,
                   mh ? (unsigned)mh->data_crc32 : 0u,
                   music_error()[0] ? music_error() : "-");
            return;
        }
        if (!strcmp(sub, "upload")) {
            char *a = strtok(NULL, " \t");
            char *b = strtok(NULL, " \t");
            if (!a || !b) {
                printf("usage: music upload <bytes> <crc32>\n");
                return;
            }
            uint32_t size = (uint32_t)strtoul(a, NULL, 0);
            uint32_t crc = (uint32_t)strtoul(b, NULL, 0);
            cmd_music_upload(size, crc);
            return;
        }
        printf("usage: music play|stop|status|verify|upload <bytes> <crc32>\n");
        return;
    }
    if (!strcmp(cmd, "song")) {
        /* Ode to Joy, played through the NS8002 amp on io42 (PIN_BEE PWM).
         * 6.0 has no MCU mute line (NS8002 SD tied to GND). */
        static const note_t ode[] = {
            {330, 400}, {330, 400}, {349, 400}, {392, 400},
            {392, 400}, {349, 400}, {330, 400}, {294, 400},
            {262, 400}, {262, 400}, {294, 400}, {330, 400},
            {330, 600}, {294, 200}, {294, 800},
            {330, 400}, {330, 400}, {349, 400}, {392, 400},
            {392, 400}, {349, 400}, {330, 400}, {294, 400},
            {262, 400}, {262, 400}, {294, 400}, {330, 400},
            {294, 600}, {262, 200}, {262, 800},
        };
        int n = (int)(sizeof(ode) / sizeof(ode[0]));
        int total = 0;
        for (int i = 0; i < n; i++) total += ode[i].ms;
        buzzer_play(ode, n);
        int64_t t0 = esp_timer_get_time();
        while (buzzer_busy() && esp_timer_get_time() - t0 < (int64_t)total * 1000 + 3000000LL)
            vTaskDelay(pdMS_TO_TICKS(10));
        if (buzzer_busy()) buzzer_off();
        buzzer_stats_t bs;
        buzzer_get_stats(&bs);
        char mstr[16];
        mute_level_str(mstr, sizeof mstr);
        printf("SONG done: %d notes, %d ms, vol=%d peak=%d max_late=%dus late=%d underrun=%d mute=%s\n",
               n, total, g.set_sound_vol, bs.peak, bs.max_late_us,
               bs.late_count, bs.underrun, mstr);
        return;
    }
    if (!strcmp(cmd, "beep")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        int f = a ? atoi(a) : 2000;
        int ms = b ? atoi(b) : 300;
        if (f < 40) f = 40;
        if (f > 3500) f = 3500;
        if (ms < 10) ms = 10;
        if (ms > 5000) ms = 5000;
        if ((int)g.set_sound_vol <= 0) {
            printf("BEEP %d Hz %d ms muted (vol=0)\n", f, ms);
            return;
        }
        char mstr[16];
        buzzer_play_tone_ms(f, ms, g.set_sound_vol);
        int64_t t0 = esp_timer_get_time();
        while (buzzer_busy() && esp_timer_get_time() - t0 < (int64_t)ms * 1000 + 1500000LL)
            vTaskDelay(pdMS_TO_TICKS(5));
        buzzer_stats_t bs;
        buzzer_get_stats(&bs);
        mute_level_str(mstr, sizeof mstr);
        printf("BEEP %d Hz %d ms vol=%d out=%d peak=%d max_update=%dus max_late=%dus late=%d underrun=%d mute=%s\n",
               f, ms, g.set_sound_vol, bs.samples, bs.peak, bs.max_update_us,
               bs.max_late_us, bs.late_count, bs.underrun, mstr);
        return;
    }
    if (!strcmp(cmd, "amp")) {
        char mstr[16];
        mute_level_str(mstr, sizeof mstr);
        if (PIN_MUTE < 0)
            printf("AMP bee=%d level=%d mute=%s (NS8002 SD tied GND on 6.0)\n",
                   PIN_BEE, gpio_get_level(PIN_BEE), mstr);
        else
            printf("AMP bee=%d level=%d mute=%d level=%d\n", PIN_BEE,
                   gpio_get_level(PIN_BEE), PIN_MUTE, gpio_get_level(PIN_MUTE));
        return;
    }
    if (!strcmp(cmd, "mic")) {
        char *a = strtok(NULL, " \t");
        int n = a ? atoi(a) : 16;
        if (n < 1) n = 1;
        if (n > 64) n = 64;
        int raw = mic_read_raw(n);
        int mv = mic_read_mv(n);
        printf("MIC GPIO%d raw=%d mv=%d (avg %d)\n", PIN_MIC_ADC, raw, mv, n);
        return;
    }
    if (!strcmp(cmd, "audio")) {
        char *sub = strtok(NULL, " \t");
        if (sub && !strcmp(sub, "idle")) {
            char *m = strtok(NULL, " \t");
            if (m) {
                int mode = -1;
                if (!strcmp(m, "quiet")) mode = BUZZER_IDLE_QUIET;
                else if (!strcmp(m, "mid")) mode = BUZZER_IDLE_MID;
                else if (!strcmp(m, "fast")) mode = BUZZER_IDLE_FAST;
                else { printf("usage: audio idle [quiet|mid|fast]\n"); return; }
                bool ok = buzzer_set_idle_mode(mode);
                printf("AUDIO idle set=%s ok=%d\n", m, ok ? 1 : 0);
            }
            print_audio_idle();
            return;
        }
        if (sub) { printf("usage: audio idle [quiet|mid|fast]\n"); return; }
    }
    if (!strcmp(cmd, "micstat") || !strcmp(cmd, "audio")) {
        audio_stats_t as;
        buzzer_stats_t bs;
        audio_get_stats(&as);
        buzzer_get_stats(&bs);
        printf("MICSTAT ready=%d rate=%d meas=%.1f dc_raw=%d dc_mv=%d noise_rms=%.1f noise_peak=%.0f last=%d\n",
               as.ready ? 1 : 0, as.sample_rate, (double)as.measured_rate,
               as.dc_raw, as.dc_mv, (double)as.noise_rms, (double)as.noise_peak,
               as.last_sample);
        printf("    samples=%u lost=%u pool_ovf=%u bad=%u max_frame_late=%uus max_proc=%uus last_gap=%uus\n",
               (unsigned)as.samples, (unsigned)as.lost_samples,
               (unsigned)as.pool_ovf, (unsigned)as.bad_results,
               (unsigned)as.max_frame_late_us, (unsigned)as.max_proc_us,
               (unsigned)as.last_gap_us);
        printf("    reads=%u partial=%u timeouts=%u max_read=%uus prio=%d/%d pb_prio=%d\n",
               (unsigned)as.reads, (unsigned)as.partial_reads,
               (unsigned)as.timeouts, (unsigned)as.max_read_us,
               as.task_prio, as.main_prio, buzzer_task_prio());
        printf("    REC active=%d n=%u %.2fs %.0f%% peak=%d rms=%.1f clip=%d %.2f%% snr=%.1fdB dc=%dmV\n",
               as.recording ? 1 : 0, (unsigned)as.rec_samples, (double)as.rec_sec,
               (double)(as.rec_progress * 100.0f), (int)as.rec_peak, (double)as.rec_rms,
               (int)as.rec_clip_count, (double)as.rec_clip_pct,
               (double)as.rec_snr_db, as.rec_dc_mv);
        printf("    TEST phase=%d %.0f%% msg='%s'\n", as.test_phase,
               (double)(as.test_progress * 100.0f), as.msg);
        printf("    PLAY busy=%d type=%d out=%d src=%d vol=%d gain=%.2f max_update=%dus max_late=%dus late=%d underrun=%d clip=%d peak=%d rms=%.1f done=%u\n",
               bs.busy ? 1 : 0, bs.type, bs.samples, bs.source_samples, bs.vol,
               (double)bs.gain, bs.max_update_us, bs.max_late_us, bs.late_count,
               bs.underrun, bs.clip_out, bs.peak, (double)bs.rms,
               (unsigned)bs.done_count);
        if (bs.gate_thr_db != 0) {
            printf("    GATE thr=%ddBFS ratio=2:1 min=%.1fdB below=%.0f%% (lookahead=256 smp att=2ms rel=180ms)\n",
                   bs.gate_thr_db, (double)bs.gate_min_db,
                   (double)bs.gate_below_pct);
        }
        print_audio_idle();
        return;
    }
    if (!strcmp(cmd, "micrec")) {
        char *a = strtok(NULL, " \t");
        float sec = a ? (float)atof(a) : (float)AUDIO_DEFAULT_REC_SEC;
        if (sec < 0.1f) sec = 0.1f;
        if (sec > (float)AUDIO_MAX_REC_SEC) sec = (float)AUDIO_MAX_REC_SEC;
        if (audio_record_start(sec))
            printf("MICREC started %.2fs (use micstat/micdump)\n", (double)sec);
        else
            printf("MICREC failed (busy/not ready)\n");
        return;
    }
    if (!strcmp(cmd, "micplay")) {
        char *a = strtok(NULL, " \t");
        float mult = a ? (float)atof(a) : 1.0f;
        if (mult <= 0.0f) mult = 1.0f;
        if (!audio_has_recording()) { printf("MICPLAY failed: no recording\n"); return; }
        if (audio_play_last(mult, 60)) {
            int64_t t0 = esp_timer_get_time();
            while (buzzer_busy() && esp_timer_get_time() - t0 < 15000000LL)
                vTaskDelay(pdMS_TO_TICKS(10));
            buzzer_stats_t bs;
            buzzer_get_stats(&bs);
            printf("MICPLAY done busy=%d out=%d src=%d vol=%d gain=%.2f peak=%d rms=%.1f max_update=%dus max_late=%dus late=%d underrun=%d clip=%d\n",
                   buzzer_busy() ? 1 : 0, bs.samples, bs.source_samples, bs.vol,
                   (double)bs.gain, bs.peak, (double)bs.rms, bs.max_update_us,
                   bs.max_late_us, bs.late_count, bs.underrun, bs.clip_out);
        } else {
            printf("MICPLAY failed (busy/not ready)\n");
        }
        return;
    }
    if (!strcmp(cmd, "micloop")) {
        char *a = strtok(NULL, " \t");
        float sec = a ? (float)atof(a) : (float)AUDIO_MIC_TEST_SEC;
        if (sec < 0.5f) sec = 0.5f;
        if (sec > (float)AUDIO_MAX_REC_SEC) sec = (float)AUDIO_MAX_REC_SEC;
        if (audio_mic_test_start(sec))
            printf("MICLOOP started %.2fs rec+play\n", (double)sec);
        else
            printf("MICLOOP failed (busy/not ready)\n");
        return;
    }
    if (!strcmp(cmd, "micdump")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        int off = a ? atoi(a) : 0;
        int cnt = b ? atoi(b) : 256;
        if (off < 0) off = 0;
        if (cnt < 1) cnt = 1;
        if (cnt > 4096) cnt = 4096;
        int16_t chunk[64];
        printf("MICDUMP offset=%d count=%d\n", off, cnt);
        int done = 0;
        while (done < cnt) {
            int n = cnt - done > 64 ? 64 : cnt - done;
            int got = audio_rec_dump(off + done, n, chunk);
            if (got <= 0) break;
            for (int i = 0; i < got; i += 16) {
                printf("H ");
                for (int j = 0; j < 16 && i + j < got; j++)
                    printf("%04X ", (uint16_t)chunk[i + j]);
                printf("\n");
            }
            done += got;
            if (got < n) break;
        }
        printf("MICDUMP end=%d\n", done);
        return;
    }
    if (!strcmp(cmd, "tone")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        char *c = strtok(NULL, " \t");
        int f = a ? atoi(a) : 1000;
        int ms = b ? atoi(b) : 300;
        int vol = c ? atoi(c) : g.set_sound_vol;
        if (f < 40) f = 40;
        if (f > 3500) f = 3500;
        if (ms < 10) ms = 10;
        if (ms > 5000) ms = 5000;
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        if (vol <= 0) {
            buzzer_off();
            printf("TONE %d Hz %d ms vol=0 muted\n", f, ms);
            return;
        }
        buzzer_play_tone_ms(f, ms, vol);
        int64_t t0 = esp_timer_get_time();
        while (buzzer_busy() && esp_timer_get_time() - t0 < (int64_t)ms * 1000 + 2000000LL)
            vTaskDelay(pdMS_TO_TICKS(5));
        buzzer_stats_t bs;
        buzzer_get_stats(&bs);
        printf("TONE %d Hz %d ms vol=%d peak=%d max_update=%dus max_late=%dus late=%d underrun=%d clip=%d\n",
               f, ms, vol, bs.peak, bs.max_update_us, bs.max_late_us,
               bs.late_count, bs.underrun, bs.clip_out);
        return;
    }
    if (!strcmp(cmd, "vol")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            int v = atoi(a);
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            g.set_sound_vol = v;
            buzzer_set_volume(v);
            app_save_settings();
        }
        printf("VOL set=%d buzzer_busy=%d\n", g.set_sound_vol, buzzer_busy() ? 1 : 0);
        return;
    }
    if (!strcmp(cmd, "rfsw")) {
        char *a = strtok(NULL, " \t");
        if (a) rf_switch_set(atoi(a) ? 1 : 0);
        printf("RFSW GPIO%d level=%d default=%d\n", PIN_RF_SWITCH,
               rf_switch_get(), RF_SWITCH_DEFAULT);
        return;
    }
    if (!strcmp(cmd, "ml307")) {
        const char *at = s_raw_line + 5;   /* after "ml307" */
        while (*at == ' ' || *at == '\t') at++;
        char out[384];
        int rc = ml307c_debug_at(*at ? at : "AT", out, sizeof out, 3000);
        printf("ML307 '%s' rc=%d: %s\n", *at ? at : "AT", rc, out);
        return;
    }
    if (!strcmp(cmd, "mapdbg")) {
        char b[200];
        screens_dbg_map(b, sizeof b);
        printf("MAPDBG %s\n", b);
        return;
    }
    if (!strcmp(cmd, "fake")) {
        char *a = strtok(NULL, " \t");
        cmd_fake(a ? atoi(a) : 0);
        return;
    }
    if (!strcmp(cmd, "laplog")) {
        printf("LAPLOG log=%d trace=%d best=L%d %.3f\n", g.engine.lapLogN,
               g.engine.nLaps, g.engine.bestIndex, (double)g.engine.bestTime);
        for (int i = 0; i < g.engine.lapLogN && i < 32; i++)
            printf("  L%d %.3f\n", g.engine.lapLogIndex[i], (double)g.engine.lapLogTime[i]);
        return;
    }
    if (!strcmp(cmd, "savelog")) {
        app_record_race(0);
        printf("savelog nlog=%d\n", g.nlog);
        return;
    }
    if (!strcmp(cmd, "logdump")) {
        char *a = strtok(NULL, " \t");
        int lim = a ? atoi(a) : 8;
        if (lim <= 0 || lim > 64) lim = 8;
        printf("LOGDUMP store=%d ram=%d\n", log_store_count(), g.nlog);
        for (int i = 0; i < g.nlog && i < lim; i++) {
            char tid[10] = "--------";
            if (!rb_uuid_is_zero(&g.log[i].track_id))
                snprintf(tid, sizeof tid, "%02X%02X%02X%02X",
                         g.log[i].track_id.b[0], g.log[i].track_id.b[1],
                         g.log[i].track_id.b[2], g.log[i].track_id.b[3]);
            printf("  [%d] '%s' tid=%s laps=%d best=L%d %.3f dur=%.1f raw=%d legacy=%d\n",
                   i, g.log[i].trackName, tid, g.log[i].lapCount,
                   g.log[i].bestIndex, (double)g.log[i].bestTime,
                   (double)g.log[i].duration, g.log[i].raw_slot,
                   g.log[i].legacy ? 1 : 0);
        }
        return;
    }
    if (!strcmp(cmd, "logdel")) {
        char *a = strtok(NULL, " \t");
        int idx = a ? atoi(a) : -1;
        printf("logdel %d -> %d\n", idx, log_store_delete(idx));
        return;
    }
    if (!strcmp(cmd, "heapcheck")) {
        bool ok = heap_caps_check_integrity_all(true);
        printf("heapcheck ok=%d int_free=%u psram_free=%u\n", ok ? 1 : 0,
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        printf("          int_min=%u psram_min=%u int_maxblk=%u dma_free=%u dma_maxblk=%u psram_maxblk=%u\n",
               (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        return;
    }

    if (!strcmp(cmd, "deloldest")) {
        char *a = strtok(NULL, " \t");
        bool ok = false;
        if (a && !strcmp(a, "row")) ok = row_store_delete_oldest();
        else ok = race_store_delete_oldest();
        if (!strcmp(a ? a : "race", "row")) g.row_rec_n = row_store_count();
        else app_reload_logs();
        printf("deloldest %s -> %d\n", a ? a : "race", ok ? 1 : 0);
        return;
    }
    if (!strcmp(cmd, "recoverpending")) {
        char *a = strtok(NULL, " \t");
        bool ok;
        if (a && !strcmp(a, "row")) {
            ok = row_store_recover_pending();
            g.row_rec_n = row_store_count();
        } else {
            ok = race_store_recover_pending();
            app_reload_logs();
        }
        printf("recoverpending %s -> %d pending=%d\n", a ? a : "race", ok ? 1 : 0,
               !strcmp(a ? a : "race", "row") ? (row_store_has_pending() ? 1 : 0)
                                                : (race_store_has_pending() ? 1 : 0));
        return;
    }
    if (!strcmp(cmd, "confirmtest")) {
        app_push_confirm("TEST CONFIRM\nPUSH OK BACK NO", "YES", "NO",
                         cb_dbg_confirm_yes, cb_dbg_confirm_no);
        printf("confirmtest pushed\n");
        return;
    }
    if (!strcmp(cmd, "textbench")) {
        char *a = strtok(NULL, " \t");
        int n = a ? atoi(a) : 100;
        if (n < 1) n = 1;
        if (n > 2000) n = 2000;
        gfx_reset_view();
        gfx_set_scale(UI_SCALE);
        gfx_set_clip(0, 0, UI_W, UI_H);
        const char *str = "SETTINGS 1234567890 ABCDEFGHIJ";
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < n; i++) gfx_text(10, 20, str, 0xFFFF, 2);
        int64_t t1 = esp_timer_get_time();
        int64_t t2 = esp_timer_get_time();
        for (int i = 0; i < n; i++) gfx_fill(0, 0, 360, 240, 0x1234);
        int64_t t3 = esp_timer_get_time();
        printf("TEXTBENCH f1=%d scale=%.6f text_us/str=%lld fill_us=%lld\n",
               gfx_font_is_f1(), (double)UI_SCALE,
               (long long)((t1 - t0) / n), (long long)((t3 - t2) / n));
        return;
    }
    if (!strcmp(cmd, "bl")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            int p = atoi(a);
            if (p < 0) p = 0;
            if (p > 100) p = 100;
            g.set_brightness = p;
            app_apply_lighting();
        }
        int eff = app_effective_brightness();
        printf("bl %d%% duty=%u/1023", g.set_brightness,
               (unsigned)lcd_brightness_duty(eff));
        if (g.power_save && eff != g.set_brightness) printf(" (power-save %d%%)", eff);
        printf("\n");
        return;
    }
#if defined(LCD_PANEL_ST7796)
    if (!strcmp(cmd, "lcdgamma")) {
        char *a = strtok(NULL, " \t");
        if (!a || !strcmp(a, "default")) {
            lcd_st7796_default_gamma();
            printf("lcdgamma default POS:");
            for (int i = 0; i < 14; i++) printf(" %02X", ST7796_GAMMA_POS[i]);
            printf(" NEG:");
            for (int i = 0; i < 14; i++) printf(" %02X", ST7796_GAMMA_NEG[i]);
            printf("\n");
            return;
        }
        uint8_t vals[28];
        int n = 0;
        for (char *tok = a; tok && n < 28; tok = strtok(NULL, " \t"))
            vals[n++] = (uint8_t)strtoul(tok, NULL, 16);
        if (n != 28) {
            printf("usage: lcdgamma [default|<28 hex bytes pos14+neg14>]\n");
            return;
        }
        lcd_st7796_set_gamma(vals, vals + 14);
        printf("lcdgamma POS:");
        for (int i = 0; i < 14; i++) printf(" %02X", vals[i]);
        printf(" NEG:");
        for (int i = 0; i < 14; i++) printf(" %02X", vals[14 + i]);
        printf("\n");
        return;
    }
    if (!strcmp(cmd, "lcdreg")) {
        char *c = strtok(NULL, " \t");
        if (!c) { printf("usage: lcdreg <cmdhex> [params...]\n"); return; }
        int reg = (int)strtoul(c, NULL, 16);
        uint8_t params[32];
        int n = 0;
        for (char *tok = strtok(NULL, " \t"); tok && n < 32; tok = strtok(NULL, " \t"))
            params[n++] = (uint8_t)strtoul(tok, NULL, 16);
        lcd_st7796_write_reg(reg, params, (size_t)n);
        printf("lcdreg %02X params=%d\n", reg & 0xFF, n);
        return;
    }
#endif
    if (!strcmp(cmd, "lcdbench")) {
        char *a = strtok(NULL, " \t");
        int n = a ? atoi(a) : 5;
        if (n < 1) n = 1;
        if (n > 50) n = 50;
        const uint16_t *fb = gfx_fb();
        lcd_last_flush_bytes();
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < n; i++) lcd_flush_rect(fb, 0, 0, LCD_W, LCD_H);
        int64_t t1 = esp_timer_get_time();
        int brect = lcd_last_flush_bytes();
        lcd_flush(fb);
        lcd_flush(fb);   /* settle all band hashes before timing static path */
        lcd_last_flush_bytes();
        int64_t t2 = esp_timer_get_time();
        for (int i = 0; i < n; i++) {
            lcd_delta_invalidate();
            lcd_flush(fb);
        }
        int64_t t3 = esp_timer_get_time();
        int bdelta = lcd_last_flush_bytes();
        lcd_flush(fb);
        lcd_flush(fb);   /* settle hashes again after invalidate loop */
        lcd_last_flush_bytes();
        int64_t t4 = esp_timer_get_time();
        for (int i = 0; i < n; i++) lcd_flush(fb);
        int64_t t5 = esp_timer_get_time();
        int bstatic = lcd_last_flush_bytes();
        printf("LCDBENCH pclk=%d rect=%lldus/frame delta=%lldus/frame hash=%lldus/frame "
               "bytes_rect=%d bytes_delta=%d bytes_static=%d\n",
               (int)LCD_PCLK_HZ,
               (long long)((t1 - t0) / n), (long long)((t3 - t2) / n),
               (long long)((t5 - t4) / n),
               brect / (n ? n : 1), bdelta / (n ? n : 1), bstatic / (n ? n : 1));
        return;
    }
    if (!strcmp(cmd, "storinfo")) { cmd_storinfo(); return; }
    if (!strcmp(cmd, "rawwalk")) { cmd_rawwalk(); return; }
    if (!strcmp(cmd, "storwipe")) {
        staging_clear();
        storage_layout_format_all();
        printf("storwipe: invalidated external layout + staging, restarting...\n");
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
        return;
    }
    if (!strcmp(cmd, "chunklimit")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        uint32_t v = b ? (uint32_t)strtoul(b, NULL, 0) : 0;
        if (a && !strcmp(a, "race")) race_store_set_test_chunk_limit(v);
        else if (a && !strcmp(a, "row")) row_store_set_test_chunk_limit(v);
        else { printf("usage: chunklimit <race|row> <bytes>\n"); return; }
        printf("chunklimit %s %u\n", a, (unsigned)v);
        return;
    }
    if (!strcmp(cmd, "poollimit")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        uint32_t v = b ? (uint32_t)strtoul(b, NULL, 0) : 0;
        if (a && !strcmp(a, "race")) race_store_set_test_pool_limit(v);
        else if (a && !strcmp(a, "row")) row_store_set_test_pool_limit(v);
        else { printf("usage: poollimit <race|row> <bytes>\n"); return; }
        printf("poollimit %s %u\n", a, (unsigned)v);
        return;
    }
    if (!strcmp(cmd, "genrace")) {
        char *a = strtok(NULL, " \t"); char *b = strtok(NULL, " \t");
        cmd_genrace(a ? atoi(a) : 20, b ? atoi(b) : 6);
        return;
    }
    if (!strcmp(cmd, "genlogs")) {
        char *a = strtok(NULL, " \t"); char *b = strtok(NULL, " \t");
        cmd_genlogs(a ? atoi(a) : 10, b ? atoi(b) : 1);
        return;
    }
    if (!strcmp(cmd, "genrowrec")) {
        char *a = strtok(NULL, " \t"); char *b = strtok(NULL, " \t");
        cmd_genrow(a ? atoi(a) : 5, b ? atoi(b) : 3);
        return;
    }
    if (!strcmp(cmd, "racedrop")) {
        char *a = strtok(NULL, " \t");
        cmd_racedrop(a ? atoi(a) : 400);
        return;
    }
    if (!strcmp(cmd, "rowdrop")) {
        char *a = strtok(NULL, " \t");
        cmd_rowdrop(a ? atoi(a) : 200);
        return;
    }
    if (!strcmp(cmd, "theme")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            g.theme_light = atoi(a) ? 1 : 0;
            theme_set(g.theme_light);
        }
        printf("theme %d\n", g.theme_light);
        return;
    }
    if (!strcmp(cmd, "gt0test")) {
        cmd_gt0test();
        return;
    }
    if (!strcmp(cmd, "perftrigtest")) {
        cmd_perftrigtest();
        return;
    }
    if (!strcmp(cmd, "racebigtest")) {
        char *a = strtok(NULL, " \t");
        if (a && !strcmp(a, "del")) {
            char *b = strtok(NULL, " \t");
            cmd_racebig_del(b ? atoi(b) : -1);
            return;
        }
        int laps = a ? atoi(a) : 24;
        char *b = strtok(NULL, " \t");
        int spl = b ? atoi(b) : 983;
        char *c = strtok(NULL, " \t");
        bool del = c && !strcmp(c, "delete");
        cmd_racebigtest(laps, spl, del);
        return;
    }
    if (!strcmp(cmd, "racebigsave")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        cmd_racebigsave(a ? atoi(a) : 24, b ? atoi(b) : 983);
        return;
    }
    if (!strcmp(cmd, "perfui")) {
        char *a = strtok(NULL, " \t");
        int v = a ? atoi(a) : 0;
        if (v < 0) v = 0;
        if (v > 3) v = 3;
        g.perf_state = v;   /* RAM only: no NVS, no perf records */
        if (v == 1) {
            g.perf_time = 0; g.perf_dist = 0; g.perf_speed0 = 0;
        } else if (v == 2) {
            g.perf_t0_us = esp_timer_get_time();
            g.perf_time = 0; g.perf_dist = 0; g.perf_curve_n = 0;
        } else if (v == 3) {
            g.perf_time = 12.345f; g.perf_dist = 318.0f;
        } else {
            g.perf_time = 0; g.perf_dist = 0; g.perf_curve_n = 0;
        }
        if (v != 0) g.entered = true;
        printf("PERFUI state=%d entered=%d\n", g.perf_state, g.entered ? 1 : 0);
        return;
    }
    if (!strcmp(cmd, "time")) {
        cmd_time();
        return;
    }
    if (!strcmp(cmd, "timesync")) {
        char out[160];
        int code = cloud_sync_dbg_timesync(out, sizeof out);
        printf("TIMESYNC code=%d %s\n", code, out);
        cmd_time();
        return;
    }
    if (!strcmp(cmd, "histdetail")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        int idx = a ? atoi(a) : -1;
        int lap = b ? atoi(b) : 0;
        screens_dbg_history(idx, lap, 0);
        printf("HISTDETAIL log=%d lap=%d\n", idx, lap);
        return;
    }
    if (!strcmp(cmd, "histanalysis")) {
        char *a = strtok(NULL, " \t");
        char *b = strtok(NULL, " \t");
        int idx = a ? atoi(a) : (g.nlog - 1);
        int lap = b ? atoi(b) : 0;
        screens_dbg_history(idx, lap, 1);
        printf("HISTANALYSIS log=%d lap=%d\n", idx, lap);
        return;
    }
    if (!strcmp(cmd, "slate")) {
        char *a = strtok(NULL, " \t");
        if (a && !strcmp(a, "off")) {
            screens_dbg_slate(0, NULL);
            printf("SLATE off\n");
        } else if (!a || !strcmp(a, "preview") || !strcmp(a, "on")) {
            screens_dbg_slate(1, NULL);
            printf("SLATE preview\n");
        } else {
            screens_dbg_slate(1, a);
            printf("SLATE code=%s\n", a);
        }
        return;
    }
    if (!strcmp(cmd, "trackdetail")) {
        char *a = strtok(NULL, " \t");
        if (a && !strcmp(a, "restore")) {
            cmd_trackdetail_restore();
            return;
        }
        int slot = a ? atoi(a) : -1;
        char *b = strtok(NULL, " \t");
        cmd_trackdetail_sel(slot, b ? atoi(b) : -1);
        return;
    }
    if (!strcmp(cmd, "tdir")) {
        char *a = strtok(NULL, " \t");
        if (!g.engine.track) { printf("TDIR no engine track\n"); return; }
        if (a) g.engine.track->reverse = atoi(a) ? 1 : 0;  /* RAM only */
        printf("TDIR reverse=%d name='%s' (RAM only)\n",
               g.engine.track->reverse ? 1 : 0, g.engine.track->name);
        return;
    }
    if (!strcmp(cmd, "tracklen")) {
        char *a = strtok(NULL, " \t");
        cmd_tracklen(a ? a : "all");
        return;
    }
    if (!strcmp(cmd, "tracklentest")) {
        cmd_tracklentest();
        return;
    }
    if (!strcmp(cmd, "cloud")) {
        char *sub = strtok(NULL, " \t");
        char out[480];
        if (!sub || !strcmp(sub, "status")) {
            cloud_sync_dbg_status(out, sizeof out);
            printf("CLOUD %s\n", out);
            return;
        }
        if (!strcmp(sub, "applyblocked")) {
            printf("CLOUD apply_blocked=%d track_locked=%d\n",
                   cloud_sync_dbg_apply_blocked() ? 1 : 0,
                   screens_track_edit_locked() ? 1 : 0);
            return;
        }
        if (!strcmp(sub, "trackstatus")) {
            char *buf = (char *)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!buf) { printf("CLOUD trackstatus oom\n"); return; }
            buf[0] = 0;
            cloud_sync_dbg_trackstatus(buf, 8192);
            printf("%s", buf);
            free(buf);
            return;
        }
        if (!strcmp(sub, "synctracks")) {
            char *a = strtok(NULL, " \t");
            bool force = a && (!strcmp(a, "force") || !strcmp(a, "1"));
            int rc = cloud_sync_dbg_synctracks(force, out, sizeof out);
            printf("CLOUD synctracks rc=%d %s\n", rc, out);
            return;
        }
        if (!strcmp(sub, "register")) {
            int code = cloud_sync_dbg_register(out, sizeof out);
            printf("CLOUD register code=%d %s\n", code, out);
            return;
        }
        if (!strcmp(sub, "state")) {
            int code = cloud_sync_dbg_state(out, sizeof out);
            printf("CLOUD state code=%d %s\n", code, out);
            return;
        }
        if (!strcmp(sub, "time") || !strcmp(sub, "timesync")) {
            int code = cloud_sync_dbg_timesync(out, sizeof out);
            printf("CLOUD %s code=%d %s\n", sub, code, out);
            cmd_time();
            return;
        }
        if (!strcmp(sub, "upload")) {
            char *a = strtok(NULL, " \t");
            int slot = a ? atoi(a) : -1;
            int code = cloud_sync_dbg_upload(slot, out, sizeof out);
            printf("CLOUD upload code=%d %s\n", code, out);
            return;
        }
        if (!strcmp(sub, "build") || !strcmp(sub, "csv") || !strcmp(sub, "payload")) {
            char *a = strtok(NULL, " \t");
            int slot = a ? atoi(a) : -1;
            int rc = cloud_sync_dbg_build(slot, out, sizeof out);
            printf("CLOUD %s rc=%d %s\n", sub, rc, out);
            return;
        }
        if (!strcmp(sub, "retry")) {
            int rc = cloud_sync_dbg_retry(out, sizeof out);
            printf("CLOUD retry rc=%d %s\n", rc, out);
            return;
        }
        if (!strcmp(sub, "clear")) {
            char *a = strtok(NULL, " \t");
            int n = cloud_sync_dbg_clear(a && !strcmp(a, "all"), out, sizeof out);
            printf("CLOUD clear n=%d %s\n", n, out);
            return;
        }
        if (!strcmp(sub, "route")) {
            char *a = strtok(NULL, " \t");
            int r = 0;
            if (a && !strcmp(a, "wifi")) r = 1;
            else if (a && !strcmp(a, "4g")) r = 2;
            cloud_sync_dbg_set_route(r, out, sizeof out);
            printf("CLOUD route %s\n", out);
            return;
        }
        if (!strcmp(sub, "promptnet")) {
            char *a = strtok(NULL, " \t");
            int n = -1;
            if (a && !strcmp(a, "none")) n = 0;
            else if (a && !strcmp(a, "wifi")) n = 1;
            else if (a && !strcmp(a, "4g")) n = 2;
            cloud_sync_dbg_set_prompt_net(n, out, sizeof out);
            printf("CLOUD %s\n", out);
            return;
        }
        if (!strcmp(sub, "pause")) {
            char *a = strtok(NULL, " \t");
            bool p = a && atoi(a) != 0;
            cloud_sync_dbg_set_pause(p, out, sizeof out);
            printf("CLOUD %s\n", out);
            return;
        }
        if (!strcmp(sub, "mark")) {
            char *a = strtok(NULL, " \t");
            char *b = strtok(NULL, " \t");
            int slot = a ? atoi(a) : -1;
            int st = 0;
            if (b) {
                if (!strcmp(b, "uploaded")) st = 1;
                else if (!strcmp(b, "pending")) st = 2;
                else if (!strcmp(b, "failed")) st = 3;
                else st = atoi(b);
            }
            int r = cloud_sync_dbg_mark(slot, st, out, sizeof out);
            printf("CLOUD mark rc=%d %s\n", r, out);
            return;
        }
        if (!strcmp(sub, "posttest")) {
            char *a = strtok(NULL, " \t");
            char *b = strtok(NULL, " \t");
            int bytes = a ? atoi(a) : 1024;
            int code = cloud_sync_dbg_posttest(bytes, b && !strcmp(b, "login"), out, sizeof out);
            printf("CLOUD posttest code=%d %s\n", code, out);
            return;
        }
        if (!strcmp(sub, "enqueue")) {
            char *a = strtok(NULL, " \t");
            int slot = a ? atoi(a) : -1;
            race_hdr_t h;
            if (slot < 0 || !race_store_info(slot, &h)) {
                printf("CLOUD enqueue bad slot\n");
                return;
            }
            bool ok = cloud_sync_enqueue(&h.session_id, true);
            printf("CLOUD enqueue slot=%d ok=%d queue=%d\n", slot, ok ? 1 : 0,
                   cloud_sync_pending_count());
            return;
        }
        printf("usage: cloud status|register|state|upload <slot>|build <slot>|enqueue <slot>|retry|clear [all]|route [auto|wifi|4g]|pause [0|1]|mark <slot> <state>\n");
        return;
    }
    if (!strcmp(cmd, "uploadprompt")) {
        screens_dbg_upload_prompt();
        printf("uploadprompt pushed\n");
        return;
    }
    if (!strcmp(cmd, "arttest")) {
        char out[240];
        bool ok = btmap_dbg_album_rx_test(out, sizeof out);
        printf("ARTTEST %s\n", out);
        (void)ok;
        return;
    }
    if (!strcmp(cmd, "artdemo")) {
        char *a = strtok(NULL, " \t");
        int dim = (a && !strcmp(a, "96")) ? 96 :
                  (a && !strcmp(a, "off")) ? 0 : 192;
        bool ok = btmap_dbg_media_demo(dim);
        printf("ARTDEMO dim=%d ok=%d\n", dim, ok ? 1 : 0);
        return;
    }
    if (!strcmp(cmd, "uistyle")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            g.ui_style = atoi(a) ? 1 : 0;
            theme_set_style(g.ui_style);
            gfx_set_font(g.ui_style);
        }
        printf("UISTYLE %d\n", g.ui_style);
        return;
    }
    if (!strcmp(cmd, "lang")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            g.set_lang = atoi(a) ? 1 : 0;
            i18n_set_lang(g.set_lang);
        }
        printf("LANG %d\n", g.set_lang);
        return;
    }
    if (!strcmp(cmd, "outmode")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            int m = -1;
            if (!strcmp(a, "headphone") || !strcmp(a, "hp") || !strcmp(a, "0"))
                m = BUZZER_OUT_HEADPHONE;
            else if (!strcmp(a, "speaker") || !strcmp(a, "spk") || !strcmp(a, "1"))
                m = BUZZER_OUT_SPEAKER;
            if (m < 0) {
                printf("usage: outmode [headphone|speaker]\n");
                return;
            }
            g.audio_out = m ? 1 : 0;
            bool ok = buzzer_set_output_mode(m);
            app_save_settings();
            printf("OUTMODE set=%s ok=%d saved=%d\n",
                   g.audio_out ? "SPEAKER" : "HEADPHONE", ok ? 1 : 0, g.audio_out);
        }
        printf("OUTMODE %s\n", g.audio_out ? "SPEAKER" : "HEADPHONE");
        print_audio_idle();
        return;
    }
    if (!strcmp(cmd, "ledbright")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            int v = atoi(a);
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            g.set_ledbright = v;
            app_save_settings();
            app_apply_lighting();
        }
        printf("LEDBRIGHT %d saved\n", g.set_ledbright);
        return;
    }
    if (!strcmp(cmd, "powersave")) {
        char *a = strtok(NULL, " \t");
        if (a) {
            if (strcmp(a, "0") && strcmp(a, "1")) {
                printf("usage: powersave [0|1]\n");
                return;
            }
            app_set_power_save(a[0] == '1', true);
        }
        printf("powersave -> %d\n", g.power_save ? 1 : 0);
        print_power_status();
        return;
    }
    if (!strcmp(cmd, "recdump")) {
        char *a = strtok(NULL, " \t");
        cmd_recdump(a ? atoi(a) : 0);
        return;
    }
    if (!strcmp(cmd, "sys")) { cmd_sys(); return; }
    if (!strcmp(cmd, "imu")) { cmd_imu(); return; }
    if (!strcmp(cmd, "perfake")) {
        char *a = strtok(NULL, " \t");
        int n = a ? atoi(a) : 2;
        if (n < 1) n = 1;
        if (n > 64) n = 64;
        perf_record_t *buf = (perf_record_t *)heap_caps_malloc(
            sizeof(perf_record_t) * (size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) { printf("oom\n"); return; }
        free(g.perf_records);
        g.perf_records = buf;
        g.perf_rec_cap = n;
        for (int i = 0; i < n; i++) {
            perf_record_t *r = &g.perf_records[i];
            memset(r, 0, sizeof(*r));
            r->mode = i % 3;
            r->speed_a = r->mode == 1 ? 100 : 0;
            r->speed_b = r->mode == 1 ? 0 : (r->mode == 2 ? 180 : 100);
            r->seconds = 12.5f + i * 0.8f;
            r->distance_m = 420.0f + i * 30.0f;
            snprintf(r->car, sizeof(r->car), "BENCH%d", i);
        }
        g.perf_rec_n = n;   /* RAM only (no NVS save) for bench UI tests */
        printf("perfake n=%d (RAM only)\n", n);
        return;
    }
    if (!strcmp(cmd, "perfadd")) {
        char *a = strtok(NULL, " \t");
        int n = a ? atoi(a) : 20;
        if (n < 1) n = 1;
        if (n > 1500) n = 1500;
        perf_sample_t smp[8];
        memset(smp, 0, sizeof(smp));
        for (int i = 0; i < 8; i++) {
            smp[i].t_ms = (uint16_t)(i * 125);
            smp[i].speed10 = (int16_t)(i * 125);
            smp[i].g100 = 120;
        }
        int ok = 0;
        for (int i = 0; i < n; i++) {
            int before = g.perf_rec_n;
            app_perf_record_add(1, 0, 5, 1.0f + (float)(i % 5) * 0.1f,
                                20.0f + (float)i, smp, 8);
            if (g.perf_rec_n > before || g.perf_rec_n == i + 1) ok++;
        }
        printf("perfadd n=%d count=%d store=%d\n", n, g.perf_rec_n, perf_store_count());
        return;
    }
    if (!strcmp(cmd, "simrow")) {
        char *a = strtok(NULL, " \t");
        if (a && !strcmp(a, "off")) { rowing_sim_enable(false, 0, 0, 0); printf("simrow off\n"); return; }
        float spm = a ? (float)atof(a) : 28.0f;
        char *b = strtok(NULL, " \t");
        float ratio = b ? (float)atof(b) : 0.38f;
        char *c = strtok(NULL, " \t");
        float yaw = c ? (float)atof(c) : 35.0f;
        rowing_sim_enable(true, spm, ratio, yaw);
        printf("simrow spm=%.1f ratio=%.2f yaw=%.0f\n", (double)spm, (double)ratio, (double)yaw);
        return;
    }
    if (!strcmp(cmd, "navfake")) {
        char *a = strtok(NULL, " \t");
        if (a && !strcmp(a, "off")) {
            nav_dbg_fake_gps(false, 0, 0, 0);
            printf("navfake off\n");
            return;
        }
        double lat = a ? atof(a) : 31.1574;
        char *b = strtok(NULL, " \t");
        double lon = b ? atof(b) : 121.6259;
        char *c = strtok(NULL, " \t");
        float hdg = c ? (float)atof(c) : 0.0f;
        nav_dbg_fake_gps(true, lat, lon, hdg);
        printf("navfake lat=%.6f lon=%.6f hdg=%.1f\n", lat, lon, (double)hdg);
        return;
    }
    if (!strcmp(cmd, "gpsfake")) {
        char *a = strtok(NULL, " \t");
        if (a && !strcmp(a, "off")) { row_dbg_gps_fake(false, 0, 0, 0, 0, 2); printf("gpsfake off\n"); return; }
        double lat = a ? atof(a) : 31.2;
        char *b = strtok(NULL, " \t");
        double lon = b ? atof(b) : 121.4;
        char *c = strtok(NULL, " \t");
        float kmh = c ? (float)atof(c) : 17.0f;
        char *d = strtok(NULL, " \t");
        float turn = d ? (float)atof(d) : 0.0f;
        row_dbg_gps_fake(true, lat, lon, kmh, turn, 2);
        printf("gpsfake lat=%.6f lon=%.6f kmh=%.1f turn=%.1f\n", lat, lon, (double)kmh, (double)turn);
        return;
    }
    if (!strcmp(cmd, "fix")) {
        char *a = strtok(NULL, " \t");
        int f = a ? atoi(a) : 2;
        row_dbg_gps_fix(f);
        printf("fix %d\n", f);
        return;
    }
    printf("unknown cmd '%s' (try help)\n", cmd);
}

static void dispatch(char *cmd);

static void handle(char *line) {
    snprintf(s_raw_line, sizeof s_raw_line, "%s", line);
    char *cmd = strtok(line, " \t");
    if (!cmd) return;
    char cmdbuf[24];
    snprintf(cmdbuf, sizeof cmdbuf, "%s", cmd);
    dispatch(cmd);
    printf("\n[dbgcon] done %s\n", cmdbuf);
}

void dbgcon_init(void) {
    /* USB Serial/JTAG driver for console input + shot output. If the IDF
     * console already installed it, just switch the VFS to driver mode. */
    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = 1024,
        .rx_buffer_size = 2048,   /* room for 1 KiB raw music-upload chunks */
    };
    esp_err_t e = usb_serial_jtag_driver_install(&cfg);
    if (e == ESP_OK || usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_vfs_use_driver();
    }
    printf("\n[dbgcon] ready (USB Serial/JTAG) — type 'help'\n");
}

void dbgcon_poll(void) {
    if (s_job != JOB_NONE) job_step();
    if (s_hold_btn >= 0 && esp_timer_get_time() >= s_hold_until) {
        input_release((btn_id_t)s_hold_btn);
        s_hold_btn = -1;
    }
    uint8_t buf[64];
    int r;
    while ((r = usb_serial_jtag_read_bytes(buf, sizeof buf, 0)) > 0) {
        for (int i = 0; i < r; i++) {
            char c = (char)buf[i];
            if (c == '\r' || c == '\n') {
                if (s_len) { s_line[s_len] = 0; s_len = 0; handle(s_line); }
            } else if (c == 0x08 || c == 0x7F) {
                if (s_len) s_len--;
            } else if (s_len < DBG_LINE - 1) {
                s_line[s_len++] = c;
            } else {
                s_len = 0;
            }
        }
    }
}

#endif /* ROW_DEBUG */
