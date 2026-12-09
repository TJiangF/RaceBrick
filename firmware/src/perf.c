#include "perf.h"
#include <string.h>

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
