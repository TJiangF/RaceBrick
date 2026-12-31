#include "perf.h"
#include <string.h>
#include <math.h>

static perf_frame_t s_last;
static int     s_frames;
static int64_t s_sum_render_us;
static int64_t s_sum_flush_us;
static int64_t s_sum_bytes;
static int64_t s_first_us;
static int64_t s_last_us;

void perf_publish(int screen, int fps, int render_ms, int flush_ms, int flush_bytes)
{
    s_last.screen = screen;
    s_last.fps = fps;
    s_last.render_ms = render_ms;
    s_last.flush_ms = flush_ms;
    s_last.flush_bytes = flush_bytes;
    s_last.frames = s_frames + 1;
}

void perf_publish_render(int clear_ms, int screens_ms, int chrome_ms)
{
    s_last.clear_ms = clear_ms;
    s_last.screens_ms = screens_ms;
    s_last.chrome_ms = chrome_ms;
}

void perf_reset(void)
{
    s_frames = 0;
    s_sum_render_us = 0;
    s_sum_flush_us = 0;
    s_sum_bytes = 0;
    s_first_us = 0;
    s_last_us = 0;
}

void perf_snapshot(perf_frame_t *out)
{
    if (out) *out = s_last;
}

void perf_snapshot_avg(perf_frame_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->screen = s_last.screen;
    out->frames = s_frames;
    if (s_frames <= 0) return;
    out->render_ms = (int)(s_sum_render_us / s_frames / 1000);
    out->flush_ms = (int)(s_sum_flush_us / s_frames / 1000);
    out->flush_bytes = (int)(s_sum_bytes / s_frames);
    out->clear_ms = s_last.clear_ms;
    out->screens_ms = s_last.screens_ms;
    out->chrome_ms = s_last.chrome_ms;
    int64_t span_us = s_last_us - s_first_us;
    out->fps = span_us > 0 ? (int)((int64_t)s_frames * 1000000 / span_us) : 0;
}

void perf_accumulate(int64_t now_us, int render_us, int flush_us, int bytes)
{
    if (s_frames == 0) s_first_us = now_us;
    s_last_us = now_us;
    s_frames++;
    s_sum_render_us += render_us;
    s_sum_flush_us += flush_us;
    s_sum_bytes += bytes;
}

void perf_trig_reset(perf_trig_t *t)
{
    if (!t) return;
    t->phase = PERF_TRIG_WAIT_SPEED;
    t->still_since_ms = 0;
}

bool perf_trig_start_ok(bool accel, float start_kmh, float speed_kmh)
{
    /* 0-100 (and custom ranges starting at 0) require standstill within
     * +/-1.0 km/h (inclusive; >1.0 resets to WAIT_SPEED). GPS stationary
     * jitter around 0/0.x/1 no longer breaks the arm state.
     * Custom accelerating ranges with start>0 must hold the configured start
     * speed (small tolerance); braking ranges must be at/above the start. */
    if (accel) {
        if (start_kmh <= 0.0f) return fabsf(speed_kmh) <= PERF_ZERO_KMH;
        return fabsf(speed_kmh - start_kmh) <= PERF_ACCEL_START_TOL_KMH;
    }
    return speed_kmh >= start_kmh - PERF_DECEL_START_TOL_KMH;
}

static bool perf_trig_low(bool accel, float th, float gfwd)
{
    /* Baseline G below the trigger threshold in the trigger direction.
     * Forward acceleration is positive (app_imu_axes/IMU_GM_LONG_SIGN):
     * accelerating triggers on +th, braking on -th. */
    return accel ? (gfwd < th) : (gfwd > -th);
}

static bool perf_trig_high(bool accel, float th, float gfwd)
{
    if (!isfinite(gfwd)) return false;
    return accel ? (gfwd >= th) : (gfwd <= -th);
}

bool perf_trig_step(perf_trig_t *t, bool accel, float start_kmh, float th,
                    float speed_kmh, float gfwd, int64_t now_ms)
{
    if (!t) return false;
    if (!perf_trig_start_ok(accel, start_kmh, speed_kmh)) {
        perf_trig_reset(t);
        return false;
    }
    if (t->phase == PERF_TRIG_WAIT_SPEED) {
        t->phase = PERF_TRIG_STILL;
        t->still_since_ms = now_ms;
    }
    if (t->phase == PERF_TRIG_STILL) {
        /* Do not trigger during debounce, and never trigger on a high G that
         * was already present when the vehicle stopped. Once the start speed
         * has been held long enough, require a fresh low sample to establish
         * the baseline before arming the crossing detector. */
        if (now_ms - t->still_since_ms >= PERF_STILL_DEBOUNCE_MS &&
            perf_trig_low(accel, th, gfwd)) {
            t->phase = PERF_TRIG_READY;
        }
        return false;
    }
    /* READY: the previous accepted sample was below threshold. */
    bool low = perf_trig_low(accel, th, gfwd);
    bool high = perf_trig_high(accel, th, gfwd);
    if (!low && high) {
        perf_trig_reset(t);
        return true;
    }
    /* High samples without a fresh crossing (e.g. still high after entering
     * READY cannot happen) or NaN keep waiting for a low baseline. */
    if (!low) t->phase = PERF_TRIG_STILL;
    return false;
}

const char *perf_trig_phase_name(int phase)
{
    switch (phase) {
    case PERF_TRIG_STILL: return "STILL";
    case PERF_TRIG_READY: return "READY";
    default: return "WAIT";
    }
}
