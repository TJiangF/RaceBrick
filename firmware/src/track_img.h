#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "rb_uuid.h"

/* Satellite overlays are bound to the stable track UUID (with a legacy
 * store-slot fallback for images written before SAT_VER 3).  The slot passed
 * to the HTTP API remains the current track head slot for compatibility. */
bool track_img_save(int track_slot, const uint8_t *pal16, int len,
                    float x0, float y0, float x1, float y1);
bool track_img_save_for(int track_slot, const rb_uuid_t *uuid,
                        const uint8_t *pal16, int len,
                        float x0, float y0, float x1, float y1);
bool track_img_clear(int track_slot);
bool track_img_clear_for(int track_slot, const rb_uuid_t *uuid);
/* Clear only legacy (slot-keyed, no-UUID) images at a track slot; used when a
 * new track takes over a free slot so it never erases another track's UUID
 * bound image. */
bool track_img_clear_legacy_slot(int track_slot);
bool track_img_reassign(int old_track_slot, int new_track_slot);
bool track_img_reassign_for(const rb_uuid_t *uuid,
                            int old_track_slot, int new_track_slot);
bool track_img_clear_all(void);
bool track_img_get(int track_slot, const uint16_t **pixels, int *w, int *h,
                   float *x0, float *y0, float *x1, float *y1);
bool track_img_get_for(int track_slot, const rb_uuid_t *uuid,
                       const uint16_t **pixels, int *w, int *h,
                       float *x0, float *y0, float *x1, float *y1);
/* Load/decode a track's satellite image into the PSRAM cache before a
 * recording starts, so the external SPI flash is not read during capture. */
bool track_img_prefetch(int track_slot);
bool track_img_prefetch_for(int track_slot, const rb_uuid_t *uuid);
bool track_img_info(int track_slot, int *w, int *h,
                    float *x0, float *y0, float *x1, float *y1);
bool track_img_info_for(int track_slot, const rb_uuid_t *uuid,
                        int *w, int *h,
                        float *x0, float *y0, float *x1, float *y1);
void track_img_invalidate(void);
/* Monotonic generation bumped on save/clear/reassign/clear_all (thumb cache key). */
uint32_t track_img_generation(void);
