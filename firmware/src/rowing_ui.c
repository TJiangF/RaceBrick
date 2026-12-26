/* rowing_ui.c — Sports / Rowing 菜单 + 赛艇训练（4 页）+ 训练记录查询
 *
 * 训练页（6.0 旋转编码器 UP/DOWN 切换子页，HOME+旋转 左右兼容）：
 *   0 轨迹页  北朝上、当前点居中、自动缩放；顶部显示训练时间与桨频
 *   1 方向页  俯视船形（船头朝上），按"当前前进方向 vs 过去 10m 轨迹方向"的
 *             偏差 ×3 旋转，±30° 封顶
 *   2 数据页  当前桨频（最大字号）+ 距离 / 时间 / 平均桨频 / 速度 / 最高速度
 *   3 出力页  上一桨出力曲线（IMU 解算）+ 14 段 LED 出力条
 *
 * 起止：PUSH 立即开始；长按 PUSH 1s 结束 → 弹窗 SAVE / DISCARD。
 * 3D fix：没有 3D fix 时弹窗询问是否不记录卫星轨迹，选择"不记录"也照常开始。
 */
#include "app.h"
#include "rowing.h"
#include "row_store.h"
#include "gfx.h"
#include "theme.h"
#include "i18n.h"
#include "util.h"
#include "gps.h"
#include "geo.h"
#include "ws2812.h"
#include "home_logos.h"
#include "f1_home_logos.h"
#include "sport_logos.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>

#define CW UI_W
#define CH UI_H
#define HINT_Y (CH - 30)
/* Right edge for top-row text, clear of the app's battery/WiFi pill. */
/* Right edge for top-row text, clear of the 4G + battery/WiFi pills. */
#define TOP_R (app_top_chrome_left() - 5)
#define ROW_HOLD_MS       1000.0f
#define ROW_SAMPLE_US     100000LL      /* 10 Hz 落盘 */
#define ROW_TRACK_MIN_M   2.0f          /* 轨迹点最小间距 */
#define ROW_VIEW_PTS      1200          /* 详情页轨迹点数上限 */
#define ROW_VIEW_SERIES   600           /* 详情页曲线点数上限 */

static const char *TAG = "rowui";

/* ---------- 本地 UI 基础件（与 screens.c 的同名件保持一致） ---------- */
static bool f1_ui(void) { return g.ui_style != 0; }
static void title_c(const char *s, int y) {
    int scale = UI_W > 320 ? 2 : 1;
    int tw = gfx_text_w(s, scale);
    int cx = CW / 2;
    int safe_r = app_top_chrome_left() - 6;
    if (cx + tw / 2 > safe_r) cx = safe_r - tw / 2;
    if (cx - tw / 2 < 4) cx = 4 + tw / 2;
    gfx_text_center(cx, y, s, PAL.white, scale);
}
static void hint_c(const char *s, int y) { gfx_text_center(CW / 2, y, s, PAL.dim, 1); }
static void fit_text_width(char *out, int cap, const char *src, int max_w, int scale) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (!src) return;
    int n = 0;
    const char *p = src;
    while (*p) {
        int cl = 1;
        unsigned char c = (unsigned char)*p;
        if (c >= 0xF0) cl = 4;
        else if (c >= 0xE0) cl = 3;
        else if (c >= 0xC0) cl = 2;
        if (n + cl >= cap) break;
        char tmp[48];
        memcpy(tmp, out, (size_t)n);
        memcpy(tmp + n, p, (size_t)cl);
        tmp[n + cl] = 0;
        if (gfx_text_w(tmp, scale) > max_w) break;
        memcpy(out + n, p, (size_t)cl);
        n += cl;
        out[n] = 0;
        p += cl;
    }
}
static void panel_box(int x, int y, int w, int h, bool sel) {
    gfx_pxbox(x, y, w, h, sel ? PAL.cyan : PAL.line, 1, sel ? PAL.seltint : PAL.panel);
}
static int nav_dir(const event_t *ev) {
    if (ev->type != EV_PRESS && ev->type != EV_LONG && ev->type != EV_REPEAT) return 0;
    if (ev->button == BTN_UP) return -1;
    if (ev->button == BTN_DOWN) return 1;
    return 0;
}
static int lr_dir(const event_t *ev) {
    if (ev->type != EV_PRESS && ev->type != EV_LONG && ev->type != EV_REPEAT) return 0;
    if (ev->button == BTN_LEFT) return -1;
    if (ev->button == BTN_RIGHT) return 1;
    return 0;
}
static void windowed(int len, int sel, int K, int *start, int *end) {
    if (len <= K) { *start = 0; *end = len; return; }
    int st = sel - K / 2;
    if (st < 0) st = 0;
    if (st > len - K) st = len - K;
    *start = st; *end = st + K;
}
static uint16_t f1_dark(uint16_t c, int pct) {
    int r = (c >> 11) & 0x1f, gg = (c >> 5) & 0x3f, b = c & 0x1f;
    r = r * pct / 100; gg = gg * pct / 100; b = b * pct / 100;
    return (uint16_t)((r << 11) | (gg << 5) | b);
}
static uint16_t f1_selected(uint16_t c) {
    int r = (c >> 11) & 0x1f, gg = (c >> 5) & 0x3f, b = c & 0x1f;
    int pr = (PAL.panel >> 11) & 0x1f, pg = (PAL.panel >> 5) & 0x3f, pb = PAL.panel & 0x1f;
    r = (r * 55 + 31 * 15 + pr * 30) / 100;
    gg = (gg * 55 + 63 * 15 + pg * 30) / 100;
    b = (b * 55 + 31 * 15 + pb * 30) / 100;
    return (uint16_t)((r << 11) | (gg << 5) | b);
}
static void f1_panel(int x, int y, int w, int h, bool on, uint16_t accent) {
    if (on) {
        gfx_fill(x + 5, y + 6, w, h, f1_dark(accent, 18));
        gfx_fill(x + 2, y + 3, w, h, f1_dark(accent, 8));
    }
    gfx_fill(x, y, w, h, on ? f1_selected(accent) : PAL.panel);
    gfx_rect(x, y, w, h, on ? accent : PAL.line);
    if (on) gfx_rect(x + 1, y + 1, w - 2, h - 2, accent);
    gfx_fill(x, y, 4, h, accent);
    gfx_fill(x + 4, y, w - 4, on ? 3 : 2, on ? PAL.white : PAL.line2);
    for (int i = 0; i < 7; i++) gfx_hline(x + w - 8 + i, y + i, 8 - i, PAL.stage);
}

static void draw_sport_icon(int x, int y, int which);
static void draw_sport_icon_rect(int x, int y, int which, int dw, int dh);
static void draw_racing_icon_rect(int x, int y, int dw, int dh);

/* 条目下方小字：浅色主题下 PAL.dim 几乎看不见，改成黑色；深色主题用高对比白 */
static uint16_t row_sub_color(bool on) {
    if (on) return RGB565(0, 0, 0);          /* 选中态底色是 accent 浅色洗色 */
    return theme_is_light() ? RGB565(0, 0, 0) : PAL.white;
}

/* Home menu order: 0 SPORTS, 1 NAVIGATION, 2 MEDIA, 3 SETTINGS.
 * HOME_LOGOS/F1_HOME_LOGOS: [0]=race flag (used by Sports RACING),
 * [1]=nav, [2]=media, [3]=set. */
/* 主页/菜单图标统一在这里绘制：数据只在本编译单元出现一次，
 * 避免 home_logos.h / f1_home_logos.h / sport_logos.h 被多个 .c 重复包含。
 * 保持原像素/矢量图稿，按目标逻辑尺寸最近邻缩放（480x320 再整体放大）。 */
void row_ui_draw_home_icon_rect(int x, int y, int idx, int dw, int dh) {
    if (idx < 0 || idx > 3) return;
    if (idx == 0) { draw_sport_icon_rect(x, y, 0, dw, dh); return; }
    if (f1_ui()) {
        const f1_logo_t *l = &F1_HOME_LOGOS[idx];
        gfx_blit_indexed_rect(x, y, l->idx, l->pal,
                              F1_LOGO_SIZE, F1_LOGO_SIZE, F1_LOGO_SIZE, dw, dh);
    } else {
        const home_logo_t *l = &HOME_LOGOS[idx];
        gfx_blit_indexed_rect(x, y, l->idx, l->pal, 64, 64, 64, dw, dh);
    }
}

void row_ui_draw_home_icon(int x, int y, int idx) {
    if (idx < 0 || idx > 3) return;
    if (idx == 0) { draw_sport_icon(x, y, 0); return; }
    if (f1_ui()) {
        const f1_logo_t *l = &F1_HOME_LOGOS[idx];
        gfx_blit_indexed(x, y, l->idx, l->pal, F1_LOGO_SIZE, F1_LOGO_SIZE, F1_LOGO_SIZE);
    } else {
        const home_logo_t *l = &HOME_LOGOS[idx];
        gfx_blit_indexed(x, y, l->idx, l->pal, 64, 64, 64);
    }
}

/* 图标：0 = SPORTS, 1 = ROWING；Racing 沿用现有赛旗 */
static void draw_sport_icon_rect(int x, int y, int which, int dw, int dh) {
    if (dw <= 0 || dh <= 0) return;
    if (f1_ui()) {
        const sport_logo_t *l = &SPORT_F1_LOGOS[which];
        gfx_blit_indexed_rect(x, y, l->idx, l->pal,
                              SPORT_F1_SIZE, SPORT_F1_SIZE, SPORT_F1_SIZE, dw, dh);
    } else {
        const sport_logo_t *l = &SPORT_PX_LOGOS[which];
        gfx_blit_indexed_rect(x, y, l->idx, l->pal,
                              SPORT_PX_SIZE, SPORT_PX_SIZE, SPORT_PX_SIZE, dw, dh);
    }
}
static void draw_sport_icon(int x, int y, int which) {
    if (f1_ui()) {
        const sport_logo_t *l = &SPORT_F1_LOGOS[which];
        gfx_blit_indexed(x, y, l->idx, l->pal, SPORT_F1_SIZE, SPORT_F1_SIZE, SPORT_F1_SIZE);
    } else {
        const sport_logo_t *l = &SPORT_PX_LOGOS[which];
        gfx_blit_indexed(x, y, l->idx, l->pal, SPORT_PX_SIZE, SPORT_PX_SIZE, SPORT_PX_SIZE);
    }
}
static void draw_racing_icon_rect(int x, int y, int dw, int dh) {
    if (dw <= 0 || dh <= 0) return;
    if (f1_ui()) {
        const f1_logo_t *l = &F1_HOME_LOGOS[0];
        gfx_blit_indexed_rect(x, y, l->idx, l->pal,
                              F1_LOGO_SIZE, F1_LOGO_SIZE, F1_LOGO_SIZE, dw, dh);
    } else {
        const home_logo_t *l = &HOME_LOGOS[0];
        gfx_blit_indexed_rect(x, y, l->idx, l->pal, 64, 64, 64, dw, dh);
    }
}
static void draw_racing_icon(int x, int y) {
    draw_racing_icon_rect(x, y, f1_ui() ? F1_LOGO_SIZE : 64, f1_ui() ? F1_LOGO_SIZE : 64);
}

/* ================= Sports 菜单 ================= */
/* Two enlarged cards: RACING (race menu) on top, ROWING (training/records)
 * below. sel0 = RACING, sel1 = ROWING (PUSH mappings match). */
static void render_sports_menu(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    if (f1_ui()) {
        gfx_fill(0, 0, CW, 4, PAL.cyan);
        gfx_text(8, 8, "SPORTS", PAL.white, 2);
    } else {
        title_c("SPORTS", 6);
    }
    static const char *items[2] = {"RACING", "ROWING"};
    static const char *subs[2] = {"RACE / LOG / TRACKS", "TRAINING / RECORDS"};
    static const uint16_t acc[2] = {RGB565(0xe1, 0x06, 0x00), RGB565(0x27, 0xf4, 0xd2)};
    const int margin = 14, gap = 6;
    const int top = f1_ui() ? 34 : 30;
    const int bottom = HINT_Y - 2;
    const int h = (bottom - top - gap) / 2;
    const int w = CW - margin * 2;
    for (int i = 0; i < 2; i++) {
        int x = margin, y = top + i * (h + gap);
        int ph = h;
        bool on = (g.sel == i);
        int isz = ph - 20;
        if (isz < 40) isz = 40;
        if (isz > 80) isz = 80;
        int tx = x + 14 + isz + 18;
        int ny = y + (ph - 46) / 2;
        if (f1_ui()) {
            f1_panel(x, y, w, ph, on, acc[i]);
            if (i == 0) draw_racing_icon_rect(x + 14, y + (ph - isz) / 2, isz, isz);
            else draw_sport_icon_rect(x + 14, y + (ph - isz) / 2, 1, isz, isz);
            gfx_text(tx, ny, items[i], on ? PAL.white : PAL.text, 3);
            gfx_text(tx, ny + 33, subs[i], row_sub_color(on), 1);
        } else {
            panel_box(x, y, w, ph, on);
            if (on) {
                gfx_fill(x + 3, y + 3, 4, ph - 6, PAL.cyan);
                gfx_fill(x + 3, y + 3, w - 6, 3, PAL.cyan);
            }
            if (i == 0) draw_racing_icon_rect(x + 14, y + (ph - isz) / 2, isz, isz);
            else draw_sport_icon_rect(x + 14, y + (ph - isz) / 2, 1, isz, isz);
            gfx_text(tx, ny, items[i], on ? PAL.cyan : PAL.white, 3);
            gfx_text(tx, ny + 33, subs[i], row_sub_color(on), 1);
        }
    }
    hint_c("ROTATE SELECT - PUSH OPEN - BACK", HINT_Y);
}

/* ================= 赛艇菜单 ================= */
static void render_rowing_menu(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("ROWING", 6);
    char sub[40];
    snprintf(sub, sizeof sub, "%d %s", g.row_rec_n, i18n_tr("RECORDS"));
    static const char *items[2] = {"ROWING TRAINING", "TRAINING RECORDS"};
    const char *subs[2] = {"GPS + IMU RECORDING", sub};
    const int h = (HINT_Y - 6 - 50) / 2;
    int y = 50;
    for (int i = 0; i < 2; i++) {
        bool on = (g.sel == i);
        int ph = h - 6;
        int ty = y + (ph - 34) / 2;
        panel_box(18, y, CW - 36, ph, on);
        gfx_text(30, ty, items[i], on ? PAL.cyan : PAL.text, 2);
        gfx_text(30, ty + 21, subs[i], PAL.dim, 0);
        y += h;
    }
    hint_c("ROTATE SELECT - PUSH OPEN - BACK", HINT_Y);
}

/* ---------- 台架自测：伪造 GPS（仅 ROW_DEBUG 构建） ---------- */
#ifdef ROW_DEBUG
static bool   s_fk_on;
static double s_fk_lat, s_fk_lon;
static float  s_fk_kmh, s_fk_turn, s_fk_hdg;
static int    s_fk_fix = 2;
static uint32_t s_fk_seq;
static gps_state_t s_fk;

void row_dbg_gps_fake(bool on, double lat, double lon, float kmh, float turn_deg_s, int fix) {
    s_fk_on = on;
    if (on) {
        s_fk_lat = lat; s_fk_lon = lon;
        s_fk_kmh = kmh; s_fk_turn = turn_deg_s;
        s_fk_hdg = 0.0f;
        s_fk_fix = fix;
        s_fk_seq = 0;
    }
}
void row_dbg_gps_fix(int fix) { s_fk_fix = fix; }
#endif

static gps_state_t *row_gps(float dt);
static gps_state_t *row_gps(float dt) {
    gps_state_t *real = gps_get();
#ifdef ROW_DEBUG
    if (!s_fk_on) return real;
    float v = s_fk_kmh / 3.6f;
    s_fk_hdg += s_fk_turn * 0.017453292f * dt;
    float vn = v * cosf(s_fk_hdg), ve = v * sinf(s_fk_hdg);
    s_fk_lat += (double)(vn * dt) / 111320.0;
    s_fk_lon += (double)(ve * dt) / (111320.0 * cosf((float)(s_fk_lat * 0.017453292f)));
    s_fk = *real;
    s_fk.fix_type = s_fk_fix;
    s_fk.has_pos = s_fk_fix >= 1;
    s_fk.lat = s_fk_lat; s_fk.lon = s_fk_lon;
    s_fk.speed_kmh = s_fk_kmh;
    s_fk.fix_seq = ++s_fk_seq;
    s_fk.fix_time_valid = true;
    s_fk.sats_used = 12; s_fk.hdop = 0.8f;
    return &s_fk;
#else
    (void)dt;
    return real;
#endif
}

/* ================= 训练：状态与记录 ================= */
static bool row_reserve(int need) {
    if (need <= g.row_cap) return true;
    int cap = g.row_cap > 0 ? g.row_cap : 4096;
    while (cap < need) {
        if (cap > 200000) { cap = 200000; break; }
        cap *= 2;
    }
    if (need > cap) return false;
    pt_t *p = (pt_t *)heap_caps_malloc(sizeof(pt_t) * (size_t)cap,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    if (g.row_pts && g.row_n > 0) memcpy(p, g.row_pts, sizeof(pt_t) * (size_t)g.row_n);
    free(g.row_pts);
    g.row_pts = p;
    g.row_cap = cap;
    return true;
}

static void row_reset(void) {
    g.row_state = 0;
    g.row_time = 0; g.row_dist = 0;
    g.row_speed = 0; g.row_max_speed = 0;
    g.row_spm = 0; g.row_max_spm = 0; g.row_avg_spm = 0;
    g.row_spm_sum = 0; g.row_spm_n = 0;
    g.row_strokes = 0;
    g.row_n = 0; g.row_has_ref = false;
    g.row_dev = 0; g.row_dev_s = 0; g.row_dev_ok = false;
    g.row_force_pct = 0; g.row_peak_pct = 0;
    g.row_curve_ok = false;
    g.row_fix_ok = 0; g.row_fix_all = 0;
    g.row_exit_locked = false;
    g.row_last_fix_seq = 0;
    g.row_last_fix_us = 0;
    memset(g.row_curve, 0, sizeof(g.row_curve));
}

static int s_row_pending_gps;
static void row_begin(bool with_gps);
static void cb_row_del_oldest_yes(void) {
    if (row_store_delete_oldest()) {
        g.row_rec_n = row_store_count();
        row_begin(s_row_pending_gps != 0);
    } else {
        app_toast("NO RECORD TO DELETE");
    }
}
static void cb_row_del_oldest_no(void) { app_toast("STORAGE FULL"); }

static void row_begin(bool with_gps) {
    row_reset();
    g.row_gps = with_gps;
    row_reset();   /* keep deterministic state before checking storage */
    char name[32];
    snprintf(name, sizeof name, "ROW %02d", row_store_count() + 1);
    if (!row_store_begin(name, (uint32_t)time(NULL), with_gps)) {
        s_row_pending_gps = with_gps ? 1 : 0;
        app_toast("STORAGE FULL");
        app_push_confirm("STORAGE FULL\nDELETE OLDEST RECORD?", "DELETE", "CANCEL",
                         cb_row_del_oldest_yes, cb_row_del_oldest_no);
        return;
    }
    g.row_state = 1;
    g.row_t0_us = esp_timer_get_time();
    g.row_next_sample_us = g.row_t0_us;
    g.row_stroke_seq = 0;
    rowing_reset_stats();
    g.row_saved_once = false;
    app_toast(with_gps ? "TRAINING START" : "TRAINING START - NO GPS");
}

static void cb_row_start_nogps(void) { row_begin(false); }
static void cb_row_start_stay(void) { /* 留在待命页 */ }

static void row_finish(bool save) {
    if (g.row_state != 1) return;
    g.row_state = 0;
    if (save) {
        float avg_spd = g.row_time > 1.0f ? g.row_dist / g.row_time : 0.0f;
        uint32_t dur = (uint32_t)(g.row_time * 1000.0f);
        if (row_store_end(g.row_dist, g.row_avg_spm, g.row_max_spm,
                          avg_spd, g.row_max_speed, dur)) {
            g.row_rec_n = row_store_count();
            app_toast("TRAINING SAVED");
            g.row_saved_once = true;
        } else {
            app_toast("SAVE FAILED");
        }
    } else {
        row_store_abort();
        app_toast("DISCARDED");
    }
    rowing_reset_stats();
    row_reset();
}

static void cb_row_save_yes(void) { row_finish(true); app_go(SC_ROWING_MENU, 1); }
static void cb_row_save_no(void) { row_finish(false); app_go(SC_ROWING_MENU, 1); }
static void cb_row_del_pending_yes(void) {
    if (row_store_delete_oldest()) {
        if (row_store_recover_pending()) app_toast("SAVED");
    }
    g.row_rec_n = row_store_count();
}
static void cb_row_del_pending_no(void) { app_toast("NOT SAVED"); }

static void row_finish_prompt(void) {
    char q[64];
    snprintf(q, sizeof q, "SAVE TRAINING?\n%.0f M  %s",
             (double)g.row_dist, i18n_tr("KEEP THIS RECORD"));
    app_push_confirm(q, "SAVE", "DISCARD", cb_row_save_yes, cb_row_save_no);
}

/* 方向偏差：当前前进方向 vs 过去 10m 轨迹方向（+ = 偏左） */
static void row_update_deviation(void) {
    if (g.row_n < 4) { g.row_dev_ok = false; return; }
    /* 往回累计 10m，取"10m 前 → 2m 前"的方向作为参考 */
    int i_cur = g.row_n - 1;
    int i_ref_end = i_cur;
    float acc = 0.0f;
    int i = i_cur;
    while (i > 0 && acc < 2.0f) {
        acc += hypotf(g.row_pts[i].x - g.row_pts[i - 1].x, g.row_pts[i].y - g.row_pts[i - 1].y);
        i--;
    }
    i_ref_end = i;
    while (i > 0 && acc < 10.0f) {
        acc += hypotf(g.row_pts[i].x - g.row_pts[i - 1].x, g.row_pts[i].y - g.row_pts[i - 1].y);
        i--;
    }
    int i_ref_start = i;
    if (i_ref_end - i_ref_start < 1 || i_cur - i_ref_end < 1) { g.row_dev_ok = false; return; }
    float rx = g.row_pts[i_ref_end].x - g.row_pts[i_ref_start].x;
    float ry = g.row_pts[i_ref_end].y - g.row_pts[i_ref_start].y;
    float cx = g.row_pts[i_cur].x - g.row_pts[i_ref_end].x;
    float cy = g.row_pts[i_cur].y - g.row_pts[i_ref_end].y;
    if (hypotf(rx, ry) < 1.0f || hypotf(cx, cy) < 0.5f) { g.row_dev_ok = false; return; }
    float d = atan2f(cy, cx) - atan2f(ry, rx);
    while (d > (float)M_PI) d -= 2.0f * (float)M_PI;
    while (d < -(float)M_PI) d += 2.0f * (float)M_PI;
    g.row_dev = d;
    g.row_dev_ok = true;
}

static void row_update(float dt) {
    gps_state_t *gp = row_gps(dt);
    rowing_live_t rl;
    rowing_get(&rl);
    /* IMU 实时量：待命时也更新，方便岸边检查 */
    g.row_force_pct = rl.force_pct;
    g.row_spm = rl.spm;
    if (rl.last.valid && rl.stroke_seq != g.row_stroke_seq) {
        g.row_stroke_seq = rl.stroke_seq;
        g.row_peak_pct = rl.last.peak_pct;
        memcpy(g.row_curve, rl.last.curve, sizeof(g.row_curve));
        g.row_curve_ok = true;
        if (g.row_state == 1) {
            g.row_strokes++;
            if (rl.last.spm > 0.5f) {
                g.row_spm_sum += rl.last.spm;
                g.row_spm_n++;
                g.row_avg_spm = g.row_spm_sum / (float)g.row_spm_n;
                if (rl.last.spm > g.row_max_spm) g.row_max_spm = rl.last.spm;
            }
            /* 记录的是该桨 catch 的时刻：检测到"完成一桨"时已经过去一个周期 */
            uint32_t now_ms = (uint32_t)((esp_timer_get_time() - g.row_t0_us) / 1000);
            uint32_t per_ms = (uint32_t)(rl.last.period * 1000.0f);
            uint32_t tms = now_ms > per_ms ? now_ms - per_ms : 0;
            row_store_stroke(tms, (uint16_t)per_ms,
                             (uint16_t)(rl.last.drive_s * 1000.0f),
                             rl.last.peak_pct, rl.last.check, rl.last.peak,
                             rl.last.curve);
        }
    }
    /* GPS 速度喂给判向 */
    if (gp->has_pos && gp->fix_type >= 2) rowing_feed_gps_speed(gp->speed_kmh / 3.6f);

    if (g.row_state != 1) return;
    int64_t now = esp_timer_get_time();
    g.row_time = (float)(now - g.row_t0_us) / 1e6f;

    if (g.row_gps && gp->has_pos) {
        bool new_fix = gp->fix_seq && gp->fix_seq != g.row_last_fix_seq;
        if (new_fix) {
            float dtf = g.row_last_fix_us > 0
                ? (float)(now - g.row_last_fix_us) / 1e6f : 0.0f;
            if (dtf > 1.0f) dtf = 1.0f;
            g.row_last_fix_seq = gp->fix_seq;
            g.row_last_fix_us = now;
            g.row_fix_all++;
            if (gp->fix_type >= 2) {
                g.row_fix_ok++;
                float v = gp->speed_kmh / 3.6f;
                g.row_speed = v;
                if (v > g.row_max_speed) g.row_max_speed = v;
                g.row_dist += v * dtf;          /* 多普勒速度积分，比位置差分稳 */
            } else {
                g.row_speed = 0.0f;
            }
        }
        if (!g.row_has_ref) {
            g.row_has_ref = true;
            g.row_lat0 = gp->lat; g.row_lon0 = gp->lon;
            g.row_last = (pt_t){0, 0};
            if (row_reserve(1)) g.row_pts[g.row_n++] = (pt_t){0, 0};
        } else {
            geo_ref_t r = { g.row_lat0, g.row_lon0 };
            float mx, my;
            geo_meters(&r, gp->lat, gp->lon, &mx, &my);
            float d = hypotf(mx - g.row_last.x, my - g.row_last.y);
            if (d >= ROW_TRACK_MIN_M && row_reserve(g.row_n + 1)) {
                g.row_pts[g.row_n++] = (pt_t){mx, my};
                g.row_last = (pt_t){mx, my};
                row_update_deviation();
            }
        }
    }
    if (g.row_dev_ok) {
        float k = 1.0f - expf(-dt * 4.0f);
        g.row_dev_s += (g.row_dev - g.row_dev_s) * k;
    } else {
        g.row_dev_s *= 0.9f;
    }

    /* 10Hz 时间对齐落盘 */
    if (now >= g.row_next_sample_us) {
        g.row_next_sample_us += ROW_SAMPLE_US;
        if (g.row_next_sample_us < now - 500000LL) g.row_next_sample_us = now + ROW_SAMPLE_US;
        uint32_t tms = (uint32_t)((now - g.row_t0_us) / 1000);
        double la = g.row_has_ref ? gp->lat : 0.0;
        double lo = g.row_has_ref ? gp->lon : 0.0;
        bool fix3d = gp->has_pos && gp->fix_type >= 2;
        uint8_t spm = (uint8_t)(g.row_spm > 0.5f ? (g.row_spm > 255.0f ? 255 : (int)(g.row_spm + 0.5f)) : 0);
        uint8_t fp = (uint8_t)(g.row_force_pct > 100.0f ? 100 : (int)(g.row_force_pct + 0.5f));
        row_store_sample(tms, la, lo, g.row_speed, spm, fp, fix3d);
    }

    /* 池/暂存写满 → 停止录制、保存已录部分并提示用户处理 */
    if (row_store_stream_full()) {
        app_toast("STORAGE FULL - SAVING");
        row_finish(true);
        if (row_store_has_pending()) {
            app_push_confirm("STORAGE FULL\nDELETE OLDEST RECORD?", "DELETE", "CANCEL",
                             cb_row_del_pending_yes, cb_row_del_pending_no);
        }
        app_go(SC_ROWING_MENU, 1);
        return;
    }
    /* 长按 PUSH 结束 */
    if (!g.row_exit_locked) {
        if (input_is_down(BTN_PUSH) && input_held_ms(BTN_PUSH) >= ROW_HOLD_MS) {
            g.row_exit_locked = true;
            row_finish_prompt();
        }
    } else if (!input_is_down(BTN_PUSH)) {
        g.row_exit_locked = false;
    }
}

/* ================= 训练页渲染 ================= */
static void row_fmt_pace(char *out, int cap, float v_ms) {
    if (v_ms < 0.3f) { snprintf(out, (size_t)cap, "--:--"); return; }
    float s = 500.0f / v_ms;
    int m = (int)(s / 60.0f);
    float r = s - (float)m * 60.0f;
    snprintf(out, (size_t)cap, "%d:%04.1f", m, (double)r);
}
static void row_fmt_clock(char *out, int cap, float t) {
    int tt = (int)t;
    snprintf(out, (size_t)cap, "%02d:%02d", tt / 60, tt % 60);
}

/* ---------- 方向页：POV 透视船体 ----------
 * 相机在桨手眼睛位置（略靠后 0.55m，让桨架和桨进得了画面），沿"过去 10m
 * 参考方向"看；船体按偏差旋转，所以船尾尖会在画面上左右摆。
 * 偏差 ×3 放大；POV 下 30° 会把桨甩出画面，所以封顶 20°。 */
#define POV_CX     (CW / 2)
#define POV_HZ     (CH * 31 / 100)
#define POV_BOT    (CH - 78)      /* bottom of the first-person viewport */
#define POV_FOC    105.0f
#define POV_CAMX  (-0.55f)
#define POV_DECK  (-0.72f)
#define POV_WATER (-0.95f)
#define POV_GAIN   3.0f
#define POV_MAXROT (20.0f * (float)M_PI / 180.0f)
#define POV_HN     14

typedef struct { float x, y, z; } p3_t;

static void pov_proj(const p3_t *p, float yaw, int *sx, int *sy) {
    float c = cosf(yaw), s = sinf(yaw);
    float bx = p->x - POV_CAMX;
    float wx = bx * c - p->y * s, wy = bx * s + p->y * c;
    if (wx < 0.12f) wx = 0.12f;              /* 裁掉相机后方 */
    *sx = POV_CX + (int)lroundf(POV_FOC * wy / wx);
    *sy = POV_HZ - (int)lroundf(POV_FOC * p->z / wx);
}
static void pov_line(const p3_t *a, const p3_t *b, float yaw, uint16_t c) {
    int x0, y0, x1, y1;
    pov_proj(a, yaw, &x0, &y0); pov_proj(b, yaw, &x1, &y1);
    gfx_line(x0, y0, x1, y1, c);
}
static void pov_thick(const p3_t *a, const p3_t *b, float yaw, uint16_t c, int w) {
    int x0, y0, x1, y1;
    pov_proj(a, yaw, &x0, &y0); pov_proj(b, yaw, &x1, &y1);
    for (int k = -w / 2; k <= w / 2; k++) {
        gfx_line(x0 + k, y0, x1 + k, y1, c);
        gfx_line(x0, y0 + k, x1, y1 + k, c);
    }
}
static void pov_poly(const p3_t *pts, int n, float yaw, uint16_t c) {
    int xs[40], ys[40];
    if (n > 40) n = 40;
    for (int i = 0; i < n; i++) pov_proj(&pts[i], yaw, &xs[i], &ys[i]);
    gfx_poly_fill(xs, ys, n, c);
}
static float pov_hull_w(float x) {
    if (x <= 0.10f) return 0.42f;
    float t = (x - 0.10f) / 2.80f;
    if (t > 1.0f) t = 1.0f;
    return 0.42f * (1.0f - powf(t, 1.5f));
}
static void pov_hull_pts(p3_t *gl, p3_t *gr, p3_t *wl, p3_t *wr) {
    for (int i = 0; i < POV_HN; i++) {
        float x = 0.10f + 2.80f * (float)i / (float)(POV_HN - 1);
        float w = pov_hull_w(x);
        gl[i] = (p3_t){x, -w, POV_DECK};
        gr[i] = (p3_t){x,  w, POV_DECK};
        wl[i] = (p3_t){x, -w * 0.90f, POV_WATER};
        wr[i] = (p3_t){x,  w * 0.90f, POV_WATER};
    }
}
/* 水面/船体配色跟随主题 */
static void pov_colors(uint16_t *water, uint16_t *water2, uint16_t *grid,
                       uint16_t *cockpit, uint16_t *deck, uint16_t *hullside,
                       uint16_t *gunwale) {
    if (theme_is_light()) {
        *water    = RGB565(0xd8, 0xe6, 0xf2);
        *water2   = RGB565(0xc4, 0xda, 0xec);
        *grid     = RGB565(0xb6, 0xcc, 0xe0);
        *cockpit  = RGB565(0x3a, 0x42, 0x50);
        *deck     = RGB565(0xf2, 0xf4, 0xf7);
        *hullside = RGB565(0xc2, 0xca, 0xd6);
        *gunwale  = RGB565(0x2b, 0x32, 0x3c);
    } else {
        *water    = RGB565(0x0f, 0x1e, 0x2a);
        *water2   = RGB565(0x18, 0x2e, 0x40);
        *grid     = RGB565(0x1b, 0x2a, 0x38);
        *cockpit  = RGB565(0x16, 0x18, 0x1e);
        *deck     = RGB565(0x5a, 0x66, 0x78);
        *hullside = RGB565(0x36, 0x3e, 0x4c);
        *gunwale  = RGB565(0xa8, 0xb2, 0xc2);
    }
}
static void row_pov_water(float yaw, uint16_t water, uint16_t water2, uint16_t grid) {
    gfx_fill(0, POV_HZ + 1, CW, POV_BOT - POV_HZ, water);
    gfx_fill(0, POV_HZ + 1, CW, 10, water2);           /* 远处亮一点 */
    static const float ds[] = {1.2f, 1.8f, 2.8f, 4.4f, 7.0f};
    for (unsigned i = 0; i < sizeof(ds) / sizeof(ds[0]); i++) {
        int y = POV_HZ - (int)lroundf(POV_FOC * POV_WATER / ds[i]);
        if (y < POV_BOT - 1) gfx_hline(0, y, CW, grid);
    }
    int vx = POV_CX + (int)lroundf(POV_FOC * tanf(yaw));
    for (int k = -6; k <= 6; k++)
        gfx_line(POV_CX + k * 48, POV_BOT - 1, vx + k * 4, POV_HZ + 2, grid);
    gfx_hline(0, POV_HZ, CW, PAL.line);
}
static void row_pov_oars(float yaw, uint16_t gunwale, uint16_t oar) {
    for (int sg = -1; sg <= 1; sg += 2) {
        p3_t lock = {0.55f, sg * 0.95f, -0.42f};
        p3_t tip  = {0.75f, sg * 1.75f, -0.88f};
        p3_t g1 = {0.75f, sg * pov_hull_w(0.75f), POV_DECK};
        p3_t g2 = {0.35f, sg * pov_hull_w(0.35f), POV_DECK};
        pov_line(&g1, &lock, yaw, gunwale);            /* 桨架：三角形两根支撑 */
        pov_line(&g2, &lock, yaw, gunwale);
        pov_thick(&lock, &tip, yaw, oar, 2);           /* 桨杆 */
        p3_t q[4] = { {0.68f, sg * 1.55f, -0.80f}, {0.84f, sg * 1.66f, -0.86f},
                      {0.80f, sg * 1.92f, -0.92f}, {0.64f, sg * 1.80f, -0.86f} };
        pov_poly(q, 4, yaw, oar);                      /* 桨叶 */
        int lx, ly;
        pov_proj(&lock, yaw, &lx, &ly);
        gfx_disc(lx, ly, 2, PAL.white);                /* 桨架销 */
    }
}
static void row_pov_hull(float yaw, uint16_t cockpit, uint16_t deck,
                         uint16_t hullside, uint16_t gunwale) {
    p3_t gl[POV_HN], gr[POV_HN], wl[POV_HN], wr[POV_HN], t[2 * POV_HN];
    pov_hull_pts(gl, gr, wl, wr);
    for (int i = 0; i < POV_HN; i++) { t[i] = gl[i]; t[2 * POV_HN - 1 - i] = wl[i]; }
    pov_poly(t, 2 * POV_HN, yaw, hullside);
    for (int i = 0; i < POV_HN; i++) { t[i] = gr[i]; t[2 * POV_HN - 1 - i] = wr[i]; }
    pov_poly(t, 2 * POV_HN, yaw, hullside);
    /* 尾甲板（远端）浅色，座舱（近端 0.6m）深色 */
    int nc = 0;
    while (nc < POV_HN && (0.10f + 2.80f * nc / (POV_HN - 1)) < 0.6f) nc++;
    p3_t dk[2 * POV_HN];
    int md = 0;
    for (int i = nc - 1; i < POV_HN; i++) dk[md++] = gl[i];
    for (int i = POV_HN - 1; i >= nc - 1; i--) dk[md++] = gr[i];
    pov_poly(dk, md, yaw, deck);
    p3_t ck[2 * POV_HN];
    int mc = 0;
    for (int i = 0; i < nc; i++) ck[mc++] = gl[i];
    for (int i = nc - 1; i >= 0; i--) ck[mc++] = gr[i];
    pov_poly(ck, mc, yaw, cockpit);
    for (int i = 0; i < POV_HN - 1; i++) {
        pov_thick(&gl[i], &gl[i + 1], yaw, gunwale, 2);
        pov_thick(&gr[i], &gr[i + 1], yaw, gunwale, 2);
    }
    pov_line(&gl[POV_HN - 1], &gr[POV_HN - 1], yaw, gunwale);
    pov_line(&gl[nc - 1], &gr[nc - 1], yaw, PAL.line);  /* 座舱与甲板分界 */
}

static void row_panel_direction(void) {
    char b[32];
    gfx_text(6, 4, "DIRECTION", PAL.dim, 1);
    snprintf(b, sizeof b, "%.1f M/S", (double)g.row_speed);
    gfx_text_right(TOP_R, 4, b, PAL.white, 1);

    float dev = g.row_dev_ok ? g.row_dev_s : 0.0f;
    float yaw = -dev * POV_GAIN;
    if (yaw > POV_MAXROT) yaw = POV_MAXROT;
    if (yaw < -POV_MAXROT) yaw = -POV_MAXROT;

    uint16_t water, water2, grid, cockpit, deck, hullside, gunwale;
    pov_colors(&water, &water2, &grid, &cockpit, &deck, &hullside, &gunwale);
    row_pov_water(yaw, water, water2, grid);
    for (int y = POV_HZ + 4; y < POV_BOT - 2; y += 6)
        gfx_vline(POV_CX, y, 3, PAL.dim);  /* 参考方向 */
    row_pov_hull(yaw, cockpit, deck, hullside, gunwale);
    row_pov_oars(yaw, gunwale, PAL.cyan);

    gfx_text(8, POV_HZ + 26, "L", PAL.text, 2);
    gfx_text_right(CW - 8, POV_HZ + 26, "R", PAL.text, 2);
    float deg = dev * 180.0f / (float)M_PI;
    snprintf(b, sizeof b, "%+.1f DEG", (double)(-deg));
    gfx_text_center(POV_CX, POV_BOT + 4, b, fabsf(dev) < 0.035f ? PAL.green : PAL.orange, 2);
    gfx_text_center(POV_CX, POV_BOT + 22, "VS LAST 10 M  X3", PAL.dim, 1);
}

static void row_panel_track(void) {
    char b[32];
    row_fmt_clock(b, sizeof b, g.row_time);
    gfx_text(6, 5, b, PAL.white, 2);
    /* 桨频放顶部中间：右上角被电池/WiFi 图标占用（app.c render_battery），
     * 之前画在那里会被盖住，看起来像"没有桨频数据"。 */
    snprintf(b, sizeof b, "%d", (int)(g.row_spm + 0.5f));
    int sw = gfx_text_w(b, 3);
    int spx = CW / 2 - 30;
    gfx_text(spx, 2, b, g.row_spm > 0.5f ? PAL.cyan : PAL.dim, 3);
    gfx_text(spx + sw + 5, 12, "SPM", PAL.dim, 1);
    /* 轨迹：北朝上、当前点居中、自动缩放 */
    int mx = 4, my = 32, mw = CW - 8, mh = CH - 32 - 44;
    gfx_fill(mx, my, mw, mh, PAL.mapbg);
    gfx_rect(mx, my, mw, mh, PAL.mapborder);
    if (g.row_n > 1 && g.row_pts) {
        pt_t cur = g.row_pts[g.row_n - 1];
        float maxdx = 12.0f, maxdy = 12.0f;
        for (int i = 0; i < g.row_n; i++) {
            float dx = g.row_pts[i].x - cur.x, dy = g.row_pts[i].y - cur.y;
            if (fabsf(dx) > maxdx) maxdx = fabsf(dx);
            if (fabsf(dy) > maxdy) maxdy = fabsf(dy);
        }
        float s = (float)(mw - 20) / (2.0f * maxdx);
        float sy = (float)(mh - 20) / (2.0f * maxdy);
        if (sy < s) s = sy;
        float cx = (float)mx + (float)mw / 2.0f, cy = (float)my + (float)mh / 2.0f;
        int stride = g.row_n / 1200;
        if (stride < 1) stride = 1;
        int px = 0, py = 0;
        for (int i = 0; i < g.row_n; i += stride) {
            float dx = g.row_pts[i].x - cur.x, dy = g.row_pts[i].y - cur.y;
            int x = (int)lroundf(cx + dx * s);
            int y = (int)lroundf(cy - dy * s);     /* 北朝上 */
            if (i > 0) gfx_line(px, py, x, y, PAL.gpstrace);
            px = x; py = y;
        }
        gfx_line(px, py, (int)cx, (int)cy, PAL.gpstrace);
        /* 起点 */
        float sx = g.row_pts[0].x - cur.x, syy = g.row_pts[0].y - cur.y;
        int sxp = (int)lroundf(cx + sx * s), syp = (int)lroundf(cy - syy * s);
        gfx_fill(sxp - 2, syp - 2, 5, 5, PAL.white);
        gfx_fill(sxp - 1, syp - 1, 3, 3, PAL.red);
        /* 当前位置 */
        gfx_disc((int)cx, (int)cy, 3, PAL.red);
        gfx_circle((int)cx, (int)cy, 5, PAL.white);
        /* 比例尺 */
        float bar_m = maxdx > 200.0f ? 100.0f : (maxdx > 60.0f ? 50.0f : (maxdx > 25.0f ? 20.0f : 10.0f));
        int bl = (int)lroundf(bar_m * s);
        if (bl > mw - 40) bl = mw - 40;
        gfx_hline(mx + 6, my + mh - 8, bl, PAL.white);
        gfx_vline(mx + 6, my + mh - 11, 4, PAL.white);
        gfx_vline(mx + 6 + bl, my + mh - 11, 4, PAL.white);
        char sb[16];
        snprintf(sb, sizeof sb, "%.0fM", (double)bar_m);
        gfx_text(mx + 10 + bl, my + mh - 14, sb, PAL.dim, 0);
    } else {
        gfx_text_center(mx + mw / 2, my + mh / 2 - 4,
                        g.row_gps ? "WAITING FOR GPS" : "NO GPS TRACK", PAL.dim, 1);
    }
    if (!g.row_gps) gfx_text(mx + 6, my + 6, "NO GPS", PAL.orange, 0);
    char d[24];
    snprintf(d, sizeof d, "%.0f M", (double)g.row_dist);
    gfx_text(mx + 6, my + 6 + (g.row_gps ? 0 : 12), d, PAL.white, 0);
}

static void row_panel_data(void) {
    char b[32], p[16], q[16];
    /* 当前桨频：最大字号 */
    snprintf(b, sizeof b, "%d", (int)(g.row_spm + 0.5f));
    gfx_text_center(CW / 2, 2, b, g.row_spm > 0.5f ? PAL.cyan : PAL.dim, 6);
    gfx_text_center(CW / 2, 54, "SPM", PAL.dim, 1);

    /* 2 列 × 3 行，标签 (12px) / 数值 (24px)，每行 42px 避免重叠 */
    const int y0 = 70, rh = 42;
    row_fmt_clock(b, sizeof b, g.row_time);
    gfx_text(8, y0, "TIME", PAL.dim, 1);
    gfx_text(8, y0 + 12, b, PAL.white, 3);
    snprintf(b, sizeof b, "%.0f M", (double)g.row_dist);
    gfx_text_right(CW - 8, y0, "DIST", PAL.dim, 1);
    gfx_text_right(CW - 8, y0 + 12, b, PAL.white, 3);

    snprintf(b, sizeof b, "%.1f", (double)g.row_avg_spm);
    gfx_text(8, y0 + rh, "AVG SPM", PAL.dim, 1);
    gfx_text(8, y0 + rh + 12, b, PAL.text, 3);
    snprintf(b, sizeof b, "%.1f", (double)g.row_max_spm);
    gfx_text_right(CW - 8, y0 + rh, "MAX SPM", PAL.dim, 1);
    gfx_text_right(CW - 8, y0 + rh + 12, b, PAL.text, 3);

    snprintf(b, sizeof b, "%.2f", (double)g.row_speed);
    gfx_text(8, y0 + 2 * rh, "SPEED M/S", PAL.dim, 1);
    gfx_text(8, y0 + 2 * rh + 12, b, PAL.white, 3);
    snprintf(b, sizeof b, "%.2f", (double)g.row_max_speed);
    gfx_text_right(CW - 8, y0 + 2 * rh, "MAX M/S", PAL.dim, 1);
    gfx_text_right(CW - 8, y0 + 2 * rh + 12, b, PAL.white, 3);

    /* 500m 配速 */
    row_fmt_pace(p, sizeof p, g.row_speed);
    row_fmt_pace(q, sizeof q, g.row_max_speed);
    snprintf(b, sizeof b, "/500M %s", p);
    gfx_text(8, y0 + 3 * rh - 2, b, PAL.cyan, 1);
    gfx_text_right(CW - 8, y0 + 3 * rh - 2, q, PAL.cyan, 1);
}

static void row_panel_force(void) {
    char b[32];
    gfx_text(6, 3, "FORCE", PAL.dim, 1);
    snprintf(b, sizeof b, "%d%%", (int)(g.row_force_pct + 0.5f));
    gfx_text_right(TOP_R, 3, b, PAL.cyan, 1);
    /* 上一桨出力曲线 */
    int gx0 = 8, gy0 = 24, gw = CW - 16, gh = CH - 24 - 96;
    gfx_fill(gx0, gy0, gw, gh, PAL.mapbg);
    gfx_rect(gx0, gy0, gw, gh, PAL.mapborder);
    for (int i = 1; i < 4; i++) {
        int y = gy0 + gh * i / 4;
        gfx_hline(gx0 + 1, y, gw - 2, PAL.mapgrid);
    }
    if (g.row_curve_ok) {
        int n = (int)sizeof(g.row_curve);
        int px = 0, py = 0;
        for (int i = 0; i < n; i++) {
            int x = gx0 + 4 + (gw - 8) * i / (n - 1);
            int y = gy0 + gh - 4 - (gh - 8) * g.row_curve[i] / 100;
            if (i > 0) gfx_line(px, py, x, y, PAL.cyan);
            px = x; py = y;
        }
        gfx_text(gx0 + 4, gy0 + 4, "LAST STROKE", PAL.dim, 0);
        snprintf(b, sizeof b, "PEAK %d%%", (int)g.row_peak_pct);
        gfx_text_right(gx0 + gw - 4, gy0 + 4, b, PAL.white, 0);
        gfx_text(gx0 + 4, gy0 + gh - 12, "CATCH", PAL.dim, 0);
        gfx_text_right(gx0 + gw - 4, gy0 + gh - 12, "FINISH", PAL.dim, 0);
    } else {
        gfx_text_center(gx0 + gw / 2, gy0 + gh / 2 - 4, "NO STROKE YET", PAL.dim, 1);
    }
    /* 10 段 LED 出力条（与 WS2812 同步） */
    int lit = (int)(g.row_force_pct * LED_COUNT / 100.0f + 0.5f);
    int bx = 8, by = CH - 74, bw = CW - 16, bh = 20;
    for (int i = 0; i < LED_COUNT; i++) {
        int x = bx + (bw * i) / LED_COUNT;
        int w = bw / LED_COUNT - 2;
        uint16_t c = i < lit ? (i < 4 ? PAL.cyan : (i < 7 ? PAL.green : PAL.yellow)) : PAL.dotoff;
        gfx_fill(x, by, w, bh, c);
        gfx_rect(x, by, w, bh, PAL.line);
    }
    gfx_text(bx, by + bh + 3, "LED FORCE", PAL.dim, 0);
    snprintf(b, sizeof b, "%d STROKES", g.row_strokes);
    gfx_text_right(bx + bw, by + bh + 3, b, PAL.dim, 0);
}

static void render_rowing_train(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    switch (g.row_panel) {
    case 0: row_panel_track(); break;
    case 1: row_panel_direction(); break;
    case 2: row_panel_data(); break;
    default: row_panel_force(); break;
    }
    /* 状态行 */
    char b[48];
    gps_state_t *gp = row_gps(0.0f);
    if (g.row_state == 0) {
        if (gp->fix_type >= 2) snprintf(b, sizeof b, "3D FIX - PUSH START");
        else snprintf(b, sizeof b, "NO 3D FIX - PUSH START");
        gfx_text_center(CW / 2, CH - 32, b, gp->fix_type >= 2 ? PAL.cyan : PAL.orange, 1);
        gfx_text_center(CW / 2, CH - 18, "ROTATE PAGE - BACK EXIT", PAL.dim, 0);
    } else {
        snprintf(b, sizeof b, "REC %s  %d/4",
                 g.row_gps ? (gp->fix_type >= 2 ? "3D" : "NO FIX") : "NOGPS",
                 g.row_panel + 1);
        gfx_text_center(CW / 2, CH - 32, b, PAL.yellow, 0);
        gfx_text_center(CW / 2, CH - 18, "ROTATE PAGE - HOLD PUSH END", PAL.dim, 0);
    }
}

/* ================= 训练记录：列表 ================= */
static void render_rowing_records(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("TRAINING RECORDS", 6);
    if (g.row_rec_n <= 0) {
        gfx_text_center(CW / 2, 100, "NO RECORDS", PAL.dim, 2);
        hint_c("BACK", HINT_Y);
        return;
    }
    int start, end;
    windowed(g.row_rec_n, g.row_rec_sel, 4, &start, &end);
    const int rh = (HINT_Y - 6 - 30) / 4;
    int y = 30;
    for (int i = start; i < end; i++) {
        bool on = (i == g.row_rec_sel);
        int ph = rh - 4;
        panel_box(10, y, CW - 20, ph, on);
        row_hdr_t h;
        if (row_store_info(i, &h)) {
            char b[40];
            char t[16];
            row_fmt_clock(t, sizeof t, (float)h.duration_ms / 1000.0f);
            snprintf(b, sizeof b, "%s", h.name[0] ? h.name : "ROW");
            int ty = y + (ph - 26) / 2;
            char spd[16];
            snprintf(spd, sizeof spd, "%.1f M/S", (double)h.max_speed_ms);
            char nm[40];
            int maxw = CW - 18 - gfx_text_w(spd, 0) - 18 - 16;
            fit_text_width(nm, sizeof nm, b, maxw, 1);
            gfx_text(18, ty, nm, on ? PAL.cyan : PAL.white, 1);
            snprintf(b, sizeof b, "%.0f M  %s  %.1f SPM",
                     (double)h.distance_m, t, (double)h.avg_spm);
            gfx_text(18, ty + 16, b, PAL.text, 1);
            gfx_text_right(CW - 18, ty, spd, PAL.dim, 0);
            snprintf(b, sizeof b, "%s", h.has_gps ? "GPS" : "NO GPS");
            gfx_text_right(CW - 18, ty + 16, b, h.has_gps ? PAL.green : PAL.orange, 0);
        }
        y += rh;
    }
    hint_c("ROTATE SELECT - PUSH OPEN - BACK", HINT_Y);
}

/* ================= 训练记录：详情（4 子页） ================= */
static void row_rec_load(void) {
    g.row_rec_loaded = false;
    g.row_view_n = 0;
    g.row_view_n2 = 0;
    g.row_view_curve_n = 0;
    g.row_view_strokes = 0;
    if (!row_store_info(g.row_rec_idx, &g.row_rec_hdr)) return;
    row_hdr_t *h = &g.row_rec_hdr;
    g.row_view_dur_ms = h->duration_ms;
    row_iter_t it;
    if (!row_store_iter_begin(g.row_rec_idx, &it)) return;
    bool have_ref = false;
    double lat0 = 0, lon0 = 0;
    pt_t last = {0, 0};
    bool have_last = false;
    float min_step = 4.0f;
    uint32_t next_series_ms = 0;
    row_sample_dec_t s;
    row_stroke_t k;
    int type;
    int curve_slot = 0;
    while ((type = row_store_iter_next(&it, &s, &k)) >= 0) {
        if (type == ROW_ENT_SAMPLE) {
            if (!have_ref) { lat0 = s.lat; lon0 = s.lon; have_ref = true; }
            geo_ref_t r = { lat0, lon0 };
            float mx, my;
            geo_meters(&r, s.lat, s.lon, &mx, &my);
            if (!have_last || hypotf(mx - last.x, my - last.y) >= min_step) {
                /* 缓冲满了就抽稀一半并把步长翻倍，长距离训练也能显示全程 */
                if (g.row_view_n >= ROW_VIEW_PTS) {
                    int keep = 0;
                    for (int i = 0; i < g.row_view_n; i += 2)
                        g.row_view_pts[keep++] = g.row_view_pts[i];
                    g.row_view_n = keep;
                    min_step *= 2.0f;
                }
                if (g.row_view_n < ROW_VIEW_PTS) g.row_view_pts[g.row_view_n++] = (pt_t){mx, my};
                last = (pt_t){mx, my};
                have_last = true;
            }
            if (s.t_ms >= next_series_ms && g.row_view_n2 < ROW_VIEW_SERIES) {
                g.row_view_spm[g.row_view_n2] = s.spm;
                g.row_view_spd[g.row_view_n2] = (uint16_t)(s.speed_ms * 100.0f);
                g.row_view_n2++;
                uint32_t step = h->duration_ms > 0
                    ? (h->duration_ms / ROW_VIEW_SERIES) : 1000;
                if (step < 500) step = 500;
                next_series_ms = s.t_ms + step;
            }
        } else {
            g.row_view_strokes++;
            /* 保留最近 6 桨的出力曲线 */
            memcpy(g.row_view_curves[curve_slot], k.curve, ROW_CURVE_PTS);
            g.row_view_peak[curve_slot] = k.peak_pct;
            curve_slot = (curve_slot + 1) % 6;
            if (g.row_view_curve_n < 6) g.row_view_curve_n++;
        }
    }
    g.row_rec_loaded = true;
}

static void row_rec_draw_series(const uint16_t *v, int n, uint16_t color,
                                int vmax, const char *unit, bool pace) {
    int gx0 = 8, gy0 = 60, gw = CW - 16, gh = CH - 60 - 44;
    gfx_fill(gx0, gy0, gw, gh, PAL.mapbg);
    gfx_rect(gx0, gy0, gw, gh, PAL.mapborder);
    for (int i = 1; i < 4; i++) gfx_hline(gx0 + 1, gy0 + gh * i / 4, gw - 2, PAL.mapgrid);
    if (n < 2) {
        gfx_text_center(gx0 + gw / 2, gy0 + gh / 2 - 4, "NO DATA", PAL.dim, 1);
        return;
    }
    int px = 0, py = 0;
    for (int i = 0; i < n; i++) {
        int x = gx0 + 3 + (gw - 6) * i / (n - 1);
        int val = v[i] > vmax ? vmax : v[i];
        int y = gy0 + gh - 3 - (gh - 6) * val / (vmax > 0 ? vmax : 1);
        if (i > 0) gfx_line(px, py, x, y, color);
        px = x; py = y;
    }
    char b[24];
    snprintf(b, sizeof b, "%d %s", vmax, unit);
    gfx_text(gx0 + 4, gy0 + 3, b, PAL.dim, 0);
    (void)pace;
}

static void render_rowing_record_detail(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    if (g.row_rec_loading || !g.row_rec_loaded) {
        gfx_text_center(CW / 2, 100, "LOADING...", PAL.white, 2);
        return;
    }
    row_hdr_t *h = &g.row_rec_hdr;
    char b[48], t[16];
    row_fmt_clock(t, sizeof t, (float)h->duration_ms / 1000.0f);
    char nameb[40];
    snprintf(nameb, sizeof nameb, "%s  %s  %.0f M", h->name[0] ? h->name : "ROW", t,
             (double)h->distance_m);
    snprintf(b, sizeof b, "%.1f M/S", (double)h->max_speed_ms);
    {
        int maxw = TOP_R - 6 - gfx_text_w(b, 1) - 8;
        char trimmed[40];
        fit_text_width(trimmed, sizeof trimmed, nameb, maxw, 1);
        gfx_text(6, 3, trimmed, PAL.white, 1);
    }
    snprintf(b, sizeof b, "AVG %.1f  MAX %.1f SPM", (double)h->avg_spm, (double)h->max_spm);
    gfx_text(6, 16, b, PAL.text, 0);
    snprintf(b, sizeof b, "%.1f M/S", (double)h->max_speed_ms);
    gfx_text_right(TOP_R, 3, b, PAL.cyan, 1);
    static const char *pages[4] = {"TRACK", "STROKE RATE", "SPEED", "FORCE"};
    snprintf(b, sizeof b, "%s %d/4", pages[g.row_rec_page & 3], (g.row_rec_page & 3) + 1);
    gfx_text_right(TOP_R, 16, b, PAL.dim, 0);

    if (g.row_rec_page == 0) {
        int mx = 8, my = 30, mw = CW - 16, mh = CH - 30 - 44;
        gfx_fill(mx, my, mw, mh, PAL.mapbg);
        gfx_rect(mx, my, mw, mh, PAL.mapborder);
        if (g.row_view_n > 1) {
            float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
            for (int i = 0; i < g.row_view_n; i++) {
                if (g.row_view_pts[i].x < minx) minx = g.row_view_pts[i].x;
                if (g.row_view_pts[i].x > maxx) maxx = g.row_view_pts[i].x;
                if (g.row_view_pts[i].y < miny) miny = g.row_view_pts[i].y;
                if (g.row_view_pts[i].y > maxy) maxy = g.row_view_pts[i].y;
            }
            float spanx = maxx - minx, spany = maxy - miny;
            if (spanx < 10.0f) spanx = 10.0f;
            if (spany < 10.0f) spany = 10.0f;
            float s = (float)(mw - 16) / spanx;
            float sy = (float)(mh - 16) / spany;
            if (sy < s) s = sy;
            float ox = (float)mx + ((float)mw - spanx * s) / 2.0f - minx * s;
            float oy = (float)my + (float)mh - ((float)mh - spany * s) / 2.0f + miny * s;
            int px = 0, py = 0;
            for (int i = 0; i < g.row_view_n; i++) {
                int x = (int)lroundf(ox + g.row_view_pts[i].x * s);
                int y = (int)lroundf(oy - g.row_view_pts[i].y * s);
                if (i > 0) gfx_line(px, py, x, y, PAL.gpstrace);
                px = x; py = y;
            }
            gfx_fill(px - 2, py - 2, 5, 5, PAL.red);
        } else {
            gfx_text_center(mx + mw / 2, my + mh / 2 - 4,
                            h->has_gps ? "NO TRACK" : "NO GPS TRACK", PAL.dim, 1);
        }
    } else if (g.row_rec_page == 1) {
        int vmax = 40;
        for (int i = 0; i < g.row_view_n2; i++) if (g.row_view_spm[i] > vmax) vmax = g.row_view_spm[i];
        row_rec_draw_series(g.row_view_spm, g.row_view_n2, PAL.cyan, vmax, "SPM", false);
    } else if (g.row_rec_page == 2) {
        int vmax = 300;
        for (int i = 0; i < g.row_view_n2; i++) if (g.row_view_spd[i] > vmax) vmax = g.row_view_spd[i];
        row_rec_draw_series(g.row_view_spd, g.row_view_n2, PAL.gold, vmax, "CM/S", false);
    } else {
        int gx0 = 8, gy0 = 60, gw = CW - 16, gh = CH - 60 - 44;
        gfx_fill(gx0, gy0, gw, gh, PAL.mapbg);
        gfx_rect(gx0, gy0, gw, gh, PAL.mapborder);
        for (int i = 1; i < 4; i++) gfx_hline(gx0 + 1, gy0 + gh * i / 4, gw - 2, PAL.mapgrid);
        if (g.row_view_curve_n > 0) {
            uint16_t cols[6] = {
                PAL.cyan, PAL.green, PAL.yellow, PAL.orange, PAL.purple, PAL.white
            };
            for (int c = 0; c < g.row_view_curve_n; c++) {
                int px = 0, py = 0;
                for (int i = 0; i < (int)ROW_CURVE_PTS; i++) {
                    int x = gx0 + 4 + (gw - 8) * i / ((int)ROW_CURVE_PTS - 1);
                    int y = gy0 + gh - 4 - (gh - 8) * g.row_view_curves[c][i] / 100;
                    if (i > 0) gfx_line(px, py, x, y, cols[c]);
                    px = x; py = y;
                }
            }
            char bb[32];
            snprintf(bb, sizeof bb, "%s %d  %d TOTAL",
                     i18n_tr("LAST STROKE"), g.row_view_curve_n, g.row_view_strokes);
            gfx_text(gx0 + 4, gy0 + 3, bb, PAL.dim, 0);
        } else {
            gfx_text_center(gx0 + gw / 2, gy0 + gh / 2 - 4, "NO STROKE DATA", PAL.dim, 1);
        }
    }
    hint_c("ROTATE RECORD - PUSH PAGE - BACK", HINT_Y);
}

/* ================= 对外接口 ================= */
void row_ui_init(void) {
    g.row_rec_n = row_store_count();
    if (!g.row_view_pts) {
        g.row_view_pts = (pt_t *)heap_caps_malloc(sizeof(pt_t) * ROW_VIEW_PTS,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!g.row_view_spm) {
        g.row_view_spm = (uint16_t *)heap_caps_malloc(sizeof(uint16_t) * ROW_VIEW_SERIES,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        g.row_view_spd = (uint16_t *)heap_caps_malloc(sizeof(uint16_t) * ROW_VIEW_SERIES,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    row_reset();
}

void row_ui_enter(scid_t id) {
    switch (id) {
    case SC_SPORTS_MENU: g.sel = 0; break;   /* 0 = RACING (top item) */
    case SC_ROWING_MENU:
        g.sel = 0;
        g.row_rec_n = row_store_count();
        break;
    case SC_ROWING_TRAIN:
        g.row_panel = 0;
        if (g.row_state != 1) row_reset();
        break;
    case SC_ROWING_RECORDS:
        g.row_rec_n = row_store_count();
        g.row_rec_sel = 0;
        break;
    case SC_ROWING_RECORD_DETAIL:
        g.row_rec_page = 0;
        g.row_rec_loading = true;
        g.row_rec_loaded = false;
        break;
    default: break;
    }
}

void row_ui_update(float dt) {
    switch (g.cur) {
    case SC_ROWING_TRAIN:
        row_update(dt);
        break;
    case SC_ROWING_RECORD_DETAIL:
        if (g.row_rec_loading && g.screenT >= 0.10f) {
            g.row_rec_loading = false;
            row_rec_load();
        }
        break;
    default: break;
    }
}

void row_ui_render(void) {
    switch (g.cur) {
    case SC_SPORTS_MENU: render_sports_menu(); break;
    case SC_ROWING_MENU: render_rowing_menu(); break;
    case SC_ROWING_TRAIN: render_rowing_train(); break;
    case SC_ROWING_RECORDS: render_rowing_records(); break;
    case SC_ROWING_RECORD_DETAIL: render_rowing_record_detail(); break;
    default: break;
    }
}

bool row_ui_handle(const event_t *ev) {
    int d = nav_dir(ev), lr = lr_dir(ev);
    switch (g.cur) {
    case SC_SPORTS_MENU:
        if (ev->type != EV_PRESS && !d && !lr) return true;
        if (d) { g.sel = (g.sel + d + 2) % 2; return true; }
        if (lr) { g.sel = (g.sel + lr + 2) % 2; return true; }
        if (ev->button == BTN_PUSH || ev->button == BTN_OK) {
            if (g.sel == 0) app_go(SC_RACE_MENU, 1);
            else app_go(SC_ROWING_MENU, 1);
        } else if (ev->button == BTN_BACK) app_back();
        return true;

    case SC_ROWING_MENU:
        if (d) { g.sel = (g.sel + d + 2) % 2; return true; }
        if (ev->type != EV_PRESS) return true;
        if (ev->button == BTN_PUSH) {
            if (g.sel == 0) app_go(SC_ROWING_TRAIN, 1);
            else app_go(SC_ROWING_RECORDS, 1);
        } else if (ev->button == BTN_BACK) app_back();
        return true;

    case SC_ROWING_TRAIN:
        if (ev->type == EV_PRESS && (d || lr)) {
            int dir = d ? d : lr;
            g.row_panel = (g.row_panel + dir + 4) % 4;
            return true;
        }
        if (ev->type != EV_PRESS) return true;
        if (ev->button == BTN_PUSH) {
            if (g.row_state == 0) {
                if (row_gps(0.0f)->fix_type >= 2) row_begin(true);
                else app_push_confirm("NO 3D FIX\nRECORD WITHOUT GPS TRACK?", "NO GPS", "WAIT",
                                      cb_row_start_nogps, cb_row_start_stay);
            }
            /* 记录中：PUSH 短按不结束（长按由 row_update 处理） */
        } else if (ev->button == BTN_BACK) {
            if (g.row_state == 1) row_finish_prompt();
            else app_back();
        }
        return true;

    case SC_ROWING_RECORDS:
        if (d && g.row_rec_n) { g.row_rec_sel = (g.row_rec_sel + d + g.row_rec_n) % g.row_rec_n; return true; }
        if (lr && g.row_rec_n) { g.row_rec_sel = (g.row_rec_sel + lr + g.row_rec_n) % g.row_rec_n; return true; }
        if (ev->type != EV_PRESS) return true;
        if (ev->button == BTN_PUSH && g.row_rec_n) {
            g.row_rec_idx = g.row_rec_sel;
            app_go(SC_ROWING_RECORD_DETAIL, 1);
        } else if (ev->button == BTN_BACK) app_back();
        return true;

    case SC_ROWING_RECORD_DETAIL:
        if (lr) { g.row_rec_page = (g.row_rec_page + lr + 4) % 4; return true; }
        if (ev->type != EV_PRESS) return true;
        if (ev->button == BTN_BACK) {
            app_back();
        } else if (ev->button == BTN_PUSH || ev->button == BTN_OK) {
            /* PUSH cycles the 4 detail sub-pages; rotation selects records */
            g.row_rec_page = (g.row_rec_page + 1) % 4;
        } else if (ev->button == BTN_UP || ev->button == BTN_DOWN) {
            if (g.row_rec_n > 1) {
                g.row_rec_idx = (g.row_rec_idx + (ev->button == BTN_DOWN ? 1 : -1) + g.row_rec_n) % g.row_rec_n;
                g.row_rec_loading = true;
                g.row_rec_loaded = false;
            }
        }
        return true;

    default:
        return false;
    }
}

void row_ui_chrome(char *status, int cap, uint16_t *color) {
    switch (g.cur) {
    case SC_SPORTS_MENU:
        snprintf(status, (size_t)cap, i18n_is_zh() ? "运动菜单" : "SPORTS MENU");
        break;
    case SC_ROWING_MENU:
        snprintf(status, (size_t)cap, i18n_is_zh() ? "赛艇菜单" : "ROWING MENU");
        break;
    case SC_ROWING_TRAIN: {
        char t[16];
        row_fmt_clock(t, sizeof t, g.row_time);
        snprintf(status, (size_t)cap, "%s %d/4  %s  %d SPM  %.0f M",
                 g.row_state == 1 ? "REC" : "READY", g.row_panel + 1, t,
                 (int)(g.row_spm + 0.5f), (double)g.row_dist);
        *color = g.row_state == 1 ? PAL.yellow : PAL.cyan;
        break;
    }
    case SC_ROWING_RECORDS:
        snprintf(status, (size_t)cap, i18n_is_zh() ? "训练记录 - %d" : "TRAINING RECORDS - %d",
                 g.row_rec_n);
        break;
    case SC_ROWING_RECORD_DETAIL:
        snprintf(status, (size_t)cap, i18n_is_zh() ? "训练详情" : "TRAINING DETAIL");
        break;
    default: break;
    }
}

/* 训练页 LED（10 颗，index 0 = 最左）：
 *   轨迹/方向/数据页 → 左右偏差指示：|偏差| ≤ 1° 全白；偏左点亮左侧 5 颗红灯、
 *                      偏右点亮右侧 5 颗绿灯，每超过 1° 多点亮 1 颗（最多 5 颗）
 *   出力页          → 实时出力条：力越大点亮越多（青→绿→黄） */
bool row_ui_leds(void) {
    if (g.cur != SC_ROWING_TRAIN) return false;
    if (g.row_state != 1) return false;              /* 待命不亮 */
    if (g.row_panel == 3) {                          /* 出力页：出力条 */
        int lit = (int)(g.row_force_pct * LED_COUNT / 100.0f + 0.5f);
        if (lit > LED_COUNT) lit = LED_COUNT;
        for (int i = 0; i < LED_COUNT; i++) {
            if (i >= lit) ws2812_set(i, 0, 0, 0);
            else if (i < 4) ws2812_set(i, 0, 220, 255);
            else if (i < 7) ws2812_set(i, 0, 255, 60);
            else ws2812_set(i, 255, 220, 0);
        }
        return true;
    }
    float deg = fabsf(g.row_dev_ok ? g.row_dev_s : 0.0f) * 180.0f / (float)M_PI;
    if (deg <= 1.0f) {                               /* 1° 以内：全部白色 */
        for (int i = 0; i < LED_COUNT; i++) ws2812_set(i, 255, 255, 255);
        return true;
    }
    int n = (int)deg;                                /* 1.x° → 1 盏，2.x° → 2 盏 … */
    if (n > LED_COUNT / 2) n = LED_COUNT / 2;
    bool left = g.row_dev_s > 0.0f;                  /* + = 偏左 */
    for (int i = 0; i < LED_COUNT; i++) {
        bool on = left ? (i < n) : (i >= LED_COUNT - n);
        if (!on) ws2812_set(i, 0, 0, 0);
        else if (left) ws2812_set(i, 255, 0, 0);     /* 左 5 颗 = 红 */
        else ws2812_set(i, 0, 255, 0);               /* 右 5 颗 = 绿 */
    }
    return true;
}
