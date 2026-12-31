/* New Year limited boot splash fireworks (pixel style, UTC+8 12-31..01-02).
 *
 * Standalone: static BSS particle/star tables (<4 KB), no PSRAM/NVS/font
 * loading/network dependency. Draws in logical UI_W x UI_H coordinates with
 * UI_SCALE so both 480x320 (360x240 logical) and 320x240 panels work.
 * main.c plays it automatically on non-power-save boot only when
 * splash_fx_newyear_active() is true; dbgcon can preview/step it at any date.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPLASH_FX_DURATION_MS 2800   /* ~2.8 s animation (30 fps) */

/* True when time(NULL) is valid (>= 2025-01-01) and the local UTC+8 date is
 * Dec 31 .. Jan 2 (inclusive). */
bool splash_fx_newyear_active(void);
/* Display year: Dec -> year+1, Jan 1-2 -> year, otherwise upcoming new year;
 * fallback 2027 when RTC is invalid (forced preview). */
int  splash_fx_newyear_year(void);
/* Human-readable status for `splashfx` (no sensitive data). */
void splash_fx_status(char *out, int cap);

/* Draw one frame at t_sec (0..SPLASH_FX_DURATION_MS/1000) into gfx_fb(). */
void splash_fx_draw_frame(float t_sec);

/* Full paced animation + final held frame (blocks ~2.8 s, yields per frame). */
void splash_fx_play(void);       /* auto/boot: logs "splashfx: active ..." */
void splash_fx_preview(void);    /* bench: logs "preview ..." + holds frame */

/* Draw a static frame at ms, flush once, and hold the screen for `shot`. */
void splash_fx_draw_at_ms(int ms);

/* Hold the last splash frame on screen (main loop skips rendering until
 * cleared by input / `splashfx off` / 30 s safety timeout). */
void splash_fx_hold(bool on);
bool splash_fx_holding(void);

#ifdef __cplusplus
}
#endif
