/* Direct device race upload to the bound account (Device API v2, API_V2.md
 * section 11). Keeps the existing esp32s3-XXXXXX UID and NVS cloud/secret;
 * uploads one committed raw race session at a time (Format,3 CSV -> gzip ->
 * base64 JSON) over WiFi STA or ML307C 4G with X-Device-Secret.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#define CLOUD_SYNC_ACCOUNT_MAX 40
#include <stdint.h>
#include "rb_uuid.h"
#include "sim.h"

enum {
    CLOUD_ST_UNSYNCED = 0,
    CLOUD_ST_UPLOADED = 1,
    CLOUD_ST_PENDING = 2,   /* queued for upload */
    CLOUD_ST_FAILED = 3,    /* attempted, will retry with backoff */
};

enum {
    CLOUD_ERR_NONE = 0,
    CLOUD_ERR_NET,
    CLOUD_ERR_AUTH,
    CLOUD_ERR_NOT_BOUND,
    CLOUD_ERR_OBJECT_EXISTS,
    CLOUD_ERR_SERVER,
    CLOUD_ERR_BUILD,
    CLOUD_ERR_HTTP,
};

void cloud_sync_init(void);
void cloud_sync_poll(void);   /* main loop: flash-safe NVS flush + marker prune */
const char *cloud_sync_uid(void);

/* Per-session sync state (keyed by raw session UUID; survives reboots). */
int  cloud_sync_session_state(const rb_uuid_t *session_id);
bool cloud_sync_session_uploaded(const rb_uuid_t *session_id);
int  cloud_sync_pending_count(void);
int  cloud_sync_uploaded_count(void);
int  cloud_sync_failed_count(void);
bool cloud_sync_bound_known(void);
bool cloud_sync_bound(void);
const char *cloud_sync_account(void);       /* owner username or "" when none */
int64_t cloud_sync_last_sync_time(void);    /* epoch seconds, 0 = never */
const char *cloud_sync_time_source(void);   /* last HTTP Date source: 4g/wifi/none */
bool cloud_sync_network_available(void);
int  cloud_sync_last_error(void);
const char *cloud_sync_last_error_name(int err);
const char *cloud_sync_last_transport(void);

/* Race-save prompt / manual upload from RACE LOG. */
bool cloud_sync_latest_session(rb_uuid_t *out);
void cloud_sync_prompt_text(const rb_uuid_t *session_id, char *out, int cap);
bool cloud_sync_enqueue(const rb_uuid_t *session_id, bool notify);
void cloud_sync_request_state(void);
void cloud_sync_request_register(void);
void cloud_sync_retry_now(void);
bool cloud_sync_take_toast(char *out, int cap);

/* ---- Track revision sync (API_V2.md section 11.7) ---- */
typedef enum {
    CLOUD_TRACK_UNKNOWN = 0,
    CLOUD_TRACK_SYNCED,
    CLOUD_TRACK_UPDATE,
    CLOUD_TRACK_SYNCING,
    CLOUD_TRACK_LOCAL_ONLY,
    CLOUD_TRACK_LOCAL_NEWER,
} cloud_track_state_t;

cloud_track_state_t cloud_sync_track_state(const track_t *t);
const char *cloud_sync_track_state_name(cloud_track_state_t st);
void cloud_sync_request_track_sync(bool force);
bool cloud_sync_track_sync_busy(void);
bool cloud_sync_track_sync_pending(void);
uint32_t cloud_sync_track_ui_gen(void);

/* ---- Single-track upload (API_V2.md section 11.8) ---- */
bool cloud_sync_track_upload_request(const track_t *t);
bool cloud_sync_track_upload_busy(void);
int  cloud_sync_dbg_trackupload(int slot, char *msg, int cap);

/* Debug/bench helpers (used by dbgcon under ROW_DEBUG; never log secrets or
 * CSV/JSON bodies). */
void cloud_sync_dbg_status(char *out, int cap);
int  cloud_sync_dbg_register(char *msg, int cap);
int  cloud_sync_dbg_state(char *msg, int cap);
int  cloud_sync_dbg_timesync(char *msg, int cap);
int  cloud_sync_dbg_upload(int raw_slot, char *msg, int cap);
int  cloud_sync_dbg_build(int raw_slot, char *msg, int cap);
int  cloud_sync_dbg_check_payload(int raw_slot, char *msg, int cap);
int  cloud_sync_dbg_retry(char *msg, int cap);
int  cloud_sync_dbg_clear(bool all, char *msg, int cap);
void cloud_sync_dbg_set_route(int route, char *msg, int cap);
void cloud_sync_dbg_set_pause(bool pause, char *msg, int cap);
int  cloud_sync_dbg_mark(int raw_slot, int state, char *msg, int cap);
int  cloud_sync_dbg_posttest(int bytes, int use_login, char *msg, int cap);
void cloud_sync_dbg_set_prompt_net(int net, char *msg, int cap);
int  cloud_sync_dbg_trackstatus(char *out, int cap);
int  cloud_sync_dbg_synctracks(bool force, char *msg, int cap);
bool cloud_sync_dbg_apply_blocked(void);
