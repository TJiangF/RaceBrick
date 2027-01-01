/* Track geometry + race simulation + MPU6050/GNSS simulators.
 * Direct port of js/track.js, js/imu.js and js/gnss.js.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "rb_uuid.h"

typedef struct { float x, y; } pt_t;
typedef struct { float l, n; } gpt_t;   /* lateral / longitudinal g (trail) */

/* ---------------- track ---------------- */
typedef struct {
    int   N;
    char  name[48];
    int   vehicle;
    float best;        /* historical best (s) */
    bool  hasBest;
    float lapTarget;
    float lengthM;
    float widthM;
    float maxSpeed;
    pt_t  points[TRK_N];
    float curvNorm[TRK_N];
    float speedFactor[TRK_N];
    float total;
    float vTop, accel, brake;
    float sections[MAX_SECTIONS];
    int   nsec;

    /* real-GNSS geo reference (set for tracks recorded from GPS) */
    bool   geo;
    double glat0, glon0;        /* origin (first recorded point) */
    float  nscale, nox, noy;    /* metres -> normalised: norm = m*nscale + (nox,noy) */
    float  start_hdg;           /* forward heading at the recorded start (rad, metres frame) */
    /* start/finish line (editable, defaults to the recorded start) */
    double line_lat, line_lon;
    float  line_hdg;
    float  start_offset;        /* start line lateral offset, metres (right +) */
    float  start_width;         /* start/finish line width, metres */
    int    store_slot;          /* external-flash slot (-1 = not stored); runtime only */
    int    reverse;             /* 0 = CW/forward, 1 = CCW/reverse start direction */
    rb_uuid_t id;               /* stable track UUID, independent of slot/name */
    rb_uuid_t rev_id;           /* UUID of this committed revision */
    rb_uuid_t parent_rev_id;    /* parent revision UUID (zero for first revision) */
    uint32_t revision;          /* monotonic revision number, starts at 1 */
} track_t;

void track_build_def(track_t *t, int defIndex);
/* Build from normalized trace points; `src` supplies the physical scale
 * (lengthM / total) and, when geo, the geo origin/transform + start metadata.
 * Pass NULL only for raw metre-space points (legacy fallback). */
void track_build_from_points(track_t *t, const pt_t *pts, int n,
                             const track_t *src, const char *name, int vehicle);
/* build from real-GNSS metre-space points, keeping the geo origin + transform */
void track_build_geo(track_t *t, const pt_t *mpts, int n, double lat0, double lon0,
                     const char *name, int vehicle);
/* Perimeter of the stored closed polyline in metres for geo tracks
 * (total/nscale), or normalized units for local tracks. */
float track_geometry_perimeter(const track_t *t);
pt_t track_geo_to_norm(const track_t *t, double lat, double lon);
bool track_project(const track_t *t, pt_t norm, float *s, float *dist);
/* project but only near s_hint (+/- window samples) to keep continuity */
bool track_project_near(const track_t *t, pt_t norm, float s_hint, float window, float *s, float *dist);
void track_finalize(track_t *t);
pt_t track_point_at(const track_t *t, float f);
pt_t track_tangent_at(const track_t *t, float f);

/* ---------------- MPU6050 + fusion ---------------- */
typedef struct {
    float ax, ay, az, gx, gy, gz;
} imu6_t;

typedef struct {
    float mount_ax, mount_ay, mount_az, mount_gx, mount_gy, mount_gz;
    float bias_ax, bias_ay, bias_az, bias_gx, bias_gy, bias_gz;
    bool  calibrated;
    float temp;
} mpu_t;

void   mpu_init(mpu_t *m);
imu6_t mpu_sample(mpu_t *m, float ax, float ay, float az, float gx, float gy, float gz);
imu6_t mpu_sample_static(mpu_t *m);
imu6_t mpu_corrected(mpu_t *m, imu6_t raw);
void   mpu_apply_calibration(mpu_t *m, imu6_t mean);
void   mpu_clear_calibration(mpu_t *m);

typedef struct {
    float x[4];        /* x, y, vx, vy in meters */
    float heading;
    bool  headingSet;
    float lastGpsX, lastGpsY;
    bool  hasLastGps;
    bool  inited;
    int   gpsCount;
    float sigma;
    float alpha, beta, accelWeight;
    float lastFixDt;
    float fixTimer;
} fusion_t;

void  fusion_reset(fusion_t *f);
void  fusion_seed(fusion_t *f, float px, float py);
void  fusion_update(fusion_t *f, float dt, float axBody, float ayBody,
                    float gzRad, bool hasGps, float gx, float gy);
float fusion_px(const fusion_t *f);
float fusion_py(const fusion_t *f);

/* ---------------- GNSS ---------------- */
typedef struct {
    int   prn;
    float az, el, max, start, cn0;
    bool  used;
} sat_t;

#define GNSS_NSAT 14
typedef struct {
    float t;
    int   fix;        /* 0 NO FIX, 1 2D, 2 3D */
    int   used, visible;
    float hdop;
    double baseLat, baseLon, lat, lon;
    float alt, speed;
    sat_t sats[GNSS_NSAT];
} gnss_t;

void gnss_init(gnss_t *g);
void gnss_update(gnss_t *g, float dt);

/* ---------------- laps / engine ---------------- */
typedef struct {
    int   index;
    float time;
    float times[TRK_N];      /* NAN = missing */
    pt_t  trace[TRACE_MAX];
    int   nTrace;
    pt_t  gps[GPS_MAX];
    int   nGps;
    bool  valid;
} lap_t;

typedef struct {
    track_t *track;
    float v, s;
    int   lap;
    float elapsed, time;
    float bestTime;
    int   bestIndex;
    bool  hasBestLap;
    lap_t *laps;         /* PSRAM dynamic trace slots */
    int   nLaps;
    int   lap_cap;
    float currentTimes[TRK_N];
    pt_t  lapTrace[TRACE_MAX];
    int   nTrace;
    pt_t  gpsLapTrace[GPS_MAX];
    int   nGps;
    float diff;          /* total lap delta at the current distance */
    float deltaSeg;      /* recent-window delta drives the LED bar */
    int   leds[LED_COUNT];   /* 0 off, 1 red (slow, left), 2 green (fast, right);
                              * 3 (legacy neutral/yellow) is never produced */
    bool  paused, running;
    bool  logged;
    bool  lap_event;      /* set for one frame when a lap is completed */
    uint64_t lap_event_fix_us;  /* GNSS fix time of the current lap_event */
    uint64_t race_t0_fix_us;    /* first data-start crossing fix time (t0) */

    mpu_t    *sensor;
    fusion_t  fusion;
    bool      useSensors;
    bool      has_ph; float ph;
    bool      has_ps; float ps;
    float     gpsTimer;
    int       gTick;
    float     gLat, gLong;
    gpt_t     gTrail[70];
    int       nGTrail;
    bool      gpsFix;
    float     rawGpsX, rawGpsY;
    float     speedMul;
    float histBest;
    bool  hasHistBest;
    float traceEvery;

    /* Full lap log: MAX_LAPS only keeps the heavy per-lap traces, so a 20-lap
     * race used to lose everything past lap 8 in the race log. */
    float *lapLogTime;
    int   *lapLogIndex;
    int   lapLogN;
    int   lapLogCap;
    float bestTimes[TRK_N];          /* best lap's per-sample times (live delta) */
    float secBest[MAX_SECTIONS];
    int   secBestLap[MAX_SECTIONS];
    bool  secValid[MAX_SECTIONS];

    /* real-GNSS mode */
    bool  real;         /* track->geo: drive from real GPS instead of the sim */
    bool  gnssInit;
    bool  lapArmed;
    bool  start_seen;     /* first crossing/start line has been passed */
    bool  outlap_pending; /* race started beyond the line; first crossing is outlap */
    uint32_t last_fix_seq;
    uint64_t prev_fix_us;  /* GNSS time of the previous fix */
    uint64_t start_us;     /* GNSS time at the first start crossing */
    uint64_t lap_start_us; /* GNSS time at the current lap crossing */
    float sPrev;
    float alongPrev;
} engine_t;

void  engine_init(engine_t *e, track_t *track, bool useHistBest, mpu_t *sensor);
void  engine_reset(engine_t *e);
void  engine_update(engine_t *e, float dt);
/* real-GNSS racing: project the live fix onto the track, time laps */
/* Diff LED bar (pure, shared by engine_led_state and `deltatest`):
 * 14 LEDs = 7+7; 1 LED per 0.05s, max 7 (full bar at |delta| >= 0.35s).
 * NaN/no-best/|delta| < 0.05 -> all off; slow (+delta) lights red LED6..0;
 * fast (-delta) lights green LED7..13; never produces 3 (yellow).
 * Data source is engine.deltaSeg (30 m recent-window delta). Returns lit count. */
int  engine_diff_leds(float delta_sec, bool has_best, int out[LED_COUNT]);

/* Race delta display colour with hysteresis (white/neutral <-> red/green
 * anti-flicker). Pure state machine for `deltatest`:
 *   candidate colour must persist >= hold_s before replacing current colour;
 *   returning to the current colour clears the pending candidate. */
typedef enum {
    DELTA_COLOR_NEUTRAL = 0,
    DELTA_COLOR_RED     = 1,
    DELTA_COLOR_GREEN   = 2,
} delta_color_t;
typedef struct {
    int   color;
    int   cand;
    float cand_since;
    bool  inited;
} delta_color_state_t;
void delta_color_reset(delta_color_state_t *st);   /* next update applies immediately */
int  delta_color_update(delta_color_state_t *st, float shown, bool valid,
                        float now_s, float hold_s);
int  delta_color_for_value(float shown, bool valid); /* raw candidate (<= deadband neutral) */

void  engine_update_gnss(engine_t *e, float dt, double lat, double lon,
                         float speed_kmh, bool valid, uint32_t fix_seq, uint64_t fix_us);
float engine_speed_kmh(const engine_t *e);
float engine_heading_deg(const engine_t *e);
float engine_dist_m(const engine_t *e);
float engine_alt_m(const engine_t *e);
float engine_lat_g(const engine_t *e);
float engine_progress(const engine_t *e);

/* fill out[i] = split delta at sections[i] (NAN when unknown) */
void  engine_section_deltas(const engine_t *e, float *out);

extern const int TRACK_DEF_COUNT;
