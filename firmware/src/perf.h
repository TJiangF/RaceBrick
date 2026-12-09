/* Frame-loop telemetry shared by main.c and the bench console (dbgcon.c). */
#pragma once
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
