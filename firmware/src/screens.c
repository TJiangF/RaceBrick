/* All UI screens + the state machine handlers (port of js/screens.js).
 * Rendering uses CONTENT-local coordinates: (0,0) is the top-left of the
 * 360x200 content area (the shell adds the LED/status chrome).
 */
#include "app.h"
#include "i18n.h"
#include "gfx.h"
#include "map.h"
#include "theme.h"
#include "log_store.h"
#include "race_store.h"
#include "tstore.h"
#include "track_img.h"
#include "track_sat.h"
#include "esp_flash.h"
#include "esp_partition.h"
#include "util.h"
#include "lcd.h"
#include "gps.h"
#include "ws2812.h"
#include "buzzer.h"
#include "audio.h"
#include "music.h"
#include "rf_switch.h"
#include "mpu6050.h"
#include "geo.h"
#include "tstore.h"
#include "netcfg.h"
#include "ml307c.h"
#include "nav.h"
#include "cloud_sync.h"
#include "log_store.h"
#include "storage_layout.h"
#include "perf_store.h"
#include "perf.h"
#include "vehicle_logos.h"
#include "btmap.h"
#include "cloud_sync.h"
#include "china_map.h"
#include "race_store.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <math.h>

#define CW UI_W
#define CH UI_H
#define HINT_Y (CH - 30)   /* generic bottom hint, above the status pill */
#define UI_MX 10           /* page side margin */
#define UI_GAP 8           /* gap between cards / rows */
#define UI_TITLE_Y 6
/* Right edge for top-row text: clear of the top-right chrome
 * (4G pill + WiFi logo + battery percentage pill). */
#define TOP_R (app_top_chrome_left() - 5)
/* Legacy 320x240 design coordinates -> current panel, for the info/debug
 * pages whose vertical rhythm is just a stack of rows. */
#define SX(x) ((int)(((x) * (float)CW) / 320.0f + 0.5f))
#define SY(y) ((int)(((y) * (float)CH) / 240.0f + 0.5f))

static tmap_t s_map;
static bool   s_map_ready;
static bool   s_race_exit_locked;
static int    s_save_race_mode = 1;
#define RACE_BACK_HOLD_MS 1000.0f
#define RACE_SLATE_US 2000000LL
static bool    s_slate_active;
static bool    s_slate_preview;
static int64_t s_slate_until_us;
static char    s_slate_code[9];
static char    s_slate_track[48];
static void race_finish_prompt(void);
static void race_abandon_prompt(void);
static void render_lap_flash(void);
static bool track_line_norm(const track_t *t, pt_t *p, pt_t *dir);
static int   s_edit_field;
static float s_edit_width;
static float s_edit_offset;
static bool  s_edit_reverse;
static bool  s_start_edit;
static bool  s_track_edit_from_menu;
static bool  s_color_edit;
static int   s_color_old_black = 50, s_color_old_near = 40;
static void fit_text_width(char *out, int cap, const char *src, int max_w, int scale);
static const char *cloud_track_ui_label(const track_t *t, uint16_t *col);
static bool hist_track_matches(const histrec_t *r, const track_t *t);
static track_t *find_track_for_log(const histrec_t *r);
static bool  s_sound_edit;
static int   s_sound_old;
static bool    s_race_save_ui_active;
static bool    s_race_save_ui_prompt;
static int64_t s_race_save_ui_t0_us;
static int     s_race_save_ui_logged_pct = -1;
static void screens_race_save_tick(void);
static float s_edit_old_f, s_edit_old_width, s_edit_old_offset;
static bool  s_edit_old_reverse;

static const char *RACE_PANELS[4] = {"TRACK MODE", "TIME MODE", "G FORCE MODE", "SECTION MODE"};

#define VEH_COUNT 6
static const char *VEH_NAMES[VEH_COUNT] = {"200cc", "4T", "2T", "R", "M", "B"};
static const char *VEH_FULL[VEH_COUNT] = {
    "4T 200cc", "SUPER 4T", "2T RACE", "RACE", "MOTO", "BIKE"
};
#define HOMEF1_RED    RGB565(0xe1, 0x06, 0x00)
#define HOMEF1_TEAL   RGB565(0x27, 0xf4, 0xd2)
#define HOMEF1_ORANGE RGB565(0xff, 0x80, 0x00)
#define HOMEF1_SILVER RGB565(0xd5, 0xd7, 0xda)
static const uint16_t VEH_COLORS[VEH_COUNT] = {
    RGB565(0x29, 0x79, 0xff), RGB565(0xff, 0x8f, 0x00),
    RGB565(0x43, 0xa0, 0x47), RGB565(0xff, 0xd6, 0x0a),
    RGB565(0xe5, 0x39, 0x35), RGB565(0x8e, 0x24, 0xaa),
};
static const uint16_t VEH_DARK[VEH_COUNT] = {
    RGB565(0x10, 0x23, 0x3d), RGB565(0x3d, 0x22, 0x08),
    RGB565(0x10, 0x2e, 0x15), RGB565(0x38, 0x2f, 0x08),
    RGB565(0x3a, 0x12, 0x12), RGB565(0x28, 0x10, 0x33),
};
enum { VEH_AFTER_NAMING, VEH_AFTER_RACE, VEH_AFTER_SAVE_LOG, VEH_AFTER_SAVE_NEW };
static int s_vehicle_after = VEH_AFTER_NAMING;
static void open_vehicle_select(int after) {
    s_vehicle_after = after;
    app_go(SC_VEHICLE_SELECT, 1);
}
static bool race_begin_raw_current(void);
static void cb_race_del_oldest_yes(void);
static void cb_race_del_oldest_no(void);
static void cb_race_pending_del_yes(void);
static void cb_race_pending_del_no(void);
static void fit_text_width(char *out, int cap, const char *src, int max_w, int scale);
static int16_t g_to_mg(float gval) {
    float mg = gval * 1000.0f;
    if (mg > 32767.0f) mg = 32767.0f;
    if (mg < -32768.0f) mg = -32768.0f;
    return (int16_t)lroundf(mg);
}

/* ---------- helpers ---------- */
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
static void hint_l(const char *s, int x, int y) { gfx_text(x, y, s, PAL.dim, 1); }

/* ---------- Track List / Track Detail gesture hints ----------
 * Candidates are ordered from most explicit to most compact; the first one
 * that fits the available logical width is drawn (all are exact i18n keys,
 * so Chinese mode uses the mapped zh strings and measures those widths). */
static const char *const TRACK_DETAIL_HINTS[] = {
    "PUSH EDIT  BACK",
};
static const char *const TRACK_LIST_HINTS[] = {
    "ROTATE SELECT  PUSH EDIT",
};
static const char *const TRACK_EDIT_HINTS[] = {
    "ROTATE SELECT  PUSH SYNC/EDIT  BACK",
    "ROTATE SELECT  PUSH SYNC/EDIT",
};
static const char *const TRACK_BLINK_HINTS[] = {
    "PUSH EDIT",
};
#define N_HINTS(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* Track Start edit page: 7 menu rows (4 editable fields + 2 actions + SAVE). */
static const char *const TRACK_START_NAMES[7] = {
    "START", "WIDTH", "OFFSET", "DIR", "SYNC SAT", "UPLOAD TRACK", "SAVE",
};
static const char *const TRACK_START_VALUES[7] = {
    "100.0%", "50.0m", "+20.0m", "CCW", ">", ">", ">",
};
#define TRACK_START_ITEMS 7

static const char *hint_pick_fit(const char *const *c, int n, int max_w, int scale) {
    for (int i = 0; i < n; i++)
        if (gfx_text_w(c[i], scale) <= max_w) return c[i];
    return NULL;
}

static const char *hint_select(const char *const *c, int n, int max_w, int scale) {
    const char *pick = hint_pick_fit(c, n, max_w, scale);
    if (pick) return pick;
    /* Last resort for pixel-UI on narrow layouts: F1 metrics are narrower. */
    if (!gfx_font_is_f1()) {
        gfx_set_font(1);
        pick = hint_pick_fit(c, n, max_w, scale);
        if (pick) return pick;
    }
    return c[n - 1];
}

static void hint_draw_fit_left(int x, int y, const char *const *c, int n,
                               int max_w, int scale) {
    int old_f1 = gfx_font_is_f1();
    const char *pick = hint_select(c, n, max_w, scale);
    gfx_text(x, y, pick, PAL.dim, scale);
    if (gfx_font_is_f1() != old_f1) gfx_set_font(old_f1);
}

static void hint_draw_fit_center(int cx, int y, const char *const *c, int n,
                                 int max_w, int scale) {
    int old_f1 = gfx_font_is_f1();
    const char *pick = hint_select(c, n, max_w, scale);
    gfx_text_center(cx, y, pick, PAL.dim, scale);
    if (gfx_font_is_f1() != old_f1) gfx_set_font(old_f1);
}

#ifdef ROW_DEBUG
void screens_dbg_hinttest(void) {
    int old_f1 = gfx_font_is_f1();
    int old_lang = i18n_lang();
    int ok = 1, missing_zh = 0;
    int f1_ok = 1, px_ok = 1;
    int editpage_ok = 1;
    struct group {
        const char *name;
        const char *const *cands;
        int n;
        int scale;
        int bud360;
        int bud320;
    };
    const struct group groups[] = {
        { "detail", TRACK_DETAIL_HINTS, N_HINTS(TRACK_DETAIL_HINTS), 0, 360 - 8, 320 - 8 },
        { "list",   TRACK_LIST_HINTS,   N_HINTS(TRACK_LIST_HINTS),   0, 360 - 12, 320 - 12 },
        { "edit",   TRACK_EDIT_HINTS,   N_HINTS(TRACK_EDIT_HINTS),   0, 360 - 12, 320 - 12 },
        { "blink",  TRACK_BLINK_HINTS,  N_HINTS(TRACK_BLINK_HINTS),  1, 360 / 2 - 18, 320 / 2 - 18 },
    };
    const int ng = (int)(sizeof(groups) / sizeof(groups[0]));

    /* Every candidate key must have a zh mapping (no English fallback in zh). */
    i18n_set_lang(1);
    for (int gi = 0; gi < ng; gi++)
        for (int i = 0; i < groups[gi].n; i++)
            if (strcmp(i18n_tr(groups[gi].cands[i]), groups[gi].cands[i]) == 0)
                missing_zh++;
    for (int i = 0; i < TRACK_START_ITEMS; i++)
        if (strcmp(i18n_tr(TRACK_START_NAMES[i]), TRACK_START_NAMES[i]) == 0)
            missing_zh++;
    if (strcmp(i18n_tr("PUSH RUN"), "PUSH RUN") == 0) missing_zh++;
    if (strcmp(i18n_tr("PUSH UPLOAD"), "PUSH UPLOAD") == 0) missing_zh++;

    /* Fit check for both UI styles (F1 + pixel), EN + ZH, 360 + 320. */
    for (int fi = 0; fi < 2; fi++) {
        int f = fi == 0 ? 1 : 0;
        gfx_set_font(f);
        int f_ok = 1;
        for (int lang = 0; lang < 2; lang++) {
            i18n_set_lang(lang);
            int ep_b360 = (360 - 12) - ((360 * 53 / 100 + 8) + 6);
            int ep_b320 = (320 - 12) - ((320 * 53 / 100 + 8) + 6);
            for (int i = 0; i < TRACK_START_ITEMS; i++) {
                int lw = gfx_text_w(TRACK_START_NAMES[i], 1);
                int vw = gfx_text_w(TRACK_START_VALUES[i], 1);
                if (lw + 3 + vw > ep_b360 || lw + 3 + vw > ep_b320) {
                    editpage_ok = 0;
                    f_ok = 0;
                    printf("HINTTEST fail editpage %s font=%s row=%d label=%d val=%d 360=%d 320=%d\n",
                           lang ? "zh" : "en", f ? "f1" : "px", i, lw, vw,
                           ep_b360, ep_b320);
                }
            }
            for (int gi = 0; gi < ng; gi++) {
                const struct group *g = &groups[gi];
                const char *p360 = hint_pick_fit(g->cands, g->n, g->bud360, g->scale);
                int w360 = p360 ? gfx_text_w(p360, g->scale) : 9999;
                bool fit360 = p360 && w360 <= g->bud360;
                if (!fit360 && !f) {
                    /* hint_select falls back to F1 metrics on pixel UI. */
                    gfx_set_font(1);
                    const char *pf = hint_pick_fit(g->cands, g->n, g->bud360, g->scale);
                    fit360 = pf && gfx_text_w(pf, g->scale) <= g->bud360;
                    gfx_set_font(0);
                }
                int p320_fit = 0;
                for (int i = 0; i < g->n; i++) {
                    if (gfx_text_w_raw(g->cands[i], g->scale) <= g->bud320) {
                        p320_fit = 1;
                        break;
                    }
                }
                if (!fit360 || !p320_fit) {
                    f_ok = 0;
                    printf("HINTTEST fail %s %s font=%s 360=%d/%d 320fit=%d\n",
                           g->name, lang ? "zh" : "en", f ? "f1" : "px",
                           w360, g->bud360, p320_fit);
                }
            }
        }
        if (f) f1_ok = f_ok; else px_ok = f_ok;
        if (!f_ok) ok = 0;
    }
    if (!editpage_ok) ok = 0;
    gfx_set_font(old_f1);

    /* Detailed widths for the active UI font in both languages. */
    printf("HINTTEST font=%s ok=%d\n", old_f1 ? "f1" : "px", ok ? 1 : 0);
    for (int gi = 0; gi < ng; gi++) {
        const struct group *g = &groups[gi];
        int w360[2] = {0, 0}, w320[2] = {0, 0};
        for (int lang = 0; lang < 2; lang++) {
            i18n_set_lang(lang);
            const char *p = hint_pick_fit(g->cands, g->n, g->bud360, g->scale);
            if (!p) p = g->cands[g->n - 1];
            w360[lang] = gfx_text_w(p, g->scale);
            const char *p320 = NULL;
            for (int i = 0; i < g->n; i++) {
                if (gfx_text_w_raw(g->cands[i], g->scale) <= g->bud320) {
                    p320 = g->cands[i];
                    break;
                }
            }
            if (!p320) p320 = g->cands[g->n - 1];
            w320[lang] = gfx_text_w_raw(p320, g->scale);
        }
        printf("  %-6s en@360=%d/%d zh@360=%d/%d | en@320=%d/%d zh@320=%d/%d\n",
               g->name, w360[0], g->bud360, w360[1], g->bud360,
               w320[0], g->bud320, w320[1], g->bud320);
    }
    printf("HINTTEST %s f1_ok=%d px_ok=%d editpage_ok=%d missing_zh=%d rows=%d\n",
           (ok && !missing_zh) ? "ok=1" : "ok=0", f1_ok, px_ok, editpage_ok,
           missing_zh, TRACK_START_ITEMS);
    i18n_set_lang(old_lang);
    gfx_set_font(old_f1);
}
#endif

static void panel_box(int x, int y, int w, int h, bool sel, bool cur) {
    uint16_t border = sel ? PAL.cyan : (cur ? PAL.white : PAL.line);
    uint16_t fill = sel ? PAL.seltint : PAL.panel;
    gfx_pxbox(x, y, w, h, border, 1, fill);
}

static void draw_multiline(int cx, int y, const char *s, uint16_t c, int scale, int lineH, bool center) {
    char line[80];
    int n = 0;
    for (const char *p = s;; p++) {
        if (*p == '\n' || *p == 0) {
            line[n] = 0;
            if (center) gfx_text_center(cx, y, line, c, scale);
            else gfx_text(cx, y, line, c, scale);
            y += lineH; n = 0;
            if (*p == 0) break;
        } else if (n < 79) line[n++] = *p;
    }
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

/* screens that need a live, high-rate GNSS fix; everything else uses 1 Hz */
static bool screen_needs_gps(scid_t id) {
    switch (id) {
    case SC_NAV: case SC_PERF: case SC_GPS_DEBUG: case SC_LOCATION:
    case SC_RACING: case SC_RACING_RECORDED: case SC_NEW_TRACK_MARK_START:
    case SC_ROWING_TRAIN:
        return true;
    default:
        return false;
    }
}

/* All race states run at 25 Hz; other GNSS pages keep the user setting. */
static int screen_gps_hz(scid_t id) {
    if (id == SC_RACING || id == SC_RACING_RECORDED || id == SC_NEW_TRACK_MARK_START ||
        id == SC_ROWING_TRAIN)
        return 25;
    if (screen_needs_gps(id)) return g.gps_rate_hz;
    return 1;
}

static void windowed(int len, int sel, int K, int *start, int *end) {
    if (len <= K) { *start = 0; *end = len; return; }
    int st = sel - K / 2;
    if (st < 0) st = 0;
    if (st > len - K) st = len - K;
    *start = st; *end = st + K;
}

static const char *fix_str(int fix) {
    return fix == 2 ? "3D FIX" : (fix == 1 ? "2D FIX" : "NO FIX");
}

/* ================= HOME ================= */
static void draw_home_logo(int x, int y, int idx) {
    row_ui_draw_home_icon(x, y, idx);
}


static void draw_f1_logo(int x, int y, int idx) {
    row_ui_draw_home_icon(x, y, idx);
}

static bool blink_fast(void) {
    return ((int)(g.now / 350.0f) & 1) != 0;
}

static void blink_box(int x, int y, int w, int h, const char *text, uint16_t accent) {
    if (blink_fast()) {
        gfx_pxbox(x, y, w, h, accent, 1, PAL.seltint);
        gfx_text_center(x + w / 2, y + (h - 7) / 2, text, accent, 1);
    } else {
        gfx_rect(x, y, w, h, PAL.line);
    }
}

/* ================= Formula 1 visual language ================= */
static bool f1_ui(void) { return g.ui_style != 0; }

static void f1_checker(int x, int y, int w, int h, int cell, uint16_t a, uint16_t b) {
    for (int yy = 0; yy < h; yy += cell) {
        for (int xx = 0; xx < w; xx += cell) {
            uint16_t c = (((xx / cell) + (yy / cell)) & 1) ? a : b;
            gfx_fill(x + xx, y + yy, cell, cell, c);
        }
    }
}

static uint16_t f1_dark(uint16_t c, int pct) {
    int r = (c >> 11) & 0x1f, g = (c >> 5) & 0x3f, b = c & 0x1f;
    r = r * pct / 100; g = g * pct / 100; b = b * pct / 100;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Selected card: a light team-colour wash, not a near-black tint. */
static uint16_t f1_selected(uint16_t c) {
    int r = (c >> 11) & 0x1f, g = (c >> 5) & 0x3f, b = c & 0x1f;
    int pr = (PAL.panel >> 11) & 0x1f, pg = (PAL.panel >> 5) & 0x3f, pb = PAL.panel & 0x1f;
    r = (r * 55 + 31 * 15 + pr * 30) / 100;
    g = (g * 55 + 63 * 15 + pg * 30) / 100;
    b = (b * 55 + 31 * 15 + pb * 30) / 100;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void f1_panel(int x, int y, int w, int h, bool on, uint16_t accent) {
    if (on) {
        /* Drop shadow + a deeper accent wash make the selected card read as
         * a physical foreground tile instead of just another outline. */
        gfx_fill(x + 5, y + 6, w, h, f1_dark(accent, 18));
        gfx_fill(x + 2, y + 3, w, h, f1_dark(accent, 8));
    }
    gfx_fill(x, y, w, h, on ? f1_selected(accent) : PAL.panel);
    gfx_rect(x, y, w, h, on ? accent : PAL.line);
    if (on) gfx_rect(x + 1, y + 1, w - 2, h - 2, accent);
    gfx_fill(x, y, 4, h, accent);
    gfx_fill(x + 4, y, w - 4, on ? 3 : 2, on ? PAL.white : PAL.line2);
    /* small clipped top-right corner, the F1 broadcast-card cue */
    for (int i = 0; i < 7; i++) gfx_hline(x + w - 8 + i, y + i, 8 - i, PAL.stage);
}

static void f1_header(const char *title) {
    gfx_fill(0, 0, CW, 4, PAL.cyan);
    f1_checker(CW - 34, 7, 28, 12, 4, PAL.white, PAL.stage);
    gfx_text(8, 8, title, PAL.white, 2);
}

static void f1_icon(int kind, int x, int y, uint16_t accent) {
    gfx_rect(x, y, 55, 55, PAL.line2);
    gfx_fill(x + 1, y + 1, 53, 53, PAL.stage);
    int cx = x + 27, cy = y + 27;
    if (kind == 0) {                 /* checkered flag */
        gfx_fill(cx - 14, cy - 17, 3, 34, accent);
        f1_checker(cx - 7, cy - 16, 20, 20, 4, PAL.white, PAL.line2);
    } else if (kind == 1) {          /* compass / nav */
        int ax[4] = {cx, cx + 12, cx, cx - 12};
        int ay[4] = {cy - 20, cy + 15, cy + 7, cy + 15};
        gfx_poly_fill(ax, ay, 4, accent);
        int bx[4] = {cx, cx + 4, cx, cx - 4};
        int by[4] = {cy - 10, cy + 7, cy + 3, cy + 7};
        gfx_poly_fill(bx, by, 4, PAL.stage);
    } else if (kind == 2) {          /* music note */
        gfx_disc(cx - 7, cy + 9, 10, accent);
        gfx_fill(cx + 1, cy - 17, 4, 25, accent);
        int ax[3] = {cx + 1, cx + 20, cx + 1};
        int ay[3] = {cy - 17, cy - 10, cy - 4};
        gfx_poly_fill(ax, ay, 3, accent);
    } else {                         /* setup / gear */
        gfx_circle(cx, cy, 13, accent);
        gfx_circle(cx, cy, 9, accent);
        gfx_disc(cx, cy, 4, accent);
        for (int i = 0; i < 8; i++) {
            float a = (float)i * (float)M_PI / 4.0f;
            gfx_line(cx + (int)(cosf(a) * 11), cy + (int)(sinf(a) * 11),
                     cx + (int)(cosf(a) * 20), cy + (int)(sinf(a) * 20), accent);
        }
    }
}

static int home_index_clamped(void) {
    if (g.homeIndex < 0 || g.homeIndex >= 4) {
        g.homeIndex = 0;
    }
    return g.homeIndex;
}

static int home_cache_key(void) {
    int idx = g.homeIndex;
    if (idx < 0 || idx >= 4) idx = 0;
    uint32_t h = 2166136261u;
    #define KH(v) do { h ^= (uint32_t)(v); h *= 16777619u; } while (0)
    KH(idx); KH(g.ui_style); KH(g.theme_light); KH(g.set_lang);
    KH(app_chrome_key());
    #undef KH
    return (int)h;
}

static void render_home_f1(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    /* carbon diagonal texture, intentionally very low contrast */
    for (int i = -CH; i < CW; i += 12) {
        gfx_line(i, 0, i + CH, CH, PAL.line2);
    }
    /* Brand header (no MAIN MENU subtitle); checker kept clear of battery pill. */
    gfx_fill(0, 0, CW, 4, PAL.cyan);
    gfx_text(8, 8, "RACEBRICK", PAL.white, 2);
    int brand_w = gfx_text_w("RACEBRICK", 2);
    f1_checker(8 + brand_w + 10, 8, 20, 12, 4, PAL.white, PAL.stage);

    static const char *items[4] = {"SPORTS", "NAVIGATION", "MEDIA", "SETTINGS"};
    static const char *nums[4] = {"01", "02", "03", "04"};
    static const uint16_t accents[4] = {HOMEF1_RED, HOMEF1_TEAL,
                                        HOMEF1_ORANGE, HOMEF1_SILVER};
    int sel = home_index_clamped();
    const int margin = 8, gap = 2;
    const int top = 27, bottom = CH - 6;
    const int h = (bottom - top - gap * 3) / 4;
    for (int i = 0; i < 4; i++) {
        int y = top + i * (h + gap);
        bool on = i == sel;
        f1_panel(margin, y, CW - margin * 2, h, on, accents[i]);
        int isz = h - 2;
        if (isz < 20) isz = 20;
        row_ui_draw_home_icon_rect(margin + 8, y + (h - isz) / 2, i, isz, isz);
        int tx = margin + 8 + isz + 10;
        int ty = y + (h - 25) / 2;
        gfx_text(tx, ty, items[i], on ? PAL.white : PAL.text, 3);
        gfx_text_right(CW - margin - 10, y + (h - 9) / 2, nums[i],
                       on ? accents[i] : PAL.dim, 0);
    }
}

static void render_home_draw(void) {
    if (f1_ui()) { render_home_f1(); return; }
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(10, 2, "RACEBRICK", PAL.white, 2);
    gfx_fill(10, 20, 102, 3, PAL.cyan);
    gfx_fill(114, 20, 18, 3, PAL.dim);

    static const char *items[4] = {"SPORTS", "NAVIGATION", "MEDIA", "SETTINGS"};
    static const char *nums[4] = {"01", "02", "03", "04"};
    int sel = home_index_clamped();
    const int margin = 8, gap = 2;
    const int top = 27, bottom = CH - 1;
    const int h = (bottom - top - gap * 3) / 4;
    for (int i = 0; i < 4; i++) {
        int y = top + i * (h + gap);
        bool on = i == sel;
        panel_box(margin + 6, y, CW - (margin + 6) * 2, h, on, false);
        if (on) {
            gfx_fill(margin + 9, y + 3, 4, h - 6, PAL.cyan);
            gfx_fill(margin + 9, y + 3, CW - (margin + 6) * 2 - 6, 3, PAL.cyan);
        }
        int isz = h - 2;
        if (isz < 20) isz = 20;
        row_ui_draw_home_icon_rect(margin + 14, y + (h - isz) / 2, i, isz, isz);
        int tx = margin + 14 + isz + 12;
        gfx_text(tx, y + (h - 11) / 2, nums[i], on ? PAL.cyan : PAL.dim, 1);
        gfx_text(tx + 26, y + (h - 21) / 2, items[i], on ? PAL.cyan : PAL.white, 3);
    }
}

static uint16_t *s_home_cache;
static int s_home_cache_key = -1;

static void render_home(void) {
    int key = home_cache_key();
    size_t fb_bytes = (size_t)LCD_W * LCD_H * sizeof(uint16_t);
    if (s_home_cache && s_home_cache_key == key) {
        /* gfx_clear() defers the full-screen clear until the next draw call;
         * flush it first or chrome fills would wipe the restored cache. */
        gfx_flush_pending();
        memcpy(gfx_fb(), s_home_cache, fb_bytes);
        return;
    }
    render_home_draw();
    if (!s_home_cache) {
        s_home_cache = (uint16_t *)heap_caps_malloc(
            fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_home_cache) {
        memcpy(s_home_cache, gfx_fb(), fb_bytes);
        s_home_cache_key = key;
    }
}

bool screens_home_cache_valid(void) {
    if (!s_home_cache) return false;
    int key = home_cache_key();
    return s_home_cache_key == key;
}

static void render_race_menu(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("RACE", 6);
    static const char *items[4] = {"START RACE", "RACE LOG", "TRACKS", "PERFORMANCE"};
    static const char *subs[4] = {"NEW / RECORDED", "PAST RACES", "TRACK MANAGEMENT", "0-100 / 100-0"};
    const int top = 38, bottom = HINT_Y - 4;
    const int h = (bottom - top) / 4;
    int y = top;
    for (int i = 0; i < 4; i++) {
        bool on = i == g.sel;
        int ph = h - 4;
        int ty = y + (ph - 30) / 2;
        panel_box(18, y, CW - 36, ph, on, false);
        gfx_text(30, ty, items[i], on ? PAL.cyan : PAL.text, 2);
        gfx_text(30, ty + 18, subs[i], PAL.dim, 0);
        y += h;
    }
    hint_c("ROTATE SELECT - PUSH OPEN - BACK", HINT_Y);
}

static void render_nav_menu(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("NAVIGATION", 6);
    static const char *items[2] = {"NAVIGATION", "SATELLITE POSITION"};
    static const char *subs[2] = {"PHONE MAP / ROUTE", "LIVE LOCATION IMAGERY"};
    const int top = 56, bottom = HINT_Y - 4;
    const int h = (bottom - top) / 2;
    int y = top;
    for (int i = 0; i < 2; i++) {
        bool on = i == g.sel;
        int ph = h - 4;
        int ty = y + (ph - 34) / 2;
        panel_box(18, y, CW - 36, ph, on, false);
        gfx_text(30, ty, items[i], on ? PAL.cyan : PAL.text, 2);
        gfx_text(30, ty + 19, subs[i], PAL.dim, 0);
        y += h;
    }
    hint_c("ROTATE SELECT - PUSH OPEN - BACK", HINT_Y);
}

/* ================= PERFORMANCE (0-100 / 100-0) ================= */
static float s_perf_gfwd = 0;
static perf_trig_t s_perf_trig;
static float s_perf_prev_spd = 0;

/* Signed forward acceleration is needed for custom ranges: accelerating
 * custom ranges trigger on positive G, decelerating ranges on negative G. */
static bool perf_read_g2(float *gmag, float *gfwd) {
    float ax, ay, az, gx, gy, gz, tp;
    if (!g.imu_ok || !mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp)) return false;
    float hr, hf, hu;
    if (!app_imu_axes(ax, ay, az, &hr, &hf, &hu)) return false;
    *gfwd = hf;
    *gmag = sqrtf(hr * hr + hf * hf);
    return true;
}

static bool perf_read_g(float *gmag) {
    float gfwd;
    return perf_read_g2(gmag, &gfwd);
}

static void perf_range(int *a, int *b) {
    if (g.perf_mode == 0) { *a = 0; *b = 100; }
    else if (g.perf_mode == 1) { *a = 100; *b = 0; }
    else { *a = g.perf_speed_a; *b = g.perf_speed_b; }
}

static const char *perf_armed_status(bool accel, int start) {
    if (s_perf_trig.phase == PERF_TRIG_READY)
        return accel ? "ARMED - ACCEL!" : "ARMED - BRAKE!";
    if (s_perf_trig.phase == PERF_TRIG_STILL)
        return (accel && start <= 0) ? "ARMED - STILL" : "ARMED - HOLD SPEED";
    if (accel && start <= 0) return "ARMED - WAIT 0 KM/H";
    return "ARMED - WAIT START";
}

static void perf_update(float dt) {
    (void)dt;
    gps_state_t *gp = gps_get();
    float spd = gp->speed_kmh;

    float live_g = 0, live_fwd = 0;
    bool g_ok = perf_read_g2(&live_g, &live_fwd);
    if (g_ok) s_perf_gfwd = live_fwd;

    if (g.perf_state == 1) {
        int start = 0, end = 100;
        perf_range(&start, &end);
        bool accel = start < end;
        float th = (float)g.perf_trig_g100 / 100.0f;
        /* Strict start condition + debounce + fresh threshold crossing.
         * Accelerating runs need a true standstill (<=0.5 km/h); braking
         * runs need the configured start speed held (0.5 km/h tolerance).
         * A high G from earlier driving/braking never triggers until the
         * vehicle has been still/holding long enough, a low-G baseline was
         * sampled, and G crosses the threshold again from that baseline. */
        int64_t now_ms = esp_timer_get_time() / 1000;
        bool trig = false;
        if (g_ok)
            trig = perf_trig_step(&s_perf_trig, accel, (float)start, th,
                                  spd, live_fwd, now_ms);
        else
            perf_trig_reset(&s_perf_trig);
        if (trig) {
            g.perf_t0_us = esp_timer_get_time();
            g.perf_speed0 = spd;
            g.perf_time = 0;
            g.perf_dist = 0;
            g.perf_curve_n = 0;
            g.perf_curve[g.perf_curve_n++] = (perf_sample_t){
                0, (int16_t)lroundf(spd * 10.0f),
                (int16_t)lroundf(live_fwd * 100.0f)
            };
            g.perf_state = 2;
        }
    } else if (g.perf_state == 2) {
        g.perf_time = (float)(esp_timer_get_time() - g.perf_t0_us) / 1e6f;
        g.perf_dist += (spd / 3.6f) * dt;
        int start = 0, end = 100;
        perf_range(&start, &end);
        bool accel = start < end;
        bool done = accel ? (spd >= (float)end) : (spd <= (float)end + 1.0f);
        int t_ms = (int)lroundf(g.perf_time * 1000.0f);
        int last_ms = g.perf_curve_n ? g.perf_curve[g.perf_curve_n - 1].t_ms : -1000;
        if (g.perf_curve_n < PERF_CURVE_POINTS && t_ms - last_ms >= 250) {
            g.perf_curve[g.perf_curve_n++] = (perf_sample_t){
                (uint16_t)(t_ms > 65535 ? 65535 : t_ms),
                (int16_t)lroundf(spd * 10.0f),
                (int16_t)lroundf(live_fwd * 100.0f)
            };
        }
        if (done) {
            g.perf_state = 3;
            perf_trig_reset(&s_perf_trig);
            app_perf_record_add(g.perf_mode, start, end, g.perf_time, g.perf_dist,
                                g.perf_curve, g.perf_curve_n);
        } else if (g.perf_time > 30.0f) {
            g.perf_state = 0;
            g.perf_time = 0;
            g.perf_dist = 0;
            g.perf_curve_n = 0;
            perf_trig_reset(&s_perf_trig);
        }
    }
}
static void render_perf_records(void) {
    char b[48], b2[32];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(6, 2, "PERFORMANCE RECORDS", PAL.cyan, 1);
    gfx_text_right(TOP_R, 2, g.perf_rec_n ? "ROTATE - BACK" : "BACK", PAL.dim, 0);
    if (g.perf_rec_n == 0) {
        gfx_text_center(CW / 2, 100, "NO RECORDS", PAL.dim, 2);
        gfx_text_center(CW / 2, 130, "COMPLETE A PERFORMANCE RUN", PAL.dim, 0);
        return;
    }
    if (g.sel >= g.perf_rec_n) g.sel = g.perf_rec_n - 1;
    int start, end;
    windowed(g.perf_rec_n, g.sel, 5, &start, &end);
    for (int i = start; i < end; i++) {
        perf_record_t *r = &g.perf_records[i];
        int y = 22 + (i - start) * 37;
        bool sel = i == g.sel;
        gfx_pxbox(6, y, CW - 12, 33, sel ? PAL.cyan : PAL.line, 1,
                  sel ? PAL.seltint : PAL.surface);
        const char *mode = r->mode == 0 ? "0-100" :
                           (r->mode == 1 ? "100-0" : "CUSTOM");
        snprintf(b, sizeof b, "%s  %d-%d KM/H", mode, r->speed_a, r->speed_b);
        gfx_text(12, y + 3, b, sel ? PAL.white : PAL.text, 1);
        u_fmt_time(b2, sizeof b2, r->seconds);
        snprintf(b, sizeof b, "%s   %.0f M", b2, (double)r->distance_m);
        gfx_text_right(CW - 12, y + 3, b, r->mode == 1 ? PAL.orange : PAL.cyan, 0);
        gfx_text(12, y + 18, i == 0 ? "LATEST" : "RECORD", PAL.dim, 0);
    }
    gfx_text_center(CW / 2, HINT_Y, "ROTATE SELECT   PUSH DETAIL   BACK", PAL.dim, 0);
}

static void render_perf_record_detail(void) {
    if (g.perf_rec_n <= 0) {
        gfx_fill(0, 0, CW, CH, PAL.stage);
        gfx_text_center(CW / 2, 100, "NO RECORDS", PAL.dim, 2);
        gfx_text_center(CW / 2, HINT_Y, "BACK", PAL.dim, 0);
        return;
    }
    if (g.sel < 0) g.sel = 0;
    if (g.sel >= g.perf_rec_n) g.sel = g.perf_rec_n - 1;
    perf_record_t *r = &g.perf_records[g.sel];
    char b[48], b2[32];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(6, 2, "PERF RECORD", PAL.cyan, 1);
    gfx_text_right(TOP_R, 2, r->car[0] ? r->car : "unknown", PAL.text, 1);
    const char *mode = r->mode == 0 ? "0-100" : (r->mode == 1 ? "100-0" : "CUSTOM");
    snprintf(b, sizeof b, "%s  %d-%d KM/H", mode, r->speed_a, r->speed_b);
    gfx_text(6, 17, b, PAL.dim, 0);
    u_fmt_time(b2, sizeof b2, r->seconds);
    snprintf(b, sizeof b, "%s   %.0f M", b2, (double)r->distance_m);
    gfx_text(6, 30, b, PAL.text, 0);

    int gx = 22, gy = 54, gw = CW - 38, gh = HINT_Y - 16 - 54;
    gfx_rect(gx, gy, gw, gh, PAL.line);
    gfx_text(gx, gy + gh + 2, "TIME", PAL.dim, 0);
    gfx_text(gx + gw - 10, gy - 12, "SPEED", PAL.cyan, 0);
    gfx_text(gx + gw - 70, gy - 12, "G", PAL.yellow, 0);
    for (int i = 1; i < 4; i++) {
        int y = gy + gh * i / 4;
        gfx_hline(gx + 1, y, gw - 2, PAL.line2);
    }
    if (r->sample_count < 2) {
        gfx_text_center(gx + gw / 2, gy + gh / 2, "NO CURVE DATA", PAL.dim, 1);
    } else {
        int max_t = r->samples[r->sample_count - 1].t_ms;
        if (max_t < 1) max_t = 1;
        int max_sp = 1, max_g = 1;
        for (int i = 0; i < r->sample_count; i++) {
            if (r->samples[i].speed10 > max_sp) max_sp = r->samples[i].speed10;
            int ag = abs(r->samples[i].g100);
            if (ag > max_g) max_g = ag;
        }
        int px = gx + 1, py = gy + gh - 1;
        int pgx = gx + 1, pgy = gy + gh / 2;
        for (int i = 0; i < r->sample_count; i++) {
            perf_sample_t *s = &r->samples[i];
            int x = gx + 1 + (int)((int64_t)(gw - 2) * s->t_ms / max_t);
            int y = gy + gh - 2 - (int)((int64_t)(gh - 4) * s->speed10 / max_sp);
            int gy2 = gy + gh / 2 - (int)((int64_t)(gh / 2 - 2) * s->g100 / max_g);
            if (i > 0) {
                gfx_line(px, py, x, y, PAL.cyan);
                gfx_line(pgx, pgy, x, gy2, PAL.yellow);
            }
            px = x; py = y; pgx = x; pgy = gy2;
        }
        snprintf(b, sizeof b, "MAX %d KM/H", (max_sp + 9) / 10);
        gfx_text_right(gx + gw, gy + 4, b, PAL.cyan, 0);
    }
    gfx_text_center(CW / 2, HINT_Y, "ROTATE RECORD - BACK", PAL.dim, 0);
}

static void render_perf_mode_boxes(void) {
    const int mw = (CW - UI_MX * 2 - UI_GAP * 2) / 3;
    static const char *modes[3] = {"0-100", "100-0", "CUSTOM"};
    bool flash = !g.entered && ((int)(g.now / 260) % 2 == 0);
    for (int i = 0; i < 3; i++) {
        int mx = UI_MX + i * (mw + UI_GAP);
        int selected = g.entered ? g.perf_mode : g.perf_mode_sel;
        bool on = selected == i;
        panel_box(mx, 24, mw, 27, on, false);
        if (on) {
            gfx_fill(mx + 2, 26, mw - 4, 23,
                     (g.entered || flash) ? PAL.seltint : PAL.surface2);
            gfx_rect(mx + 1, 25, mw - 2, 25, on ? PAL.cyan : PAL.line);
        }
        gfx_text_center(mx + mw / 2, 34, modes[i], on ? PAL.cyan : PAL.dim, 1);
    }
}

static void render_perf_edit(void) {
    int field = g.perf_edit_field;
    int value = field == 0 ? g.perf_speed_a : g.perf_speed_b;
    int old = g.perf_edit_old;
    char vs[16], os[16];
    snprintf(vs, sizeof vs, "%d", value);
    snprintf(os, sizeof os, "%d", old);
    int bw = 232, bh = 132;
    int bx = (CW - bw) / 2, by = (CH - bh) / 2;
    gfx_dim(0, 0, CW, CH, PAL.statusbg);
    gfx_pxbox(bx, by, bw, bh, PAL.cyan, 1, PAL.panel);
    gfx_text_center(CW / 2, by + 12, field == 0 ? "START SPEED" : "END SPEED", PAL.dim, 1);
    int cy = by + 60;
    float a = g.perf_edit_anim;
    int oldY, newY;
    if (g.perf_edit_dir > 0) {
        oldY = cy - (int)((1.0f - a) * 24.0f);
        newY = cy + (int)(a * 24.0f);
    } else {
        oldY = cy + (int)((1.0f - a) * 24.0f);
        newY = cy - (int)(a * 24.0f);
    }
    if (a > 0.02f) gfx_text_center(CW / 2, oldY - 12, os, PAL.glyphoff, 4);
    gfx_text_center(CW / 2, newY - 12, vs, PAL.white, 5);
    gfx_text_center(CW / 2, by + bh - 24, "ROTATE ADJUST", PAL.dim, 0);
    gfx_text_center(CW / 2, by + bh - 12, "PUSH OK - BACK CANCEL", PAL.dim, 0);
}

/* Armed/running Performance warning background, coordinated with the theme.
 * Light themes use pale amber; dark themes use dark amber so text, panels
 * and status pills keep their contrast. */
static uint16_t perf_warn_bg(void) {
    if (theme_is_light()) return RGB565(0xff, 0xf1, 0xc0);
    return RGB565(0x2b, 0x22, 0x09);
}

static uint16_t perf_page_bg(void) {
    bool warn = g.entered && (g.perf_state == 1 || g.perf_state == 2);
    return warn ? perf_warn_bg() : PAL.stage;
}

static uint16_t perf_warn_fg(uint16_t c, bool warn) {
    if (!warn || !theme_is_light()) return c;
    if (c == PAL.yellow) return RGB565(0x8a, 0x4f, 0x00);
    if (c == PAL.green)  return RGB565(0x07, 0x6b, 0x2f);
    if (c == PAL.cyan)   return theme_style() ? PAL.cyan : RGB565(0x06, 0x5e, 0x57);
    return c;
}

static void render_perf(void) {
    gps_state_t *gp = gps_get();
    char b[32], b2[32];
    bool warn = g.entered && (g.perf_state == 1 || g.perf_state == 2);
    uint16_t bg = perf_page_bg();
    uint16_t lbl_c = warn ? PAL.text : PAL.dim;
    gfx_fill(0, 0, CW, CH, bg);
    gfx_text(6, 2, "PERFORMANCE", PAL.cyan, 1);

    if (!g.entered) {
        static const char *modes[3] = {"0-100", "100-0", "CUSTOM"};
        const int top = 44, bottom = HINT_Y - 4, gap = 8;
        const int h = (bottom - top - gap * 2) / 3;
        for (int i = 0; i < 3; i++) {
            int y = top + i * (h + gap);
            bool on = g.perf_mode_sel == i;
            panel_box(30, y, CW - 60, h, on, false);
            if (on) gfx_rect(29, y - 1, CW - 58, h + 2, PAL.cyan);
            gfx_text_center(CW / 2, y + (h - 14) / 2, modes[i],
                            on ? PAL.cyan : PAL.white, 2);
        }
        gfx_text_center(CW / 2, HINT_Y, "ROTATE SELECT MODE - PUSH ENTER - BACK", PAL.dim, 0);
        return;
    }
    render_perf_mode_boxes();

    if (g.perf_mode == 2 && g.perf_state == 0) {
        /* Custom setup: values + CONFIRM only, no speed/time. */
        bool fa = g.perf_custom_focus == 0;
        bool fb = g.perf_custom_focus == 1;
        bool fc = g.perf_custom_focus == 2;
        const int pw = (CW - UI_MX * 2 - UI_GAP) / 2;
        const int py = 70, pht = 70;
        const int x1 = UI_MX, x2 = UI_MX + pw + UI_GAP;
        panel_box(x1, py, pw, pht, fa, false);
        panel_box(x2, py, pw, pht, fb, false);
        if (fa) gfx_rect(x1 - 1, py - 1, pw + 2, pht + 2, PAL.cyan);
        if (fb) gfx_rect(x2 - 1, py - 1, pw + 2, pht + 2, PAL.cyan);
        gfx_text(x1 + 10, py + 8, "START", fa ? PAL.white : PAL.dim, 1);
        gfx_text(x2 + 10, py + 8, "END", fb ? PAL.white : PAL.dim, 1);
        snprintf(b, sizeof b, "%d", g.perf_speed_a);
        gfx_text_right(x1 + pw - 8, py + 26, b, fa ? PAL.cyan : PAL.text, 3);
        snprintf(b, sizeof b, "%d", g.perf_speed_b);
        gfx_text_right(x2 + pw - 8, py + 26, b, fb ? PAL.cyan : PAL.text, 3);
        gfx_text_center(CW / 2, py + pht + 12,
                        g.perf_speed_a < g.perf_speed_b ? "ACCELERATE" : "DECELERATE",
                        PAL.green, 0);
        const int cw2 = 240, cy2 = py + pht + 28, chh = 36;
        panel_box((CW - cw2) / 2, cy2, cw2, chh, fc, false);
        if (fc) gfx_rect((CW - cw2) / 2 - 1, cy2 - 1, cw2 + 2, chh + 2, PAL.cyan);
        gfx_text_center(CW / 2, cy2 + (chh - 16) / 2, "CONFIRM", fc ? PAL.cyan : PAL.text, 2);
        gfx_text_center(CW / 2, HINT_Y, "ROTATE FOCUS - PUSH EDIT/CONFIRM - BACK", PAL.dim, 0);
        if (g.perf_edit) render_perf_edit();
        return;
    }

    /* Unified two-column telemetry: SPEED on the left, TIME/DIST/G on the
     * right. Labels share x/baseline; values share x and font row. DIST uses
     * scale 3 so the large value stays readable and clear of G/status. */
    const int col_l = 18;
    const int col_r = CW / 2 + 10;
    const int lbl_y = 56;
    const int val_y = 73;
    const int time_y = val_y + 8;
    gfx_text(col_l, lbl_y, "SPEED", lbl_c, 0);
    snprintf(b, sizeof b, "%d", (int)lroundf(gp->speed_kmh));
    gfx_text(col_l, val_y, b, PAL.white, 5);
    gfx_text(col_l, 116, "KM/H", lbl_c, 1);
    gfx_text(col_r, lbl_y, "TIME", lbl_c, 0);
    float t = (g.perf_state == 2) ? (float)(esp_timer_get_time() - g.perf_t0_us) / 1e6f : g.perf_time;
    snprintf(b, sizeof b, "%.3f", t);
    gfx_text(col_r, time_y, b, g.perf_state == 3 ? PAL.gold : PAL.white, 4);
    gfx_text(col_r, 109, "DIST", lbl_c, 0);
    snprintf(b, sizeof b, "%.0f M", (double)g.perf_dist);
    gfx_text(col_r, 124, b, PAL.white, 3);
    gfx_text(col_r, 151, "G", lbl_c, 0);
    snprintf(b, sizeof b, "%+.2f / %.2f", s_perf_gfwd, g.perf_trig_g100 / 100.0f);
    gfx_text(col_r, 166, b, PAL.text, 1);

    bool has_fix = (gp->fix_type >= 1 && gp->has_pos);
    const char *st;
    uint16_t sc;
    if (!has_fix) { st = "NEED GPS FIX"; sc = PAL.red; }
    else switch (g.perf_state) {
    case 1: {
        int ra = 0, rb = 100;
        perf_range(&ra, &rb);
        bool accel = ra < rb;
        st = perf_armed_status(accel, ra);
        sc = s_perf_trig.phase == PERF_TRIG_READY ? PAL.green : PAL.yellow;
        break;
    }
    case 2: st = "RUNNING"; sc = PAL.cyan; break;
    case 3: st = "DONE"; sc = PAL.gold; break;
    default: st = "PUSH TO ARM"; sc = PAL.dim; break;
    }
    sc = perf_warn_fg(sc, warn);
    gfx_text_center(CW / 2, HINT_Y - 24, st, sc, 1);
    if (!has_fix) gfx_text(6, HINT_Y, "PUSH: GPS DEBUG (ACQUIRE) - BACK", PAL.orange, 0);
    else if (g.perf_state == 0 || g.perf_state == 3)
        gfx_text_center(CW / 2, HINT_Y, "PUSH ARM - ROT RECORDS/MODE - BACK", PAL.dim, 0);
    else
        gfx_text(6, HINT_Y, "PUSH CANCEL - BACK", PAL.dim, 0);
    if (g.perf_edit) render_perf_edit();
}

/* ================= LOCATION (real-time pixel road map) ================= */
static int nav_style_idx(void) {
    if (g.nav_mode == 1) return 1;                 /* satellite */
    if (g.nav_mode == 2) return g.nav_sat <= 30 ? 2 : (g.nav_sat <= 60 ? 3 : 4);
    return 0;                                      /* road */
}

#define NAV_SPEED_GREEN RGB565(0x44, 0xff, 0x44)

static void nav_pill_shape(int x, int y, int w, int h, uint16_t c) {
    int r = h / 2;
    gfx_fill(x + r, y, w - 2 * r, h, c);
    gfx_disc(x + r, y + r, r, c);
    gfx_disc(x + w - r - 1, y + r, r, c);
}

static void nav_pill(int right, int y, const char *s) {
    int w = gfx_text_w(s, 0) + 12;
    int h = 13;
    int x = right - w;
    uint16_t white = RGB565(0xff, 0xff, 0xff);
    nav_pill_shape(x - 1, y - 1, w + 2, h + 2, 0x0000);
    nav_pill_shape(x, y, w, h, white);
    gfx_text(x + 6, y + 3, s, 0x0000, 0);
}

static void nav_info_line(bool full, int right, int y, const char *s, uint16_t color) {
    if (full) nav_pill(right, y, s);
    else gfx_text_right(right, y + 3, s, color, 0);
}

static void nav_apply_zoom(int dir) {
    nav_zoom_step(dir);
    g.nav_zoom = nav_zoom_level();
    app_save_settings();
    app_toast(dir > 0 ? "ZOOM IN" : "ZOOM OUT");
}

static void nav_apply_style(int i) {
    if (i == 0) g.nav_mode = 0;
    else if (i == 1) g.nav_mode = 1;
    else { g.nav_mode = 2; g.nav_sat = i == 2 ? 30 : (i == 3 ? 60 : 90); }
    nav_set_mode(g.nav_mode, g.nav_sat);
    app_save_settings();
}

static void draw_nav_menu(void) {
    if (!g.nav_menu) return;
    static const char *it_main[5] = {"REFRESH", "STYLE", "ZOOM IN", "ZOOM OUT", "FULLSCREEN"};
    static const char *it_style[5] = {"ROAD PIXEL", "SATELLITE", "BLEND 30%", "BLEND 60%", "BLEND 90%"};
    bool style = (g.nav_menu == 2);
    const char **items = style ? it_style : it_main;
    int n = 5;
    int bw = 176, rh = 18, top = 24;
    int bh = top + n * rh + 16;
    int bx = (CW - bw) / 2, by = (CH - bh) / 2;
    gfx_fill(bx, by, bw, bh, PAL.stage);
    gfx_rect(bx, by, bw, bh, PAL.cyan);
    gfx_text(bx + 8, by + 7, style ? "STYLE" : (g.nav_full ? "LOCATION FULL" : "LOCATION"), PAL.cyan, 1);
    for (int i = 0; i < n; i++) {
        int y = by + top + i * rh;
        if (i == g.nav_sel) gfx_fill(bx + 4, y - 2, bw - 8, rh - 2, PAL.seltint);
        gfx_text(bx + 12, y, items[i], i == g.nav_sel ? PAL.yellow : PAL.text, 1);
    }
    gfx_text(bx + 8, by + bh - 11, "ROTATE  PUSH OK", PAL.dim, 0);
}

static void render_nav(void) {
    gps_state_t *gp = gps_get();
    bool full = g.nav_full != 0;
    int map_w = full ? CW : NAV_IMG_SIZE;
    int map_h = full ? CH : NAV_IMG_SIZE;
    int map_x = full ? 0 : (CW - NAV_IMG_SIZE) / 2;   /* square map centred */
    char b[32];

    /* map image (server-rendered, heading-up, centred on us) */
    if (!g.entered) {
        gfx_fill(map_x, 0, map_w, map_h, PAL.mapbg);
        gfx_rect(map_x, 0, map_w, map_h, PAL.mapborder);
        gfx_text_center(map_x + map_w / 2, map_h / 2 - 30, "LOCATION", PAL.cyan, 2);
        gfx_text_center(map_x + map_w / 2, map_h / 2, "PUSH TO START", PAL.yellow, 1);
    } else {
        int mw = 0, mh = 0;
        const uint16_t *img = nav_frame_lock(&mw, &mh);
        if (full) {
            gfx_fill(0, 0, CW, CH, PAL.mapbg);
            if (img && mw > 0) {
                if (mw >= CW && mh >= CH) gfx_blit(0, 0, img, CW, CH, mw);
                else gfx_blit((CW - mw) / 2, (CH - mh) / 2, img, mw, mh, mw);
            }
        } else {
            gfx_fill(map_x, 0, NAV_IMG_SIZE, NAV_IMG_SIZE, PAL.mapbg);
            gfx_rect(map_x, 0, NAV_IMG_SIZE, NAV_IMG_SIZE, PAL.mapborder);
            if (img && mw > 0) {
                int ox = map_x + (NAV_IMG_SIZE - mw) / 2;
                int oy = (NAV_IMG_SIZE - mh) / 2;
                gfx_blit(ox, oy, img, mw, mh, mw);
            }
        }
        nav_frame_unlock();
        if (!img) {
            gfx_text_center(map_x + map_w / 2, map_h / 2,
                            nav_status() == 4 ? "NO WIFI" : (nav_status() == 5 ? "NO GPS FIX" : "MAP LOADING..."),
                            PAL.dim, 1);
        }

        /* self arrow (heading-up -> always points up) */
        int cx = full ? CW / 2 : map_x + NAV_IMG_SIZE / 2;
        int cy = full ? CH / 2 : NAV_IMG_SIZE / 2;
        int ax[3] = { cx, cx - 9, cx + 9 };
        int ay[3] = { cy - 12, cy + 9, cy + 9 };
        gfx_poly_fill(ax, ay, 3, PAL.cyan);
        gfx_line(cx, cy - 12, cx - 9, cy + 9, PAL.white);
        gfx_line(cx - 9, cy + 9, cx + 9, cy + 9, PAL.white);
        gfx_line(cx + 9, cy + 9, cx, cy - 12, PAL.white);
    }

    /* speed: bright green, top-right just below the status chrome */
    snprintf(b, sizeof b, "%d", (int)lroundf(gp->speed_kmh));
    int sw = gfx_text_w(b, 4);
    int sx = CW - 6 - sw;
    gfx_text(sx + 1, 25, b, 0x0000, 4);
    gfx_text(sx, 24, b, NAV_SPEED_GREEN, 4);
    gfx_text_right(CW - 6, 52, "KM/H", NAV_SPEED_GREEN, 1);

    /* secondary status: bottom-right, never overlapping the speed */
    char lines[3][24];
    uint16_t colors[3];
    int n = 0;

    if (gp->fix_type >= 1 && gp->has_pos) {
        snprintf(lines[n], sizeof lines[n], "%s %d", gp->fix_type == 2 ? "3D" : "2D", gp->sats_used);
        colors[n++] = PAL.green;
    } else {
        snprintf(lines[n], sizeof lines[n], "NO GPS");
        colors[n++] = PAL.red;
    }

    int st = nav_status();
    int age = nav_age_ms();
    if (st == 2) {
        if (nav_http_code()) snprintf(lines[n], sizeof lines[n], "HTTP %d", nav_http_code());
        else snprintf(lines[n], sizeof lines[n], "MAP ERR");
        colors[n++] = PAL.red;
    } else if (st == 3) {
        snprintf(lines[n], sizeof lines[n], "DECODE ERR");
        colors[n++] = PAL.red;
    } else if (st == 4) {
        snprintf(lines[n], sizeof lines[n], "NO WIFI");
        colors[n++] = PAL.red;
    } else if (st != 5) {
        if (st == 1 && age >= 0) {
            if (age < 1000) snprintf(lines[n], sizeof lines[n], "MAP %dms", age);
            else if (age < 10000) snprintf(lines[n], sizeof lines[n], "MAP %d.%ds", age / 1000, (age % 1000) / 100);
            else snprintf(lines[n], sizeof lines[n], "MAP %ds", age / 1000);
            colors[n++] = age < 3000 ? PAL.green : (age < 6000 ? PAL.yellow : PAL.red);
        } else {
            snprintf(lines[n], sizeof lines[n], "MAP...");
            colors[n++] = PAL.dim;
        }
    }

    if (g.entered) {
        snprintf(lines[n], sizeof lines[n], "PUSH MENU");
        colors[n++] = PAL.dim;
    }

    int right = CW - 5;
    int y = CH - 18 - 13;
    for (int i = n - 1; i >= 0; i--) {
        nav_info_line(full, right, y, lines[i], colors[i]);
        y -= 17;
    }

    draw_nav_menu();
}

/* ================= WIFI SETUP (SoftAP + phone web page) ================= */
static bool s_wifi_list_mode = false;
static int s_wifi_scan_sel = 0;

static bool wifi_is_saved(const char *ssid) {
    return netcfg_wifi_saved_has(ssid);
}

static void render_wifi_scan_list(void) {
    int n = netcfg_wifi_scan_count();
    gfx_fill(0, 0, CW, CH, PAL.stage);
    char title[40];
    snprintf(title, sizeof title, "WIFI NEARBY  %d", n);
    gfx_text(6, 2, title, PAL.cyan, 1);
    if (n <= 0) {
        gfx_text_center(CW / 2, 100, "NO NETWORKS", PAL.dim, 1);
        gfx_text(6, HINT_Y, "BACK RETRY", PAL.dim, 0);
        return;
    }
    if (s_wifi_scan_sel < 0) s_wifi_scan_sel = 0;
    if (s_wifi_scan_sel >= n) s_wifi_scan_sel = n - 1;
    int start, end;
    windowed(n, s_wifi_scan_sel, 6, &start, &end);
    const int y0 = 22, rh = (HINT_Y - 4 - y0) / 6;
    int y = y0;
    for (int i = start; i < end; i++) {
        char ssid[33], meta[48];
        int rssi = 0, auth = 0;
        if (!netcfg_wifi_scan_get(i, ssid, sizeof ssid, &rssi, &auth)) continue;
        bool saved = wifi_is_saved(ssid);
        bool on = i == s_wifi_scan_sel;
        panel_box(8, y, CW - 16, rh - 4, on, false);
        gfx_text(16, y + 1, ssid, saved ? PAL.green : PAL.white, 1);
        snprintf(meta, sizeof meta, "%d dBm  %s%s", rssi,
                 auth ? "LOCK" : "OPEN", saved ? "  SAVED" : "");
        gfx_text(16, y + 13, meta, saved ? PAL.green : PAL.dim, 0);
        y += rh;
    }
    gfx_text(6, HINT_Y, "ROTATE SELECT - PUSH CONNECT - BACK", PAL.dim, 0);
}

static void render_wifi_setup(void) {
    if (s_wifi_list_mode) { render_wifi_scan_list(); return; }
    char st[48];
    netcfg_status(st, sizeof st);
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(6, 2, "WIFI SETUP", PAL.cyan, 1);

    gfx_text(6, 20, "PUSH: scan nearby WiFi", PAL.white, 1);
    gfx_text(6, 38, "Green = saved / auto-connect", PAL.green, 0);
    gfx_text(6, 52, "White = needs phone setup", PAL.dim, 0);
    gfx_text(6, 76, "Phone AP: ", PAL.dim, 0);
    gfx_text(6, 90, netcfg_ap_ssid(), PAL.white, 1);
    gfx_text(6, 108, "pass: racebrick", PAL.dim, 0);
    gfx_text(6, 124, "DEVICE ID", PAL.dim, 0);
    gfx_text(6, 138, cloud_sync_uid(), PAL.cyan, 1);

    int sy = CH - 78;
    gfx_pxbox(6, sy, CW - 12, 40, PAL.line, 1, PAL.panel);
    gfx_text(12, sy + 5, "STATUS", PAL.dim, 0);
    gfx_text(12, sy + 20, st, netcfg_connected() ? PAL.green : PAL.yellow, 1);

    gfx_text(6, HINT_Y, "PUSH SCAN - BACK EXIT", PAL.dim, 0);
}

/* ================= TRACK GRID ================= */
#define TRACK_GRID_GAP 10
#define TRACK_GRID_X 10
#define TRACK_GRID_Y 20
#define TRACK_CARD_W ((CW - TRACK_GRID_X * 2 - TRACK_GRID_GAP) / 2)
#define TRACK_CARD_H (CH - 46 - TRACK_GRID_Y)

static void track_grid_move(int *idx, int n, int d, int lr) {
    if (!idx || n <= 0) return;
    int step = d ? d : lr;
    if (!step) return;
    *idx = ((*idx + step) % n + n) % n;
}

static void edit_cloud_sync_status(char *out, int cap, uint16_t *col) {
    if (!out || cap <= 0) return;
    uint16_t c = PAL.dim;
    if (cloud_sync_track_sync_busy()) {
        snprintf(out, (size_t)cap, "SYNCING...");
        c = PAL.yellow;
    } else if (!cloud_sync_bound_known() || !cloud_sync_bound()) {
        snprintf(out, (size_t)cap, "--");
    } else {
        int upd = 0, newer = 0, synced = 0, local = 0;
        for (int i = 0; i < g.ntracks; i++) {
            switch (cloud_sync_track_state(&g.tracks[i])) {
            case CLOUD_TRACK_UPDATE: upd++; break;
            case CLOUD_TRACK_LOCAL_NEWER: newer++; break;
            case CLOUD_TRACK_SYNCED: synced++; break;
            case CLOUD_TRACK_LOCAL_ONLY: local++; break;
            case CLOUD_TRACK_SYNCING: upd++; break;
            default: break;
            }
        }
        if (upd > 0) { snprintf(out, (size_t)cap, "%d UPDATE", upd); c = PAL.yellow; }
        else if (newer > 0) { snprintf(out, (size_t)cap, "%d LOCAL NEWER", newer); c = PAL.orange; }
        else if (synced > 0) { snprintf(out, (size_t)cap, "%d SYNCED", synced); c = PAL.green; }
        else if (local > 0) { snprintf(out, (size_t)cap, "%d LOCAL", local); c = PAL.dim; }
        else snprintf(out, (size_t)cap, "--");
    }
    if (col) *col = c;
}

static void draw_edit_sync_row(int y, int h, bool on) {
    panel_box(6, y, CW - 12, h, on, false);
    if (on) gfx_rect(5, y - 1, CW - 10, h + 2, PAL.cyan);
    int ty = y + (h - 11) / 2;
    gfx_text(14, ty, "CLOUD SYNC", on ? PAL.white : PAL.text, 1);
    char st[32];
    uint16_t sc = PAL.dim;
    edit_cloud_sync_status(st, sizeof st, &sc);
    gfx_text_right(CW - 16, ty, st, sc, 1);
}

/* TRACKS: 2 large cards per page. TRACK EDIT (edit_mode): a global CLOUD SYNC
 * row on top (g.sel==0) followed by one large card (g.sel-1) per page. */
static void render_track_grid(const char *title, int sel, bool edit_mode,
                              const char *right_info) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    int title_scale = UI_W > 320 ? 2 : 1;
    gfx_text(8, 2, title, PAL.cyan, title_scale);
    if (right_info && right_info[0]) {
        int tx = 8 + gfx_text_w(title, title_scale) + 10;
        gfx_text(tx, UI_W > 320 ? 4 : 3, right_info, PAL.dim, 0);
    }
    const int by = CH - 15;
    const int safe_r = CW - (UI_W > 320 ? 38 : 48);
    if (edit_mode) {
        if (sel < 0 || sel > g.ntracks) sel = 0;
        bool sync_on = (sel == 0);
        int tsel = sel - 1;
        draw_edit_sync_row(22, 22, sync_on);
        int start = 0, end = 0;
        if (g.ntracks > 0) {
            windowed(g.ntracks, tsel >= 0 ? tsel : 0, 1, &start, &end);
            const int top = 48, bottom = CH - 32, gap = 4;
            const int stride = bottom - top;
            const int ph = stride - gap;
            const int iw = (CW > 330) ? 168 : 144;
            const int ih = ph - 6;
            for (int i = start; i < end; i++) {
                track_t *t = &g.tracks[i];
                int y = top + (i - start) * stride;
                bool on = i == tsel;
                panel_box(6, y, CW - 12, ph, on, false);
                if (on) gfx_rect(5, y - 1, CW - 10, ph + 2, PAL.cyan);
                int ix = 10, iy = y + (ph - ih) / 2;
                map_draw_thumb(ix, iy, iw, ih, t, on ? PAL.yellow : PAL.curtrace);
                int tx = ix + iw + 10;
                int ty = y + (ph - 78) / 2;
                if (ty < y + 6) ty = y + 6;
                gfx_text(tx, ty, t->name, on ? PAL.white : PAL.text, 2);
                char line[48];
                snprintf(line, sizeof line, "%s %.0fm", t->geo ? "GPS" : "LOCAL",
                         (double)t->lengthM);
                gfx_text(tx, ty + 24, line, on ? PAL.text : PAL.dim, 2);
                gfx_text(tx, ty + 44, t->reverse ? "CCW" : "CW",
                         on ? PAL.text : PAL.dim, 2);
                {
                    uint16_t sc = PAL.dim;
                    const char *sl = cloud_track_ui_label(t, &sc);
                    char fb[32];
                    fit_text_width(fb, sizeof fb, sl, CW - 12 - tx, 0);
                    gfx_text(tx, ty + 62, fb, sc, 0);
                }
                if (on) gfx_text_right(CW - 14, y + (ph - 11) / 2, ">", PAL.cyan, 1);
            }
        } else {
            gfx_text_center(CW / 2, 100, "(NO TRACKS)", PAL.dim, 1);
        }
        hint_draw_fit_left(6, HINT_Y, TRACK_EDIT_HINTS,
                           N_HINTS(TRACK_EDIT_HINTS), CW - 12, 0);
        char page[16];
        if (tsel >= 0 && g.ntracks > 0)
            snprintf(page, sizeof page, "%d/%d", tsel + 1, g.ntracks);
        else
            snprintf(page, sizeof page, "-/%d", g.ntracks);
        int pw = gfx_text_w(page, 0);
        int px = safe_r - pw;
        gfx_text_right(safe_r, by, page, PAL.cyan, 0);
        if (start > 0) gfx_text(px - 14, by, "^", PAL.cyan, 0);
        if (end < g.ntracks) gfx_text(px - 26, by, "v", PAL.cyan, 0);
        return;
    }
    if (!g.ntracks) {
        hint_c("(NO TRACKS)", 100);
        return;
    }
    if (sel < 0) sel = 0;
    if (sel >= g.ntracks) sel = g.ntracks - 1;
    const int K = 2;
    int start, end;
    windowed(g.ntracks, sel, K, &start, &end);
    const int top = 22;
    const int bottom = CH - 32;   /* leave room for hint row + page/scroll row */
    const int gap = 4;
    const int stride = (bottom - top) / K;
    const int ph = stride - gap;
    const int iw = (CW > 330) ? 168 : 144;
    const int ih = ph - 6;
    for (int i = start; i < end; i++) {
        track_t *t = &g.tracks[i];
        int y = top + (i - start) * stride;
        bool on = i == sel;
        panel_box(6, y, CW - 12, ph, on, false);
        if (on) gfx_rect(5, y - 1, CW - 10, ph + 2, PAL.cyan);
        int ix = 10, iy = y + (ph - ih) / 2;
        map_draw_thumb(ix, iy, iw, ih, t, on ? PAL.yellow : PAL.curtrace);
        int tx = ix + iw + 10;
        int ty = y + 9;
        gfx_text(tx, ty, t->name, on ? PAL.white : PAL.text, 2);
        char line[48];
        snprintf(line, sizeof line, "%s %.0fm", t->geo ? "GPS" : "LOCAL",
                 (double)t->lengthM);
        gfx_text(tx, ty + 22, line, on ? PAL.text : PAL.dim, 2);
        gfx_text(tx, ty + 42, t->reverse ? "CCW" : "CW",
                 on ? PAL.text : PAL.dim, 2);
        {
            uint16_t sc = PAL.dim;
            const char *sl = cloud_track_ui_label(t, &sc);
            char fb[32];
            fit_text_width(fb, sizeof fb, sl, CW - 12 - tx, 0);
            gfx_text(tx, ty + 60, fb, sc, 0);
        }
        if (on) gfx_text_right(CW - 14, y + (ph - 11) / 2, ">", PAL.cyan, 1);
    }
    hint_draw_fit_left(6, HINT_Y, TRACK_LIST_HINTS,
                       N_HINTS(TRACK_LIST_HINTS), CW - 12, 0);
    char page[16];
    snprintf(page, sizeof page, "%d/%d", sel + 1, g.ntracks);
    int pw = gfx_text_w(page, 0);
    int px = safe_r - pw;
    gfx_text_right(safe_r, by, page, PAL.cyan, 0);
    if (start > 0) gfx_text(px - 14, by, "^", PAL.cyan, 0);
    if (end < g.ntracks) gfx_text(px - 26, by, "v", PAL.cyan, 0);
}

/* ================= TRACK EDIT ================= */
static void render_track_edit(void) {
    char info[32];
    snprintf(info, sizeof info, "%d/%d", g.ntracks, tstore_capacity());
    render_track_grid("TRACK EDIT", g.sel, true, info);
}

/* ================= SETTINGS ================= */
/* Keep every item ID stable (NVS keys/actions unchanged). SET_* IDs:
 * POWER SAVE=0, AUDIO OUT=1, BRIGHTNESS=2 .. 4G SPEED TEST=21 (22 items).
 * The visible structure is now: root (BRIGHTNESS, POWER SAVE + 5 categories),
 * category subpages, with a 4.5-row scrolling viewport. */
enum {
    SET_PS = 0, SET_AUDIOOUT, SET_BRIGHT, SET_LEDBR, SET_THEME, SET_WIFI, SET_BT,
    SET_SOUND, SET_GPS, SET_LAUNCHG, SET_IMUDBG, SET_GPSDBG, SET_CHINAMAP,
    SET_UISTYLE, SET_BTNDBG, SET_FLASH, SET_COVER, SET_MEDIACOL, SET_LANG,
    SET_RFANT, SET_4GTEST, SET_ACCOUNT, SETTINGS_COUNT
};
enum {
    SET_CAT_ROOT = 0, SET_CAT_DISPLAY = 1, SET_CAT_CONNECTIVITY = 2,
    SET_CAT_AUDIO = 3, SET_CAT_DRIVE = 4, SET_CAT_DEBUG = 5
};
static const char *settings_key(int i) {
    static const char *k[SETTINGS_COUNT] = {
        "POWER SAVE", "AUDIO OUT", "BRIGHTNESS", "LED BRIGHT", "THEME",
        "WIFI SETUP", "BLUETOOTH", "SOUND", "GPS RATE", "LAUNCH G",
        "IMU DEBUG", "GPS DEBUG", "CHINA MAP", "UI STYLE", "BTN DEBUG",
        "FLASH MAP", "COVER TEST", "MEDIA COLOR", "LANGUAGE", "RF ANTENNA",
        "4G SPEED TEST", "ACCOUNT"
    };
    if (i < 0 || i >= SETTINGS_COUNT) return "?";
    return k[i];
}
static void settings_val(int i, char *out) {
    switch (i) {
    case SET_PS: strcpy(out, g.power_save ? "ON" : "OFF"); break;
    case SET_AUDIOOUT: strcpy(out, g.audio_out ? "SPEAKER" : "HEADPHONE"); break;
    case SET_BRIGHT: snprintf(out, 16, "%d%%", app_effective_brightness()); break;
    case SET_LEDBR: snprintf(out, 16, "%d%%", app_effective_led_brightness()); break;
    case SET_THEME: strcpy(out, g.theme_light ? "LIGHT" : "DARK"); break;
    case SET_WIFI: strcpy(out, g.power_save ? "OFF" : ">"); break;
    case SET_BT:
        if (g.power_save) strcpy(out, "OFF");
        else strcpy(out, g.set_bt ? "ON" : "OFF");
        break;
    case SET_GPS: snprintf(out, 16, "%dHz", g.gps_rate_hz); break;
    case SET_LAUNCHG: snprintf(out, 16, "0.%02dG", g.perf_trig_g100); break;
    case SET_UISTYLE: strcpy(out, g.ui_style ? "FORMULA 1" : "PIXEL"); break;
    case SET_LANG: strcpy(out, g.set_lang ? "中文" : "ENGLISH"); break;
    case SET_RFANT: strcpy(out, g.set_rfant ? "EXT ANT" : "INT ANT"); break;
    case SET_ACCOUNT: strcpy(out, ">"); break;
    case SET_4GTEST:
        if (g.power_save) strcpy(out, "OFF");
        else if (g.fourg_testing || g.fourg_test_state == 1)
            strcpy(out, "TESTING...");
        else if (g.fourg_test_state == 2)
            snprintf(out, 16, "%d.%dKB/s", g.fourg_test_kbps10 / 10,
                     g.fourg_test_kbps10 % 10);
        else if (g.fourg_test_state == 3)
            strcpy(out, "4G FAIL");
        else
            strcpy(out, ">");
        break;
    default: strcpy(out, ">"); break;
    }
}

/* Root: BRIGHTNESS, POWER SAVE, then 5 category rows (root index 2..6 maps
 * to category 1..5). Subpage orders strictly follow the user-confirmed spec. */
static const int settings_display_ids[5] = {
    SET_THEME, SET_UISTYLE, SET_MEDIACOL, SET_LEDBR, SET_LANG
};
static const int settings_conn_ids[4] = {
    SET_WIFI, SET_BT, SET_RFANT, SET_4GTEST
};
static const int settings_audio_ids[2] = {
    SET_AUDIOOUT, SET_SOUND
};
static const int settings_drive_ids[2] = {
    SET_GPS, SET_LAUNCHG
};
static const int settings_debug_ids[6] = {
    SET_IMUDBG, SET_GPSDBG, SET_BTNDBG, SET_FLASH, SET_COVER, SET_CHINAMAP
};
static const char *settings_cat_names[5] = {
    "DISPLAY", "CONNECTIVITY", "AUDIO", "DRIVE & SENSORS", "DEBUG"
};
#define SETTINGS_ROOT_COUNT 8
#define SETTINGS_ROW_H 40
#define SETTINGS_VIEW_Y0 22
#define SETTINGS_VIEW_H 180   /* 4.5 rows: 4 full (160) + half (20) */

static int settings_page_len(void) {
    switch (g.settings_cat) {
    case SET_CAT_ROOT: return SETTINGS_ROOT_COUNT;
    case SET_CAT_DISPLAY: return 5;
    case SET_CAT_CONNECTIVITY: return 4;
    case SET_CAT_AUDIO: return 2;
    case SET_CAT_DRIVE: return 2;
    case SET_CAT_DEBUG: return 6;
    default: return SETTINGS_ROOT_COUNT;
    }
}
static int settings_item_id_at(int idx) {
    if (g.settings_cat == SET_CAT_ROOT) {
        if (idx == 0) return SET_BRIGHT;
        if (idx == 1) return SET_PS;
        if (idx == 2) return SET_ACCOUNT;
        return -1;   /* category row */
    }
    int len = settings_page_len();
    if (idx < 0 || idx >= len) return -1;
    switch (g.settings_cat) {
    case SET_CAT_DISPLAY: return settings_display_ids[idx];
    case SET_CAT_CONNECTIVITY: return settings_conn_ids[idx];
    case SET_CAT_AUDIO: return settings_audio_ids[idx];
    case SET_CAT_DRIVE: return settings_drive_ids[idx];
    case SET_CAT_DEBUG: return settings_debug_ids[idx];
    default: return -1;
    }
}
static int settings_current_id(void) { return settings_item_id_at(g.sel); }
static void settings_save_sel(void) {
    if (g.settings_cat == SET_CAT_ROOT) {
        if (g.sel >= 0 && g.sel < SETTINGS_ROOT_COUNT) g.settings_sel = g.sel;
    } else if (g.settings_cat >= SET_CAT_DISPLAY && g.settings_cat <= SET_CAT_DEBUG) {
        int len = settings_page_len();
        if (g.sel >= 0 && g.sel < len) g.settings_cat_sel[g.settings_cat - 1] = g.sel;
    }
}
static void settings_entry_key(int idx, char *out, int cap) {
    if (g.settings_cat == SET_CAT_ROOT && idx >= 3) {
        snprintf(out, (size_t)cap, "%s", settings_cat_names[idx - 3]);
        return;
    }
    snprintf(out, (size_t)cap, "%s", settings_key(settings_item_id_at(idx)));
}
static void settings_entry_val(int idx, char *out) {
    if (g.settings_cat == SET_CAT_ROOT && idx >= 3) {
        strcpy(out, ">");
        return;
    }
    settings_val(settings_item_id_at(idx), out);
}

static void render_settings(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c(g.settings_cat == SET_CAT_ROOT ? "SETTINGS"
                                            : settings_cat_names[g.settings_cat - 1], 2);
    int len = settings_page_len();
    if (g.sel < 0) g.sel = 0;
    if (g.sel >= len) g.sel = len - 1;

    /* 4 full rows + one half row (9 half-row units = 180 logical px).
     * scroll_half S: even => 4 full + bottom half; odd => top half + 4 full.
     * Selected item is always fully visible. len<=4: show all, no half row. */
    int S = 0;
    if (len > 4) {
        int maxS = 2 * len - 9;
        S = 2 * g.sel - 4;
        if (S < 0) S = 0;
        if (S > maxS) S = maxS;
    }
    int clip_h = (len > 4) ? SETTINGS_VIEW_H : len * SETTINGS_ROW_H;
    int max_h = HINT_Y - 4 - SETTINGS_VIEW_Y0;
    if (clip_h > max_h) clip_h = max_h;
    if (clip_h < 1) clip_h = 1;

    gfx_set_clip(0, SETTINGS_VIEW_Y0, CW, clip_h);
    const int half = SETTINGS_ROW_H / 2;
    int first = S / 2;
    int y = SETTINGS_VIEW_Y0 + (2 * first - S) * half;
    for (int i = first; i < len && y < SETTINGS_VIEW_Y0 + clip_h; i++) {
        int ph = SETTINGS_ROW_H - 4;
        bool on = g.entered && i == g.sel;
        bool ed = on && g.set_edit;
        panel_box(10, y, CW - 20, ph, on, false);
        if (ed) gfx_rect(9, y - 1, CW - 18, ph + 2, PAL.cyan);
        char k[24];
        settings_entry_key(i, k, sizeof k);
        gfx_text(20, y + (ph - 14) / 2, k, PAL.text, 2);
        char v[20];
        settings_entry_val(i, v);
        gfx_text_right(CW - 18, y + (ph - 14) / 2, v, ed ? PAL.yellow : PAL.cyan, 2);
        y += SETTINGS_ROW_H;
    }
    gfx_set_clip(0, 0, CW, CH);

    hint_c(g.set_edit ? "ROTATE ADJUST - PUSH SAVE - BACK CANCEL"
                      : "ROTATE SELECT - PUSH OPEN - BACK", HINT_Y);
}

/* ================= ACCOUNT ================= */
static void fmt_sync_time_utc8(int64_t epoch, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (epoch < 1672531200LL) {   /* before 2023-01-01 UTC: not synced/valid */
        snprintf(out, cap, "--");
        return;
    }
    time_t t = (time_t)(epoch + 8 * 3600);   /* China local time UTC+8 */
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, cap, "%Y-%m-%d %H:%M", &tm);
}

/* ================= RACE START CLAP SLATE ================= */
static void sync_code_from_uuid(const rb_uuid_t *id, char out[9]) {
    if (!out) return;
    if (!id || rb_uuid_is_zero(id)) { strcpy(out, "--"); return; }
    char buf[40];
    rb_uuid_format(id, buf, sizeof buf);
    int n = 0;
    for (const char *p = buf; p && *p && n < 8; p++) {
        char c = *p;
        if (c == '-') continue;
        if (c >= 'a' && c <= 'f') c = (char)(c - 'a' + 'A');
        out[n++] = c;
    }
    out[n] = 0;
    if (n == 0) strcpy(out, "--");
}

static void slate_set_code_arg(const char *src) {
    char clean[9];
    int n = 0;
    bool ok = src && *src;
    for (const char *p = src; p && *p && n < 8; p++) {
        char c = *p;
        if (c == '-') continue;
        if (c >= 'a' && c <= 'f') c = (char)(c - 'a' + 'A');
        else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) { ok = false; break; }
        clean[n++] = c;
    }
    clean[n] = 0;
    if (ok && n == 8) strcpy(s_slate_code, clean);
    else strcpy(s_slate_code, "A1B2C3D4");
}

static const char *slate_fallback_track(void) {
    if (g.engine_valid && g.engine.track && g.engine.track->name[0])
        return g.engine.track->name;
    if (g.ntracks > 0 && g.tracks && g.tracks[0].name[0])
        return g.tracks[0].name;
    return "TRACK";
}

static void slate_start_race(void) {
    rb_uuid_t sid;
    if (!race_store_current_session_id(&sid)) {
        /* Storage-full fallback: display-only code; normal path uses real UUID. */
        rb_uuid_new(&sid);
    }
    sync_code_from_uuid(&sid, s_slate_code);
    snprintf(s_slate_track, sizeof s_slate_track, "%s", slate_fallback_track());
    s_slate_preview = false;
    s_slate_active = true;
    s_slate_until_us = esp_timer_get_time() + RACE_SLATE_US;
}

bool screens_slate_active(void) {
    if (s_slate_preview) return true;
    if (!s_slate_active) return false;
    if (g.cur != SC_RACING && g.cur != SC_RACING_RECORDED) {
        s_slate_active = false;
        return false;
    }
    if (esp_timer_get_time() >= s_slate_until_us) {
        s_slate_active = false;
        return false;
    }
    return true;
}

#ifdef ROW_DEBUG
void screens_dbg_slate(int mode, const char *code) {
    if (!mode) {
        s_slate_preview = false;
        s_slate_active = false;
        return;
    }
    s_slate_preview = true;
    s_slate_active = false;
    if (code && *code) {
        slate_set_code_arg(code);
    } else {
        rb_uuid_t sid;
        bool have = race_store_current_session_id(&sid);
        if (!have) {
            for (int i = g.nlog - 1; i >= 0; i--)
                if (g.log && !rb_uuid_is_zero(&g.log[i].session_id)) {
                    sid = g.log[i].session_id;
                    have = true;
                    break;
                }
        }
        if (!have) {
            static const uint8_t demo[16] = {0xa1, 0xb2, 0xc3, 0xd4, 0x10, 0x20, 0x30, 0x40,
                                             0x50, 0x60, 0x70, 0x80, 0x90, 0xa0, 0xb0, 0xc0};
            memcpy(sid.b, demo, 16);
        }
        sync_code_from_uuid(&sid, s_slate_code);
    }
    snprintf(s_slate_track, sizeof s_slate_track, "%s", slate_fallback_track());
}
#endif

/* Full-screen high-contrast clap slate for action-camera sync. Independent of
 * theme/language/UI style: pure white fill, thick solid black border, large
 * static black text only (no animations/thin lines/QR/checkerboard). */
static void render_clap_slate(void) {
    const uint16_t W = RGB565(0xff, 0xff, 0xff);
    const uint16_t K = RGB565(0x00, 0x00, 0x00);
    const int bd = (CW >= 360) ? 8 : 6;
    gfx_fill(0, 0, CW, CH, W);
    gfx_fill(0, 0, CW, bd, K);
    gfx_fill(0, CH - bd, CW, bd, K);
    gfx_fill(0, 0, bd, CH, K);
    gfx_fill(CW - bd, 0, bd, CH, K);

    bool prev_f1 = gfx_font_is_f1();
    if (prev_f1) gfx_set_font(0);   /* pixel 5x7 glyphs: same in F1 and pixel UI */
    int inner_w = CW - 2 * bd - 28;
    if (inner_w < 80) inner_w = 80;

    int hs = 5;
    while (hs > 2 && gfx_text_w("RACE START", hs) > inner_w) hs--;
    int hh = 7 * hs;
    int hy = bd + 12;
    gfx_text_center(CW / 2, hy, "RACE START", K, hs);

    char code[9];
    snprintf(code, sizeof code, "%s", s_slate_code[0] ? s_slate_code : "--");
    int cs = 12;
    while (cs > 2 && gfx_text_w(code, cs) > inner_w) cs--;
    int chh = 7 * cs;

    char tbuf[24];
    fmt_sync_time_utc8((int64_t)time(NULL), tbuf, sizeof tbuf);
    const int ts = 2;
    int time_y = CH - bd - 12 - 7 * ts;

    char trk[48];
    trk[0] = 0;
    int trk_s = 3;
    while (trk_s >= 0) {
        fit_text_width(trk, sizeof trk, s_slate_track[0] ? s_slate_track : "TRACK", inner_w, trk_s);
        if (trk[0]) break;
        trk_s--;
    }
    if (trk_s < 0 || !trk[0]) {
        trk_s = 1;
        snprintf(trk, sizeof trk, "%s", s_slate_track[0] ? s_slate_track : "TRACK");
    }
    int trk_y = time_y - 10 - 7 * trk_s;

    int code_top = hy + hh + 10;
    int code_bot = trk_y - 8;
    int cy = code_top + (code_bot - code_top) / 2 - chh / 2;
    if (cy < code_top) cy = code_top;
    gfx_text_center(CW / 2, cy, code, K, cs);
    gfx_text_center(CW / 2, trk_y, trk, K, trk_s);
    gfx_text_center(CW / 2, time_y, tbuf, K, ts);

    if (prev_f1) gfx_set_font(1);
}

static void render_account(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("ACCOUNT", 2);

    char acct[CLOUD_SYNC_ACCOUNT_MAX];
    snprintf(acct, sizeof acct, "%s", cloud_sync_account());
    bool known = cloud_sync_bound_known();
    bool bound = cloud_sync_bound();
    char status[80];
    uint16_t scol = PAL.yellow;
    if (!known) {
        snprintf(status, sizeof status, "%s", i18n_tr("UNKNOWN"));
    } else if (!bound) {
        snprintf(status, sizeof status, "%s", i18n_tr("UNBOUND"));
        scol = PAL.orange;
    } else if (acct[0]) {
        snprintf(status, sizeof status, "%s (%s)", i18n_tr("BOUND"), acct);
        scol = PAL.green;
    } else {
        snprintf(status, sizeof status, "%s", i18n_tr("BOUND"));
        scol = PAL.green;
    }
    char syncbuf[24];
    fmt_sync_time_utc8(cloud_sync_last_sync_time(), syncbuf, sizeof syncbuf);
    char cl[40];
    int q = cloud_sync_pending_count();
    uint16_t ccol = PAL.dim;
    if (g.power_save) {
        snprintf(cl, sizeof cl, "%s", i18n_tr("POWER SAVE"));
    } else if (netcfg_connected()) {
        snprintf(cl, sizeof cl, "WIFI  Q%d", q);
        ccol = PAL.green;
    } else if (ml307c_online()) {
        snprintf(cl, sizeof cl, "4G  Q%d", q);
        ccol = PAL.green;
    } else {
        snprintf(cl, sizeof cl, "%s", i18n_tr("OFFLINE"));
        ccol = PAL.orange;
    }

    int n_synced = 0, n_update = 0, n_syncing = 0, n_local = 0, n_newer = 0, n_unknown = 0;
    for (int i = 0; i < g.ntracks; i++) {
        switch (cloud_sync_track_state(&g.tracks[i])) {
        case CLOUD_TRACK_SYNCED: n_synced++; break;
        case CLOUD_TRACK_UPDATE: n_update++; break;
        case CLOUD_TRACK_SYNCING: n_syncing++; break;
        case CLOUD_TRACK_LOCAL_ONLY: n_local++; break;
        case CLOUD_TRACK_LOCAL_NEWER: n_newer++; break;
        default: n_unknown++; break;
        }
    }
    char tr[40];
    uint16_t tcol = PAL.dim;
    if (cloud_sync_track_sync_busy() || n_syncing > 0) {
        snprintf(tr, sizeof tr, "SYNCING...");
        tcol = PAL.yellow;
    } else if (n_update > 0) {
        snprintf(tr, sizeof tr, "%d UPDATE", n_update);
        tcol = PAL.yellow;
    } else if (n_newer > 0) {
        snprintf(tr, sizeof tr, "%d LOCAL NEWER", n_newer);
        tcol = PAL.orange;
    } else if (n_local > 0) {
        snprintf(tr, sizeof tr, "%d LOCAL", n_local);
        tcol = PAL.dim;
    } else if (n_unknown > 0 || g.ntracks == 0) {
        snprintf(tr, sizeof tr, "--");
        tcol = PAL.dim;
    } else {
        snprintf(tr, sizeof tr, "%d SYNCED", n_synced);
        tcol = PAL.green;
    }

    const char *keys[5] = { "ACCOUNT", "DEVICE ID", "LAST SYNC", "CLOUD", "TRACKS" };
    const char *vals[5] = { status, cloud_sync_uid(), syncbuf, cl, tr };
    uint16_t vcols[5] = { scol, PAL.white, PAL.white, ccol, tcol };
    const int y0 = (UI_W > 320) ? 24 : 22;
    const int row_h = 34;
    for (int i = 0; i < 5; i++) {
        int y = y0 + i * row_h;
        int ph = row_h - 4;
        panel_box(10, y, CW - 20, ph, false, false);
        gfx_text(20, y + 2, keys[i], PAL.dim, 0);
        if (i == 2) gfx_text_right(CW - 18, y + 2, "UTC+8", PAL.dim, 0);
        char vbuf[80];
        fit_text_width(vbuf, sizeof vbuf, vals[i], CW - 40, 1);
        gfx_text(20, y + 16, vbuf, vcols[i], 1);
    }
    hint_c("PUSH: SYNC  BACK: EXIT", HINT_Y);
}

/* ================= FLASH MAP ================= */
typedef struct { uint32_t bytes, used; uint16_t col; } flash_seg_t;

static void flash_size(char *out, int n, uint32_t b) {
    if (b >= (1u << 20)) {
        uint32_t t = (uint32_t)(((uint64_t)b * 10u + (1u << 19)) >> 20);
        if (t % 10) snprintf(out, n, "%u.%uM", (unsigned)(t / 10), (unsigned)(t % 10));
        else        snprintf(out, n, "%uM", (unsigned)(t / 10));
    } else {
        snprintf(out, n, "%uK", (unsigned)((b + 1023) / 1024));
    }
}

static void flash_bar(int y, int h, uint32_t total, const flash_seg_t *s, int n, bool show_used) {
    int x = 10, w = CW - 20;
    gfx_fill(x, y, w, h, PAL.surface2);
    uint32_t acc = 0;
    int px = x;
    for (int i = 0; i < n; i++) {
        acc += s[i].bytes;
        int nx = (i == n - 1) ? x + w : x + (int)((uint64_t)acc * w / total);
        int sw = nx - px;
        if (sw < 0) sw = 0;
        if (show_used) {
            gfx_fill(px, y, sw, 2, s[i].col);
            int uw = 0;
            if (s[i].bytes && s[i].used)
                uw = (int)((uint64_t)sw * s[i].used / s[i].bytes);
            if (s[i].used && uw < 1 && sw > 0) uw = 1;
            if (uw > sw) uw = sw;
            if (uw > 0) gfx_fill(px, y + 2, uw, h - 2, s[i].col);
        } else {
            gfx_fill(px, y, sw, h, s[i].col);
        }
        px = nx;
    }
    gfx_rect(x, y, w, h, PAL.line);
}

static void flash_leg(int x, int y, uint16_t col, const char *label, const char *right) {
    gfx_fill(x, y + 2, 7, 7, col);
    gfx_text(x + 12, y, label, PAL.text, 0);
    if (right && *right) gfx_text_right(CW - 10, y, right, PAL.dim, 0);
}

static void render_flash(void) {
    char b[48], a[16], c[16];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("FLASH USAGE", 2);

    uint32_t itotal = 16u << 20;
    uint32_t phys = 0;
    if (esp_flash_get_physical_size(NULL, &phys) == ESP_OK && phys > 0) itotal = phys;
    const esp_partition_t *pa = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                                         ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    const esp_partition_t *ps = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                         ESP_PARTITION_SUBTYPE_ANY, PART_STORAGE_NAME);
    const esp_partition_t *pg = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                         ESP_PARTITION_SUBTYPE_ANY, PART_STAGING_NAME);
    uint32_t app_b = pa ? pa->size : 0x400000u;
    uint32_t storage_b = ps ? ps->size : 0x400000u;
    uint32_t staging_b = pg ? pg->size : 0x7E0000u;
    uint32_t sys_b = pa && pa->address ? pa->address : 0x20000u;
    uint32_t iused = sys_b + app_b + storage_b + staging_b;
    uint32_t ifree = itotal > iused ? itotal - iused : 0;

    flash_seg_t iseg[5] = {
        {sys_b, 0, PAL.dim},
        {app_b, 0, PAL.cyan},
        {storage_b, 0, PAL.green},
        {staging_b, 0, PAL.yellow},
        {ifree ? ifree : 1, 0, PAL.surface2},
    };
    gfx_text(10, 18, "INTERNAL 16MB FLASH", PAL.cyan, 1);
    flash_size(a, sizeof a, itotal);
    snprintf(b, sizeof b, "%s", a);
    gfx_text_right(TOP_R, 18, b, PAL.dim, 0);
    flash_bar(32, 14, itotal, iseg, ifree ? 5 : 4, false);
    flash_leg(10, 50, PAL.dim, "BOOT/NVS/PHY 128K", NULL);
    flash_size(a, sizeof a, app_b);
    snprintf(b, sizeof b, "APP %s", a);
    flash_leg(CW / 2, 50, PAL.cyan, b, NULL);
    flash_size(a, sizeof a, storage_b);
    snprintf(b, sizeof b, "DATA %s", a);
    flash_leg(10, 62, PAL.green, b, NULL);
    flash_size(a, sizeof a, staging_b);
    snprintf(b, sizeof b, "STAGE %s", a);
    flash_leg(CW / 2, 62, PAL.yellow, b, NULL);

    uint32_t ext_total = storage_layout_ready() ? storage_layout_ext_size() : 0;
    if (ext_total == 0) {
        gfx_text(10, 84, "EXTERNAL SD NAND: OFFLINE", PAL.orange, 1);
        gfx_text(10, 104, "TRACKS / RAW LOGS / ROWING", PAL.dim, 0);
        gfx_text(10, 118, "FALLBACK: INTERNAL STORAGE", PAL.dim, 0);
        hint_c("BACK EXIT", HINT_Y);
        return;
    }
    uint32_t track_cap = EXT_TRACK_SIZE;
    uint32_t img_cap = EXT_IMG_SIZE;
    uint32_t sum_cap = EXT_SUMMARY_SIZE;
    uint32_t raw_cap = EXT_RAW_SIZE;
    uint32_t row_cap = EXT_ROW_SIZE;
    uint32_t moto_cap = storage_layout_moto_bytes();
    uint32_t track_used = (uint32_t)tstore_count() * EXT_TRACK_SLOT_SIZE;
    if (track_used > track_cap) track_used = track_cap;
    uint32_t sum_used = (uint32_t)perf_store_count() * EXT_PERF_SLOT_SIZE;
    if (sum_used > sum_cap) sum_used = sum_cap;
    uint32_t raw_used = race_store_used_bytes();
    if (raw_used > raw_cap) raw_used = raw_cap;
    uint32_t row_used = row_store_used_bytes();
    if (row_used > row_cap) row_used = row_cap;
    uint32_t eused = track_used + sum_used + raw_used + row_used;
    uint32_t etotal = track_cap + img_cap + sum_cap + raw_cap + row_cap + moto_cap;
    flash_seg_t eseg[6] = {
        {track_cap, track_used, PAL.green},
        {img_cap, 0, PAL.cyan},
        {sum_cap, sum_used, PAL.purple},
        {raw_cap, raw_used, PAL.orange},
        {row_cap, row_used, PAL.gold},
        {moto_cap ? moto_cap : 1, 0, PAL.text2},
    };

    gfx_text(10, 82, "EXTERNAL SD NAND", PAL.cyan, 1);
    flash_size(a, sizeof a, ext_total);
    gfx_text_right(CW - 10, 82, a, PAL.dim, 0);
    flash_bar(96, 16, etotal, eseg, moto_cap ? 6 : 5, true);

    snprintf(c, sizeof c, "%d/%d", tstore_count(), tstore_capacity());
    flash_leg(10, 118, PAL.green, "TRACK 4M", c);
    snprintf(c, sizeof c, "%d SLOTS", (int)EXT_IMG_SLOTS);
    flash_leg(10, 130, PAL.cyan, "SAT IMG 8M", c);
    snprintf(c, sizeof c, "%d/%d", perf_store_count(), (int)EXT_PERF_SLOTS);
    flash_leg(10, 142, PAL.purple, "SUM/PERF 2M", c);
    flash_size(a, sizeof a, raw_used);
    flash_size(c, sizeof c, raw_cap);
    snprintf(b, sizeof b, "%s / %s", a, c);
    flash_leg(10, 154, PAL.orange, "RAW 114M", b);
    flash_size(a, sizeof a, row_used);
    flash_size(c, sizeof c, row_cap);
    snprintf(b, sizeof b, "%s / %s", a, c);
    flash_leg(10, 166, PAL.gold, "ROWING 64M", b);
    flash_size(c, sizeof c, moto_cap);
    flash_leg(10, 178, PAL.text2, "MOTO RESERVED", c);
    gfx_text(10, 192, "RACING AREA = TRACKS+SAT+INDEX+PERF+RAW", PAL.dim, 0);
    hint_c("BACK EXIT", HINT_Y);
}

/* ================= SOUND ================= */
bool screens_sound_edit_active(void) { return s_sound_edit; }

static void sound_song_value(char *v, int cap, bool *compact) {
    *compact = false;
    if (!music_available()) {
        snprintf(v, (size_t)cap, "NO SONG");
        return;
    }
    if (!music_is_playing()) {
        snprintf(v, (size_t)cap, "PLAY");
        return;
    }
    uint32_t sec = music_position_ms() / 1000u;
    snprintf(v, (size_t)cap, "STOP %lu%% %u:%02u",
             (unsigned long)music_progress_pct(), (unsigned)(sec / 60u),
             (unsigned)(sec % 60u));
    *compact = true;
}

static void render_sound(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("SOUND", 2);
    static const char *keys[7] = {"VOLUME", "CONFIRM", "CALIB", "3D FIX",
                                  "MAX DUDUDU", "MIC TEST", "PLAY SONG"};
    const int y0 = 26;
    const int K = 7;
    const int h = (HINT_Y - 4 - y0) / K;
    int y = y0;
    for (int i = 0; i < K; i++) {
        bool on = i == g.sel;
        bool ed = on && s_sound_edit;
        int ph = h - 4;
        panel_box(10, y, CW - 20, ph, on, false);
        if (ed) gfx_rect(9, y - 1, CW - 18, ph + 2, PAL.cyan);
        gfx_text(20, y + (ph - 14) / 2, keys[i], PAL.text, 2);
        char v[24];
        bool compact = false;
        if (i == 0) snprintf(v, sizeof v, "%d%%", g.set_sound_vol);
        else if (i == 4) strcpy(v, "PLAY");
        else if (i == 5) {
            switch (g.mic_test_phase) {
            case AUDIO_TEST_REC:
                if (i18n_is_zh()) snprintf(v, sizeof v, "录音 %d%%", g.mic_test_pct);
                else snprintf(v, sizeof v, "MIC REC %d%%", g.mic_test_pct);
                break;
            case AUDIO_TEST_PLAY: strcpy(v, "MIC PLAY"); break;
            case AUDIO_TEST_DONE: strcpy(v, "MIC DONE"); break;
            case AUDIO_TEST_FAIL: strcpy(v, "MIC FAIL"); break;
            default: strcpy(v, "MIC READY"); break;
            }
        } else if (i == 6) {
            sound_song_value(v, sizeof v, &compact);
        } else {
            bool b = i == 1 ? g.set_snd_confirm : (i == 2 ? g.set_snd_calib : g.set_snd_fix);
            strcpy(v, b ? "ON" : "OFF");
        }
        int vscale = compact ? 1 : 2;
        int vh = compact ? 11 : 14;
        gfx_text_right(CW - 18, y + (ph - vh) / 2, v, ed ? PAL.yellow : PAL.cyan, vscale);
        y += h;
    }
    hint_c(s_sound_edit ? "ROTATE VOLUME - PUSH SAVE - BACK CANCEL"
                        : "ROTATE SELECT - PUSH OPEN/EDIT - BACK", HINT_Y);
}

/* ================= IMU DEBUG (real MPU6050) ================= */
static void dbg_bar(int y, const char *label, float v, float half, uint16_t col) {
    const int x0 = 200, w = CW - x0 - 70, xc = x0 + w / 2;
    gfx_text(x0 - 26, y, label, PAL.dim, 0);
    gfx_fill(x0, y + 1, w, 6, PAL.surface2);
    gfx_vline(xc, y - 1, 9, PAL.centerline);
    float f = v / half; if (f > 1) f = 1; if (f < -1) f = -1;
    int len = (int)(f * (w / 2));
    if (len >= 0) gfx_fill(xc, y + 2, len, 4, col);
    else          gfx_fill(xc + len, y + 2, -len, 4, col);
    char b[12]; u_fmt_f(b, sizeof b, v, 2);
    gfx_text(CW - 60, y, b, PAL.text, 0);
}

static void render_imu_debug(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(6, 2, "IMU DEBUG", PAL.cyan, 1);
    {
        char st[40];
        if (g.imu_ok && mpu6050_chip() == MPU_CHIP_ICM42670)
            snprintf(st, sizeof st, "ICM-42670 OK");
        else if (g.imu_ok)
            snprintf(st, sizeof st, "MPU6050 OK");
        else if (mpu6050_chip() == MPU_CHIP_ICM42670)
            snprintf(st, sizeof st, "ICM-42670 NOT FOUND");
        else
            snprintf(st, sizeof st, "IMU NOT FOUND");
        gfx_text(6, 18, st, g.imu_ok ? PAL.green : PAL.red, 1);
    }

    /* bubble level (tilt from accel X/Y) */
    int cx = 90, cy = CH / 2 + 4, R = 88;
    gfx_circle(cx, cy, R, PAL.centerline);
    gfx_circle(cx, cy, R / 2, PAL.centerline);
    gfx_hline(cx - R, cy, 2 * R, PAL.centerline);
    gfx_vline(cx, cy - R, 2 * R, PAL.centerline);
    gfx_circle(cx, cy, 4, PAL.centerline);
    if (g.imu_ok) {
        float a3[3] = {g.i_ax, g.i_ay, g.i_az};
        float fwd = a3[IMU_BUB_FWD_AXIS] * IMU_BUB_FWD_SIGN;   /* + = forward */
        float lat = a3[IMU_BUB_LAT_AXIS] * IMU_BUB_LAT_SIGN;   /* + = left */
        if (fwd > 1) fwd = 1; if (fwd < -1) fwd = -1;
        if (lat > 1) lat = 1; if (lat < -1) lat = -1;
        int px = cx - (int)(lat * (R - 8));   /* left -> left */
        int py = cy - (int)(fwd * (R - 8));   /* forward -> up */
        gfx_disc(px, py, 7, PAL.cyan);
        gfx_disc(px, py, 3, PAL.red);
    }
    gfx_text(cx - 12, cy + R + 5, "TILT", PAL.dim, 0);

    /* G force, calibrated to the boot pose (0 at rest) */
    const int rx = 174, by = 40, step = 22;
    gfx_text(rx, by, "G FORCE", PAL.cyan, 0);
    dbg_bar(by + 16, "GX", g.i_ax, 2.0f, PAL.green);
    dbg_bar(by + 16 + step, "GY", g.i_ay, 2.0f, PAL.green);
    dbg_bar(by + 16 + step * 2, "GZ", g.i_az, 2.0f, PAL.cyan);
    /* rotation rate */
    const int ry = by + 16 + step * 3 + 14;
    gfx_text(rx, ry, "RATE d/s", PAL.cyan, 0);
    dbg_bar(ry + 16, "RX", g.i_gx, 250.0f, PAL.yellow);
    dbg_bar(ry + 16 + step, "RY", g.i_gy, 250.0f, PAL.yellow);
    dbg_bar(ry + 16 + step * 2, "RZ", g.i_gz, 250.0f, PAL.orange);

    char t[16];
    {
        float a3[3] = {g.i_ax, g.i_ay, g.i_az};
        float h1 = a3[(g.i_vaxis + 1) % 3], h2 = a3[(g.i_vaxis + 2) % 3];
        u_fmt_f(t, sizeof t, sqrtf(h1 * h1 + h2 * h2), 2);
    }
    const int ty = ry + 16 + step * 3 + 14;
    gfx_text(rx, ty, "|G|", PAL.dim, 0);
    gfx_text(rx + 22, ty, t, PAL.white, 0);
    u_fmt_f(t, sizeof t, g.i_gmax, 2);
    gfx_text(rx + 80, ty, "PEAK", PAL.dim, 0);
    gfx_text(rx + 110, ty, t, PAL.gold, 0);

    u_fmt_f(t, sizeof t, g.i_temp, 1);
    gfx_text(rx, ty + 18, "TEMP", PAL.dim, 0);
    gfx_text(rx + 30, ty + 18, t, PAL.text, 0);
    gfx_text(rx + 66, ty + 18, "C", PAL.dim, 0);

    gfx_text(6, HINT_Y, "PUSH TARE - BACK EXIT", PAL.dim, 0);
}

/* ================= MODE SELECT ================= */
static void mode_box(int y, int h, const char *name, const char *sub, bool sel) {
    panel_box(30, y, CW - 60, h, sel, false);
    gfx_text_center(CW / 2, y + h / 2 - 14, name, sel ? PAL.cyan : PAL.white, 1);
    gfx_text_center(CW / 2, y + h / 2 + 6, sub, sel ? PAL.text2 : PAL.dim, 1);
}
static void render_mode_select(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("SELECT MODE", 6);
    const int y0 = 52, gap = 12;
    const int bh = (HINT_Y - 4 - y0 - gap) / 2;
    mode_box(y0, bh, "NEW TRACK", "MAP + RACE MODE", g.sel == 0);
    mode_box(y0 + bh + gap, bh, "RECORDED TRACK", "KNOWN TRACK", g.sel == 1);
    hint_c("ROTATE SELECT - PUSH ENTER - BACK", HINT_Y);
}

/* ================= MOUNT SELECT ================= */
/* ================= NEW TRACK - MARK START ================= */
static int64_t rec_gnss_delta(uint64_t a, uint64_t b) {
    int64_t d = (int64_t)b - (int64_t)a;
    if (d < -43200000000LL) d += 86400000000LL;
    else if (d > 43200000000LL) d -= 86400000000LL;
    return d;
}

static void rec_draw_arrow(int cx, int cy, float hdg, uint16_t color) {
    /* hdg: 0 = north/up, positive clockwise; screen y grows down. */
    float fx = sinf(hdg), fy = -cosf(hdg);
    float rx = cosf(hdg), ry = sinf(hdg);
    int tipx = cx + (int)(fx * 11), tipy = cy + (int)(fy * 11);
    int lx = cx - (int)(fx * 7) + (int)(rx * 7);
    int ly = cy - (int)(fy * 7) + (int)(ry * 7);
    int rx2 = cx - (int)(fx * 7) - (int)(rx * 7);
    int ry2 = cy - (int)(fy * 7) - (int)(ry * 7);
    int nx = cx - (int)(fx * 3), ny = cy - (int)(fy * 3);
    int ax[4] = {tipx, lx, nx, rx2};
    int ay[4] = {tipy, ly, ny, ry2};
    gfx_poly_fill(ax, ay, 4, color);
    gfx_line(tipx, tipy, lx, ly, PAL.white);
    gfx_line(tipx, tipy, rx2, ry2, PAL.white);
}

static bool rec_lap_reserve(int need) {
    if (need <= g.rec_lap_cap && g.rec_lap_data) return true;
    int cap = g.rec_lap_cap > 0 ? g.rec_lap_cap : 8;
    while (cap < need) cap *= 2;
    reclap_t *p = (reclap_t *)heap_caps_malloc(sizeof(reclap_t) * (size_t)cap,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    if (g.rec_lap_data && g.rec_lap_n > 0)
        memcpy(p, g.rec_lap_data, sizeof(reclap_t) * (size_t)g.rec_lap_n);
    free(g.rec_lap_data);
    g.rec_lap_data = p;
    g.rec_lap_cap = cap;
    return true;
}

static bool rec_checked_reserve(int need) {
    if (need <= g.rec_lap_checked_cap && g.rec_lap_checked) return true;
    int cap = g.rec_lap_checked_cap > 0 ? g.rec_lap_checked_cap : 16;
    while (cap < need) cap *= 2;
    bool *p = (bool *)heap_caps_calloc((size_t)cap, sizeof(bool),
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) return false;
    free(g.rec_lap_checked);
    g.rec_lap_checked = p;
    g.rec_lap_checked_cap = cap;
    return true;
}

static bool rec_lap_selected(int i) {
    return i >= 0 && i < g.rec_lap_checked_cap && g.rec_lap_checked && g.rec_lap_checked[i];
}
static void rec_lap_toggle(int i) {
    if (i < 0 || i >= g.rec_lap_n) return;
    if (!rec_checked_reserve(i + 1)) return;
    g.rec_lap_checked[i] = !g.rec_lap_checked[i];
}

static void rec_capture_lap(void) {
    if (!g.sessionTrack_valid || g.sessionTrack.nscale <= 1e-9f) return;
    if (!rec_lap_reserve(g.rec_lap_n + 1) || !rec_checked_reserve(g.rec_lap_n + 1)) return;
    reclap_t *l = &g.rec_lap_data[g.rec_lap_n];
    l->time = g.rec_lap_time;
    for (int i = 0; i < TRK_N; i++) {
        l->points[i].x = (g.sessionTrack.points[i].x - g.sessionTrack.nox) / g.sessionTrack.nscale;
        l->points[i].y = (g.sessionTrack.points[i].y - g.sessionTrack.noy) / g.sessionTrack.nscale;
    }
    l->valid = !g.rec_lap_bad_fix && g.rec_lap_samples > 0;
    g.rec_lap_checked[g.rec_lap_n] = l->valid;
    g.rec_lap_n++;
    g.rec_lap_samples = 0;
    g.rec_lap_bad_fix = false;
}

static int rec_selected_count(void) {
    int n = 0;
    for (int i = 0; i < g.rec_lap_n; i++)
        if (rec_lap_selected(i) && g.rec_lap_data[i].valid) n++;
    return n;
}

static bool rec_build_fusion(void) {
    int nsel = rec_selected_count();
    if (!nsel) return false;
    /* Scratch array in PSRAM: keeps ~3.8 KB of internal DRAM free for the
     * audio DMA ring and WiFi TLS/SHA/AES DMA buffers. */
    static pt_t *avg;
    if (!avg) {
        avg = (pt_t *)heap_caps_malloc(sizeof(pt_t) * TRK_N,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!avg) return false;
    }
    memset(avg, 0, sizeof(pt_t) * TRK_N);
    for (int i = 0; i < g.rec_lap_n; i++) {
        if (!rec_lap_selected(i) || !g.rec_lap_data[i].valid) continue;
        for (int k = 0; k < TRK_N; k++) {
            avg[k].x += g.rec_lap_data[i].points[k].x;
            avg[k].y += g.rec_lap_data[i].points[k].y;
        }
    }
    for (int k = 0; k < TRK_N; k++) {
        avg[k].x /= (float)nsel;
        avg[k].y /= (float)nsel;
    }
    track_build_geo(&g.sessionTrack, avg, TRK_N, g.rec_lat0, g.rec_lon0, "NEW", 0);
    g.sessionTrack_valid = true;
    return true;
}

static void render_record_track(void) {
    gps_state_t *gp = gps_get();
    char b[32];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(6, 2, "NEW TRACK", PAL.cyan, 1);
    const char *fx = gp->fix_type == 2 ? "3D FIX" : (gp->fix_type == 1 ? "2D FIX" : "NO FIX");
    gfx_text(6, 18, fx, gp->fix_type == 2 ? PAL.green : PAL.orange, 1);
    snprintf(b, sizeof b, "SAT %d", gp->sats_used);
    gfx_text(SX(72), 18, b, PAL.dim, 1);
    if (g.rec_state == 1) {
        bool blink = ((int)(g.now / 400)) % 2 == 0;
        gfx_text(SX(180), 18, "REC", blink ? PAL.red : PAL.dim, 1);
    }

    /* live recorded path */
    int rx = CW - 116;
    int mx = 4, my = 36, mw = rx - 12, mh = CH - my - 26;
    gfx_fill(mx, my, mw, mh, PAL.mapbg);
    gfx_rect(mx, my, mw, mh, PAL.mapborder);
    if (g.rec_n > 1 && g.rec_pts) {
        /* Keep the current position at the centre, and fit the complete
         * recorded trail around it. The view zooms out as the trail grows. */
        pt_t cur = g.rec_last;
        /* Heading-up camera: the arrow stays fixed at screen centre; the
         * world trail is rotated by the smoothed current heading. */
        float target_hdg = g.rec_disp_hdg;
        if (g.rec_n >= 2) {
            float dx = g.rec_pts[g.rec_n - 1].x - g.rec_pts[g.rec_n - 2].x;
            float dy = g.rec_pts[g.rec_n - 1].y - g.rec_pts[g.rec_n - 2].y;
            if (hypotf(dx, dy) > 0.4f) target_hdg = atan2f(dx, dy);
        }
        float dh = target_hdg - g.rec_disp_hdg;
        while (dh > (float)M_PI) dh -= 2.0f * (float)M_PI;
        while (dh < -(float)M_PI) dh += 2.0f * (float)M_PI;
        g.rec_disp_hdg += dh * 0.28f;
        float ch = cosf(g.rec_disp_hdg), sh = sinf(g.rec_disp_hdg);
        float maxdx = 8.0f, maxdy = 8.0f;
        for (int i = 0; i < g.rec_n; i++) {
            float dx = g.rec_pts[i].x - cur.x;
            float dy = g.rec_pts[i].y - cur.y;
            float rx = dx * ch - dy * sh;
            float ry = -(dx * sh + dy * ch);
            if (fabsf(rx) > maxdx) maxdx = fabsf(rx);
            if (fabsf(ry) > maxdy) maxdy = fabsf(ry);
        }
        float s = (mw - 18) / (2.0f * maxdx);
        float sy = (mh - 18) / (2.0f * maxdy);
        if (sy < s) s = sy;
        float cx = mx + mw / 2.0f, cy = my + mh / 2.0f;
        int stride = g.rec_n / 900;
        if (stride < 1) stride = 1;
        float dx0 = g.rec_pts[0].x - cur.x, dy0 = g.rec_pts[0].y - cur.y;
        float rx0 = dx0 * ch - dy0 * sh, ry0 = -(dx0 * sh + dy0 * ch);
        int px = (int)lroundf(cx + rx0 * s);
        int py = (int)lroundf(cy + ry0 * s);
        for (int i = 1; i < g.rec_n; i += stride) {
            float dx = g.rec_pts[i].x - cur.x, dy = g.rec_pts[i].y - cur.y;
            float rx = dx * ch - dy * sh, ry = -(dx * sh + dy * ch);
            int x = (int)lroundf(cx + rx * s);
            int y = (int)lroundf(cy + ry * s);
            gfx_line(px, py, x, y, PAL.gpstrace);
            px = x; py = y;
        }
        /* start/finish marker in the rotated view */
        float sxw = -cur.x, syw = -cur.y;
        float sxr = sxw * ch - syw * sh, syr = -(sxw * sh + syw * ch);
        int sx0 = (int)lroundf(cx + sxr * s);
        int sy0 = (int)lroundf(cy + syr * s);
        gfx_fill(sx0 - 2, sy0 - 2, 5, 5, PAL.white);
        gfx_fill(sx0 - 1, sy0 - 1, 3, 3, PAL.red);

        rec_draw_arrow((int)cx, (int)cy, 0.0f, PAL.red);
    } else {
        gfx_text(mx + 8, my + 8, g.rec_state == 1 ? "recording..." : "at the start line", PAL.dim, 0);
    }

    /* stats + hint */
    if (g.rec_state == 1) {
        char tb[24];
        snprintf(b, sizeof b, "LAP %d", g.rec_laps + 1);
        gfx_text(rx, 36, b, PAL.cyan, 1);
        u_fmt_time(tb, sizeof tb, g.rec_lap_time);
        gfx_text(rx, 54, tb, PAL.white, 1);
        if (g.rec_laps > 0) {
            u_fmt_time(tb, sizeof tb, g.rec_last_lap);
            gfx_text(rx, 78, "LAST", PAL.dim, 0);
            gfx_text(rx + 32, 78, tb, PAL.text, 0);
            u_fmt_time(tb, sizeof tb, g.rec_best_lap);
            gfx_text(rx, 94, "BEST", PAL.dim, 0);
            gfx_text(rx + 32, 94, tb, PAL.gold, 0);
            char db[16];
            u_fmt_delta(db, sizeof db, g.rec_delta, 3);
            gfx_text(rx, 112, db, g.rec_delta <= 0.0f ? PAL.green : PAL.red, 1);
        } else {
            snprintf(b, sizeof b, "%.0f M", g.rec_dist);
            gfx_text(rx, 78, "DIST", PAL.dim, 0);
            gfx_text(rx + 32, 78, b, PAL.text, 0);
        }
    } else {
        snprintf(b, sizeof b, "%.0f M", g.rec_dist);
        gfx_text(rx, 40, "DIST", PAL.dim, 0);
        gfx_text(rx, 50, b, PAL.white, 1);
        snprintf(b, sizeof b, "%d", g.rec_n);
        gfx_text(rx, 74, "PTS", PAL.dim, 0);
        gfx_text(rx, 84, b, PAL.white, 1);
    }

    const char *hint;
    uint16_t hc;
    if (g.rec_state == 1) {
        hint = g.rec_line_ok ? "PUSH FINISH" : "STABILIZING";
        hc = g.rec_line_ok ? PAL.yellow : PAL.orange;
    }
    else if (gp->fix_type >= 2) { hint = "PUSH START"; hc = PAL.cyan; }
    else { hint = "WAIT 3D FIX"; hc = PAL.orange; }
    gfx_text(rx, 132, hint, hc, 1);
    if (gp->fix_type < 2)
        gfx_text(6, HINT_Y, "DOWN: GPS DEBUG   BACK CANCEL", PAL.orange, 0);
    else
        gfx_text(6, HINT_Y, "PUSH START/FINISH   BACK CANCEL", PAL.dim, 0);
    render_lap_flash();
}

/* ================= RECORDED LAPS / FUSION ================= */
static pt_t rec_norm_point(pt_t m) {
    pt_t q = { m.x * g.sessionTrack.nscale + g.sessionTrack.nox,
               m.y * g.sessionTrack.nscale + g.sessionTrack.noy };
    return q;
}

static void render_rec_lap_select(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("RECORDED LAPS", 4);
    const int mapw = CW * 55 / 100;
    if (!s_map_ready) {
        map_init(&s_map, 4, 20, mapw, CH - 50);
        s_map_ready = true;
    }
    map_begin(&s_map);
    static pt_t *tmp;
    if (!tmp)
        tmp = (pt_t *)heap_caps_malloc(sizeof(pt_t) * TRK_N,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int first = -1;
    for (int i = 0; i < g.rec_lap_n; i++) {
        if (rec_lap_selected(i)) { first = i; break; }
    }
    if (first < 0 && g.rec_lap_n) first = 0;
    if (first >= 0 && tmp) {
        for (int i = 0; i < TRK_N; i++) tmp[i] = rec_norm_point(g.rec_lap_data[first].points[i]);
        map_fit_points(&s_map, tmp, TRK_N, 0.2f);
        for (int l = 0; l < g.rec_lap_n; l++) {
            if (!rec_lap_selected(l)) continue;
            for (int i = 0; i < TRK_N; i++) tmp[i] = rec_norm_point(g.rec_lap_data[l].points[i]);
            map_trace(&s_map, tmp, TRK_N, l == first ? PAL.curtrace : PAL.histtrace, 2);
        }
    }

    int start, end;
    windowed(g.rec_lap_n + 1, g.rec_sel_cursor, 5, &start, &end);
    int x = 4 + mapw + 10, y = 30;
    int rh = (CH - 30 - 44) / 5;
    for (int i = start; i < end; i++) {
        bool cur = i == g.rec_sel_cursor;
        if (i < g.rec_lap_n) {
            bool valid = g.rec_lap_data[i].valid;
            bool on = valid && rec_lap_selected(i);
            uint16_t edge = !valid ? PAL.line2 : (cur ? PAL.white : PAL.line);
            uint16_t fill = !valid ? PAL.stage : (cur ? PAL.seltint : PAL.surface);
            gfx_pxbox(x, y, CW - x - 6, rh - 4, edge, 1, fill);
            gfx_fill(x + 6, y + 7, 9, 9, on ? PAL.green : PAL.checkboxoff);
            char b[24]; snprintf(b, sizeof b, "L%d", i + 1);
            gfx_text(x + 20, y + 4, b, valid ? PAL.white : PAL.dim, 1);
            if (!valid) {
                gfx_text_right(CW - 10, y + 5, "NO FIX", PAL.orange, 0);
            } else {
                u_fmt_time(b, sizeof b, g.rec_lap_data[i].time);
                gfx_text_right(CW - 10, y + 5, b, PAL.text, 0);
            }
        } else {
            gfx_pxbox(x, y, CW - x - 6, rh - 4, cur ? PAL.cyan : PAL.line, 1,
                      cur ? PAL.seltint : PAL.panel);
            gfx_text(x + 12, y + 4, "BUILD TRACK", PAL.cyan, 1);
            gfx_text_right(CW - 10, y + 5, ">", PAL.dim, 0);
        }
        y += rh;
    }
    char b[32]; snprintf(b, sizeof b, "%d LAPS SELECTED", rec_selected_count());
    gfx_text(6, CH - 46, b, PAL.dim, 0);
    gfx_text_center(CW / 2, CH - 32, "ROTATE SELECT  PUSH TOGGLE/BUILD  BACK", PAL.dim, 0);
}

static void render_rec_preview(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("FUSED TRACK", 4);
    if (!s_map_ready) {
        map_init(&s_map, 4, 22, CW - 8, CH - 56);
        map_set_track(&s_map, &g.sessionTrack);
        s_map_ready = true;
    }
    map_begin(&s_map);
    map_track_ribbon(&s_map, g.sessionTrack.widthM > 0 ? g.sessionTrack.widthM : TRACK_WIDTH_M, PAL.line2);
    map_centerline(&s_map, PAL.dim, 3);
    pt_t sp = track_point_at(&g.sessionTrack, 0);
    pt_t st = track_tangent_at(&g.sessionTrack, 0);
    map_start_checker_at(&s_map, sp, st, RGB565(0, 0, 0));
    gfx_text_center(CW / 2, HINT_Y, "PUSH CONFIRM - BACK REDO", PAL.dim, 0);
}

/* ================= RACING ================= */
static void render_panel_dots(void) {
    for (int i = 0; i < 4; i++) {
        int x = CW - 6 - (4 - i) * 9;
        gfx_fill(x, CH - 10, 5, 5, i == g.panel ? PAL.cyan : PAL.dotoff);
    }
}

static float track_line_fraction(const track_t *t) {
    if (!t || !t->geo || t->nscale <= 1e-9f) return 0.0f;
    geo_ref_t r = { t->glat0, t->glon0 };
    float mx, my;
    geo_meters(&r, t->line_lat, t->line_lon, &mx, &my);
    pt_t q = { mx * t->nscale + t->nox, my * t->nscale + t->noy };
    float s = 0, dist = 0;
    if (!track_project(t, q, &s, &dist)) return 0.0f;
    return s / (float)t->N;
}

static void racing_map(bool recorded, engine_t *e, float dt) {
    if (!s_map_ready) {
        map_init(&s_map, 0, 20, CW, CH - 22);
        map_set_padding(&s_map, 8);
        if (recorded && e->track) map_set_track(&s_map, e->track);
        s_map_ready = true;
    }
    map_begin(&s_map);
    if (recorded) {
        map_centerline(&s_map, PAL.dim, 3);
    } else {
        map_fit_engine(&s_map, e, 0.28f);
        map_smooth(&s_map, dt, 4);
    }
    for (int l = 0; l < e->nLaps; l++)
        map_trace(&s_map, e->laps[l].gps, e->laps[l].nGps, PAL.gpstracehist, 2);
    map_trace(&s_map, e->gpsLapTrace, e->nGps, PAL.gpstrace, 2);
    map_trail(&s_map, e);
    if (!e->track) return;
    if (recorded) {
        float sf = track_line_fraction(e->track);
        pt_t sp = track_point_at(e->track, sf);
        pt_t st = track_tangent_at(e->track, sf);
        pt_t lp, ld;
        if (track_line_norm(e->track, &lp, &ld)) { sp = lp; st = ld; }
        map_start_checker_at(&s_map, sp, st, RGB565(0, 0, 0));
        for (int i = 0; i < e->track->nsec; i++) map_tick(&s_map, e->track->sections[i], PAL.orange, 4);
        float f = engine_progress(e);
        pt_t cp = track_point_at(e->track, f);
        pt_t ct = track_tangent_at(e->track, f);
        if (e->track->reverse) { ct.x = -ct.x; ct.y = -ct.y; }
        map_start_arrow_at(&s_map, cp, ct, PAL.red);
    } else {
        pt_t sp = track_point_at(e->track, 0);
        pt_t st = track_tangent_at(e->track, 0);
        map_start_mark_at(&s_map, sp, st, PAL.white);
        map_car_at(&s_map, track_point_at(e->track, engine_progress(e)),
                   track_tangent_at(e->track, engine_progress(e)), PAL.green);
    }
}

static int   s_delta_last_lap = -1;
static float s_delta_shown = 0.0f;
static bool  s_delta_valid = false;
static delta_color_state_t s_delta_col;

/* Clear delta display + colour hysteresis on race enter / lap change. */
static void delta_display_reset(void) {
    s_delta_last_lap = -1;
    s_delta_shown = 0.0f;
    s_delta_valid = false;
    delta_color_reset(&s_delta_col);
}

static float delta_display_value(engine_t *e) {
    if (!s_delta_valid || e->lap != s_delta_last_lap) {
        s_delta_last_lap = e->lap;
        s_delta_shown = e->diff;
        s_delta_valid = true;
        delta_color_reset(&s_delta_col);   /* new lap: apply colour immediately */
    } else if (fabsf(e->diff - s_delta_shown) >= DELTA_DEADBAND_S) {
        s_delta_shown = e->diff;
    }
    return s_delta_shown;
}

/* Stable red/green/neutral colour for the delta text and panel-1 background:
 * candidate colour must persist DELTA_COLOR_HOLD_S before switching. */
static int delta_display_color(float shown) {
    return delta_color_update(&s_delta_col, shown, isfinite(shown),
                              g.now * 0.001f, DELTA_COLOR_HOLD_S);
}

static void race_gps_alert_reset(void) {
    g.gps_3d_lost_s = 0;
    g.gps_3d_red_t = 0;
    g.gps_3d_blue_t = 0;
    g.gps_3d_red_done = false;
}

static void race_gps_alert_update(bool has_3d, float dt) {
    if (has_3d) {
        if (g.gps_3d_lost_s > 0.0f || g.gps_3d_red_done) {
            g.gps_3d_blue_t = 3.0f;
        }
        g.gps_3d_lost_s = 0;
        g.gps_3d_red_t = 0;
        g.gps_3d_red_done = false;
    } else {
        g.gps_3d_blue_t = 0;
        if (g.gps_3d_lost_s < 1000.0f) g.gps_3d_lost_s += dt;
        if (!g.gps_3d_red_done && g.gps_3d_lost_s >= 10.0f) {
            g.gps_3d_red_done = true;
            g.gps_3d_red_t = 10.0f;
        }
    }
    if (g.gps_3d_red_t > 0.0f) {
        g.gps_3d_red_t -= dt;
        if (g.gps_3d_red_t < 0.0f) g.gps_3d_red_t = 0;
    }
    if (g.gps_3d_blue_t > 0.0f) {
        g.gps_3d_blue_t -= dt;
        if (g.gps_3d_blue_t < 0.0f) g.gps_3d_blue_t = 0;
    }
}

#define LAP_FLASH_INV_MS       250    /* checkerboard inversion period */
#define LAP_FLASH_TILE_MAIN    24     /* 360x240 -> 15x10 tiles exactly */
#define LAP_FLASH_TILE_ALT     20     /* 320x240 -> 16x12 tiles exactly */
#define LAP_FLASH_BLACK        0x0000u
#define LAP_FLASH_WHITE        0xFFFFu

int lap_flash_tile_size(void) {
    return (CW % LAP_FLASH_TILE_MAIN == 0) ? LAP_FLASH_TILE_MAIN
                                           : LAP_FLASH_TILE_ALT;
}

uint8_t lap_flash_color_pick(bool is_session_best, bool has_prev,
                             float prev_time, float lap_time) {
    if (is_session_best) return 2;   /* purple: session fastest has priority */
    if (has_prev && lap_time > 0.0f && lap_time < prev_time)
        return 0;                    /* green: faster than previous lap */
    return 1;                        /* yellow: slower/equal/no previous lap */
}

static int lap_flash_phase_ms(int ms) {
    if (ms < 0) ms = 0;
    return (ms / LAP_FLASH_INV_MS) & 1;
}

int lap_flash_phase(float rec_flash) {
    float elapsed = 2.0f - rec_flash;
    if (elapsed < 0.0f) elapsed = 0.0f;
    int ms = (int)(elapsed * 1000.0f + 0.5f);
    return lap_flash_phase_ms(ms);
}

static bool s_lapflash_hold;
static int  s_lapflash_hold_ms = 100;

/* Write a full-screen black/white checkerboard straight into the physical
 * framebuffer: at 20 fps the 2 s flash must not spend tens of ms issuing
 * scaled logical gfx_fill() calls. Logical tiles map exactly to physical
 * tiles (480: 24*4/3=32 -> 15x10; 320: 20 -> 16x12). */
static void lap_fb_run(uint16_t *dst, int n, uint16_t c) {
    uint32_t v32 = (uint32_t)c | ((uint32_t)c << 16);
    uint64_t v64 = (uint64_t)v32 | ((uint64_t)v32 << 32);
    int i = 0;
    if (((uintptr_t)dst & 7u) == 0) {
        while (i + 4 <= n) { *(uint64_t *)(dst + i) = v64; i += 4; }
    } else if (((uintptr_t)dst & 3u) == 0) {
        while (i + 2 <= n) { *(uint32_t *)(dst + i) = v32; i += 2; }
    }
    while (i < n) dst[i++] = c;
}

static void draw_lap_checkerboard(int phase) {
    const int tile = lap_flash_tile_size();
    /* Full white base (also replaces the deferred stage clear), then paint
     * only the black tiles straight into the physical framebuffer. */
    gfx_fill(0, 0, CW, CH, LAP_FLASH_WHITE);
    uint16_t *fb = gfx_fb();
    if (!fb) return;
    int pt = (int)lroundf((float)tile * UI_SCALE);
    if (pt < 1) pt = 1;
    for (int y = 0; y < LCD_H; y++) {
        int gy = y / pt;
        uint16_t *row = fb + (size_t)y * LCD_W;
        int x = 0;
        while (x < LCD_W) {
            int gx = x / pt;
            int x2 = (gx + 1) * pt;
            if (x2 > LCD_W) x2 = LCD_W;
            if (((gx + gy + phase) & 1) == 0)
                lap_fb_run(row + x, x2 - x, LAP_FLASH_BLACK);
            x = x2;
        }
    }
}

static bool lap_flash_visible(void) {
    if (g.rec_flash_time <= 0.0f) return false;
    return s_lapflash_hold || g.rec_flash > 0.0f;
}

static void lap_flash_engine(const engine_t *e) {
    g.rec_flash = 2.0f;
    g.rec_flash_time = 0;
    g.rec_flash_lap = 0;
    g.rec_flash_color = 1;
    if (e->lapLogN <= 0) return;
    int li = e->lapLogN - 1;
    float t = e->lapLogTime[li];
    if (t <= 0) return;
    g.rec_flash_time = t;
    g.rec_flash_lap = e->lapLogIndex[li];
    bool best = e->hasBestLap && e->bestIndex == e->lapLogIndex[li];
    bool has_prev = li >= 1;
    float prev = has_prev ? e->lapLogTime[li - 1] : 0.0f;
    g.rec_flash_color = lap_flash_color_pick(best, has_prev, prev, t);
}

static void render_lap_flash(void) {
    if (!lap_flash_visible()) return;
    bool hold = s_lapflash_hold;
    int phase = hold ? lap_flash_phase_ms(s_lapflash_hold_ms)
                     : lap_flash_phase(g.rec_flash);
    draw_lap_checkerboard(phase);

    char b[24];
    char label[16];
    u_fmt_time(b, sizeof b, g.rec_flash_time);
    snprintf(label, sizeof label, "LAP %d", g.rec_flash_lap);
    int tscale = 4;
    int max_w = CW - 56;
    while (tscale > 2 && gfx_text_w(b, tscale) > max_w) tscale--;
    int lw = gfx_text_w(label, 1);
    int tw = gfx_text_w(b, tscale);
    int bw = (lw > tw ? lw : tw) + 28;
    if (bw > CW - 16) bw = CW - 16;
    if (bw < 120) bw = 120;
    const int bh = 54;
    int bx = (CW - bw) / 2;
    int by = (CH - bh) / 2;
    gfx_fill(bx, by, bw, bh, LAP_FLASH_BLACK);
    gfx_rect2(bx, by, bw, bh, 2, LAP_FLASH_WHITE);
    gfx_text_center(CW / 2, by + 5, label, LAP_FLASH_WHITE, 1);
    gfx_text_center(CW / 2, by + 20, b, LAP_FLASH_WHITE, tscale);
}

#ifdef ROW_DEBUG
void screens_dbg_lapflash(int color, int elapsed_ms, int on) {
    if (!on) {
        s_lapflash_hold = false;
        s_lapflash_hold_ms = 0;
        g.rec_flash = 0.0f;
        g.rec_flash_time = 0.0f;
        g.rec_flash_lap = 0;
        g.rec_flash_color = 1;
        return;
    }
    if (elapsed_ms < 0) elapsed_ms = 0;
    if (elapsed_ms > 1999) elapsed_ms = 1999;
    if (color < 0) color = 0;
    if (color > 2) color = 2;
    s_lapflash_hold = true;
    s_lapflash_hold_ms = elapsed_ms;
    g.rec_flash = 2.0f - (float)elapsed_ms / 1000.0f;
    g.rec_flash_time = 39.936f;
    g.rec_flash_lap = 3;
    g.rec_flash_color = (uint8_t)color;
}
#endif

static void render_racing_panel(bool recorded, engine_t *e, float dt) {
    char b[24], b2[24];
    if (g.panel == 0) {
        racing_map(recorded, e, dt);
        u_fmt_time(b, sizeof b, e->elapsed);
        gfx_text(8, 3, b, PAL.white, 2);
        float delta_show = delta_display_value(e);
        int dcol = delta_display_color(delta_show);
        u_fmt_delta(b2, sizeof b2, delta_show, 3);
        uint16_t dc = dcol == DELTA_COLOR_NEUTRAL ? PAL.dim
                    : (dcol == DELTA_COLOR_RED ? PAL.red : PAL.green);
        gfx_text_right(TOP_R, 3, b2, dc, 2);
    } else if (g.panel == 1) {
        float delta_show = delta_display_value(e);
        int dcol = delta_display_color(delta_show);
        bool neutral = (dcol == DELTA_COLOR_NEUTRAL);
        uint16_t top_bg = neutral ? PAL.surface
                         : (dcol == DELTA_COLOR_RED ? PAL.red : PAL.green);
        int top_h = CH * 2 / 3;
        gfx_fill(0, 0, CW, CH, PAL.stage);
        gfx_fill(0, 0, CW, top_h, top_bg);

        /* Delta is the primary timing-tower value. */
        gfx_text_ext(12, 3, "DELTA", PAL.white, 1, 4);
        snprintf(b2, sizeof b2, e->outlap_pending ? "OUTLAP" : "LAP %d", e->lap);
        gfx_text_ext_right(CW - 12, 3, b2, PAL.white, 1, 4);
        if (neutral) snprintf(b, sizeof b, "--.---");
        else u_fmt_delta(b, sizeof b, delta_show, 3);
        gfx_text_ext_center(CW / 2, 22, b, PAL.white, 5, 4);

        /* Live lap time is the second line. */
        int ly = top_h / 2 + 6;
        gfx_text_ext(12, ly, "LIVE", PAL.white, 1, 4);
        u_fmt_time(b, sizeof b, e->elapsed);
        gfx_text_ext_center(CW / 2, ly + 18, b, PAL.white, 4, 4);

        /* Best lap below the coloured header. */
        int by = top_h + 8;
        gfx_text_ext(12, by, "BEST", PAL.gold, 1, 4);
        if (e->hasBestLap) {
            snprintf(b2, sizeof b2, "L%d", e->bestIndex);
            gfx_text_ext_right(CW - 12, by, b2, PAL.gold, 1, 4);
            u_fmt_time(b, sizeof b, e->bestTime);
            gfx_text_ext_center(CW / 2, by + 22, b, PAL.white, 4, 4);
        } else {
            gfx_text_ext_center(CW / 2, by + 22, "--:--.---", PAL.dim, 4, 4);
        }
    } else if (g.panel == 2) {
        gps_state_t *gp = gps_get();
        bool real = recorded && (gp->source == 0 || gp->source == 1);
        int sats_used = real ? gp->sats_used : g.gnss.used;
        int sats_vis = real ? gp->sats_visible : g.gnss.visible;
        float hdop = real ? gp->hdop : g.gnss.hdop;
        int fix = real ? gp->fix_type : g.gnss.fix;
        float alt = real ? gp->alt : (e->track ? engine_alt_m(e) : 0.0f);
        int hdg = real && gp->has_pos ? (int)lroundf(gp->course) :
                  (e->track ? (int)lroundf(engine_heading_deg(e)) : 0);

        /* large G-G plot on the left, with absolute FWD/RIGHT/LEFT/REV
         * component values in its four corners */
        const int gx = 14, gy = 50;
        const int gw = CW * 45 / 100, gh = CH - gy - 34;
        map_draw_gmeter(gx, gy, gw, gh, e->gLat, e->gLong,
                        e->gTrail, e->nGTrail, 2);
        char gv[16];
        u_fmt_f(gv, sizeof gv, e->gLong > 0 ? e->gLong : 0, 2);
        gfx_text_center(gx + gw / 2, gy - 26, "FWD", PAL.dim, 0);
        gfx_text_center(gx + gw / 2, gy - 16, gv, PAL.white, 1);
        u_fmt_f(gv, sizeof gv, e->gLat > 0 ? e->gLat : 0, 2);
        gfx_text_right(gx + gw + 4, gy + gh / 2 - 6, "RIGHT", PAL.dim, 0);
        gfx_text_right(gx + gw + 4, gy + gh / 2 + 5, gv, PAL.white, 1);
        u_fmt_f(gv, sizeof gv, e->gLat < 0 ? -e->gLat : 0, 2);
        gfx_text(4, gy + gh / 2 - 6, "LEFT", PAL.dim, 0);
        gfx_text(4, gy + gh / 2 + 5, gv, PAL.white, 1);
        u_fmt_f(gv, sizeof gv, e->gLong < 0 ? -e->gLong : 0, 2);
        gfx_text_center(gx + gw / 2, gy + gh + 4, "REV", PAL.dim, 0);
        gfx_text_center(gx + gw / 2, gy + gh + 14, gv, PAL.white, 1);

        /* speed + distance, same information as before */
        const int cx2 = gx + gw + 40;
        const int rx2 = CW - 12;
        int sx = e->track ? (int)lroundf(engine_speed_kmh(e)) : 0;
        snprintf(b, sizeof b, "%d", sx);
        gfx_text(cx2, 20, "SPEED", PAL.dim, 0);
        gfx_text(cx2 - 4, 28, b, PAL.white, 6);
        gfx_text(cx2 + 2, 84, "KM/H", PAL.dim, 0);
        snprintf(b, sizeof b, "%.0f M", e->track ? engine_dist_m(e) : 0.0f);
        gfx_text(cx2 + 2, 102, "DIST", PAL.dim, 0);
        gfx_text(cx2 + 2, 114, b, PAL.cyan, 1);

        /* real GNSS status in the lower-right */
        const int gy2 = 136, gs = 16;
        gfx_hline(cx2 - 2, gy2, rx2 - cx2 + 2, PAL.line2);
        gfx_text(cx2, gy2 + 6, "GNSS", PAL.cyan, 0);
        snprintf(b, sizeof b, "%d/%d", sats_used, sats_vis);
        gfx_text(cx2, gy2 + 6 + gs, "SATS", PAL.dim, 0);
        gfx_text_right(rx2, gy2 + 6 + gs, b, sats_used ? PAL.green : PAL.red, 0);
        u_fmt_f(b, sizeof b, hdop, 1);
        gfx_text(cx2, gy2 + 6 + gs * 2, "HDOP", PAL.dim, 0);
        gfx_text_right(rx2, gy2 + 6 + gs * 2, b, PAL.text, 0);
        gfx_text(cx2, gy2 + 6 + gs * 3, "FIX", PAL.dim, 0);
        gfx_text_right(rx2, gy2 + 6 + gs * 3, fix_str(fix), fix ? PAL.green : PAL.red, 0);
        u_fmt_f(b, sizeof b, alt, 1);
        gfx_text(cx2, gy2 + 6 + gs * 4, "ALT", PAL.dim, 0);
        gfx_text_right(rx2, gy2 + 6 + gs * 4, b, PAL.text, 0);
        snprintf(b, sizeof b, "%d", hdg);
        gfx_text(cx2, gy2 + 6 + gs * 5, "HDG", PAL.dim, 0);
        gfx_text_right(rx2, gy2 + 6 + gs * 5, b, PAL.text, 0);
        if (real) {
            snprintf(b, sizeof b, "%s", gps_pps_ok() ? "PPS" : "--");
            gfx_text(cx2, gy2 + 6 + gs * 6, "SYNC", PAL.dim, 0);
            gfx_text_right(rx2, gy2 + 6 + gs * 6, b, gps_pps_ok() ? PAL.green : PAL.dim, 0);
        }
    } else {
        gfx_fill(0, 0, CW, CH, PAL.stage);
        title_c("SECTOR SPLITS", 6);
        int n = e->track ? ((recorded && e->track) ? e->track->nsec : g.session_nsec) : 0;
        const float *sections = (recorded && e->track) ? e->track->sections : g.sessionSections;
        float deltas[MAX_SECTIONS];
        int cur = -1;
        if (n) {
            engine_section_deltas(e, deltas);
            float prog = engine_progress(e);
            for (int i = 0; i < n; i++) if (prog <= sections[i]) { cur = i; break; }
        }
        if (cur < 0) cur = n - 1;
        if (!n) {
            hint_c("NO SECTION DATA", 80);
        } else {
            float start = 0;
            const int rh = (HINT_Y - 8 - 26) / 6;
            for (int i = 0; i < n && i < 6; i++) {
                int y = 26 + i * rh;
                int ph = rh - 4;
                int ty = y + (ph - 11) / 2;
                bool on = i == cur;
                gfx_pxbox(12, y, CW - 24, ph, on ? PAL.cyan : PAL.line, 1, on ? PAL.seltint : PAL.surface);
                snprintf(b, sizeof b, "S%d", i + 1);
                gfx_text(20, ty, b, PAL.white, 1);
                snprintf(b, sizeof b, "%d-%d%%", (int)(start * 100), (int)(sections[i] * 100));
                gfx_text(70, ty, b, PAL.dim, 1);
                if (isnan(deltas[i])) {
                    gfx_text_right(CW - 20, ty, "--.---", PAL.dim, 1);
                } else {
                    u_fmt_delta(b2, sizeof b2, deltas[i], 3);
                    uint16_t c = fabsf(deltas[i]) < 0.02f ? PAL.dim : (deltas[i] > 0 ? PAL.red : PAL.green);
                    gfx_text_right(CW - 20, ty, b2, c, 1);
                }
                start = sections[i];
            }
        }
        hint_c("PUSH END RACE", HINT_Y);
    }
    render_lap_flash();
}

/* ================= LAP SELECT ================= */
static void render_lap_select(void) {
    char b[24];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    const int mapw = CW * 55 / 100;
    if (!s_map_ready) { map_init(&s_map, 0, 0, mapw, CH); if (g.engine.track) map_set_track(&s_map, g.engine.track); s_map_ready = true; }
    map_begin(&s_map);
    map_centerline(&s_map, PAL.centerline, 2);
    for (int i = 0; i < g.engine.nLaps; i++)
        map_trace(&s_map, g.engine.laps[i].trace, g.engine.laps[i].nTrace,
                  (i < g.lapChecked_cap && g.lapChecked[i]) ? PAL.cyan : PAL.histtrace, 2);
    title_c("SELECT LAPS", 6);
    int start, end;
    windowed(g.engine.nLaps, g.sel, 5, &start, &end);
    const int lx = mapw + 10, lw = CW - lx - 8;
    const int rh = (CH - 24 - 60) / 5;
    for (int i = start; i < end; i++) {
        int y = 24 + (i - start) * rh;
        int ph = rh - 4;
        int ty = y + (ph - 11) / 2;
        bool cur = i == g.sel;
        gfx_pxbox(lx, y, lw, ph, cur ? PAL.white : PAL.line, 1, PAL.surface);
        gfx_fill(lx + 8, ty + 1, 8, 8,
                 (i < g.lapChecked_cap && g.lapChecked[i]) ? PAL.green : PAL.checkboxoff);
        snprintf(b, sizeof b, "L%d", g.engine.laps[i].index);
        gfx_text(lx + 24, ty, b, PAL.dim, 1);
        u_fmt_time(b, sizeof b, g.engine.laps[i].time);
        gfx_text_right(CW - 12, ty, b, PAL.text2, 1);
    }
    int nsel = 0;
    for (int i = 0; i < g.engine.nLaps; i++) if (g.lapChecked[i]) nsel++;
    snprintf(b, sizeof b, "PICKED %d / MIN 2", nsel);
    gfx_text(lx, CH - 42, b, PAL.dim, 0);
    gfx_text_center(CW / 2, HINT_Y, "ROTATE SELECT - PUSH CHECK - 2xPUSH GO", PAL.dim, 0);
}

/* ================= SECTION MARKING ================= */
static void render_section(void) {
    char b[32];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    if (g.sessionTrack.N <= 0) { title_c("SECTION", 6); hint_c("NO ACTIVE TRACK", 100); return; }
    const int mapw = CW * 55 / 100;
    if (!s_map_ready) { map_init(&s_map, 0, 0, mapw, CH); map_set_track(&s_map, &g.sessionTrack); s_map_ready = true; }
    map_begin(&s_map);
    map_track_ribbon(&s_map, g.sessionTrack.widthM > 0 ? g.sessionTrack.widthM : TRACK_WIDTH_M, PAL.line2);
    map_centerline(&s_map, PAL.dim, 3);
    map_start_line(&s_map, 0, PAL.white);
    for (int i = 0; i < g.sec_n; i++) map_tick(&s_map, g.sec_sections[i], PAL.orange, 6);
    if (!isnan(g.sec_cand)) map_tick(&s_map, g.sec_cand, PAL.yellow, 7);
    bool blink = ((int)(g.now / 250)) % 2 == 0;
    map_marker(&s_map, g.sec_pos, PAL.orange, 5, blink);
    title_c("SECTION", 6);
    const int rx = mapw + 12;
    snprintf(b, sizeof b, "MARKED %d", g.sec_n);
    gfx_text(rx, 24, b, PAL.orange, 1);
    snprintf(b, sizeof b, "POS %d%%", (int)(g.sec_pos * 100));
    gfx_text(rx, 42, b, PAL.orange, 1);
    snprintf(b, sizeof b, "REMAIN %d%%", (int)((1 - g.sec_prev) * 100));
    gfx_text(rx, 60, b, PAL.orange, 1);
    if (!isnan(g.sec_cand)) {
        snprintf(b, sizeof b, "CAND %d%%", (int)(g.sec_cand * 100));
        gfx_text(rx, 78, b, PAL.yellow, 1);
    }
    gfx_text(rx, CH - 70, "ROTATE MOVE", PAL.dim, 1);
    gfx_text(rx, CH - 54, "PUSH MARK", PAL.dim, 1);
    gfx_text(rx, CH - 38, "2xPUSH FINISH", PAL.dim, 1);
    gfx_text(rx, CH - 22, "BACK EXIT", PAL.dim, 1);
}

/* ================= VEHICLE SELECT ================= */
static int vehicle_of(int stored) { return stored & 0x0F; }
static bool vehicle_reverse(int stored) { return (stored & VEH_REVERSE_FLAG) != 0; }
static const char *vehicle_code(int stored) {
    int v = vehicle_of(stored);
    return v >= 0 && v < VEH_COUNT ? VEH_NAMES[v] : "?";
}
static const char *vehicle_name(int stored) {
    int v = vehicle_of(stored);
    return v >= 0 && v < VEH_COUNT ? VEH_FULL[v] : "UNKNOWN";
}
static uint16_t vehicle_color(int stored) {
    int v = vehicle_of(stored);
    return v >= 0 && v < VEH_COUNT ? VEH_COLORS[v] : PAL.dim;
}
static uint16_t vehicle_dark(int stored) {
    int v = vehicle_of(stored);
    return v >= 0 && v < VEH_COUNT ? VEH_DARK[v] : PAL.panel;
}

static const char *cloud_track_ui_label(const track_t *t, uint16_t *col) {
    cloud_track_state_t st = cloud_sync_track_state(t);
    uint16_t c = PAL.dim;
    switch (st) {
    case CLOUD_TRACK_SYNCED: c = PAL.green; break;
    case CLOUD_TRACK_UPDATE: c = PAL.yellow; break;
    case CLOUD_TRACK_SYNCING: c = PAL.yellow; break;
    case CLOUD_TRACK_LOCAL_ONLY: c = PAL.dim; break;
    case CLOUD_TRACK_LOCAL_NEWER: c = PAL.orange; break;
    default: c = PAL.dim; break;
    }
    if (col) *col = c;
    return cloud_sync_track_state_name(st);
}


static void vehicle_logo(int x, int y, int w, int h, int type, bool on) {
    (void)on;
    if (type < 0 || type >= VEH_COUNT || w <= 0 || h <= 0) return;
    const uint16_t *px = VEH_LOGOS[type];
    const uint8_t *mask = VEH_LOGOS_MASK[type];
    for (int row = 0; row < h; row++) {
        int sy = row * VEH_LOGO_H / h;
        for (int col = 0; col < w; col++) {
            int sx = col * VEH_LOGO_W / w;
            int i = sy * VEH_LOGO_W + sx;
            if (!(mask[i >> 3] & (1u << (i & 7)))) continue;
            gfx_pixel(x + col, y + row, px[i]);
        }
    }
}

static void render_vehicle(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c((s_vehicle_after == VEH_AFTER_SAVE_LOG ||
             s_vehicle_after == VEH_AFTER_SAVE_NEW) ?
            "SAVE RACE LOG - VEHICLE" : "SELECT VEHICLE", 3);
    const int K = (CH >= 300) ? 6 : 5;
    int start, end;
    windowed(VEH_COUNT, g.sel, K, &start, &end);
    const int top = 24, bottom = HINT_Y - 4;
    const int rh = (bottom - top) / K;
    for (int i = start; i < end; i++) {
        int y = top + (i - start) * rh;
        int ph = rh - 4;
        bool on = i == g.sel;
        panel_box(10, y, CW - 20, ph, on, false);
        if (on) gfx_rect(9, y - 1, CW - 18, ph + 2, VEH_COLORS[i]);
        gfx_fill(13, y + 3, 4, ph - 6, VEH_COLORS[i]);
        int isz = ph - 8;
        if (isz > 36) isz = 36;
        if (isz < 16) isz = 16;
        vehicle_logo(22, y + (ph - isz) / 2, isz, isz, i, on);
        int tx = 22 + isz + 10;
        gfx_text(tx, y + (ph - 14) / 2, VEH_FULL[i],
                 on ? VEH_COLORS[i] : PAL.text, 2);
        gfx_text_right(CW - 18, y + (ph - 8) / 2, VEH_NAMES[i],
                       on ? PAL.white : PAL.dim, 1);
    }
    if (start > 0) gfx_text(CW - 12, top + 2, "^", PAL.cyan, 1);
    if (end < VEH_COUNT) gfx_text(CW - 12, bottom - 13, "v", PAL.cyan, 1);
    hint_c("ROTATE SELECT - PUSH CONFIRM - BACK", HINT_Y);
}


/* ================= TRACK NAMING ================= */
static void render_naming(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("NAME TRACK", 6);
    char big[2] = {g.avail[g.sel], 0};
    int big_y = CH / 2 - 60;
    gfx_text_center(CW / 2, big_y, big, PAL.cyan, 8);
    int step = 8, total = g.navail * step;
    int x0 = (CW - total) / 2;
    int row_y = big_y + 110;
    for (int i = 0; i < g.navail; i++) {
        char ch[2] = {g.avail[i], 0};
        if (i == g.sel) {
            gfx_fill(x0 + i * step - 1, row_y - 4, 8, 14, PAL.cyan);
            gfx_text(x0 + i * step, row_y, ch, PAL.white, 0);
        } else {
            gfx_text(x0 + i * step, row_y, ch, PAL.glyphoff, 0);
        }
    }
    hint_c("ROTATE LETTER - PUSH SAVE", HINT_Y);
}

/* ================= TRACK LIST ================= */
static void render_track_list(void) {
    char info[32];
    int used = tstore_count(), cap = tstore_capacity();
    snprintf(info, sizeof info, "%d/%d", used, cap);
    render_track_grid("TRACKS", g.cursor, false, info);
}

static bool track_line_norm(const track_t *t, pt_t *p, pt_t *dir) {
    if (!t || !t->geo || t->nscale <= 1e-9f) return false;
    geo_ref_t r = { t->glat0, t->glon0 };
    float mx, my;
    geo_meters(&r, t->line_lat, t->line_lon, &mx, &my);
    p->x = mx * t->nscale + t->nox;
    p->y = my * t->nscale + t->noy;
    dir->x = cosf(t->line_hdg);
    dir->y = sinf(t->line_hdg);
    return true;
}

/* ================= TRACK DETAIL / BEST ================= */
static void render_track_detail(void) {
    track_t *t = g.engine.track;
    if (!t) { title_c("TRACK DETAIL", 6); hint_c("NO TRACK", 80); return; }
    char b[40];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    const int mapw = CW / 2;
    const int rx = mapw + 10;
    if (!s_map_ready) { map_init(&s_map, 0, 0, mapw, CH); map_set_track(&s_map, t); s_map_ready = true; }
    map_begin(&s_map);
    map_centerline(&s_map, PAL.yellow, 6);
    pt_t line_p, line_d;
    if (track_line_norm(t, &line_p, &line_d)) {
        map_start_line_arrow_m(&s_map, line_p, line_d, t->start_width,
                               t->reverse ? PAL.orange : PAL.red);
    }
    {
        char nm[40];
        fit_text_width(nm, sizeof nm, t->name, rx - 12, 1);
        gfx_text(6, 4, nm, PAL.cyan, 1);
    }
    gfx_text(rx, 22, "BEST", PAL.dim, 0);
    float best[VEH_COUNT][2];
    for (int v = 0; v < VEH_COUNT; v++) { best[v][0] = -1; best[v][1] = -1; }
    for (int i = 0; i < g.nlog; i++) {
        histrec_t *r = &g.log[i];
        if (!hist_track_matches(r, t)) continue;
        int v = vehicle_of(r->vehicle);
        if (v < 0 || v >= VEH_COUNT) continue;
        /* Direction belongs to the historical log itself: legacy/CW logs have
         * no reverse flag and must never fall back to the track's current
         * direction. */
        bool rev = vehicle_reverse(r->vehicle);
        for (int k = 0; k < r->lapCount && r->lapTime; k++) {
            if (r->lapTime[k] <= 0) continue;
            if (best[v][rev ? 1 : 0] < 0 || r->lapTime[k] < best[v][rev ? 1 : 0])
                best[v][rev ? 1 : 0] = r->lapTime[k];
        }
    }
    typedef struct { uint8_t v; uint8_t rev; float t; } best_row_t;
    best_row_t rows[VEH_COUNT * 2];
    int nrows = 0;
    for (int v = 0; v < VEH_COUNT; v++) {
        for (int d = 0; d < 2; d++) {
            if (best[v][d] > 0) {
                rows[nrows].v = (uint8_t)v;
                rows[nrows].rev = (uint8_t)d;
                rows[nrows].t = best[v][d];
                nrows++;
            }
        }
    }
    const int list_top = 36;
    const int status_y = CH - 94;
    const int list_bottom = status_y - 2;
    const int list_w = CW - rx - 8;
    if (nrows == 0) {
        gfx_text_center(rx + list_w / 2, list_top + 18, "NO BEST LAP", PAL.dim, 0);
    } else {
        int avail = list_bottom - list_top;
        int row_h = (nrows <= 4) ? (avail / nrows) : (avail / nrows);
        if (row_h > 28) row_h = 28;
        if (row_h < 8) row_h = 8;
        int box_h = (row_h >= 24) ? row_h - 4 : (row_h >= 16 ? row_h - 2 : row_h - 1);
        int old_f1 = gfx_font_is_f1();
        int th = old_f1 ? (UI_W > 320 ? 13 : 9) : 7;
        bool switched_font = false;
        if (old_f1 && box_h < th + 2) {
            gfx_set_font(0);   /* compact fallback for 10-12 rows */
            switched_font = true;
            th = 7;
        }
        const int pad_x = 3;
        const int dir_gap = 5;
        const int min_gap = 8;
        const int time_r = rx + list_w - pad_x;
        const char *labels[VEH_COUNT * 2];
        int max_lbl_w = 0;
        int max_time_w = 0;
        for (int i = 0; i < nrows; i++) {
            labels[i] = VEH_NAMES[rows[i].v];
            int lw = gfx_text_w(labels[i], 0);
            if (lw > max_lbl_w) max_lbl_w = lw;
            u_fmt_time(b, sizeof b, rows[i].t);
            int tw = gfx_text_w(b, 0);
            if (tw > max_time_w) max_time_w = tw;
        }
        int max_dir_w = gfx_text_w("cw", 0);
        int ccw_w = gfx_text_w("ccw", 0);
        if (ccw_w > max_dir_w) max_dir_w = ccw_w;
        int fixed = dir_gap + max_dir_w + min_gap + max_time_w;
        int avail_badge = list_w - 2 * pad_x - fixed;
        int badge_w = max_lbl_w + 8;
        if (badge_w > avail_badge) {
            /* 480/F1 + Chinese pixel mode: shorten 200CC to 200 first */
            for (int i = 0; i < nrows; i++)
                if (rows[i].v == 0) labels[i] = "200";
            max_lbl_w = 0;
            for (int i = 0; i < nrows; i++) {
                int lw = gfx_text_w(labels[i], 0);
                if (lw > max_lbl_w) max_lbl_w = lw;
            }
            badge_w = max_lbl_w + 8;
        }
        if (badge_w > avail_badge) badge_w = avail_badge;
        if (badge_w < 16) badge_w = 16;
        int dir_x = rx + pad_x + badge_w + dir_gap;
        for (int i = 0; i < nrows; i++) {
            int y = list_top + i * row_h;
            uint8_t v = rows[i].v;
            bool rev = rows[i].rev != 0;
            uint16_t vc = vehicle_color((int)v);
            uint16_t dc = rev ? PAL.orange : PAL.green;
            if (box_h >= 14) {
                gfx_pxbox(rx, y, list_w, box_h, PAL.line, 1, PAL.surface);
            } else {
                gfx_fill(rx, y, list_w, box_h, PAL.surface);
                gfx_hline(rx, y + box_h - 1, list_w, PAL.line2);
            }
            int badge_x = rx + pad_x;
            int badge_h = box_h >= 14 ? box_h - 4 : box_h - 2;
            int badge_y = y + (box_h - badge_h) / 2;
            gfx_fill(badge_x, badge_y, badge_w, badge_h, vehicle_dark((int)v));
            if (badge_h >= 12) gfx_rect(badge_x, badge_y, badge_w, badge_h, vc);
            int ty = y + (box_h - th) / 2;
            char lbl[16];
            fit_text_width(lbl, sizeof lbl, labels[i], badge_w - 6, 0);
            gfx_text_center(badge_x + badge_w / 2, ty, lbl, vc, 0);
            /* lowercase bypasses the CW/CCW i18n dictionary so the compact
             * direction tag stays CW/CCW (not wide Chinese words) in list rows */
            gfx_text(dir_x, ty, rev ? "ccw" : "cw", dc, 0);
            u_fmt_time(b, sizeof b, rows[i].t);
            gfx_text_right(time_r, ty, b, PAL.white, 0);
        }
        if (switched_font) gfx_set_font(old_f1);
    }
    float start_pct = 0.0f;
    if (t->geo && t->nscale > 1e-9f) {
        geo_ref_t gr = { t->glat0, t->glon0 };
        float mx, my, sd, dd;
        geo_meters(&gr, t->line_lat, t->line_lon, &mx, &my);
        pt_t q = { mx * t->nscale + t->nox, my * t->nscale + t->noy };
        if (track_project(t, q, &sd, &dd)) start_pct = sd / (float)t->N;
    }
    {
        uint16_t cc = PAL.dim;
        const char *cl = cloud_track_ui_label(t, &cc);
        char raw[40], fb[40];
        snprintf(raw, sizeof raw, "CLOUD: %s", cl);
        fit_text_width(fb, sizeof fb, raw, CW - rx - 8, 0);
        gfx_text(rx, status_y, fb, cc, 0);
    }
    char startbuf[40];
    snprintf(startbuf, sizeof startbuf, "START %.1f%%  %s", start_pct * 100.0f,
             t->reverse ? "CCW" : "CW");
    gfx_text(rx, CH - 72, startbuf, PAL.dim, 0);
    blink_box(rx, CH - 54, CW - rx - 8, 20, "PUSH EDIT", PAL.cyan);
    hint_draw_fit_center(CW / 2, HINT_Y, TRACK_DETAIL_HINTS,
                         N_HINTS(TRACK_DETAIL_HINTS), CW - 8, 0);
}

/* ================= START LINE EDIT ================= */
static void render_track_start(void) {
    track_t *t = g.engine.track;
    if (!t) return;
    const int mapw = CW * 53 / 100;
    if (!s_map_ready) { map_init(&s_map, 0, 0, mapw, CH); map_set_track(&s_map, t); s_map_ready = true; }
    map_begin(&s_map);
    map_centerline(&s_map, PAL.yellow, 6);
    pt_t sp = track_point_at(t, g.start_f);
    pt_t st = track_tangent_at(t, g.start_f);
    float h = atan2f(st.y, st.x);
    if (s_edit_reverse) h += (float)M_PI;
    float offn = s_edit_offset * (t->nscale > 1e-9f ? t->nscale : 0.0f);
    sp.x += sinf(h) * offn;
    sp.y += -cosf(h) * offn;
    st.x = cosf(h); st.y = sinf(h);
    map_start_line_arrow_m(&s_map, sp, st, s_edit_width,
                           s_edit_reverse ? PAL.orange : PAL.red);

    char vals[TRACK_START_ITEMS][16];
    snprintf(vals[0], sizeof vals[0], "%.1f%%", g.start_f * 100.0f);
    snprintf(vals[1], sizeof vals[1], "%.1fm", (double)s_edit_width);
    snprintf(vals[2], sizeof vals[2], "%+.1fm", (double)s_edit_offset);
    snprintf(vals[3], sizeof vals[3], "%s", s_edit_reverse ? "CCW" : "CW");
    snprintf(vals[4], sizeof vals[4], ">");          /* SYNC SAT */
    snprintf(vals[5], sizeof vals[5], ">");          /* CLOUD SYNC */
    snprintf(vals[6], sizeof vals[6], ">");          /* SAVE */
    int rx = mapw + 8;
    const int list_top = 28, list_bottom = CH - 72;
    const int frh = (list_bottom - list_top) / TRACK_START_ITEMS;
    for (int i = 0; i < TRACK_START_ITEMS; i++) {
        int y = list_top + i * frh;
        int ph = frh - 4;
        int ty = y + (ph - 11) / 2;
        bool on = i == s_edit_field;
        bool ed = on && s_start_edit;
        panel_box(rx, y, CW - rx - 8, ph, on, false);
        if (ed) gfx_rect(rx - 1, y - 1, CW - rx - 6, ph + 2, PAL.cyan);
        gfx_text(rx + 6, ty, TRACK_START_NAMES[i], on ? PAL.white : PAL.text, 1);
        gfx_text_right(CW - 12, ty, vals[i],
                       ed ? PAL.yellow :
                       (i == 3 ? (s_edit_reverse ? PAL.orange : PAL.green) :
                        (i == 6 ? PAL.green : PAL.cyan)), 1);
    }
    if (s_start_edit) {
        gfx_text(rx, CH - 66, "ROTATE ADJUST", PAL.dim, 0);
        gfx_text(rx, CH - 54, "PUSH DONE", PAL.dim, 0);
        gfx_text(rx, CH - 40, "BACK CANCEL", PAL.dim, 0);
    } else {
        gfx_text(rx, CH - 66, "ROTATE SELECT", PAL.dim, 0);
        const char *act = s_edit_field < 4 ? "PUSH EDIT"
                        : (s_edit_field == 4 ? "PUSH RUN"
                        : (s_edit_field == 5 ? "PUSH UPLOAD" : "PUSH SAVE"));
        gfx_text(rx, CH - 54, act, PAL.dim, 0);
        gfx_text(rx, CH - 40, "BACK EXIT", PAL.dim, 0);
    }
}

#define HIST_PREVIEW_PTS 96
static pt_t s_hdraw[96];
static void hist_draw96(tmap_t *m, const pt_t *pts, int n, uint16_t color) {
    if (n <= HIST_PREVIEW_PTS) {
        map_polyline(m, pts, n, color, 2);
        return;
    }
    for (int i = 0; i < HIST_PREVIEW_PTS; i++)
        s_hdraw[i] = pts[(int)((long)i * (n - 1) / (HIST_PREVIEW_PTS - 1))];
    map_polyline(m, s_hdraw, HIST_PREVIEW_PTS, color, 2);
}

static track_t *find_track_by_name(const char *name) {
    if (!name || !name[0]) return NULL;
    for (int i = 0; i < g.ntracks; i++)
        if (strcmp(g.tracks[i].name, name) == 0) return &g.tracks[i];
    return NULL;
}

/* Match a history record to a track: non-zero UUIDs are authoritative
 * (renames keep their logs); legacy/zero-UUID records fall back to the name. */
static bool hist_track_matches(const histrec_t *r, const track_t *t) {
    if (!r || !t) return false;
    if (!rb_uuid_is_zero(&r->track_id) && !rb_uuid_is_zero(&t->id))
        return rb_uuid_equal(&r->track_id, &t->id);
    return strcmp(r->trackName, t->name) == 0;
}

/* Resolve the current track for a history record (map/sections/background). */
static track_t *find_track_for_log(const histrec_t *r) {
    if (!r) return NULL;
    if (!rb_uuid_is_zero(&r->track_id)) {
        for (int i = 0; i < g.ntracks; i++)
            if (!rb_uuid_is_zero(&g.tracks[i].id) &&
                rb_uuid_equal(&g.tracks[i].id, &r->track_id))
                return &g.tracks[i];
    }
    return find_track_by_name(r->trackName);
}

#ifdef ROW_DEBUG
void screens_dbg_histmatch(void) {
    int ok = 1, cases = 0;
    histrec_t r;
    memset(&r, 0, sizeof r);
    track_t *t = (track_t *)heap_caps_calloc(1, sizeof(track_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t) { printf("HISTMATCH oom\n"); return; }
    uint8_t ua[16] = {0xa1,0xb2,0xc3,0xd4,1,2,3,4,5,6,7,8,9,10,11,12};
    uint8_t ub[16] = {0xa1,0xb2,0xc3,0xd4,1,2,3,4,5,6,7,8,9,10,11,13};
    /* 1. same UUID, different names -> match */
    memcpy(r.track_id.b, ua, 16);
    memcpy(t->id.b, ua, 16);
    snprintf(r.trackName, sizeof r.trackName, "%s", "OLD");
    snprintf(t->name, sizeof t->name, "%s", "NEW");
    if (!hist_track_matches(&r, t)) { ok = 0; printf("HISTMATCH fail same-uuid-diff-name\n"); }
    cases++;
    /* 2. zero UUID, same name -> match */
    memset(&r.track_id, 0, sizeof r.track_id);
    memset(&t->id, 0, sizeof t->id);
    snprintf(r.trackName, sizeof r.trackName, "%s", "LEGACY");
    snprintf(t->name, sizeof t->name, "%s", "LEGACY");
    if (!hist_track_matches(&r, t)) { ok = 0; printf("HISTMATCH fail zero-uuid-same-name\n"); }
    cases++;
    /* 3. zero UUID, different name -> no match */
    snprintf(t->name, sizeof t->name, "%s", "OTHER");
    if (hist_track_matches(&r, t)) { ok = 0; printf("HISTMATCH fail zero-uuid-diff-name\n"); }
    cases++;
    /* 4. different UUID, same name -> no match (no cross-record leak) */
    memcpy(r.track_id.b, ua, 16);
    memcpy(t->id.b, ub, 16);
    snprintf(r.trackName, sizeof r.trackName, "%s", "SAME");
    snprintf(t->name, sizeof t->name, "%s", "SAME");
    if (hist_track_matches(&r, t)) { ok = 0; printf("HISTMATCH fail diff-uuid-same-name\n"); }
    cases++;
    /* 5. different UUID, different name -> no match */
    snprintf(t->name, sizeof t->name, "%s", "OTHER");
    if (hist_track_matches(&r, t)) { ok = 0; printf("HISTMATCH fail diff-uuid-diff-name\n"); }
    cases++;
    /* 6. record UUID vs legacy track with zero UUID -> name fallback */
    snprintf(t->name, sizeof t->name, "%s", "SAME");
    memset(&t->id, 0, sizeof t->id);
    if (!hist_track_matches(&r, t)) { ok = 0; printf("HISTMATCH fail fallback-name\n"); }
    cases++;
    free(t);
    printf("HISTMATCH ok=%d cases=%d same_uuid_rename=1 zero_uuid_name=1 diff_uuid_same_name=0\n",
           ok, cases);
}
#endif

/* ================= HISTORY ================= */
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
    if (*p && n + 2 < cap) {
        char tmp[48];
        memcpy(tmp, out, (size_t)n);
        tmp[n] = '.'; tmp[n + 1] = '.'; tmp[n + 2] = 0;
        while (n > 0 && gfx_text_w(tmp, scale) > max_w) {
            n--;
            while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) n--;
            memcpy(tmp, out, (size_t)n);
            tmp[n] = '.'; tmp[n + 1] = '.'; tmp[n + 2] = 0;
        }
        memcpy(out, tmp, (size_t)n + 3);
    }
}

static void vehicle_badge(int x, int y, int w, int h, int stored, bool show_dir) {
    uint16_t c = vehicle_color(stored);
    gfx_fill(x, y, w, h, vehicle_dark(stored));
    gfx_rect(x, y, w, h, c);
    const int lh = 12;   /* enlarged font: 12 logical px per line */
    if (vehicle_of(stored) == 0) {
        if (show_dir && h >= lh * 3) {
            int top = y + (h - lh * 3) / 2;
            gfx_text_center(x + w / 2, top, "200", c, 0);
            gfx_text_center(x + w / 2, top + lh, "cc", c, 0);
            gfx_text_center(x + w / 2, top + lh * 2,
                            vehicle_reverse(stored) ? "CCW" : "CW",
                            vehicle_reverse(stored) ? PAL.orange : PAL.green, 0);
        } else {
            gfx_text_center(x + (w - 18) / 2, y + (h - lh) / 2, "200", c, 0);
            gfx_text_center(x + (w - 18) / 2 + 21, y + (h - lh) / 2, "cc", c, 0);
        }
    } else {
        int lines = show_dir ? 2 : 1;
        int top = y + (h - lines * lh) / 2;
        gfx_text_center(x + w / 2, top, vehicle_code(stored), c, 0);
        if (show_dir)
            gfx_text_center(x + w / 2, top + lh, vehicle_reverse(stored) ? "CCW" : "CW",
                            vehicle_reverse(stored) ? PAL.orange : PAL.green, 0);
    }
}

static void draw_cloud_badge(int x, int y, int st) {
    const int s = 10;
    if (st == CLOUD_ST_UPLOADED) {
        gfx_fill(x, y, s, s, PAL.green);
        gfx_line(x + 2, y + 5, x + 4, y + 8, PAL.white);
        gfx_line(x + 4, y + 8, x + 8, y + 2, PAL.white);
    } else if (st == CLOUD_ST_PENDING) {
        gfx_fill(x, y, s, s, PAL.yellow);
        gfx_vline(x + 5, y + 3, 5, PAL.white);
        gfx_line(x + 2, y + 5, x + 5, y + 2, PAL.white);
        gfx_line(x + 5, y + 2, x + 8, y + 5, PAL.white);
    } else if (st == CLOUD_ST_FAILED) {
        gfx_fill(x, y, s, s, PAL.red);
        gfx_vline(x + 5, y + 2, 4, PAL.white);
        gfx_fill(x + 4, y + 7, 2, 2, PAL.white);
    } else {
        gfx_rect(x, y, s, s, PAL.dim);
        gfx_hline(x + 3, y + 5, 4, PAL.dim);
    }
}

static const char *history_cloud_label(const rb_uuid_t *sid, uint16_t *color) {
    int st = sid ? cloud_sync_session_state(sid) : CLOUD_ST_UNSYNCED;
    if (st == CLOUD_ST_UPLOADED) { if (color) *color = PAL.green; return "CLOUD: UPLOADED"; }
    if (cloud_sync_bound_known() && !cloud_sync_bound()) {
        if (color) *color = PAL.orange;
        return "CLOUD: UNBOUND";
    }
    if (st == CLOUD_ST_PENDING) { if (color) *color = PAL.yellow; return "CLOUD: PENDING"; }
    if (!cloud_sync_network_available()) { if (color) *color = PAL.orange; return "NO NETWORK"; }
    if (st == CLOUD_ST_FAILED) { if (color) *color = PAL.red; return "CLOUD: FAILED"; }
    if (color) *color = PAL.text;
    return "CLOUD: NOT UPLOADED";
}

static void render_history(void) {
    char b[48];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    const int mapw = CW * 40 / 100;
    const int lx = mapw + 8, lw = CW - lx - 6;
    map_init(&s_map, 0, 0, mapw, CH);
    if (g.hist_sel < 0) g.hist_sel = 0;
    if (g.nlog && g.hist_sel >= g.nlog) g.hist_sel = g.nlog - 1;
    int rec_idx = g.nlog ? g.nlog - 1 - g.hist_sel : -1;
    histrec_t *rec = g.nlog ? &g.log[rec_idx] : NULL;
    static pt_t s_hist_sel_trace[TRACE_MAX];
    static histrec_t *s_hist_sel_trace_ptr;
    static int s_hist_sel_trace_rec = -1;
    static int s_hist_sel_trace_n;
    int sel_nt = 0;
    if (rec) {
        s_map.track = find_track_for_log(rec);
        if (rec != s_hist_sel_trace_ptr || rec_idx != s_hist_sel_trace_rec) {
            s_hist_sel_trace_ptr = rec;
            s_hist_sel_trace_rec = rec_idx;
            s_hist_sel_trace_n = 0;
            if (rec->raw_slot >= 0) {
                s_hist_sel_trace_n = log_store_build_trace(rec->raw_slot, s_hist_sel_trace, TRACE_MAX);
            } else if (rec->trace && rec->nTrace > 0) {
                int n = rec->nTrace > TRACE_MAX ? TRACE_MAX : rec->nTrace;
                memcpy(s_hist_sel_trace, rec->trace, sizeof(pt_t) * (size_t)n);
                s_hist_sel_trace_n = n;
            }
        }
        sel_nt = s_hist_sel_trace_n;
        map_fit_points(&s_map, s_hist_sel_trace, sel_nt, 0.3f);
    }
    map_begin(&s_map);
    if (rec && sel_nt > 0) hist_draw96(&s_map, s_hist_sel_trace, sel_nt, PAL.purple);
    gfx_text(6, 2, "RACE LOG", PAL.cyan, 1);
    snprintf(b, sizeof b, "%d/%d", g.nlog, log_store_capacity());
    gfx_text_right(TOP_R, 2, b, PAL.dim, 0);
    if (!g.nlog) hint_c("(NO RECORDS)", 80);
    int start, end;
    windowed(g.nlog, g.hist_sel, 4, &start, &end);
    const int rh = (HINT_Y - 6 - 20) / 4;
    for (int i = start; i < end; i++) {
        int y = 20 + (i - start) * rh;
        int ph = rh - 4;
        bool on = i == g.hist_sel;
        histrec_t *r = &g.log[g.nlog - 1 - i];
        gfx_pxbox(lx, y, lw, ph, on ? PAL.cyan : vehicle_color(r->vehicle), 1,
                  on ? PAL.seltint : PAL.panel);
        vehicle_badge(lx + 4, y + (ph - 38) / 2, 34, 38, r->vehicle, true);
        char laps[12];
        snprintf(laps, sizeof laps, "%dL", r->lapCount);
        int laps_w = gfx_text_w(laps, 1);
        int badge_x = CW - 8 - laps_w - 6 - 10;
        if (badge_x < lx + 4) badge_x = lx + 4;
        int tx = lx + 44;
        int name_w = badge_x - 4 - tx;
        if (name_w < 20) name_w = 20;
        fit_text_width(b, sizeof b, r->trackName, name_w, 1);
        gfx_text(tx, y + 6, b, PAL.white, 1);
        {
            char sc[9], scb[24], scr[24];
            sync_code_from_uuid(&r->session_id, sc);
            snprintf(scb, sizeof scb, "SYNC %s", sc);
            fit_text_width(scr, sizeof scr, scb, name_w, 0);
            gfx_text(tx, y + 21, scr, PAL.dim, 0);
        }
        draw_cloud_badge(badge_x, y + (ph - 10) / 2, cloud_sync_session_state(&r->session_id));
        gfx_text_right(CW - 8, y + (ph - 11) / 2, laps, PAL.cyan, 1);
    }
    hint_c("ROTATE SELECT - PUSH OPEN - BACK", HINT_Y);
}

/* ================= HISTORY DETAIL ================= */
#define HIST_SPEED_PTS 128
static pt_t s_hist_best[HIST_PREVIEW_PTS];
static int s_hist_best_n;
static int s_hist_best_lap;
static pt_t s_hist_sel[HIST_PREVIEW_PTS];
static int s_hist_sel_n;
static int s_hist_sel_lap;
static int s_hist_raw_slot;
static int s_hist_prev_rec = -1;
static bool s_hist_prev_raw;
static bool s_hist_loading;
static bool s_hist_analysis;
static log_speed_pt_t s_hist_best_sp[HIST_SPEED_PTS];
static int s_hist_best_sp_n;
static int s_hist_best_sp_lap;
static log_speed_pt_t s_hist_sel_sp[HIST_SPEED_PTS];
static int s_hist_sel_sp_n;
static int s_hist_sel_sp_lap;
static pt_t s_hist_fit_pts[HIST_PREVIEW_PTS * 2];
static pt_t s_hist_fb_trace[HIST_PREVIEW_PTS];
static int s_hist_fb_n;
static bool s_hist_fb_valid;

/* Saved start_f derived from a track's persisted start line. */
static float track_line_start_f(const track_t *t) {
    if (!t || !t->geo || t->nscale <= 0) return 0.0f;
    geo_ref_t r = { t->glat0, t->glon0 };
    float mx, my;
    geo_meters(&r, t->line_lat, t->line_lon, &mx, &my);
    pt_t q = { mx * t->nscale + t->nox, my * t->nscale + t->noy };
    float s = 0, dd = 0;
    if (track_project(t, q, &s, &dd)) return s / (float)t->N;
    return 0.0f;
}

/* Re-derive the Track Start editor fields from a track (used on entering the
 * page and when a cloud track revision is applied while the page is idle). */
static void track_start_init_fields(const track_t *t) {
    g.start_f = 0;
    s_edit_width = START_LINE_WIDTH_M;
    s_edit_offset = 0;
    s_edit_reverse = false;
    if (t) {
        s_edit_width = t->start_width > 0 ? t->start_width : START_LINE_WIDTH_M;
        s_edit_offset = t->start_offset;
        s_edit_reverse = t->reverse != 0;
        g.start_f = track_line_start_f(t);
    }
}

/* True when the editor fields still match the saved track (no unsaved
 * START/WIDTH/OFFSET/DIR edits waiting for SAVE). */
static bool track_start_fields_saved(const track_t *t) {
    if (!t) return false;
    float w = t->start_width > 0 ? t->start_width : START_LINE_WIDTH_M;
    if (fabsf(g.start_f - track_line_start_f(t)) > 0.001f) return false;
    if (fabsf(s_edit_width - w) > 0.01f) return false;
    if (fabsf(s_edit_offset - t->start_offset) > 0.01f) return false;
    if ((s_edit_reverse != 0) != (t->reverse != 0)) return false;
    return true;
}

void screens_track_img_changed(void) {
    s_map_ready = false;
    s_hist_prev_rec = -1;
}

void screens_tracks_changed(void) {
    screens_track_img_changed();
    if (g.cur == SC_TRACK_START && !s_start_edit) {
        if (s_edit_field < 0 || s_edit_field >= TRACK_START_ITEMS) s_edit_field = 0;
        track_start_init_fields(g.engine.track);
    }
}

bool screens_track_edit_locked(void) {
    return g.cur == SC_TRACK_START && s_start_edit;
}

#ifdef ROW_DEBUG
void screens_dbg_track_start_fields(char *out, int cap) {
    if (!out || cap <= 0) return;
    snprintf(out, cap,
             "edit=%d field=%d start_f=%.4f width=%.1f offset=%+.1f rev=%d locked=%d map=%d",
             s_start_edit ? 1 : 0, s_edit_field, (double)g.start_f,
             (double)s_edit_width, (double)s_edit_offset,
             s_edit_reverse ? 1 : 0, screens_track_edit_locked() ? 1 : 0,
             s_map_ready ? 1 : 0);
}
#endif

static int hist_best_array_index(histrec_t *r) {
    if (!r || r->lapCount <= 0 || !r->lapTime) return -1;
    if (r->hasBest) {
        for (int i = 0; i < r->lapCount; i++) {
            int lap = (r->lapIndex && r->lapIndex[i] > 0) ? r->lapIndex[i] : i + 1;
            if (lap == r->bestIndex) return i;
        }
        if (r->bestIndex >= 1 && r->bestIndex <= r->lapCount) return r->bestIndex - 1;
    }
    int bi = -1;
    float bt = 0;
    for (int i = 0; i < r->lapCount; i++) {
        if (r->lapTime[i] > 0 && (bi < 0 || r->lapTime[i] < bt)) {
            bi = i;
            bt = r->lapTime[i];
        }
    }
    return bi;
}

static int hist_lap_no(const histrec_t *r, int idx) {
    if (!r || idx < 0 || idx >= r->lapCount) return 0;
    return (r->lapIndex && r->lapIndex[idx] > 0) ? r->lapIndex[idx] : idx + 1;
}

static float hist_lap_time(const histrec_t *r, int idx) {
    if (!r || !r->lapTime || idx < 0 || idx >= r->lapCount) return 0.0f;
    return r->lapTime[idx];
}

static int hist_selected_lap(const histrec_t *r) {
    return hist_lap_no(r, g.sel);
}

static void history_build_preview(int rec_idx, histrec_t *r) {
    if (rec_idx == s_hist_prev_rec) return;
    s_hist_prev_rec = rec_idx;
    s_hist_best_n = 0; s_hist_best_lap = 0;
    s_hist_sel_n = 0; s_hist_sel_lap = -1;
    s_hist_best_sp_n = 0; s_hist_best_sp_lap = -1;
    s_hist_sel_sp_n = 0; s_hist_sel_sp_lap = -1;
    s_hist_raw_slot = -1;
    s_hist_prev_raw = false;
    s_hist_fb_n = 0;
    s_hist_fb_valid = false;
    if (!r) return;
    int slot = (r->raw_slot >= 0) ? r->raw_slot : log_store_raw_slot_for_index(rec_idx);
    s_hist_raw_slot = slot;
    if (slot >= 0) {
        int bi = hist_best_array_index(r);
        if (bi >= 0) {
            int lapno = hist_lap_no(r, bi);
            if (lapno > 0) {
                int n = log_store_build_lap(slot, lapno, s_hist_best, HIST_PREVIEW_PTS,
                                            NULL, 0, NULL);
                if (n >= 2) {
                    s_hist_best_n = n;
                    s_hist_best_lap = lapno;
                    s_hist_prev_raw = true;
                }
            }
        }
    }
    if (!s_hist_prev_raw) {
        if (slot >= 0) {
            int nt = log_store_build_trace(slot, s_hist_fb_trace, HIST_PREVIEW_PTS);
            if (nt > 0) { s_hist_fb_n = nt; s_hist_fb_valid = true; }
        } else if (r->trace && r->nTrace > 0) {
            int nt = r->nTrace > HIST_PREVIEW_PTS ? HIST_PREVIEW_PTS : r->nTrace;
            memcpy(s_hist_fb_trace, r->trace, sizeof(pt_t) * (size_t)nt);
            s_hist_fb_n = nt;
            s_hist_fb_valid = true;
        }
    }
}

static void history_sync_selection(histrec_t *r, bool need_speed) {
    if (!r || !s_hist_prev_raw || s_hist_raw_slot < 0) return;
    int sel_lap = hist_selected_lap(r);
    if (sel_lap <= 0) return;
    if (sel_lap != s_hist_sel_lap) {
        s_hist_sel_lap = sel_lap;
        s_hist_sel_n = 0;
        if (sel_lap == s_hist_best_lap && s_hist_best_n > 0) {
            memcpy(s_hist_sel, s_hist_best, sizeof(pt_t) * (size_t)s_hist_best_n);
            s_hist_sel_n = s_hist_best_n;
        } else {
            s_hist_sel_n = log_store_build_lap(s_hist_raw_slot, sel_lap,
                                               s_hist_sel, HIST_PREVIEW_PTS,
                                               NULL, 0, NULL);
        }
    }
    if (!need_speed) return;
    if (s_hist_best_lap > 0 && s_hist_best_sp_lap != s_hist_best_lap) {
        int spn = 0;
        log_store_build_lap(s_hist_raw_slot, s_hist_best_lap,
                            NULL, 0, s_hist_best_sp, HIST_SPEED_PTS, &spn);
        s_hist_best_sp_n = spn;
        s_hist_best_sp_lap = s_hist_best_lap;
    }
    if (s_hist_sel_sp_lap != sel_lap) {
        s_hist_sel_sp_lap = sel_lap;
        s_hist_sel_sp_n = 0;
        if (sel_lap == s_hist_best_lap && s_hist_best_sp_n > 0) {
            memcpy(s_hist_sel_sp, s_hist_best_sp,
                   sizeof(log_speed_pt_t) * (size_t)s_hist_best_sp_n);
            s_hist_sel_sp_n = s_hist_best_sp_n;
        } else {
            int spn = 0;
            log_store_build_lap(s_hist_raw_slot, sel_lap,
                                NULL, 0, s_hist_sel_sp, HIST_SPEED_PTS, &spn);
            s_hist_sel_sp_n = spn;
        }
    }
}

static bool hist_analysis_ready(histrec_t *r) {
    if (!r || !s_hist_prev_raw) return false;
    history_sync_selection(r, true);
    int sel_lap = hist_selected_lap(r);
    if (s_hist_best_sp_n < 2) return false;
    if (sel_lap != s_hist_best_lap && s_hist_sel_sp_n < 2) return false;
    return true;
}

static void render_history_loading(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(6, 2, "RACE LOG", PAL.cyan, 1);
    gfx_text_center(CW / 2, 88, "LOADING RAW TRACE", PAL.white, 1);
    int dots = ((int)(g.now / 350)) & 3;
    char d[5] = {'.', '.', '.', 0, 0};
    d[dots] = 0;
    gfx_text_center(CW / 2, 108, d, PAL.cyan, 2);
    gfx_text_center(CW / 2, 140, "READING RECORDED LAPS", PAL.dim, 1);
    gfx_text_center(CW / 2, CH / 2 + 20, "PLEASE WAIT", PAL.orange, 1);
    gfx_text_center(CW / 2, HINT_Y, "BACK CANCEL", PAL.dim, 0);
}

static void render_history_detail(void) {
    char b[64], tb[24];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    histrec_t *r = (g.hist_rec >= 0 && g.hist_rec < g.nlog) ? &g.log[g.hist_rec] : NULL;
    if (r) history_sync_selection(r, false);
    const int mapw = CW * 49 / 100;
    const int rx = mapw + 10, rw = CW - rx - 8;
    map_init(&s_map, 0, 0, mapw, CH);
    if (r) {
        s_map.track = find_track_for_log(r);
        if (s_hist_prev_raw && s_hist_best_n >= 2) {
            if (s_hist_sel_n >= 2 && s_hist_sel_lap != s_hist_best_lap) {
                int n = 0;
                for (int i = 0; i < s_hist_best_n && n < HIST_PREVIEW_PTS * 2; i++)
                    s_hist_fit_pts[n++] = s_hist_best[i];
                for (int i = 0; i < s_hist_sel_n && n < HIST_PREVIEW_PTS * 2; i++)
                    s_hist_fit_pts[n++] = s_hist_sel[i];
                map_fit_points(&s_map, s_hist_fit_pts, n, 0.3f);
            } else {
                map_fit_points(&s_map, s_hist_best, s_hist_best_n, 0.3f);
            }
        } else if (s_hist_fb_valid) {
            map_fit_points(&s_map, s_hist_fb_trace, s_hist_fb_n, 0.3f);
        }
    }
    map_begin(&s_map);
    if (r) {
        if (s_hist_prev_raw && s_hist_best_n >= 2) {
            map_polyline(&s_map, s_hist_best, s_hist_best_n, PAL.purple, 2);
            if (s_hist_sel_n >= 2 && s_hist_sel_lap != s_hist_best_lap)
                map_polyline(&s_map, s_hist_sel, s_hist_sel_n, PAL.orange, 2);
            for (int i = 0; i < r->nsec; i++) {
                int idx = (int)(r->sections[i] * (s_hist_best_n - 1));
                if (idx >= 0 && idx < s_hist_best_n)
                    map_marker_at(&s_map, s_hist_best[idx], PAL.yellow, 4, true);
            }
        } else if (s_hist_fb_valid) {
            hist_draw96(&s_map, s_hist_fb_trace, s_hist_fb_n, PAL.cyan);
            for (int i = 0; i < r->nsec; i++) {
                int idx = (int)(r->sections[i] * (s_hist_fb_n - 1));
                if (idx >= 0 && idx < s_hist_fb_n)
                    map_marker_at(&s_map, s_hist_fb_trace[idx], PAL.yellow, 4, true);
            }
        }
    }
    if (!r) { title_c("RACE", 6); hint_c("NO RECORD", 60); return; }
    if (!s_hist_prev_raw) {
        gfx_text(6, CH - 72, "NO RAW LAP TRACE", PAL.orange, 0);
        gfx_text(6, CH - 60, "ONLY BEST TRACE", PAL.dim, 0);
    } else {
        char raw[64], dur[24];
        u_fmt_time(dur, sizeof dur, r->duration);
        snprintf(raw, sizeof raw, "%dL %s %s", r->lapCount, dur, vehicle_code(r->vehicle));
        if (gfx_text_w(raw, 0) > mapw - 8) {
            size_t dl = strlen(dur);
            if (dl > 7) dur[dl - 2] = 0;   /* keep 0.01s resolution if tight */
            snprintf(raw, sizeof raw, "%dL %s %s", r->lapCount, dur, vehicle_code(r->vehicle));
        }
        fit_text_width(b, sizeof b, raw, mapw - 8, 0);
        gfx_text(6, CH - 72, b, PAL.cyan, 0);
    }
    snprintf(b, sizeof b, "RACE %s", r->trackName);
    title_c(b, 6);

    int best_idx = hist_best_array_index(r);
    float best_t = best_idx >= 0 ? hist_lap_time(r, best_idx) : r->bestTime;
    int best_lap = best_idx >= 0 ? hist_lap_no(r, best_idx) : r->bestIndex;
    float sel_t = hist_lap_time(r, g.sel);
    int sel_lap = hist_lap_no(r, g.sel);
    if (s_hist_prev_raw) {
        u_fmt_time(tb, sizeof tb, best_t);
        snprintf(b, sizeof b, "BEST L%d %s", best_lap, tb);
        if (gfx_text_w(b, 0) > rw) snprintf(b, sizeof b, "L%d %s", best_lap, tb);
        gfx_text(rx, 24, b, PAL.purple, 0);
        u_fmt_time(tb, sizeof tb, sel_t);
        snprintf(b, sizeof b, "SEL L%d %s", sel_lap, tb);
        if (gfx_text_w(b, 0) > rw) snprintf(b, sizeof b, "L%d %s", sel_lap, tb);
        gfx_text(rx, 37, b, PAL.orange, 0);
        char raw[64];
        snprintf(raw, sizeof raw, "DELTA %+.3f", (double)(sel_t - best_t));
        if (gfx_text_w(raw, 0) > rw) fit_text_width(b, sizeof b, raw, rw, 0);
        else snprintf(b, sizeof b, "%s", raw);
        gfx_text(rx, 50, b, PAL.white, 0);
    } else {
        char raw[64];
        u_fmt_time(tb, sizeof tb, r->duration);
        snprintf(raw, sizeof raw, "%dL - %s %s", r->lapCount, tb, vehicle_code(r->vehicle));
        fit_text_width(b, sizeof b, raw, rw, 0);
        gfx_text(rx, 24, b, PAL.cyan, 1);
    }

    const int list_top = 64;
    const int list_bottom = CH - 76;
    const int rh = (list_bottom - list_top) / 5;
    int start, end;
    windowed(r->lapCount, g.sel, 5, &start, &end);
    for (int i = start; i < end; i++) {
        int y = list_top + (i - start) * rh;
        int ph = rh - 2;
        int ty = y + (ph - 11) / 2;
        bool best = (best_idx >= 0) ? (i == best_idx) : (r->lapIndex && r->lapIndex[i] == r->bestIndex);
        bool cur = i == g.sel;
        if (best) gfx_fill(rx, y, rw, ph, PAL.purple);
        else gfx_fill(rx, y, rw, ph, PAL.surface);
        if (cur) gfx_rect(rx, y, rw, ph, PAL.white);
        uint16_t lc = best ? PAL.purple : (cur ? PAL.orange : PAL.checkboxoff);
        if (s_hist_prev_raw && (best || cur))
            gfx_fill(rx + 5, ty + 1, 8, 8, lc);
        else
            gfx_fill(rx + 5, ty + 1, 8, 8, PAL.checkboxoff);
        snprintf(b, sizeof b, "L%d", hist_lap_no(r, i));
        gfx_text(rx + 19, ty, b, best ? PAL.white : PAL.dim, 1);
        float lt = hist_lap_time(r, i);
        if (lt > 0) u_fmt_time(b, sizeof b, lt);
        else snprintf(b, sizeof b, "--");
        gfx_text_right(CW - 12, ty, b, best ? PAL.white : PAL.text2, 1);
    }
    gfx_text(rx, CH - 74, "SECTION BEST", PAL.gold, 1);
    for (int i = 0; i < r->nsec && i < 3; i++) {
        int y = CH - 58 + i * 16;
        snprintf(b, sizeof b, "S%d", i + 1);
        gfx_text(rx, y, b, PAL.white, 1);
        if (r->secValid[i]) {
            u_fmt_time(b, sizeof b, r->secBest[i]);
            gfx_text(rx + 26, y, b, PAL.green, 1);
            snprintf(b, sizeof b, "L%d", r->secBestLap[i]);
            gfx_text_right(CW - 12, y, b, PAL.gold, 1);
        } else {
            gfx_text(rx + 26, y, "--", PAL.dim, 1);
        }
    }
    {
        char sc[9], scb[24];
        sync_code_from_uuid(&r->session_id, sc);
        snprintf(scb, sizeof scb, "SYNC %s", sc);
        gfx_text(6, CH - 58, scb, PAL.cyan, 1);
    }
    {
        uint16_t cc = PAL.dim;
        const char *lab = history_cloud_label(&r->session_id, &cc);
        gfx_text(6, CH - 44, lab, cc, 0);
    }
    gfx_text_center(CW / 2, HINT_Y, "ROTATE 2xPUSH ANALYZE HOLD UP BACK", PAL.dim, 0);
}

static void hist_draw_speed_curve(const log_speed_pt_t *sp, int n,
                                  int px, int py, int pw, int ph,
                                  float xmax, float ymax, uint16_t col) {
    if (!sp || n < 2) return;
    int prev_x = 0, prev_y = 0;
    bool prev = false;
    for (int i = 0; i < n; i++) {
        float tx = sp[i].t / xmax;
        float ty = sp[i].kmh / ymax;
        if (tx < 0) tx = 0;
        if (tx > 1) tx = 1;
        if (ty < 0) ty = 0;
        if (ty > 1) ty = 1;
        int x = px + (int)lroundf(tx * (float)pw);
        int y = py + ph - (int)lroundf(ty * (float)ph);
        if (prev) {
            gfx_line(prev_x, prev_y, x, y, col);
            gfx_line(prev_x, prev_y + 1, x, y + 1, col);
        }
        prev_x = x; prev_y = y; prev = true;
    }
}

static void render_history_analysis(void) {
    char b[64], b2[64], tb[24];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text(6, 2, "LAP ANALYSIS", PAL.cyan, 1);
    histrec_t *r = (g.hist_rec >= 0 && g.hist_rec < g.nlog) ? &g.log[g.hist_rec] : NULL;
    if (!r) {
        gfx_text_center(CW / 2, 100, "NO SPEED DATA", PAL.orange, 1);
        gfx_text_center(CW / 2, HINT_Y, "BACK EXIT", PAL.dim, 0);
        return;
    }
    history_sync_selection(r, true);
    int best_idx = hist_best_array_index(r);
    float best_t = best_idx >= 0 ? hist_lap_time(r, best_idx) : r->bestTime;
    int best_lap = s_hist_best_lap > 0 ? s_hist_best_lap :
                   (best_idx >= 0 ? hist_lap_no(r, best_idx) : r->bestIndex);
    float sel_t = hist_lap_time(r, g.sel);
    int sel_lap = hist_selected_lap(r);
    bool same = (sel_lap == best_lap) || (best_idx >= 0 && g.sel == best_idx);

    const log_speed_pt_t *bsp = s_hist_best_sp;
    int bn = s_hist_best_sp_n;
    const log_speed_pt_t *ssp = s_hist_sel_sp;
    int sn = s_hist_sel_sp_n;
    float bmax = 0, smax = 0, maxt = 0;
    for (int i = 0; i < bn; i++) {
        if (bsp[i].kmh > bmax) bmax = bsp[i].kmh;
        if (bsp[i].t > maxt) maxt = bsp[i].t;
    }
    for (int i = 0; i < sn; i++) {
        if (ssp[i].kmh > smax) smax = ssp[i].kmh;
        if (ssp[i].t > maxt) maxt = ssp[i].t;
    }
    if (same) smax = bmax;
    if (bn < 2 && sn < 2) {
        gfx_text_center(CW / 2, 100, "NO SPEED DATA", PAL.orange, 1);
        gfx_text_center(CW / 2, HINT_Y, "BACK EXIT", PAL.dim, 0);
        return;
    }
    /* legend / summary */
    u_fmt_time(tb, sizeof tb, best_t);
    snprintf(b, sizeof b, "BEST L%d %s  MAX %.0f", best_lap, tb, (double)bmax);
    fit_text_width(b2, sizeof b2, b, CW - 12, 0);
    gfx_text(6, 15, b2, PAL.purple, 0);
    u_fmt_time(tb, sizeof tb, sel_t);
    if (!same)
        snprintf(b, sizeof b, "L%d %s %+.3f  MAX %.0f", sel_lap, tb,
                 (double)(sel_t - best_t), (double)smax);
    else
        snprintf(b, sizeof b, "BEST LAP  MAX %.0f", (double)bmax);
    fit_text_width(b2, sizeof b2, b, CW - 12, 0);
    gfx_text(6, 27, b2, PAL.orange, 0);

    const int px = 38, py = 58;
    const int pw = CW - px - 8;
    const int ph = CH - py - 48;   /* bottom at CH-48 = 192 */
    if (maxt < 1.0f) maxt = 1.0f;
    static const float xsteps[] = {1.0f, 2.0f, 5.0f, 10.0f, 15.0f, 20.0f, 30.0f, 60.0f, 120.0f, 300.0f, 600.0f};
    float target = maxt / 5.0f;
    float xstep = xsteps[sizeof(xsteps) / sizeof(xsteps[0]) - 1];
    for (size_t i = 0; i < sizeof(xsteps) / sizeof(xsteps[0]); i++) {
        if (xsteps[i] >= target) { xstep = xsteps[i]; break; }
    }
    float xmax = ceilf(maxt / xstep) * xstep;
    if (xmax <= 0) xmax = xstep;
    float ymax = ceilf((bmax > smax ? bmax : smax) / 20.0f) * 20.0f;
    if (ymax < 20.0f) ymax = 20.0f;
    int ydiv = (ymax <= 80.0f) ? (int)lroundf(ymax / 20.0f) : 4;
    if (ydiv < 1) ydiv = 1;
    if (ydiv > 5) ydiv = 5;

    gfx_text(4, 40, "KM/H", PAL.dim, 0);
    gfx_text_right(CW - 8, 40, "TIME (s)", PAL.dim, 0);
    gfx_fill(px, py, pw, ph, PAL.surface);
    gfx_rect(px, py, pw, ph, PAL.line);
    for (int i = 1; i < ydiv; i++) {
        int gy = py + ph * i / ydiv;
        gfx_hline(px + 1, gy, pw - 2, PAL.line2);
    }
    int nticks = (int)lroundf(xmax / xstep);
    if (nticks < 1) nticks = 1;
    for (int i = 0; i <= nticks; i++) {
        float xv = (float)i * xstep;
        int gx = px + (int)lroundf(xv / xmax * (float)pw);
        if (i > 0 && i < nticks) gfx_vline(gx, py + 1, ph - 2, PAL.line2);
        snprintf(b, sizeof b, "%ds", (int)lroundf(xv));
        if (i == 0) gfx_text(px, py + ph + 2, b, PAL.dim, 0);
        else if (i == nticks) gfx_text_right(px + pw, py + ph + 2, b, PAL.dim, 0);
        else gfx_text_center(gx, py + ph + 2, b, PAL.dim, 0);
    }
    for (int i = 0; i <= ydiv; i++) {
        int gy = py + ph - (int)lroundf((float)ph * (float)i / (float)ydiv);
        snprintf(b, sizeof b, "%.0f", (double)(ymax * (float)i / (float)ydiv));
        gfx_text_right(px - 4, gy - 6, b, PAL.dim, 0);
    }
    if (bn >= 2) hist_draw_speed_curve(bsp, bn, px, py, pw, ph, xmax, ymax, PAL.purple);
    if (sn >= 2 && !same)
        hist_draw_speed_curve(ssp, sn, px, py, pw, ph, xmax, ymax, PAL.orange);
    gfx_text_center(CW / 2, HINT_Y, "ROTATE SELECT - BACK EXIT", PAL.dim, 0);
}

#ifdef ROW_DEBUG
void screens_dbg_history(int log_idx, int lap_no, int analysis) {
    if (log_idx < 0 || log_idx >= g.nlog) return;
    g.hist_rec = log_idx;
    app_go(SC_HISTORY_DETAIL, 1);
    if (lap_no > 0) {
        histrec_t *r = &g.log[g.hist_rec];
        for (int i = 0; i < r->lapCount; i++) {
            if (hist_lap_no(r, i) == lap_no) { g.sel = i; break; }
        }
    }
    histrec_t *r = &g.log[g.hist_rec];
    history_build_preview(log_idx, r);
    history_sync_selection(r, analysis ? true : false);
    s_hist_loading = false;
    s_hist_analysis = false;
    if (analysis && hist_analysis_ready(r)) s_hist_analysis = true;
}
#endif

/* ================= GNSS TEST ================= */
/* ================= SAT VIEW (real NEO-M9N sats, debug sub-page 2) ================= */
static void render_sat_page(void) {
    gps_state_t *gp = gps_get();
    char b[48];
    gfx_fill(0, 0, CW, CH, PAL.stage);

    /* satellites seen with a signal, strongest SNR first */
    int order[GPS_NSAT], no = 0;
    for (int i = 0; i < gp->nsat; i++)
        if (gp->sats[i].seen && gp->sats[i].snr > 0) order[no++] = i;
    for (int i = 0; i < no; i++)
        for (int j = i + 1; j < no; j++)
            if (gp->sats[order[j]].snr > gp->sats[order[i]].snr) {
                int t = order[i]; order[i] = order[j]; order[j] = t;
            }

    snprintf(b, sizeof b, "VIS %d USE %d", no, gp->sats_used);
    gfx_text(6, 2, b, PAL.cyan, 1);
    snprintf(b, sizeof b, "%s  HDOP %.1f  %s", gp->fix_type == 2 ? "3D" : (gp->fix_type == 1 ? "2D" : "NO"),
             gp->hdop, gp->source == 1 ? "I2C" : "UART");
    gfx_text(6, 18, b, gp->fix_type >= 1 ? PAL.green : PAL.orange, 1);

    /* column header */
    const int c_snr = 56, c_bar = 96, c_el = CW * 62 / 100, c_az = CW * 76 / 100,
              c_u = CW * 90 / 100;
    const int bar_w = c_el - c_bar - 16;
    gfx_text(6, 38, "SYS", PAL.dim, 0);
    gfx_text(c_snr, 38, "SNR", PAL.dim, 0);
    gfx_text(c_el, 38, "EL", PAL.dim, 0);
    gfx_text(c_az, 38, "AZ", PAL.dim, 0);
    gfx_text(c_u, 38, "U", PAL.dim, 0);

    const int srh = (HINT_Y - 4 - 50) / 8;
    for (int r = 0; r < 8 && r < no; r++) {
        gps_sat_t *s = &gp->sats[order[r]];
        int y = 50 + r * srh;
        const char *sn = s->sys == 'P' ? "G" : s->sys == 'B' ? "B" : s->sys == 'A' ? "E" :
                         s->sys == 'L' ? "R" : s->sys == 'Q' ? "J" : "?";
        uint16_t col = s->snr >= 40 ? PAL.green : (s->snr >= 30 ? PAL.yellow : PAL.red);
        snprintf(b, sizeof b, "%s%02d", sn, s->prn);
        gfx_text(6, y, b, s->used ? PAL.cyan : PAL.text, 1);
        snprintf(b, sizeof b, "%d", s->snr);
        gfx_text(c_snr, y, b, col, 1);
        gfx_fill(c_bar, y + 3, bar_w, 6, PAL.surface2);
        int w = (int)(bar_w * (s->snr / 50.0f));
        if (w > bar_w) w = bar_w;
        gfx_fill(c_bar, y + 3, w, 6, col);
        snprintf(b, sizeof b, "%d", s->el);
        gfx_text(c_el, y, b, PAL.text2, 1);
        snprintf(b, sizeof b, "%d", s->az);
        gfx_text(c_az, y, b, PAL.text2, 1);
        if (s->used) gfx_text(c_u, y, "*", PAL.green, 1);
    }
    if (no == 0) gfx_text(6, 50, "no satellites", PAL.dim, 1);
    gfx_text_center(CW / 2, HINT_Y, "ROTATE PAGE - BACK", PAL.dim, 0);
}

/* ================= GPS DEBUG (real NEO-M9N over UART1) ================= */
static void render_gps_debug(void) {
    if (g.dbg_page == 1) { render_sat_page(); return; }   /* UP/DOWN switches sub-page */
    gps_state_t *gp = gps_get();
    char l[64], t1[20], t2[20], latlon[40];
    gfx_fill(0, 0, CW, CH, PAL.stage);

    /* per-system used / visible counts + max SNR */
    int uG = 0, uB = 0, uA = 0, uL = 0, vG = 0, vB = 0, vA = 0, vL = 0, mx = 0;
    for (int i = 0; i < gp->nsat; i++) {
        gps_sat_t *s = &gp->sats[i];
        if (!s->seen) continue;
        if (s->snr > 0) {
            switch (s->sys) {
            case 'P': vG++; break; case 'B': vB++; break;
            case 'A': vA++; break; case 'L': vL++; break;
            }
        }
        if (s->used) {
            switch (s->sys) {
            case 'P': uG++; break; case 'B': uB++; break;
            case 'A': uA++; break; case 'L': uL++; break;
            }
        }
        if (s->snr > mx) mx = s->snr;
    }

    const char *fxs = gp->fix_type == 2 ? "3D" : (gp->fix_type == 1 ? "2D" : (gp->fix_type == 0 ? "NO" : "--"));
    const char *fxl = gp->fix_type == 2 ? "3D FIX" : (gp->fix_type == 1 ? "2D FIX" : (gp->fix_type == 0 ? "NO FIX" : "--"));

    /* header + top-right sky radar (the battery chrome sits just above it) */
    gfx_text(6, 2, "GPS DEBUG", PAL.cyan, 1);
    int SW = 72, SH = 72;
    int sx = CW - SW - 10, sy = 14;
    float cx = sx + SW / 2.0f, cy = sy + SH / 2.0f, R = SW / 2.0f - 5;
    gfx_circle((int)cx, (int)cy, (int)R, PAL.centerline);
    gfx_circle((int)cx, (int)cy, (int)(R / 2), PAL.centerline);
    gfx_hline((int)(cx - R), (int)cy, (int)(2 * R), PAL.centerline);
    gfx_vline((int)cx, (int)(cy - R), (int)(2 * R), PAL.centerline);
    for (int i = 0; i < gp->nsat; i++) {
        gps_sat_t *s = &gp->sats[i];
        if (!s->seen || s->snr <= 0) continue;
        int el = s->el < 0 ? 0 : (s->el > 90 ? 90 : s->el);
        float rr = ((90 - el) / 90.0f) * R;
        float a = (s->az - 90) * (float)M_PI / 180.0f;
        int x = (int)(cx + cosf(a) * rr), y = (int)(cy + sinf(a) * rr);
        uint16_t c = s->snr >= 40 ? PAL.green : (s->snr >= 30 ? PAL.yellow : PAL.red);
        gfx_fill(x - 1, y - 1, s->used ? 3 : 2, s->used ? 3 : 2, c);
    }

    /* big fix line */
    const int ly = 18;
    gfx_text(6, ly, fxl, gp->fix_type >= 1 ? PAL.green : PAL.orange, 2);
    u_fmt_f(t1, sizeof t1, gp->hdop, 1);
    snprintf(l, sizeof l, "SAT %d/%d   HDOP %s   %s", gp->sats_used, gp->sats_visible, t1,
             gp->source == 1 ? "I2C" : "UART");
    gfx_text(6, ly + 20, l, PAL.text, 1);

    /* position (shown once, emphasized) */
    u_fmt_f(t1, sizeof t1, (float)fabs(gp->lat), 5);
    u_fmt_f(t2, sizeof t2, (float)fabs(gp->lon), 5);
    snprintf(latlon, sizeof latlon, "%s%c %s%c", t1, gp->lat >= 0 ? 'N' : 'S', t2, gp->lon >= 0 ? 'E' : 'W');
    gfx_text(6, ly + 38, latlon, PAL.cyan, 2);
    if (gps_pps_ok()) {
        char pb[20]; snprintf(pb, sizeof pb, "PPS %dms", gps_pps_period_ms());
        gfx_text_right(CW - 92, ly + 58, pb, PAL.green, 0);
    } else {
        gfx_text_right(CW - 92, ly + 58, "PPS --", PAL.dim, 0);
    }

    /* sentence summaries (no duplicated data) */
    u_fmt_f(t1, sizeof t1, gp->hdop, 1);
    snprintf(l, sizeof l, "GGA q%d  %d/%d  HDOP %s", gp->fix_quality, gp->sats_used, gp->sats_visible, t1);
    gfx_text(6, ly + 78, l, PAL.white, 1);
    snprintf(l, sizeof l, "GSA %s  USED G%d B%d A%d L%d", fxs, uG, uB, uA, uL);
    gfx_text(6, ly + 94, l, PAL.dim, 1);
    snprintf(l, sizeof l, "GSV VIS G%d B%d A%d L%d  MAXSNR %d", vG, vB, vA, vL, mx);
    gfx_text(6, ly + 110, l, PAL.dim, 1);
    u_fmt_f(t1, sizeof t1, gp->speed_kmh, 1);
    snprintf(l, sizeof l, "RMC %s  %s KM/H  UTC %02d:%02d:%02d", gp->has_pos ? "A" : "V", t1,
             gp->utc_h, gp->utc_m, gp->utc_s);
    gfx_text(6, ly + 126, l, PAL.white, 1);

    /* bottom box: live raw NMEA (latest sentence, wrapped over 2 lines) */
    const int by = 160;
    const int bh = HINT_Y - 4 - by;
    gfx_pxbox(4, by, CW - 8, bh, PAL.line, 1, PAL.surface);
    gfx_text_center(CW / 2, HINT_Y, "ROTATE PAGE - BACK", PAL.dim, 0);
    const char *raw = gp->raw_n ? gp->raw[0] : "";
    int len = (int)strlen(raw);
    const int wrap = (CW - 24) / 9;
    if (len == 0) {
        gfx_text(8, by + 4, "waiting...", PAL.dim, 1);
    } else {
        for (int r = 0; r < 2; r++) {
            int off = r * wrap;
            if (off >= len) break;
            int n = len - off; if (n > wrap) n = wrap;
            char chunk[80];
            if (n > (int)sizeof(chunk) - 1) n = (int)sizeof(chunk) - 1;
            memcpy(chunk, raw + off, n); chunk[n] = 0;
            gfx_text(8, by + 4 + r * 16, chunk, PAL.curtrace, 1);
        }
    }
    if (gp->txt_toostrong) gfx_text(8, by + bh - 12, "!! RF INPUT TOO STRONG", PAL.red, 1);
}

/* ================= PHONE (NavBridge BLE full-frame map) ================= */
static void render_phone(void) {
    char b[64];
    if (!g.entered) {
        gfx_fill(0, 0, CW, CH, PAL.stage);
        gfx_text_center(CW / 2, 54, "PHONE MAP", PAL.cyan, 2);
        gfx_text_center(CW / 2, 92, "NAVBRIDGE BLE", PAL.white, 1);
        gfx_text_center(CW / 2, 118, btmap_state(), btmap_connected() ? PAL.green : PAL.yellow, 1);
        snprintf(b, sizeof b, "FRAMES %d", btmap_frames());
        gfx_text_center(CW / 2, 138, b, PAL.dim, 0);
        gfx_text_center(CW / 2, 170, "PUSH TO VIEW", PAL.white, 1);
        gfx_text_center(CW / 2, 198, "OPEN NAVBRIDGE ON PHONE", PAL.dim, 0);
        gfx_text_center(CW / 2, 214, "PUSH OPEN - BACK", PAL.dim, 0);
        return;
    }

    int w = 0, h = 0;
    const uint16_t *img = btmap_frame_lock(&w, &h);
    if (img && w > 0 && h > 0) {
        /* NavBridge streams 320x240: fill the whole physical panel (480x320
         * on ST7796) with nearest-neighbour scaling. gfx_fill cancels the
         * deferred full-screen clear first. */
        gfx_fill(0, 0, CW, CH, PAL.stage);
        uint16_t *fb = gfx_fb();
        for (int y = 0; y < LCD_H; y++) {
            const uint16_t *src = img + (size_t)((y * h) / LCD_H) * w;
            uint16_t *dst = fb + (size_t)y * LCD_W;
            for (int x = 0; x < LCD_W; x++) dst[x] = src[(x * w) / LCD_W];
        }
        btmap_frame_unlock();
        return;
    }
    btmap_frame_unlock();

    gfx_fill(0, 0, CW, CH, PAL.stage);
    const int my = CH / 2 - 50;
    gfx_text_center(CW / 2, my, "PHONE MAP", PAL.cyan, 2);
    gfx_text_center(CW / 2, my + 40, btmap_state(), btmap_connected() ? PAL.green : PAL.yellow, 1);
    gfx_text_center(CW / 2, my + 64, btmap_connected() ? "WAITING FOR FRAME..." : "CONNECT VIA NAVBRIDGE", PAL.dim, 1);
    if (btmap_has_frame()) {
        int age = btmap_age_ms();
        snprintf(b, sizeof b, "LAST %d MS", age < 0 ? 0 : age);
        gfx_text_center(CW / 2, my + 88, b, PAL.dim, 0);
    }
    gfx_text_center(CW / 2, HINT_Y, "BACK EXIT", PAL.dim, 0);
}

/* ================= MEDIA (phone Bluetooth playback control) ================= */
static inline uint16_t blend565(uint16_t fg, uint16_t bg, int a) { /* a: 0..256 */
    int fr = (fg >> 11) & 31, fgc = (fg >> 5) & 63, fb = fg & 31;
    int br = (bg >> 11) & 31, bgc = (bg >> 5) & 63, bb = bg & 31;
    int r = (fr * a + br * (256 - a)) >> 8;
    int g = (fgc * a + bgc * (256 - a)) >> 8;
    int b = (fb * a + bb * (256 - a)) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static int media_char_w(int scale) {
    int w = gfx_text_w("M", scale);
    return w > 0 ? w : (scale ? 6 * scale : 6);
}

static int media_utf8_len(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (!p[0]) return 0;
    if (p[0] < 0x80) return 1;
    if ((p[0] & 0xE0) == 0xC0) return 2;
    if ((p[0] & 0xF0) == 0xE0) return 3;
    if ((p[0] & 0xF8) == 0xF0) return 4;
    return 1;
}

/* Draw a line-oriented word/character wrapped text. Returns line count. */
static int media_wrap(const char *s, int x, int y, int w, int scale,
                      int max_lines, int line_h, uint16_t col) {
    if (!s || !*s) return 0;
    int lines = 0;
    char buf[256];
    while (*s && lines < max_lines) {
        int n = 0, last_space = -1;
        while (s[n]) {
            int l = media_utf8_len(s + n);
            if (n + l >= (int)sizeof(buf) - 1) break;
            memcpy(buf, s, (size_t)(n + l));
            buf[n + l] = 0;
            if (gfx_text_i18n_w(buf, scale) > w - 2) break;
            n += l;
            if (s[n - 1] == ' ') last_space = n;
        }
        if (n == 0) n = media_utf8_len(s);
        int take = n;
        if (s[n] && last_space > 0) take = last_space;
        if (take <= 0) take = n;
        memcpy(buf, s, (size_t)take);
        buf[take] = 0;
        gfx_text_i18n(x, y + lines * line_h, buf, col, scale);
        s += take;
        while (*s == ' ') s++;
        lines++;
    }
    return lines;
}

static void media_scroll_text(const char *s, int x, int y, int w, int scale, uint16_t col) {
    if (!s || !*s) return;
    int tw = gfx_text_i18n_w(s, scale);
    if (tw <= w) { gfx_text_i18n(x, y, s, col, scale); return; }
    int clip_h = gfx_cn_size() > 0 ? gfx_cn_size() + 2 :
                 (scale >= 2 ? 18 : (scale == 1 ? 13 : 9));
    gfx_set_clip(x, y, w, clip_h);
    int span = tw + 26;
    int off = (int)(g.now * 0.024f) % span;
    gfx_text_i18n(x - off, y, s, col, scale);
    gfx_text_i18n(x - off + span, y, s, col, scale);
    gfx_set_clip(0, 0, CW, CH);
}

static uint16_t media_bg_color(void) {
    int iw = 0, ih = 0;
    const uint16_t *art = btmap_album_art(&iw, &ih);
    if (!art || iw <= 0 || ih <= 0) return PAL.stage;

    /* Use the same accent value as the progress/volume bars. Compute it
     * directly every frame instead of keeping a second cache that could go
     * stale when the track metadata changes. */
    uint16_t accent = btmap_album_accent565();
    bool dark = btmap_album_black_dominant();
    if (dark || !accent) {
        static uint32_t logged_dark_seq = 0xFFFFFFFFu;
        uint32_t seq = btmap_album_art_seq();
        if (seq != logged_dark_seq) {
            logged_dark_seq = seq;
            ESP_LOGI("media", "bg seq=%lu accent=%04x dark=%d -> stage",
                     (unsigned long)seq, accent, dark);
        }
        return PAL.stage;
    }
    uint16_t out = blend565(accent, PAL.stage, 102);                  /* 40% accent */
    static uint32_t logged_seq = 0xFFFFFFFFu;
    uint32_t seq = btmap_album_art_seq();
    if (seq != logged_seq) {
        logged_seq = seq;
        ESP_LOGI("media", "bg seq=%lu accent=%04x out=%04x dark=0",
                 (unsigned long)seq, accent, out);
    }
    return out;
}

static void media_clock(char *out, int cap, int ms) {
    if (ms < 0) ms = 0;
    int total = (ms + 500) / 1000;
    snprintf(out, cap, "%d:%02d", total / 60, total % 60);
}

static bool s_lyr_menu;
static int s_lyr_menu_sel;
static bool s_lyr_edit;
#define MEDIA_MENU_N 8
static const char *LYR_MODES[5] = {"AUTO", "LRCLIB", "NETEASE", "NOTIF", "TITLE"};

static void media_lyric_menu(void) {
    const int w = 300, x = CW - w - 10, y = 12;
    const int h = CH - 24;
    const int rh = (h - 22 - 26) / MEDIA_MENU_N;
    gfx_fill(x, y, w, h, PAL.panel);
    gfx_rect(x, y, w, h, PAL.cyan);
    gfx_text(x + 8, y + 6, "MEDIA MENU", PAL.cyan, 1);
    for (int i = 0; i < MEDIA_MENU_N; i++) {
        int ry = y + 22 + i * rh;
        bool sel = i == s_lyr_menu_sel;
        bool cur = i == btmap_media_lyric_mode();
        if (sel) gfx_fill(x + 5, ry - 2, w - 10, rh - 2, PAL.seltint);
        if (i < 5) {
            gfx_text(x + 12, ry + 3, LYR_MODES[i], sel ? PAL.white : PAL.text, 1);
            if (cur) gfx_text_right(x + w - 12, ry + 3, "*", PAL.cyan, 1);
        } else if (i == 5) {
            char b[32];
            snprintf(b, sizeof b, "NE OFFSET %dms%s", btmap_media_lyric_offset(),
                     sel && s_lyr_edit ? " *" : "");
            gfx_text(x + 12, ry + 3, b,
                     sel ? (s_lyr_edit ? PAL.yellow : PAL.white) : PAL.text, 0);
        } else if (i == 6) {
            gfx_text(x + 12, ry + 3, "PREV TRACK", sel ? PAL.white : PAL.text, 1);
        } else {
            gfx_text(x + 12, ry + 3, "NEXT TRACK", sel ? PAL.white : PAL.text, 1);
        }
    }
    gfx_text(x + 8, y + h - 14,
             s_lyr_edit ? "ROTATE OFFSET - PUSH OK - BACK" : "ROTATE SELECT - PUSH OK - BACK",
             PAL.dim, 0);
}

static void media_exec(const char *cmd, const char *msg, int hit) {
    (void)hit;
    ESP_LOGI("media", "exec %s bt_subscribed=%d", cmd,
             btmap_subscribed() ? 1 : 0);
    if (!btmap_subscribed()) { app_toast("NO BT LINK"); return; }
    btmap_media_cmd(cmd);
    app_toast(msg);
}

static void media_send_lyric_offset(void) {
    char c[28];
    snprintf(c, sizeof c, "LYROFFSET,%d", btmap_media_lyric_offset());
    if (btmap_subscribed()) btmap_media_cmd(c);
    else app_toast("NO BT LINK");
}

static void render_media(void) {
    char b[96];
    if (!g.entered) {
        gfx_fill(0, 0, CW, CH, PAL.stage);
        const int my = CH / 2 - 60;
        gfx_text_center(CW / 2, my, "MEDIA", PAL.cyan, 2);
        gfx_text_center(CW / 2, my + 40, "PHONE MUSIC CONTROL", PAL.white, 1);
        gfx_text_center(CW / 2, my + 70, btmap_connected() ? "BT CONNECTED" : "BT NO LINK",
                        btmap_connected() ? PAL.green : PAL.red, 1);
        gfx_text_center(CW / 2, my + 104, "PUSH TO ENTER", PAL.yellow, 1);
        gfx_text_center(CW / 2, HINT_Y, "PUSH ENTER - BACK", PAL.dim, 0);
        return;
    }
    gfx_fill(0, 0, CW, CH, media_bg_color());
    uint16_t accent = btmap_album_accent565();
    uint16_t bar_col = accent ? accent :
        (btmap_album_black_dominant() ? PAL.white : PAL.cyan);

    /* 128x128 logical cover, top-left. The source is 192x192 (or legacy
     * 96x96); gfx_blit_rect scales it straight from the PSRAM cover into the
     * framebuffer without per-frame allocation. */
    const int ax = 12, ay = 6, aw = 128, ah = 128;
    int iw = 0, ih = 0;
    const uint16_t *art = btmap_album_art(&iw, &ih);
    bool art_ok = art && iw > 0 && ih > 0 && iw == ih && (iw == 96 || iw == 192);
    static bool dbg_art_ok;
    static uint32_t dbg_art_seq = 0xFFFFFFFFu;
    static int dbg_art_dim;
    uint32_t art_seq = btmap_album_art_seq();
    if (art_ok != dbg_art_ok || (art_ok && art_seq != dbg_art_seq) || iw != dbg_art_dim) {
        dbg_art_ok = art_ok;
        dbg_art_seq = art_seq;
        dbg_art_dim = iw;
        ESP_LOGI("media", "cover draw ok=%d seq=%lu art=%p %dx%d -> %dx%d",
                 art_ok, (unsigned long)art_seq, (const void *)art, iw, ih, aw, ah);
    }
    if (art_ok) {
        gfx_blit_rect(ax, ay, art, iw, ih, iw, aw, ah);
    } else {
        gfx_fill(ax, ay, aw, ah, PAL.panel);
        gfx_rect(ax, ay, aw, ah, PAL.line);
        gfx_disc(ax + aw / 2, ay + ah / 2, 30, PAL.surface2);
        gfx_circle(ax + aw / 2, ay + ah / 2, 30, PAL.dim);
        gfx_disc(ax + aw / 2, ay + ah / 2, 5, PAL.cyan);
        gfx_text_center(ax + aw / 2, ay + ah - 15, "NO ART", PAL.dim, 0);
    }
    gfx_rect(ax, ay, aw, ah, PAL.line2);

    /* Cover diagnostics (source and rendered region checksums, 1 Hz). */
    static int64_t cover_dbg_us;
    int64_t cover_now = esp_timer_get_time();
    if (cover_now - cover_dbg_us > 1000000LL) {
        cover_dbg_us = cover_now;
        uint32_t src_h = 2166136261u, scr_h = 2166136261u;
        if (art_ok) {
            const uint8_t *sp = (const uint8_t *)art;
            int src_bytes = iw * ih * 2;
            for (int i = 0; i < src_bytes; i++) src_h = (src_h ^ sp[i]) * 16777619u;
            const uint16_t *fb = gfx_fb();
            int pax = (int)lroundf((float)ax * UI_SCALE);
            int pay = (int)lroundf((float)ay * UI_SCALE);
            int paw = (int)lroundf((float)(ax + aw) * UI_SCALE) - pax;
            int pah = (int)lroundf((float)(ay + ah) * UI_SCALE) - pay;
            if (pax < 0) pax = 0;
            if (pay < 0) pay = 0;
            if (pax + paw > LCD_W) paw = LCD_W - pax;
            if (pay + pah > LCD_H) pah = LCD_H - pay;
            for (int y = 0; y < pah; y++) {
                const uint8_t *rp = (const uint8_t *)(fb + (size_t)(pay + y) * LCD_W + pax);
                for (int i = 0; i < paw * 2; i++) scr_h = (scr_h ^ rp[i]) * 16777619u;
            }
        }
        ESP_LOGI("media", "cover dbg ok=%d seq=%lu dim=%d src=%08lx scr=%08lx",
                 art_ok, (unsigned long)art_seq, iw, (unsigned long)src_h,
                 (unsigned long)scr_h);
    }

    /* Metadata column: title/artist/album/lyric source; starts below the
     * top-right chrome (4G/WiFi/battery) and leaves room for the volume rail. */
    int rx = ax + aw + 12, rw = CW - rx - 32;
    if (rw < 60) rw = 60;
    const char *title = btmap_media_title();
    const char *artist = btmap_media_artist();
    const char *album = btmap_media_album();
    gfx_set_cn_size(20);
    media_scroll_text(title[0] ? title : "NO TRACK", rx, 24, rw, 2, PAL.white);
    gfx_set_cn_size(0);
    media_scroll_text(artist[0] ? artist : "UNKNOWN ARTIST", rx, 49, rw, 1, PAL.text2);
    media_scroll_text(album, rx, 65, rw, 1, PAL.dim);
    const char *lyr_src = btmap_media_lyric_src();
    snprintf(b, sizeof b, "LYR:%s", (lyr_src && lyr_src[0]) ? lyr_src : "--");
    gfx_text(rx, 82, b, PAL.dim, 0);

    /* Volume rail, right, above the lyrics area. */
    int vol = -1, vmax = 0;
    if (btmap_media_volume(&vol, &vmax)) {
        int pct = (vol * 100 + vmax / 2) / vmax;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        int vx = CW - 18, vy = 24, vh = 86;
        gfx_fill(vx, vy, 7, vh, PAL.surface2);
        gfx_fill(vx, vy + vh - (vh * pct) / 100, 7, (vh * pct) / 100, bar_col);
        gfx_rect(vx, vy, 7, vh, PAL.line);
        snprintf(b, sizeof b, "%d", pct);
        gfx_text_right(CW - 14, vy + vh + 4, b, bar_col, 0);
    }

    /* Lyrics below the 128 px cover: current line (CN24 / scale-2, up to two
     * wrapped lines, 24 px line pitch) + next line (single size, ~12-16 px),
     * ending above the bottom progress time/bar. */
    int ly_active = 0;
    char lyrics[5][192];
    const int ly0 = ay + ah + 6;              /* 140 */
    if (btmap_media_lyrics(&ly_active, lyrics)) {
        const char *cur = lyrics[ly_active];
        const char *next = (ly_active + 1 < 5) ? lyrics[ly_active + 1] : "";
        gfx_set_cn_size(24);
        int lines = media_wrap(cur, 10, ly0, CW - 20, 2, 2, 24, PAL.cyan);
        int ny = ly0 + lines * 24 + 3;
        gfx_set_cn_size(0);
        if (next[0]) media_wrap(next, 10, ny, CW - 20, 1, 1, 18, PAL.dim);
    } else {
        gfx_text(10, ly0, "NO LYRICS", PAL.dim, 0);
    }

    /* Progress only (transport buttons removed): time labels + bar at the
     * bottom edge, clear of the lyrics above. */
    int pos = 0, dur = 0;
    if (btmap_media_progress(&pos, &dur)) {
        char tb[20];
        media_clock(tb, sizeof tb, pos);
        gfx_text(10, CH - 32, tb, PAL.dim, 0);
        media_clock(tb, sizeof tb, dur);
        gfx_text_right(CW - 10, CH - 32, tb, PAL.dim, 0);
        if (pos < 0) pos = 0;
        if (pos > dur) pos = dur;
        int pw = CW - 20;
        gfx_fill(10, CH - 20, pw, 5, PAL.surface2);
        gfx_fill(10, CH - 20, (pw * pos) / dur, 5, bar_col);
        gfx_rect(10, CH - 20, pw, 5, PAL.line);
    }

    if (s_lyr_menu) media_lyric_menu();
}

/* ================= BUTTON DEBUG (6.0 HOME/PUSH/BACK + ROTA/ROTB) ======= */
static void btn_key_box(int cx, int cy, int w, int h, const char *label, bool active) {
    uint16_t edge = active ? PAL.cyan : PAL.line;
    uint16_t fill = active ? PAL.seltint : PAL.surface;
    gfx_fill(cx - w / 2, cy - h / 2, w, h, fill);
    gfx_rect(cx - w / 2, cy - h / 2, w, h, edge);
    if (active) gfx_rect(cx - w / 2 + 2, cy - h / 2 + 2, w - 4, h - 4, PAL.cyan);
    gfx_text_center(cx, cy - 4, label, active ? PAL.white : PAL.dim, 1);
}

static void render_btn_debug(void) {
    btn_debug_t b;
    char btxt[48];
    input_debug(&b);
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("BUTTON DEBUG", 5);
    gfx_text(6, 22, "6.0 HOME/PUSH/BACK + ENC", PAL.dim, 1);
    snprintf(btxt, sizeof btxt, "ROTA %d ROTB %d", b.enc_a ? 1 : 0, b.enc_b ? 1 : 0);
    gfx_text_right(CW - 6, 22, btxt, (b.enc_a || b.enc_b) ? PAL.cyan : PAL.dim, 1);

    const int cx = CW / 2;
    const int ky = 78;
    const int bw = 76, bh = 42, gap = 10;
    int x0 = (CW - (bw * 3 + gap * 2)) / 2 + bw / 2;
    btn_key_box(x0, ky, bw, bh, "HOME", b.home);
    btn_key_box(x0 + bw + gap, ky, bw, bh, "PUSH", b.push);
    btn_key_box(x0 + 2 * (bw + gap), ky, bw, bh, "BACK", b.back);

    int ey = 136;
    btn_key_box(cx - 120, ey, 64, 30, "ROTA", b.enc_a);
    btn_key_box(cx + 120, ey, 64, 30, "ROTB", b.enc_b);
    snprintf(btxt, sizeof btxt, "ENC %+d", b.enc_count);
    gfx_text_center(cx, ey - 5, btxt, PAL.text, 1);

    /* Encoder rotation direction: latch the last movement so it remains
     * visible long enough to identify the encoder/detent type. */
    static int last_enc_count;
    static int last_enc_dir;
    static int64_t last_enc_us;
    int enc_delta = b.enc_count - last_enc_count;
    if (enc_delta) {
        last_enc_count = b.enc_count;
        last_enc_dir = input_enc_dir_from_edges(enc_delta);
        last_enc_us = esp_timer_get_time();
    }
    if (last_enc_dir != 0 && esp_timer_get_time() - last_enc_us > 500000LL)
        last_enc_dir = 0;
    const char *ds = "RELEASED";
    if (last_enc_dir) {
        if (b.home) ds = last_enc_dir > 0 ? "HOME+ROT RIGHT" : "HOME+ROT LEFT";
        else        ds = last_enc_dir > 0 ? "ROT DOWN" : "ROT UP";
    }
    gfx_text_center(cx, ey + 42, ds, last_enc_dir ? PAL.cyan : PAL.dim, 1);
    gfx_text_center(cx, ey + 56, "ROT=UP/DN  HOME+ROT=L/R", PAL.dim, 0);

    int led_test = (int)(g.now / 500.0f) % LED_COUNT;
    snprintf(btxt, sizeof btxt, "LED CHASE %d/%d   BACK EXIT", led_test, LED_COUNT);
    gfx_text_center(cx, HINT_Y, btxt, PAL.dim, 0);
}

/* ================= CHINA MAP (flat map + GPS) ================= */
#define LMAP_X ((CW - CN_MAPW) / 2)
#define LMAP_Y 22
#define LMAP_W CN_MAPW
#define LMAP_H CN_MAPH

static void render_location(void) {
    gps_state_t *gp = gps_get();
    char b[40], b2[40];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("CHINA MAP", 4);

    int mx = LMAP_X, my = LMAP_Y, mw = LMAP_W, mh = LMAP_H;
    gfx_fill(mx, my, mw, mh, PAL.mapbg);
    /* China province outlines */
    uint16_t border = RGB565(0x3f, 0x6a, 0x52);
    for (int r = 0; r < CN_NRINGS; r++) {
        int off = CN_RINGS[r].off, n = CN_RINGS[r].n;
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            gfx_line(mx + CN_PTS[(off + i) * 2], my + CN_PTS[(off + i) * 2 + 1],
                     mx + CN_PTS[(off + j) * 2], my + CN_PTS[(off + j) * 2 + 1], border);
        }
    }
    gfx_rect(mx, my, mw, mh, PAL.mapborder);

    /* current position marker (same projection as the outlines) */
    if (gp->has_pos && (gp->fix_type >= 1 || gp->fix_quality >= 1)) {
        int px = mx + (int)((float)gp->lon * CN_K * CN_S + CN_OX);
        int py = my + (int)(-(float)gp->lat * CN_S + CN_OY);
        gfx_line(px - 6, py, px + 6, py, PAL.yellow);
        gfx_line(px, py - 6, px, py + 6, PAL.yellow);
        gfx_fill(px - 1, py - 1, 3, 3, PAL.red);
        gfx_text(px + 4, py - 12, "YOU", PAL.yellow, 0);
    }

    /* GPS info (bottom of the tall canvas) */
    int ty = CH - 60;
    const char *region = (gp->lat > 18 && gp->lat < 54 && gp->lon > 73 && gp->lon < 135) ? "CHINA" : "WORLD";
    u_fmt_f(b, sizeof b, (float)gp->lat, 5);
    u_fmt_f(b2, sizeof b2, (float)gp->lon, 5);
    gfx_text(6, ty, "LAT", PAL.dim, 0);
    gfx_text(34, ty, b, PAL.white, 0);
    gfx_text(SX(120), ty, "LON", PAL.dim, 0);
    gfx_text(SX(148), ty, b2, PAL.white, 0);

    u_fmt_f(b, sizeof b, gp->alt, 1);
    u_fmt_f(b2, sizeof b2, gp->speed_kmh, 1);
    gfx_text(6, ty + 13, "ALT", PAL.dim, 0);
    gfx_text(34, ty + 13, b, PAL.text, 0);
    gfx_text(SX(90), ty + 13, "SPD", PAL.dim, 0);
    gfx_text(SX(118), ty + 13, b2, PAL.text, 0);
    char t[16];
    snprintf(t, sizeof t, "%02d:%02d:%02d", gp->utc_h, gp->utc_m, gp->utc_s);
    gfx_text(SX(170), ty + 13, "UTC", PAL.dim, 0);
    gfx_text(SX(198), ty + 13, t, PAL.text, 0);

    const char *fx = gp->fix_type == 2 ? "3D" : (gp->fix_type == 1 ? "2D" : (gp->fix_type == 0 ? "NO" : "--"));
    u_fmt_f(b, sizeof b, gp->hdop, 1);
    snprintf(b2, sizeof b2, "FIX %s  SAT %d  HDOP %s  %s", fx, gp->sats_used, b, region);
    gfx_text(6, ty + 26, b2, gp->fix_type >= 1 ? PAL.green : PAL.orange, 0);
}

/* ================= IMU CALIB ================= */
static bool read_real_imu(imu6_t *out) {
    memset(out, 0, sizeof(*out));
    if (!g.imu_ok) return false;
    float tp;
    return mpu6050_read(&out->ax, &out->ay, &out->az,
                        &out->gx, &out->gy, &out->gz, &tp);
}

static imu6_t s_imu_win[IMU_STABLE_WIN];
static int    s_imu_win_n = 0;
static int    s_imu_win_i = 0;

static void imu_win_reset(void) {
    s_imu_win_n = 0;
    s_imu_win_i = 0;
}

static void imu_win_push(const imu6_t *s) {
    s_imu_win[s_imu_win_i] = *s;
    s_imu_win_i = (s_imu_win_i + 1) % IMU_STABLE_WIN;
    if (s_imu_win_n < IMU_STABLE_WIN) s_imu_win_n++;
}

/* Require both low variance and no isolated spike.  The old implementation
 * used the whole 100-sample rolling buffer, so motion could keep the screen
 * "MOVING" for several seconds after the device was already still. */
static bool imu_win_is_stable(void) {
    if (s_imu_win_n < IMU_STABLE_WIN) return false;
    float ma[3] = {0, 0, 0}, mg[3] = {0, 0, 0};
    for (int i = 0; i < s_imu_win_n; i++) {
        const imu6_t *s = &s_imu_win[i];
        ma[0] += s->ax; ma[1] += s->ay; ma[2] += s->az;
        mg[0] += s->gx; mg[1] += s->gy; mg[2] += s->gz;
    }
    for (int k = 0; k < 3; k++) {
        ma[k] /= (float)s_imu_win_n;
        mg[k] /= (float)s_imu_win_n;
    }
    float va[3] = {0, 0, 0}, vg[3] = {0, 0, 0};
    float pa = 0, pg = 0;
    for (int i = 0; i < s_imu_win_n; i++) {
        const imu6_t *s = &s_imu_win[i];
        float a[3] = { s->ax, s->ay, s->az };
        float g[3] = { s->gx, s->gy, s->gz };
        for (int k = 0; k < 3; k++) {
            float da = a[k] - ma[k];
            float dg = g[k] - mg[k];
            va[k] += da * da;
            vg[k] += dg * dg;
            if (fabsf(da) > pa) pa = fabsf(da);
            if (fabsf(dg) > pg) pg = fabsf(dg);
        }
    }
    /* Reject real motion first (peak + variance + gyro). The gravity check
     * below only catches weird/static sensor states and never blocks motion
     * rejection. */
    if (pa > IMU_STABLE_PEAK_A || pg > IMU_STABLE_PEAK_G) return false;
    for (int k = 0; k < 3; k++) {
        if (sqrtf(va[k] / (float)s_imu_win_n) > IMU_STABLE_TILT) return false;
        if (sqrtf(vg[k] / (float)s_imu_win_n) > IMU_STABLE_GYRO) return false;
    }

    /* 6.0 board reports a rest gravity magnitude of ~1.22 g (sensor offset /
     * scale differs from nominal 1.0 g), so compare against the boot reference
     * magnitude recorded in app_init (g.i_ox/i_oy/i_oz) instead of a fixed 1 g.
     * If the boot reference is invalid (<0.5 or >3) or differs from the stable
     * window by >0.30 g, fall back to the low-variance stable window (the
     * completed calibration replaces the reference with its stable mean). */
    float amag = sqrtf(ma[0] * ma[0] + ma[1] * ma[1] + ma[2] * ma[2]);
    float ref_mag = sqrtf(g.i_ox * g.i_ox + g.i_oy * g.i_oy + g.i_oz * g.i_oz);
    bool ref_ok = (ref_mag > 0.5f && ref_mag < 3.0f);
    bool ref_far = ref_ok && fabsf(amag - ref_mag) > 0.30f;
    if (!ref_ok || ref_far) {
        if (amag < 0.5f || amag > 3.0f) return false;
        static int64_t last_ref_warn;
        int64_t now = esp_timer_get_time();
        if (now - last_ref_warn > 2000000) {
            last_ref_warn = now;
            ESP_LOGW("imu", "boot ref fallback: |a|=%.3f ref=%.3f (%s); using stable window",
                     amag, ref_mag, ref_ok ? "diff>0.30" : "invalid");
        }
        return true;
    }
    if (fabsf(amag - ref_mag) > IMU_STABLE_GRAVITY) {
        static int64_t last_grav_warn;
        int64_t now = esp_timer_get_time();
        if (now - last_grav_warn > 2000000) {
            last_grav_warn = now;
            ESP_LOGW("imu", "not still: |a|=%.3f ref=%.3f tol=%.2f",
                     amag, ref_mag, IMU_STABLE_GRAVITY);
        }
        return false;
    }
    return true;
}

static float imu_frac(void) {
    float f = g.imu_progress / IMU_CALIB_MS;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return f;
}

static int imu_pct(void) {
    int p = (int)(imu_frac() * 100.0f + 0.5f);
    if (p > 100) p = 100;
    if (p < 0) p = 0;
    return p;
}

static void imu_bubble(void) {
    const int bw = CW * 45 / 100;
    gfx_fill(0, 0, bw, CH, PAL.stage);
    float cx = bw / 2.0f, cy = CH / 2.0f, R = (CH / 2.0f) - 40.0f;
    float scale = R / 0.15f;
    gfx_circle((int)cx, (int)cy, (int)(0.05f * scale), PAL.gmring);
    gfx_circle((int)cx, (int)cy, (int)(0.10f * scale), PAL.gmring);
    gfx_circle((int)cx, (int)cy, (int)(0.15f * scale), PAL.gmring);
    gfx_hline((int)(cx - R), (int)cy, (int)(2 * R), PAL.gmring);
    gfx_vline((int)cx, (int)(cy - R), (int)(2 * R), PAL.gmring);
    gfx_fill((int)cx - 6, (int)cy - 1, 12, 2, PAL.gmcenter);
    gfx_fill((int)cx - 1, (int)cy - 6, 2, 12, PAL.gmcenter);
    if (g.imu_ns) {
        imu6_t s = g.imu_samples[g.imu_ns - 1];
        float bx = cx + (s.ax - g.i_ox) * scale, by = cy + (s.ay - g.i_oy) * scale;
        float off = hypotf(s.ax - g.i_ox, s.ay - g.i_oy);
        uint16_t col = off < 0.03f ? PAL.green : (off < 0.08f ? PAL.yellow : PAL.red);
        gfx_fill((int)bx - 3, (int)by - 3, 6, 6, col);
        gfx_fill((int)bx - 1, (int)by - 1, 2, 2, PAL.mapbg);
    }
    int seg = 64;
    float frac = imu_frac();
    uint16_t arc = (g.imu_phase == 1) ? PAL.green : PAL.cyan;
    int px = 0, py = 0;
    for (int i = 0; i <= seg; i++) {
        float a = -(float)M_PI / 2 + frac * 2 * (float)M_PI * i / seg;
        int rx = (int)(cx + cosf(a) * (R + 6));
        int ry = (int)(cy + sinf(a) * (R + 6));
        if (i > 0) gfx_line(px, py, rx, ry, arc);
        px = rx; py = ry;
    }
}
static void render_imu_calib(void) {
    char b[40];
    imu_bubble();
    int rx = CW * 45 / 100 + 12;
    gfx_text(rx, 6, "IMU CALIB", PAL.white, 1);
    {
        const char *chip = (mpu6050_chip() == MPU_CHIP_ICM42670) ? "ICM-42670"
                         : "MPU6050";
        char sub[40];
        snprintf(sub, sizeof sub, "%s - 6-AXIS", chip);
        gfx_text(rx, 20, sub, PAL.dim, 1);
    }
    gfx_text(rx, 36, g.imu_phase == 1 ? "DONE" : (g.imu_stable ? "STABLE" : "MOVING"),
             g.imu_phase == 1 ? PAL.green : (g.imu_stable ? PAL.green : PAL.yellow), 2);
    if (g.imu_ns) {
        imu6_t s = g.imu_samples[g.imu_ns - 1];
        char v[40];
        u_fmt_f(v, sizeof v, s.ax, 3); snprintf(b, sizeof b, "A %s", v); gfx_text(rx, 60, b, PAL.text, 0);
        u_fmt_f(v, sizeof v, s.ay, 3); snprintf(b, sizeof b, "  %s", v); gfx_text(rx + 60, 60, b, PAL.text, 0);
        u_fmt_f(v, sizeof v, s.gz, 1); snprintf(b, sizeof b, "GZ %s", v); gfx_text(rx, 74, b, PAL.text, 0);
    }
    const int pw = CW - rx - 12;
    gfx_rect(rx, 92, pw, 8, PAL.line);
    gfx_fill(rx + 1, 93, (int)((pw - 2) * imu_frac()), 6, PAL.cyan);
    snprintf(b, sizeof b, "%d%%", imu_pct());
    gfx_text_center(rx + pw / 2, 104, b, PAL.cyan, 1);
    gfx_text(rx, CH - 76, "PUSH FORCE  2xPUSH REDO", PAL.dim, 0);
    gfx_text(rx, CH - 60, "BACK SKIP", PAL.dim, 0);
    gfx_text(rx, HINT_Y, "KEEP DEVICE STILL - BACK SKIP", PAL.dim, 0);
}

/* ================= STATIC COVER TEST ================= */
#define COVER_TEST_MAX 192
static uint16_t *s_cover_test_buf;
static bool s_cover_test_placeholder;
static int s_cover_test_dim = 96;

static void cover_test_capture(void) {
    if (!s_cover_test_buf) {
        s_cover_test_buf = (uint16_t *)heap_caps_malloc(
            COVER_TEST_MAX * COVER_TEST_MAX * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_cover_test_buf) return;
    int iw = 0, ih = 0;
    const uint16_t *art = btmap_album_art(&iw, &ih);
    if (art && iw == ih && (iw == 96 || iw == COVER_TEST_MAX)) {
        s_cover_test_dim = iw;
        memcpy(s_cover_test_buf, art, (size_t)iw * ih * 2);
        s_cover_test_placeholder = false;
        ESP_LOGI("media", "cover test captured seq=%lu %dx%d",
                 (unsigned long)btmap_album_art_seq(), iw, ih);
    } else {
        static const uint16_t cols[8] = {
            RGB565(255,255,255), RGB565(255,255,0), RGB565(0,255,255),
            RGB565(0,255,0), RGB565(255,0,255), RGB565(255,0,0),
            RGB565(0,0,255), RGB565(0,0,0)
        };
        s_cover_test_dim = 96;
        for (int y = 0; y < s_cover_test_dim; y++)
            for (int x = 0; x < s_cover_test_dim; x++)
                s_cover_test_buf[y * s_cover_test_dim + x] =
                    cols[(x * 8) / s_cover_test_dim];
        s_cover_test_placeholder = true;
        ESP_LOGI("media", "cover test captured placeholder");
    }
}

static void render_cover_test(void) {
    gfx_fill(0, 0, CW, CH, PAL.stage);
    if (!s_cover_test_buf) {
        gfx_text_center(CW / 2, 80, "NO BUFFER", PAL.red, 1);
        return;
    }
    const int size = CH - 40, x0 = (CW - size) / 2, y0 = 20;
    int psize = (int)lroundf((float)size * UI_SCALE);
    int px0 = (int)lroundf((float)x0 * UI_SCALE);
    int py0 = (int)lroundf((float)y0 * UI_SCALE);
    if (psize > LCD_H) psize = LCD_H;
    if (px0 < 0) px0 = 0;
    if (py0 < 0) py0 = 0;
    if (px0 + psize > LCD_W) psize = LCD_W - px0;
    if (py0 + psize > LCD_H) psize = LCD_H - py0;
    uint16_t *fb = gfx_fb();
    int dim = s_cover_test_dim > 0 ? s_cover_test_dim : 96;
    for (int y = 0; y < psize; y++) {
        const uint16_t *src = s_cover_test_buf + (y * dim / psize) * dim;
        uint16_t *dst = fb + (size_t)(py0 + y) * LCD_W + px0;
        for (int x = 0; x < psize; x++) dst[x] = src[x * dim / psize];
    }
    gfx_rect(x0 - 1, y0 - 1, size + 2, size + 2, PAL.white);
    gfx_text(4, 4, "COVER", PAL.cyan, 0);
    gfx_text(4, 16, "HOLD", PAL.cyan, 0);
    gfx_text(4, 90, s_cover_test_placeholder ? "NO ART" : "STATIC", PAL.dim, 0);
    gfx_text(4, HINT_Y, "BACK", PAL.dim, 0);
}

/* ================= MEDIA COLOUR TUNING ================= */
static void render_color_tune(void) {
    char b[48];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    title_c("MEDIA COLOR", 2);

    int iw = 0, ih = 0;
    const uint16_t *art = btmap_album_art(&iw, &ih);
    const int ay = 32;
    if (art && iw > 0 && ih > 0 && iw == ih && (iw == 96 || iw == 192)) {
        gfx_blit_rect(10, ay, art, iw, ih, iw, 96, 96);
    } else {
        gfx_fill(10, ay, 96, 96, PAL.panel);
        gfx_text_center(58, ay + 42, "NO ART", PAL.dim, 0);
    }
    gfx_rect(10, ay, 96, 96, PAL.line2);

    static const char *keys[2] = {"BLACK%", "NEAR BLK"};
    int vals[2] = {g.media_black_pct, g.media_near_black};
    const int rx = 122, rw = CW - rx - 10, rh = 32;
    for (int i = 0; i < 2; i++) {
        int y = ay + i * 40;
        bool on = i == g.sel;
        bool ed = on && s_color_edit;
        panel_box(rx, y, rw, rh, on, false);
        if (ed) gfx_rect(rx - 1, y - 1, rw + 2, rh + 2, PAL.cyan);
        gfx_text(rx + 8, y + 9, keys[i], PAL.text, 1);
        if (i == 1) snprintf(b, sizeof b, "%d", vals[i]);
        else snprintf(b, sizeof b, "%d%%", vals[i]);
        gfx_text_right(rx + rw - 8, y + 9, b, ed ? PAL.yellow : (on ? PAL.cyan : PAL.cyan), 1);
    }

    uint16_t accent = btmap_album_accent565();
    uint16_t bar = accent ? accent :
        (btmap_album_black_dominant() ? PAL.white : PAL.cyan);
    const int by2 = ay + 110;
    gfx_fill(10, by2, 96, 34, media_bg_color());
    gfx_rect(10, by2, 96, 34, PAL.line2);
    gfx_text(14, by2 + 7, "BG 40%", PAL.white, 0);
    gfx_fill(rx, by2, rw, 12, bar);
    gfx_rect(rx, by2, rw, 12, PAL.line2);
    snprintf(b, sizeof b, "ACCENT %04X", accent);
    gfx_text(rx, by2 + 18, b, PAL.dim, 0);
    gfx_text(rx, by2 + 32, btmap_album_black_dominant() ? "BLACK DOMINANT" : "COLOUR DOMINANT",
             btmap_album_black_dominant() ? PAL.white : PAL.dim, 0);
    hint_c(s_color_edit ? "ROTATE ADJUST - PUSH SAVE - BACK EXIT"
                        : "ROTATE SELECT - PUSH EDIT - BACK", HINT_Y);
}

/* Full-screen Race Log save progress (inputs ignored by app_dispatch). */
static void render_race_saving(void) {
    race_save_info_t info;
    race_store_save_get_info(&info);
    uint32_t pct = info.percent > 100 ? 100 : info.percent;
    char b[48];
    gfx_fill(0, 0, CW, CH, PAL.stage);
    gfx_text_center(CW / 2, 44, "SAVING RACE LOG", PAL.cyan, 2);
    const int bx = 36, by = 96, bw = CW - 72, bh = 22;
    gfx_pxbox(bx, by, bw, bh, PAL.line, 1, PAL.surface);
    int iw = bw - 6;
    int fw = (int)((uint32_t)iw * pct / 100u);
    if (fw > 0) gfx_fill(bx + 3, by + 3, fw, bh - 6, PAL.cyan);
    snprintf(b, sizeof b, "%u%%", (unsigned)pct);
    gfx_text_center(CW / 2, by + bh + 8, b, PAL.white, 3);
    snprintf(b, sizeof b, "%u SAMPLES", (unsigned)info.samples);
    gfx_text_center(CW / 2, 174, b, PAL.text, 1);
    gfx_text_center(CW / 2, 200, "DO NOT POWER OFF", PAL.dim, 1);
}

/* ================= dispatch ================= */
void screens_render(void) {
    if (screens_slate_active()) { render_clap_slate(); return; }
    if (s_race_save_ui_active) { render_race_saving(); return; }
    /* The 2 s lap checkerboard fully covers the race/new-track pages: draw
     * only the flash so the 20 fps budget is not spent on hidden content. */
    if (lap_flash_visible() &&
        (g.cur == SC_RACING || g.cur == SC_RACING_RECORDED ||
         g.cur == SC_NEW_TRACK_MARK_START)) {
        render_lap_flash();
        return;
    }
    switch (g.cur) {
    case SC_HOME: render_home(); break;
    case SC_RACE_MENU: render_race_menu(); break;
    case SC_NAV_MENU: render_nav_menu(); break;
    case SC_PERF: render_perf(); break;
    case SC_PERF_RECORDS: render_perf_records(); break;
    case SC_PERF_RECORD_DETAIL: render_perf_record_detail(); break;
    case SC_NAV: render_nav(); break;
    case SC_PHONE: render_phone(); break;
    case SC_MEDIA: render_media(); break;
    case SC_WIFI_SETUP: render_wifi_setup(); break;
    case SC_TRACK_EDIT: render_track_edit(); break;
    case SC_SETTINGS: render_settings(); break;
    case SC_ACCOUNT: render_account(); break;
    case SC_MODE_SELECT: render_mode_select(); break;
    case SC_NEW_TRACK_MARK_START: render_record_track(); break;
    case SC_REC_LAP_SELECT: render_rec_lap_select(); break;
    case SC_REC_PREVIEW: render_rec_preview(); break;
    case SC_RACING: render_racing_panel(false, &g.engine, g.screenT > 0 ? 0.033f : 0.033f); break;
    case SC_RACING_RECORDED: render_racing_panel(true, &g.engine, 0.033f); break;
    case SC_LAP_SELECT: render_lap_select(); break;
    case SC_SECTION_MARKING: render_section(); break;
    case SC_VEHICLE_SELECT: render_vehicle(); break;
    case SC_TRACK_NAMING: render_naming(); break;
    case SC_TRACK_LIST: render_track_list(); break;
    case SC_HISTORY: render_history(); break;
    case SC_HISTORY_DETAIL:
        if (s_hist_analysis) render_history_analysis();
        else if (s_hist_loading) render_history_loading();
        else render_history_detail();
        break;
    case SC_GPS_DEBUG: render_gps_debug(); break;
    case SC_BTN_DEBUG: render_btn_debug(); break;
    case SC_LOCATION: render_location(); break;
    case SC_SOUND: render_sound(); break;
    case SC_FLASH: render_flash(); break;
    case SC_COVER_TEST: render_cover_test(); break;
    case SC_COLOR_TUNE: render_color_tune(); break;
    case SC_IMU_DEBUG: render_imu_debug(); break;
    case SC_TRACK_START: render_track_start(); break;
    case SC_TRACK_DETAIL: render_track_detail(); break;
    case SC_IMU_CALIB: render_imu_calib(); break;
    case SC_SPORTS_MENU: case SC_ROWING_MENU: case SC_ROWING_TRAIN:
    case SC_ROWING_RECORDS: case SC_ROWING_RECORD_DETAIL:
        row_ui_render(); break;
    default: break;
    }
}

/* ================= enter ================= */
void screens_enter(scid_t id) {
    s_map_ready = false;
    nav_set_active(false);
    if (id != SC_RACING && id != SC_RACING_RECORDED) s_slate_active = false;
    if (g.prev_cur == SC_PERF && id != SC_PERF) perf_trig_reset(&s_perf_trig);
    switch (id) {
    case SC_HOME:
        if (g.homeIndex < 0 || g.homeIndex >= 4) g.homeIndex = 0;
        break;
    case SC_IMU_CALIB:
        g.imu_phase = 0; g.imu_ns = 0; g.imu_progress = 0; g.imu_stable = false;
        g.imu_doneTimer = 0;
        imu_win_reset();
        mpu_clear_calibration(&g.imu);
        break;
    case SC_RACE_MENU: g.sel = 0; break;
    case SC_NAV_MENU: g.sel = 0; break;
    case SC_TRACK_EDIT: g.sel = 0; g.entered = false; break;
    case SC_SETTINGS: {
        /* Returning from a child page opened inside a category keeps that
         * category (and its remembered selection). Entering Settings from
         * anywhere else starts at the root (remembered root selection). */
        bool from_child = (g.dir < 0) &&
            (g.prev_cur == SC_SOUND || g.prev_cur == SC_WIFI_SETUP ||
             g.prev_cur == SC_IMU_DEBUG || g.prev_cur == SC_GPS_DEBUG ||
             g.prev_cur == SC_BTN_DEBUG || g.prev_cur == SC_FLASH ||
             g.prev_cur == SC_COVER_TEST || g.prev_cur == SC_COLOR_TUNE ||
             g.prev_cur == SC_LOCATION);
        if (from_child && g.settings_cat >= SET_CAT_DISPLAY &&
            g.settings_cat <= SET_CAT_DEBUG) {
            int len = settings_page_len();
            int cs = g.settings_cat_sel[g.settings_cat - 1];
            if (cs < 0 || cs >= len) cs = 0;
            g.sel = cs;
        } else {
            g.settings_cat = SET_CAT_ROOT;
            if (g.settings_sel < 0 || g.settings_sel >= SETTINGS_ROOT_COUNT) g.settings_sel = 0;
            g.sel = g.settings_sel;
        }
        g.entered = true; g.set_edit = false;
        break;
    }
    case SC_MODE_SELECT: g.sel = 0; break;
    case SC_PERF:
        g.entered = false; g.perf_state = 0; g.perf_time = 0; g.perf_trig_cnt = 0;
        g.perf_mode_sel = g.perf_mode;
        g.perf_custom_focus = 0;
        g.perf_edit = false; g.perf_edit_anim = 0;
        g.sel = 0;
        perf_trig_reset(&s_perf_trig);
        break;
    case SC_PERF_RECORDS:
        g.sel = 0;
        break;
    case SC_PERF_RECORD_DETAIL:
        if (g.perf_rec_n > 0) {
            if (g.sel < 0) g.sel = 0;
            if (g.sel >= g.perf_rec_n) g.sel = g.perf_rec_n - 1;
        } else g.sel = 0;
        break;
    case SC_NAV: g.entered = false; g.nav_menu = 0; g.nav_sel = 0; break;
    case SC_PHONE: g.entered = false; break;
    case SC_MEDIA:
        g.entered = false; s_lyr_menu = false; s_lyr_edit = false;
        input_reset_encoder();
        break;
    case SC_WIFI_SETUP:
        s_wifi_list_mode = false;
        s_wifi_scan_sel = 0;
        if (!g.power_save) netcfg_start_ap();
        break;
    case SC_REC_LAP_SELECT:
        g.rec_sel_cursor = 0;
        if (rec_checked_reserve(g.rec_lap_n + 1)) {
            for (int i = 0; i < g.rec_lap_checked_cap; i++) g.rec_lap_checked[i] = false;
            for (int i = 0; i < g.rec_lap_n; i++)
                if (g.rec_lap_data && g.rec_lap_data[i].valid) g.rec_lap_checked[i] = true;
        }
        break;
    case SC_REC_PREVIEW:
        break;
    case SC_NEW_TRACK_MARK_START:
        race_gps_alert_reset();
        g.rec_state = 0; app_rec_reset(); g.rec_has_ref = false;
        g.rec_line_ok = false; g.rec_armed = false; g.rec_along_prev = 0;
        g.rec_warm_fixes = 0; g.rec_warm_t0 = 0;
        g.rec_warm_lat_sum = 0; g.rec_warm_lon_sum = 0; g.rec_warm_pos_n = 0;
        g.rec_raw_slot = -1;
        g.rec_laps = 0; g.rec_last_lap = g.rec_best_lap = g.rec_delta = 0;
        g.rec_lap_time = 0;
        g.rec_last_fix_seq = 0; g.rec_prev_fix_us = 0; g.rec_lap_start_us = 0;
        g.session_nsec = 0;
        break;
    case SC_RACING: case SC_RACING_RECORDED:
        race_gps_alert_reset();
        delta_display_reset();
        g.panel = 0;
        s_race_exit_locked = false;
        if (g.engine_valid) {
            g.engine.logged = false;
            if (g.engine.track) track_img_prefetch_for(g.engine.track->store_slot,
                                                       &g.engine.track->id);
            if (g.engine.track && !race_begin_raw_current()) {
                app_toast("RACE STORAGE FULL");
                app_push_confirm("STORAGE FULL\nDELETE OLDEST LOG?", "DELETE", "CANCEL",
                                 cb_race_del_oldest_yes, cb_race_del_oldest_no);
            }
        }
        slate_start_race();
        break;
    case SC_LAP_SELECT:
        g.sel = 0;
        if (g.engine.nLaps > g.lapChecked_cap) {
            bool *p = (bool *)heap_caps_calloc((size_t)g.engine.nLaps, sizeof(bool),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (p) {
                free(g.lapChecked);
                g.lapChecked = p;
                g.lapChecked_cap = g.engine.nLaps;
            }
        }
        for (int i = 0; i < g.lapChecked_cap; i++) g.lapChecked[i] = false;
        for (int i = 0; i < g.engine.nLaps && i < g.lapChecked_cap; i++) g.lapChecked[i] = true;
        break;
    case SC_SECTION_MARKING:
        g.sec_n = 0; g.sec_prev = 0; g.sec_pos = 0.03f; g.sec_cand = NAN; g.sec_done = false;
        break;
    case SC_VEHICLE_SELECT:
        g.sel = g.sessionVehicle;
        if (g.sel < 0) g.sel = 0;
        if (g.sel >= VEH_COUNT) g.sel = VEH_COUNT - 1;
        break;
    case SC_TRACK_NAMING: {
        g.navail = 0;
        for (char c = 'A'; c <= 'Z'; c++) {
            bool used = false;
            for (int i = 0; i < g.ntracks; i++) if (g.tracks[i].name[0] == c) used = true;
            if (!used) g.avail[g.navail++] = c;
        }
        if (g.navail == 0) { for (char c = 'A'; c <= 'Z'; c++) g.avail[g.navail++] = c; }
        g.sel = 0;
        break;
    }
    case SC_TRACK_LIST: g.cursor = 0; break;
    case SC_TRACK_START: {
        s_edit_field = 0;
        s_start_edit = false;
        track_start_init_fields(g.engine.track);
        break;
    }
    case SC_SOUND: g.sel = 0; s_sound_edit = false; break;
    case SC_ACCOUNT: g.sel = 0; g.entered = 0; break;
    case SC_IMU_DEBUG: g.i_gmax = 0; break;   /* keep the boot-pose zero offsets */
    case SC_GPS_DEBUG: gps_begin(); g.dbg_page = 0; break;
    case SC_BTN_DEBUG: break;
    case SC_FLASH: break;
    case SC_COVER_TEST: cover_test_capture(); break;
    case SC_COLOR_TUNE: g.sel = 0; s_color_edit = false;
        s_color_old_black = g.media_black_pct; s_color_old_near = g.media_near_black; break;
    case SC_HISTORY: break;
    case SC_HISTORY_DETAIL:
        g.sel = 0;
        s_hist_prev_rec = -1;
        s_hist_loading = true;
        s_hist_analysis = false;
        if (g.hist_rec >= 0 && g.hist_rec < g.nlog) {
            histrec_t *r = &g.log[g.hist_rec];
            int bi = hist_best_array_index(r);
            if (bi >= 0) g.sel = bi;
        }
        break;
    case SC_SPORTS_MENU: case SC_ROWING_MENU: case SC_ROWING_TRAIN:
    case SC_ROWING_RECORDS: case SC_ROWING_RECORD_DETAIL:
        row_ui_enter(id); break;
    default: break;
    }
    /* auto power saving: apply after page init so it is not overridden */
    gps_set_nav_rate(screen_gps_hz(id));
}

/* One GNSS fix for SC_NEW_TRACK_MARK_START recording (drained per fix from
 * the gps fix queue so 25 Hz fixes are never collapsed by UI frames). */
static void rec_mark_process_fix(const gps_fix_t *gp) {
        if (gp->fix_seq && gp->fix_seq == g.rec_last_fix_seq) return;
        if (gp->fix_seq) g.rec_last_fix_seq = gp->fix_seq;
        if (!gp->has_pos || gp->fix_type < 2) {
            if (g.rec_has_ref) g.rec_lap_bad_fix = true;
            return;
        }
        if (!g.rec_has_ref) {
            g.rec_has_ref = true;
            g.rec_lat0 = gp->lat; g.rec_lon0 = gp->lon;
            g.rec_n = 0; g.rec_dist = 0;
            if (!app_rec_reserve(1)) return;
            g.rec_pts[g.rec_n++] = (pt_t){0, 0};
            g.rec_last = (pt_t){0, 0};
            g.rec_lap_start_us = gp->fix_time_valid ? gp->fix_time_us : 0;
            g.rec_prev_fix_us = g.rec_lap_start_us;
            g.rec_last_fix_seq = gp->fix_seq;
            g.rec_line_ok = false; g.rec_armed = false; g.rec_along_prev = 0;
            g.rec_laps = 0; g.rec_last_lap = g.rec_best_lap = g.rec_delta = 0;
            return;
        }
        /* New-track lap timing also follows GNSS fixes, not UI frames. */
        g.rec_warm_fixes++;
        g.rec_lap_samples++;
        if (g.rec_raw_slot >= 0 && gp->has_pos && gp->fix_type >= 1 && gp->fix_time_valid) {
            float g_lat = 0.0f, g_long = 0.0f;
            bool g_ok = false;
            if (g.imu_ok) {
                float ax, ay, az, gx, gy, gz, tp;
                if (mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp)) {
                    float gl, gn, gu;
                    if (app_imu_axes(ax, ay, az, &gl, &gn, &gu)) {
                        g_lat = gl;
                        g_long = gn;
                        g_ok = true;
                    }
                }
            }
            race_store_sample_g(gp->lat, gp->lon, gp->speed_kmh, g.rec_laps + 1, true,
                                gp->fix_seq, gp->fix_time_us, gp->hacc,
                                gp->sats_used, gp->fix_type,
                                g_ok ? g_to_mg(g_lat) : 0,
                                g_ok ? g_to_mg(g_long) : 0);
        }
        if (gp->fix_time_valid && !g.rec_lap_start_us) {
            g.rec_lap_start_us = gp->fix_time_us;
            g.rec_prev_fix_us = gp->fix_time_us;
        }
        geo_ref_t r = { g.rec_lat0, g.rec_lon0 };
        float mx, my;
        geo_meters(&r, gp->lat, gp->lon, &mx, &my);
        /* Accumulate the still/start samples only; this gives a stable
         * origin instead of letting a wandering first fix move the gate. */
        if (!g.rec_line_ok && g.rec_warm_pos_n < 200 && hypotf(mx, my) <= 5.0f) {
            g.rec_warm_lat_sum += gp->lat;
            g.rec_warm_lon_sum += gp->lon;
            g.rec_warm_pos_n++;
        }
        float d = hypotf(mx - g.rec_last.x, my - g.rec_last.y);
        /* Skip impossible single-fix jumps (bad GNSS fix) so a spike cannot
         * distort the new-track geometry/perimeter; normal >=2 m sampling is
         * unchanged. */
        if (d >= 2.0f && d <= 300.0f) {
            g.rec_dist += d;
            if (app_rec_reserve(g.rec_n + 1)) g.rec_pts[g.rec_n++] = (pt_t){mx, my};
            g.rec_last = (pt_t){mx, my};
        }
        if (gp->fix_time_valid && g.rec_lap_start_us) {
            int64_t elapsed = rec_gnss_delta(g.rec_lap_start_us, gp->fix_time_us);
            g.rec_lap_time = elapsed > 0 ? (float)elapsed / 1e6f : 0.0f;
        }
        /* Wait for the receiver/warm-up before learning the start-line
         * orientation. The old 5th-point heading was easily rotated by the
         * first few drifting fixes, so the return gate often missed. */
        if (!g.rec_line_ok &&
            g.rec_warm_fixes >= REC_START_WARMUP_FIXES &&
            g.now - g.rec_warm_t0 >= REC_START_WARMUP_MS &&
            g.rec_dist >= REC_START_MIN_TRAVEL_M &&
            g.rec_n >= 4) {
            /* Rebase the early points onto the averaged start position. */
            if (g.rec_warm_pos_n >= 8) {
                double nlat = g.rec_warm_lat_sum / g.rec_warm_pos_n;
                double nlon = g.rec_warm_lon_sum / g.rec_warm_pos_n;
                geo_ref_t oldr = { g.rec_lat0, g.rec_lon0 };
                geo_ref_t newr = { nlat, nlon };
                for (int i = 0; i < g.rec_n; i++) {
                    double la, lo;
                    float nx, ny;
                    geo_from_meters(&oldr, g.rec_pts[i].x, g.rec_pts[i].y, &la, &lo);
                    geo_meters(&newr, la, lo, &nx, &ny);
                    g.rec_pts[i] = (pt_t){nx, ny};
                }
                g.rec_lat0 = nlat;
                g.rec_lon0 = nlon;
                g.rec_last = g.rec_pts[g.rec_n - 1];
                geo_meters(&newr, gp->lat, gp->lon, &mx, &my);
            }
            int a = 1;   /* skip only the first fix; at 6 m this still fits */
            int b = g.rec_n - 1;
            if (b > REC_START_HEADING_POINTS) b = REC_START_HEADING_POINTS;
            if (b > a) {
                /* Principal direction of the early trajectory, with the
                 * forward sign taken from the first-to-last displacement. */
                double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
                int count = b - a + 1;
                for (int i = a; i <= b; i++) {
                    sx += g.rec_pts[i].x;
                    sy += g.rec_pts[i].y;
                }
                double mx = sx / count, my = sy / count;
                for (int i = a; i <= b; i++) {
                    double dx = g.rec_pts[i].x - mx;
                    double dy = g.rec_pts[i].y - my;
                    sxx += dx * dx; syy += dy * dy; sxy += dx * dy;
                }
                float hdg = 0.5f * atan2f((float)(2.0 * sxy),
                                          (float)(sxx - syy));
                float vx = cosf(hdg), vy = sinf(hdg);
                float fx = g.rec_pts[b].x - g.rec_pts[a].x;
                float fy = g.rec_pts[b].y - g.rec_pts[a].y;
                if (vx * fx + vy * fy < 0.0f) { vx = -vx; vy = -vy; }
                if (hypotf(fx, fy) > 4.0f) {
                    g.rec_hdg = atan2f(vy, vx);
                    g.rec_line_ok = true;
                    g.rec_along_prev = 0.0f;
                }
            }
        }
        if (!g.rec_line_ok) return;
        float h = g.rec_hdg;
        float along = mx * cosf(h) + my * sinf(h);
        float latd  = -mx * sinf(h) + my * cosf(h);
        if (!g.rec_armed && hypotf(mx, my) > 20.0f) g.rec_armed = true;
        bool time_ok = gp->fix_time_valid && g.rec_lap_start_us && g.rec_prev_fix_us;
        bool crossed = time_ok && g.rec_armed && g.rec_along_prev < 0.0f && along >= 0.0f &&
                       fabsf(latd) < START_LINE_HALF_M && g.rec_lap_time > 2.0f;
        if (crossed) {
            float frac = (along != g.rec_along_prev) ?
                         -g.rec_along_prev / (along - g.rec_along_prev) : 0.0f;
            if (frac < 0) frac = 0;
            if (frac > 1) frac = 1;
            int64_t dt_us = rec_gnss_delta(g.rec_prev_fix_us, gp->fix_time_us);
            uint64_t cross_us = g.rec_prev_fix_us + (uint64_t)(frac * (dt_us > 0 ? dt_us : 0));
            int64_t lap_us = rec_gnss_delta(g.rec_lap_start_us, cross_us);
            float lap_time = lap_us > 0 ? (float)lap_us / 1e6f : g.rec_lap_time;
            /* crossed the start line: keep this lap, start the next one */
            track_build_geo(&g.sessionTrack, g.rec_pts, g.rec_n,
                            g.rec_lat0, g.rec_lon0, "NEW", 0);
            g.sessionTrack_valid = true;
            g.rec_lap_time = lap_time;
            rec_capture_lap();
            g.rec_lap_samples = 1;
            g.rec_lap_bad_fix = false;
            g.rec_laps++;
            g.rec_last_lap = lap_time;
            if (g.rec_laps == 1 || lap_time < g.rec_best_lap) g.rec_best_lap = lap_time;
            g.rec_delta = g.rec_last_lap - g.rec_best_lap;
            g.rec_flash_time = lap_time;
            g.rec_flash_lap = g.rec_laps;
            bool flash_best = (g.rec_laps == 1 || lap_time <= g.rec_best_lap);
            bool flash_prev = g.rec_lap_data && g.rec_lap_n >= 2;
            float prev_time = flash_prev ? g.rec_lap_data[g.rec_lap_n - 2].time : 0.0f;
            g.rec_flash_color = lap_flash_color_pick(flash_best, flash_prev,
                                                     prev_time, lap_time);
            g.rec_flash = 2.0f;
            g.rec_n = 0; g.rec_dist = 0;
            if (app_rec_reserve(1)) g.rec_pts[g.rec_n++] = (pt_t){mx, my};
            g.rec_last = (pt_t){mx, my};
            g.rec_lap_start_us = cross_us;
            g.rec_lap_time = (float)(rec_gnss_delta(cross_us, gp->fix_time_us) / 1e6f);
            if (g.rec_lap_time < 0) g.rec_lap_time = 0;
            g.rec_armed = false;
            g.rec_along_prev = along;
        } else {
            g.rec_along_prev = along;
        }
        if (gp->fix_time_valid) g.rec_prev_fix_us = gp->fix_time_us;
}

/* ================= update ================= */
void screens_update(float dt) {
    engine_t *e = &g.engine;
    bool race_scr = (g.cur == SC_RACING || g.cur == SC_RACING_RECORDED ||
                     g.cur == SC_NEW_TRACK_MARK_START);
    if (!race_scr || s_race_save_ui_active) gps_fix_queue_keep_latest();
    if (s_race_save_ui_active) { screens_race_save_tick(); return; }
    if (g.cur == SC_SPORTS_MENU || g.cur == SC_ROWING_MENU || g.cur == SC_ROWING_TRAIN ||
        g.cur == SC_ROWING_RECORDS || g.cur == SC_ROWING_RECORD_DETAIL) {
        row_ui_update(dt);
        return;
    }
    switch (g.cur) {
    case SC_IMU_CALIB: {
        if (g.imu_phase == 0) {
            imu6_t s;
            if (!read_real_imu(&s)) {
                /* A failed I2C read used to become a zero sample, which looked
                 * like violent motion and reset the entire stable window. */
                static int64_t last_warn;
                int64_t now = esp_timer_get_time();
                if (now - last_warn > 5000000) {
                    last_warn = now;
                    ESP_LOGW("imu", "calibration read failed; holding state");
                }
                break;
            }
            imu_win_push(&s);
            bool stable = imu_win_is_stable();
            if (!stable) {
                /* Any real motion invalidates the run; the next still period
                 * starts a fresh calibration instead of reusing old samples. */
                g.imu_stable = false;
                g.imu_ns = 0;
                g.imu_progress = 0;
            } else {
                if (!g.imu_stable) {
                    g.imu_ns = 0;
                    g.imu_progress = 0;
                }
                g.imu_stable = true;
                if (g.imu_ns < 100) g.imu_samples[g.imu_ns++] = s;
                g.imu_progress += dt * 1000.0f;
            }
            if (g.imu_phase == 0 && g.imu_progress >= IMU_CALIB_MS) {
                imu6_t m = {0, 0, 0, 0, 0, 0};
                int n2 = g.imu_ns;
                if (n2) {
                    for (int i = 0; i < n2; i++) {
                        m.ax += g.imu_samples[i].ax; m.ay += g.imu_samples[i].ay; m.az += g.imu_samples[i].az;
                        m.gx += g.imu_samples[i].gx; m.gy += g.imu_samples[i].gy; m.gz += g.imu_samples[i].gz;
                    }
                    m.ax /= n2; m.ay /= n2; m.az /= n2; m.gx /= n2; m.gy /= n2; m.gz /= n2;
                }
                app_apply_imu_reference(&m);
                ESP_LOGI("imu", "calibrated: a(%.3f,%.3f,%.3f) g(%.1f,%.1f,%.1f)",
                         m.ax, m.ay, m.az, m.gx, m.gy, m.gz);
                g.i_gmax = 0;
                g.imu_progress = IMU_CALIB_MS;
                g.imu_phase = 1;
                g.imu_doneTimer = 0.8f;
                app_boot_cal_complete("auto");
                app_toast("IMU CALIBRATED");
                if (g.set_snd_calib) buzzer_play_id(SND_CALIB);
            }
        } else if (g.imu_phase == 1) {
            g.imu_doneTimer -= dt;
            if (g.imu_doneTimer <= 0) app_go_home_to(0);
        }
        break;
    }
    case SC_PERF:
        perf_update(dt);
        break;
    case SC_NEW_TRACK_MARK_START: {
        if (g.rec_state != 1) { gps_fix_queue_keep_latest(); break; }
        gps_state_t *gs = gps_get();
        if (!g.overlay_active)
            race_gps_alert_update(gs->has_pos && gs->fix_type >= 2, dt);
        gps_fix_t fx;
        while (gps_fix_next(&fx)) rec_mark_process_fix(&fx);
        break;
    }
    case SC_RACING:
    case SC_RACING_RECORDED: {
        if (g.overlay_active) { gps_fix_queue_keep_latest(); break; }
        gps_state_t *gs = gps_get();
        bool racing_slate = screens_slate_active();
        race_gps_alert_update(gs->has_pos && gs->fix_type >= 2, dt);
        if (!racing_slate && !s_race_exit_locked) {
            bool hold_push = input_is_down(BTN_PUSH) &&
                             input_held_ms(BTN_PUSH) >= RACE_BACK_HOLD_MS;
            bool hold_back = input_is_down(BTN_BACK) &&
                             input_held_ms(BTN_BACK) >= RACE_BACK_HOLD_MS;
            if (hold_push) {
                s_race_exit_locked = true;
                race_finish_prompt();
                gps_fix_queue_keep_latest();
                break;
            }
            if (hold_back) {
                s_race_exit_locked = true;
                race_abandon_prompt();
                gps_fix_queue_keep_latest();
                break;
            }
        } else if (!input_is_down(BTN_PUSH) && !input_is_down(BTN_BACK)) {
            s_race_exit_locked = false;
        }
        if (g.engine_valid) {
            bool g_sample_ok = false;
            if (e->real && gps_fix_queue_count() > 0) {
                /* Read/smooth G once per drained batch BEFORE storing GNSS
                 * samples (same vehicle-frame G as the G-meter). */
                float ax, ay, az, gx, gy, gz, tp;
                if (g.imu_ok && mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp)) {
                    float gl, gn, gu;
                    if (app_imu_axes(ax, ay, az, &gl, &gn, &gu)) {
                        const float k = 0.25f;
                        e->gLat = e->gLat * (1 - k) + gl * k;
                        e->gLong = e->gLong * (1 - k) + gn * k;
                        g_sample_ok = true;
                    }
                    if (e->nGTrail < 70) e->gTrail[e->nGTrail++] = (gpt_t){e->gLat, e->gLong};
                    else {
                        memmove(&e->gTrail[0], &e->gTrail[1], sizeof(gpt_t) * 69);
                        e->gTrail[69] = (gpt_t){e->gLat, e->gLong};
                    }
                }
            }
            e->speedMul = g.simSpeed;
            if (e->real) {
                gps_fix_t fx;
                while (gps_fix_next(&fx)) {
                    bool gnss_fix = fx.has_pos && fx.fix_type >= 1 && fx.fix_time_valid;
                    if (gnss_fix && e->start_seen && !e->outlap_pending) {
                        race_store_sample_g(fx.lat, fx.lon, fx.speed_kmh,
                                            e->lap, true, fx.fix_seq, fx.fix_time_us,
                                            fx.hacc, fx.sats_used, fx.fix_type,
                                            g_sample_ok ? g_to_mg(e->gLat) : 0,
                                            g_sample_ok ? g_to_mg(e->gLong) : 0);
                    }
                    engine_update_gnss(e, dt, fx.lat, fx.lon, fx.speed_kmh,
                                       gnss_fix, fx.fix_seq, fx.fix_time_us);
                    if (e->lap_event) {
                        e->lap_event = false;
                        if (race_store_active())
                            race_store_mark_t0(e->race_t0_fix_us ? e->race_t0_fix_us
                                                                 : fx.fix_time_us);
                        lap_flash_engine(e);
                        /* Outlap and every subsequent start-line crossing:
                         * alert even when Settings volume is muted. */
                        buzzer_play_id_force(SND_LAP);
                    }
                }
            } else {
                engine_update(e, dt);
                if (e->lap_event) {
                    e->lap_event = false;
                    if (race_store_active())
                        race_store_mark_t0(e->race_t0_fix_us ? e->race_t0_fix_us
                                                             : gs->fix_time_us);
                    lap_flash_engine(e);
                    buzzer_play_id_force(SND_LAP);
                }
            }
            if (race_store_stream_full() && race_store_active()) {
                app_toast("STORAGE FULL - RECORDING STOPPED");
                race_store_end(e);   /* save recorded part; pending if pool full */
                app_reload_logs();
                if (race_store_has_pending())
                    app_push_confirm("STORAGE FULL\nDELETE OLDEST LOG?", "DELETE", "CANCEL",
                                     cb_race_pending_del_yes, cb_race_pending_del_no);
            }
        }
        break;
    }
    case SC_LAP_SELECT:
        break;
    case SC_HISTORY_DETAIL: {
        histrec_t *r = (g.hist_rec >= 0 && g.hist_rec < g.nlog)
            ? &g.log[g.hist_rec] : NULL;
        if (!s_hist_analysis) {
            if (s_hist_loading && g.screenT >= 0.12f) {
                history_build_preview(g.hist_rec, r);
                s_hist_loading = false;
                history_sync_selection(r, false);
            } else if (!s_hist_loading) {
                history_sync_selection(r, false);
            }
        } else {
            history_sync_selection(r, true);
        }
        break;
    }
    case SC_GPS_DEBUG:
        gps_poll();
        break;
    case SC_IMU_DEBUG: {
        float ax, ay, az, gx, gy, gz, tp;
        if (mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp)) {
            g.imu_ok = true;
            g.i_temp = tp;
            g.i_ax = ax - g.i_ox; g.i_ay = ay - g.i_oy; g.i_az = az - g.i_oz;
            g.i_gx = gx - g.i_ogx; g.i_gy = gy - g.i_ogy; g.i_gz = gz - g.i_ogz;
            float hr, hf, hu;
            if (app_imu_axes(ax, ay, az, &hr, &hf, &hu)) {
                float mag = sqrtf(hr * hr + hf * hf);
                if (mag > g.i_gmax) g.i_gmax = mag;
            }
        }
        break;
    }
    default:
        break;
    }
}

/* ---------- callbacks used by confirm modals ---------- */
static void rec_make_log(void) {
    /* Raw session already saved by race_store_end_newtrack; refresh derived logs. */
    app_reload_logs();
}

static void cb_build_fused_track(void) {
    if (!rec_build_fusion()) { app_toast("SELECT AT LEAST 1 LAP"); return; }
    app_go(SC_REC_PREVIEW, 1);
}

static void cb_confirm_fused_track(void) {
    open_vehicle_select(VEH_AFTER_NAMING);
}

static void cb_race_saved_menu(void) {
    app_go(SC_RACE_MENU, 1);
}

static void cb_race_saved_home(void) {
    app_go_home_to(0);
}

static rb_uuid_t s_upload_prompt_id;
static rb_uuid_t s_hist_upload_id;
static bool s_saved_prompt_nav_confirm;

static void saved_prompt_finish(bool queued) {
    if (queued) {
        if (cloud_sync_bound_known() && !cloud_sync_bound())
            app_toast("NOT BOUND - BIND IN APP");
        else
            app_toast("UPLOAD QUEUED");
    }
    if (s_saved_prompt_nav_confirm) {
        app_push_confirm("RACE LOG SAVED", "RACE", "HOME",
                         cb_race_saved_menu, cb_race_saved_home);
    } else {
        app_go_home_to(0);
    }
}

static void cb_saved_upload_yes(void) {
    bool queued = cloud_sync_enqueue(&s_upload_prompt_id, true);
    if (!queued) app_toast("UPLOAD FAILED");
    saved_prompt_finish(queued);
}

static void cb_saved_upload_no(void) {
    saved_prompt_finish(false);
}

static void start_upload_prompt_after_save(bool nav_confirm) {
    s_saved_prompt_nav_confirm = nav_confirm;
    if (cloud_sync_latest_session(&s_upload_prompt_id)) {
        char prompt[192];
        cloud_sync_prompt_text(&s_upload_prompt_id, prompt, sizeof prompt);
        app_push_confirm(prompt, "YES", "NO", cb_saved_upload_yes, cb_saved_upload_no);
    } else {
        saved_prompt_finish(false);
    }
}

bool screens_save_busy(void) { return s_race_save_ui_active; }

static void screens_race_save_tick(void) {
    if (!s_race_save_ui_active) return;
    bool more = race_store_save_step();
    race_save_info_t info;
    race_store_save_get_info(&info);
    int pct = (int)info.percent;
    if (pct > 100) pct = 100;
    if (pct / 25 != s_race_save_ui_logged_pct / 25) {
        s_race_save_ui_logged_pct = pct;
        ESP_LOGI("racesave", "RACEBIGSAVE progress=%d%% bytes=%u/%u",
                 pct, (unsigned)info.bytes_done, (unsigned)info.bytes_total);
    }
    if (more) {
        /* Explicitly yield after every save step so IDLE/WDT is fed even if
         * the progress percentage/LCD flush happens not to change this tick. */
        vTaskDelay(1);
        return;
    }
    bool ok = info.ok;
    int64_t elapsed_ms = (esp_timer_get_time() - s_race_save_ui_t0_us) / 1000;
    s_race_save_ui_active = false;
    s_race_save_ui_logged_pct = -1;
    g.engine.logged = true;
    app_reload_logs();
    if (ok) {
        ESP_LOGI("racesave", "RACEBIGSAVE done ok=1 elapsed_ms=%lld samples=%u",
                 (long long)elapsed_ms, (unsigned)info.samples);
        if (s_race_save_ui_prompt) start_upload_prompt_after_save(true);
    } else {
        ESP_LOGW("racesave", "RACEBIGSAVE done ok=0 elapsed_ms=%lld", (long long)elapsed_ms);
        app_toast("SAVE FAILED");
    }
}

int screens_race_save_begin(int mode) {
    (void)mode;
    if (s_race_save_ui_active) return 1;
    if (!g.engine_valid || g.engine.logged) return 0;
    int vcode = (g.sessionVehicle & 0x0F) |
                ((g.engine.track && g.engine.track->reverse) ? VEH_REVERSE_FLAG : 0);
    race_store_set_active_vehicle(vcode);
    int r = race_store_end_begin(&g.engine);
    if (r == 1) {
        s_race_save_ui_active = true;
        s_race_save_ui_prompt = true;
        s_race_save_ui_t0_us = esp_timer_get_time();
        s_race_save_ui_logged_pct = -1;
        return 1;
    }
    if (r < 0) {
        g.engine.logged = true;
        app_reload_logs();
        app_toast("SAVE FAILED");
        return -1;
    }
    return 0;
}

static void cb_history_upload_yes(void) {
    bool queued = cloud_sync_enqueue(&s_hist_upload_id, true);
    if (!queued) { app_toast("UPLOAD FAILED"); return; }
    if (cloud_sync_bound_known() && !cloud_sync_bound())
        app_toast("NOT BOUND - BIND IN APP");
    else
        app_toast("UPLOAD QUEUED");
}

static void cb_keep_log_yes(void) {
    rec_make_log();
    start_upload_prompt_after_save(false);
}

static void cb_keep_log_no(void) {
    app_go_home_to(0);
}

static void cb_abandon_race_no(void) {
    g.engine.paused = false;
}

static void cb_abandon_final_yes(void) {
    race_store_abort();
    app_go(SC_RACE_MENU, 1);
}

static void cb_abandon_first_yes(void) {
    app_push_confirm("DISCARD THIS RACE?\nNOT SAVED", "DISCARD", "CANCEL",
                     cb_abandon_final_yes, cb_abandon_race_no);
}

static void cb_finish_without_log(void) {
    g.engine.paused = false;
    app_toast("NOT SAVED - RACE CONTINUES");
}

static void cb_track_reverse_yes(void) {
    track_t *t = g.engine.track;
    if (!t) return;
    t->reverse = t->reverse ? 0 : 1;
    app_toast(t->reverse ? "TRACK CCW" : "TRACK CW");
}

static void cb_racing_yes(void) { app_go(SC_LAP_SELECT, 1); }
static void cb_racing_no(void) { app_back(); }
static void cb_save_race_log_yes(void) { open_vehicle_select(VEH_AFTER_SAVE_LOG); }
static void cb_save_race_log_no(void) { g.engine.logged = true; app_go(SC_RACE_MENU, 1); }

static bool race_begin_raw_current(void) {
    if (!g.engine_valid || !g.engine.track) return false;
    return race_store_begin(g.engine.track->store_slot, g.engine.track->name,
                            g.cur == SC_RACING ? 0 : 1,
                            &g.engine.track->id, &g.engine.track->rev_id,
                            g.engine.track->revision);
}
static void cb_race_del_oldest_yes(void) {
    if (race_store_delete_oldest()) app_reload_logs();
    if (race_begin_raw_current()) app_toast("STORAGE READY");
    else app_toast("STORAGE FULL");
}
static void cb_race_del_oldest_no(void) { app_toast("RECORDING WITHOUT RAW LOG"); }
static void cb_race_pending_del_yes(void) {
    if (race_store_delete_oldest()) {
        app_reload_logs();
        if (race_store_recover_pending()) { app_reload_logs(); app_toast("LOG SAVED"); return; }
    }
    app_toast("STORAGE STILL FULL");
}
static void cb_race_pending_del_no(void) { app_toast("SAVED PARTIAL LOG"); }

static void race_finish_prompt(void) {
    engine_t *e = &g.engine;
    if (!g.engine_valid) { app_back(); return; }
    e->paused = true;
    s_save_race_mode = (g.cur == SC_RACING) ? 0 : 1;
    if (e->nLaps == 0) {
        race_store_abort();
        app_toast("NO LAPS - RACE ENDED");
        app_go(SC_RACE_MENU, 1);
        return;
    }
    char q[64];
    int v = g.sessionVehicle & 0x0F;
    snprintf(q, sizeof q, "SAVE RACE LOG?\nVEHICLE: %s",
             v < VEH_COUNT ? VEH_NAMES[v] : "?");
    app_push_confirm(q, "SAVE", "NO",
                     cb_save_race_log_yes, cb_finish_without_log);
}

static void race_abandon_prompt(void) {
    g.engine.paused = true;
    app_push_confirm("ABANDON THIS RACE?", "YES", "NO",
                     cb_abandon_first_yes, cb_abandon_race_no);
}
static void cb_lapseg_yes(void) { app_go(SC_SECTION_MARKING, 1); }
static void cb_lapseg_no(void) {
    g.session_nsec = 0;
    g.sessionTrack.nsec = 0;
    open_vehicle_select(VEH_AFTER_NAMING);
}
static void cb_section_finish_yes(void) {
    if (g.sec_pos > g.sec_prev + 0.02f && g.sec_pos < 0.97f && g.sec_n < MAX_SECTIONS) {
        if (g.sec_pos > g.sec_prev + 0.005f) { g.sec_sections[g.sec_n++] = g.sec_pos; g.sec_prev = g.sec_pos; }
    }
    if (!g.sec_done) {
        g.sec_done = true;
        if (g.sec_n < MAX_SECTIONS) { g.sec_sections[g.sec_n++] = 1.0f; }
        g.session_nsec = g.sec_n;
        for (int i = 0; i < g.sec_n; i++) g.sessionSections[i] = g.sec_sections[i];
        g.sessionTrack.nsec = g.sec_n;
        for (int i = 0; i < g.sec_n; i++) g.sessionTrack.sections[i] = g.sec_sections[i];
    }
    open_vehicle_select(VEH_AFTER_NAMING);
}

static void open_race_item(int i) {
    if (i == 0) app_go(SC_MODE_SELECT, 1);
    else if (i == 1) { g.entered = true; g.hist_sel = 0; app_go(SC_HISTORY, 1); }
    else if (i == 2) { app_go(SC_TRACK_EDIT, 1); g.entered = true; }
    else { app_go(SC_PERF, 1); }   /* mode-select screen first (ROTATE + PUSH ENTER) */
}

static void open_nav_item(int i) {
    if (i == 0) {
        app_go(SC_PHONE, 1);
        g.entered = true;
    } else {
        g.nav_mode = 1;
        g.nav_sat = 100;
        nav_set_mode(1, 100);
        app_save_settings();
        app_go(SC_NAV, 1);
        g.entered = true;
        nav_set_active(true);
        nav_refresh();
    }
}

/* ================= handle ================= */
void screens_handle(const event_t *ev) {
    if (screens_slate_active()) return;
    int d = nav_dir(ev);
    int lr = lr_dir(ev);
    engine_t *e = &g.engine;
    if (g.cur == SC_SPORTS_MENU || g.cur == SC_ROWING_MENU || g.cur == SC_ROWING_TRAIN ||
        g.cur == SC_ROWING_RECORDS || g.cur == SC_ROWING_RECORD_DETAIL) {
        row_ui_handle(ev);
        return;
    }
    switch (g.cur) {
    case SC_HOME:
        if (ev->type != EV_PRESS) return;
        if (g.homeIndex < 0 || g.homeIndex >= 4) g.homeIndex = 0;
        if (ev->button == BTN_UP || ev->button == BTN_LEFT) {
            g.homeIndex = (g.homeIndex + 3) % 4;
        } else if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) {
            g.homeIndex = (g.homeIndex + 1) % 4;
        } else if (ev->button == BTN_PUSH || ev->button == BTN_OK) {
            if (g.homeIndex == 0) app_go(SC_SPORTS_MENU, 1);
            else if (g.homeIndex == 1) app_go(SC_NAV_MENU, 1);
            else if (g.homeIndex == 2) { app_go(SC_MEDIA, 1); g.entered = true; }
            else { app_go(SC_SETTINGS, 1); g.entered = true; }
        }
        break;

    case SC_RACE_MENU:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_UP || ev->button == BTN_DOWN) {
            g.sel = (g.sel + (ev->button == BTN_DOWN ? 1 : -1) + 4) % 4;
        } else if (ev->button == BTN_PUSH) open_race_item(g.sel);
        else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_NAV_MENU:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_UP || ev->button == BTN_DOWN) {
            g.sel = (g.sel + (ev->button == BTN_DOWN ? 1 : -1) + 2) % 2;
        } else if (ev->button == BTN_PUSH) open_nav_item(g.sel);
        else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_NAV:
        if (g.nav_menu) {
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_BACK) {
                g.nav_menu = (g.nav_menu == 2) ? 1 : 0;
                g.nav_sel = (g.nav_menu == 1) ? 1 : 0;
                return;
            }
            int cnt = 5;
            if (d) { g.nav_sel = (g.nav_sel + d + cnt) % cnt; return; }
            if (ev->button == BTN_PUSH) {
                if (g.nav_menu == 1) {
                    int i = g.nav_sel;
                    if (i == 0) { nav_refresh(); app_toast("MAP REFRESH"); }
                    else if (i == 1) { g.nav_menu = 2; g.nav_sel = nav_style_idx(); return; }
                    else if (i == 4) {
                        g.nav_full = g.nav_full ? 0 : 1;
                        nav_set_fullscreen(g.nav_full != 0);
                        app_save_settings();
                        app_toast(g.nav_full ? "FULLSCREEN" : "NORMAL VIEW");
                        g.nav_menu = 0;
                    } else {
                        nav_apply_zoom(i == 2 ? 1 : -1);
                        return;                 /* keep menu open for repeated zoom */
                    }
                    if (i == 0) g.nav_menu = 0;
                } else {
                    int i = g.nav_sel;
                    nav_apply_style(i);
                    app_toast(i == 0 ? "ROAD PIXEL" : i == 1 ? "SATELLITE" :
                              i == 2 ? "BLEND 30%" : i == 3 ? "BLEND 60%" : "BLEND 90%");
                    g.nav_menu = 0;
                }
            }
            return;
        }
        if (!g.entered) {
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) { g.entered = true; nav_set_active(true); nav_refresh(); }
            else if (ev->button == BTN_BACK) app_back();
            break;
        }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) { g.nav_menu = 1; g.nav_sel = 0; }
        else if (ev->button == BTN_BACK) { g.entered = false; g.nav_menu = 0; nav_set_active(false); app_back(); }
        break;

    case SC_PHONE:
        if (!g.entered) {
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) g.entered = true;
            else if (ev->button == BTN_BACK) app_back();
        } else {
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_BACK) app_back();
        }
        break;

    case SC_MEDIA:
        if (g.entered && s_lyr_menu) {
            if (s_lyr_edit) {
                if (ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_REPEAT) {
                    int dir = 0;
                    if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) dir = 1;
                    else if (ev->button == BTN_UP || ev->button == BTN_LEFT) dir = -1;
                    if (dir) {
                        btmap_set_media_lyric_offset(btmap_media_lyric_offset() + dir * 100);
                        media_send_lyric_offset();
                        return;
                    }
                    if (ev->type == EV_PRESS &&
                        (ev->button == BTN_PUSH || ev->button == BTN_OK ||
                         ev->button == BTN_BACK)) {
                        s_lyr_edit = false;
                        return;
                    }
                }
                return;
            }
            if (ev->type != EV_PRESS) return;
            if (d || lr) {
                int dir = d ? d : lr;
                s_lyr_menu_sel = (s_lyr_menu_sel + dir + MEDIA_MENU_N) % MEDIA_MENU_N;
                return;
            }
            if (ev->button == BTN_PUSH || ev->button == BTN_OK) {
                int i = s_lyr_menu_sel;
                if (i < 5) {
                    char c[24];
                    snprintf(c, sizeof c, "LYRSET,%d", i);
                    if (btmap_subscribed()) btmap_media_cmd(c);
                    else app_toast("NO BT LINK");
                    s_lyr_menu = false;
                } else if (i == 5) {
                    s_lyr_edit = true;
                    app_toast("ROTATE OFFSET");
                } else if (i == 6) {
                    media_exec("PREV", "PREV", 0);
                    s_lyr_menu = false;
                } else {
                    media_exec("NEXT", "NEXT", 2);
                    s_lyr_menu = false;
                }
                return;
            }
            if (ev->button == BTN_BACK) { s_lyr_menu = false; s_lyr_edit = false; }
            return;
        }
        if (g.entered && ev->type == EV_LONG &&
            (ev->button == BTN_PUSH || ev->button == BTN_OK)) {
            s_lyr_menu = true;
            s_lyr_edit = false;
            s_lyr_menu_sel = btmap_media_lyric_mode();
            return;
        }
        if (!g.entered) {
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) g.entered = true;
            else if (ev->button == BTN_BACK) app_back();
        } else {
            if (ev->type == EV_DOUBLE &&
                (ev->button == BTN_PUSH || ev->button == BTN_OK)) {
                media_exec("NEXT", "NEXT", 2);     /* 2x PUSH = next track */
                return;
            }
            if (ev->type == EV_TRIPLE &&
                (ev->button == BTN_PUSH || ev->button == BTN_OK)) {
                media_exec("PREV", "PREV", 0);     /* 3x PUSH = previous track */
                return;
            }
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_BACK) { app_back(); return; }
            int hit = -1;
            const char *cmd = NULL, *msg = NULL;
            if (ev->button == BTN_UP || ev->button == BTN_DOWN) {
                /* Encoder down/clockwise (BTN_DOWN) = volume up, matching the
                 * menu down direction; up/counter-clockwise = volume down. */
                cmd = ev->button == BTN_DOWN ? "VOLUP" : "VOLDOWN";
                msg = ev->button == BTN_DOWN ? "VOL +" : "VOL -";
            } else if (ev->button == BTN_LEFT) { hit = 0; cmd = "PREV"; msg = "PREV"; }
            else if (ev->button == BTN_RIGHT) { hit = 2; cmd = "NEXT"; msg = "NEXT"; }
            else if (ev->button == BTN_PUSH || ev->button == BTN_OK) {
                hit = 1; cmd = "TOGGLE"; msg = "PLAY/PAUSE";
            }
            if (!cmd) return;
            media_exec(cmd, msg, hit);
        }
        break;

    case SC_WIFI_SETUP:
        if (ev->type != EV_PRESS) return;
        if (g.power_save) {
            if (ev->button == BTN_BACK) { s_wifi_list_mode = false; app_back(); }
            else if (ev->button == BTN_PUSH) app_toast("POWER SAVE ON");
            break;
        }
        if (!s_wifi_list_mode) {
            if (ev->button == BTN_PUSH) {
                app_toast("SCANNING...");
                int n = netcfg_wifi_scan();
                if (n > 0) {
                    s_wifi_list_mode = true;
                    s_wifi_scan_sel = 0;
                    g.sel = 0;
                } else {
                    app_toast("NO WIFI FOUND");
                }
            } else if (ev->button == BTN_BACK) {
                app_back();
            }
            break;
        }
        if (ev->button == BTN_UP || ev->button == BTN_DOWN) {
            int n = netcfg_wifi_scan_count();
            if (n > 0) {
                s_wifi_scan_sel += ev->button == BTN_DOWN ? 1 : -1;
                if (s_wifi_scan_sel < 0) s_wifi_scan_sel = 0;
                if (s_wifi_scan_sel >= n) s_wifi_scan_sel = n - 1;
                g.sel = s_wifi_scan_sel;
            }
        } else if (ev->button == BTN_PUSH) {
            char ssid[33];
            int rssi = 0, auth = 0;
            if (netcfg_wifi_scan_get(s_wifi_scan_sel, ssid, sizeof ssid, &rssi, &auth) && ssid[0]) {
                if (wifi_is_saved(ssid)) {
                    if (netcfg_wifi_connect_saved(ssid)) app_toast("CONNECTING SAVED WIFI");
                    else app_toast("SAVED WIFI FAILED");
                    s_wifi_list_mode = false;
                } else if (auth == 0) {
                    netcfg_wifi_connect(ssid, "");
                    app_toast("CONNECTING OPEN WIFI");
                    s_wifi_list_mode = false;
                } else {
                    app_toast("NOT SAVED - USE PHONE");
                }
            }
        } else if (ev->button == BTN_BACK) {
            s_wifi_list_mode = false;
        }
        break;

    case SC_PERF:
        if (!g.entered) {
            if (ev->type == EV_PRESS && (d || lr)) {
                int dir = d ? d : lr;
                g.perf_mode_sel = (g.perf_mode_sel + dir + 3) % 3;
                return;
            }
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) {
                g.perf_mode = g.perf_mode_sel;
                g.entered = true;
                g.perf_state = 0; g.perf_time = 0; g.perf_custom_focus = 0;
                g.perf_edit = false;
                perf_trig_reset(&s_perf_trig);
                app_save_settings();
                app_toast(g.perf_mode == 0 ? "0-100 ENTER" : g.perf_mode == 1 ? "100-0 ENTER" : "CUSTOM SETUP");
            } else if (ev->button == BTN_BACK) app_back();
            break;
        }
        if (g.perf_edit) {
            int dir = ev->button == BTN_DOWN ? 10 : (ev->button == BTN_UP ? -10 : 0);
            if ((ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_REPEAT) && dir) {
                int old = g.perf_custom_focus == 0 ? g.perf_speed_a : g.perf_speed_b;
                if (g.perf_custom_focus == 0) g.perf_speed_a += dir;
                else g.perf_speed_b += dir;
                if (g.perf_speed_a < 0) g.perf_speed_a = 0;
                if (g.perf_speed_a > 300) g.perf_speed_a = 300;
                if (g.perf_speed_b < 0) g.perf_speed_b = 0;
                if (g.perf_speed_b > 300) g.perf_speed_b = 300;
                int nv = g.perf_custom_focus == 0 ? g.perf_speed_a : g.perf_speed_b;
                if (nv != old) {
                    g.perf_edit_old = old;
                    g.perf_edit_dir = dir > 0 ? 1 : -1;
                    g.perf_edit_anim = 1.0f;
                    app_save_settings();
                }
                return;
            }
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) {
                g.perf_edit = false;
                app_save_settings();
                app_toast("VALUE SET");
            } else if (ev->button == BTN_BACK) {
                g.perf_edit = false;
                if (g.perf_custom_focus == 0) g.perf_speed_a = g.perf_edit_old;
                else g.perf_speed_b = g.perf_edit_old;
                app_save_settings();
                app_toast("EDIT CANCELLED");
            }
            break;
        }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_DOWN && !(g.perf_mode == 2 && g.perf_state == 0) &&
            g.perf_state != 2) {
            app_go(SC_PERF_RECORDS, 1);
            return;
        }
        if (g.perf_mode == 2 && g.perf_state == 0) {
            if (ev->button == BTN_LEFT) { g.perf_custom_focus = 0; return; }
            if (ev->button == BTN_RIGHT) { g.perf_custom_focus = 1; return; }
            if (ev->button == BTN_UP) {
                if (g.perf_custom_focus == 0) {
                    g.entered = false;
                    g.perf_state = 0;
                    g.perf_mode_sel = g.perf_mode;
                    app_toast("SELECT MODE");
                } else {
                    g.perf_custom_focus--;
                }
                return;
            }
            if (ev->button == BTN_DOWN) {
                g.perf_custom_focus = (g.perf_custom_focus + 1) % 3;
                return;
            }
            if (ev->button == BTN_PUSH) {
                if (g.perf_custom_focus == 2) {
                    if (g.perf_speed_a == g.perf_speed_b) { app_toast("START = END"); break; }
                    bool fix = (gps_get()->fix_type >= 1 && gps_get()->has_pos);
                    if (!fix) { app_toast("NEED GPS FIX"); break; }
                    g.perf_state = 1; g.perf_time = 0; g.perf_dist = 0; g.perf_trig_cnt = 0;
                    g.perf_speed0 = gps_get()->speed_kmh;
                    s_perf_prev_spd = g.perf_speed0;
                    perf_trig_reset(&s_perf_trig);
                    app_save_settings();
                    app_toast(g.perf_speed_a < g.perf_speed_b ? "CONFIRM - ACCEL" : "CONFIRM - BRAKE");
                } else {
                    g.perf_edit = true;
                    g.perf_edit_field = g.perf_custom_focus;
                    g.perf_edit_old = g.perf_custom_focus == 0 ? g.perf_speed_a : g.perf_speed_b;
                    g.perf_edit_anim = 0;
                }
                return;
            }
            if (ev->button == BTN_BACK) app_back();
            break;
        }
        if (ev->button == BTN_UP && g.perf_state != 2) {
            g.entered = false;
            g.perf_state = 0;
            g.perf_time = 0;
            g.perf_mode_sel = g.perf_mode;
            perf_trig_reset(&s_perf_trig);
            app_toast("SELECT MODE");
            return;
        }
        if (ev->button == BTN_PUSH) {
            bool fix = (gps_get()->fix_type >= 1 && gps_get()->has_pos);
            if (g.perf_state == 0 || g.perf_state == 3) {
                if (!fix) { app_toast("NEED GPS FIX"); app_go(SC_GPS_DEBUG, 1); break; }
                g.perf_state = 1; g.perf_time = 0; g.perf_dist = 0; g.perf_trig_cnt = 0;
                g.perf_speed0 = gps_get()->speed_kmh;
                s_perf_prev_spd = g.perf_speed0;
                perf_trig_reset(&s_perf_trig);
                bool accel = g.perf_mode == 0 ||
                    (g.perf_mode == 2 && g.perf_speed_a < g.perf_speed_b);
                app_toast(accel ? "ARMED - ACCEL" : "ARMED - BRAKE");
            } else {
                g.perf_state = 0; g.perf_time = 0;
                perf_trig_reset(&s_perf_trig);
                app_toast("CANCELLED");
            }
        } else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_PERF_RECORDS:
        if (d && g.perf_rec_n) {
            g.sel = (g.sel + d + g.perf_rec_n) % g.perf_rec_n;
            return;
        }
        if (lr && g.perf_rec_n) {
            g.sel = (g.sel + lr + g.perf_rec_n) % g.perf_rec_n;
            return;
        }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            if (g.perf_rec_n > 0 && g.sel >= 0 && g.sel < g.perf_rec_n)
                app_go(SC_PERF_RECORD_DETAIL, 1);
        } else if (ev->button == BTN_BACK) {
            app_back();
        }
        break;

    case SC_PERF_RECORD_DETAIL:
        if (ev->type == EV_PRESS && ev->button == BTN_BACK) { app_back(); return; }
        if (d && g.perf_rec_n) {
            g.sel = (g.sel + d + g.perf_rec_n) % g.perf_rec_n;
            return;
        }
        if (lr && g.perf_rec_n) {
            g.sel = (g.sel + lr + g.perf_rec_n) % g.perf_rec_n;
            return;
        }
        break;

    case SC_TRACK_EDIT: {
        int total = g.ntracks + 1;
        if (g.sel < 0 || g.sel >= total) g.sel = 0;
        if (d || lr) {
            int dir = d ? d : lr;
            g.sel = (g.sel + dir + total) % total;
            return;
        }
        if (ev->type != EV_PRESS) return;
        if ((ev->button == BTN_PUSH || ev->button == BTN_OK) && g.sel == 0) {
            cloud_sync_request_track_sync(false);
            return;
        }
        if (ev->button == BTN_PUSH && g.sel > 0 && g.ntracks) {
            int idx = g.sel - 1;
            if (idx < 0) idx = 0;
            if (idx >= g.ntracks) idx = g.ntracks - 1;
            g.engine.track = &g.tracks[idx];
            s_track_edit_from_menu = true;
            app_go(SC_TRACK_DETAIL, 1);
        } else if (ev->button == BTN_BACK) app_back();
        break;
    }

    case SC_SETTINGS: {
        int len = settings_page_len();
        int id = settings_current_id();
        if (!g.entered) {
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) g.entered = true;
            else if (ev->button == BTN_BACK) app_back();
        } else {
            if (g.set_edit) {
                if (ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_REPEAT) {
                    int dir = 0;
                    if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) dir = 1;
                    else if (ev->button == BTN_UP || ev->button == BTN_LEFT) dir = -1;
                    if (dir) {
                        int step = id == SET_LAUNCHG ? 5 : 10;
                        int delta = dir * step;
                        if (id == SET_BRIGHT) {
                            if (g.power_save) { app_toast("POWER SAVE ON"); return; }
                            g.set_brightness += delta;
                            if (g.set_brightness < 10) g.set_brightness = 10;
                            if (g.set_brightness > 100) g.set_brightness = 100;
                            app_apply_lighting();
                        } else if (id == SET_LEDBR) {
                            if (g.power_save) { app_toast("POWER SAVE ON"); return; }
                            g.set_ledbright += delta;
                            if (g.set_ledbright < 0) g.set_ledbright = 0;
                            if (g.set_ledbright > 100) g.set_ledbright = 100;
                            app_apply_lighting();
                        } else if (id == SET_LAUNCHG) {
                            g.perf_trig_g100 += delta;
                            if (g.perf_trig_g100 < 5) g.perf_trig_g100 = 5;
                            if (g.perf_trig_g100 > 50) g.perf_trig_g100 = 50;
                        }
                        return;
                    }
                    if (ev->button == BTN_PUSH) {
                        g.set_edit = false;
                        app_apply_lighting();
                        app_save_settings();
                        app_toast("SETTING SAVED");
                        return;
                    }
                    if (ev->button == BTN_BACK) {
                        g.set_edit = false;
                        if (id == SET_BRIGHT) g.set_brightness = g.set_edit_old;
                        else if (id == SET_LEDBR) g.set_ledbright = g.set_edit_old;
                        else if (id == SET_LAUNCHG) g.perf_trig_g100 = g.set_edit_old;
                        app_apply_lighting();
                        app_toast("EDIT CANCELLED");
                        return;
                    }
                }
                return;
            }
            if (lr && (id == SET_BRIGHT || id == SET_LEDBR || id == SET_LAUNCHG)) {
                if (g.power_save && (id == SET_BRIGHT || id == SET_LEDBR)) {
                    app_toast("POWER SAVE ON");
                    return;
                }
                int step = id == SET_LAUNCHG ? 5 : 10;
                int delta = lr * step;
                if (id == SET_BRIGHT) {
                    g.set_brightness += delta;
                    if (g.set_brightness < 10) g.set_brightness = 10;
                    if (g.set_brightness > 100) g.set_brightness = 100;
                    app_apply_lighting();
                } else if (id == SET_LEDBR) {
                    g.set_ledbright += delta;
                    if (g.set_ledbright < 0) g.set_ledbright = 0;
                    if (g.set_ledbright > 100) g.set_ledbright = 100;
                    app_apply_lighting();
                } else {
                    g.perf_trig_g100 += delta;
                    if (g.perf_trig_g100 < 5) g.perf_trig_g100 = 5;
                    if (g.perf_trig_g100 > 50) g.perf_trig_g100 = 50;
                }
                app_save_settings();
                return;
            }
            if (d) {
                g.sel = (g.sel + d + len) % len;
                settings_save_sel();
                return;
            }
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) {
                if (g.settings_cat == SET_CAT_ROOT && g.sel >= 3) {
                    settings_save_sel();
                    int cat = g.sel - 2;   /* root 3..7 -> category 1..5 */
                    g.settings_cat = cat;
                    int clen = settings_page_len();
                    int cs = g.settings_cat_sel[cat - 1];
                    if (cs < 0 || cs >= clen) cs = 0;
                    g.sel = cs;
                    g.set_edit = false;
                    return;
                }
                settings_save_sel();
                if (id == SET_ACCOUNT) {
                    app_go(SC_ACCOUNT, 1);
                    return;
                }
                if (id == SET_PS) {
                    app_set_power_save(!g.power_save, true);
                    app_toast(g.power_save ? "POWER SAVE ON" : "POWER SAVE OFF");
                    return;
                }
                if (id == SET_BRIGHT || id == SET_LEDBR || id == SET_LAUNCHG) {
                    if (g.power_save && (id == SET_BRIGHT || id == SET_LEDBR)) {
                        app_toast("POWER SAVE ON");
                        return;
                    }
                    g.set_edit = true;
                    g.set_edit_old = id == SET_BRIGHT ? g.set_brightness :
                        (id == SET_LEDBR ? g.set_ledbright : g.perf_trig_g100);
                    app_toast(id == SET_BRIGHT ? "BRIGHTNESS - ROTATE ADJUST" :
                              id == SET_LEDBR ? "LED BRIGHT - ROTATE ADJUST" : "LAUNCH G - ROTATE ADJUST");
                    return;
                }
                if (id == SET_AUDIOOUT) {
                    g.audio_out = g.audio_out ? 0 : 1;
                    buzzer_set_output_mode(g.audio_out ? BUZZER_OUT_SPEAKER : BUZZER_OUT_HEADPHONE);
                    app_toast(g.audio_out ? "SPEAKER" : "HEADPHONE");
                }
                else if (id == SET_THEME) { g.theme_light = !g.theme_light; theme_set(g.theme_light); }
                else if (id == SET_WIFI) {
                    if (g.power_save) app_toast("POWER SAVE ON");
                    else app_go(SC_WIFI_SETUP, 1);
                }
                else if (id == SET_BT) {
                    if (g.power_save) app_toast("POWER SAVE ON");
                    else { g.set_bt = !g.set_bt; btmap_set_enabled(g.set_bt != 0); }
                }
                else if (id == SET_SOUND) app_go(SC_SOUND, 1);
                else if (id == SET_GPS) {
                    g.gps_rate_hz = g.gps_rate_hz == 1 ? 5 : g.gps_rate_hz == 5 ? 10 : g.gps_rate_hz == 10 ? 25 : 1;
                    app_toast(g.gps_rate_hz == 1 ? "GPS 1 HZ" : g.gps_rate_hz == 5 ? "GPS 5 HZ" :
                              g.gps_rate_hz == 10 ? "GPS 10 HZ" : "GPS 25 HZ");
                }
                else if (id == SET_IMUDBG) app_go(SC_IMU_DEBUG, 1);
                else if (id == SET_GPSDBG) app_go(SC_GPS_DEBUG, 1);
                else if (id == SET_CHINAMAP) app_go(SC_LOCATION, 1);
                else if (id == SET_UISTYLE) {
                    g.ui_style = g.ui_style ? 0 : 1;
                    theme_set_style(g.ui_style);
                    theme_set(g.theme_light);
                    gfx_set_font(g.ui_style);
                    app_toast(g.ui_style ? "FORMULA 1 UI" : "PIXEL UI");
                }
                else if (id == SET_BTNDBG) app_go(SC_BTN_DEBUG, 1);
                else if (id == SET_FLASH) app_go(SC_FLASH, 1);
                else if (id == SET_COVER) { cover_test_capture(); app_go(SC_COVER_TEST, 1); }
                else if (id == SET_MEDIACOL) app_go(SC_COLOR_TUNE, 1);
                else if (id == SET_LANG) {
                    g.set_lang = g.set_lang ? 0 : 1;
                    i18n_set_lang(g.set_lang);
                    app_toast(g.set_lang ? "中文界面" : "ENGLISH UI");
                }
                else if (id == SET_RFANT) {
                    g.set_rfant = !g.set_rfant;
                    rf_switch_set(g.set_rfant ? 1 : 0);
                    app_toast(g.set_rfant ? "EXT ANTENNA" : "INT ANTENNA");
                }
                else if (id == SET_4GTEST) {
                    if (g.power_save) {
                        app_toast("POWER SAVE ON");
                    } else if (g.fourg_testing || ml307c_speedtest_running()) {
                        app_toast("4G TESTING...");
                    } else if (!ml307c_online()) {
                        g.fourg_testing = false;
                        g.fourg_test_state = 3;
                        snprintf(g.fourg_test_msg, sizeof g.fourg_test_msg, "4G OFFLINE");
                        app_toast("4G OFFLINE");
                    } else if (ml307c_speedtest_start()) {
                        g.fourg_testing = true;
                        g.fourg_test_state = 1;
                        g.fourg_test_kbps10 = 0;
                        g.fourg_test_ttfb_ms = 0;
                        g.fourg_test_bytes = 0;
                        app_toast("4G TEST STARTED");
                    } else {
                        app_toast("4G TEST BUSY");
                    }
                }
                if (id == SET_AUDIOOUT || id == SET_THEME ||
                    id == SET_BT || id == SET_GPS || id == SET_UISTYLE ||
                    id == SET_LANG || id == SET_RFANT)
                    app_save_settings();
            } else if (ev->button == BTN_BACK) {
                if (g.settings_cat != SET_CAT_ROOT) {
                    g.settings_cat = SET_CAT_ROOT;
                    if (g.settings_sel < 0 || g.settings_sel >= SETTINGS_ROOT_COUNT)
                        g.settings_sel = 0;
                    g.sel = g.settings_sel;
                    g.set_edit = false;
                } else {
                    app_back();
                }
            }
        }
        break;
    }

    case SC_MODE_SELECT:
        if (d) { g.sel = (g.sel + d + 2) % 2; return; }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) app_go(g.sel == 0 ? SC_NEW_TRACK_MARK_START : SC_TRACK_LIST, 1);
        else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_NEW_TRACK_MARK_START:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            if (g.rec_state == 0) {
                if (gps_get()->fix_type < 2) { app_toast("NO GPS 3D FIX"); return; }
                app_rec_reset();
                if (!app_rec_reserve(REC_INITIAL)) { app_toast("REC BUFFER OOM"); return; }
                g.rec_state = 1; g.rec_has_ref = false;
                g.rec_line_ok = false; g.rec_armed = false; g.rec_along_prev = 0;
                g.rec_warm_fixes = 0; g.rec_warm_t0 = g.now;
                g.rec_warm_lat_sum = 0; g.rec_warm_lon_sum = 0; g.rec_warm_pos_n = 0;
                if (g.rec_raw_slot >= 0) race_store_delete(g.rec_raw_slot);
                g.rec_raw_slot = -1;
                if (race_store_begin(-1, "NEW", 0, NULL, NULL, 0)) {
                    g.rec_raw_slot = race_store_current_slot();
                } else {
                    app_toast("RAW STORAGE FULL - LOG ONLY");
                }
                g.rec_laps = 0; g.rec_last_lap = g.rec_best_lap = g.rec_delta = 0;
                g.rec_lap_time = 0;
                g.rec_last_fix_seq = 0; g.rec_prev_fix_us = 0; g.rec_lap_start_us = 0;
                g.rec_lap_samples = 0; g.rec_lap_bad_fix = false;
                app_toast("RECORDING - STABILIZING");
            } else {
                if (g.rec_lap_n == 0) {
                    if (g.rec_n < 20 || g.rec_dist < 20.0f) {
                        app_toast("DRIVE A LAP FIRST"); return;
                    }
                    track_build_geo(&g.sessionTrack, g.rec_pts, g.rec_n,
                                    g.rec_lat0, g.rec_lon0, "NEW", 0);
                    g.sessionTrack_valid = true;
                    rec_capture_lap();
                }
                g.rec_state = 0;
                if (g.rec_raw_slot >= 0) {
                    int n = g.rec_lap_n;
                    float *times = n > 0 ? (float *)heap_caps_calloc((size_t)n, sizeof(float),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
                    float total = 0;
                    if (times) {
                        for (int i = 0; i < n; i++) {
                            times[i] = g.rec_lap_data[i].time;
                            total += times[i];
                        }
                    }
                    race_store_set_active_vehicle((g.sessionVehicle & 0x0F) |
                        (g.sessionTrack.reverse ? VEH_REVERSE_FLAG : 0));
                    race_store_end_newtrack(times ? n : 0, times, total);
                    free(times);
                }
                app_toast("SELECT LAPS TO BUILD");
                app_go(SC_REC_LAP_SELECT, 1);
            }
        } else if (ev->button == BTN_DOWN && g.rec_state == 0 && gps_get()->fix_type < 2) {
            app_go(SC_GPS_DEBUG, 1);     /* jump to GPS debug when there is no 3D fix */
        } else if (ev->button == BTN_BACK) {
            if (g.rec_state == 1) {
                g.rec_state = 0;
                if (race_store_active()) race_store_abort();
                g.rec_raw_slot = -1;
                app_toast("CANCELLED");
            } else app_back();
        }
        break;

    case SC_RACING:
    case SC_RACING_RECORDED:
        screens_handle_racing_common(ev);
        break;

    case SC_LAP_SELECT: {
        if (d && e->nLaps) { g.sel = (g.sel + d + e->nLaps) % e->nLaps; return; }
        if (ev->type != EV_PRESS && ev->type != EV_DOUBLE) return;
        if (ev->type == EV_PRESS && ev->button == BTN_PUSH && e->nLaps &&
            g.sel >= 0 && g.sel < g.lapChecked_cap) {
            g.lapChecked[g.sel] = !g.lapChecked[g.sel];
        }
        else if (ev->type == EV_DOUBLE && ev->button == BTN_PUSH) {   /* 2x push = confirm */
            int nsel = 0; for (int i = 0; i < e->nLaps && i < g.lapChecked_cap; i++) if (g.lapChecked[i]) nsel++;
            if (nsel < 2) { app_toast("PICK AT LEAST 2 LAPS"); return; }
            /* average selected traces -> sessionTrack */
            const int M = 120;
            pt_t acc[120]; memset(acc, 0, sizeof(acc));
            int used = 0;
            for (int li = 0; li < e->nLaps; li++) {
                if (li >= g.lapChecked_cap || !g.lapChecked[li]) continue;
                lap_t *lap = &e->laps[li];
                if (lap->nTrace < 4) continue;
                used++;
                for (int i = 0; i < M; i++) {
                    float f = (float)i / M * lap->nTrace;
                    int i0 = ((int)f) % lap->nTrace;
                    int i1 = (i0 + 1) % lap->nTrace;
                    float tt = f - floorf(f);
                    acc[i].x += lap->trace[i0].x + (lap->trace[i1].x - lap->trace[i0].x) * tt;
                    acc[i].y += lap->trace[i0].y + (lap->trace[i1].y - lap->trace[i0].y) * tt;
                }
            }
            if (used) {
                for (int i = 0; i < M; i++) { acc[i].x /= used; acc[i].y /= used; }
                track_build_from_points(&g.sessionTrack, acc, M, e->track, "NEW", g.sessionVehicle);
            }
            g.sessionTrack_valid = true;
            app_push_confirm("MARK SECTOR\nSPLITS?", "YES", "NO", cb_lapseg_yes, cb_lapseg_no);
        } else if (ev->button == BTN_BACK) app_back();
        break;
    }

    case SC_SECTION_MARKING:
        if (lr || d) {
            int dir = d ? d : lr;
            float step = (ev->type == EV_REPEAT || ev->type == EV_LONG) ? 0.05f : 0.02f;
            g.sec_pos = u_clampf(g.sec_pos + dir * step, 0.01f, 0.99f);
            return;
        }
        if (ev->type != EV_PRESS && ev->type != EV_DOUBLE) return;
        if (ev->type == EV_PRESS && ev->button == BTN_PUSH) {
            if (!isnan(g.sec_cand)) { g.sec_cand = NAN; app_toast("CANDIDATE CLEARED"); }
            else { g.sec_cand = g.sec_pos; app_toast("CANDIDATE SET"); }
        } else if (ev->type == EV_DOUBLE && ev->button == BTN_PUSH) {   /* 2x push = commit */
            if (!isnan(g.sec_cand)) {
                float f = g.sec_cand;
                if (f > g.sec_prev + 0.005f && g.sec_n < MAX_SECTIONS) {
                    g.sec_sections[g.sec_n++] = f; g.sec_prev = f; g.sec_cand = NAN;
                    if (g.sec_prev >= 0.985f) {
                        cb_section_finish_yes();
                        return;
                    }
                    app_toast("SECTION MARKED");
                } else {
                    g.sec_cand = NAN;
                    app_toast("TOO CLOSE - CLEARED");
                    goto section_prompt;
                }
                return;
            }
        section_prompt:;
            {
                bool extra = (g.sec_pos > g.sec_prev + 0.02f && g.sec_pos < 0.97f);
                app_push_confirm(extra ? "CURRENT POS TO END\nAS LAST SECTION?" : "REST OF LAP\nAS LAST SECTION?",
                                 "OK", "BACK", cb_section_finish_yes, NULL);
            }
        } else if (ev->button == BTN_BACK) {
            if (!isnan(g.sec_cand)) { g.sec_cand = NAN; app_toast("CANDIDATE CLEARED"); return; }
            app_back();
        }
        break;

    case SC_VEHICLE_SELECT:
        if (d || lr) {
            int dir = d ? d : lr;
            g.sel = (g.sel + dir + VEH_COUNT) % VEH_COUNT;
            return;
        }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            g.sessionVehicle = g.sel;
            g.sessionTrack.vehicle = g.sel;
            if (g.engine_valid && g.engine.track) g.engine.track->vehicle = g.sel;
            if (s_vehicle_after == VEH_AFTER_NAMING) app_go(SC_TRACK_NAMING, 1);
            else if (s_vehicle_after == VEH_AFTER_RACE) app_go(g.raceTarget, 1);
            else if (s_vehicle_after == VEH_AFTER_SAVE_LOG) {
                int r = screens_race_save_begin(s_save_race_mode);
                if (r == 0) {
                    app_record_race(s_save_race_mode);
                    start_upload_prompt_after_save(true);
                } else if (r < 0) {
                    app_go(SC_RACE_MENU, 1);
                }
            }
            else { rec_make_log(); start_upload_prompt_after_save(false); }
        } else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_TRACK_NAMING:
        if ((d || lr) && g.navail) {
            int dir = d ? d : lr;
            g.sel = (g.sel + dir + g.navail) % g.navail;
            return;
        }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            char name[4] = {g.avail[g.sel], 0, 0, 0};
            track_t *t = &g.sessionTrack;
            strncpy(t->name, name, sizeof(t->name) - 1);
            t->vehicle = g.sessionVehicle;
            t->nsec = g.session_nsec;
            for (int i = 0; i < g.session_nsec; i++) t->sections[i] = g.sessionSections[i];
            t->hasBest = false;
            bool stored = false;
            int slot = tstore_first_free();
            if (slot >= 0) stored = tstore_save(slot, t);
            t->store_slot = stored ? slot : -1;
            /* Only legacy slot-keyed images belong to a slot being reused;
             * UUID-bound images of other tracks must never be cleared here. */
            if (stored) track_img_clear_legacy_slot(slot);
            if (app_tracks_reserve(g.ntracks + 1)) g.tracks[g.ntracks++] = *t;
            app_sort_tracks();
            if (g.ntracks >= g.tracks_cap) app_tracks_reserve(g.ntracks + 1);
            if (g.rec_raw_slot >= 0) {
                if (stored) {
                    race_store_bind_track(g.rec_raw_slot, slot, t->name,
                                          &t->id, &t->rev_id, t->revision);
                    race_store_set_vehicle_slot(g.rec_raw_slot,
                        (g.sessionVehicle & 0x0F) | (t->reverse ? VEH_REVERSE_FLAG : 0));
                } else {
                    race_store_delete(g.rec_raw_slot);
                }
                g.rec_raw_slot = -1;
            }
            app_toast(stored ? "TRACK SAVED" : "SAVED TO RAM ONLY");
            g.sessionTrack_valid = false;
            g.session_nsec = 0;
            if (g.rec_lap_n > 0 && rec_selected_count() > 0) {
                char q[64];
                int v = g.sessionVehicle & 0x0F;
                snprintf(q, sizeof q, "KEEP RACE LOG?\nVEHICLE: %s",
                         v < VEH_COUNT ? VEH_NAMES[v] : "?");
                app_push_confirm(q, "YES", "NO",
                                 cb_keep_log_yes, cb_keep_log_no);
            } else {
                app_go_home_to(0);
            }
        } else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_REC_LAP_SELECT: {
        int total = g.rec_lap_n + 1;
        if (d) { g.rec_sel_cursor = (g.rec_sel_cursor + d + total) % total; return; }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            if (g.rec_sel_cursor < g.rec_lap_n) {
                if (!g.rec_lap_data[g.rec_sel_cursor].valid) {
                    app_toast("NO FIX - LAP NOT SELECTABLE");
                    return;
                }
                rec_lap_toggle(g.rec_sel_cursor);
            } else {
                if (rec_selected_count() == 0) { app_toast("SELECT AT LEAST 1 LAP"); return; }
                app_push_confirm("BUILD TRACK FROM SELECTED LAPS?", "BUILD", "CANCEL",
                                 cb_build_fused_track, NULL);
            }
        } else if (ev->button == BTN_BACK) app_back();
        break;
    }

    case SC_REC_PREVIEW:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            app_push_confirm("CONFIRM FUSED TRACK?", "CONFIRM", "REDO",
                             cb_confirm_fused_track, NULL);
        } else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_TRACK_LIST:
        if ((d || lr) && g.ntracks) { track_grid_move(&g.cursor, g.ntracks, d, lr); return; }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            if (!g.ntracks) return;
            track_t *t = &g.tracks[g.cursor];
            engine_init(e, t, true, &g.imu);
            g.engine_valid = true;
            g.raceTarget = SC_RACING_RECORDED;
            g.raceBack = t->geo ? SC_TRACK_START : SC_TRACK_LIST;
            s_track_edit_from_menu = false;
            g.sessionVehicle = vehicle_of(t->vehicle);
            if (g.sessionVehicle >= VEH_COUNT) g.sessionVehicle = 0;
            if (t->geo) app_go(SC_TRACK_START, 1);
            else open_vehicle_select(VEH_AFTER_RACE);
        } else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_TRACK_DETAIL:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) app_go(SC_TRACK_START, 1);
        else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_TRACK_START: {
        if (ev->type == EV_PRESS && ev->button == BTN_BACK) {
            if (s_start_edit) {
                s_start_edit = false;
                if (s_edit_field == 0) g.start_f = s_edit_old_f;
                else if (s_edit_field == 1) s_edit_width = s_edit_old_width;
                else if (s_edit_field == 2) s_edit_offset = s_edit_old_offset;
                else if (s_edit_field == 3) s_edit_reverse = s_edit_old_reverse;
                app_toast("EDIT CANCELLED");
                return;
            }
            app_back();
            return;
        }
        if (s_start_edit) {
            if (ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_REPEAT) {
                int dir = 0;
                if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) dir = 1;
                else if (ev->button == BTN_UP || ev->button == BTN_LEFT) dir = -1;
                if (dir) {
                    if (s_edit_field == 0) {
                        g.start_f = fmodf(g.start_f + dir * 0.002f + 1.0f, 1.0f);
                    } else if (s_edit_field == 1) {
                        s_edit_width += dir * 0.5f;
                        if (s_edit_width < 1.0f) s_edit_width = 1.0f;
                        if (s_edit_width > 50.0f) s_edit_width = 50.0f;
                    } else if (s_edit_field == 2) {
                        s_edit_offset += dir * 0.5f;
                        if (s_edit_offset < -20.0f) s_edit_offset = -20.0f;
                        if (s_edit_offset > 20.0f) s_edit_offset = 20.0f;
                    } else if (s_edit_field == 3) {
                        s_edit_reverse = (dir > 0);   /* down = CCW, up = CW */
                    }
                    return;
                }
                if (ev->type == EV_PRESS && (ev->button == BTN_PUSH || ev->button == BTN_OK)) {
                    s_start_edit = false;
                    app_toast("FIELD SET");
                    return;
                }
            }
            return;
        }
        if (d || lr) {
            int dir = d ? d : lr;
            s_edit_field = (s_edit_field + dir + TRACK_START_ITEMS) % TRACK_START_ITEMS;
            return;
        }
        if (ev->type != EV_PRESS) return;
        if (ev->button != BTN_PUSH && ev->button != BTN_OK) return;
        if (s_edit_field < 4) {
            s_start_edit = true;
            s_edit_old_f = g.start_f;
            s_edit_old_width = s_edit_width;
            s_edit_old_offset = s_edit_offset;
            s_edit_old_reverse = s_edit_reverse;
            app_toast("ROTATE ADJUST");
            return;
        }
        if (s_edit_field == 4) {   /* SYNC SAT */
            if (g.engine.track) track_sat_request_track(g.engine.track);
            return;
        }
        if (s_edit_field == 5) {   /* UPLOAD TRACK (single saved track) */
            if (!g.engine.track) { app_toast("NO TRACK"); return; }
            if (!track_start_fields_saved(g.engine.track)) {
                app_toast("SAVE FIRST");
                return;
            }
            cloud_sync_track_upload_request(g.engine.track);
            return;
        }
        track_t *t = g.engine.track;
        if (t) {
            t->start_width = s_edit_width;
            t->start_offset = s_edit_offset;
            t->reverse = s_edit_reverse ? 1 : 0;
            if (t->geo && t->nscale > 0) {
                pt_t q = track_point_at(t, g.start_f);
                pt_t a = track_point_at(t, g.start_f - 0.004f);
                pt_t b = track_point_at(t, g.start_f + 0.004f);
                float h = atan2f(b.y - a.y, b.x - a.x);
                if (t->reverse) h += (float)M_PI;
                float offn = s_edit_offset * t->nscale;
                q.x += sinf(h) * offn;
                q.y += -cosf(h) * offn;
                geo_ref_t r = { t->glat0, t->glon0 };
                double lat, lon;
                geo_from_meters(&r, (q.x - t->nox) / t->nscale,
                                (q.y - t->noy) / t->nscale, &lat, &lon);
                t->line_lat = lat;
                t->line_lon = lon;
                t->line_hdg = h;
            }
            int old_slot = t->store_slot;
            bool committed = false;
            if (old_slot >= 0) {
                int commit_slot = old_slot;
                committed = tstore_commit(&commit_slot, t);
                if (committed) t->store_slot = commit_slot;
            }
            for (int j = 0; j < g.ntracks; j++) {
                if (g.tracks[j].store_slot == old_slot ||
                    (!rb_uuid_is_zero(&t->id) && rb_uuid_equal(&g.tracks[j].id, &t->id)))
                    g.tracks[j] = *t;
            }
            if (g.engine_valid && g.engine.track &&
                (g.engine.track->store_slot == old_slot ||
                 (!rb_uuid_is_zero(&t->id) && rb_uuid_equal(&g.engine.track->id, &t->id))))
                *g.engine.track = *t;
            app_toast((old_slot < 0 || committed) ? "TRACK SETTINGS SAVED"
                                                  : "TRACK SAVE FAILED");
        }
        if (s_track_edit_from_menu) app_back();
        else open_vehicle_select(VEH_AFTER_RACE);
        break;
    }

    case SC_HISTORY:
        if (!g.entered) {
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) g.entered = true;
            else if (ev->button == BTN_BACK) app_back();
        } else {
            int nav = d ? d : lr;
            if (nav && g.nlog) { g.hist_sel = (g.hist_sel + nav + g.nlog) % g.nlog; return; }
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH && g.nlog) { g.hist_rec = g.nlog - 1 - g.hist_sel; app_go(SC_HISTORY_DETAIL, 1); }
            else if (ev->button == BTN_BACK) app_back();
        }
        break;

    case SC_HISTORY_DETAIL: {
        if (s_hist_analysis) {
            if (ev->type == EV_PRESS && ev->button == BTN_BACK) {
                s_hist_analysis = false;
                return;
            }
            int nav = d ? d : lr;
            if (nav && g.hist_rec >= 0 && g.hist_rec < g.nlog) {
                int n = g.log[g.hist_rec].lapCount;
                if (n) {
                    g.sel = (g.sel + nav + n) % n;
                    history_sync_selection(&g.log[g.hist_rec], true);
                }
            }
            return;
        }
        if (s_hist_loading) {
            if (ev->type == EV_PRESS && ev->button == BTN_BACK) app_back();
            return;
        }
        if (ev->type == EV_PRESS && ev->button == BTN_BACK) { app_back(); return; }
        if (ev->type == EV_DOUBLE && (ev->button == BTN_PUSH || ev->button == BTN_OK)) {
            if (g.hist_rec < 0 || g.hist_rec >= g.nlog) return;
            histrec_t *hr = &g.log[g.hist_rec];
            if (!s_hist_prev_raw) { app_toast("NO RAW TRACE - RE-RACE"); return; }
            if (!hist_analysis_ready(hr)) { app_toast("NO SPEED DATA"); return; }
            s_hist_analysis = true;
            return;
        }
        if (ev->type == EV_LONG && (ev->button == BTN_PUSH || ev->button == BTN_OK)) {
            if (g.hist_rec < 0 || g.hist_rec >= g.nlog) return;
            histrec_t *hr = &g.log[g.hist_rec];
            if (hr->raw_slot < 0 || rb_uuid_is_zero(&hr->session_id)) {
                app_toast("NO RAW SESSION");
                return;
            }
            if (cloud_sync_session_state(&hr->session_id) == CLOUD_ST_UPLOADED) {
                cloud_sync_request_state();
                app_toast("CLOUD: UPLOADED");
                return;
            }
            s_hist_upload_id = hr->session_id;
            char prompt[192];
            cloud_sync_prompt_text(&hr->session_id, prompt, sizeof prompt);
            app_push_confirm(prompt, "YES", "NO", cb_history_upload_yes, NULL);
            return;
        }
        if (d && g.hist_rec >= 0 && g.hist_rec < g.nlog) {
            int n = g.log[g.hist_rec].lapCount;
            if (n) {
                g.sel = (g.sel + d + n) % n;
                history_sync_selection(&g.log[g.hist_rec], false);
            }
            return;
        }
        /* Single PUSH is intentionally a no-op (no mask toggle); wait for
         * EV_DOUBLE to open analysis or EV_LONG to upload/refresh. */
        break;
    }

    case SC_FLASH:
        if (ev->type == EV_PRESS && ev->button == BTN_BACK) app_back();
        break;

    case SC_COVER_TEST:
        if (ev->type == EV_PRESS && ev->button == BTN_BACK) app_back();
        break;

    case SC_COLOR_TUNE:
        if (!s_color_edit) {
            if (d) { g.sel = (g.sel + d + 2) % 2; return; }
            if (ev->type != EV_PRESS) return;
            if (ev->button == BTN_PUSH) {
                s_color_edit = true;
                app_toast("ROTATE ADJUST");
            } else if (ev->button == BTN_BACK) {
                app_save_settings();
                app_back();
            }
            break;
        }
        if (ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_REPEAT) {
            int dir = 0;
            if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) dir = 1;
            else if (ev->button == BTN_UP || ev->button == BTN_LEFT) dir = -1;
            if (dir) {
                int step = dir * 5;
                if (g.sel == 0) {
                    g.media_black_pct += step;
                    if (g.media_black_pct < 0) g.media_black_pct = 0;
                    if (g.media_black_pct > 100) g.media_black_pct = 100;
                } else {
                    g.media_near_black += step;
                    if (g.media_near_black < 0) g.media_near_black = 0;
                    if (g.media_near_black > 100) g.media_near_black = 100;
                }
                btmap_set_color_tuning(g.media_near_black, g.media_black_pct);
                return;
            }
            if (ev->type == EV_PRESS && ev->button == BTN_PUSH) {
                s_color_edit = false;
                app_save_settings();
                app_toast("COLOR SAVED");
                return;
            }
            if (ev->type == EV_PRESS && ev->button == BTN_BACK) {
                s_color_edit = false;
                g.media_black_pct = s_color_old_black;
                g.media_near_black = s_color_old_near;
                btmap_set_color_tuning(g.media_near_black, g.media_black_pct);
                app_toast("EDIT CANCELLED");
                return;
            }
        }
        break;

    case SC_BTN_DEBUG:
        if (ev->type == EV_PRESS && ev->button == BTN_BACK) app_back();
        break;

    case SC_GPS_DEBUG:
        if (ev->type == EV_PRESS &&
            (ev->button == BTN_UP || ev->button == BTN_DOWN ||
             ev->button == BTN_LEFT || ev->button == BTN_RIGHT)) {
            g.dbg_page = (g.dbg_page + 1) % 2;   /* rotate switches debug sub-page */
            return;
        }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_BACK) app_back();
        break;

    case SC_LOCATION:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_BACK) app_back();
        break;

    case SC_IMU_DEBUG:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            g.i_ox += g.i_ax; g.i_oy += g.i_ay; g.i_oz += g.i_az;
            g.i_ogx += g.i_gx; g.i_ogy += g.i_gy; g.i_ogz += g.i_gz;
            g.i_gmax = 0;
            app_toast("IMU TARE");
        } else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_ACCOUNT:
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH || ev->button == BTN_OK) {
            cloud_sync_request_register();
            cloud_sync_request_state();
            cloud_sync_request_track_sync(false);
        } else if (ev->button == BTN_BACK) {
            app_back();
        }
        break;

    case SC_SOUND:
        if (s_sound_edit) {
            if (ev->type == EV_PRESS || ev->type == EV_LONG || ev->type == EV_REPEAT) {
                int dir = 0;
                if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) dir = 1;
                else if (ev->button == BTN_UP || ev->button == BTN_LEFT) dir = -1;
                if (dir) {
                    g.set_sound_vol += dir * 10;
                    if (g.set_sound_vol < 0) g.set_sound_vol = 0;
                    if (g.set_sound_vol > 100) g.set_sound_vol = 100;
                    buzzer_set_volume(g.set_sound_vol);
                    if (g.set_sound_vol > 0 && !music_is_playing())
                        buzzer_play_id(SND_CONFIRM);
                    return;
                }
                if (ev->type == EV_PRESS && ev->button == BTN_PUSH) {
                    s_sound_edit = false;
                    app_save_settings();
                    app_toast("SETTING SAVED");
                    return;
                }
                if (ev->type == EV_PRESS && ev->button == BTN_BACK) {
                    s_sound_edit = false;
                    g.set_sound_vol = s_sound_old;
                    buzzer_set_volume(g.set_sound_vol);
                    app_toast("EDIT CANCELLED");
                    return;
                }
            }
            return;
        }
        if (lr) {
            if (g.sel == 0) {
                g.set_sound_vol += lr * 10;
                if (g.set_sound_vol < 0) g.set_sound_vol = 0;
                if (g.set_sound_vol > 100) g.set_sound_vol = 100;
                buzzer_set_volume(g.set_sound_vol);
                if (g.set_sound_vol > 0 && !music_is_playing())
                    buzzer_play_id(SND_CONFIRM);
                app_save_settings();
            }
            return;
        }
        if (d) { g.sel = (g.sel + d + 7) % 7; return; }
        if (ev->type != EV_PRESS) return;
        if (ev->button == BTN_PUSH) {
            if (g.sel == 6) {
                if (music_is_playing()) {
                    music_stop();
                } else if (!music_available()) {
                    app_toast("NO SONG");
                } else if (g.set_sound_vol <= 0) {
                    app_toast("VOLUME 0");
                } else if (!music_play()) {
                    const char *e = music_error();
                    if (e && !strcmp(e, "mic test busy")) app_toast("MIC TEST BUSY");
                    else if (e && !strcmp(e, "volume 0")) app_toast("VOLUME 0");
                    else app_toast("PLAY FAIL");
                }
                return;
            }
            if (g.sel == 5) {
                if (!audio_mic_test_start(AUDIO_MIC_TEST_SEC))
                    app_toast("MIC TEST BUSY");
                return;
            }
            if (g.sel == 4) {
                buzzer_play_id(SND_MAX_DUDUDU);
                app_toast("MAX DUDUDU");
                return;
            }
            if (g.sel == 0) {
                s_sound_old = g.set_sound_vol;
                s_sound_edit = true;
                app_toast("ROTATE VOLUME");
                return;
            } else if (g.sel == 1) {
                g.set_snd_confirm = !g.set_snd_confirm;
                if (g.set_snd_confirm) buzzer_play_id(SND_CONFIRM);
            } else if (g.sel == 2) {
                g.set_snd_calib = !g.set_snd_calib;
                if (g.set_snd_calib) buzzer_play_id(SND_CALIB);
            } else {
                g.set_snd_fix = !g.set_snd_fix;
                if (g.set_snd_fix) buzzer_play_id(SND_FIX);
            }
            app_save_settings();
        } else if (ev->button == BTN_BACK) app_back();
        break;

    case SC_IMU_CALIB:
        if (ev->type != EV_PRESS && ev->type != EV_DOUBLE) return;
        if (ev->type == EV_PRESS && ev->button == BTN_PUSH) {
            if (!g.imu_stable || g.imu_ns < 8) {
                app_toast("HOLD STILL");
                break;
            }
            imu6_t m = {0, 0, 0, 0, 0, 0};
            int n2 = g.imu_ns;
            for (int i = 0; i < n2; i++) {
                m.ax += g.imu_samples[i].ax; m.ay += g.imu_samples[i].ay; m.az += g.imu_samples[i].az;
                m.gx += g.imu_samples[i].gx; m.gy += g.imu_samples[i].gy; m.gz += g.imu_samples[i].gz;
            }
            m.ax /= n2; m.ay /= n2; m.az /= n2; m.gx /= n2; m.gy /= n2; m.gz /= n2;
            app_apply_imu_reference(&m);
            g.i_gmax = 0;
            g.imu_phase = 1; g.imu_doneTimer = 0.8f; g.imu_progress = IMU_CALIB_MS;
            app_boot_cal_complete("push");
            app_toast("IMU CALIBRATED");
            if (g.set_snd_calib) buzzer_play_id(SND_CALIB);
        } else if (ev->type == EV_DOUBLE && ev->button == BTN_PUSH) {   /* 2x push = resample */
            g.imu_ns = 0; g.imu_progress = 0; g.imu_phase = 0; g.imu_stable = false;
            imu_win_reset();
            mpu_clear_calibration(&g.imu);
            app_toast("RESAMPLING");
        } else if (ev->button == BTN_BACK) {
            app_boot_cal_skip(BTN_BACK, "back_key");
            app_toast("IMU SKIPPED");
            app_go_home_to(0);
        }
        break;

    default: break;
    }
}

/* racing panel switching shared by RACING and RACING_RECORDED.
 * Rotary encoder UP/DOWN switches panels; LEFT/RIGHT kept as HOME+rotate compat. */
void screens_handle_racing_common(const event_t *ev) {
    if (ev->type != EV_PRESS && ev->type != EV_LONG && ev->type != EV_REPEAT) return;
    int dir = 0;
    if (ev->button == BTN_UP || ev->button == BTN_LEFT) dir = -1;
    else if (ev->button == BTN_DOWN || ev->button == BTN_RIGHT) dir = 1;
    if (dir) g.panel = (g.panel + dir + 4) % 4;
}

/* ================= chrome ================= */
#ifdef ROW_DEBUG
void screens_dbg_upload_prompt(void) {
    start_upload_prompt_after_save(true);
}
#endif

void screens_dbg_ui(char *out, int cap) {
    if (!out || cap <= 0) return;
    snprintf(out, cap,
             "home=%d sel=%d cursor=%d entered=%d set_edit=%d snd_edit=%d col_edit=%d "
             "start_edit=%d start_fld=%d start_f=%.3f w=%.1f off=%.1f rev=%d "
             "perf_mode=%d perf_msel=%d entered=%d "
             "lyr_menu=%d lyr_sel=%d lyr_edit=%d lyr_ofs=%d panel=%d row_panel=%d "
             "row_rec_sel=%d row_rec_page=%d gps_page=%d vol=%d mblack=%d mnear=%d "
             "bright=%d ledbr=%d trig=%d rf=%d perf_rec=%d sec_pos=%.2f confirm=%d",
             g.homeIndex, g.sel, g.cursor, g.entered, g.set_edit, s_sound_edit,
             s_color_edit, s_start_edit, s_edit_field, (double)g.start_f,
             (double)s_edit_width, (double)s_edit_offset, s_edit_reverse ? 1 : 0,
             g.perf_mode, g.perf_mode_sel, g.entered,
             s_lyr_menu ? 1 : 0, s_lyr_menu_sel, s_lyr_edit ? 1 : 0,
             btmap_media_lyric_offset(),
             g.panel, g.row_panel, g.row_rec_sel, g.row_rec_page, g.dbg_page,
             g.set_sound_vol, g.media_black_pct, g.media_near_black,
             g.set_brightness, g.set_ledbright, g.perf_trig_g100,
             rf_switch_get(), g.perf_rec_n, (double)g.sec_pos, g.confirm_sel);
}

void screens_dbg_map(char *out, int cap) {
    uint32_t h = 2166136261u;
    if (s_map.track) {
        const uint8_t *p = (const uint8_t *)s_map.track->points;
        for (int i = 0; i < (int)(sizeof(pt_t) * TRK_N); i++) h = (h ^ p[i]) * 16777619u;
    }
    snprintf(out, cap,
             "map ready=%d vx=%d vy=%d vw=%d vh=%d scale=%.4f ox=%.2f oy=%.2f has=%d "
             "track=%p N=%d cur=%d pts=%08lx",
             s_map_ready, s_map.vx, s_map.vy, s_map.vw, s_map.vh,
             (double)s_map.scale, (double)s_map.ox, (double)s_map.oy, s_map.has,
             (const void *)s_map.track, s_map.track ? s_map.track->N : -1, (int)g.cur,
             (unsigned long)h);
}

void screens_chrome(void) {
    char b[80];
    g.statusColor = PAL.dim;
    for (int i = 0; i < LED_COUNT; i++) g.leds[i] = 0;
    switch (g.cur) {
    case SC_HOME: g.status[0] = 0; break;   /* full-page home has no status pill */
    case SC_SPORTS_MENU: case SC_ROWING_MENU: case SC_ROWING_TRAIN:
    case SC_ROWING_RECORDS: case SC_ROWING_RECORD_DETAIL:
        row_ui_chrome(g.status, sizeof g.status, &g.statusColor);
        break;
    case SC_RACE_MENU: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "比赛菜单" : "RACE MENU"); break;
    case SC_NAV_MENU: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "导航菜单" : "NAVIGATION MENU"); break;
    case SC_PERF_RECORDS:
        snprintf(g.status, sizeof g.status, "PERF RECORDS - %d", g.perf_rec_n);
        break;
    case SC_PERF_RECORD_DETAIL:
        snprintf(g.status, sizeof g.status, "PERF RECORD DETAIL");
        break;
    case SC_PERF: {
        char mode[24];
        if (g.perf_mode == 0) strcpy(mode, "0-100");
        else if (g.perf_mode == 1) strcpy(mode, "100-0");
        else snprintf(mode, sizeof mode, "%d-%d", g.perf_speed_a, g.perf_speed_b);
        snprintf(g.status, sizeof g.status, "PERF %s  %s", mode,
                 g.perf_state == 0 ? "READY" : g.perf_state == 1 ? "ARMED" : g.perf_state == 2 ? "RUNNING" : "DONE");
        break;
    }
    case SC_NAV:
        snprintf(g.status, sizeof g.status, "LOCATION  %.0f KM/H  %s  %s",
                 gps_get()->speed_kmh, netcfg_connected() ? "WIFI" : "NO WIFI",
                 nav_status() == 1 ? "MAP OK" : "MAP...");
        break;
    case SC_PHONE:
        snprintf(g.status, sizeof g.status, "PHONE  %s  FRAMES %d", btmap_state(), btmap_frames());
        g.statusColor = btmap_connected() ? PAL.green : PAL.dim;
        break;
    case SC_MEDIA:
        snprintf(g.status, sizeof g.status, "MEDIA  %s  %s", btmap_state(),
                 btmap_media_playing() ? "PLAYING" : "PAUSED");
        g.statusColor = btmap_subscribed() ? PAL.green : PAL.dim;
        break;
    case SC_WIFI_SETUP: {
        char st[48]; netcfg_status(st, sizeof st);
        snprintf(g.status, sizeof g.status, "WIFI  %s", st);
        g.statusColor = netcfg_connected() ? PAL.green : PAL.yellow;
        break;
    }
    case SC_TRACK_EDIT:
        if (cloud_sync_track_sync_busy()) {
            snprintf(g.status, sizeof g.status,
                     i18n_is_zh() ? "赛道编辑 - 同步中" : "TRACK EDIT - SYNCING");
            g.statusColor = PAL.yellow;
        } else if (g.sel == 0) {
            snprintf(g.status, sizeof g.status,
                     i18n_is_zh() ? "赛道编辑 - 同步云端" : "TRACK EDIT - CLOUD SYNC");
            g.statusColor = PAL.cyan;
        } else {
            snprintf(g.status, sizeof g.status,
                     i18n_is_zh() ? (g.entered ? "赛道编辑 - 编辑中" : "赛道编辑 - 按下编辑")
                                  : (g.entered ? "TRACK EDIT - EDITING" : "TRACK EDIT - PUSH TO EDIT"));
        }
        break;
    case SC_SETTINGS: snprintf(g.status, sizeof g.status, i18n_is_zh() ? (g.entered ? "设置 - 调整" : "设置 - 按下进入") : (g.entered ? "SETTINGS - ADJUST" : "SETTINGS - PUSH TO ENTER")); break;
    case SC_FLASH: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "闪存分布" : "FLASH MAP"); break;
    case SC_COVER_TEST: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "静态封面测试" : "STATIC COVER TEST"); break;
    case SC_COLOR_TUNE: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "媒体颜色调整" : "MEDIA COLOR TUNING"); break;
    case SC_MODE_SELECT: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "模式选择" : "MODE SELECT"); break;
    case SC_REC_LAP_SELECT:
        snprintf(g.status, sizeof g.status, "SELECT %d LAPS", rec_selected_count());
        g.statusColor = PAL.cyan; break;
    case SC_REC_PREVIEW:
        snprintf(g.status, sizeof g.status, "FUSED TRACK PREVIEW");
        g.statusColor = PAL.cyan; break;
    case SC_NEW_TRACK_MARK_START:
        if (g.rec_state == 1) {
            char tb[24]; u_fmt_time(tb, sizeof tb, g.rec_lap_time);
            if (!g.rec_line_ok)
                snprintf(g.status, sizeof g.status, "REC STABILIZING  %d/%d  %.0f M",
                         g.rec_warm_fixes, REC_START_WARMUP_FIXES, g.rec_dist);
            else
                snprintf(g.status, sizeof g.status, "REC LAP %d  %s  %.0f M",
                         g.rec_laps + 1, tb, g.rec_dist);
        } else snprintf(g.status, sizeof g.status, gps_get()->fix_type >= 2 ? "NEW TRACK - PUSH AT START" : "NEW TRACK - WAIT 3D FIX");
        break;
    case SC_RACING:
    case SC_RACING_RECORDED: {
        engine_t *e = &g.engine;
        u_fmt_time(b, sizeof b, e->elapsed);
        snprintf(g.status, sizeof g.status, "%s %d/4   %s %d   %s",
                 i18n_tr(RACE_PANELS[g.panel]), g.panel + 1,
                 i18n_tr(e->outlap_pending ? "OUTLAP" : "LAP"), e->lap, b);
        for (int i = 0; i < LED_COUNT; i++) g.leds[i] = e->leds[i];
        break;
    }
    case SC_LAP_SELECT: { int n = 0; for (int i = 0; i < g.engine.nLaps && i < g.lapChecked_cap; i++) if (g.lapChecked[i]) n++; snprintf(g.status, sizeof g.status, i18n_is_zh() ? "选择圈 - 已选 %d" : "SELECT LAPS - %d PICKED", n); break; }
    case SC_SECTION_MARKING: snprintf(g.status, sizeof g.status, "SECTION %d - %d%%", g.sec_n + 1, (int)(g.sec_pos * 100)); break;
    case SC_VEHICLE_SELECT: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "车辆 - %s" : "VEHICLE - %s", VEH_NAMES[g.sel]); break;
    case SC_TRACK_NAMING: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "命名赛道" : "NAME TRACK"); break;
    case SC_TRACK_LIST: snprintf(g.status, sizeof g.status, i18n_is_zh() ? "赛道列表 - %d" : "TRACK LIST - %d", g.ntracks); break;
    case SC_HISTORY: snprintf(g.status, sizeof g.status, i18n_is_zh() ? (g.entered ? "历史 - 浏览" : "历史 - 按下进入") : (g.entered ? "HISTORY - BROWSE" : "HISTORY - PUSH TO ENTER")); break;
    case SC_HISTORY_DETAIL:
        snprintf(g.status, sizeof g.status,
                 s_hist_analysis ? (i18n_is_zh() ? "圈速分析" : "LAP ANALYSIS")
                                 : (i18n_is_zh() ? "比赛详情" : "RACE DETAIL"));
        break;
    case SC_IMU_CALIB: snprintf(g.status, sizeof g.status, "IMU CALIB - %s - %d%%", g.imu_phase ? "DONE" : (g.imu_stable ? "STABLE" : "MOVING"), imu_pct());
        g.statusColor = g.imu_stable ? PAL.green : PAL.yellow; break;
    case SC_LOCATION: {
        gps_state_t *gp = gps_get();
        snprintf(g.status, sizeof g.status, "CHINA MAP  FIX %s  SAT %d  HDOP %.1f",
                 gp->fix_type == 2 ? "3D" : (gp->fix_type == 1 ? "2D" : "NO"), gp->sats_used, gp->hdop);
        g.statusColor = gp->fix_type >= 1 ? PAL.green : PAL.orange;
        break;
    }
    case SC_ACCOUNT:
        snprintf(g.status, sizeof g.status, "%s", i18n_is_zh() ? "账户" : "ACCOUNT");
        g.statusColor = PAL.cyan;
        break;
    case SC_SOUND:
        if (music_is_playing()) {
            uint32_t sec = music_position_ms() / 1000u;
            if (i18n_is_zh())
                snprintf(g.status, sizeof g.status, "声音 歌曲 %lu%% %u:%02u",
                         (unsigned long)music_progress_pct(),
                         (unsigned)(sec / 60u), (unsigned)(sec % 60u));
            else
                snprintf(g.status, sizeof g.status, "SOUND SONG %lu%% %u:%02u",
                         (unsigned long)music_progress_pct(),
                         (unsigned)(sec / 60u), (unsigned)(sec % 60u));
            g.statusColor = PAL.yellow;
            break;
        }
        if (i18n_is_zh()) {
            if (g.mic_test_phase == AUDIO_TEST_REC)
                snprintf(g.status, sizeof g.status, "声音 录音测试 录音中 %d%%", g.mic_test_pct);
            else if (g.mic_test_phase == AUDIO_TEST_PLAY)
                snprintf(g.status, sizeof g.status, "声音 录音测试 回放");
            else if (g.mic_test_phase == AUDIO_TEST_DONE)
                snprintf(g.status, sizeof g.status, "声音 录音测试 完成");
            else if (g.mic_test_phase == AUDIO_TEST_FAIL)
                snprintf(g.status, sizeof g.status, "声音 录音测试 失败");
            else
                snprintf(g.status, sizeof g.status, "声音 音量 %d%%  %s", g.set_sound_vol,
                         g.set_sound_vol ? "开" : "静音");
        } else {
            if (g.mic_test_phase == AUDIO_TEST_REC)
                snprintf(g.status, sizeof g.status, "SOUND MIC TEST REC %d%%", g.mic_test_pct);
            else if (g.mic_test_phase == AUDIO_TEST_PLAY)
                snprintf(g.status, sizeof g.status, "SOUND MIC TEST PLAY");
            else if (g.mic_test_phase == AUDIO_TEST_DONE)
                snprintf(g.status, sizeof g.status, "SOUND MIC TEST DONE");
            else if (g.mic_test_phase == AUDIO_TEST_FAIL)
                snprintf(g.status, sizeof g.status, "SOUND MIC TEST FAIL");
            else
                snprintf(g.status, sizeof g.status, "SOUND  VOL %d%%  %s", g.set_sound_vol,
                         g.set_sound_vol ? "ON" : "MUTED");
        }
        g.statusColor = (g.mic_test_phase == AUDIO_TEST_PLAY) ? PAL.yellow
                      : (g.mic_test_phase == AUDIO_TEST_FAIL) ? PAL.red
                      : (g.set_sound_vol ? PAL.green : PAL.dim);
        break;
    case SC_BTN_DEBUG:
        snprintf(g.status, sizeof g.status, i18n_is_zh() ? "按键调试" : "BUTTON DEBUG");
        g.statusColor = PAL.cyan; break;
    case SC_IMU_DEBUG: {
        const char *chip = (mpu6050_chip() == MPU_CHIP_ICM42670) ? "ICM-42670"
                         : "MPU6050";
        if (g.imu_ok) snprintf(g.status, sizeof g.status, "IMU DEBUG  %s OK", chip);
        else if (mpu6050_chip() == MPU_CHIP_ICM42670)
            snprintf(g.status, sizeof g.status, "IMU DEBUG  ICM-42670 NOT FOUND");
        else snprintf(g.status, sizeof g.status, "IMU DEBUG  NOT FOUND");
        g.statusColor = g.imu_ok ? PAL.green : PAL.red;
        break;
    }
    case SC_TRACK_DETAIL:
        snprintf(g.status, sizeof g.status, "TRACK BEST - %s",
                 g.engine.track ? g.engine.track->name : "--");
        break;
    case SC_TRACK_START:
        snprintf(g.status, sizeof g.status, "START LINE  %.1f%%  PUSH SAVE", g.start_f * 100.0f);
        break;
    case SC_GPS_DEBUG: {
        gps_state_t *gp = gps_get();
        if (gp->source == 1)
            snprintf(g.status, sizeof g.status, "GPS I2C  RX %lu  NMEA %lu  PG%d/2 UP-DN",
                     (unsigned long)gp->bytes_rx, (unsigned long)gp->sentences, g.dbg_page + 1);
        else
            snprintf(g.status, sizeof g.status, "GPS UART%d  RX %lu  NMEA %lu  PG%d/2 UP-DN",
                     gp->baud, (unsigned long)gp->bytes_rx, (unsigned long)gp->sentences, g.dbg_page + 1);
        g.statusColor = gp->sentences ? PAL.green : PAL.dim;
        break;
    }
    default: g.status[0] = 0; break;
    }
}
