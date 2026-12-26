#pragma once
#include <stdbool.h>
#include <stdint.h>

bool track_img_save(int track_slot, const uint8_t *pal16, int len,
                    float x0, float y0, float x1, float y1);
bool track_img_clear(int track_slot);
bool track_img_reassign(int old_track_slot, int new_track_slot);
bool track_img_clear_all(void);
bool track_img_get(int track_slot, const uint16_t **pixels, int *w, int *h,
                   float *x0, float *y0, float *x1, float *y1);
/* Load/decode a track's satellite image into the PSRAM cache before a
 * recording starts, so the external SPI flash is not read during capture. */
bool track_img_prefetch(int track_slot);
bool track_img_info(int track_slot, int *w, int *h,
                    float *x0, float *y0, float *x1, float *y1);
void track_img_invalidate(void);
