#include "track_sat.h"
#include "track_img.h"
#include "config.h"
#include "app.h"
#include "tstore.h"
#include "race_store.h"
#include "netcfg.h"
#include "ml307c.h"
#include "rb_uuid.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static const char *TAG = "tracksat";

#define TS_HOST        "racebrick.tfworks.cn"
#define TS_PATH        "/api/v1/nav"
#define TS_BUF_BYTES   (128 * 1024)
#define TS_MAX_IMG_W   320
#define TS_MAX_IMG_H   320
#define TS_MAX_PAL16   (128 * 1024 - 256)   /* track_img slot payload limit */
#define TS_GEO_R       6378137.0
#define TS_TASK_STACK  16384
#define TS_HTTP_TIMEOUT_MS 30000

enum {
    TS_IDLE = 0,
    TS_BUSY,
    TS_READY,       /* worker finished; main-task poll applies result */
};

enum {
    TS_FAIL_NONE = 0,
    TS_FAIL_NETWORK,
    TS_FAIL_HTTP,
    TS_FAIL_TRANSPORT,
    TS_FAIL_BAD_RESPONSE,
    TS_FAIL_SAVE,
    TS_FAIL_TRACK_GONE,
    TS_FAIL_NO_PTR,
};

static volatile int s_state = TS_IDLE;
static int s_slot = -1;
static rb_uuid_t s_uuid;
static char s_name[48];
static track_sat_plan_t s_plan;
static uint8_t *s_buf;
static int s_buf_len;
static int s_http_code;
static int s_route;             /* 0 none, 1 wifi, 2 4g */
static int s_fail = TS_FAIL_NONE;
static char s_err[64] = "-";
static int s_w, s_h;
static int64_t s_req_us;
static int s_elapsed_ms;
static uint32_t s_gen_before;
static uint32_t s_seq_base;
static uint32_t s_seq_cur;
static char s_devid[20];
static char s_req[512];
static int s_req_len;
static TaskHandle_t s_task;
static bool s_inited;

static void ts_init_ids(void) {
    if (s_inited) return;
    s_inited = true;
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK)
        snprintf(s_devid, sizeof s_devid, "esp32s3-%02X%02X%02X", mac[3], mac[4], mac[5]);
    else
        snprintf(s_devid, sizeof s_devid, "esp32s3-000000");
    s_seq_base = esp_random();
    if (!s_seq_base) s_seq_base = 1;
    s_seq_cur = s_seq_base;
}

static uint32_t ts_next_seq(void) {
    s_seq_cur++;
    if (!s_seq_cur) s_seq_cur = 1;
    return s_seq_cur;
}

/* ---- pure plan / request helpers ---- */
bool track_sat_compute_plan(const track_t *t, track_sat_plan_t *out) {
    if (!t || !out) return false;
    if (!t->geo || t->nscale <= 1e-9f || t->N < 2 || t->N > TRK_N) return false;
    float minX = t->points[0].x, maxX = minX;
    float minY = t->points[0].y, maxY = minY;
    for (int i = 1; i < t->N; i++) {
        float x = t->points[i].x, y = t->points[i].y;
        if (!isfinite(x) || !isfinite(y)) return false;
        if (x < minX) minX = x;
        if (x > maxX) maxX = x;
        if (y < minY) minY = y;
        if (y > maxY) maxY = y;
    }
    float cx = (minX + maxX) * 0.5f;
    float cy = (minY + maxY) * 0.5f;
    double span = (double)(maxX - minX > maxY - minY ? maxX - minX : maxY - minY) /
                  (double)t->nscale * 1.12;
    if (!isfinite(span)) return false;
    if (span < 60.0) span = 60.0;
    if (span > 5000.0) span = 5000.0;
    span = floor(span * 100.0 + 0.5) / 100.0;
    double mx = ((double)cx - (double)t->nox) / (double)t->nscale;
    double my = ((double)cy - (double)t->noy) / (double)t->nscale;
    double lat0 = t->glat0, lon0 = t->glon0;
    if (!isfinite(lat0) || !isfinite(lon0)) return false;
    double lat = lat0 + (my / TS_GEO_R) * (180.0 / M_PI);
    double cosl = cos(lat0 * M_PI / 180.0);
    if (fabs(cosl) < 1e-6) return false;
    double lon = lon0 + (mx / (TS_GEO_R * cosl)) * (180.0 / M_PI);
    if (!isfinite(lat) || !isfinite(lon)) return false;
    double half = span * (double)t->nscale / 2.0;
    out->lat = lat;
    out->lon = lon;
    out->span_m = span;
    out->cx = cx;
    out->cy = cy;
    out->x0 = (float)((double)cx - half);
    out->y0 = (float)((double)cy - half);
    out->x1 = (float)((double)cx + half);
    out->y1 = (float)((double)cy + half);
    return true;
}

int track_sat_build_json(const track_sat_plan_t *p, const char *device_id,
                         uint32_t seq, char *out, int cap) {
    if (!p || !out || cap <= 0) return -1;
    const char *dev = (device_id && *device_id) ? device_id : "esp32s3-000000";
    int n = snprintf(out, (size_t)cap,
        "{\"device_id\":\"%s\",\"seq\":%lu,\"lng\":%.7f,\"lat\":%.7f,\"size_m\":%.2f,"
        "\"heading\":0,\"size\":256,\"width\":256,\"height\":256,\"zoom\":1.0,"
        "\"format\":\"pal16\",\"coord\":\"wgs84\",\"mode\":\"satellite\"}",
        dev, (unsigned long)(seq ? seq : 1), p->lon, p->lat, p->span_m);
    if (n <= 0 || n >= cap) return -1;
    return n;
}

/* Validate a pal16 packet header + RLE length (mirrors track_img decode). */
static bool pal16_validate(const uint8_t *b, int len, int *ow, int *oh) {
    if (!b || len < 6) return false;
    int w = b[0] | (b[1] << 8);
    int h = b[2] | (b[3] << 8);
    int pc = b[4] | (b[5] << 8);
    if (w <= 0 || h <= 0 || w > TS_MAX_IMG_W || h > TS_MAX_IMG_H ||
        (size_t)w * (size_t)h > (size_t)TS_MAX_IMG_W * TS_MAX_IMG_H ||
        pc <= 0 || pc > 16) return false;
    const uint8_t *p = b + 6;
    const uint8_t *end = b + len;
    if (p + pc * 2 > end) return false;
    p += pc * 2;
    size_t total = (size_t)w * (size_t)h;
    size_t k = 0;
    while (p < end && k < total) {
        uint8_t v = *p++;
        size_t run = (size_t)((v >> 4) + 1);
        if ((v >> 4) == 15) {
            if (p >= end) return false;
            run = (size_t)16 + (size_t)(*p++);
        }
        if (k + run > total) run = total - k;
        k += run;
    }
    if (k != total) return false;
    if (ow) *ow = w;
    if (oh) *oh = h;
    return true;
}

static void ts_set_err(const char *msg) {
    snprintf(s_err, sizeof s_err, "%s", msg ? msg : "-");
}

/* ---- WiFi transport (esp_http_client + esp_crt_bundle) ---- */
typedef struct {
    int len;
    int cap;
    bool overflow;
    int status;
} ts_rx_t;

static esp_err_t ts_http_event(esp_http_client_event_t *ev) {
    ts_rx_t *rx = (ts_rx_t *)ev->user_data;
    if (!rx) return ESP_OK;
    if (ev->event_id == HTTP_EVENT_ON_DATA && ev->data && ev->data_len > 0) {
        int n = ev->data_len;
        if (rx->len + n > rx->cap) {
            rx->overflow = true;
            n = rx->cap - rx->len;
        }
        if (n > 0) memcpy(s_buf + rx->len, ev->data, (size_t)n);
        rx->len += n;
    }
    return ESP_OK;
}

static int ts_wifi_post(const char *body, int body_len) {
    if (!netcfg_connected()) return -1;
    ts_rx_t rx = { .len = 0, .cap = TS_BUF_BYTES, .overflow = false, .status = 0 };
    esp_http_client_config_t cfg = {
        .url = "https://" TS_HOST TS_PATH,
        .method = HTTP_METHOD_POST,
        .timeout_ms = TS_HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = ts_http_event,
        .user_data = &rx,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { ts_set_err("wifi init"); return -1; }
    esp_http_client_set_header(c, "Content-Type", "application/json");
    esp_http_client_set_header(c, "Accept", "application/octet-stream");
    esp_http_client_set_post_field(c, body, body_len);
    esp_err_t err = esp_http_client_perform(c);
    int code = esp_http_client_get_status_code(c);
    rx.status = code;
    esp_http_client_cleanup(c);
    s_http_code = code;
    if (err != ESP_OK) {
        ts_set_err("wifi perform");
        ESP_LOGW(TAG, "wifi perform failed (%s)", esp_err_to_name(err));
        return -1;
    }
    if (code != 200) {
        ts_set_err("wifi http");
        return -1;
    }
    if (rx.overflow) {
        ts_set_err("wifi overflow");
        return -1;
    }
    return rx.len;
}

/* ---- 4G transport (ML307C / EC801E unified ml307c_* API) ---- */
static int ts_4g_post(const char *body, int body_len) {
    if (!ml307c_online()) return -1;
    int code = 0, total = 0;
    int cap = TS_BUF_BYTES - 1;
    int rc = ml307c_http_request_ex("POST", TS_PATH, NULL, body, body_len,
                                    (char *)s_buf, cap, &code, &total,
                                    TS_HTTP_TIMEOUT_MS, NULL);
    s_http_code = code;
    if (rc != 0) {
        ts_set_err("4g transport");
        ESP_LOGW(TAG, "4g request failed");
        return -1;
    }
    if (code != 200) {
        ts_set_err("4g http");
        return -1;
    }
    if (total <= 0 || total > cap) {
        ts_set_err("4g overflow");
        return -1;
    }
    return total;
}

/* ---- background worker (no flash/NVS access) ---- */
static void track_sat_task(void *arg) {
    (void)arg;
    int len = -1;
    s_route = 0;
    s_http_code = 0;
    s_fail = TS_FAIL_NONE;
    s_elapsed_ms = 0;
    s_w = s_h = 0;
    ts_set_err("-");
    int64_t t0 = esp_timer_get_time();
    bool wifi_ok = netcfg_connected();
    bool cell_ok = ml307c_online();
    if (!wifi_ok && !cell_ok) {
        s_fail = TS_FAIL_NETWORK;
        ts_set_err("no network");
    } else {
        if (wifi_ok) {
            s_http_code = 0;
            len = ts_wifi_post(s_req, s_req_len);
            if (len > 6) s_route = 1;
            else {
                ESP_LOGW(TAG, "wifi fetch failed (http=%d), trying 4G", s_http_code);
                if (ml307c_online()) {
                    s_buf_len = 0;
                    s_http_code = 0;
                    len = ts_4g_post(s_req, s_req_len);
                    if (len > 6) s_route = 2;
                }
            }
        } else {
            len = ts_4g_post(s_req, s_req_len);
            if (len > 6) s_route = 2;
        }
    }
    s_buf_len = len > 0 ? len : 0;
    if (s_route && len > 0) {
        if (len > TS_MAX_PAL16) {
            s_fail = TS_FAIL_BAD_RESPONSE;
            ts_set_err("body too large");
        } else if (!pal16_validate(s_buf, len, &s_w, &s_h)) {
            s_fail = TS_FAIL_BAD_RESPONSE;
            ts_set_err("bad pal16");
        }
    } else if (s_fail == TS_FAIL_NONE) {
        if (!wifi_ok && !cell_ok) s_fail = TS_FAIL_NETWORK;
        else if (s_http_code == 0 || s_http_code < 200 || s_http_code >= 300)
            s_fail = TS_FAIL_HTTP;
        else s_fail = TS_FAIL_TRANSPORT;
        if (!s_err[0] || !strcmp(s_err, "-")) ts_set_err("fetch failed");
    }
    s_elapsed_ms = (int)((esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "fetch done ok=%d route=%s http=%d bytes=%d %dx%d ms=%d err=%s",
             s_fail == TS_FAIL_NONE ? 1 : 0,
             s_route == 1 ? "wifi" : s_route == 2 ? "4g" : "-",
             s_http_code, s_buf_len, s_w, s_h, s_elapsed_ms, s_err);
    __sync_synchronize();
    s_state = TS_READY;
    /* Suspend until the main task applies the result and deletes this task
     * via vTaskDeleteWithCaps (same pattern as ml307c_suspend). */
    vTaskSuspend(NULL);
}

/* ---- request trigger (main task) ---- */
static bool race_or_save_active(void) {
    /* Track Start edit page pre-initialises the engine (running=true) for a
     * later race; it is still a safe menu page for satellite fetch/apply. */
    if (g.cur == SC_TRACK_START)
        return race_store_active() || screens_save_busy();
    return race_store_active() || screens_save_busy() || g.engine.running ||
           g.cur == SC_RACING || g.cur == SC_RACING_RECORDED ||
           g.cur == SC_NEW_TRACK_MARK_START;
}

bool track_sat_busy(void) { return s_state != TS_IDLE; }

bool track_sat_request_track(const track_t *t) {
    ts_init_ids();
    if (s_state != TS_IDLE) {
        app_toast("SATELLITE BUSY");
        return false;
    }
    if (!t) { app_toast("NO GPS TRACK"); return false; }
    if (race_or_save_active()) {
        app_toast("SATELLITE BUSY");
        return false;
    }
    if (!t->geo || t->nscale <= 1e-9f || t->N < 2) {
        app_toast("NO GPS TRACK");
        return false;
    }
    if (t->store_slot < 0) {
        app_toast("NO GPS TRACK");
        return false;
    }
    if (!netcfg_connected() && !ml307c_online()) {
        app_toast("NO NETWORK");
        return false;
    }
    track_sat_plan_t plan;
    if (!track_sat_compute_plan(t, &plan)) {
        app_toast("NO GPS TRACK");
        return false;
    }
    s_req_len = track_sat_build_json(&plan, s_devid, ts_next_seq(),
                                     s_req, (int)sizeof s_req);
    if (s_req_len <= 0) {
        app_toast("SATELLITE FAILED");
        return false;
    }
    if (!s_buf) {
        s_buf = (uint8_t *)heap_caps_malloc(TS_BUF_BYTES,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_buf) {
            ESP_LOGE(TAG, "PSRAM buffer alloc failed");
            app_toast("SATELLITE FAILED");
            return false;
        }
    }
    s_plan = plan;
    s_slot = t->store_slot;
    s_uuid = t->id;
    snprintf(s_name, sizeof s_name, "%s", t->name);
    s_buf_len = 0;
    s_http_code = 0;
    s_route = 0;
    s_fail = TS_FAIL_NONE;
    s_w = s_h = 0;
    s_err[0] = 0;
    s_gen_before = track_img_generation();
    s_req_us = esp_timer_get_time();
    s_state = TS_BUSY;
    s_task = NULL;
    if (xTaskCreateWithCaps(track_sat_task, "tracksat", TS_TASK_STACK, NULL, 2,
                            &s_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        if (xTaskCreate(track_sat_task, "tracksat", TS_TASK_STACK - 4096, NULL, 2,
                        &s_task) != pdPASS) {
            s_task = NULL;
            s_state = TS_IDLE;
            ESP_LOGE(TAG, "worker create failed");
            app_toast("SATELLITE FAILED");
            return false;
        }
    }
    ESP_LOGI(TAG, "request slot=%d '%s' span=%.2fm center=(%.7f,%.7f) route=%s",
             s_slot, s_name, s_plan.span_m, s_plan.lat, s_plan.lon,
             netcfg_connected() ? "wifi-first" : (ml307c_online() ? "4g" : "-"));
    app_toast("FETCHING SATELLITE...");
    return true;
}

bool track_sat_request_slot(int track_slot) {
    if (track_slot < 0) return false;
    for (int i = 0; i < g.ntracks; i++) {
        if (g.tracks[i].store_slot == track_slot) {
            return track_sat_request_track(&g.tracks[i]);
        }
    }
    track_t *tmp = (track_t *)heap_caps_malloc(sizeof(track_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) return false;
    bool ok = false;
    if (tstore_load(track_slot, tmp)) {
        tmp->store_slot = track_slot;
        ok = track_sat_request_track(tmp);
    } else {
        app_toast("NO GPS TRACK");
    }
    free(tmp);
    return ok;
}

/* ---- main-task result application ---- */
static track_t *find_track_uuid(const rb_uuid_t *id, int *slot_out) {
    bool zero = rb_uuid_is_zero(id);
    for (int i = 0; i < g.ntracks; i++) {
        if (zero) {
            if (g.tracks[i].store_slot == s_slot) {
                if (slot_out) *slot_out = g.tracks[i].store_slot;
                return &g.tracks[i];
            }
        } else if (rb_uuid_equal(&g.tracks[i].id, id)) {
            if (slot_out) *slot_out = g.tracks[i].store_slot;
            return &g.tracks[i];
        }
    }
    return NULL;
}

static void ts_kill_task(void) {
    if (s_task) {
        vTaskDeleteWithCaps(s_task);
        s_task = NULL;
    }
}

void track_sat_poll(void) {
    if (s_state != TS_READY) return;
    if (race_or_save_active()) return;   /* defer flash/apply until race/save ends */
    ts_kill_task();
    int fail = s_fail;
    int slot = s_slot;
    char nm[48];
    snprintf(nm, sizeof nm, "%s", s_name);
    if (fail != TS_FAIL_NONE || s_buf_len <= 0 || s_route == 0) {
        if (fail == TS_FAIL_NETWORK || (!netcfg_connected() && !ml307c_online() &&
                                        fail != TS_FAIL_BAD_RESPONSE))
            app_toast("NO NETWORK");
        else
            app_toast("SATELLITE FAILED");
        ESP_LOGW(TAG, "failed slot=%d '%s' route=%s http=%d bytes=%d err=%s ms=%d",
                 slot, nm, s_route == 1 ? "wifi" : s_route == 2 ? "4g" : "-",
                 s_http_code, s_buf_len, s_err, s_elapsed_ms);
        s_state = TS_IDLE;
        return;
    }
    int cur_slot = slot;
    track_t *t = find_track_uuid(&s_uuid, &cur_slot);
    if (!t || cur_slot < 0) {
        app_toast("SATELLITE FAILED");
        ESP_LOGW(TAG, "discard: track gone/changed slot=%d '%s'", slot, nm);
        s_state = TS_IDLE;
        return;
    }
    bool ok = track_img_save_for(cur_slot, &t->id, s_buf, s_buf_len,
                                 s_plan.x0, s_plan.y0, s_plan.x1, s_plan.y1);
    if (!ok) {
        app_toast("SATELLITE FAILED");
        ESP_LOGW(TAG, "save failed slot=%d '%s' %dx%d len=%d", cur_slot, nm,
                 s_w, s_h, s_buf_len);
        s_state = TS_IDLE;
        return;
    }
    screens_track_img_changed();
    track_img_prefetch_for(cur_slot, &t->id);
    uint32_t gen = track_img_generation();
    ESP_LOGI(TAG, "saved slot=%d '%s' route=%s http=%d bytes=%d %dx%d bounds=(%.3f,%.3f,%.3f,%.3f) ms=%d gen=%lu->%lu",
             cur_slot, nm, s_route == 1 ? "wifi" : "4g", s_http_code, s_buf_len,
             s_w, s_h, (double)s_plan.x0, (double)s_plan.y0,
             (double)s_plan.x1, (double)s_plan.y1, s_elapsed_ms,
             (unsigned long)s_gen_before, (unsigned long)gen);
    app_toast("SATELLITE UPDATED");
    s_state = TS_IDLE;
}

void track_sat_status(char *out, int cap) {
    if (!out || cap <= 0) return;
    const char *st = s_state == TS_IDLE ? "idle" :
                     s_state == TS_BUSY ? "busy" : "ready";
    int w = 0, h = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool have_img = false;
    rb_uuid_t id = s_uuid;
    if (s_slot >= 0) {
        track_t *t = find_track_uuid(&id, NULL);
        if (t) have_img = track_img_info_for(t->store_slot, &t->id, &w, &h, &x0, &y0, &x1, &y1);
    }
    snprintf(out, (size_t)cap,
             "state=%s slot=%d name='%s' route=%s http=%d bytes=%d %dx%d bounds=(%.3f,%.3f,%.3f,%.3f) "
             "ms=%d err=%s gen=%lu img=%d/%dx%d",
             st, s_slot, s_name,
             s_route == 1 ? "wifi" : s_route == 2 ? "4g" : "-",
             s_http_code, s_buf_len, s_w, s_h,
             (double)s_plan.x0, (double)s_plan.y0, (double)s_plan.x1, (double)s_plan.y1,
             s_elapsed_ms, s_err[0] ? s_err : "-",
             (unsigned long)track_img_generation(), have_img ? 1 : 0, w, h);
}

bool track_sat_selftest(char *out, int cap) {
    track_t *t = (track_t *)heap_caps_calloc(1, sizeof(track_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t) { if (out) snprintf(out, (size_t)cap, "oom"); return false; }
    bool ok = true;
    t->geo = true;
    t->N = 4;
    t->nscale = 0.01f;
    t->nox = 0.0f; t->noy = 0.0f;
    t->glat0 = 31.0; t->glon0 = 121.0;
    t->points[0] = (pt_t){0, 0};
    t->points[1] = (pt_t){10, 0};
    t->points[2] = (pt_t){10, 5};
    t->points[3] = (pt_t){0, 5};
    track_sat_plan_t p;
    bool c = track_sat_compute_plan(t, &p);
    if (!c) ok = false;
    /* span = max(10,5)/0.01*1.12 = 1120 m; center (5,2.5) -> mx=500,my=250 m */
    if (fabs(p.span_m - 1120.0) > 0.02) ok = false;
    double lat_exp = 31.0 + (250.0 / TS_GEO_R) * (180.0 / M_PI);
    double lon_exp = 121.0 + (500.0 / (TS_GEO_R * cos(31.0 * M_PI / 180.0))) * (180.0 / M_PI);
    if (fabs(p.lat - lat_exp) > 1e-7 || fabs(p.lon - lon_exp) > 1e-7) ok = false;
    if (fabs(p.x0 - (-0.6f)) > 1e-4f || fabs(p.y0 - (-3.1f)) > 1e-4f ||
        fabs(p.x1 - 10.6f) > 1e-4f || fabs(p.y1 - 8.1f) > 1e-4f) ok = false;
    /* clamp min 60 m / max 5000 m */
    t->nscale = 10.0f; /* tiny span -> 60m clamp */
    track_sat_plan_t pmin;
    if (!track_sat_compute_plan(t, &pmin) || fabs(pmin.span_m - 60.0) > 0.01) ok = false;
    t->nscale = 0.00001f; /* huge span -> 5000m clamp */
    track_sat_plan_t pmax;
    if (!track_sat_compute_plan(t, &pmax) || fabs(pmax.span_m - 5000.0) > 0.01) ok = false;
    /* non-geo rejected */
    t->geo = false;
    if (track_sat_compute_plan(t, &p)) ok = false;
    char json[384];
    int jl = track_sat_build_json(&pmax, "esp32s3-TEST", 123, json, sizeof json);
    if (jl <= 0 || !strstr(json, "\"format\":\"pal16\"") ||
        !strstr(json, "\"mode\":\"satellite\"") ||
        !strstr(json, "\"size\":256") || !strstr(json, "\"size_m\":5000.00") ||
        !strstr(json, "\"device_id\":\"esp32s3-TEST\"")) ok = false;
    free(t);
    if (out)
        snprintf(out, (size_t)cap,
                 "ok=%d span=%.2f lat=%.7f lon=%.7f bounds=(%.2f,%.2f,%.2f,%.2f) json_len=%d",
                 ok ? 1 : 0, p.span_m, p.lat, p.lon,
                 (double)p.x0, (double)p.y0, (double)p.x1, (double)p.y1, jl);
    return ok;
}
