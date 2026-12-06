/* dbgcon.c — 串口命令台（UART0），仅台架自测用。
 * 正常固件不编译（需要 -DROW_DEBUG，见 platformio.ini 的 debug 环境）。 */
#ifndef ROW_DEBUG
typedef int dbgcon_unused_t;
#else
#include "dbgcon.h"
#include "app.h"
#include "gfx.h"
#include "theme.h"
#include "rowing.h"
#include "row_store.h"
#include "rowsim.h"
#include "input.h"
#include "gps.h"
#include "race_store.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DBG_LINE 160

static char s_line[DBG_LINE];
static int  s_len;
static int  s_hold_btn = -1;
static int64_t s_hold_until;

static const struct { const char *name; btn_id_t id; } BTNS[] = {
    { "up", BTN_UP }, { "down", BTN_DOWN }, { "left", BTN_LEFT },
    { "right", BTN_RIGHT }, { "push", BTN_PUSH }, { "back", BTN_BACK },
};

static const struct { const char *name; scid_t id; } SCREENS[] = {
    { "home", SC_HOME }, { "sports", SC_SPORTS_MENU }, { "rowing", SC_ROWING_MENU },
    { "train", SC_ROWING_TRAIN }, { "records", SC_ROWING_RECORDS },
    { "detail", SC_ROWING_RECORD_DETAIL }, { "race", SC_RACE_MENU },
    { "mode", SC_MODE_SELECT }, { "newtrack", SC_NEW_TRACK_MARK_START },
    { "settings", SC_SETTINGS }, { "gps", SC_GPS_DEBUG }, { "imu", SC_IMU_DEBUG },
    { "flash", SC_FLASH }, { "perf", SC_PERF }, { "history", SC_HISTORY },
};

static void cmd_help(void) {
    printf("cmds: help | key <up|down|left|right|push|back> | hold <btn> <ms>\n"
           "      goto <home|sports|rowing|train|records|detail|race|mode|newtrack|settings|gps|imu|flash|perf|history>\n"
           "      row | store | recdump <idx> | heap | sys | shot | theme <0|1>\n"
           "      simrow <spm> [ratio] [yaw_deg] | simrow off\n"
           "      gpsfake <lat> <lon> <kmh> [turn_deg_s] | gpsfake off\n"
           "      fix <0|1|2>\n");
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

/* 把当前 framebuffer 以 hex 抓回来（320x240 RGB565 ≈ 307 KB，115200 下约 27s） */
static void cmd_shot(void) {
    const uint16_t *fb = gfx_fb();
    printf("SHOT BEGIN 320 240\n");
    for (int i = 0; i < 320 * 240; i++) {
        printf("%04X", fb[i]);
        if ((i & 15) == 15) printf("\n");
    }
    printf("SHOT END\n");
}

static void cmd_heap(void) {
    printf("HEAP free=%u min=%u psram_free=%u psram_min=%u\n",
           (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    printf("     row_pts n=%d cap=%d  view_pts n=%d view_series n=%d\n",
           g.row_n, g.row_cap, g.row_view_n, g.row_view_n2);
}

static void cmd_sys(void) {
    printf("SYS uptime=%.1fs reset_reason=%d screen=%d panel=%d overlay=%d sel=%d toast='%s'\n",
           (double)esp_timer_get_time() / 1e6, (int)esp_reset_reason(),
           (int)g.cur, g.row_panel, g.overlay_active, g.sel, g.toastMsg);
    gps_state_t *gp = gps_get();
    printf("    gps fix=%d sats=%d hdop=%.1f speed=%.1f lat=%.6f lon=%.6f seq=%u\n",
           gp->fix_type, gp->sats_used, (double)gp->hdop, (double)gp->speed_kmh,
           gp->lat, gp->lon, (unsigned)gp->fix_seq);
    printf("    imu_ok=%d frame_ok=%d boot_ref=(%.3f,%.3f,%.3f)\n",
           g.imu_ok, g.i_frame_ok, (double)g.i_ox, (double)g.i_oy, (double)g.i_oz);
}

static void handle(char *line) {
    char *cmd = strtok(line, " \t");
    if (!cmd) return;
    if (!strcmp(cmd, "help")) { cmd_help(); return; }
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
    if (!strcmp(cmd, "store")) { cmd_store(); return; }
    if (!strcmp(cmd, "heap")) { cmd_heap(); return; }
    if (!strcmp(cmd, "shot")) { cmd_shot(); return; }
    if (!strcmp(cmd, "theme")) {
        char *a = strtok(NULL, " \t");
        g.theme_light = (a && atoi(a)) ? 1 : 0;
        theme_set(g.theme_light);
        printf("theme %d\n", g.theme_light);
        return;
    }
    if (!strcmp(cmd, "recdump")) {
        char *a = strtok(NULL, " \t");
        cmd_recdump(a ? atoi(a) : 0);
        return;
    }
    if (!strcmp(cmd, "sys")) { cmd_sys(); return; }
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

void dbgcon_init(void) {
    /* 读 UART0 需要驱动；如果控制台已经装了驱动就忽略错误 */
    uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0);
    printf("\n[dbgcon] ready — type 'help'\n");
}

void dbgcon_poll(void) {
    if (s_hold_btn >= 0 && esp_timer_get_time() >= s_hold_until) {
        input_release((btn_id_t)s_hold_btn);
        s_hold_btn = -1;
    }
    uint8_t c;
    while (uart_read_bytes(UART_NUM_0, &c, 1, 0) == 1) {
        if (c == '\r' || c == '\n') {
            if (s_len) { s_line[s_len] = 0; s_len = 0; handle(s_line); }
        } else if (c == 0x08 || c == 0x7F) {
            if (s_len) s_len--;
        } else if (s_len < DBG_LINE - 1) {
            s_line[s_len++] = (char)c;
        } else {
            s_len = 0;
        }
    }
}

#endif /* ROW_DEBUG */
