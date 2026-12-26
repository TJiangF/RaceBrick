/* Real-time navigation: fetch a pixel-style road-network tile around the
 * current GNSS position from RaceBrick_Sat2Pixel (POST /api/v1/nav,
 * format=pal16) in a background task, decode it and expose the latest frame. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "config.h"

/* Logical UI pixels (the renderer scales the 360x240 logical canvas to
 * 480x320 on ST7796; the 320x240 panel is 1:1). */
#define NAV_IMG_SIZE UI_H     /* normal in-column square size, logical px */
#define NAV_FULL_W   UI_W     /* fullscreen map (logical landscape canvas) */
#define NAV_FULL_H   UI_H
#define NAV_IMG_MAX_W UI_W    /* largest decoded frame (fullscreen) */
#define NAV_IMG_MAX_H UI_H

/* Zoom levels: index 0 = 4x, index 2 = 1x (base), last level = country view. */
#define NAV_ZOOM_DEFAULT 2

void nav_start(void);            /* allocate buffers + start worker task */
void nav_set_active(bool on);    /* enable fetching while the nav screen is open */
void nav_refresh(void);          /* request a new tile now */
float nav_heading(void);         /* smoothed heading used by the map (deg) */
void nav_set_mode(int mode, int sat_opacity);  /* 0=road 1=satellite 2=blend */
void nav_set_zoom_level(int level);  /* select zoom level (clamped) */
void nav_zoom_step(int dir);         /* +1 = zoom in, -1 = zoom out */
int  nav_zoom_level(void);           /* current zoom level index */
void nav_set_fullscreen(bool on);/* fetch 320x240 and use the whole page */
void nav_set_force_4g(bool on);  /* debug: prefer ML307C 4G even if WiFi is up */
bool nav_force_4g(void);
#ifdef ROW_DEBUG
/* Bench: fetch one pal16 nav frame through ML307C 4G and swap it into the
 * same frame cache as the normal task (no GPS fix required). */
int nav_dbg_fetch_4g(int *w, int *h, int *http_status);
void nav_dbg_fake_gps(bool on, double lat, double lon, float hdg);
#endif
int  nav_http_code(void);        /* HTTP status of the last fetch (0 = comms) */

/* status: 0 idle, 1 ok, 2 http error, 3 decode error, 4 no wifi, 5 no fix */
int  nav_status(void);
int  nav_frames(void);
int  nav_last_bytes(void);
int  nav_age_ms(void);

/* latest decoded frame; hold the lock only while blitting it */
const uint16_t *nav_frame_lock(int *w, int *h);
void nav_frame_unlock(void);
