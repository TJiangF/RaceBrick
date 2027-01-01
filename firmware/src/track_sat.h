/* Track satellite image fetch over WiFi STA (preferred) or 4G (ML307C / EC801E).
 *
 * Triggered by 2x PUSH on Track List / Track Detail (or `tracksat <slot>`).
 * The HTTP download runs in a background PSRAM-stack task using a 128 KiB
 * PSRAM buffer; the main task validates the decoded pal16 packet and writes
 * it to track_img flash storage (track_img_save_for with UUID binding) so
 * flash/NVS access stays on the main task. Non-blocking for UI/race/upload.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "sim.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double lat, lon;      /* satellite centre (WGS84 degrees) */
    double span_m;        /* requested span metres, clamped 60..5000, rounded 0.01 */
    float  cx, cy;        /* track normalized bbox centre */
    float  x0, y0, x1, y1;/* normalized image bounds stored with the image */
} track_sat_plan_t;

/* Pure helpers (shared with `tracksat test`). */
bool track_sat_compute_plan(const track_t *t, track_sat_plan_t *out);
int  track_sat_build_json(const track_sat_plan_t *p, const char *device_id,
                          uint32_t seq, char *out, int cap);

/* Request fetch for a track (snapshot geometry/uuid/name; returns false when
 * busy / not georeferenced / racing or saving / no network). */
bool track_sat_request_track(const track_t *t);
/* Find track by store slot (g.tracks first, then tstore_load) and request. */
bool track_sat_request_slot(int track_slot);

/* Main-task poll (called from app_update): validates result, writes flash,
 * refreshes map/thumbnails (screens_tracks_changed/prefetch) and toasts. */
void track_sat_poll(void);

bool track_sat_busy(void);
void track_sat_status(char *out, int cap);
/* Pure self-test: bounds/request JSON math + reject non-geo track. */
bool track_sat_selftest(char *out, int cap);

#ifdef __cplusplus
}
#endif
