/* Frame-loop telemetry shared by main.c and the bench console (dbgcon.c). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int     screen;
    int     fps;
    int     render_ms;
    int     flush_ms;
    int     flush_bytes;
    int     frames;
    int     clear_ms;
    int     screens_ms;
    int     chrome_ms;
} perf_frame_t;

void perf_publish(int screen, int fps, int render_ms, int flush_ms, int flush_bytes);
void perf_accumulate(int64_t now_us, int render_us, int flush_us, int bytes);
void perf_publish_render(int clear_ms, int screens_ms, int chrome_ms);
void perf_reset(void);
void perf_snapshot(perf_frame_t *out);
void perf_snapshot_avg(perf_frame_t *out);

/* Performance (0-100 / 100-0 / custom) launch trigger state machine.
 * Timing is supplied by the caller in milliseconds so the same code runs in
 * the UI frame loop and in the deterministic dbgcon perftrigtest self-test. */
#define PERF_ZERO_KMH             1.0f   /* accel start=0 tolerance: |speed| <= 1.0 km/h */
#define PERF_ACCEL_START_TOL_KMH  1.0f
#define PERF_DECEL_START_TOL_KMH  0.5f
#define PERF_STILL_DEBOUNCE_MS    200

typedef enum {
    PERF_TRIG_WAIT_SPEED = 0, /* not at the required start speed */
    PERF_TRIG_STILL      = 1, /* start speed held, waiting for debounce+low G */
    PERF_TRIG_READY      = 2, /* still confirmed and last G was below threshold */
} perf_trig_phase_t;

typedef struct {
    int     phase;
    int64_t still_since_ms;
} perf_trig_t;

void perf_trig_reset(perf_trig_t *t);
bool perf_trig_start_ok(bool accel, float start_kmh, float speed_kmh);
/* Feed one fresh sample. Returns true exactly on the frame where a trigger
 * threshold crossing happens (and resets the trigger state). */
bool perf_trig_step(perf_trig_t *t, bool accel, float start_kmh, float th,
                    float speed_kmh, float gfwd, int64_t now_ms);
const char *perf_trig_phase_name(int phase);
