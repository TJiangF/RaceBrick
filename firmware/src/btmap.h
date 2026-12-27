/* BLE phone-frame bridge (NavBridge / MotoNav-compatible UART service).
 * Receives type-5 320x240 paletted frames and exposes the latest one for the
 * PHONE page. Also advertises the service and sends U,1 / K,5,id / #G lines. */
#pragma once
#include <stdint.h>
#include <stdbool.h>

void btmap_start(void);              /* init NimBLE + buffers, if enabled */
void btmap_poll(void);               /* main-loop: ready/K/GPS notifications */
void btmap_set_enabled(bool on);     /* runtime BLE on/off (advertising) */
bool btmap_enabled(void);
bool btmap_connected(void);
bool btmap_subscribed(void);
const char *btmap_state(void);       /* OFF / ADVERTISING / CONNECTED / READY / STREAMING */

int  btmap_frames(void);
int  btmap_last_bytes(void);
int  btmap_age_ms(void);
bool btmap_has_frame(void);

/* Phone media control (sent as M,TOGGLE / M,NEXT / M,PREV notifications). */
void btmap_media_cmd(const char *cmd);
bool btmap_media_playing(void);
bool btmap_media_progress(int *pos_ms, int *dur_ms);
bool btmap_media_volume(int *cur, int *max);
const char *btmap_media_title(void);
const char *btmap_media_artist(void);
const char *btmap_media_album(void);
const char *btmap_media_lyric_src(void);
int btmap_media_lyric_mode(void);
int btmap_media_lyric_offset(void);
void btmap_set_media_lyric_offset(int ms);
const uint16_t *btmap_album_art(int *w, int *h);
uint32_t btmap_album_art_seq(void);
#ifdef ROW_DEBUG
bool btmap_dbg_album_rx_test(char *out, int cap);
bool btmap_dbg_media_demo(int dim);
#endif
uint16_t btmap_album_accent565(void);
void btmap_set_color_tuning(int near_black, int black_pct);
bool btmap_album_black_dominant(void);
bool btmap_media_lyrics(int *active, char lines[5][192]);

/* Navigation progress sent by the phone as "#P,remain_m,total_m"; -1 clears. */
bool btmap_nav_active(void);
int  btmap_nav_remain(void);
int  btmap_nav_total(void);

/* Latest decoded 320x240 RGB565 frame; hold the lock only while blitting. */
const uint16_t *btmap_frame_lock(int *w, int *h);
void btmap_frame_unlock(void);
