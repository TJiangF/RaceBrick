/* Direct device race upload (Device API v2, API_V2.md section 11).
 *
 * Replaces the old full-snapshot /api/device/v1 sync. Keeps the existing
 * esp32s3-XXXXXX UID and NVS "cloud"/"secret" identity unchanged; uploads
 * one committed raw session at a time as:
 *   Format,3 CSV (identical to /api/session/file) -> gzip (rb_gzip) -> base64
 * inside the track+session JSON payload, authenticated with X-Device-Secret.
 *
 * Transport prefers WiFi STA (esp_http_client + crt bundle) and falls back to
 * ML307C 4G DTU TLS. Upload runs in a PSRAM-stack background task; per-session
 * uploaded/pending/failed state and the pending queue persist in NVS.
 */
#include "cloud_sync.h"
#include "app.h"
#include "netcfg.h"
#include "tstore.h"
#include "log_store.h"
#include "race_store.h"
#include "rb_gzip.h"
#include "rb_uuid.h"
#include "geo.h"
#include "i18n.h"
#include "ml307c.h"
#include "config.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "cloud";

#define CLOUD_BASE        "https://racebrick.tfworks.cn"
#define CLOUD_FW          "6.0"
#define CLOUD_BOARD       "ESP32-S3"
#define CLOUD_MAX_REC     128
#define CLOUD_ACCOUNT_MAX CLOUD_SYNC_ACCOUNT_MAX
#define CLOUD_TIME_VALID_MIN 1672531200LL   /* 2023-01-01 UTC: reject boot-relative time */
#define CLOUD_TIME_PERIOD_US (6LL * 3600LL * 1000000LL)  /* low-frequency re-check */
#define CLOUD_TIME_TIMEOUT_MS 20000
#define CLOUD_TIME_BACKOFF_MIN 5
#define CLOUD_TIME_BACKOFF_MAX 60
#define CLOUD_RX_CAP      (64 * 1024)
#define CLOUD_BODY_MAX    (5 * 1024 * 1024)
/* Conservative defaults: field 4G uploads measured ~0.6-1 KiB/s (48 KiB in
 * ~78 s including TLS/handshake); WiFi uploads ~200 KiB/s. */
#define CLOUD_RATE4G_DEF  (2u * 1024u)
#define CLOUD_RATE4G_MIN  256u
#define CLOUD_RATEWIFI_DEF (200u * 1024u)
#define CLOUD_RATEWIFI_MIN 4096u
#define CLOUD_4G_FIXED_OVERHEAD_S 5u
#define CLOUD_REG_TIMEOUT_MS   25000
#define CLOUD_STATE_TIMEOUT_MS 25000
#define CLOUD_UPLOAD_TIMEOUT_MS 300000
#define CLOUD_BACKOFF_MIN 5
#define CLOUD_BACKOFF_MAX 300

typedef struct __attribute__((packed)) {
    uint8_t uuid[16];
    uint8_t state;
    uint8_t err;
    uint16_t reserved;
    uint32_t updated;
} cloud_rec_t;

typedef struct {
    uint8_t *p;
    size_t len;
    size_t cap;
    bool ok;
} dynbuf;

typedef struct {
    uint32_t csv_bytes;
    uint32_t csv_crc;
    uint32_t gzip_bytes;
    uint32_t gzip_crc;
    uint32_t body_bytes;
    bool has_track;
    uint32_t samples;
    uint32_t hdr_crc;
    uint32_t row0_crc;
    uint32_t rowN_crc;
    uint32_t rows;
} cloud_build_t;

static char s_uid[24] = "esp32s3-000000";
static char s_secret[33];
static cloud_rec_t *s_recs;
static int s_nrecs;
static uint8_t *s_rx;
static SemaphoreHandle_t s_mtx;
static SemaphoreHandle_t s_op_mtx;
static TaskHandle_t s_task;
static volatile bool s_inited;
static volatile bool s_task_up;
static volatile int s_route;     /* 0 auto, 1 WiFi only, 2 4G only */
static volatile bool s_dbg_pause;
static volatile int s_dbg_prompt_net = -1;   /* -1 auto, 0 none, 1 wifi, 2 4g */

/* Protected by s_mtx. */
static bool s_bound_known;
static bool s_bound;
static char s_account[CLOUD_ACCOUNT_MAX];   /* owner username, empty = null/unknown */
static int64_t s_sync_time;                 /* last successful register/state/upload */
static uint32_t s_revision;
static uint32_t s_dataver;
static uint32_t s_rate4g = CLOUD_RATE4G_DEF;
static uint32_t s_ratewifi = CLOUD_RATEWIFI_DEF;
static int s_last_err;
static int s_last_http;
static int s_last_route;
static int64_t s_last_time;
static uint32_t s_last_size;
static int64_t s_last_upload_us;
static uint32_t s_last_upload_bytes;
static uint32_t s_last_upload_ms;
static char s_last_msg[48];
static char s_toast[48];
static bool s_toast_pending;
static bool s_notify_valid;
static uint8_t s_notify_uuid[16];
static int64_t s_reg_next_us;
static int64_t s_time_next_us;
static int s_time_backoff_s = CLOUD_TIME_BACKOFF_MIN;
static int64_t s_time_last_ok_us;
static char s_time_src[8] = "none";
static int64_t s_state_next_us;
static int64_t s_upload_next_us;
static int s_reg_backoff_s = CLOUD_BACKOFF_MIN;
static int s_state_backoff_s = CLOUD_BACKOFF_MIN;
static int s_upload_backoff_s = CLOUD_BACKOFF_MIN;
static bool s_net_was_up;
static bool s_reg_ok;
static int64_t s_last_prune_us;
#define NVS_DIRTY_REC     (1u << 0)
#define NVS_DIRTY_BOUND   (1u << 1)
#define NVS_DIRTY_SCALARS (1u << 2)
#define NVS_DIRTY_RATES   (1u << 3)
#define NVS_DIRTY_LAST    (1u << 4)
#define NVS_DIRTY_META    (1u << 5)
#define CLOUD_BUILD_STACK 6144
static uint32_t s_nvs_dirty;

/* ---- Track revision sync cache/job state (API_V2.md 11.7) ---- */
#define CLOUD_TRACK_MAX 64
#define CLOUD_TRACK_PTS_MAX 2048
#define CLOUD_TRACK_TIMEOUT_MS 30000
#define CLOUD_TRACK_BACKOFF_MIN 30
#define CLOUD_TRACK_BACKOFF_MAX 300

typedef struct {
    rb_uuid_t id;
    rb_uuid_t rev_id;
    uint32_t version;
    int local_id;
    char name[48];
} cloud_state_track_t;

static cloud_state_track_t *s_ctracks;
static int s_ctracks_n;
static bool s_ctracks_valid;
static char *s_track_pending_buf;
static bool s_track_pending;
static bool s_track_pending_force;
static bool s_track_pending_manual;
static rb_uuid_t s_track_pending_id;
static rb_uuid_t s_track_pending_rev;
static uint32_t s_track_pending_ver;
static bool s_track_job;
static rb_uuid_t s_track_job_id;
static rb_uuid_t s_track_job_rev;
static uint32_t s_track_job_ver;
static bool s_track_job_force;
static bool s_track_job_manual;
static bool s_track_syncing_valid;
static rb_uuid_t s_track_syncing_id;
static int64_t s_track_next_us;
static int s_track_backoff_s = CLOUD_TRACK_BACKOFF_MIN;
static bool s_track_scan_needed;
static bool s_track_manual;
static bool s_track_manual_need_state;
static bool s_track_manual_err;
static bool s_track_force_mode;
static int s_track_manual_updates;
static bool s_track_fail_skip_valid;
static rb_uuid_t s_track_fail_skip_id;
static uint32_t s_track_ui_gen;

/* Single-track upload job (API_V2.md 11.8). Body is built on the main task in
 * PSRAM; the cloud worker only performs HTTP + in-memory cache/toast updates. */
typedef struct {
    bool pending;
    bool in_progress;
    dynbuf body;
    rb_uuid_t id;
    rb_uuid_t rev;
    uint32_t version;
    int slot;
    char name[48];
    bool result_valid;
    int last_code;
    int last_route;
    uint32_t last_ms;
    uint32_t last_bytes;
    bool last_created;
    bool last_already;
    int last_server_local_id;
    uint32_t last_server_version;
    char last_server_rev[40];
    char last_server_uuid[40];
    char last_msg[48];
} track_upload_state_t;
static track_upload_state_t s_tu;
static int next_backoff(int cur);
static bool cloud_scan_queue_job(void);
static void track_manual_finish(bool err, const char *err_msg);

/* ------------------------------------------------------------------ */
/* identity + persistent queue                                         */
/* ------------------------------------------------------------------ */

static void gen_secret(void) {
    uint8_t r[16];
    esp_fill_random(r, sizeof(r));
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        s_secret[i * 2] = hex[r[i] >> 4];
        s_secret[i * 2 + 1] = hex[r[i] & 15];
    }
    s_secret[32] = 0;
}

static void mark_nvs_dirty(uint32_t bits) {
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_nvs_dirty |= bits;
    xSemaphoreGive(s_mtx);
}

/* Main-task only: flash/NVS APIs disable caches and must not run from a
 * PSRAM-stack task (cloud worker). Snapshot records into internal RAM before
 * nvs_set_blob() so the flash write never dereferences PSRAM. */
static void flush_nvs_dirty(void) {
    if (!s_mtx) return;
    uint32_t dirty;
    int nrec = 0;
    cloud_rec_t *copy = NULL;
    bool bound_known = false, bound = false;
    uint32_t rev = 0, dv = 0, r4g = 0, rwifi = 0, lsize = 0;
    int64_t ltime = 0, stime = 0;
    char acct[CLOUD_ACCOUNT_MAX];
    memset(acct, 0, sizeof acct);
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    dirty = s_nvs_dirty;
    if (dirty & NVS_DIRTY_REC) {
        nrec = s_nrecs;
        if (nrec > 0) {
            copy = (cloud_rec_t *)heap_caps_malloc((size_t)nrec * sizeof(cloud_rec_t),
                                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (!copy) {
                dirty &= ~NVS_DIRTY_REC;
                s_nvs_dirty |= NVS_DIRTY_REC;
            } else {
                memcpy(copy, s_recs, (size_t)nrec * sizeof(cloud_rec_t));
            }
        }
    }
    s_nvs_dirty &= ~dirty;
    bound_known = s_bound_known; bound = s_bound;
    rev = s_revision; dv = s_dataver;
    r4g = s_rate4g; rwifi = s_ratewifi;
    lsize = s_last_size; ltime = s_last_time;
    stime = s_sync_time;
    memcpy(acct, s_account, sizeof acct);
    acct[sizeof(acct) - 1] = 0;
    xSemaphoreGive(s_mtx);
    if (!dirty) return;
    nvs_handle_t h;
    if (nvs_open("cloud", NVS_READWRITE, &h) != ESP_OK) {
        free(copy);
        if (s_mtx) { xSemaphoreTake(s_mtx, portMAX_DELAY); s_nvs_dirty |= dirty; xSemaphoreGive(s_mtx); }
        return;
    }
    if ((dirty & NVS_DIRTY_BOUND) && bound_known) nvs_set_i32(h, "bound", bound ? 1 : 0);
    if (dirty & NVS_DIRTY_SCALARS) {
        nvs_set_u32(h, "rev", rev);
        nvs_set_u32(h, "dataver", dv);
    }
    if (dirty & NVS_DIRTY_RATES) {
        nvs_set_u32(h, "rate4g", r4g);
        nvs_set_u32(h, "ratewifi", rwifi);
    }
    if (dirty & NVS_DIRTY_LAST) {
        nvs_set_i64(h, "last_time", ltime);
        nvs_set_u32(h, "last_size", lsize);
    }
    if (dirty & NVS_DIRTY_META) {
        if (acct[0]) nvs_set_str(h, "account", acct);
        else nvs_erase_key(h, "account");
        nvs_set_i64(h, "sync_time", stime);
    }
    if (dirty & NVS_DIRTY_REC) {
        if (nrec > 0 && copy) nvs_set_blob(h, "sess", copy, (size_t)nrec * sizeof(cloud_rec_t));
        else if (nrec == 0) nvs_erase_key(h, "sess");
    }
    nvs_commit(h);
    nvs_close(h);
    free(copy);
}

static void identity_load(void) {
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK)
        snprintf(s_uid, sizeof(s_uid), "esp32s3-%02X%02X%02X", mac[3], mac[4], mac[5]);

    s_recs = (cloud_rec_t *)heap_caps_malloc(
        sizeof(cloud_rec_t) * CLOUD_MAX_REC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_recs) s_nrecs = 0;

    nvs_handle_t h;
    if (nvs_open("cloud", NVS_READWRITE, &h) != ESP_OK) {
        if (!s_secret[0]) gen_secret();
        return;
    }
    size_t len = sizeof(s_secret);
    if (nvs_get_str(h, "secret", s_secret, &len) != ESP_OK || strlen(s_secret) < 16) {
        gen_secret();
        nvs_set_str(h, "secret", s_secret);
    }
    if (nvs_get_i64(h, "last_time", &s_last_time) != ESP_OK) s_last_time = 0;
    if (nvs_get_u32(h, "last_size", &s_last_size) != ESP_OK) s_last_size = 0;
    if (nvs_get_i64(h, "sync_time", &s_sync_time) != ESP_OK) s_sync_time = 0;
    size_t alen = sizeof(s_account);
    if (nvs_get_str(h, "account", s_account, &alen) != ESP_OK) s_account[0] = 0;
    s_account[sizeof(s_account) - 1] = 0;
    int32_t iv = 0;
    if (nvs_get_i32(h, "bound", &iv) == ESP_OK && (iv == 0 || iv == 1)) {
        s_bound_known = true;
        s_bound = iv != 0;
    }
    if (s_bound_known && !s_bound) s_account[0] = 0;
    uint32_t uv = 0;
    if (nvs_get_u32(h, "rev", &uv) == ESP_OK) s_revision = uv;
    if (nvs_get_u32(h, "dataver", &uv) == ESP_OK) s_dataver = uv;
    if (nvs_get_u32(h, "rate4g", &uv) == ESP_OK && uv >= CLOUD_RATE4G_MIN && uv <= 4u * 1024u * 1024u)
        s_rate4g = uv;
    if (nvs_get_u32(h, "ratewifi", &uv) == ESP_OK && uv >= CLOUD_RATEWIFI_MIN && uv <= 4u * 1024u * 1024u)
        s_ratewifi = uv;
    if (s_recs) {
        size_t cap = sizeof(cloud_rec_t) * CLOUD_MAX_REC;
        size_t slen = cap;
        if (nvs_get_blob(h, "sess", s_recs, &slen) == ESP_OK &&
            slen <= cap && slen % sizeof(cloud_rec_t) == 0) {
            s_nrecs = (int)(slen / sizeof(cloud_rec_t));
            int w = 0;
            for (int i = 0; i < s_nrecs; i++) {
                if (s_recs[i].state >= CLOUD_ST_UPLOADED && s_recs[i].state <= CLOUD_ST_FAILED)
                    s_recs[w++] = s_recs[i];
            }
            s_nrecs = w;
        }
    }
    nvs_commit(h);
    nvs_close(h);
    if (!s_secret[0]) gen_secret();
}

static int rec_find_locked(const rb_uuid_t *id) {
    if (!s_recs || !id) return -1;
    for (int i = 0; i < s_nrecs; i++)
        if (memcmp(s_recs[i].uuid, id->b, 16) == 0) return i;
    return -1;
}

static void rec_set_locked(const rb_uuid_t *id, uint8_t state, uint8_t err) {
    if (!s_recs || !id) return;
    int idx = rec_find_locked(id);
    if (state == CLOUD_ST_UNSYNCED) {
        if (idx >= 0) s_recs[idx] = s_recs[--s_nrecs];
        return;
    }
    if (idx < 0) {
        if (s_nrecs >= CLOUD_MAX_REC) {
            /* Evict the oldest uploaded marker first; pending/failed stay. */
            int ev = -1;
            for (int i = 0; i < s_nrecs; i++) {
                if (s_recs[i].state != CLOUD_ST_UPLOADED) continue;
                if (ev < 0 || s_recs[i].updated < s_recs[ev].updated) ev = i;
            }
            if (ev < 0) ev = 0;
            s_recs[ev] = s_recs[--s_nrecs];
        }
        idx = s_nrecs++;
        memset(&s_recs[idx], 0, sizeof(s_recs[idx]));
        memcpy(s_recs[idx].uuid, id->b, 16);
    }
    s_recs[idx].state = state;
    s_recs[idx].err = err;
    s_recs[idx].updated = (uint32_t)time(NULL);
}

static void rec_set(const rb_uuid_t *id, uint8_t state, uint8_t err, bool persist) {
    if (!s_mtx || !s_recs) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    rec_set_locked(id, state, err);
    if (persist) s_nvs_dirty |= NVS_DIRTY_REC;
    xSemaphoreGive(s_mtx);
}

static void set_status_msg(const char *msg) {
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    snprintf(s_last_msg, sizeof(s_last_msg), "%s", msg ? msg : "");
    xSemaphoreGive(s_mtx);
}

static void queue_toast(const char *msg) {
    if (!s_mtx || !msg || !*msg) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    snprintf(s_toast, sizeof(s_toast), "%s", msg);
    s_toast_pending = true;
    xSemaphoreGive(s_mtx);
}

bool cloud_sync_take_toast(char *out, int cap) {
    if (!s_mtx) return false;
    bool got = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_toast_pending) {
        if (out && cap > 0) snprintf(out, (size_t)cap, "%s", s_toast);
        s_toast_pending = false;
        got = true;
    }
    xSemaphoreGive(s_mtx);
    return got;
}

static void set_notify_uuid(const rb_uuid_t *id, bool on) {
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (on && id) {
        memcpy(s_notify_uuid, id->b, 16);
        s_notify_valid = true;
    } else if (!on || (id && memcmp(s_notify_uuid, id->b, 16) == 0)) {
        s_notify_valid = false;
    }
    xSemaphoreGive(s_mtx);
}

static bool take_notify_match(const rb_uuid_t *id) {
    if (!s_mtx) return false;
    bool m = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_notify_valid && id && memcmp(s_notify_uuid, id->b, 16) == 0) {
        s_notify_valid = false;
        m = true;
    }
    xSemaphoreGive(s_mtx);
    return m;
}

/* ------------------------------------------------------------------ */
/* public status queries                                               */
/* ------------------------------------------------------------------ */

const char *cloud_sync_uid(void) { return s_uid; }

int cloud_sync_session_state(const rb_uuid_t *session_id) {
    if (!s_mtx || !session_id) return CLOUD_ST_UNSYNCED;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int idx = rec_find_locked(session_id);
    int st = idx >= 0 ? (int)s_recs[idx].state : CLOUD_ST_UNSYNCED;
    xSemaphoreGive(s_mtx);
    return st;
}

bool cloud_sync_session_uploaded(const rb_uuid_t *session_id) {
    return cloud_sync_session_state(session_id) == CLOUD_ST_UPLOADED;
}

static int count_state(int a, int b) {
    if (!s_mtx) return 0;
    int n = 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    for (int i = 0; i < s_nrecs; i++)
        if (s_recs[i].state == a || s_recs[i].state == b) n++;
    xSemaphoreGive(s_mtx);
    return n;
}

int cloud_sync_pending_count(void) {
    return count_state(CLOUD_ST_PENDING, CLOUD_ST_FAILED);
}
int cloud_sync_uploaded_count(void) { return count_state(CLOUD_ST_UPLOADED, CLOUD_ST_UPLOADED); }
int cloud_sync_failed_count(void) { return count_state(CLOUD_ST_FAILED, CLOUD_ST_FAILED); }

bool cloud_sync_bound_known(void) {
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool v = s_bound_known;
    xSemaphoreGive(s_mtx);
    return v;
}

bool cloud_sync_bound(void) {
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool v = s_bound;
    xSemaphoreGive(s_mtx);
    return v;
}

const char *cloud_sync_account(void) {
    static char snap[CLOUD_ACCOUNT_MAX];
    snap[0] = 0;
    if (!s_mtx) return snap;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    snprintf(snap, sizeof snap, "%s", s_account);
    xSemaphoreGive(s_mtx);
    return snap;
}

int64_t cloud_sync_last_sync_time(void) {
    if (!s_mtx) return 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int64_t v = s_sync_time;
    xSemaphoreGive(s_mtx);
    return v;
}

const char *cloud_sync_time_source(void) {
    static char snap[8];
    if (!s_mtx) return "none";
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    snprintf(snap, sizeof snap, "%s", s_time_src[0] ? s_time_src : "none");
    xSemaphoreGive(s_mtx);
    return snap;
}

bool cloud_sync_network_available(void) {
    if (g.power_save) return false;
    return netcfg_connected() || ml307c_online();
}

int cloud_sync_last_error(void) {
    if (!s_mtx) return CLOUD_ERR_NONE;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int v = s_last_err;
    xSemaphoreGive(s_mtx);
    return v;
}

const char *cloud_sync_last_error_name(int err) {
    switch (err) {
    case CLOUD_ERR_NONE: return "none";
    case CLOUD_ERR_NET: return "network";
    case CLOUD_ERR_AUTH: return "auth";
    case CLOUD_ERR_NOT_BOUND: return "device_not_bound";
    case CLOUD_ERR_OBJECT_EXISTS: return "object_exists";
    case CLOUD_ERR_SERVER: return "server";
    case CLOUD_ERR_BUILD: return "build";
    case CLOUD_ERR_HTTP: return "http";
    default: return "?";
    }
}

const char *cloud_sync_last_transport(void) {
    int r;
    if (!s_mtx) return "none";
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    r = s_last_route;
    xSemaphoreGive(s_mtx);
    return r == 1 ? "wifi" : r == 2 ? "4g" : "none";
}

/* ------------------------------------------------------------------ */
/* growable PSRAM buffer + JSON helpers                                */
/* ------------------------------------------------------------------ */

static void db_init(dynbuf *b) {
    b->p = NULL; b->len = 0; b->cap = 0; b->ok = true;
}

static void db_free(dynbuf *b) {
    if (!b) return;
    free(b->p);
    b->p = NULL; b->len = 0; b->cap = 0; b->ok = false;
}

static bool db_reserve(dynbuf *b, size_t add) {
    if (!b->ok) return false;
    if (b->len + add + 1 <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 4096;
    while (cap < b->len + add + 1) {
        if (cap > CLOUD_BODY_MAX / 2) { cap = CLOUD_BODY_MAX; break; }
        cap *= 2;
    }
    if (cap > CLOUD_BODY_MAX && b->len + add + 1 > CLOUD_BODY_MAX) {
        b->ok = false;
        return false;
    }
    uint8_t *p = (uint8_t *)heap_caps_realloc(b->p, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) { b->ok = false; return false; }
    b->p = p;
    b->cap = cap;
    return true;
}

static void db_raw(dynbuf *b, const void *data, size_t n) {
    if (!b->ok || n == 0) return;
    if (!db_reserve(b, n)) return;
    memcpy(b->p + b->len, data, n);
    b->len += n;
}

static void db_puts(dynbuf *b, const char *s) {
    if (s) db_raw(b, s, strlen(s));
}

static void db_putc(dynbuf *b, char c) {
    db_raw(b, &c, 1);
}

static void db_printf(dynbuf *b, const char *fmt, ...) {
    char tmp[384];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof(tmp)) { b->ok = false; return; }
    db_raw(b, tmp, (size_t)n);
}

static void db_json_str(dynbuf *b, const char *s) {
    db_putc(b, '"');
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
        case '"': db_puts(b, "\\\""); break;
        case '\\': db_puts(b, "\\\\"); break;
        case '\n': db_puts(b, "\\n"); break;
        case '\r': db_puts(b, "\\r"); break;
        case '\t': db_puts(b, "\\t"); break;
        default:
            if (*p < 0x20) db_printf(b, "\\u%04x", (unsigned)*p);
            else db_putc(b, (char)*p);
            break;
        }
    }
    db_putc(b, '"');
}

static uint32_t cloud_crc32(uint32_t crc, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc & 1) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
    }
    return crc;
}

static void hex_bytes(const uint8_t *data, int n, char *out) {
    for (int i = 0; i < n; i++) snprintf(out + i * 2, 3, "%02x", data[i]);
    out[n * 2] = 0;
}

/* Apply HTTP Date from WiFi or 4G responses: set system clock when RTC is
 * invalid (<2023) or local clock differs by >5 minutes; ignore small drift. */
static void apply_http_date(int64_t epoch, const char *source) {
    if (epoch < CLOUD_TIME_VALID_MIN) return;
    time_t now_t = time(NULL);
    int64_t now = (int64_t)now_t;
    int64_t diff = now - epoch;
    if (diff < 0) diff = -diff;
    if (now >= CLOUD_TIME_VALID_MIN && diff <= 300) return;
    struct timeval tv;
    tv.tv_sec = (time_t)epoch;
    tv.tv_usec = 0;
    if (settimeofday(&tv, NULL) == 0) {
        ESP_LOGI(TAG, "system time set from HTTP Date (%s)", source ? source : "?");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        snprintf(s_time_src, sizeof s_time_src, "%s", source ? source : "none");
        s_time_last_ok_us = esp_timer_get_time();
        xSemaphoreGive(s_mtx);
    }
}

/* ------------------------------------------------------------------ */
/* transport: WiFi esp_http_client + ML307C 4G                         */
/* ------------------------------------------------------------------ */

typedef struct {
    char *buf;
    int cap;
    int len;
    volatile bool *cancel;
    int64_t date_epoch;   /* HTTP Date header parsed (UTC epoch) */
} wifirx_t;

/* "Sun, 28 Dec 2026 01:20:00 GMT" -> Unix UTC seconds (0 if unparsable). */
static int64_t http_date_epoch(const char *s) {
    if (!s || !*s) return 0;
    const char *p = strchr(s, ',');
    p = p ? p + 1 : s;
    while (*p == ' ') p++;
    int d = 0, y = 0, hh = 0, mm = 0, ss = 0;
    char mon[4] = {0};
    if (sscanf(p, "%d %3s %d %d:%d:%d", &d, mon, &y, &hh, &mm, &ss) != 6) return 0;
    static const char *MON[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    int mi = -1;
    for (int i = 0; i < 12; i++)
        if (strcasecmp(mon, MON[i]) == 0) { mi = i; break; }
    if (mi < 0 || y < 2023 || y > 2100 || d < 1 || d > 31 ||
        hh > 23 || mm > 59 || ss > 60) return 0;
    /* Howard Hinnant civil-from-days inverse: days since 1970-01-01. */
    int m = mi + 1;
    int yy = y - (m <= 2 ? 1 : 0);
    int era = (yy >= 0 ? yy : yy - 399) / 400;
    unsigned yoe = (unsigned)(yy - era * 400);
    unsigned doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2u) / 5u +
                   (unsigned)d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    int64_t days = (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
    return days * 86400LL + (int64_t)hh * 3600LL + (int64_t)mm * 60LL + ss;
}

static esp_err_t wifi_event(esp_http_client_event_t *ev) {
    if (ev->event_id == HTTP_EVENT_ON_HEADER && ev->user_data) {
        wifirx_t *rx = (wifirx_t *)ev->user_data;
        if (rx->cancel && *rx->cancel) return ESP_FAIL;
        if (rx->date_epoch == 0 && ev->header_key && ev->header_value &&
            strcasecmp(ev->header_key, "Date") == 0)
            rx->date_epoch = http_date_epoch(ev->header_value);
    } else if (ev->event_id == HTTP_EVENT_ON_DATA && ev->user_data) {
        wifirx_t *rx = (wifirx_t *)ev->user_data;
        if (rx->cancel && *rx->cancel) return ESP_FAIL;
        if (ev->data_len > 0 && rx->buf && rx->cap > 0) {
            int room = rx->cap - 1 - rx->len;
            int n = ev->data_len < room ? ev->data_len : room;
            if (n > 0) {
                memcpy(rx->buf + rx->len, ev->data, (size_t)n);
                rx->len += n;
                rx->buf[rx->len] = 0;
            }
        }
    } else if (ev->user_data) {
        wifirx_t *rx = (wifirx_t *)ev->user_data;
        if (rx->cancel && *rx->cancel) return ESP_FAIL;
    }
    return ESP_OK;
}

static void wifi_set_extra_headers(esp_http_client_handle_t c, const char *extra) {
    const char *p = extra ? extra : "";
    while (*p) {
        const char *e = strstr(p, "\r\n");
        if (!e) break;
        const char *colon = memchr(p, ':', (size_t)(e - p));
        if (colon && colon > p) {
            char name[48], val[160];
            int nl = (int)(colon - p);
            if (nl >= (int)sizeof(name)) nl = (int)sizeof(name) - 1;
            memcpy(name, p, (size_t)nl);
            name[nl] = 0;
            const char *v = colon + 1;
            while (v < e && (*v == ' ' || *v == '\t')) v++;
            int vl = (int)(e - v);
            if (vl >= (int)sizeof(val)) vl = (int)sizeof(val) - 1;
            memcpy(val, v, (size_t)vl);
            val[vl] = 0;
            esp_http_client_set_header(c, name, val);
        }
        p = e + 2;
    }
}

static volatile bool s_cancel_req;

static int wifi_http(const char *method, const char *path, const char *extra_headers,
                     const uint8_t *body, size_t body_len,
                     char *rx, int rxcap, int timeout_ms, int64_t *date_out) {
    if (date_out) *date_out = 0;
    if (!netcfg_connected()) return -1;
    char url[192];
    snprintf(url, sizeof(url), "%s%s", CLOUD_BASE, path);
    bool is_post = method && strcmp(method, "POST") == 0;
    wifirx_t wrx = { rx, rxcap, 0, &s_cancel_req, 0 };
    if (rx && rxcap > 0) rx[0] = 0;
    esp_http_client_config_t cfg = {
        .url = url,
        .method = is_post ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .timeout_ms = timeout_ms,
        .disable_auto_redirect = true,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_data = &wrx,
        .event_handler = wifi_event,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    if (extra_headers && *extra_headers)
        wifi_set_extra_headers(c, extra_headers);
    int code = -1;
    if (is_post && body && body_len > 0) {
        /* Chunked manual POST: writing a big body in one mbedtls_ssl_write
         * makes the hardware AES DMA path allocate 2x1600 B internal blocks
         * per TLS record, which can fail on this tight internal RAM build.
         * 512-byte writes keep each AES scratch allocation small while still
         * sending Content-Length correctly. */
        esp_http_client_set_header(c, "Content-Type", "application/json");
        esp_err_t err = esp_http_client_open(c, (int)body_len);
        if (err == ESP_OK) {
            size_t off = 0;
            while (off < body_len) {
                if (s_cancel_req) { err = ESP_FAIL; break; }
                int n = (int)((body_len - off) > 512 ? 512 : (body_len - off));
                int w = esp_http_client_write(c, (const char *)body + off, n);
                if (w <= 0) { err = ESP_FAIL; break; }
                off += (size_t)w;
            }
            if (err == ESP_OK) {
                int64_t hlen = esp_http_client_fetch_headers(c);
                if (hlen < 0) err = ESP_FAIL;
            }
            if (err == ESP_OK) {
                code = esp_http_client_get_status_code(c);
                int total = 0;
                char drain[64];
                int rd_err = 0;
                for (;;) {
                    int r;
                    if (rx && rxcap > 0 && total < rxcap - 1) {
                        r = esp_http_client_read(c, rx + total, rxcap - 1 - total);
                    } else {
                        r = esp_http_client_read(c, drain, (int)sizeof(drain));
                    }
                    if (r < 0) { rd_err = 1; break; }
                    if (r == 0) break;
                    if (rx && rxcap > 0 && total < rxcap - 1)
                        total += r;
                }
                if (rx && rxcap > 0) rx[total < rxcap ? total : rxcap - 1] = 0;
                if (rd_err) code = -1;
            }
            esp_http_client_close(c);
        }
    } else {
        if (is_post) {
            esp_http_client_set_header(c, "Content-Type", "application/json");
            esp_http_client_set_post_field(c,
                (const char *)(body ? body : (const uint8_t *)""), (int)body_len);
        }
        esp_err_t err = esp_http_client_perform(c);
        code = err == ESP_OK ? esp_http_client_get_status_code(c) : -1;
        if (rx && rxcap > 0) rx[wrx.len < rxcap ? wrx.len : rxcap - 1] = 0;
    }
    esp_http_client_cleanup(c);
    if (code > 0 && date_out) *date_out = wrx.date_epoch;
    if (code <= 0) ESP_LOGW(TAG, "wifi http transport failed");
    return code > 0 ? code : -1;
}

static int cell_http(const char *method, const char *path, const char *extra_headers,
                     const uint8_t *body, size_t body_len,
                     char *rx, int rxcap, int timeout_ms, int64_t *date_out) {
    if (date_out) *date_out = 0;
    if (!ml307c_online()) return -1;
    int code = 0, total = 0;
    int cap = rxcap > 1 ? rxcap - 1 : 0;
    int64_t date_ep = 0;
    int rc = ml307c_http_request_ex(method, path, extra_headers,
                                    (const char *)(body ? body : (const uint8_t *)""),
                                    (int)body_len, rx, cap, &code, &total, timeout_ms,
                                    &date_ep);
    if (rc != 0 || code <= 0) return -1;
    if (date_out) *date_out = date_ep;
    if (rx && rxcap > 0) {
        int n = total < cap ? total : cap;
        if (n < 0) n = 0;
        rx[n] = 0;
    }
    return code;
}

static int cloud_http_request(const char *what, const char *method, const char *path,
                              const char *extra_headers,
                              const uint8_t *body, size_t body_len,
                              char *rx, int rxcap, int *out_total,
                              int timeout_ms, int *route_out) {
    int route = s_route;
    *route_out = 0;
    if (out_total) *out_total = 0;
    if (rx && rxcap > 0) rx[0] = 0;
    s_cancel_req = false;
    int code = -1;
    int64_t http_date = 0;
    if (route == 1) {
        code = wifi_http(method, path, extra_headers, body, body_len, rx, rxcap,
                         timeout_ms, &http_date);
        if (code > 0) *route_out = 1;
    } else if (route == 2) {
        code = cell_http(method, path, extra_headers, body, body_len, rx, rxcap,
                         timeout_ms, &http_date);
        if (code > 0) *route_out = 2;
    } else {
        /* Small requests (GET or <=4 KiB body: healthz/time sync/register/state)
         * prefer 4G when online, then fall back to WiFi. Large uploads keep
         * WiFi-first with 4G fallback. */
        bool small = (body_len <= 4096) ||
                     (method && strcasecmp(method, "GET") == 0);
        if (small && ml307c_online()) {
            code = cell_http(method, path, extra_headers, body, body_len, rx, rxcap,
                             timeout_ms, &http_date);
            if (code > 0) *route_out = 2;
            if (code < 0 && netcfg_connected()) {
                int64_t wdate = 0;
                code = wifi_http(method, path, extra_headers, body, body_len, rx, rxcap,
                                 timeout_ms, &wdate);
                if (code > 0) { *route_out = 1; http_date = wdate; }
            }
        } else {
            if (netcfg_connected()) {
                int64_t wdate = 0;
                code = wifi_http(method, path, extra_headers, body, body_len, rx, rxcap,
                                 timeout_ms, &wdate);
                if (code > 0) { *route_out = 1; http_date = wdate; }
            }
            if (code < 0 && ml307c_online()) {
                code = cell_http(method, path, extra_headers, body, body_len, rx, rxcap,
                                 timeout_ms, &http_date);
                if (code > 0) *route_out = 2;
            }
        }
    }
    if (code > 0 && http_date >= CLOUD_TIME_VALID_MIN) {
        apply_http_date(http_date, *route_out == 2 ? "4g" : "wifi");
    }
    if (out_total && rx) {
        *out_total = (int)strlen(rx);
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_last_http = code > 0 ? code : 0;
    s_last_route = *route_out;
    xSemaphoreGive(s_mtx);
    if (code > 0)
        ESP_LOGI(TAG, "%s -> HTTP %d via %s", what, code,
                 *route_out == 1 ? "wifi" : *route_out == 2 ? "4g" : "-");
    else
        ESP_LOGW(TAG, "%s transport failed (route=%s)", what,
                 *route_out == 1 ? "wifi" : *route_out == 2 ? "4g" : "-");
    return code;
}

static bool json_bool_key(const char *json, const char *key, bool *out) {
    if (!json || !key) return false;
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (strncmp(p, "true", 4) == 0) { if (out) *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { if (out) *out = false; return true; }
    return false;
}

static bool json_u32_key(const char *json, const char *key, uint32_t *out) {
    if (!json || !key) return false;
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (!isdigit((unsigned char)*p)) return false;
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) return false;
    if (out) *out = (uint32_t)v;
    return true;
}

/* Parses a JSON string or null value for key. Returns true when the key is
 * present; *is_null is set for null, empty string for an empty value. */
static bool json_str_key(const char *json, const char *key, char *out,
                         size_t cap, bool *is_null) {
    if (is_null) *is_null = false;
    if (out && cap) out[0] = 0;
    if (!json || !key) return false;
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (strncmp(p, "null", 4) == 0) {
        if (is_null) *is_null = true;
        return true;
    }
    if (*p != '"') return false;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) c = *p++;
        if (out && n + 1 < cap) out[n++] = c;
    }
    if (out && cap) out[n] = 0;
    return *p == '"';
}

/* ------------------------------------------------------------------ */
/* Track revision sync (Device API v2 §11.7)                           */
/* ------------------------------------------------------------------ */

static bool json_num_key(const char *json, const char *key, double *out);

static bool json_bool_or_num_key(const char *json, const char *key, bool *out) {
    if (json_bool_key(json, key, out)) return true;
    double v = 0;
    if (json_num_key(json, key, &v)) {
        if (out) *out = (v != 0.0);
        return true;
    }
    return false;
}

static bool json_num_key(const char *json, const char *key, double *out) {
    if (!json || !key) return false;
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (!strchr("-+0123456789.", *p)) return false;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p || !isfinite(v)) return false;
    if (out) *out = v;
    return true;
}

static const char *json_array_start(const char *json, const char *key) {
    if (!json || !key) return NULL;
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '[') return NULL;
    return p + 1;
}

static int json_float_array(const char *json, const char *key, float *out, int max) {
    const char *p = json_array_start(json, key);
    if (!p) return -1;
    int n = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']') return n;
        char *end = NULL;
        double v = strtod(p, &end);
        if (end == p) return -1;
        if (!isfinite(v)) return -1;
        if (n < max) out[n++] = (float)v;
        p = end;
    }
    return n;
}

static int json_points_array(const char *json, const char *key, pt_t *out, int max) {
    const char *p = json_array_start(json, key);
    if (!p) return -1;
    int n = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' ||
               *p == ',' || *p == '[') p++;
        if (*p == ']' || !*p) break;
        char *e1 = NULL;
        double x = strtod(p, &e1);
        if (e1 == p) return -1;
        p = e1;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        char *e2 = NULL;
        double y = strtod(p, &e2);
        if (e2 == p) return -1;
        p = e2;
        if (!isfinite(x) || !isfinite(y)) return -1;
        if (n < max) { out[n].x = (float)x; out[n].y = (float)y; }
        n++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == ']') p++;    /* close pair */
        if (n >= max) break;
    }
    return n;
}

static const char *json_obj_end(const char *p) {
    if (!p || *p != '{') return NULL;
    int depth = 0;
    bool in_str = false, esc = false;
    for (; *p; p++) {
        char c = *p;
        if (in_str) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') { in_str = true; continue; }
        if (c == '{') depth++;
        else if (c == '}') {
            depth--;
            if (depth == 0) return p;
        }
    }
    return NULL;
}

static int parse_state_tracks(const char *js, cloud_state_track_t *out, int max) {
    if (!out || max <= 0) return 0;
    const char *p = strstr(js, "\"tracks\"");
    if (!p) return 0;
    const char *c = strchr(p, ':');
    if (!c) return 0;
    p = c + 1;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '[') return 0;
    p++;
    int n = 0;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']' || !*p) break;
        if (*p != '{') { p++; continue; }
        const char *e = json_obj_end(p);
        if (!e) break;
        size_t len = (size_t)(e - p + 1);
        char obj[512];
        if (len < sizeof(obj)) {
            memcpy(obj, p, len);
            obj[len] = 0;
            char us[40] = "", rs[40] = "", ns[48] = "";
            bool nul = false;
            bool hu = json_str_key(obj, "track_uuid", us, sizeof us, &nul);
            bool hr = json_str_key(obj, "revision_id", rs, sizeof rs, &nul);
            uint32_t ver = 0;
            bool hv = json_u32_key(obj, "version", &ver);
            json_str_key(obj, "name", ns, sizeof ns, &nul);
            rb_uuid_t id, rev;
            if (hu && hr && hv && ver > 0 &&
                rb_uuid_parse(us, &id) && rb_uuid_parse(rs, &rev) &&
                !rb_uuid_is_zero(&id) && !rb_uuid_is_zero(&rev)) {
                cloud_state_track_t *ct = &out[n++];
                memset(ct, 0, sizeof(*ct));
                ct->id = id;
                ct->rev_id = rev;
                ct->version = ver;
                snprintf(ct->name, sizeof(ct->name), "%s", ns);
                uint32_t lid = 0;
                if (json_u32_key(obj, "local_id", &lid)) ct->local_id = (int)lid;
            }
        }
        p = e + 1;
    }
    return n;
}

static void track_ui_bump_locked(void) {
    s_track_ui_gen++;
}

static bool track_find_cloud_locked(const rb_uuid_t *id, cloud_state_track_t *out) {
    if (!id || !s_ctracks) return false;
    for (int i = 0; i < s_ctracks_n; i++) {
        if (rb_uuid_equal(&s_ctracks[i].id, id)) {
            if (out) *out = s_ctracks[i];
            return true;
        }
    }
    return false;
}

const char *cloud_sync_track_state_name(cloud_track_state_t st) {
    switch (st) {
    case CLOUD_TRACK_SYNCED: return "SYNCED";
    case CLOUD_TRACK_UPDATE: return "UPDATE";
    case CLOUD_TRACK_SYNCING: return "SYNCING";
    case CLOUD_TRACK_LOCAL_ONLY: return "LOCAL";
    case CLOUD_TRACK_LOCAL_NEWER: return "LOCAL NEWER";
    default: return "UNKNOWN";
    }
}

cloud_track_state_t cloud_sync_track_state(const track_t *t) {
    if (!t) return CLOUD_TRACK_UNKNOWN;
    cloud_track_state_t st = CLOUD_TRACK_UNKNOWN;
    if (!s_mtx) return CLOUD_TRACK_UNKNOWN;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_track_syncing_valid && rb_uuid_equal(&s_track_syncing_id, &t->id)) {
        st = CLOUD_TRACK_SYNCING;
    } else if (!s_bound_known || !s_bound || !s_ctracks_valid) {
        st = CLOUD_TRACK_UNKNOWN;
    } else {
        cloud_state_track_t ct;
        if (!track_find_cloud_locked(&t->id, &ct)) {
            st = CLOUD_TRACK_LOCAL_ONLY;
        } else if (rb_uuid_equal(&ct.rev_id, &t->rev_id)) {
            st = CLOUD_TRACK_SYNCED;
        } else if (ct.version < t->revision) {
            st = CLOUD_TRACK_LOCAL_NEWER;
        } else {
            st = CLOUD_TRACK_UPDATE;
        }
    }
    xSemaphoreGive(s_mtx);
    return st;
}

uint32_t cloud_sync_track_ui_gen(void) {
    if (!s_mtx) return 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    uint32_t v = s_track_ui_gen;
    xSemaphoreGive(s_mtx);
    return v;
}

bool cloud_sync_track_sync_busy(void) {
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool b = s_track_manual || s_track_job || s_track_pending || s_track_syncing_valid;
    xSemaphoreGive(s_mtx);
    return b;
}

bool cloud_sync_track_sync_pending(void) {
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool b = s_track_pending || s_track_job;
    xSemaphoreGive(s_mtx);
    return b;
}

void cloud_sync_request_track_sync(bool force) {
    if (!s_inited || !s_mtx) return;
    if (g.power_save) { queue_toast("POWER SAVE"); return; }
    bool net = netcfg_connected() || ml307c_online();
    if (!net) { queue_toast("NO NETWORK"); return; }
    if (cloud_sync_bound_known() && !cloud_sync_bound()) {
        queue_toast("NOT BOUND");
        return;
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_track_manual = true;
    s_track_force_mode = force;
    s_track_manual_need_state = true;
    s_track_manual_err = false;
    s_track_manual_updates = 0;
    s_track_next_us = 0;
    s_track_backoff_s = CLOUD_TRACK_BACKOFF_MIN;
    s_track_scan_needed = true;
    s_track_fail_skip_valid = false;
    s_reg_next_us = 0;
    s_reg_backoff_s = CLOUD_BACKOFF_MIN;
    s_state_next_us = 0;
    s_state_backoff_s = CLOUD_BACKOFF_MIN;
    track_ui_bump_locked();
    xSemaphoreGive(s_mtx);
    queue_toast("SYNCING TRACKS...");
    if (s_task) xTaskNotifyGive(s_task);
}

static bool track_apply_blocked(void) {
    switch (g.cur) {
    case SC_RACING:
    case SC_RACING_RECORDED:
    case SC_NEW_TRACK_MARK_START:
    case SC_SECTION_MARKING:
    case SC_REC_LAP_SELECT:
    case SC_REC_PREVIEW:
        return true;
    default:
        break;
    }
    /* Track Start edit page may apply cloud track updates while merely
     * browsing the 7-item menu; only an open field editor blocks them.
     * (Entering from Track List pre-inits the engine with running=true, so
     * ignore that idle flag on this page.) */
    if (screens_track_edit_locked()) return true;
    if (g.cur != SC_TRACK_START && g.engine_valid && g.engine.running) return true;
    if (race_store_active()) return true;
    return false;
}

static int op_track_http_get(const char *what, const char *path, const char *xh,
                             char *rx, int rxcap, int *route_out) {
    int route = s_route;
    *route_out = 0;
    if (rx && rxcap > 0) rx[0] = 0;
    s_cancel_req = false;
    int code = -1;
    int64_t http_date = 0;
    if (route == 1) {
        code = wifi_http("GET", path, xh, NULL, 0, rx, rxcap,
                         CLOUD_TRACK_TIMEOUT_MS, &http_date);
        if (code > 0) *route_out = 1;
    } else if (route == 2) {
        code = cell_http("GET", path, xh, NULL, 0, rx, rxcap,
                         CLOUD_TRACK_TIMEOUT_MS, &http_date);
        if (code > 0) *route_out = 2;
    } else {
        /* Track payload ~15-20KB: prefer WiFi STA when connected, else 4G. */
        if (netcfg_connected()) {
            code = wifi_http("GET", path, xh, NULL, 0, rx, rxcap,
                             CLOUD_TRACK_TIMEOUT_MS, &http_date);
            if (code > 0) *route_out = 1;
        }
        if (code < 0 && ml307c_online()) {
            int64_t cdate = 0;
            code = cell_http("GET", path, xh, NULL, 0, rx, rxcap,
                             CLOUD_TRACK_TIMEOUT_MS, &cdate);
            if (code > 0) { *route_out = 2; http_date = cdate; }
        }
    }
    if (code > 0 && http_date >= CLOUD_TIME_VALID_MIN)
        apply_http_date(http_date, *route_out == 2 ? "4g" : "wifi");
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_last_http = code > 0 ? code : 0;
    s_last_route = *route_out;
    xSemaphoreGive(s_mtx);
    ESP_LOGI(TAG, "%s -> HTTP %d via %s", what, code,
             *route_out == 1 ? "wifi" : *route_out == 2 ? "4g" : "-");
    return code;
}

static int op_download_track(const rb_uuid_t *id, char *rx, int rxcap, int *route_out) {
    char idbuf[40], path[160], xh[96];
    rb_uuid_format(id, idbuf, sizeof idbuf);
    snprintf(path, sizeof(path), "/api/device/v2/devices/%s/tracks/%s", s_uid, idbuf);
    snprintf(xh, sizeof(xh), "X-Device-Secret: %s\r\n", s_secret);
    return op_track_http_get("track", path, xh, rx, rxcap, route_out);
}

/* Main-task apply: validate/parse downloaded track JSON and write in place. */
static bool apply_cloud_track_payload(const char *js, const rb_uuid_t *req_id,
                                      const rb_uuid_t *req_rev, uint32_t req_ver,
                                      char *name_out, size_t name_cap) {
    if (!js) return false;
    bool okb = true;
    if (json_bool_key(js, "ok", &okb) && !okb) return false;

    char uid_s[40] = "", rev_s[40] = "", parent_s[40] = "", name[48] = "";
    bool nul = false;
    if (!json_str_key(js, "track_uuid", uid_s, sizeof uid_s, &nul)) return false;
    if (!json_str_key(js, "revision_id", rev_s, sizeof rev_s, &nul)) return false;
    json_str_key(js, "name", name, sizeof name, &nul);
    uint32_t ver = 0;
    if (!json_u32_key(js, "version", &ver) || ver == 0) return false;
    rb_uuid_t id, rev_uuid, parent;
    rb_uuid_clear(&parent);
    if (!rb_uuid_parse(uid_s, &id) || !rb_uuid_parse(rev_s, &rev_uuid) ||
        rb_uuid_is_zero(&id) || rb_uuid_is_zero(&rev_uuid)) return false;
    if (!rb_uuid_equal(&id, req_id) || !rb_uuid_equal(&rev_uuid, req_rev) || ver != req_ver)
        return false;
    if (json_str_key(js, "parent_revision_id", parent_s, sizeof parent_s, &nul) &&
        parent_s[0]) {
        if (!rb_uuid_parse(parent_s, &parent)) return false;
    }
    const char *payload = strstr(js, "\"payload\"");
    if (!payload) return false;
    char p_uid[40] = "", p_rev[40] = "";
    if (json_str_key(payload, "uuid", p_uid, sizeof p_uid, &nul) && p_uid[0]) {
        rb_uuid_t pu;
        if (!rb_uuid_parse(p_uid, &pu) || !rb_uuid_equal(&pu, &id)) return false;
    }
    if (json_str_key(payload, "revision_id", p_rev, sizeof p_rev, &nul) && p_rev[0]) {
        rb_uuid_t pr;
        if (!rb_uuid_parse(p_rev, &pr) || !rb_uuid_equal(&pr, &rev_uuid)) return false;
    }

    track_t *old = (track_t *)heap_caps_calloc(1, sizeof(track_t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    track_t *nt = (track_t *)heap_caps_calloc(1, sizeof(track_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    pt_t *pts = NULL;
    bool ret = false;
    if (!old || !nt) goto done;
    int slot = tstore_find_slot_by_uuid(&id, old);
    if (slot < 0) {
        ESP_LOGW(TAG, "cloud track uuid not local; skipping");
        goto done;
    }

    bool geo = false;
    json_bool_or_num_key(payload, "geo", &geo);
    double glat0 = old->glat0, glon0 = old->glon0, nscale = old->nscale, nox = old->nox, noy = old->noy;
    bool h_glat = json_num_key(payload, "glat0", &glat0);
    bool h_glon = json_num_key(payload, "glon0", &glon0);
    bool h_nscale = json_num_key(payload, "nscale", &nscale);
    bool h_nox = json_num_key(payload, "nox", &nox);
    bool h_noy = json_num_key(payload, "noy", &noy);
    if (geo) {
        if (!h_glat || !h_glon || !h_nscale || !h_nox || !h_noy) goto done;
        if (!isfinite(glat0) || !isfinite(glon0) || fabs(glat0) > 90.0 || fabs(glon0) > 180.0)
            goto done;
        if (!isfinite(nscale) || nscale <= 1e-9 || !isfinite(nox) || !isfinite(noy)) goto done;
    } else {
        if (!isfinite(glat0)) glat0 = old->glat0;
        if (!isfinite(glon0)) glon0 = old->glon0;
        if (!isfinite(nscale) || nscale <= 0) nscale = old->nscale;
        if (!isfinite(nox)) nox = old->nox;
        if (!isfinite(noy)) noy = old->noy;
    }

    double width = old->widthM > 0 ? old->widthM : 5.0;
    if (json_num_key(payload, "width", &width) && isfinite(width)) {
        if (width < 1.0) width = 1.0;
        if (width > 50.0) width = 50.0;
    } else width = old->widthM > 0 ? old->widthM : 5.0;
    double sw = old->start_width > 0 ? old->start_width : width;
    if (json_num_key(payload, "start_width", &sw) && isfinite(sw)) {
        if (sw < 1.0) sw = 1.0;
        if (sw > 50.0) sw = 50.0;
    } else sw = old->start_width > 0 ? old->start_width : width;
    double soff = old->start_offset;
    if (json_num_key(payload, "start_offset", &soff) && isfinite(soff)) {
        if (soff < -50.0) soff = -50.0;
        if (soff > 50.0) soff = 50.0;
    } else soff = old->start_offset;
    bool rev_dir = old->reverse != 0;
    json_bool_or_num_key(payload, "reverse", &rev_dir);

    double lengthm = 0;
    bool has_len = json_num_key(payload, "length_m", &lengthm);
    if (!isfinite(lengthm) || lengthm <= 0) has_len = false;
    double sf = 0;
    bool has_sf = json_num_key(payload, "start_f", &sf);
    if (has_sf) {
        if (!isfinite(sf)) { has_sf = false; }
        else {
            sf = fmod(sf, 1.0);
            if (sf < 0) sf += 1.0;
        }
    }
    double line_lat = 0, line_lon = 0, line_hdg = 0;
    bool has_line = json_num_key(payload, "line_lat", &line_lat) &&
                    json_num_key(payload, "line_lon", &line_lon) &&
                    json_num_key(payload, "line_hdg", &line_hdg) &&
                    isfinite(line_lat) && isfinite(line_lon) && isfinite(line_hdg) &&
                    fabs(line_lat) <= 90.0 && fabs(line_lon) <= 180.0 && fabs(line_hdg) < 100.0;

    float secs[MAX_SECTIONS];
    memcpy(secs, old->sections, sizeof secs);
    int nsec = json_float_array(payload, "sections", secs, MAX_SECTIONS);
    if (nsec < 0) {
        nsec = old->nsec;
        if (nsec < 0) nsec = 0;
        if (nsec > MAX_SECTIONS) nsec = MAX_SECTIONS;
    } else {
        if (nsec > MAX_SECTIONS) nsec = MAX_SECTIONS;
        for (int i = 0; i < nsec; i++) {
            if (!isfinite(secs[i]) || secs[i] < 0.0f || secs[i] > 1.0f) goto done;
        }
    }

    pts = (pt_t *)heap_caps_malloc(sizeof(pt_t) * CLOUD_TRACK_PTS_MAX,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pts) goto done;
    int npts = json_points_array(payload, "points", pts, CLOUD_TRACK_PTS_MAX);
    if (npts < 4 || npts > CLOUD_TRACK_PTS_MAX) goto done;
    float minx = 1e30f, maxx = -1e30f, miny = 1e30f, maxy = -1e30f;
    for (int i = 0; i < npts; i++) {
        if (!isfinite(pts[i].x) || !isfinite(pts[i].y) ||
            fabsf(pts[i].x) > 1e6f || fabsf(pts[i].y) > 1e6f)
            goto done;
        if (pts[i].x < minx) minx = pts[i].x;
        if (pts[i].x > maxx) maxx = pts[i].x;
        if (pts[i].y < miny) miny = pts[i].y;
        if (pts[i].y > maxy) maxy = pts[i].y;
    }
    if (maxx - minx <= 1e-7f && maxy - miny <= 1e-7f) goto done;

    *nt = *old;
    nt->N = TRK_N;
    if (name[0]) snprintf(nt->name, sizeof nt->name, "%s", name);
    nt->geo = geo;
    if (name[0] && name_out && name_cap) snprintf(name_out, name_cap, "%s", name);
    else if (name_out && name_cap) snprintf(name_out, name_cap, "%s", nt->name);
    nt->vehicle = old->vehicle;
    nt->best = old->best;
    nt->hasBest = old->hasBest;
    nt->lapTarget = old->lapTarget > 0 ? old->lapTarget : 30.0f;
    nt->maxSpeed = old->maxSpeed;
    nt->widthM = (float)width;
    nt->start_width = (float)sw;
    nt->start_offset = (float)soff;
    nt->reverse = rev_dir ? 1 : 0;
    nt->glat0 = glat0; nt->glon0 = glon0;
    nt->nscale = (float)nscale; nt->nox = (float)nox; nt->noy = (float)noy;
    nt->id = id;
    nt->rev_id = rev_uuid;
    nt->parent_rev_id = parent;
    nt->revision = ver;
    nt->store_slot = slot;
    nt->nsec = nsec;
    for (int i = 0; i < MAX_SECTIONS; i++)
        nt->sections[i] = i < nsec ? secs[i] : 0.0f;
    for (int i = 0; i < TRK_N; i++) {
        double f = (double)i * (double)npts / (double)TRK_N;
        int i0 = (int)f;
        int i1 = (i0 + 1) % npts;
        float tt = (float)(f - (double)i0);
        nt->points[i].x = pts[i0].x + (pts[i1].x - pts[i0].x) * tt;
        nt->points[i].y = pts[i0].y + (pts[i1].y - pts[i0].y) * tt;
    }
    free(pts);
    pts = NULL;

    if (has_line) {
        nt->line_lat = line_lat;
        nt->line_lon = line_lon;
        nt->line_hdg = (float)line_hdg;
    } else {
        double sfv = 0.0;
        if (has_sf) sfv = sf;
        else if (nt->geo && fabs(old->line_lat) <= 90.0 && fabs(old->line_lon) <= 180.0 &&
                 old->line_lat != 0.0 && old->line_lon != 0.0) {
            geo_ref_t gr = { nt->glat0, nt->glon0 };
            float mx, my, sd, dd;
            geo_meters(&gr, old->line_lat, old->line_lon, &mx, &my);
            pt_t q = { mx * nt->nscale + nt->nox, my * nt->nscale + nt->noy };
            if (track_project(nt, q, &sd, &dd)) {
                sfv = sd / (float)nt->N;
            }
        }
        sfv = fmod(sfv, 1.0);
        if (sfv < 0) sfv += 1.0;
        pt_t q = track_point_at(nt, (float)sfv);
        pt_t a = track_point_at(nt, (float)sfv - 0.004f);
        pt_t b = track_point_at(nt, (float)sfv + 0.004f);
        float hdg = atan2f(b.y - a.y, b.x - a.x);
        if (nt->reverse) hdg += (float)M_PI;
        float offn = nt->start_offset * nt->nscale;
        q.x += sinf(hdg) * offn;
        q.y += -cosf(hdg) * offn;
        nt->line_hdg = hdg;
        if (nt->geo && nt->nscale > 1e-9f) {
            geo_ref_t gr = { nt->glat0, nt->glon0 };
            double lat, lon;
            geo_from_meters(&gr, (q.x - nt->nox) / nt->nscale,
                            (q.y - nt->noy) / nt->nscale, &lat, &lon);
            nt->line_lat = lat;
            nt->line_lon = lon;
        } else {
            nt->line_lat = old->line_lat;
            nt->line_lon = old->line_lon;
        }
    }

    track_finalize(nt);
    if (has_len) nt->lengthM = (float)lengthm;
    else if (nt->geo) {
        float geom = track_geometry_perimeter(nt);
        nt->lengthM = geom > 1.0f ? geom : (old->lengthM > 0 ? old->lengthM : 1.0f);
    } else if (old->lengthM > 0) nt->lengthM = old->lengthM;
    if (!isfinite(nt->lengthM) || nt->lengthM <= 0) nt->lengthM = 1.0f;

    if (!tstore_save(slot, nt)) {
        ESP_LOGW(TAG, "cloud track save slot=%d failed", slot);
        goto done;
    }
    for (int i = 0; i < g.ntracks; i++) {
        if (g.tracks[i].store_slot == slot || rb_uuid_equal(&g.tracks[i].id, &id))
            g.tracks[i] = *nt;
    }
    if (g.engine_valid && g.engine.track &&
        (g.engine.track->store_slot == slot || rb_uuid_equal(&g.engine.track->id, &id)))
        *g.engine.track = *nt;
    screens_tracks_changed();
    ESP_LOGI(TAG, "cloud track applied '%s' slot=%d rev=%u", nt->name, slot,
             (unsigned)nt->revision);
    ret = true;
done:
    if (pts) free(pts);
    if (nt) free(nt);
    if (old) free(old);
    return ret;
}

static void track_fail_locked(int code, const rb_uuid_t *id) {
    s_track_job = false;
    s_track_syncing_valid = false;
    if (code == 404 && id) {
        s_track_fail_skip_valid = true;
        s_track_fail_skip_id = *id;
    }
    int b = s_track_backoff_s;
    s_track_backoff_s = next_backoff(b);
    s_track_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
    s_track_scan_needed = true;
    if (s_track_manual) {
        s_track_manual_err = true;
        s_track_manual_need_state = false;
    }
    track_ui_bump_locked();
}

static bool cloud_scan_queue_job(void) {
    bool queued = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_track_pending && !s_track_job && s_ctracks_valid && s_bound_known && s_bound) {
        bool force = s_track_manual && s_track_force_mode;
        for (int i = 0; i < g.ntracks; i++) {
            track_t *t = &g.tracks[i];
            if (s_track_fail_skip_valid && rb_uuid_equal(&s_track_fail_skip_id, &t->id))
                continue;
            cloud_state_track_t ct;
            if (!track_find_cloud_locked(&t->id, &ct)) continue;
            if (rb_uuid_equal(&ct.rev_id, &t->rev_id)) continue;
            bool need = (ct.version < t->revision) ? force : true;
            if (!need) continue;
            s_track_job = true;
            s_track_job_id = ct.id;
            s_track_job_rev = ct.rev_id;
            s_track_job_ver = ct.version;
            s_track_job_force = force;
            s_track_job_manual = s_track_manual;
            s_track_syncing_valid = true;
            s_track_syncing_id = ct.id;
            s_track_scan_needed = false;
            queued = true;
            track_ui_bump_locked();
            break;
        }
        if (!queued) s_track_scan_needed = false;
    }
    xSemaphoreGive(s_mtx);
    if (queued && s_task) xTaskNotifyGive(s_task);
    return queued;
}

static void track_manual_finish(bool err, const char *err_msg) {
    int updates = 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    updates = s_track_manual_updates;
    s_track_manual = false;
    s_track_manual_need_state = false;
    s_track_manual_err = false;
    s_track_force_mode = false;
    s_track_manual_updates = 0;
    track_ui_bump_locked();
    xSemaphoreGive(s_mtx);
    if (err) queue_toast(err_msg && *err_msg ? err_msg : "TRACK SYNC FAILED");
    else queue_toast(updates > 0 ? "CLOUD TRACKS SYNCED" : "TRACKS UP TO DATE");
}

/* ------------------------------------------------------------------ */
/* HTTP operations: register / state / upload                          */
/* ------------------------------------------------------------------ */

static void set_bound_state(bool known, bool bound) {
    bool changed = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_bound_known != known || s_bound != bound) changed = true;
    s_bound_known = known;
    s_bound = bound;
    if (known && changed) s_nvs_dirty |= NVS_DIRTY_BOUND;
    if (known && !bound && s_account[0]) {
        s_account[0] = 0;
        s_nvs_dirty |= NVS_DIRTY_META;
    }
    xSemaphoreGive(s_mtx);
}

static void set_account_field(bool present, const char *name) {
    if (!present) return;   /* old server without account field: keep cache */
    char clean[CLOUD_ACCOUNT_MAX];
    snprintf(clean, sizeof clean, "%s", name ? name : "");
    /* Keep only printable non-control username characters. */
    for (size_t i = 0; clean[i]; i++) {
        unsigned char c = (unsigned char)clean[i];
        if (c < 0x20 || c == 0x7f) clean[i] = '?';
    }
    bool changed = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (strcmp(s_account, clean) != 0) {
        snprintf(s_account, sizeof s_account, "%s", clean);
        s_nvs_dirty |= NVS_DIRTY_META;
        changed = true;
    }
    xSemaphoreGive(s_mtx);
    (void)changed;
}

static void mark_sync_time(void) {
    time_t now = time(NULL);
    if ((int64_t)now < CLOUD_TIME_VALID_MIN) return;   /* RTC not set yet */
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_sync_time = (int64_t)now;
    s_nvs_dirty |= NVS_DIRTY_META;
    xSemaphoreGive(s_mtx);
}

static void update_scalar_field(uint32_t *field, uint32_t v) {
    if (v && *field != v) {
        *field = v;
        s_nvs_dirty |= NVS_DIRTY_SCALARS;
    }
}

static bool mark_local_uuid_uploaded(const rb_uuid_t *id) {
    /* Called from the PSRAM-stack worker: memory-only (local existence is
     * checked/pruned later by the main-task poll). */
    bool changed = false;
    if (!s_mtx || !s_recs) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int idx = rec_find_locked(id);
    if (idx < 0 || s_recs[idx].state != CLOUD_ST_UPLOADED || s_recs[idx].err != CLOUD_ERR_NONE) {
        rec_set_locked(id, CLOUD_ST_UPLOADED, CLOUD_ERR_NONE);
        s_nvs_dirty |= NVS_DIRTY_REC;
        changed = true;
    }
    xSemaphoreGive(s_mtx);
    return changed;
}

static int op_register(void) {
    char body[192];
    int blen = snprintf(body, sizeof(body),
        "{\"device_uid\":\"%s\",\"board\":\"%s\",\"fw\":\"%s\"}",
        s_uid, CLOUD_BOARD, CLOUD_FW);
    char xh[96];
    snprintf(xh, sizeof(xh), "X-Device-Secret: %s\r\n", s_secret);
    int route = 0;
    char path[96];
    snprintf(path, sizeof(path), "/api/device/v2/register");
    int code = cloud_http_request("register", "POST", path, xh,
                                  (const uint8_t *)body, (size_t)blen,
                                  (char *)s_rx, CLOUD_RX_CAP, NULL,
                                  CLOUD_REG_TIMEOUT_MS, &route);
    bool bound = false;
    bool have_bound = false;
    if (code == 200 && s_rx) {
        const char *js = (const char *)s_rx;
        have_bound = json_bool_key(js, "bound", &bound);
        if (have_bound) set_bound_state(true, bound);
        char acct[CLOUD_ACCOUNT_MAX];
        bool acct_null = false;
        bool have_acct = json_str_key(js, "account", acct, sizeof acct, &acct_null);
        if (have_bound && !bound) set_account_field(true, "");
        else if (have_acct) set_account_field(true, acct_null ? "" : acct);
        mark_sync_time();
        set_status_msg(bound ? "REGISTER OK BOUND" : "REGISTER OK UNBOUND");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_NONE;
        s_reg_ok = true;
        xSemaphoreGive(s_mtx);
    } else if (code == 401) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_reg_ok = false;
        xSemaphoreGive(s_mtx);
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_AUTH;
        xSemaphoreGive(s_mtx);
        set_status_msg("REGISTER AUTH FAILED");
    } else if (code > 0) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_HTTP;
        s_reg_ok = false;
        xSemaphoreGive(s_mtx);
        set_status_msg("REGISTER FAILED");
    } else {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_NET;
        s_reg_ok = false;
        xSemaphoreGive(s_mtx);
        set_status_msg("REGISTER NO NETWORK");
    }
    return code;
}

static int op_state(void) {
    char path[128];
    snprintf(path, sizeof(path), "/api/device/v2/devices/%s/state", s_uid);
    char xh[96];
    snprintf(xh, sizeof(xh), "X-Device-Secret: %s\r\n", s_secret);
    int route = 0;
    int code = cloud_http_request("state", "GET", path, xh, NULL, 0,
                                  (char *)s_rx, CLOUD_RX_CAP, NULL,
                                  CLOUD_STATE_TIMEOUT_MS, &route);
    if (code == 200 && s_rx) {
        const char *js = (const char *)s_rx;
        bool bound = false;
        bool have_bound = json_bool_key(js, "bound", &bound);
        if (have_bound) set_bound_state(true, bound);
        char acct[CLOUD_ACCOUNT_MAX];
        bool acct_null = false;
        bool have_acct = json_str_key(js, "account", acct, sizeof acct, &acct_null);
        if (have_bound && !bound) set_account_field(true, "");
        else if (have_acct) set_account_field(true, acct_null ? "" : acct);
        mark_sync_time();
        uint32_t rev = 0, dv = 0;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (json_u32_key(js, "revision", &rev)) update_scalar_field(&s_revision, rev);
        if (json_u32_key(js, "data_version", &dv)) update_scalar_field(&s_dataver, dv);
        s_last_err = CLOUD_ERR_NONE;
        xSemaphoreGive(s_mtx);
        /* Reconcile every session_uuid listed in the state response. */
        bool rec_changed = false;
        const char *p = js;
        while ((p = strstr(p, "\"session_uuid\"")) != NULL) {
            const char *q = strchr(p + 14, ':');
            if (!q) break;
            q++;
            while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
            if (*q != '"') { p += 14; continue; }
            q++;
            const char *e = strchr(q, '"');
            if (!e || e - q >= 40) break;
            char ubuf[40];
            memcpy(ubuf, q, (size_t)(e - q));
            ubuf[e - q] = 0;
            rb_uuid_t u;
            if (rb_uuid_parse(ubuf, &u) && mark_local_uuid_uploaded(&u)) rec_changed = true;
            p = e + 1;
        }
        (void)rec_changed;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (have_bound && bound) {
            int nt = parse_state_tracks(js, s_ctracks, CLOUD_TRACK_MAX);
            s_ctracks_n = nt;
            s_ctracks_valid = true;
            s_track_scan_needed = true;
            s_track_next_us = 0;
            s_track_backoff_s = CLOUD_TRACK_BACKOFF_MIN;
            s_track_fail_skip_valid = false;
            if (s_track_manual && s_track_manual_need_state)
                s_track_manual_need_state = false;
            track_ui_bump_locked();
        } else if (have_bound && !bound) {
            s_ctracks_n = 0;
            s_ctracks_valid = false;
            s_track_job = false;
            s_track_pending = false;
            s_track_syncing_valid = false;
            s_track_scan_needed = false;
            if (s_track_manual) {
                s_track_manual_err = true;
                s_track_manual_need_state = false;
            }
            track_ui_bump_locked();
        }
        xSemaphoreGive(s_mtx);
        set_status_msg("STATE OK");
    } else if (code == 401) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_AUTH;
        xSemaphoreGive(s_mtx);
        set_status_msg("STATE AUTH FAILED");
    } else if (code > 0) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_HTTP;
        xSemaphoreGive(s_mtx);
        set_status_msg("STATE FAILED");
    } else {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_NET;
        xSemaphoreGive(s_mtx);
        set_status_msg("STATE NO NETWORK");
    }
    if (code != 200) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (s_track_manual && s_track_manual_need_state) {
            s_track_manual_need_state = false;
            s_track_manual_err = true;
            track_ui_bump_locked();
        }
        xSemaphoreGive(s_mtx);
    }
    return code;
}

/* ---- CSV -> gzip -> base64 ---------------------------------------- */

static int64_t cloud_lap1_cutoff_ms(int slot, const race_hdr_t *h) {
    if (!h || h->lap_count < 1) return 0;
    race_lap_t lap;
    if (!race_store_get_lap(slot, 1, &lap) || lap.time <= 0.0f) return 0;
    int64_t last = -1;
    if (lap.samples > 0 && lap.sample_end < h->sample_count) {
        race_sample_v2_t sm;
        if (race_store_read_sample_v2(slot, (int)lap.sample_end, &sm) &&
            sm.lap == 1 && (sm.flags & 1))
            last = sm.t_ms;
    }
    if (last < 0) {
        const uint32_t CHUNK = 512;
        race_sample_v2_t *buf = (race_sample_v2_t *)heap_caps_malloc(
            sizeof(race_sample_v2_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            for (uint32_t off = 0; off < h->sample_count; ) {
                uint32_t want = h->sample_count - off;
                if (want > CHUNK) want = CHUNK;
                uint32_t got = race_store_read_samples(slot, off, want, buf);
                if (!got) break;
                for (uint32_t k = 0; k < got; k++)
                    if (buf[k].lap == 1 && (buf[k].flags & 1)) last = buf[k].t_ms;
                off += got;
            }
            free(buf);
        }
    }
    if (last < 0) return 0;
    int64_t cut = last - (int64_t)(lap.time * 1000.0f);
    return cut > 0 ? cut : 0;
}

typedef struct {
    dynbuf *out;
    uint8_t carry[3];
    int ncarry;
    uint32_t gzip_bytes;
    uint32_t gzip_crc;
    bool ok;
} b64ctx_t;

static const char *B64_TAB =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static bool b64_emit(void *ctx, const uint8_t *data, size_t len) {
    b64ctx_t *c = (b64ctx_t *)ctx;
    if (!c || !c->ok) return false;
    c->gzip_crc = cloud_crc32(c->gzip_crc, data, len);
    c->gzip_bytes += (uint32_t)len;
    for (size_t i = 0; i < len; i++) {
        c->carry[c->ncarry++] = data[i];
        if (c->ncarry == 3) {
            uint32_t v = ((uint32_t)c->carry[0] << 16) |
                         ((uint32_t)c->carry[1] << 8) | c->carry[2];
            char o[4] = { B64_TAB[(v >> 18) & 63], B64_TAB[(v >> 12) & 63],
                          B64_TAB[(v >> 6) & 63], B64_TAB[v & 63] };
            db_raw(c->out, o, 4);
            if (!c->out->ok) { c->ok = false; return false; }
            c->ncarry = 0;
        }
    }
    return true;
}

static void b64_flush(b64ctx_t *c) {
    if (!c || !c->ok) return;
    if (c->ncarry == 1) {
        uint32_t v = (uint32_t)c->carry[0] << 16;
        char o[4] = { B64_TAB[(v >> 18) & 63], B64_TAB[(v >> 12) & 63], '=', '=' };
        db_raw(c->out, o, 4);
    } else if (c->ncarry == 2) {
        uint32_t v = ((uint32_t)c->carry[0] << 16) | ((uint32_t)c->carry[1] << 8);
        char o[4] = { B64_TAB[(v >> 18) & 63], B64_TAB[(v >> 12) & 63],
                      B64_TAB[(v >> 6) & 63], '=' };
        db_raw(c->out, o, 4);
    }
    c->ncarry = 0;
    if (!c->out->ok) c->ok = false;
}

typedef struct {
    rb_gzip_t *gz;
    uint32_t bytes;
    uint32_t crc;
    uint32_t yield_bytes;
} csvsink_t;

static bool csv_write(csvsink_t *s, const char *line, int n) {
    if (n <= 0) return true;
    s->bytes += (uint32_t)n;
    s->yield_bytes += (uint32_t)n;
    s->crc = cloud_crc32(s->crc, (const uint8_t *)line, (size_t)n);
    bool ok = rb_gzip_write(s->gz, (const uint8_t *)line, (size_t)n);
    if (s->yield_bytes >= 8192) {
        s->yield_bytes = 0;
        /* Let the idle task feed the task watchdog during long builds. */
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return ok;
}

/* Shared canonical track JSON object used by both session upload snapshots
 * and single-track upload (API_V2.md 11.8):
 * {"local_id":N,"payload":{"id":N,"uuid":...,...,"points":[[x,y],...]}} */
static void append_track_payload(dynbuf *body, const track_t *tr, int slot) {
    char tuuid[40], trev[40], tpar[40];
    rb_uuid_format(&tr->id, tuuid, sizeof(tuuid));
    rb_uuid_format(&tr->rev_id, trev, sizeof(trev));
    bool has_parent = !rb_uuid_is_zero(&tr->parent_rev_id);
    if (has_parent) rb_uuid_format(&tr->parent_rev_id, tpar, sizeof(tpar));
    float start_f = 0;
    if (tr->geo && tr->nscale > 1e-9f) {
        geo_ref_t r = { tr->glat0, tr->glon0 };
        float mx, my, sdist, ddist;
        geo_meters(&r, tr->line_lat, tr->line_lon, &mx, &my);
        pt_t q = { mx * tr->nscale + tr->nox, my * tr->nscale + tr->noy };
        if (track_project(tr, q, &sdist, &ddist)) start_f = sdist / (float)tr->N;
    }
    db_printf(body, "{\"local_id\":%d,\"payload\":{\"id\":%d,"
                    "\"uuid\":\"%s\",\"version\":%u,\"revision_id\":\"%s\",",
              slot, slot, tuuid, (unsigned)tr->revision, trev);
    if (has_parent) db_printf(body, "\"parent_revision_id\":\"%s\",", tpar);
    db_puts(body, "\"name\":");
    db_json_str(body, tr->name);
    db_printf(body, ",\"geo\":%s,\"length_m\":%.1f,\"width\":%.1f,"
                    "\"start_width\":%.1f,\"start_f\":%.4f,\"reverse\":%s,"
                    "\"start_offset\":%.2f,\"glat0\":%.7f,\"glon0\":%.7f,"
                    "\"nscale\":%.9f,\"nox\":%.6f,\"noy\":%.6f,\"sections\":[",
              tr->geo ? "true" : "false", (double)tr->lengthM, (double)tr->widthM,
              (double)tr->start_width, (double)start_f,
              tr->reverse ? "true" : "false",
              (double)tr->start_offset, tr->glat0, tr->glon0,
              (double)tr->nscale, (double)tr->nox, (double)tr->noy);
    int nsec = tr->nsec;
    if (nsec > MAX_SECTIONS) nsec = MAX_SECTIONS;
    for (int i = 0; i < nsec; i++)
        db_printf(body, "%s%.5f", i ? "," : "", (double)tr->sections[i]);
    db_puts(body, "],\"points\":[");
    for (int i = 0; i < tr->N; i++)
        db_printf(body, "%s[%.4f,%.4f]", i ? "," : "",
                  (double)tr->points[i].x, (double)tr->points[i].y);
    db_puts(body, "]}}");
}

static bool build_payload_for_session(const rb_uuid_t *id, dynbuf *body, cloud_build_t *st) {
    memset(st, 0, sizeof(*st));
    int slot = -1;
    race_hdr_t h;
    if (!race_store_find_session(id, &slot, &h)) return false;
    uint32_t nlaps = 0;
    race_lap_t *laps = race_store_load_laps(slot, &nlaps);
    track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool has_track = false;
    int tslot = -1;
    if (tr) {
        if (!rb_uuid_is_zero(&h.track_id)) {
            tslot = tstore_find_slot_by_uuid(&h.track_id, tr);
            if (tslot >= 0 && tr->N > 0) has_track = true;
        }
        if (!has_track && rb_uuid_is_zero(&h.track_id) && h.track_slot < TSTORE_EXT_SLOTS) {
            if (tstore_load(h.track_slot, tr) && tr->N > 0) {
                tslot = h.track_slot;
                has_track = true;
            }
        }
        if (!has_track && h.track_slot < TSTORE_EXT_SLOTS) {
            if (tstore_load(h.track_slot, tr) && tr->N > 0 &&
                (rb_uuid_is_zero(&tr->id) || rb_uuid_equal(&tr->id, &h.track_id))) {
                tslot = h.track_slot;
                has_track = true;
            }
        }
        if (has_track && tslot < 0) tslot = h.track_slot;
    }
    st->has_track = has_track;

    char sid[40], tid[40], rid[40], chash[65];
    rb_uuid_format(&h.session_id, sid, sizeof(sid));
    rb_uuid_format(&h.track_id, tid, sizeof(tid));
    rb_uuid_format(&h.track_revision_id, rid, sizeof(rid));
    hex_bytes(h.data_hash, 32, chash);

    db_puts(body, "{\"fw\":\"");
    db_puts(body, CLOUD_FW);
    db_puts(body, "\",\"board\":\"");
    db_puts(body, CLOUD_BOARD);
    db_puts(body, "\"");
    if (has_track && tr) {
        db_puts(body, ",\"track\":");
        append_track_payload(body, tr, tslot);
    }
    uint32_t del_mask = 0;
    if (laps) {
        for (uint32_t i = 0; i < nlaps && i < 32; i++)
            if (laps[i].flags & 1) del_mask |= (1u << i);
    }
    bool gcols = h.sample_size >= RACE_SAMPLE_V4_SIZE;
    char gmeta[128];
    gmeta[0] = 0;
    if (gcols) strncat(gmeta, ",\"g_available\":true", sizeof(gmeta) - strlen(gmeta) - 1);
    if (race_hdr_t0_valid(&h)) {
        char t0m[72];
        snprintf(t0m, sizeof t0m,
                 ",\"t0_anchor\":\"first_lap_flash\",\"t0_offset_ms\":%lu",
                 (unsigned long)h.reserved_v);
        strncat(gmeta, t0m, sizeof(gmeta) - strlen(gmeta) - 1);
    }
    db_printf(body,
        ",\"session\":{\"local_slot\":%d,\"payload\":{\"slot\":%d,\"id\":%lu,"
        "\"session_uuid\":\"%s\",\"track\":%u,\"track_uuid\":\"%s\","
        "\"track_revision_id\":\"%s\",\"track_version\":%lu,\"track_name\":",
        slot, slot, (unsigned long)h.id, sid, (unsigned)h.track_slot, tid, rid,
        (unsigned long)h.track_revision);
    db_json_str(body, h.track_name);
    db_printf(body,
        ",\"start\":%lu,\"end\":%lu,\"duration_ms\":%lu,\"samples\":%lu,"
        "\"sample_size\":%u%s,\"laps\":%lu,\"deleted_laps\":%u,\"lap_times\":[",
        (unsigned long)h.start_epoch, (unsigned long)h.end_epoch,
        (unsigned long)h.duration_ms, (unsigned long)h.sample_count,
        (unsigned)(h.sample_size ? h.sample_size : RACE_SAMPLE_V3_SIZE),
        gmeta, (unsigned long)h.lap_count, (unsigned)del_mask);
    for (uint32_t i = 0; i < nlaps; i++)
        db_printf(body, "%s%.3f", i ? "," : "",
                  (double)((laps[i].flags & 1) ? 0.0f : laps[i].time));
    db_puts(body, "],\"lap_ids\":[");
    for (uint32_t i = 0; i < nlaps; i++) {
        char lid[40];
        rb_uuid_format(&laps[i].id, lid, sizeof(lid));
        db_printf(body, "%s\"%s\"", i ? "," : "", lid);
    }
    db_printf(body, "],\"content_hash\":\"%s\"},\"csv_gzip_b64\":\"", chash);
    if (!body->ok) {
        free(laps);
        free(tr);
        return false;
    }

    b64ctx_t bc;
    memset(&bc, 0, sizeof(bc));
    bc.out = body;
    bc.gzip_crc = 0xFFFFFFFFu;
    bc.ok = true;
    rb_gzip_t *gz = rb_gzip_begin(b64_emit, &bc);
    if (!gz) {
        free(laps);
        free(tr);
        return false;
    }
    csvsink_t sink = { gz, 0, 0xFFFFFFFFu, 0 };
    bool ok = true;
    char line[512];
    int n = snprintf(line, sizeof(line),
        "Format,3\nSession title,\"%s\"\nSession type,Lap timing\nTrack name,\"%s\"\n"
        "timestamp,fragment_id,lap_number,elapsed_time,latitude,longitude,speed,gps_accuracy_m,satellites,fix_type%s\n"
        "unix time,,,s,deg,deg,m/s,m,,count%s\n"
        ",,,,100: gps,100: gps,100: gps,100: gps,100: gps,100: gps%s\n",
        h.track_name, h.track_name,
        gcols ? ",g_lat_g,g_long_g" : "",
        gcols ? ",g,g" : "",
        gcols ? ",100: imu,100: imu" : "");
    ok = csv_write(&sink, line, n);
    uint32_t hdr_crc = cloud_crc32(0xFFFFFFFFu, (const uint8_t *)line, (size_t)n) ^ 0xFFFFFFFFu;
    uint32_t row0_crc = 0, rowN_crc = 0, rowc = 0;
    int64_t l1cut = cloud_lap1_cutoff_ms(slot, &h);
    const uint32_t CHUNK = 512;
    race_sample_v4_t *smp = NULL;
    if (ok) {
        smp = (race_sample_v4_t *)heap_caps_malloc(
            sizeof(race_sample_v4_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!smp) ok = false;
    }
    for (uint32_t off = 0; ok && off < h.sample_count; ) {
        uint32_t want = h.sample_count - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples_v4(slot, off, want, smp);
        if (!got) break;
        for (uint32_t k = 0; k < got && ok; k++) {
            race_sample_v4_t *sm = &smp[k];
            if (sm->lap == 0 || sm->lap > h.lap_count) continue;
            if (sm->lap == 1 && (int64_t)sm->t_ms < l1cut) continue;
            if (laps && sm->lap <= nlaps && (laps[sm->lap - 1].flags & 1)) continue;
            if (gcols)
                n = snprintf(line, sizeof(line),
                    "%.3f,0,%u,%.3f,%.7f,%.7f,%.3f,%.2f,%u,%u,%.3f,%.3f\n",
                    (double)h.start_epoch + sm->t_ms / 1000.0, sm->lap,
                    sm->t_ms / 1000.0, sm->lat_e7 / 1e7, sm->lon_e7 / 1e7,
                    sm->speed10 / 36.0,
                    sm->accuracy_cm == 0xFFFFu ? -1.0 : sm->accuracy_cm / 100.0,
                    sm->sats, sm->fix_type,
                    sm->g_lat_mg / 1000.0, sm->g_long_mg / 1000.0);
            else
                n = snprintf(line, sizeof(line),
                    "%.3f,0,%u,%.3f,%.7f,%.7f,%.3f,%.2f,%u,%u\n",
                    (double)h.start_epoch + sm->t_ms / 1000.0, sm->lap,
                    sm->t_ms / 1000.0, sm->lat_e7 / 1e7, sm->lon_e7 / 1e7,
                    sm->speed10 / 36.0,
                    sm->accuracy_cm == 0xFFFFu ? -1.0 : sm->accuracy_cm / 100.0,
                    sm->sats, sm->fix_type);
            uint32_t rc = cloud_crc32(0xFFFFFFFFu, (const uint8_t *)line, (size_t)n) ^ 0xFFFFFFFFu;
            if (rowc == 0) row0_crc = rc;
            rowN_crc = rc;
            rowc++;
            ok = csv_write(&sink, line, n);
        }
        off += got;
    }
    free(smp);
    free(laps);
    free(tr);
    if (ok) ok = rb_gzip_finish(gz);
    rb_gzip_free(gz);
    if (ok) b64_flush(&bc);
    if (ok) db_puts(body, "\"}}");
    if (!ok || !body->ok || !bc.ok) {
        ESP_LOGW(TAG, "payload build failed slot=%d", slot);
        return false;
    }
    st->csv_bytes = sink.bytes;
    st->csv_crc = sink.crc ^ 0xFFFFFFFFu;
    st->gzip_bytes = bc.gzip_bytes;
    st->gzip_crc = bc.gzip_crc ^ 0xFFFFFFFFu;
    st->body_bytes = (uint32_t)body->len;
    st->samples = h.sample_count;
    st->hdr_crc = hdr_crc;
    st->row0_crc = row0_crc;
    st->rowN_crc = rowN_crc;
    st->rows = rowc;
    return true;
}

/* ---- single-session upload ---------------------------------------- */

typedef struct {
    uint32_t body_bytes;
    uint32_t csv_bytes;
    uint32_t gzip_bytes;
    uint32_t csv_crc;
    uint32_t gzip_crc;
    uint32_t elapsed_ms;
    bool has_track;
    bool already;
} cloud_upload_info_t;

static void update_rate(bool wifi, uint32_t bytes, uint32_t ms) {
    if (ms < 1) ms = 1;
    uint64_t rate = (uint64_t)bytes * 1000u / ms;
    uint64_t min_rate = wifi ? CLOUD_RATEWIFI_MIN : CLOUD_RATE4G_MIN;
    if (rate < min_rate) rate = min_rate;
    if (rate > 4u * 1024u * 1024u) rate = 4u * 1024u * 1024u;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (wifi) s_ratewifi = (uint32_t)rate;
    else s_rate4g = (uint32_t)rate;
    s_nvs_dirty |= NVS_DIRTY_RATES;
    xSemaphoreGive(s_mtx);
}

static void save_last_sync(uint32_t bytes) {
    time_t now = time(NULL);
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_last_time = (int64_t)now;
    s_last_size = bytes;
    s_nvs_dirty |= NVS_DIRTY_LAST;
    if ((int64_t)now >= CLOUD_TIME_VALID_MIN) {
        s_sync_time = (int64_t)now;
        s_nvs_dirty |= NVS_DIRTY_META;
    }
    xSemaphoreGive(s_mtx);
}

typedef struct {
    rb_uuid_t id;
    dynbuf body;
    cloud_build_t st;
    int rc;              /* 0 ok, 1 not found, 2 build failed */
    int slot;
    TaskHandle_t task;
    SemaphoreHandle_t ready;
} build_job_t;

/* Runs with an INTERNAL-RAM stack: race_store/tstore/ext-flash accesses are
 * only safe with a DRAM stack while the SPI flash cache is disabled. */
static void build_job_task(void *arg) {
    build_job_t *job = (build_job_t *)arg;
    int slot = -1;
    race_hdr_t h;
    if (!race_store_find_session(&job->id, &slot, &h)) {
        job->rc = 1;
        job->slot = -1;
    } else {
        job->slot = slot;
        job->rc = build_payload_for_session(&job->id, &job->body, &job->st) ? 0 : 2;
    }
    ESP_LOGI(TAG, "builder slot=%d rc=%d body=%u stack_free=%u",
             job->slot, job->rc, (unsigned)job->body.len,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    xSemaphoreGive(job->ready);
    /* Do not touch `job` after signalling: the worker deletes this task. */
    for (;;) vTaskDelay(portMAX_DELAY);
}

static int build_payload_via_task(const rb_uuid_t *id, dynbuf *body, cloud_build_t *st, int *slot_out) {
    db_init(body);
    memset(st, 0, sizeof(*st));
    build_job_t *job = (build_job_t *)heap_caps_calloc(1, sizeof(*job),
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!job) return -1;
    job->id = *id;
    db_init(&job->body);
    job->ready = xSemaphoreCreateBinary();
    if (!job->ready) { free(job); return -1; }
    /* INTERNAL-RAM stack (flash-safe) and internal TCB; WithCaps frees both. */
    if (xTaskCreatePinnedToCoreWithCaps(build_job_task, "cloud_build", CLOUD_BUILD_STACK,
                                        job, 2, &job->task, 0,
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        vSemaphoreDelete(job->ready);
        free(job);
        return -1;
    }
    xSemaphoreTake(job->ready, portMAX_DELAY);
    vTaskDeleteWithCaps(job->task);
    job->task = NULL;
    int rc = job->rc;
    if (slot_out) *slot_out = job->slot;
    *body = job->body;
    *st = job->st;
    if (rc != 0) db_free(body);
    vSemaphoreDelete(job->ready);
    free(job);
    return rc;
}

static int op_upload_one(const rb_uuid_t *id, bool notify, cloud_upload_info_t *info,
                         char *msg, int msglen) {
    memset(info, 0, sizeof(*info));
    dynbuf body;
    cloud_build_t bst;
    int slot = -1;
    int brc = build_payload_via_task(id, &body, &bst, &slot);
    if (brc == 1) {
        if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "NONE");
        rec_set(id, CLOUD_ST_UNSYNCED, CLOUD_ERR_NONE, true);
        return -1;
    }
    if (brc != 0) {
        rec_set(id, CLOUD_ST_FAILED, CLOUD_ERR_BUILD, true);
        bool nf = take_notify_match(id);
        if (nf && notify) queue_toast("UPLOAD FAILED");
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_BUILD;
        xSemaphoreGive(s_mtx);
        if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "BUILD FAILED");
        return -1;
    }
    info->body_bytes = bst.body_bytes;
    info->csv_bytes = bst.csv_bytes;
    info->gzip_bytes = bst.gzip_bytes;
    info->csv_crc = bst.csv_crc;
    info->gzip_crc = bst.gzip_crc;
    info->has_track = bst.has_track;

    char path[160];
    snprintf(path, sizeof(path), "/api/device/v2/devices/%s/sessions", s_uid);
    char xh[96];
    snprintf(xh, sizeof(xh), "X-Device-Secret: %s\r\n", s_secret);
    int route = 0;
    int64_t t0 = esp_timer_get_time();
    int code = cloud_http_request("upload", "POST", path, xh, body.p, body.len,
                                  (char *)s_rx, CLOUD_RX_CAP, NULL,
                                  CLOUD_UPLOAD_TIMEOUT_MS, &route);
    int64_t t1 = esp_timer_get_time();
    uint32_t ms = (uint32_t)((t1 - t0) / 1000);
    if (ms < 1) ms = 1;
    info->elapsed_ms = ms;
    ESP_LOGI(TAG, "upload slot=%d http=%d route=%d csv=%u gzip=%u body=%u ms=%u",
             slot, code, route, (unsigned)bst.csv_bytes, (unsigned)bst.gzip_bytes,
             (unsigned)bst.body_bytes, (unsigned)ms);

    bool notify_me = take_notify_match(id);
    (void)notify_me;
    int result = code;
    if (code == 200) {
        bool already = false;
        uint32_t rev = 0, dv = 0;
        if (s_rx) {
            json_bool_key((const char *)s_rx, "already", &already);
            json_u32_key((const char *)s_rx, "revision", &rev);
            json_u32_key((const char *)s_rx, "data_version", &dv);
        }
        info->already = already;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (rev) update_scalar_field(&s_revision, rev);
        if (dv) update_scalar_field(&s_dataver, dv);
        s_last_err = CLOUD_ERR_NONE;
        s_last_upload_us = t1;
        s_last_upload_bytes = bst.body_bytes;
        s_last_upload_ms = ms;
        xSemaphoreGive(s_mtx);
        rec_set(id, CLOUD_ST_UPLOADED, CLOUD_ERR_NONE, true);
        update_rate(route == 1, bst.body_bytes, ms);
        save_last_sync(bst.body_bytes);
        set_status_msg(already ? "UPLOAD ALREADY" : "UPLOAD OK");
        if (notify && notify_me) queue_toast("CLOUD UPLOAD OK");
        if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "OK already=%d", already ? 1 : 0);
        goto done;
    }
    if (code == 409 && s_rx && strstr((const char *)s_rx, "object_exists")) {
        int sc = op_state();
        (void)sc;
        if (cloud_sync_session_state(id) == CLOUD_ST_UPLOADED) {
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            s_last_err = CLOUD_ERR_NONE;
            s_last_upload_us = t1;
            s_last_upload_bytes = bst.body_bytes;
            s_last_upload_ms = ms;
            xSemaphoreGive(s_mtx);
            update_rate(route == 1, bst.body_bytes, ms);
            mark_sync_time();
            set_status_msg("UPLOAD EXISTS IN CLOUD");
            if (notify && notify_me) queue_toast("CLOUD UPLOAD OK");
            if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "OK object_exists");
            result = 200;
        } else {
            rec_set(id, CLOUD_ST_FAILED, CLOUD_ERR_OBJECT_EXISTS, true);
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            s_last_err = CLOUD_ERR_OBJECT_EXISTS;
            xSemaphoreGive(s_mtx);
            set_status_msg("UPLOAD OBJECT EXISTS");
            if (notify && notify_me) queue_toast("UPLOAD FAILED");
            if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "OBJECT EXISTS");
            result = 409;
        }
        goto done;
    }
    if (code == 409 && s_rx && strstr((const char *)s_rx, "device_not_bound")) {
        set_bound_state(true, false);
        rec_set(id, CLOUD_ST_PENDING, CLOUD_ERR_NOT_BOUND, true);
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_NOT_BOUND;
        s_state_next_us = 0;
        s_reg_next_us = 0;
        xSemaphoreGive(s_mtx);
        set_status_msg("DEVICE NOT BOUND");
        if (notify && notify_me) queue_toast("NOT BOUND - BIND IN APP");
        if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "NOT BOUND");
        result = 409;
        goto done;
    }
    if (code == 401) {
        rec_set(id, CLOUD_ST_FAILED, CLOUD_ERR_AUTH, true);
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        s_last_err = CLOUD_ERR_AUTH;
        xSemaphoreGive(s_mtx);
        set_status_msg("UPLOAD AUTH FAILED");
        if (notify && notify_me) queue_toast("UPLOAD FAILED");
        if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "AUTH FAILED");
        result = 401;
        goto done;
    }
    uint8_t er = code < 0 ? CLOUD_ERR_NET : (code >= 500 ? CLOUD_ERR_SERVER : CLOUD_ERR_HTTP);
    rec_set(id, CLOUD_ST_FAILED, er, true);
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_last_err = er;
    xSemaphoreGive(s_mtx);
    set_status_msg(code < 0 ? "UPLOAD NO NETWORK" : "UPLOAD FAILED");
    if (notify && notify_me) queue_toast("UPLOAD FAILED");
    if (msg && msglen > 0) snprintf(msg, (size_t)msglen, "HTTP %d", code);
done:
    db_free(&body);
    return result;
}

/* ------------------------------------------------------------------ */
/* enqueue / prompts / debug                                           */
/* ------------------------------------------------------------------ */

static bool find_hdr_for_id(const rb_uuid_t *id, race_hdr_t *h) {
    int slot = -1;
    if (!id || rb_uuid_is_zero(id)) return false;
    return race_store_find_session(id, &slot, h);
}

bool cloud_sync_latest_session(rb_uuid_t *out) {
    int n = race_store_count();
    bool ok = false;
    uint32_t best_epoch = 0;
    race_hdr_t best;
    for (int i = 0; i < n; i++) {
        race_hdr_t h;
        if (!race_store_info(i, &h)) continue;
        if (h.valid != 1 || h.lap_count == 0) continue;
        if (!ok || h.start_epoch >= best_epoch) {
            best_epoch = h.start_epoch;
            best = h;
            ok = true;
        }
    }
    if (!ok) return false;
    if (out) *out = best.session_id;
    return true;
}

static uint32_t estimate_seconds(uint32_t bytes, bool wifi) {
    uint32_t rate;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    rate = wifi ? s_ratewifi : s_rate4g;
    xSemaphoreGive(s_mtx);
    if (wifi) {
        if (rate < CLOUD_RATEWIFI_MIN) rate = CLOUD_RATEWIFI_DEF;
        uint64_t sec = ((uint64_t)bytes + rate - 1u) / rate;
        if (sec < 1) sec = 1;
        if (sec > 99999) sec = 99999;
        return (uint32_t)sec;
    }
    if (rate < CLOUD_RATE4G_MIN) rate = CLOUD_RATE4G_DEF;
    uint64_t sec = ((uint64_t)bytes + rate - 1u) / rate;
    sec += CLOUD_4G_FIXED_OVERHEAD_S;      /* TLS handshake + 4G RTT/setup */
    if (sec < 1) sec = 1;
    if (sec > 99999) sec = 99999;
    return (uint32_t)sec;
}

/* Compact ETA: "~45S" below 100 s, then "~1M2S" / "~2M" (ZH: "~1分2秒"). */
static void fmt_eta(char *out, int cap, uint32_t sec, bool zh) {
    if (!out || cap <= 0) return;
    if (sec < 60) {
        snprintf(out, (size_t)cap, zh ? "~%u秒" : "~%uS", (unsigned)sec);
        return;
    }
    uint32_t m = sec / 60u, s = sec % 60u;
    if (m > 999) m = 999;
    if (s == 0) snprintf(out, (size_t)cap, zh ? "~%u分" : "~%uM", (unsigned)m);
    else snprintf(out, (size_t)cap, zh ? "~%u分%u秒" : "~%uM%uS", (unsigned)m, (unsigned)s);
}

void cloud_sync_prompt_text(const rb_uuid_t *session_id, char *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    race_hdr_t h;
    if (!find_hdr_for_id(session_id, &h)) {
        snprintf(out, (size_t)cap, "UPLOAD TO CLOUD?");
        return;
    }
    uint64_t est64 = (uint64_t)h.sample_count * 19u + 10240u;
    if (est64 > 0xFFFFFFFFu) est64 = 0xFFFFFFFFu;
    uint32_t est = (uint32_t)est64;
    uint32_t kb = (est + 1023u) / 1024u;
    bool wifi, cell, net;
    if (s_dbg_prompt_net >= 0) {
        wifi = s_dbg_prompt_net == 1;
        cell = s_dbg_prompt_net == 2;
        net = wifi || cell;
    } else {
        wifi = netcfg_connected();
        cell = ml307c_online();
        net = !g.power_save && (wifi || cell);
    }
    bool zh = i18n_is_zh();
    bool unbound = cloud_sync_bound_known() && !cloud_sync_bound();
    if (net) {
        uint32_t sec = estimate_seconds(est, wifi);
        char eta[24];
        fmt_eta(eta, sizeof eta, sec, zh);
        if (zh) {
            if (wifi) snprintf(out, (size_t)cap, "上传到云端？\n约%uKB  WIFI %s", (unsigned)kb, eta);
            else snprintf(out, (size_t)cap, "上传到云端？\n约%uKB  4G %s", (unsigned)kb, eta);
        } else {
            if (wifi) snprintf(out, (size_t)cap, "UPLOAD TO CLOUD?\n~%uKB  WIFI %s", (unsigned)kb, eta);
            else snprintf(out, (size_t)cap, "UPLOAD TO CLOUD?\n~%uKB  4G %s", (unsigned)kb, eta);
        }
    } else {
        if (zh) snprintf(out, (size_t)cap, "上传到云端？\n约%uKB  无网络", (unsigned)kb);
        else snprintf(out, (size_t)cap, "UPLOAD TO CLOUD?\n~%uKB  NO NETWORK", (unsigned)kb);
    }
    if (unbound) {
        int len = (int)strlen(out);
        if (zh) snprintf(out + len, (size_t)(cap > len ? cap - len : 0), "\n未绑定 - 请先绑定设备");
        else snprintf(out + len, (size_t)(cap > len ? cap - len : 0), "\nUNBOUND - BIND IN APP");
    } else if (!net) {
        int len = (int)strlen(out);
        if (zh) snprintf(out + len, (size_t)(cap > len ? cap - len : 0), "\n是=入队 否=仅本地");
        else snprintf(out + len, (size_t)(cap > len ? cap - len : 0), "\nYES QUEUE / NO LOCAL");
    }
}

bool cloud_sync_enqueue(const rb_uuid_t *session_id, bool notify) {
    race_hdr_t h;
    if (!s_inited || !find_hdr_for_id(session_id, &h)) return false;
    rec_set(session_id, CLOUD_ST_PENDING, CLOUD_ERR_NONE, true);
    if (notify) set_notify_uuid(session_id, true);
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_upload_next_us = 0;
    s_upload_backoff_s = CLOUD_BACKOFF_MIN;
    xSemaphoreGive(s_mtx);
    flush_nvs_dirty();                 /* enqueue runs in the main task */
    if (s_task) xTaskNotifyGive(s_task);
    return true;
}

void cloud_sync_request_state(void) {
    if (!s_inited) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_state_next_us = 0;
    s_state_backoff_s = CLOUD_BACKOFF_MIN;
    xSemaphoreGive(s_mtx);
    if (s_task) xTaskNotifyGive(s_task);
}

void cloud_sync_request_register(void) {
    if (!s_inited) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_reg_next_us = 0;
    s_reg_backoff_s = CLOUD_BACKOFF_MIN;
    xSemaphoreGive(s_mtx);
    if (s_task) xTaskNotifyGive(s_task);
}

void cloud_sync_retry_now(void) {
    if (!s_inited) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_upload_next_us = 0;
    s_upload_backoff_s = CLOUD_BACKOFF_MIN;
    s_state_next_us = 0;
    s_state_backoff_s = CLOUD_BACKOFF_MIN;
    s_reg_next_us = 0;
    s_reg_backoff_s = CLOUD_BACKOFF_MIN;
    xSemaphoreGive(s_mtx);
    if (s_task) xTaskNotifyGive(s_task);
}

/* ------------------------------------------------------------------ */
/* worker                                                              */
/* ------------------------------------------------------------------ */

static int next_backoff(int cur) {
    int n = cur * 2;
    if (n < CLOUD_BACKOFF_MIN) n = CLOUD_BACKOFF_MIN;
    if (n > CLOUD_BACKOFF_MAX) n = CLOUD_BACKOFF_MAX;
    return n;
}

static void prune_missing_records(void) {
    if (!s_mtx || !s_recs) return;
    rb_uuid_t *ids = (rb_uuid_t *)heap_caps_malloc(
        sizeof(rb_uuid_t) * CLOUD_MAX_REC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *del = (uint8_t *)heap_caps_malloc(CLOUD_MAX_REC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ids || !del) { free(ids); free(del); return; }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int n = s_nrecs;
    for (int i = 0; i < n; i++) memcpy(ids[i].b, s_recs[i].uuid, 16);
    xSemaphoreGive(s_mtx);
    bool any = false;
    for (int i = 0; i < n; i++) {
        race_hdr_t h;
        del[i] = find_hdr_for_id(&ids[i], &h) ? 0 : 1;
        if (del[i]) any = true;
    }
    if (any) {
        int removed = 0;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        for (int i = 0; i < n; i++) {
            if (!del[i]) continue;
            int idx = rec_find_locked(&ids[i]);
            if (idx >= 0) { rec_set_locked(&ids[i], CLOUD_ST_UNSYNCED, 0); removed++; }
        }
        n = s_nrecs;
        if (removed > 0) s_nvs_dirty |= NVS_DIRTY_REC;
        xSemaphoreGive(s_mtx);
        ESP_LOGI(TAG, "pruned %d removed session marker(s), %d left", removed, n);
    }
    free(ids);
    free(del);
}

static bool next_pending_uuid(rb_uuid_t *out) {
    bool found = false;
    if (!s_mtx || !s_recs) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    for (int i = 0; i < s_nrecs; i++) {
        if (s_recs[i].state == CLOUD_ST_PENDING || s_recs[i].state == CLOUD_ST_FAILED) {
            memcpy(out->b, s_recs[i].uuid, 16);
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_mtx);
    return found;
}

/* Lightweight time fetch (GET /healthz, Date header applied by transport). */
static int op_timesync(int *route_out, int64_t *epoch_out) {
    int route = 0;
    int code = cloud_http_request("timesync", "GET", "/healthz", NULL, NULL, 0,
                                  (char *)s_rx, CLOUD_RX_CAP, NULL,
                                  CLOUD_TIME_TIMEOUT_MS, &route);
    int64_t now = (int64_t)time(NULL);
    bool valid = now >= CLOUD_TIME_VALID_MIN;
    const char *src = route == 2 ? "4g" : route == 1 ? "wifi" : "none";
    if (route_out) *route_out = route;
    if (epoch_out) *epoch_out = now;
    if (code > 0 && valid) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        snprintf(s_time_src, sizeof s_time_src, "%s", src);
        s_time_next_us = esp_timer_get_time() + CLOUD_TIME_PERIOD_US;
        s_time_backoff_s = CLOUD_TIME_BACKOFF_MIN;
        s_time_last_ok_us = esp_timer_get_time();
        xSemaphoreGive(s_mtx);
        ESP_LOGI(TAG, "timesync ok via %s http=%d epoch=%lld",
                 src, code, (long long)now);
        return code;
    }
    int b;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    b = s_time_backoff_s;
    if (b < CLOUD_TIME_BACKOFF_MIN) b = CLOUD_TIME_BACKOFF_MIN;
    if (b > CLOUD_TIME_BACKOFF_MAX) b = CLOUD_TIME_BACKOFF_MAX;
    s_time_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
    if (b < 15) s_time_backoff_s = 15;
    else if (b < CLOUD_TIME_BACKOFF_MAX) s_time_backoff_s = CLOUD_TIME_BACKOFF_MAX;
    xSemaphoreGive(s_mtx);
    ESP_LOGW(TAG, "timesync failed via %s http=%d valid=%d retry=%ds",
             src, code, valid ? 1 : 0, b);
    return code < 0 ? -1 : code;
}

static bool nav_busy(void) {
    return g.cur == SC_NAV && g.entered;
}

/* ---- device single-track upload (API_V2.md 11.8) ---- */
bool cloud_sync_track_upload_busy(void) {
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool b = s_tu.pending || s_tu.in_progress;
    xSemaphoreGive(s_mtx);
    return b;
}

static void tu_abort(const char *toast, const char *status, int code) {
    uint8_t *body = NULL;
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    body = s_tu.body.p;
    s_tu.body.p = NULL;
    s_tu.body.len = 0;
    s_tu.body.cap = 0;
    s_tu.body.ok = false;
    s_tu.pending = false;
    s_tu.in_progress = false;
    s_tu.result_valid = true;
    s_tu.last_code = code;
    snprintf(s_tu.last_msg, sizeof s_tu.last_msg, "%s", status ? status : "");
    snprintf(s_last_msg, sizeof s_last_msg, "%s", status ? status : "");
    xSemaphoreGive(s_mtx);
    if (body) free(body);
    if (toast) queue_toast(toast);
}

bool cloud_sync_track_upload_request(const track_t *t) {
    if (!s_inited || !s_mtx || !s_task) return false;
    if (cloud_sync_track_upload_busy()) {
        queue_toast("TRACK UPLOAD BUSY");
        return false;
    }
    if (g.power_save) {
        queue_toast("POWER SAVE");
        return false;
    }
    if (!netcfg_connected() && !ml307c_online()) {
        queue_toast("NO NETWORK");
        return false;
    }
    if (cloud_sync_bound_known() && !cloud_sync_bound()) {
        queue_toast("NOT BOUND - BIND IN APP");
        return false;
    }
    if (!t || t->store_slot < 0 || rb_uuid_is_zero(&t->id)) {
        queue_toast("TRACK UPLOAD FAILED");
        return false;
    }
    dynbuf body;
    db_init(&body);
    db_puts(&body, "{\"fw\":\"");
    db_puts(&body, CLOUD_FW);
    db_puts(&body, "\",\"board\":\"");
    db_puts(&body, CLOUD_BOARD);
    db_puts(&body, "\",\"track\":");
    append_track_payload(&body, t, t->store_slot);
    db_putc(&body, '}');
    if (!body.ok || body.len == 0 || body.len > 512u * 1024u) {
        db_free(&body);
        queue_toast("TRACK UPLOAD FAILED");
        return false;
    }
    size_t qlen = body.len;
    bool accepted = false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_tu.pending && !s_tu.in_progress) {
        if (s_tu.body.p) free(s_tu.body.p);
        s_tu.body = body;
        body.p = NULL;
        body.len = 0;
        body.cap = 0;
        body.ok = false;
        s_tu.pending = true;
        s_tu.in_progress = false;
        s_tu.id = t->id;
        s_tu.rev = t->rev_id;
        s_tu.version = t->revision;
        s_tu.slot = t->store_slot;
        snprintf(s_tu.name, sizeof s_tu.name, "%s", t->name);
        s_tu.result_valid = false;
        s_tu.last_code = 0;
        s_tu.last_route = 0;
        s_tu.last_ms = 0;
        s_tu.last_bytes = 0;
        s_tu.last_created = false;
        s_tu.last_already = false;
        s_tu.last_server_local_id = -1;
        s_tu.last_server_version = 0;
        s_tu.last_server_rev[0] = 0;
        s_tu.last_server_uuid[0] = 0;
        s_tu.last_msg[0] = 0;
        accepted = true;
    }
    xSemaphoreGive(s_mtx);
    if (!accepted) {
        db_free(&body);
        queue_toast("TRACK UPLOAD BUSY");
        return false;
    }
    queue_toast("UPLOADING TRACK...");
    xTaskNotifyGive(s_task);
    ESP_LOGI(TAG, "track upload queued slot=%d bytes=%u",
             t->store_slot, (unsigned)qlen);
    return true;
}

/* Runs on the cloud worker (no flash/NVS writes; NVS dirty flags are flushed
 * by cloud_sync_poll on the main task). */
static void op_track_upload(void) {
    rb_uuid_t id, rev;
    uint32_t ver = 0;
    int slot = 0;
    char nm[48] = "";
    uint8_t *body = NULL;
    size_t body_len = 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_tu.pending || s_tu.in_progress) { xSemaphoreGive(s_mtx); return; }
    s_tu.in_progress = true;
    id = s_tu.id;
    rev = s_tu.rev;
    ver = s_tu.version;
    slot = s_tu.slot;
    snprintf(nm, sizeof nm, "%s", s_tu.name);
    body = s_tu.body.p;
    body_len = s_tu.body.len;
    xSemaphoreGive(s_mtx);

    char path[160];
    snprintf(path, sizeof path, "/api/device/v2/devices/%s/tracks", s_uid);
    char xh[96];
    snprintf(xh, sizeof xh, "X-Device-Secret: %s\r\n", s_secret);
    int route = 0;
    int64_t t0 = esp_timer_get_time();
    int code = cloud_http_request("trackupload", "POST", path, xh, body,
                                  (int)body_len, (char *)s_rx, CLOUD_RX_CAP,
                                  NULL, CLOUD_TRACK_TIMEOUT_MS, &route);
    int64_t t1 = esp_timer_get_time();
    uint32_t ms = (uint32_t)((t1 - t0) / 1000);
    if (ms < 1) ms = 1;

    bool created = false, already = false;
    int srv_lid = slot;
    uint32_t srv_ver = ver;
    char srv_rev[40];
    rb_uuid_format(&rev, srv_rev, sizeof srv_rev);
    char srv_name[48];
    snprintf(srv_name, sizeof srv_name, "%s", nm);
    char srv_uuid[40];
    rb_uuid_format(&id, srv_uuid, sizeof srv_uuid);
    uint32_t grev = 0, dv = 0;
    if (code == 200 && s_rx) {
        const char *js = (const char *)s_rx;
        json_bool_key(js, "created", &created);
        json_bool_key(js, "already", &already);
        uint32_t v = 0, lid = 0;
        if (json_u32_key(js, "version", &v) && v > 0) srv_ver = v;
        if (json_u32_key(js, "local_id", &lid)) srv_lid = (int)lid;
        json_u32_key(js, "revision", &grev);
        json_u32_key(js, "data_version", &dv);
        char tmp[48];
        if (json_str_key(js, "name", tmp, sizeof tmp, NULL) && tmp[0])
            snprintf(srv_name, sizeof srv_name, "%s", tmp);
        if (json_str_key(js, "revision_id", tmp, sizeof tmp, NULL) && tmp[0])
            snprintf(srv_rev, sizeof srv_rev, "%s", tmp);
        if (json_str_key(js, "track_uuid", tmp, sizeof tmp, NULL) && tmp[0]) {
            rb_uuid_t su;
            if (rb_uuid_parse(tmp, &su) && !rb_uuid_is_zero(&su))
                snprintf(srv_uuid, sizeof srv_uuid, "%s", tmp);
        }
    }

    bool not_bound = (code == 409 && s_rx &&
                      strstr((const char *)s_rx, "device_not_bound") != NULL);
    const char *toast = "TRACK UPLOAD FAILED";
    const char *status = "TRACK UPLOAD FAILED";
    uint8_t *tofree = NULL;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    tofree = s_tu.body.p;
    s_tu.body.p = NULL;
    s_tu.body.len = 0;
    s_tu.body.cap = 0;
    s_tu.body.ok = false;
    s_tu.pending = false;
    s_tu.in_progress = false;
    s_tu.result_valid = true;
    s_tu.last_code = code;
    s_tu.last_route = route;
    s_tu.last_ms = ms;
    s_tu.last_bytes = (uint32_t)body_len;
    s_tu.last_created = created;
    s_tu.last_already = already;
    s_tu.last_server_local_id = srv_lid;
    s_tu.last_server_version = srv_ver;
    snprintf(s_tu.last_server_rev, sizeof s_tu.last_server_rev, "%s", srv_rev);
    snprintf(s_tu.last_server_uuid, sizeof s_tu.last_server_uuid, "%s", srv_uuid);
    if (code == 200) {
        if (grev) update_scalar_field(&s_revision, grev);
        if (dv) update_scalar_field(&s_dataver, dv);
        s_last_err = CLOUD_ERR_NONE;
        /* Cache the cloud state at the local track's identity so the badge
         * turns SYNCED immediately; local track UUID/revision/slot unchanged. */
        bool found = false;
        if (s_ctracks) {
            for (int i = 0; i < s_ctracks_n; i++) {
                if (!rb_uuid_equal(&s_ctracks[i].id, &id)) continue;
                cloud_state_track_t *ct = &s_ctracks[i];
                ct->rev_id = rev;
                ct->version = ver;
                ct->local_id = srv_lid;
                snprintf(ct->name, sizeof ct->name, "%s", srv_name);
                found = true;
                break;
            }
        }
        if (!found && s_ctracks && s_ctracks_n < CLOUD_TRACK_MAX) {
            cloud_state_track_t *ct = &s_ctracks[s_ctracks_n++];
            memset(ct, 0, sizeof(*ct));
            ct->id = id;
            ct->rev_id = rev;
            ct->version = ver;
            ct->local_id = srv_lid;
            snprintf(ct->name, sizeof ct->name, "%s", srv_name);
            found = true;
            if (!s_ctracks_valid) {
                s_ctracks_valid = true;
                s_state_next_us = 0;
                s_reg_next_us = 0;
                s_track_next_us = 0;
            }
        }
        if (!s_ctracks_valid || !found) {
            s_state_next_us = 0;
            s_reg_next_us = 0;
            s_track_next_us = 0;
        }
        track_ui_bump_locked();
        toast = already ? "TRACK UP TO DATE" : "TRACK UPLOADED";
        status = already ? "TRACK UPLOAD ALREADY" : "TRACK UPLOAD OK";
        snprintf(s_tu.last_msg, sizeof s_tu.last_msg, "%s",
                 already ? "OK ALREADY" : "OK");
    } else if (not_bound) {
        s_last_err = CLOUD_ERR_NOT_BOUND;
        s_state_next_us = 0;
        s_reg_next_us = 0;
        toast = "NOT BOUND - BIND IN APP";
        status = "TRACK UPLOAD NOT BOUND";
        snprintf(s_tu.last_msg, sizeof s_tu.last_msg, "NOT BOUND");
    } else if (code == 401) {
        s_last_err = CLOUD_ERR_AUTH;
        toast = "TRACK UPLOAD FAILED";
        status = "TRACK UPLOAD AUTH FAILED";
        snprintf(s_tu.last_msg, sizeof s_tu.last_msg, "AUTH FAILED");
    } else {
        s_last_err = code < 0 ? CLOUD_ERR_NET
                   : (code >= 500 ? CLOUD_ERR_SERVER : CLOUD_ERR_HTTP);
        toast = "TRACK UPLOAD FAILED";
        status = code < 0 ? "TRACK UPLOAD NO NETWORK" : "TRACK UPLOAD FAILED";
        snprintf(s_tu.last_msg, sizeof s_tu.last_msg, "%s",
                 code < 0 ? "NO NETWORK" : "FAILED");
    }
    snprintf(s_last_msg, sizeof s_last_msg, "%s", status);
    xSemaphoreGive(s_mtx);
    if (tofree) free(tofree);
    if (code == 200) {
        set_bound_state(true, true);
        ESP_LOGI(TAG,
                 "track upload ok slot=%d route=%s bytes=%u ms=%u created=%d already=%d srv_local_id=%d srv_ver=%u",
                 slot, route == 1 ? "wifi" : route == 2 ? "4g" : "-",
                 (unsigned)body_len, (unsigned)ms, created ? 1 : 0,
                 already ? 1 : 0, srv_lid, (unsigned)srv_ver);
    } else {
        if (not_bound) set_bound_state(true, false);
        ESP_LOGW(TAG,
                 "track upload failed slot=%d http=%d route=%s bytes=%u ms=%u",
                 slot, code, route == 1 ? "wifi" : route == 2 ? "4g" : "-",
                 (unsigned)body_len, (unsigned)ms);
    }
    queue_toast(toast);
}

int cloud_sync_dbg_trackupload(int slot, char *msg, int cap) {
    if (!s_inited || !s_mtx) {
        if (msg && cap) snprintf(msg, (size_t)cap, "not init");
        return -1;
    }
    track_t *tr = NULL;
    track_t *tmp = NULL;
    if (slot < 0) {
        tr = g.engine.track;
        if (!tr) {
            if (msg && cap) snprintf(msg, (size_t)cap, "NO TRACK");
            return -1;
        }
    } else {
        for (int i = 0; i < g.ntracks; i++)
            if (g.tracks[i].store_slot == slot) { tr = &g.tracks[i]; break; }
        if (!tr) {
            tmp = (track_t *)heap_caps_calloc(1, sizeof(track_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!tmp) {
                if (msg && cap) snprintf(msg, (size_t)cap, "oom");
                return -1;
            }
            if (!tstore_load(slot, tmp)) {
                free(tmp);
                if (msg && cap) snprintf(msg, (size_t)cap, "SLOT NOT FOUND");
                return -1;
            }
            tmp->store_slot = slot;
            tr = tmp;
        }
    }
    bool accepted = cloud_sync_track_upload_request(tr);
    if (tmp) free(tmp);
    if (!accepted) {
        if (msg && cap) snprintf(msg, (size_t)cap, "REJECTED");
        return -1;
    }
    int waited = 0;
    while (cloud_sync_track_upload_busy() && waited < 40000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int code = s_tu.last_code;
    int route = s_tu.last_route;
    uint32_t bytes = s_tu.last_bytes, ms = s_tu.last_ms;
    bool valid = s_tu.result_valid, created = s_tu.last_created,
         already = s_tu.last_already;
    int lid = s_tu.last_server_local_id;
    uint32_t sver = s_tu.last_server_version;
    char srev[40], suuid[40], lmsg[48];
    snprintf(srev, sizeof srev, "%s", s_tu.last_server_rev);
    snprintf(suuid, sizeof suuid, "%s", s_tu.last_server_uuid);
    snprintf(lmsg, sizeof lmsg, "%s", s_tu.last_msg);
    xSemaphoreGive(s_mtx);
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap,
                 "valid=%d code=%d route=%s bytes=%u ms=%u created=%d already=%d uuid=%s local_id=%d ver=%u rev=%s msg=%s waited=%dms",
                 valid ? 1 : 0, code, route == 1 ? "wifi" : route == 2 ? "4g" : "-",
                 (unsigned)bytes, (unsigned)ms, created ? 1 : 0,
                 already ? 1 : 0, suuid[0] ? suuid : "-", lid, (unsigned)sver,
                 srev[0] ? srev : "-", lmsg[0] ? lmsg : "-", waited);
    return code;
}

static void cloud_task(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        if (!s_inited) continue;
        if (s_dbg_pause) continue;
        /* Explicit single-track upload job has priority over background sync. */
        bool tu_pending = false;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        tu_pending = s_tu.pending;
        xSemaphoreGive(s_mtx);
        if (tu_pending) {
            if (g.power_save) {
                tu_abort("POWER SAVE", "TRACK UPLOAD POWER SAVE", 0);
                s_net_was_up = false;
                continue;
            }
            if (nav_busy() && s_route == 0) continue;
            if (xSemaphoreTake(s_op_mtx, pdMS_TO_TICKS(500)) == pdTRUE) {
                op_track_upload();
                xSemaphoreGive(s_op_mtx);
            }
            continue;
        }
        if (g.power_save) { s_net_was_up = false; continue; }
        bool wifi = netcfg_connected();
        bool cell = ml307c_online();
        bool net = wifi || cell;
        if (!net) { s_net_was_up = false; continue; }
        if (nav_busy() && s_route == 0) continue;   /* keep WiFi TLS from competing with nav */
        int64_t now = esp_timer_get_time();
        if (!s_net_was_up) {
            s_net_was_up = true;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            s_reg_next_us = 0;
            s_state_next_us = 0;
            s_reg_backoff_s = CLOUD_BACKOFF_MIN;
            s_state_backoff_s = CLOUD_BACKOFF_MIN;
            if ((int64_t)time(NULL) < CLOUD_TIME_VALID_MIN || s_time_last_ok_us == 0) {
                s_time_next_us = 0;
                s_time_backoff_s = CLOUD_TIME_BACKOFF_MIN;
            }
            xSemaphoreGive(s_mtx);
        }

        int64_t reg_due, state_due, up_due, time_due;
        bool bound_known, bound, reg_ok;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        reg_due = s_reg_next_us;
        state_due = s_state_next_us;
        up_due = s_upload_next_us;
        time_due = s_time_next_us;
        bound_known = s_bound_known;
        bound = s_bound;
        reg_ok = s_reg_ok;
        xSemaphoreGive(s_mtx);

        /* Standalone lightweight time sync, independent of binding/upload queue. */
        if (now >= time_due) {
            if (xSemaphoreTake(s_op_mtx, pdMS_TO_TICKS(300)) == pdTRUE) {
                int tr = 0;
                int64_t ep = 0;
                op_timesync(&tr, &ep);
                xSemaphoreGive(s_op_mtx);
            }
        }

        if (now >= reg_due) {
            if (xSemaphoreTake(s_op_mtx, pdMS_TO_TICKS(300)) == pdTRUE) {
                int code = op_register();
                xSemaphoreGive(s_op_mtx);
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                if (code == 200) {
                    s_reg_backoff_s = CLOUD_BACKOFF_MIN;
                    s_reg_next_us = esp_timer_get_time() + 6LL * 3600LL * 1000000LL;
                    if (s_bound) s_state_next_us = 0;
                    else {
                        int b = s_reg_backoff_s;
                        s_reg_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
                        if (s_state_next_us > s_reg_next_us) s_state_next_us = s_reg_next_us;
                        s_reg_backoff_s = next_backoff(b);
                    }
                } else {
                    int b = s_reg_backoff_s;
                    s_reg_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
                    s_reg_backoff_s = next_backoff(b);
                    if (!s_reg_ok && s_track_manual && s_track_manual_need_state) {
                        s_track_manual_need_state = false;
                        s_track_manual_err = true;
                        track_ui_bump_locked();
                    }
                }
                xSemaphoreGive(s_mtx);
            }
            continue;
        }
        if (now >= state_due && reg_ok) {
            if (xSemaphoreTake(s_op_mtx, pdMS_TO_TICKS(300)) == pdTRUE) {
                int code = op_state();
                xSemaphoreGive(s_op_mtx);
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                if (code == 200) {
                    if (s_bound) {
                        s_state_backoff_s = CLOUD_BACKOFF_MIN;
                        s_state_next_us = esp_timer_get_time() + 120LL * 1000000LL;
                    } else {
                        int b = s_state_backoff_s;
                        s_state_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
                        s_state_backoff_s = next_backoff(b);
                    }
                } else {
                    int b = s_state_backoff_s;
                    s_state_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
                    s_state_backoff_s = next_backoff(b);
                }
                xSemaphoreGive(s_mtx);
            }
            continue;
        }
        if (bound_known && !bound) {
            /* Wait for account binding (periodic register/state recheck above). */
            continue;
        }
        if (now >= up_due) {
            rb_uuid_t id;
            if (next_pending_uuid(&id)) {
                if (xSemaphoreTake(s_op_mtx, pdMS_TO_TICKS(300)) == pdTRUE) {
                    cloud_upload_info_t info;
                    char msg[32];
                    int code = op_upload_one(&id, true, &info, msg, sizeof(msg));
                    xSemaphoreGive(s_op_mtx);
                    xSemaphoreTake(s_mtx, portMAX_DELAY);
                    if (code == 200) {
                        s_upload_backoff_s = CLOUD_BACKOFF_MIN;
                        s_upload_next_us = esp_timer_get_time();
                    } else {
                        int b = s_upload_backoff_s;
                        s_upload_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
                        s_upload_backoff_s = next_backoff(b);
                        if (code == 409 && s_last_err == CLOUD_ERR_NOT_BOUND) {
                            s_state_next_us = 0;
                            s_reg_next_us = 0;
                        }
                    }
                    xSemaphoreGive(s_mtx);
                }
            }
        }

        /* Track payload download job: worker only does HTTP into PSRAM;
         * validation/apply runs in cloud_sync_poll() on the main task. */
        {
            bool job = false;
            rb_uuid_t jid, jrev;
            uint32_t jver = 0;
            bool jforce = false, jmanual = false;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (s_track_job && !s_track_pending) {
                if (s_ctracks_valid && s_bound_known && s_bound) {
                    job = true;
                    jid = s_track_job_id;
                    jrev = s_track_job_rev;
                    jver = s_track_job_ver;
                    jforce = s_track_job_force;
                    jmanual = s_track_job_manual;
                } else {
                    s_track_job = false;
                    s_track_syncing_valid = false;
                    s_track_scan_needed = true;
                    track_ui_bump_locked();
                }
            }
            xSemaphoreGive(s_mtx);
            if (job && xSemaphoreTake(s_op_mtx, pdMS_TO_TICKS(500)) == pdTRUE) {
                int route = 0;
                int code = op_download_track(&jid, s_track_pending_buf, CLOUD_RX_CAP, &route);
                char errbody[96];
                errbody[0] = 0;
                if (code != 200 && s_track_pending_buf)
                    snprintf(errbody, sizeof errbody, "%.95s", s_track_pending_buf);
                xSemaphoreGive(s_op_mtx);
                if (code == 200) {
                    xSemaphoreTake(s_mtx, portMAX_DELAY);
                    s_track_job = false;
                    s_track_pending = true;
                    s_track_pending_force = jforce;
                    s_track_pending_manual = jmanual;
                    s_track_pending_id = jid;
                    s_track_pending_rev = jrev;
                    s_track_pending_ver = jver;
                    s_last_err = CLOUD_ERR_NONE;
                    track_ui_bump_locked();
                    xSemaphoreGive(s_mtx);
                } else {
                    bool not_bound = (code == 409 && strstr(errbody, "device_not_bound") != NULL);
                    xSemaphoreTake(s_mtx, portMAX_DELAY);
                    if (code == 401) s_last_err = CLOUD_ERR_AUTH;
                    else if (code == 409) s_last_err = CLOUD_ERR_NOT_BOUND;
                    else if (code > 0) s_last_err = CLOUD_ERR_HTTP;
                    else s_last_err = CLOUD_ERR_NET;
                    track_fail_locked(code, &jid);
                    xSemaphoreGive(s_mtx);
                    if (not_bound) set_bound_state(true, false);
                    set_status_msg(code == 404 ? "TRACK 404" :
                                   (code == 401 ? "TRACK AUTH FAILED" :
                                    (not_bound ? "NOT BOUND" : "TRACK SYNC FAILED")));
                }
            }
        }
    }
}

void cloud_sync_init(void) {
    if (s_inited) return;
    s_mtx = xSemaphoreCreateMutex();
    s_op_mtx = xSemaphoreCreateMutex();
    s_rx = (uint8_t *)heap_caps_malloc(CLOUD_RX_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ctracks = (cloud_state_track_t *)heap_caps_calloc(
        CLOUD_TRACK_MAX, sizeof(cloud_state_track_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_track_pending_buf = (char *)heap_caps_malloc(CLOUD_RX_CAP,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_mtx || !s_op_mtx || !s_rx || !s_ctracks || !s_track_pending_buf) {
        ESP_LOGE(TAG, "cloud init alloc failed");
        return;
    }
    s_rx[0] = 0;
    s_track_pending_buf[0] = 0;
    identity_load();
    s_inited = true;
    prune_missing_records();
    flush_nvs_dirty();
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(cloud_task, "cloud", 24576, NULL, 3,
                                                    &s_task, 0,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        ok = xTaskCreatePinnedToCore(cloud_task, "cloud", 12288, NULL, 3, &s_task, 0);
    }
    s_task_up = (ok == pdPASS);
    ESP_LOGI(TAG, "uid=%s direct upload v2 ready bound=%d/%d queue=%d",
             s_uid, s_bound_known ? 1 : 0, s_bound ? 1 : 0, cloud_sync_pending_count());
}

void cloud_sync_poll(void) {
    if (!s_inited || !s_mtx) return;
    int64_t now = esp_timer_get_time();
    if (now - s_last_prune_us > 5000000LL) {
        s_last_prune_us = now;
        prune_missing_records();
    }
    flush_nvs_dirty();

    /* 1. Apply a downloaded cloud track on the main task (tstore/NVS/g.tracks). */
    bool pending = false, pmanual = false;
    rb_uuid_t pid, prev;
    uint32_t pver = 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_track_pending) {
        pending = true;
        pmanual = s_track_pending_manual;
        pid = s_track_pending_id;
        prev = s_track_pending_rev;
        pver = s_track_pending_ver;
    }
    xSemaphoreGive(s_mtx);
    if (pending) {
        if (track_apply_blocked()) {
            /* Keep pending download; apply after race/recording/editing ends. */
        } else {
            char updated[48] = "";
            bool ok = apply_cloud_track_payload(s_track_pending_buf, &pid, &prev, pver,
                                                updated, sizeof updated);
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            s_track_pending = false;
            s_track_job = false;
            s_track_syncing_valid = false;
            s_track_scan_needed = true;
            bool manual_active = s_track_manual || pmanual;
            if (ok) {
                s_last_err = CLOUD_ERR_NONE;
                s_track_next_us = 0;
                if (s_track_manual || pmanual) s_track_manual_updates++;
            } else {
                s_last_err = CLOUD_ERR_HTTP;
                int b = s_track_backoff_s;
                s_track_backoff_s = next_backoff(b);
                s_track_next_us = esp_timer_get_time() + (int64_t)b * 1000000LL;
                if (s_track_manual || pmanual) {
                    s_track_manual_err = true;
                    s_track_manual_need_state = false;
                }
            }
            s_track_pending_force = false;
            s_track_pending_manual = false;
            track_ui_bump_locked();
            xSemaphoreGive(s_mtx);
            if (ok) {
                if (!manual_active) {
                    char tmsg[48];
                    snprintf(tmsg, sizeof tmsg, "CLOUD TRACK UPDATED: %.20s",
                             updated[0] ? updated : "TRACK");
                    queue_toast(tmsg);
                }
                if (s_task) xTaskNotifyGive(s_task);
            }
        }
    }

    /* 2. Manual sync checks/finish and automatic candidate scan. */
    bool manual = false, manual_need = false, manual_err = false;
    bool scan = false, bound_known = false, bound = false, ctvalid = false;
    bool pend2 = false, job2 = false;
    int64_t next_us = 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    manual = s_track_manual;
    manual_need = s_track_manual_need_state;
    manual_err = s_track_manual_err;
    scan = s_track_scan_needed;
    bound_known = s_bound_known;
    bound = s_bound;
    ctvalid = s_ctracks_valid;
    pend2 = s_track_pending;
    job2 = s_track_job;
    next_us = s_track_next_us;
    xSemaphoreGive(s_mtx);

    if (manual) {
        if (g.power_save || (!netcfg_connected() && !ml307c_online())) {
            track_manual_finish(true, "NO NETWORK");
            return;
        }
        if (bound_known && !bound) {
            track_manual_finish(true, "NOT BOUND");
            return;
        }
        if (manual_err) {
            const char *em = "TRACK SYNC FAILED";
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            int le = s_last_err;
            xSemaphoreGive(s_mtx);
            if (le == CLOUD_ERR_NOT_BOUND) em = "NOT BOUND";
            else if (le == CLOUD_ERR_AUTH) em = "AUTH FAILED";
            else if (le == CLOUD_ERR_NET) em = "NO NETWORK";
            else if (le == CLOUD_ERR_HTTP) em = "TRACK NOT FOUND";
            track_manual_finish(true, em);
            return;
        }
        if (!manual_need && !pend2 && !job2 && ctvalid && now >= next_us) {
            if (!cloud_scan_queue_job()) {
                track_manual_finish(false, NULL);
            }
            return;
        }
    }
    if (!manual && scan && !pend2 && !job2 && bound_known && bound && ctvalid &&
        now >= next_us) {
        cloud_scan_queue_job();
    }
}

/* ------------------------------------------------------------------ */
/* debug helpers                                                       */
/* ------------------------------------------------------------------ */

void cloud_sync_dbg_status(char *out, int cap) {
    if (!out || cap <= 0) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int pending = 0, failed = 0, uploaded = 0;
    for (int i = 0; i < s_nrecs; i++) {
        if (s_recs[i].state == CLOUD_ST_UPLOADED) uploaded++;
        else if (s_recs[i].state == CLOUD_ST_PENDING) pending++;
        else if (s_recs[i].state == CLOUD_ST_FAILED) failed++;
    }
    char net[16];
    char tsrc[8];
    snprintf(tsrc, sizeof(tsrc), "%s", s_time_src[0] ? s_time_src : "none");
    if (g.power_save) snprintf(net, sizeof(net), "power-save");
    else if (netcfg_connected()) snprintf(net, sizeof(net), "wifi");
    else if (ml307c_online()) snprintf(net, sizeof(net), "4g");
    else snprintf(net, sizeof(net), "none");
    snprintf(out, (size_t)cap,
        "uid=%s bound=%s%s account='%s' sync=%lld net=%s route=%s queue=%d(pending=%d failed=%d) uploaded=%d\n"
        "    last_http=%d last_transport=%s last_err=%s msg='%s' rev=%lu dataver=%lu\n"
        "    last_upload=%lldms bytes=%u last_size=%u rate4g=%luB/s ratewifi=%luB/s time_src=%s",
        s_uid, s_bound_known ? "" : "?", s_bound_known ? (s_bound ? "1" : "0") : "-",
        s_account, (long long)s_sync_time,
        net, s_route == 1 ? "wifi" : s_route == 2 ? "4g" : "auto",
        pending + failed, pending, failed, uploaded,
        s_last_http, s_last_route == 1 ? "wifi" : s_last_route == 2 ? "4g" : "none",
        cloud_sync_last_error_name(s_last_err), s_last_msg,
        (unsigned long)s_revision, (unsigned long)s_dataver,
        (long long)(s_last_upload_ms), (unsigned)s_last_upload_bytes,
        (unsigned)s_last_size, (unsigned long)s_rate4g, (unsigned long)s_ratewifi,
        tsrc);
    xSemaphoreGive(s_mtx);
}

int cloud_sync_dbg_trackstatus(char *out, int cap) {
    if (!out || cap <= 0) return -1;
    out[0] = 0;
    size_t n = 0;
    bool valid = false, bound_known = false, bound = false, manual = false, busy = false;
    int nct = 0, back = 0;
    bool pnd = false, job = false;
    if (s_mtx) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        valid = s_ctracks_valid;
        nct = s_ctracks_n;
        bound_known = s_bound_known;
        bound = s_bound;
        manual = s_track_manual;
        busy = s_track_manual || s_track_job || s_track_pending || s_track_syncing_valid;
        back = s_track_backoff_s;
        pnd = s_track_pending;
        job = s_track_job;
        xSemaphoreGive(s_mtx);
    }
    n += (size_t)snprintf(out + n, cap > (int)n ? (size_t)cap - n : 0,
        "TRACKSYNC uid=%s bound=%s%s ctracks_valid=%d ctracks=%d manual=%d busy=%d pending=%d job=%d backoff=%ds\n",
        s_uid, bound_known ? "" : "?", bound_known ? (bound ? "1" : "0") : "-",
        valid ? 1 : 0, nct, manual ? 1 : 0, busy ? 1 : 0, pnd ? 1 : 0, job ? 1 : 0, back);
    for (int i = 0; i < nct && n + 160 < (size_t)cap; i++) {
        cloud_state_track_t ct;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        ct = s_ctracks[i];
        xSemaphoreGive(s_mtx);
        char ub[40], rb[40];
        rb_uuid_format(&ct.id, ub, sizeof ub);
        rb_uuid_format(&ct.rev_id, rb, sizeof rb);
        n += (size_t)snprintf(out + n, (size_t)cap - n,
            "  cloud[%d] uuid=%s ver=%u rev=%s name='%s' local_id=%d\n",
            i, ub, (unsigned)ct.version, rb, ct.name, ct.local_id);
    }
    for (int i = 0; i < g.ntracks && n + 180 < (size_t)cap; i++) {
        const track_t *t = &g.tracks[i];
        char ub[40], rb[40];
        rb_uuid_format(&t->id, ub, sizeof ub);
        rb_uuid_format(&t->rev_id, rb, sizeof rb);
        cloud_track_state_t st = cloud_sync_track_state(t);
        n += (size_t)snprintf(out + n, (size_t)cap - n,
            "  local[%d] slot=%d uuid=%s ver=%u rev=%s name='%s' state=%s\n",
            i, t->store_slot, ub, (unsigned)t->revision, rb, t->name,
            cloud_sync_track_state_name(st));
    }
    return 0;
}

bool cloud_sync_dbg_apply_blocked(void) {
    return track_apply_blocked();
}

int cloud_sync_dbg_synctracks(bool force, char *msg, int cap) {
    if (!s_inited || !s_mtx) {
        if (msg && cap) snprintf(msg, (size_t)cap, "not init");
        return -1;
    }
    cloud_sync_request_track_sync(force);
    int waited = 0;
    while (cloud_sync_track_sync_busy() && waited < 60000) {
        cloud_sync_poll();
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    cloud_sync_poll();
    int synced = 0, update = 0, syncing = 0, local_only = 0, local_newer = 0, unknown = 0;
    for (int i = 0; i < g.ntracks; i++) {
        switch (cloud_sync_track_state(&g.tracks[i])) {
        case CLOUD_TRACK_SYNCED: synced++; break;
        case CLOUD_TRACK_UPDATE: update++; break;
        case CLOUD_TRACK_SYNCING: syncing++; break;
        case CLOUD_TRACK_LOCAL_ONLY: local_only++; break;
        case CLOUD_TRACK_LOCAL_NEWER: local_newer++; break;
        default: unknown++; break;
        }
    }
    bool busy = cloud_sync_track_sync_busy();
    if (msg && cap > 0) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        int le = s_last_err;
        xSemaphoreGive(s_mtx);
        snprintf(msg, (size_t)cap,
            "force=%d busy=%d waited=%dms synced=%d update=%d syncing=%d local=%d local_newer=%d unknown=%d err=%s",
            force ? 1 : 0, busy ? 1 : 0, waited, synced, update, syncing,
            local_only, local_newer, unknown, cloud_sync_last_error_name(le));
    }
    return busy ? -1 : 0;
}

int cloud_sync_dbg_register(char *msg, int cap) {
    if (!s_inited || !s_op_mtx) { if (msg && cap) snprintf(msg, (size_t)cap, "not init"); return -1; }
    xSemaphoreTake(s_op_mtx, portMAX_DELAY);
    int code = op_register();
    xSemaphoreGive(s_op_mtx);
    if (msg && cap > 0) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        snprintf(msg, (size_t)cap, "http=%d bound=%d/%d account='%s' err=%s",
                 code, s_bound_known ? 1 : 0, s_bound ? 1 : 0, s_account,
                 cloud_sync_last_error_name(s_last_err));
        xSemaphoreGive(s_mtx);
    }
    return code;
}

int cloud_sync_dbg_state(char *msg, int cap) {
    if (!s_inited || !s_op_mtx) { if (msg && cap) snprintf(msg, (size_t)cap, "not init"); return -1; }
    xSemaphoreTake(s_op_mtx, portMAX_DELAY);
    int code = op_state();
    xSemaphoreGive(s_op_mtx);
    if (msg && cap > 0) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        snprintf(msg, (size_t)cap, "http=%d bound=%d/%d account='%s' rev=%lu dataver=%lu err=%s",
                 code, s_bound_known ? 1 : 0, s_bound ? 1 : 0, s_account,
                 (unsigned long)s_revision, (unsigned long)s_dataver,
                 cloud_sync_last_error_name(s_last_err));
        xSemaphoreGive(s_mtx);
    }
    return code;
}

int cloud_sync_dbg_timesync(char *msg, int cap) {
    if (!s_inited || !s_op_mtx) {
        if (msg && cap) snprintf(msg, (size_t)cap, "not init");
        return -1;
    }
    xSemaphoreTake(s_op_mtx, portMAX_DELAY);
    int route = 0;
    int64_t epoch = 0;
    int code = op_timesync(&route, &epoch);
    xSemaphoreGive(s_op_mtx);
    if (msg && cap > 0) {
        snprintf(msg, (size_t)cap,
                 "http=%d route=%s epoch=%lld valid=%d source=%s",
                 code, route == 2 ? "4g" : route == 1 ? "wifi" : "none",
                 (long long)epoch,
                 ((int64_t)time(NULL) >= CLOUD_TIME_VALID_MIN) ? 1 : 0,
                 cloud_sync_time_source());
    }
    return code;
}

int cloud_sync_dbg_upload(int raw_slot, char *msg, int cap) {
    if (!s_inited || !s_op_mtx) { if (msg && cap) snprintf(msg, (size_t)cap, "not init"); return -1; }
    race_hdr_t h;
    if (raw_slot < 0 || !race_store_info(raw_slot, &h)) {
        if (msg && cap > 0) snprintf(msg, (size_t)cap, "bad slot");
        return -1;
    }
    cloud_upload_info_t info;
    xSemaphoreTake(s_op_mtx, portMAX_DELAY);
    int code = op_upload_one(&h.session_id, false, &info, msg, cap);
    xSemaphoreGive(s_op_mtx);
    if (msg && cap > 0) {
        int len = (int)strlen(msg);
        snprintf(msg + len, (size_t)(cap > len ? cap - len : 0),
                 " http=%d csv=%u gzip=%u body=%u ms=%u track=%d",
                 code, (unsigned)info.csv_bytes, (unsigned)info.gzip_bytes,
                 (unsigned)info.body_bytes, (unsigned)info.elapsed_ms,
                 info.has_track ? 1 : 0);
    }
    return code;
}

int cloud_sync_dbg_build(int raw_slot, char *msg, int cap) {
    race_hdr_t h;
    if (raw_slot < 0 || !race_store_info(raw_slot, &h)) {
        if (msg && cap > 0) snprintf(msg, (size_t)cap, "bad slot");
        return -1;
    }
    dynbuf body;
    cloud_build_t st;
    int slot_found = -1;
    int brc = build_payload_via_task(&h.session_id, &body, &st, &slot_found);
    bool ok = brc == 0;
    int len = (int)body.len;
    db_free(&body);
    if (msg && cap > 0) {
        if (ok)
            snprintf(msg, (size_t)cap,
                     "ok=1 slot=%d samples=%u csv=%u crc=%08lx gzip=%u gcrc=%08lx body=%u track=%d "
                     "rows=%u hdr=%08lx r0=%08lx rN=%08lx",
                     raw_slot, (unsigned)st.samples, (unsigned)st.csv_bytes,
                     (unsigned long)st.csv_crc, (unsigned)st.gzip_bytes,
                     (unsigned long)st.gzip_crc, (unsigned)st.body_bytes,
                     st.has_track ? 1 : 0, (unsigned)st.rows,
                     (unsigned long)st.hdr_crc, (unsigned long)st.row0_crc,
                     (unsigned long)st.rowN_crc);
        else
            snprintf(msg, (size_t)cap, "ok=0 slot=%d body=%d", raw_slot, len);
    }
    return ok ? 0 : -1;
}

static bool mem_contains(const uint8_t *p, size_t n, const char *needle) {
    if (!p || !needle) return false;
    size_t m = strlen(needle);
    if (m == 0 || m > n) return false;
    for (size_t i = 0; i + m <= n; i++)
        if (memcmp(p + i, needle, m) == 0) return true;
    return false;
}

int cloud_sync_dbg_check_payload(int raw_slot, char *msg, int cap) {
    race_hdr_t h;
    if (raw_slot < 0 || !race_store_info(raw_slot, &h)) {
        if (msg && cap) snprintf(msg, (size_t)cap, "bad slot");
        return -1;
    }
    dynbuf body;
    cloud_build_t st;
    int slot_found = -1;
    int brc = build_payload_via_task(&h.session_id, &body, &st, &slot_found);
    bool ok = brc == 0;
    bool g = false, t0 = false;
    if (ok && body.p && body.len) {
        g = mem_contains(body.p, body.len, "\"g_available\":true");
        t0 = mem_contains(body.p, body.len, "\"t0_anchor\":\"first_lap_flash\"") &&
             mem_contains(body.p, body.len, "\"t0_offset_ms\":");
    }
    size_t len = body.len;
    db_free(&body);
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap, "ok=%d g_available=%d t0_anchor=%d rows=%u csv=%u body=%u",
                 ok ? 1 : 0, g ? 1 : 0, t0 ? 1 : 0, (unsigned)st.rows,
                 (unsigned)st.csv_bytes, (unsigned)len);
    return ok ? 0 : -1;
}

int cloud_sync_dbg_retry(char *msg, int cap) {
    cloud_sync_retry_now();
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap, "retry scheduled queue=%d", cloud_sync_pending_count());
    return 0;
}

int cloud_sync_dbg_clear(bool all, char *msg, int cap) {
    if (!s_inited || !s_mtx) { if (msg && cap) snprintf(msg, (size_t)cap, "not init"); return -1; }
    int cleared = 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (all) {
        cleared = s_nrecs;
        s_nrecs = 0;
    } else {
        for (int i = s_nrecs - 1; i >= 0; i--) {
            if (s_recs[i].state == CLOUD_ST_PENDING || s_recs[i].state == CLOUD_ST_FAILED) {
                s_recs[i] = s_recs[--s_nrecs];
                cleared++;
            }
        }
    }
    s_nvs_dirty |= NVS_DIRTY_REC;
    xSemaphoreGive(s_mtx);
    flush_nvs_dirty();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_upload_next_us = 0;
    s_upload_backoff_s = CLOUD_BACKOFF_MIN;
    xSemaphoreGive(s_mtx);
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap, "cleared=%d left=%d", cleared, all ? 0 : cloud_sync_uploaded_count());
    return cleared;
}

void cloud_sync_dbg_set_route(int route, char *msg, int cap) {
    if (route < 0) route = 0;
    if (route > 2) route = 2;
    s_route = route;
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap, "route=%s", route == 1 ? "wifi" : route == 2 ? "4g" : "auto");
}

void cloud_sync_dbg_set_pause(bool pause, char *msg, int cap) {
    s_dbg_pause = pause;
    if (msg && cap > 0) snprintf(msg, (size_t)cap, "pause=%d", pause ? 1 : 0);
}

int cloud_sync_dbg_mark(int raw_slot, int state, char *msg, int cap) {
    race_hdr_t h;
    if (raw_slot < 0 || !race_store_info(raw_slot, &h)) {
        if (msg && cap > 0) snprintf(msg, (size_t)cap, "bad slot");
        return -1;
    }
    if (state < 0 || state > 3) state = 0;
    rec_set(&h.session_id, (uint8_t)state, CLOUD_ERR_NONE, true);
    flush_nvs_dirty();
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap, "slot=%d state=%d", raw_slot, state);
    return state;
}

int cloud_sync_dbg_posttest(int bytes, int use_login, char *msg, int cap) {
    if (bytes < 2) bytes = 2;
    if (bytes > 600000) bytes = 600000;
    char *body = (char *)heap_caps_malloc((size_t)bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body) { if (msg && cap) snprintf(msg, (size_t)cap, "oom"); return -1; }
    if (bytes >= 32) {
        const char *pre = "{\"username\":\"";
        const char *post = "\",\"password\":\"x\"}";
        int pl = (int)strlen(pre), sl = (int)strlen(post);
        memcpy(body, pre, (size_t)pl);
        memset(body + pl, 'u', (size_t)(bytes - pl - sl));
        memcpy(body + bytes - sl, post, (size_t)sl);
    } else {
        body[0] = '{';
        memset(body + 1, 'x', (size_t)bytes - 2);
        body[bytes - 1] = '}';
    }
    char path[160];
    if (use_login) snprintf(path, sizeof(path), "/api/platform/login");
    else snprintf(path, sizeof(path), "/api/device/v2/devices/%s/sessions", s_uid);
    char xh[96];
    snprintf(xh, sizeof(xh), "X-Device-Secret: %s\r\n", s_secret);
    int route = 0;
    int64_t t0 = esp_timer_get_time();
    int code = cloud_http_request("posttest", "POST", path, xh,
                                  (const uint8_t *)body, (size_t)bytes,
                                  (char *)s_rx, CLOUD_RX_CAP, NULL, 30000, &route);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    free(body);
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap, "bytes=%d code=%d route=%d ms=%d", bytes, code, route, ms);
    return code;
}

void cloud_sync_dbg_set_prompt_net(int net, char *msg, int cap) {
    if (net < 0 || net > 2) s_dbg_prompt_net = -1;
    else s_dbg_prompt_net = net;
    if (msg && cap > 0)
        snprintf(msg, (size_t)cap, "prompt_net=%s",
                 s_dbg_prompt_net < 0 ? "auto" : s_dbg_prompt_net == 0 ? "none" :
                 s_dbg_prompt_net == 1 ? "wifi" : "4g");
}
