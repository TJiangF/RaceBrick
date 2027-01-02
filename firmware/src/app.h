/* Application shell + shared state. Mirrors js/app.js. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "sim.h"
#include "map.h"
#include "theme.h"
#include "input.h"
#include "row_store.h"

typedef enum {
    SC_IMU_CALIB, SC_HOME, SC_RACE_MENU, SC_NAV_MENU, SC_TRACK_EDIT, SC_SETTINGS, SC_MODE_SELECT,
    SC_NEW_TRACK_MARK_START, SC_REC_LAP_SELECT, SC_REC_PREVIEW, SC_RACING, SC_RACING_RECORDED, SC_LAP_SELECT, SC_SECTION_MARKING,
    SC_VEHICLE_SELECT, SC_TRACK_NAMING, SC_TRACK_LIST, SC_HISTORY, SC_HISTORY_DETAIL,
    SC_GPS_DEBUG, SC_LOCATION, SC_SOUND, SC_IMU_DEBUG, SC_BTN_DEBUG, SC_FLASH, SC_TRACK_START, SC_TRACK_DETAIL, SC_PERF, SC_PERF_RECORDS, SC_PERF_RECORD_DETAIL, SC_WIFI_SETUP, SC_NAV, SC_PHONE, SC_MEDIA, SC_CONFIRM, SC_COVER_TEST, SC_COLOR_TUNE,
    SC_SPORTS_MENU, SC_ROWING_MENU, SC_ROWING_TRAIN, SC_ROWING_RECORDS, SC_ROWING_RECORD_DETAIL,
    SC_ACCOUNT,
    SC_COUNT
} scid_t;

typedef void (*action_fn)(void);
#define VEH_REVERSE_FLAG 0x100

typedef struct {
    char  trackName[12];
    char  date[20];
    int   mode;                 /* 0 new, 1 recorded */
    float duration;
    int   lapCount;
    float *lapTime;             /* dynamic (PSRAM) */
    int   *lapIndex;            /* dynamic (PSRAM) */
    float bestTime; int bestIndex; bool hasBest;
    int   vehicle;
    int   nsec;
    float sections[MAX_SECTIONS];
    float secBest[MAX_SECTIONS];
    int   secBestLap[MAX_SECTIONS];
    bool  secValid[MAX_SECTIONS];
    pt_t *trace;                /* optional preview (dynamic) */
    int   nTrace;
    int   raw_slot;             /* source raw session slot, -1 if none */
    bool  legacy;               /* summary-only legacy log (no raw samples) */
    int   legacy_index;         /* original legacy local_index, -1 for raw */
    rb_uuid_t session_id;       /* raw session UUID (zero for legacy logs) */
    rb_uuid_t track_id;         /* raw header track UUID (zero for legacy logs) */
} histrec_t;

typedef struct {
    pt_t points[TRK_N];
    float time;
    bool valid;
} reclap_t;

#define PERF_CURVE_POINTS 128

typedef struct {
    uint16_t t_ms;
    int16_t  speed10;    /* km/h * 10 */
    int16_t  g100;       /* forward acceleration * 100 */
} perf_sample_t;

typedef struct {
    uint8_t  mode;       /* 0=0-100, 1=100-0, 2=custom */
    int16_t  speed_a;
    int16_t  speed_b;
    float    seconds;
    float    distance_m;
    uint32_t timestamp;
    char     car[16];
    uint16_t sample_count;
    perf_sample_t samples[PERF_CURVE_POINTS];
} perf_record_t;

typedef struct {
    /* ---- global ---- */
    int homeIndex;                /* 0 SPORTS, 1 NAVIGATION, 2 MEDIA, 3 SETTINGS */
    /* Settings 4G speed test result (item 20 after POWER SAVE shift) */
    bool fourg_testing;
    int fourg_test_state;         /* 0 none, 1 running, 2 ok, 3 fail */
    int fourg_test_kbps10;        /* KB/s * 10 */
    int fourg_test_ttfb_ms;
    int fourg_test_total_ms;
    int fourg_test_bytes;
    int fourg_test_csq;
    char fourg_test_msg[48];
    /* SOUND > MIC TEST workflow state (updated from audio engine) */
    int mic_test_phase;           /* 0 idle, 1 rec, 2 play, 3 done, 4 fail */
    int mic_test_pct;             /* 0..100 (5% steps) */
    scid_t back[16]; int back_n;
    int settings_sel;             /* remembered root category selection (0..6) */
    int settings_cat;             /* 0=root, 1=DISPLAY, 2=CONNECTIVITY, 3=AUDIO, 4=DRIVE, 5=DEBUG */
    int settings_cat_sel[5];      /* remembered selection per category subpage */
    track_t *tracks; int ntracks; int tracks_cap;   /* PSRAM-backed dynamic */
    histrec_t *log; int nlog;   /* PSRAM dynamic derived race logs */
    engine_t engine; bool engine_valid;
    gnss_t gnss;
    mpu_t imu;
    int theme_light;
    int ui_style;                 /* 0 = pixel, 1 = Formula 1 */
    int set_lang;                 /* 0 = English, 1 = Chinese */
    scid_t raceTarget, raceBack;
    track_t sessionTrack; bool sessionTrack_valid;
    float sessionSections[MAX_SECTIONS]; int session_nsec;
    int sessionVehicle;
    float simSpeed;

    /* ---- navigation ---- */
    scid_t cur;
    bool overlay_active;
    scid_t overlay;
    int dir;

    /* ---- chrome ---- */
    char status[80];
    uint16_t statusColor;
    int leds[LED_COUNT];
    char toastMsg[48]; float toastT;

    /* ---- per-screen scratch ---- */
    int sel, cursor, entered;
    int set_brightness, set_ledbright; bool set_wifi, set_bt;
    bool power_save;           /* Settings 0: radios off, 30% backlight, 10% LED, 10Hz */
    int set_rfant;             /* RF antenna: 0 = internal, 1 = external (NVS rfant) */
    bool set_edit; int set_edit_old;   /* Settings value editing (left/right) */
    int set_sound_vol; bool set_snd_confirm, set_snd_calib, set_snd_fix;
    int audio_out;             /* 0 = HEADPHONE (default), 1 = SPEAKER (NVS outmode) */
    int gps_rate_hz;           /* GPS output rate: 1 / 5 / 10 / 25 Hz */
    int media_black_pct;       /* black-majority threshold, 0..100 */
    int media_near_black;      /* near-black luma cutoff, 0..100 */
    int nav_mode;              /* nav style: 0=road 1=satellite 2=blend */
    int nav_sat;               /* blend satellite opacity 0..100 */
    int nav_zoom;              /* zoom level index (2 = 1x, last = country) */
    int nav_full;              /* 1 = fullscreen map (320x240) */
    int nav_menu;              /* 0 closed, 1 main menu, 2 style menu */
    int nav_sel;

    /* real MPU6050 (IMU debug page) */
    bool  imu_ok;
    float i_ax, i_ay, i_az, i_gx, i_gy, i_gz, i_temp;
    float i_ox, i_oy, i_oz, i_ogx, i_ogy, i_ogz;   /* raw boot bias */
    float i_fwd[3], i_right[3], i_up[3];           /* boot orientation basis */
    bool  i_frame_ok;                              /* orientation basis valid */
    float i_gmax;                                  /* peak |G| in the horizontal plane */
    int   i_vaxis;                                 /* strongest gravity axis */

    /* real track recording (NEW TRACK) */
    int    rec_state;          /* 0 ready, 1 recording */
    bool   rec_has_ref;
    double rec_lat0, rec_lon0;
    pt_t  *rec_pts;            /* PSRAM-backed, expands while recording */
    int    rec_cap;
    int    rec_n;
    reclap_t *rec_lap_data;    /* PSRAM-backed completed laps (dynamic) */
    int    rec_lap_n;
    int    rec_lap_cap;
    bool  *rec_lap_checked;    /* dynamic selection flags */
    int    rec_lap_checked_cap;
    int    rec_sel_cursor;
    float  rec_dist;
    pt_t   rec_last;
    float  start_f;            /* start-line edit position (0..1) */
    /* auto-lap state while recording */
    float  rec_hdg;            /* start-line heading (rad) */
    float  rec_disp_hdg;       /* smoothed heading-up map rotation */
    float  rec_flash;
    float  rec_flash_time;
    int    rec_flash_lap;
    uint8_t rec_flash_color;   /* 0 green, 1 yellow, 2 purple */
    bool   rec_line_ok;
    float  rec_along_prev;
    bool   rec_armed;
    int    rec_warm_fixes;      /* fresh fixes collected since New Track push */
    float  rec_warm_t0;         /* g.now at New Track push */
    double rec_warm_lat_sum;    /* stationary samples for a stable start origin */
    double rec_warm_lon_sum;
    int    rec_warm_pos_n;
    int    rec_raw_slot;        /* raw session slot for a New Track recording */
    uint32_t rec_last_fix_seq;
    uint64_t rec_prev_fix_us;
    uint64_t rec_lap_start_us; /* GNSS time at the current lap start */
    float  rec_lap_time;       /* current lap elapsed (s) */
    float  rec_last_lap, rec_best_lap, rec_delta;
    int    rec_laps;           /* completed laps */
    int    rec_lap_samples;    /* GNSS samples in current lap */
    bool   rec_lap_bad_fix;    /* current lap lost full 3D lock */

    /* performance tests (0-100 / 100-0) */
    int     perf_mode;         /* 0 = 0-100, 1 = 100-0, 2 = custom range */
    int     perf_mode_sel;     /* highlighted mode before PUSH enter */
    int     perf_custom_focus; /* 0 START, 1 END, 2 CONFIRM */
    bool    perf_edit;         /* custom value popup */
    int     perf_edit_field;
    int     perf_edit_old;
    float   perf_edit_anim;
    int     perf_edit_dir;
    int     perf_speed_a;      /* custom start speed km/h */
    int     perf_speed_b;      /* custom end speed km/h */
    int     perf_state;        /* 0 idle, 1 armed, 2 running, 3 done */
    int64_t perf_t0_us;
    float   perf_time;
    float   perf_speed0;
    int     perf_trig_cnt;
    int     perf_trig_g100;    /* launch trigger threshold in 0.01 g (e.g. 15 = 0.15 g) */
    float   perf_dist;         /* metres travelled during current run */
    perf_record_t *perf_records;   /* PSRAM-backed dynamic array */
    int     perf_rec_n;
    int     perf_rec_cap;
    perf_sample_t perf_curve[PERF_CURVE_POINTS];
    int     perf_curve_n;
    int prev_fix;              /* last GPS fix_type, for the 3D-fix sound */
    float gps_3d_lost_s;       /* continuous time without a 3D fix */
    float gps_3d_red_t;        /* remaining red warning flash */
    float gps_3d_blue_t;       /* remaining blue reacquired flash */
    bool  gps_3d_red_done;     /* red warning already shown for this outage */
    bool marked; float postTimer;
    int panel;
    int dbg_page;              /* GPS debug sub-page: 0 = live NMEA, 1 = satellites */
    bool  *lapChecked;         /* dynamic, sized to engine lap count */
    int    lapChecked_cap;

    float sec_sections[MAX_SECTIONS]; int sec_n; float sec_prev; float sec_pos; float sec_cand; bool sec_done;

    char avail[27]; int navail;

    int hist_sel; bool hist_entered;
    int hist_rec;              /* index into g.log */

    int imu_phase;             /* 0 sampling, 1 done */
    imu6_t imu_samples[100]; int imu_ns;
    float imu_progress; bool imu_stable; float imu_doneTimer;
    imu6_t imu_mean;

    char confirm_text[192]; char confirm_yes[8]; char confirm_no[8]; int confirm_sel;
    action_fn confirm_on_yes, confirm_on_no;

    /* ---- rowing training (赛艇训练) ---- */
    int      row_state;          /* 0 待命, 1 记录中 */
    bool     row_gps;            /* 是否记录卫星轨迹 */
    int      row_panel;          /* 0 轨迹, 1 方向, 2 数据, 3 出力曲线 */
    int64_t  row_t0_us;
    float    row_time;           /* 已用时间 s */
    float    row_dist;           /* 累计距离 m（GPS 速度积分） */
    float    row_speed, row_max_speed;
    float    row_spm, row_max_spm, row_avg_spm;
    float    row_spm_sum; int row_spm_n;
    int      row_strokes;
    uint32_t row_stroke_seq;
    uint32_t row_last_fix_seq;
    int64_t  row_last_fix_us;
    int64_t  row_next_sample_us;
    double   row_lat0, row_lon0;
    bool     row_has_ref;
    pt_t    *row_pts; int row_cap, row_n;   /* PSRAM 轨迹点（≥2m） */
    pt_t     row_last;
    float    row_dev, row_dev_s; /* 方向偏差 rad（+ = 偏左） */
    bool     row_dev_ok;
    float    row_force_pct;      /* 实时相对出力 0..100 */
    float    row_peak_pct;       /* 上一桨峰值 0..100 */
    uint8_t  row_curve[24];      /* 上一桨出力曲线 */
    bool     row_curve_ok;
    uint32_t row_fix_ok, row_fix_all;
    bool     row_exit_locked;
    bool     row_saved_once;
    /* 训练记录查询 */
    int      row_rec_n;
    int      row_rec_sel;
    int      row_rec_idx;
    int      row_rec_page;       /* 0 轨迹, 1 桨频, 2 速度, 3 出力 */
    bool     row_rec_loading;
    bool     row_rec_loaded;
    row_hdr_t row_rec_hdr;
    pt_t    *row_view_pts; int row_view_n, row_view_cap;
    uint16_t *row_view_spm, *row_view_spd; int row_view_n2, row_view_cap2;
    uint8_t  row_view_curves[6][24];
    uint8_t  row_view_peak[6];
    int      row_view_curve_n;
    int      row_view_strokes;
    uint32_t row_view_dur_ms;

    /* ---- timing ---- */
    float now;
    float screenT;
    scid_t prev_cur;

    uint32_t seed;
    int demoCycle;
} app_t;

extern app_t g;
extern int app_perf_clear_ms, app_perf_screens_ms, app_perf_chrome_ms;
extern volatile bool g_ui_freeze;   /* debug: stop rendering for a stable framebuffer dump */

int app_top_chrome_left(void);  /* logical x where the 4G pill starts (top-right chrome) */
uint32_t app_chrome_key(void);  /* status-area hash for static cache invalidation */
bool app_power_save_boot_pref(void);  /* early NVS read before radios start */
void app_set_power_save(bool on, bool persist);
int  app_effective_brightness(void);
int  app_effective_led_brightness(void);
int  app_ui_fps(void);
void app_apply_lighting(void);
bool screens_sound_edit_active(void);
void app_go(scid_t id, int dir);
void app_sort_tracks(void);
void app_perf_record_add(int mode, int speed_a, int speed_b,
                         float seconds, float distance_m,
                         const perf_sample_t *samples, int sample_count);
bool app_perf_rename(int index, const char *car);
void app_back(void);
void app_go_home_to(int idx);
void app_toast(const char *msg);
void app_push_confirm(const char *text, const char *yes, const char *no,
                      action_fn on_yes, action_fn on_no);
void app_pop_overlay(void);
void app_record_race(int mode);
bool app_rec_reserve(int need);
void app_rec_reset(void);
void app_save_settings(void);

/* Apply a real MPU6050 boot sample: zero bias + gravity-referenced axes. */
void app_apply_imu_reference(const imu6_t *mean);
/* Boot calibration diagnostics (RTC-backed, printed by dbgcon `sys`). */
void app_boot_cal_report(char *out, int cap);
void app_boot_cal_enter(void);
void app_boot_cal_leave(int to_screen);
void app_boot_cal_complete(const char *how);
void app_boot_cal_skip(btn_id_t key, const char *reason);
void app_boot_cal_ignored(btn_id_t key);
/* Project raw chip acceleration into vehicle axes; returns false if no basis. */
bool app_imu_axes(float ax, float ay, float az, float *right, float *forward, float *up);

/* 赛艇训练 UI（rowing_ui.c） */
void row_ui_init(void);
void row_ui_enter(scid_t id);
void row_ui_update(float dt);
void row_ui_render(void);
bool row_ui_handle(const event_t *ev);
void row_ui_chrome(char *status, int cap, uint16_t *color);
/* 训练页的 LED 出力条；返回 true 表示已点亮 */
bool row_ui_leds(void);
#ifdef ROW_DEBUG
/* 台架自测：伪造 GPS（dbgcon 用）。仅调试构建。 */
void row_dbg_gps_fake(bool on, double lat, double lon, float kmh, float turn_deg_s, int fix);
void row_dbg_gps_fix(int fix);
#endif
/* 主页图标：0 SPORTS, 1 NAVIGATION, 2 MEDIA, 3 SETTINGS（RACING 图标在 Sports 使用） */
void row_ui_draw_home_icon(int x, int y, int idx);
void row_ui_draw_home_icon_rect(int x, int y, int idx, int dw, int dh);
void app_reload_logs(void);
bool app_tracks_reserve(int need);

/* Lap completion flash helpers (checkerboard phase, LED color/rhythm). */
uint8_t lap_flash_color_pick(bool is_session_best, bool has_prev,
                             float prev_time, float lap_time);
int  lap_flash_phase(float rec_flash);       /* 0/1 checkerboard parity */
int  lap_flash_tile_size(void);              /* logical px (24 or 20) */
void lap_flash_led_rgb(uint8_t color, uint8_t *r, uint8_t *g, uint8_t *b);
bool lap_flash_led_on(float rec_flash);

void screens_enter(scid_t id);
void screens_handle(const event_t *ev);
void screens_handle_racing_common(const event_t *ev);
void screens_update(float dt);
void screens_render(void);
bool screens_slate_active(void);   /* race-start clap slate or debug preview */
bool screens_save_busy(void);      /* async Race Log save progress page active */
int  screens_race_save_begin(int mode); /* 1 started, 0 no active raw, -1 failed */
bool screens_home_cache_valid(void);
void screens_chrome(void);
void screens_dbg_map(char *out, int cap);
void screens_dbg_ui(char *out, int cap);
#ifdef ROW_DEBUG
void screens_dbg_upload_prompt(void);
void screens_dbg_slate(int mode, const char *code);
void screens_dbg_history(int log_idx, int lap_no, int analysis);
void screens_dbg_lapflash(int color, int elapsed_ms, int on);
void screens_dbg_hinttest(void);
void screens_dbg_track_start_fields(char *out, int cap);
void screens_dbg_histmatch(void);
#endif
void screens_tracks_changed(void);   /* invalidate map/history caches after cloud track update */
void screens_track_img_changed(void); /* invalidate map/history caches after satellite image save */
bool screens_track_edit_locked(void); /* SC_TRACK_START field edit active (blocks cloud track apply) */

void app_init(void);
void app_migrate_records_once(void);
void app_recover_logs_once(void);
void app_dispatch(const event_t *ev);
void app_update(float dt);
bool app_render(void);
void app_autopilot(float dt);
