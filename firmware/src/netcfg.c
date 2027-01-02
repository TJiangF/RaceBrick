#include "netcfg.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app.h"
#include "gps.h"
#include "nav.h"
#include "cloud_sync.h"
#include "tstore.h"
#include "race_store.h"
#include "log_store.h"
#include "track_img.h"
#include "font_extra.h"
#include "gfx.h"
#include "data_import.h"
#include "geo.h"
#include <math.h>
#include <time.h>
#include "psa/crypto.h"

static const char *TAG = "netcfg";
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static int s_cmd = 0;
static int s_goto = -1;
static int s_goto_enter = 0;
static int s_key = 0;
static volatile bool s_transfer_busy = false;
static volatile int64_t s_transfer_until_us = 0;

void netcfg_transfer_begin(void) {
    s_transfer_until_us = esp_timer_get_time() + 120000000LL;
    s_transfer_busy = true;
}

void netcfg_transfer_end(void) {
    s_transfer_busy = false;
    s_transfer_until_us = 0;
}

bool netcfg_transfer_active(void) {
    if (!s_transfer_busy) return false;
    if (esp_timer_get_time() > s_transfer_until_us) {
        s_transfer_busy = false;
        s_transfer_until_us = 0;
        return false;
    }
    return true;
}

int netcfg_take_cmd(void) {
    int c;
    taskENTER_CRITICAL(&s_mux);
    c = s_cmd; s_cmd = 0;
    taskEXIT_CRITICAL(&s_mux);
    return c;
}

int netcfg_take_goto(int *enter) {
    int n;
    taskENTER_CRITICAL(&s_mux);
    n = s_goto; s_goto = -1; *enter = s_goto_enter; s_goto_enter = 0;
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

int netcfg_take_key(void) {
    int k;
    taskENTER_CRITICAL(&s_mux);
    k = s_key; s_key = 0;
    taskEXIT_CRITICAL(&s_mux);
    return k;
}

static httpd_handle_t s_httpd = NULL;
static bool s_started = false;
static bool s_hw_inited = false;
static bool s_ap_ssid_set = false;
static bool s_connecting = false;
static bool s_connected = false;
static bool s_connect_failed = false;
static bool s_scanning = false;
static bool s_sta_desired = false;   /* saved/manual STA should stay connected */
static bool s_sta_inflight = false;  /* esp_wifi_connect() attempt outstanding */
static bool s_ignore_next_disc = false;
static int64_t s_next_retry_us = 0;
static uint32_t s_retry_count = 0;
static int64_t s_connect_t0 = 0;
static char s_ip[20] = "";
static char s_ap_ssid[24] = "RaceBrick";
static char s_sta_ssid[33] = "";

static void start_sta(const char *ssid, const char *pass);
static void sta_connect_now(void);
static void schedule_sta_retry(const char *why);

#define SCAN_MAX 16
static wifi_ap_record_t s_aps[SCAN_MAX];
static int s_naps = 0;
static int64_t s_scan_us = 0;
#define SCAN_FRESH_US 3000000   /* reuse a scan up to 3 s old */

bool netcfg_running(void) { return s_started; }
bool netcfg_connected(void) { return s_connected; }

void netcfg_set_low_latency(bool on) {
    if (!s_started) return;
    esp_err_t err = esp_wifi_set_ps(on ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
    if (err != ESP_OK) ESP_LOGW(TAG, "set_ps(%d) failed: %s", on, esp_err_to_name(err));
}
const char *netcfg_ip(void) { return s_ip; }
const char *netcfg_ap_ssid(void) { return s_ap_ssid; }
const char *netcfg_sta_ssid(void) { return s_sta_ssid; }
bool netcfg_wifi_desired(void) { return s_sta_desired; }

void netcfg_status(char *buf, int cap) {
    if (!s_started) {
        snprintf(buf, cap, "OFF");
        return;
    }
    if (s_connected) {
        if (s_sta_ssid[0]) snprintf(buf, cap, "CONNECTED %s %s", s_sta_ssid, s_ip);
        else snprintf(buf, cap, "CONNECTED %s", s_ip);
    } else if (s_scanning) {
        snprintf(buf, cap, "SCANNING...");
    } else if (s_connecting) {
        int sec = (int)((esp_timer_get_time() - s_connect_t0) / 1000000);
        if (sec > 20) snprintf(buf, cap, "CONNECTING... RETRY");
        else snprintf(buf, cap, "CONNECTING... %ds", sec);
    } else if (s_sta_desired && s_next_retry_us) {
        int64_t left = s_next_retry_us - esp_timer_get_time();
        int sec = left > 0 ? (int)((left + 999999) / 1000000) : 0;
        snprintf(buf, cap, "FAILED - RETRY %ds", sec);
    } else if (s_connect_failed) {
        snprintf(buf, cap, "FAILED - CHECK SSID/PASSWORD");
    } else {
        snprintf(buf, cap, "AP: %s", s_ap_ssid);
    }
}

/* ---------------- credentials (up to 8 remembered networks) ---------------- */
static void nvs_key(char *out, int cap, const char *prefix, int i) {
    snprintf(out, cap, "%s%d", prefix, i);
}

static int saved_read(char ssid[][33], char pass[][65]) {
    nvs_handle_t h;
    int n = 0;
    if (nvs_open("wifi", NVS_READONLY, &h) == ESP_OK) {
        int32_t cnt = 0;
        if (nvs_get_i32(h, "count", &cnt) == ESP_OK && cnt > 0) {
            if (cnt > NETCFG_SAVED_MAX) cnt = NETCFG_SAVED_MAX;
            for (int i = 0; i < cnt; i++) {
                char k[12];
                size_t l = 33;
                nvs_key(k, sizeof k, "s", i);
                if (nvs_get_str(h, k, ssid[n], &l) != ESP_OK || !ssid[n][0]) continue;
                l = 65;
                nvs_key(k, sizeof k, "p", i);
                if (nvs_get_str(h, k, pass[n], &l) != ESP_OK) pass[n][0] = 0;
                n++;
            }
        }
        nvs_close(h);
    }
    /* migrate the old single-network keys */
    if (n == 0) {
        if (nvs_open("wifi", NVS_READONLY, &h) == ESP_OK) {
            size_t l = 33;
            if (nvs_get_str(h, "ssid", ssid[0], &l) == ESP_OK && ssid[0][0]) {
                l = 65;
                if (nvs_get_str(h, "pass", pass[0], &l) != ESP_OK) pass[0][0] = 0;
                n = 1;
            }
            nvs_close(h);
        }
    }
    return n;
}

static void saved_write(char ssid[][33], char pass[][65], int n) {
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) != ESP_OK) return;
    if (n > NETCFG_SAVED_MAX) n = NETCFG_SAVED_MAX;
    nvs_set_i32(h, "count", n);
    for (int i = 0; i < n; i++) {
        char k[12];
        nvs_key(k, sizeof k, "s", i);
        nvs_set_str(h, k, ssid[i]);
        nvs_key(k, sizeof k, "p", i);
        nvs_set_str(h, k, pass[i]);
    }
    if (n > 0) {
        nvs_set_str(h, "ssid", ssid[n - 1]);
        nvs_set_str(h, "pass", pass[n - 1]);
        nvs_set_i32(h, "last", n - 1);
    } else {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "pass");
        nvs_erase_key(h, "last");
    }
    nvs_commit(h);
    nvs_close(h);
}

static void save_creds(const char *ssid, const char *pass) {
    if (!ssid || !ssid[0]) return;
    char s[NETCFG_SAVED_MAX][33], p[NETCFG_SAVED_MAX][65];
    int n = saved_read(s, p);
    int idx = -1;
    for (int i = 0; i < n; i++) if (!strcmp(s[i], ssid)) { idx = i; break; }
    if (idx < 0) {
        if (n >= NETCFG_SAVED_MAX) {
            for (int i = 1; i < NETCFG_SAVED_MAX; i++) {
                memcpy(s[i - 1], s[i], sizeof s[i]);
                memcpy(p[i - 1], p[i], sizeof p[i]);
            }
            n = NETCFG_SAVED_MAX - 1;
        }
        idx = n++;
        snprintf(s[idx], sizeof s[idx], "%s", ssid);
    }
    snprintf(p[idx], sizeof p[idx], "%s", pass ? pass : "");
    /* keep the last-used network at the end; move it there */
    if (idx != n - 1) {
        char ts[33], tp[65];
        memcpy(ts, s[idx], sizeof ts); memcpy(tp, p[idx], sizeof tp);
        for (int i = idx; i < n - 1; i++) {
            memcpy(s[i], s[i + 1], sizeof s[i]);
            memcpy(p[i], p[i + 1], sizeof p[i]);
        }
        memcpy(s[n - 1], ts, sizeof s[n - 1]);
        memcpy(p[n - 1], tp, sizeof p[n - 1]);
    }
    saved_write(s, p, n);
}

static bool load_creds(char *ssid, int sc, char *pass, int pc) {
    char s[NETCFG_SAVED_MAX][33], p[NETCFG_SAVED_MAX][65];
    int n = saved_read(s, p);
    if (n <= 0) return false;
    int idx = n - 1;
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) == ESP_OK) {
        int32_t last = -1;
        if (nvs_get_i32(h, "last", &last) == ESP_OK && last >= 0 && last < n) idx = last;
        nvs_close(h);
    }
    snprintf(ssid, sc, "%s", s[idx]);
    snprintf(pass, pc, "%s", p[idx]);
    return ssid[0] != 0;
}

bool netcfg_has_creds(void) {
    char ssid[33], pass[65];
    return load_creds(ssid, sizeof ssid, pass, sizeof pass);
}

int netcfg_wifi_saved_count(void) {
    char s[NETCFG_SAVED_MAX][33], p[NETCFG_SAVED_MAX][65];
    return saved_read(s, p);
}

bool netcfg_wifi_saved_get(int idx, char *ssid, int cap) {
    char s[NETCFG_SAVED_MAX][33], p[NETCFG_SAVED_MAX][65];
    int n = saved_read(s, p);
    if (idx < 0 || idx >= n || !ssid || cap <= 0) return false;
    snprintf(ssid, cap, "%s", s[idx]);
    return true;
}

bool netcfg_wifi_saved_has(const char *ssid) {
    if (!ssid || !ssid[0]) return false;
    char s[NETCFG_SAVED_MAX][33], p[NETCFG_SAVED_MAX][65];
    int n = saved_read(s, p);
    for (int i = 0; i < n; i++) if (!strcmp(s[i], ssid)) return true;
    return false;
}

bool netcfg_wifi_connect_saved(const char *ssid) {
    if (!ssid || !ssid[0] || !s_started) return false;
    char s[NETCFG_SAVED_MAX][33], p[NETCFG_SAVED_MAX][65];
    int n = saved_read(s, p);
    int idx = -1;
    for (int i = 0; i < n; i++) if (!strcmp(s[i], ssid)) { idx = i; break; }
    if (idx < 0) return false;
    if (idx != n - 1) {
        char ts[33], tp[65];
        memcpy(ts, s[idx], sizeof ts); memcpy(tp, p[idx], sizeof tp);
        for (int i = idx; i < n - 1; i++) {
            memcpy(s[i], s[i + 1], sizeof s[i]);
            memcpy(p[i], p[i + 1], sizeof p[i]);
        }
        memcpy(s[n - 1], ts, sizeof s[n - 1]);
        memcpy(p[n - 1], tp, sizeof p[n - 1]);
        saved_write(s, p, n);
    }
    start_sta(s[n - 1], p[n - 1]);
    return true;
}

bool netcfg_wifi_forget(const char *ssid) {
    if (!ssid || !ssid[0]) return false;
    char s[NETCFG_SAVED_MAX][33], p[NETCFG_SAVED_MAX][65];
    int n = saved_read(s, p);
    int idx = -1;
    for (int i = 0; i < n; i++) if (!strcmp(s[i], ssid)) { idx = i; break; }
    if (idx < 0) return false;
    for (int i = idx; i < n - 1; i++) {
        memcpy(s[i], s[i + 1], sizeof s[i]);
        memcpy(p[i], p[i + 1], sizeof p[i]);
    }
    saved_write(s, p, n - 1);
    if (s_sta_ssid[0] && !strcmp(s_sta_ssid, ssid)) netcfg_wifi_stop();
    return true;
}

bool netcfg_wifi_stop(void) {
    if (!s_started) return false;
    s_sta_desired = false;
    s_connecting = false;
    s_connected = false;
    s_connect_failed = false;
    s_sta_inflight = false;
    s_ignore_next_disc = false;
    s_next_retry_us = 0;
    s_retry_count = 0;
    s_ip[0] = 0;
    s_sta_ssid[0] = 0;
    esp_wifi_disconnect();
    ESP_LOGI(TAG, "STA disabled; SoftAP '%s' stays up", s_ap_ssid);
    return true;
}

static void setstr(uint8_t *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void sta_connect_now(void) {
    if (!s_started || !s_sta_desired || s_connected) return;
    s_connecting = true;
    s_connect_failed = false;
    s_next_retry_us = 0;
    s_connect_t0 = esp_timer_get_time();
    esp_err_t e = esp_wifi_connect();
    if (e == ESP_OK) {
        s_sta_inflight = true;
        ESP_LOGI(TAG, "STA '%s' connect attempt #%u", s_sta_ssid,
                 (unsigned)(s_retry_count + 1));
    } else if (e == ESP_ERR_WIFI_STATE) {
        s_sta_inflight = true;   /* already connecting */
    } else {
        s_sta_inflight = false;
        s_connecting = false;
        ESP_LOGW(TAG, "esp_wifi_connect failed: %s", esp_err_to_name(e));
        schedule_sta_retry("connect error");
    }
}

static void schedule_sta_retry(const char *why) {
    s_connected = false;
    s_ip[0] = 0;
    s_connecting = false;
    s_sta_inflight = false;
    if (!s_sta_desired) return;
    uint32_t shift = s_retry_count > 5 ? 5 : s_retry_count;
    uint32_t delay_ms = 1000u << shift;
    if (delay_ms > 30000u) delay_ms = 30000u;
    s_next_retry_us = esp_timer_get_time() + (int64_t)delay_ms * 1000;
    s_retry_count++;
    s_connect_failed = true;
    /* Throttle logs: first few attempts + every 5th, never tight-loop spam. */
    if (s_retry_count <= 3 || (s_retry_count % 5) == 0)
        ESP_LOGW(TAG, "STA '%s' %s; retry #%u in %u ms", s_sta_ssid,
                 why ? why : "failed", (unsigned)s_retry_count, (unsigned)delay_ms);
}

void netcfg_poll(void) {
    if (!s_started || !s_sta_desired || s_scanning) return;
    int64_t now = esp_timer_get_time();
    if (s_connecting) {
        if (!s_sta_inflight && s_next_retry_us) {
            if (now >= s_next_retry_us) sta_connect_now();
            return;
        }
        if (s_sta_inflight && now - s_connect_t0 > 15000000) {
            ESP_LOGW(TAG, "STA '%s' connect timeout", s_sta_ssid);
            s_ignore_next_disc = true;
            esp_wifi_disconnect();
            schedule_sta_retry("timeout");
        }
        return;
    }
    if (!s_connected && s_next_retry_us && now >= s_next_retry_us) {
        sta_connect_now();
    }
}

static void start_sta(const char *ssid, const char *pass) {
    snprintf(s_sta_ssid, sizeof s_sta_ssid, "%s", ssid ? ssid : "");
    /* A configured STA network needs AP+STA. The SoftAP stays up in every
     * state; STA failures only affect the STA link, never the AP/UI/BLE. */
    s_sta_desired = true;
    s_connect_failed = false;
    s_retry_count = 0;
    s_next_retry_us = 0;
    s_ignore_next_disc = false;
    s_connected = false;
    s_ip[0] = 0;
    s_connecting = true;
    s_connect_t0 = esp_timer_get_time();
    wifi_config_t sta;
    memset(&sta, 0, sizeof(sta));
    setstr(sta.sta.ssid, sizeof(sta.sta.ssid), ssid);
    setstr(sta.sta.password, sizeof(sta.sta.password), pass);
    sta.sta.threshold.authmode = WIFI_AUTH_OPEN;  /* allow open/WPA/WPA2/WPA3 */
    wifi_mode_t mode = WIFI_MODE_NULL;
    esp_wifi_get_mode(&mode);
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    ESP_LOGI(TAG, "STA '%s' configured APSTA (pass len %u)",
             s_sta_ssid, (unsigned)strlen(pass ? pass : ""));
    if (mode == WIFI_MODE_APSTA) {
        sta_connect_now();
    } else {
        /* Let the AP->APSTA mode switch settle, then connect from netcfg_poll
         * so we never block the UI/main loop. */
        s_next_retry_us = esp_timer_get_time() + 100000;
    }
}

/* ---------------- events ---------------- */
static void wifi_evt(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            /* Connection attempts are driven by netcfg_poll()/start_sta() so
             * the WiFi event task never blocks and there are no duplicates. */
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_connected = false;
            s_ip[0] = 0;
            s_sta_inflight = false;
            if (s_ignore_next_disc) {
                s_ignore_next_disc = false;
            } else if (s_sta_desired) {
                schedule_sta_retry("disconnected");
            } else {
                s_connecting = false;
            }
        } else if (id == WIFI_EVENT_AP_STACONNECTED) {
            ESP_LOGI(TAG, "phone joined AP");
        } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
            ESP_LOGI(TAG, "phone left AP");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof s_ip, IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_connecting = false;
        s_sta_inflight = false;
        s_connect_failed = false;
        s_retry_count = 0;
        s_next_retry_us = 0;
        ESP_LOGI(TAG, "STA '%s' got IP %s (AP '%s' still up)",
                 s_sta_ssid, s_ip, s_ap_ssid);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        s_connected = false;
        s_ip[0] = 0;
        if (s_sta_desired && !s_connecting) schedule_sta_retry("lost IP");
    }
}

/* ---------------- scan ---------------- */
static bool do_scan(void) {
    wifi_scan_config_t sc;
    memset(&sc, 0, sizeof(sc));
    if (!s_started) return false;
    wifi_mode_t old_mode = WIFI_MODE_NULL;
    esp_wifi_get_mode(&old_mode);
    if (old_mode == WIFI_MODE_AP) esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 4; attempt++) {
        err = esp_wifi_scan_start(&sc, true);
        if (err == ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan failed: %s (keeping %d cached APs)",
                 esp_err_to_name(err), s_naps);
        if (old_mode == WIFI_MODE_AP && !s_connected && !s_connecting &&
            !s_sta_desired) esp_wifi_set_mode(WIFI_MODE_AP);
        return false;
    }
    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num > SCAN_MAX) num = SCAN_MAX;
    wifi_ap_record_t tmp[SCAN_MAX];
    uint16_t got = num;
    if (got && esp_wifi_scan_get_ap_records(&got, tmp) != ESP_OK) {
        ESP_LOGW(TAG, "scan records failed (keeping %d cached APs)", s_naps);
        if (old_mode == WIFI_MODE_AP && !s_connected && !s_connecting &&
            !s_sta_desired) esp_wifi_set_mode(WIFI_MODE_AP);
        return false;
    }
    if (got) memcpy(s_aps, tmp, sizeof(wifi_ap_record_t) * got);
    s_naps = got;
    s_scan_us = esp_timer_get_time();
    ESP_LOGI(TAG, "scan: %d APs", s_naps);
    if (old_mode == WIFI_MODE_AP && !s_connected) esp_wifi_set_mode(WIFI_MODE_AP);
    return true;
}

static volatile bool s_scan_busy;
static void scan_task(void *arg) {
    (void)arg;
    do_scan();
    s_scan_busy = false;
    vTaskDelete(NULL);
}

static void request_scan_async(void) {
    if (s_scan_busy) return;
    s_scan_busy = true;
    if (xTaskCreate(scan_task, "wifiscan", 4096, NULL, 5, NULL) != pdPASS) {
        s_scan_busy = false;
    }
}

int netcfg_wifi_scan(void) {
    if (!s_started) return 0;
    /* Scanning must not inherit a stale FAILED auto-connect status. Abort a
     * pending STA attempt, but leave an established connection alone. */
    s_connect_failed = false;
    if (s_connecting) {
        s_connecting = false;
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    s_scanning = true;
    if (!do_scan() && s_naps == 0) vTaskDelay(pdMS_TO_TICKS(150));
    s_scanning = false;
    return s_naps;
}
int netcfg_wifi_scan_count(void) { return s_naps; }
bool netcfg_wifi_scan_get(int idx, char *ssid, int cap, int *rssi, int *auth) {
    if (idx < 0 || idx >= s_naps || !ssid || cap <= 0) return false;
    snprintf(ssid, cap, "%s", (const char *)s_aps[idx].ssid);
    if (rssi) *rssi = s_aps[idx].rssi;
    if (auth) *auth = (int)s_aps[idx].authmode;
    return true;
}
bool netcfg_wifi_connect(const char *ssid, const char *pass) {
    if (!s_started || !ssid || !ssid[0]) return false;
    s_connect_failed = false;
    save_creds(ssid, pass);
    start_sta(ssid, pass);
    return true;
}

static esp_err_t h_api_scan(httpd_req_t *req) {
    /* refresh when the cached list is empty or stale so the page is live */
    if (s_naps == 0 || esp_timer_get_time() - s_scan_us > SCAN_FRESH_US)
        request_scan_async();
    /* sorted indices by RSSI, skip hidden */
    int idx[SCAN_MAX], cnt = 0;
    for (int i = 0; i < s_naps; i++)
        if (s_aps[i].ssid[0]) idx[cnt++] = i;
    for (int i = 1; i < cnt; i++)
        for (int j = i; j > 0 && s_aps[idx[j]].rssi > s_aps[idx[j - 1]].rssi; j--) {
            int t = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = t;
        }
    char b[1024];
    int n = snprintf(b, sizeof b, "[");
    for (int k = 0; k < cnt && n < (int)sizeof(b) - 80; k++) {
        wifi_ap_record_t *a = &s_aps[idx[k]];
        char es[40]; int e = 0;
        for (const char *p = (const char *)a->ssid; *p && e < 38; p++) {
            if (*p == '"' || *p == '\\') es[e++] = '\\';
            es[e++] = *p;
        }
        es[e] = 0;
        n += snprintf(b + n, sizeof(b) - n, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%d}",
                      k ? "," : "", es, a->rssi, a->authmode != WIFI_AUTH_OPEN ? 1 : 0);
    }
    n += snprintf(b + n, sizeof(b) - n, "]");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, b, n);
}

static esp_err_t h_api_rescan(httpd_req_t *req) {
    request_scan_async();
    return h_api_scan(req);
}

/* ---------------- pages / status ---------------- */
static const char *PAGE =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>RaceBrick WiFi</title></head>"
    "<body style=\"font-family:sans-serif;margin:22px;background:#111;color:#eee\">"
    "<h2 style=\"color:#4cf\">RaceBrick WiFi Setup</h2>"
    "<form method=\"POST\" action=\"/save\">"
    "<label>WIFI</label><br>"
    "<select id=\"ssid\" name=\"ssid\" onchange=\"document.getElementById('ssidm').value=''\" "
    "style=\"width:100%;padding:10px;font-size:16px\"></select>"
    "<input id=\"ssidm\" name=\"ssidm\" placeholder=\"or type WIFI name\" "
    "style=\"width:100%;padding:10px;font-size:16px;margin-top:8px\">"
    "<div style=\"margin:10px 0\"><button type=\"button\" onclick=\"rescan()\">Scan again</button></div>"
    "<label>Password</label><br>"
    "<input name=\"pass\" type=\"password\" style=\"width:100%;padding:10px;font-size:16px\"><br><br>"
    "<button style=\"padding:12px 22px;font-size:16px\">Connect</button>"
    "</form>"
    "<script>"
    "function fill(l){var s=document.getElementById('ssid');s.innerHTML='';"
    "if(!l.length){s.innerHTML='<option value=\"\">(no networks found)</option>';return;}"
    "l.forEach(function(a){var o=document.createElement('option');o.value=a.ssid;"
    "o.textContent=a.ssid+'  '+a.rssi+'dBm'+(a.auth?'  (locked)':'');s.appendChild(o);});}"
    "function rescan(){document.getElementById('ssid').innerHTML='<option>scanning...</option>';"
    "fetch('/api/rescan').then(r=>r.json()).then(fill).catch(function(){"
    "document.getElementById('ssid').innerHTML='<option>(scan failed)</option>';});}"
    "fetch('/api/scan').then(r=>r.json()).then(function(l){if(l&&l.length)fill(l);else rescan();}).catch(function(){});"
    "</script></body></html>";

static const char *SAVEPAGE =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"></head>"
    "<body style=\"font-family:sans-serif;margin:22px;background:#111;color:#eee\">"
    "<h2 id=\"h\" style=\"color:#4cf\">Connecting...</h2>"
    "<p id=\"s\" style=\"font-size:16px\"></p>"
    "<p style=\"color:#888\">If it fails, check the password and try again.</p>"
    "<p><a href=\"/\" style=\"color:#9cf\">back</a></p>"
    "<script>"
    "function poll(){fetch('/status').then(r=>r.text()).then(function(t){"
    "document.getElementById('s').textContent=t;"
    "if(t.indexOf('CONNECTED')===0){document.getElementById('h').textContent='Connected';"
    "document.getElementById('s').textContent=t+'  ->  switch your phone to this WiFi, open http://'+t.split(' ').pop();}"
    "});}"
    "setInterval(poll,1000);poll();"
    "</script></body></html>";

static void urldecode(char *s) {
    char *d = s;
    while (*s) {
        if (*s == '+') { *d++ = ' '; s++; }
        else if (*s == '%' && s[1] && s[2]) {
            char h[3] = { s[1], s[2], 0 };
            *d++ = (char)strtol(h, NULL, 16);
            s += 3;
        } else *d++ = *s++;
    }
    *d = 0;
}

static void getfield(const char *body, const char *key, char *out, int cap) {
    out[0] = 0;
    size_t kl = strlen(key);
    const char *p = body;
    while (p && *p) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            p += kl + 1;
            const char *end = strchr(p, '&');
            int n = end ? (int)(end - p) : (int)strlen(p);
            if (n >= cap) n = cap - 1;
            memcpy(out, p, n);
            out[n] = 0;
            urldecode(out);
            return;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
}

static esp_err_t h_index(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, PAGE, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_status(httpd_req_t *req) {
    char b[48];
    netcfg_status(b, sizeof b);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, b, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_save(httpd_req_t *req) {
    char body[256];
    int len = req->content_len;
    if (len >= (int)sizeof(body)) len = sizeof(body) - 1;
    int r = httpd_req_recv(req, body, len);
    if (r <= 0) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body"); return ESP_FAIL; }
    body[r] = 0;

    char ssid[33], ssidm[33], pass[65];
    getfield(body, "ssid", ssid, sizeof ssid);
    getfield(body, "ssidm", ssidm, sizeof ssidm);
    getfield(body, "pass", pass, sizeof pass);
    const char *use = ssidm[0] ? ssidm : ssid;
    if (!use[0]) { httpd_resp_send(req, "SSID required", HTTPD_RESP_USE_STRLEN); return ESP_OK; }

    save_creds(use, pass);
    start_sta(use, pass);

    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, SAVEPAGE, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_status(httpd_req_t *req) {
    ESP_LOGI(TAG, "api status start");
    char b[384];
    gps_state_t *gp = gps_get();
    int n = snprintf(b, sizeof b,
        "{\"uid\":\"%s\",\"wifi\":%d,\"ip\":\"%s\",\"fix\":%d,\"sats\":%d,\"hdop\":%.1f,\"speed\":%.1f,"
        "\"lat\":%.6f,\"lon\":%.6f,\"lap\":%d,\"elapsed\":%.3f,\"tracks\":%d,"
        "\"nav\":%d,\"nav_age\":%d,\"nav_frames\":%d,\"nav_bytes\":%d,\"navz\":%d,\"nav_full\":%d,\"nav_mode\":%d}",
        cloud_sync_uid(), s_connected ? 1 : 0, s_ip, gp->fix_type, gp->sats_used, gp->hdop,
        gp->speed_kmh, gp->lat, gp->lon,
        g.engine_valid ? g.engine.lap : 0,
        g.engine_valid ? g.engine.elapsed : 0.0f, tstore_count(),
        nav_status(), nav_age_ms(), nav_frames(), nav_last_bytes(),
        nav_zoom_level(), g.nav_full, g.nav_mode);
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, b, n);
    ESP_LOGI(TAG, "api status sent (%d): %s", n, esp_err_to_name(r));
    return r;
}

static void sha_hex(const uint8_t *data, char *out, int cap);
static void source_hash_hex(const uint8_t data[32], char out[65]) {
    bool zero = true;
    for (int i = 0; i < 32; i++) if (data[i]) { zero = false; break; }
    if (zero) { if (out) out[0] = 0; return; }
    sha_hex(data, out, 65);
}

static bool hdr_has_g(const race_hdr_t *h) {
    return h && h->sample_size >= RACE_SAMPLE_V4_SIZE;
}
static int fmt_t0_json(const race_hdr_t *h, char *out, int cap) {
    if (!out || cap <= 0) return 0;
    out[0] = 0;
    if (!race_hdr_t0_valid(h)) return 0;
    return snprintf(out, (size_t)cap,
                    ",\"t0_anchor\":\"first_lap_flash\",\"t0_offset_ms\":%lu",
                    (unsigned long)h->reserved_v);
}

static esp_err_t h_api_v2_manifest(httpd_req_t *req) {
    char *b = (char *)heap_caps_malloc(65536, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    int n = snprintf(b, 65536,
        "{\"protocol\":2,\"device_id\":\"%s\",\"generated_at\":%lu,\"tracks\":[",
        cloud_sync_uid(), (unsigned long)time(NULL));
    int *slots = (int *)heap_caps_malloc(sizeof(int) * TSTORE_EXT_SLOTS,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int nslots = slots ? tstore_head_slots(slots, TSTORE_EXT_SLOTS) : 0;
    track_t *t = (track_t *)heap_caps_malloc(sizeof(track_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool first = true;
    if (t) {
        for (int i = 0; i < nslots && n < 58000; i++) {
            if (!tstore_load(slots[i], t)) continue;
            char tid[40], rid[40], pid[40];
            rb_uuid_format(&t->id, tid, sizeof(tid));
            rb_uuid_format(&t->rev_id, rid, sizeof(rid));
            rb_uuid_format(&t->parent_rev_id, pid, sizeof(pid));
            n += snprintf(b + n, 65536 - n,
                "%s{\"track_id\":\"%s\",\"local_slot\":%d,\"version\":%u,"
                "\"revision_id\":\"%s\",\"parent_revision_id\":\"%s\","
                "\"name\":\"%s\"}",
                first ? "" : ",", tid, slots[i], (unsigned) t->revision, rid, pid, t->name);
            first = false;
        }
        free(t);
    }
    n += snprintf(b + n, 65536 - n, "],\"sessions\":[");
    first = true;
    int raw_count = race_store_count();
    for (int i = 0; i < raw_count && n < 60000; i++) {
        race_hdr_t h;
        if (!race_store_info(i, &h)) continue;
        char sid[40], tid[40], rid[40], sha[65], shash[65];
        rb_uuid_format(&h.session_id, sid, sizeof(sid));
        rb_uuid_format(&h.track_id, tid, sizeof(tid));
        rb_uuid_format(&h.track_revision_id, rid, sizeof(rid));
        sha_hex(h.data_hash, sha, sizeof(sha));
        source_hash_hex(h.source_hash, shash);
        char t0[72];
        fmt_t0_json(&h, t0, sizeof t0);
        n += snprintf(b + n, 65536 - n,
            "%s{\"session_id\":\"%s\",\"local_slot\":%d,\"track_id\":\"%s\","
            "\"track_revision_id\":\"%s\",\"track_version\":%lu,"
            "\"track_name\":\"%s\",\"start\":%lu,\"end\":%lu,"
            "\"duration_ms\":%lu,\"laps\":%lu,\"samples\":%lu,"
            "\"sample_size\":%u,\"g_available\":%d%s,"
            "\"content_hash\":\"%s\",\"source_hash\":\"%s\","
            "\"telemetry_available\":true}",
            first ? "" : ",", sid, i, tid, rid, (unsigned long)h.track_revision,
            h.track_name, (unsigned long)h.start_epoch, (unsigned long)h.end_epoch,
            (unsigned long)h.duration_ms, (unsigned long)h.lap_count,
            (unsigned long)h.sample_count,
            (unsigned)(h.sample_size ? h.sample_size : RACE_SAMPLE_V3_SIZE),
            hdr_has_g(&h) ? 1 : 0, t0, sha, shash);
        first = false;
    }
    n += snprintf(b + n, 65536 - n, "]}");
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, b, n);
    free(slots);
    free(b);
    return r;
}

static esp_err_t h_api_tracks(httpd_req_t *req) {
    ESP_LOGI(TAG, "api tracks start");
    int *slots = (int *)heap_caps_malloc(sizeof(int) * TSTORE_EXT_SLOTS,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int nslots = slots ? tstore_slots(slots, TSTORE_EXT_SLOTS) : 0;
    char *b = (char *)heap_caps_malloc(24000, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    int n = snprintf(b, 24000, "{\"count\":%d,\"tracks\":[", nslots);
    bool first = true;
    track_t *t = (track_t *)heap_caps_malloc(sizeof(track_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t) { free(b); httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    for (int k = 0; k < nslots && n < 23000; k++) {
        int i = slots[k];
        if (!tstore_load(i, t)) continue;
        float sf = 0;
        if (t->geo && t->nscale > 1e-9f) {
            geo_ref_t r = { t->glat0, t->glon0 };
            float mx, my, sdist, ddist;
            geo_meters(&r, t->line_lat, t->line_lon, &mx, &my);
            pt_t q = { mx * t->nscale + t->nox, my * t->nscale + t->noy };
            if (track_project(t, q, &sdist, &ddist)) sf = sdist / (float)t->N;
        }
        char idbuf[40], revbuf[40];
        rb_uuid_format(&t->id, idbuf, sizeof(idbuf));
        rb_uuid_format(&t->rev_id, revbuf, sizeof(revbuf));
        n += snprintf(b + n, 24000 - n,
            "%s{\"id\":%d,\"uuid\":\"%s\",\"version\":%u,\"revision_id\":\"%s\","
            "\"name\":\"%s\",\"geo\":%d,\"m\":%.1f,"
            "\"sections\":%d,\"width\":%.1f,\"start_width\":%.1f,"
            "\"start_f\":%.4f,\"reverse\":%d,\"offset\":%.2f}",
            first ? "" : ",", i, idbuf, (unsigned)t->revision, revbuf,
            t->name, t->geo ? 1 : 0,
            (double)t->lengthM, t->nsec, (double)t->widthM,
            (double)t->start_width, (double)sf,
            t->reverse ? 1 : 0, (double)t->start_offset);
        first = false;
    }
    free(t);
    n += snprintf(b + n, 24000 - n, "]}");
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, b, n);
    ESP_LOGI(TAG, "api tracks sent slots=%d len=%d: %s", nslots, n, esp_err_to_name(r));
    free(slots);
    free(b);
    return r;
}

static int query_int(httpd_req_t *req, const char *name, int defv) {
    char q[2048] = {0}, v[32];
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, name, v, sizeof v) == ESP_OK) {
        return atoi(v);
    }
    return defv;
}

static double query_double(httpd_req_t *req, const char *name, double defv) {
    char q[2048] = {0}, v[40];
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, name, v, sizeof v) == ESP_OK) {
        return strtod(v, NULL);
    }
    return defv;
}

static bool query_str(httpd_req_t *req, const char *name, char *out, int cap) {
    char q[2048] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK) return false;
    if (httpd_query_key_value(q, name, out, cap) != ESP_OK) return false;
    urldecode(out);
    return true;
}

static esp_err_t h_api_track(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    if (req->method == HTTP_POST) {
        char name[64] = {0};
        bool has_name = query_str(req, "name", name, sizeof name) && name[0];
        double start_f = query_double(req, "start_f", -1.0);
        double width = query_double(req, "width", -1.0);
        double start_width = query_double(req, "start_width", -1.0);
        double offset = query_double(req, "offset", NAN);
        bool has_offset = isfinite(offset);
        int reverse = query_int(req, "reverse", -1);
        if (id < 0 || (!has_name && start_f < 0 && width < 0 && start_width < 0 &&
                       reverse < 0 && !has_offset)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "id and a field required");
            return ESP_FAIL;
        }
        track_t *t = (track_t *)heap_caps_malloc(sizeof(track_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!t) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
        int old_slot = id;
        bool ok = tstore_load(id, t);
        if (ok) {
            char base_rev[40] = {0};
            if (query_str(req, "base_rev", base_rev, sizeof base_rev) && base_rev[0]) {
                rb_uuid_t base_uuid;
                if (!rb_uuid_parse(base_rev, &base_uuid)) {
                    free(t);
                    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad base_rev");
                    return ESP_FAIL;
                }
                if (!rb_uuid_equal(&t->rev_id, &base_uuid)) {
                    char cur[40];
                    rb_uuid_format(&t->rev_id, cur, sizeof(cur));
                    char resp[256];
                    snprintf(resp, sizeof(resp),
                             "{\"ok\":0,\"error\":\"version_conflict\","
                             "\"current_version\":%u,\"current_revision_id\":\"%s\"}",
                             (unsigned)t->revision, cur);
                    free(t);
                    httpd_resp_set_status(req, "409 Conflict");
                    httpd_resp_set_type(req, "application/json");
                    return httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
                }
            }
        }
        char old_name[48] = {0};
        if (ok) snprintf(old_name, sizeof old_name, "%s", t->name);
        int old_reverse = t ? t->reverse : 0;
        bool heading_updated = false;
        if (ok) {
            if (has_name) {
                snprintf(t->name, sizeof(t->name), "%s", name);
            }
            if (reverse >= 0) t->reverse = reverse ? 1 : 0;
            if (width > 0) {
                if (width < 1.0) width = 1.0;
                if (width > 50.0) width = 50.0;
                t->widthM = (float)width;
            }
            if (start_width > 0) {
                if (start_width < 1.0) start_width = 1.0;
                if (start_width > 50.0) start_width = 50.0;
                t->start_width = (float)start_width;
            }
            if (has_offset) {
                if (offset < -50.0) offset = -50.0;
                if (offset > 50.0) offset = 50.0;
                t->start_offset = (float)offset;
            }
            if ((start_f >= 0 || has_offset) && t->geo && t->nscale > 1e-9f) {
                if (start_f < 0) {
                    geo_ref_t cr = { t->glat0, t->glon0 };
                    float cmx, cmy, cs, cd;
                    geo_meters(&cr, t->line_lat, t->line_lon, &cmx, &cmy);
                    pt_t cq = { cmx * t->nscale + t->nox, cmy * t->nscale + t->noy };
                    if (track_project(t, cq, &cs, &cd)) start_f = cs / (float)t->N;
                }
                start_f = fmod(start_f, 1.0);
                if (start_f < 0) start_f += 1.0;
                pt_t q = track_point_at(t, (float)start_f);
                pt_t a = track_point_at(t, (float)start_f - 0.004f);
                pt_t b = track_point_at(t, (float)start_f + 0.004f);
                float hdg = atan2f(b.y - a.y, b.x - a.x);
                if (t->reverse) hdg += (float)M_PI;
                float offn = t->start_offset * t->nscale;
                q.x += sinf(hdg) * offn;
                q.y += -cosf(hdg) * offn;
                geo_ref_t r = { t->glat0, t->glon0 };
                double lat, lon;
                geo_from_meters(&r, (q.x - t->nox) / t->nscale, (q.y - t->noy) / t->nscale, &lat, &lon);
                t->line_lat = lat;
                t->line_lon = lon;
                t->line_hdg = hdg;
                heading_updated = true;
            }
            if (!heading_updated && reverse >= 0 && old_reverse != t->reverse) {
                t->line_hdg += (float)M_PI;
            }
            ok = tstore_commit(&id, t);
            if (ok && has_name && strcmp(old_name, t->name) != 0) {
                log_store_rename(old_name, t->name);
                if (g.log) {
                    for (int j = 0; j < g.nlog; j++) {
                        bool match = (!rb_uuid_is_zero(&g.log[j].track_id) &&
                                      !rb_uuid_is_zero(&t->id))
                                         ? rb_uuid_equal(&g.log[j].track_id, &t->id)
                                         : strcmp(g.log[j].trackName, old_name) == 0;
                        if (match)
                            snprintf(g.log[j].trackName, sizeof(g.log[j].trackName), "%s", t->name);
                    }
                }
            }
            if (ok) {
                for (int j = 0; j < g.ntracks; j++) {
                    if (g.tracks[j].store_slot == old_slot) g.tracks[j] = *t;
                }
                if (g.engine_valid && g.engine.track && g.engine.track->store_slot == old_slot)
                    *g.engine.track = *t;
            }
        }
        char resp[256];
        if (ok) {
            char idbuf[40], revbuf[40];
            rb_uuid_format(&t->id, idbuf, sizeof(idbuf));
            rb_uuid_format(&t->rev_id, revbuf, sizeof(revbuf));
            snprintf(resp, sizeof(resp),
                     "{\"ok\":1,\"id\":%d,\"uuid\":\"%s\",\"version\":%u,"
                     "\"revision_id\":\"%s\"}",
                     id, idbuf, (unsigned)t->revision, revbuf);
        } else {
            snprintf(resp, sizeof(resp), "{\"ok\":0}");
        }
        free(t);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    }
    if (req->method == HTTP_DELETE) {
        bool ok = id >= 0 && tstore_delete(id);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
    }
    track_t *t = (track_t *)heap_caps_malloc(sizeof(track_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    if (id < 0 || !tstore_load(id, t)) {
        free(t);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "track not found");
        return ESP_FAIL;
    }
    char *b = (char *)malloc(16000);
    if (!b) { free(t); httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    float start_f = 0;
    if (t->geo && t->nscale > 1e-9f) {
        geo_ref_t r = { t->glat0, t->glon0 };
        float mx, my, sdist, ddist;
        geo_meters(&r, t->line_lat, t->line_lon, &mx, &my);
        pt_t q = { mx * t->nscale + t->nox, my * t->nscale + t->noy };
        if (track_project(t, q, &sdist, &ddist)) start_f = sdist / (float)t->N;
    }
    char idbuf[40], revbuf[40];
    rb_uuid_format(&t->id, idbuf, sizeof(idbuf));
    rb_uuid_format(&t->rev_id, revbuf, sizeof(revbuf));
    int n = snprintf(b, 16000,
        "{\"id\":%d,\"uuid\":\"%s\",\"version\":%u,\"revision_id\":\"%s\","
        "\"name\":\"%s\",\"geo\":%d,\"length_m\":%.1f,"
        "\"width\":%.1f,\"start_width\":%.1f,\"start_f\":%.4f,"
        "\"reverse\":%d,\"start_offset\":%.2f,"
        "\"start\":{\"lat\":%.7f,\"lon\":%.7f,\"hdg\":%.3f},"
        "\"glat0\":%.7f,\"glon0\":%.7f,\"nscale\":%.9f,"
        "\"nox\":%.6f,\"noy\":%.6f,\"sections\":[",
        id, idbuf, (unsigned)t->revision, revbuf,
        t->name, t->geo ? 1 : 0, (double)t->lengthM,
        (double)t->widthM, (double)t->start_width, (double)start_f,
        t->reverse ? 1 : 0, (double)t->start_offset,
        t->line_lat, t->line_lon, (double)t->line_hdg,
        t->glat0, t->glon0, (double)t->nscale, (double)t->nox, (double)t->noy);
    for (int i = 0; i < t->nsec && n < 15200; i++)
        n += snprintf(b + n, 16000 - n, "%s%.5f", i ? "," : "", (double)t->sections[i]);
    n += snprintf(b + n, 16000 - n, "],\"points\":[");
    for (int i = 0; i < t->N && n < 15300; i++)
        n += snprintf(b + n, 16000 - n, "%s%.4f,%.4f", i ? "," : "",
                      (double)t->points[i].x, (double)t->points[i].y);
    n += snprintf(b + n, 16000 - n, "]}");
    free(t);
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, b, n);
    free(b);
    return r;
}

static esp_err_t h_api_logs(httpd_req_t *req) {
    histrec_t *arr = NULL;
    char *b = (char *)heap_caps_malloc(65536, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    int nrec = log_store_load_all(&arr);
    int n = snprintf(b, 65536, "{\"count\":%d,\"logs\":[", nrec);
    bool first = true;
    for (int k = nrec - 1; k >= 0 && n < 62000; k--) {
        histrec_t *r = &arr[k];
        n += snprintf(b + n, 65536 - n,
            "%s{\"index\":%d,\"track_name\":\"%s\",\"date\":\"%s\",\"mode\":%d,"
            "\"duration\":%.3f,\"laps\":%d,\"best\":%.3f,\"best_index\":%d,"
            "\"has_best\":%d,\"vehicle\":%d,\"legacy\":%d,\"legacy_index\":%d,"
            "\"lap_times\":[",
            first ? "" : ",", k, r->trackName, r->date, r->mode,
            (double)r->duration, r->lapCount, (double)r->bestTime,
            r->bestIndex, r->hasBest ? 1 : 0, r->vehicle,
            r->legacy ? 1 : 0, r->legacy ? r->legacy_index : -1);
        for (int i = 0; i < r->lapCount && n < 62000; i++)
            n += snprintf(b + n, 65536 - n, "%s%.3f", i ? "," : "",
                          (double)(r->lapTime ? r->lapTime[i] : 0.0f));
        n += snprintf(b + n, 65536 - n, "]}");
        first = false;
    }
    n += snprintf(b + n, 65536 - n, "]}");
    if (arr) log_store_free_all(arr, nrec);
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, b, n);
    free(b);
    return r;
}

static esp_err_t h_api_log(httpd_req_t *req) {
    int idx = query_int(req, "id", -1);
    histrec_t *arr = NULL;
    char *b = (char *)heap_caps_malloc(65536, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    int nrec = log_store_load_all(&arr);
    if (idx < 0 || idx >= nrec) {
        if (arr) log_store_free_all(arr, nrec);
        free(b);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "log not found");
        return ESP_FAIL;
    }
    histrec_t *r = &arr[idx];
    int n = snprintf(b, 65536,
        "{\"index\":%d,\"track_name\":\"%s\",\"date\":\"%s\",\"mode\":%d,"
        "\"duration\":%.3f,\"laps\":%d,\"best\":%.3f,\"best_index\":%d,"
        "\"has_best\":%d,\"vehicle\":%d,\"legacy\":%d,\"legacy_index\":%d,"
        "\"lap_times\":[",
        idx, r->trackName, r->date, r->mode, (double)r->duration,
        r->lapCount, (double)r->bestTime, r->bestIndex, r->hasBest ? 1 : 0,
        r->vehicle, r->legacy ? 1 : 0, r->legacy ? r->legacy_index : -1);
    for (int i = 0; i < r->lapCount && n < 62000; i++)
        n += snprintf(b + n, 65536 - n, "%s%.3f", i ? "," : "",
                      (double)(r->lapTime ? r->lapTime[i] : 0.0f));
    n += snprintf(b + n, 65536 - n, "],\"trace\":[");
    pt_t *tr = NULL;
    const pt_t *tp = r->trace;
    int ntr = (r->raw_slot < 0 && tp && r->nTrace > 0) ? r->nTrace : 0;
    if (ntr <= 0) {
        tr = (pt_t *)heap_caps_malloc(sizeof(pt_t) * TRACE_MAX,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ntr = tr ? log_store_build_trace(r->raw_slot, tr, TRACE_MAX) : 0;
        tp = tr;
    }
    for (int i = 0; i < ntr && i < TRACE_MAX && n < 63000; i++)
        n += snprintf(b + n, 65536 - n, "%s%.5f,%.5f", i ? "," : "",
                      (double)tp[i].x, (double)tp[i].y);
    if (tr) free(tr);
    n += snprintf(b + n, 65536 - n, "]}");
    log_store_free_all(arr, nrec);
    httpd_resp_set_type(req, "application/json");
    esp_err_t rr = httpd_resp_send(req, b, n);
    free(b);
    return rr;
}

static esp_err_t h_api_log_rename(httpd_req_t *req) {
    char from[24] = {0}, to[48] = {0};
    if (!query_str(req, "from", from, sizeof from) ||
        !query_str(req, "to", to, sizeof to) || !from[0] || !to[0]) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "from/to required");
        return ESP_FAIL;
    }
    int n = log_store_rename(from, to);
    char b[40];
    snprintf(b, sizeof b, "{\"ok\":1,\"changed\":%d}", n);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, b, HTTPD_RESP_USE_STRLEN);
}

static void sha_hex(const uint8_t *data, char *out, int cap) {
    if (cap < 65) { if (cap) out[0] = 0; return; }
    for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", data[i]);
    out[64] = 0;
}

static esp_err_t h_api_sessions(httpd_req_t *req) {
    const int cap = 16384;
    char *b = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    int raw_count = race_store_count();
    int n = snprintf(b, cap, "{\"count\":%d,\"sessions\":[", raw_count);
    bool first = true;
    for (int i = 0; i < raw_count && n < cap - 360; i++) {
        race_hdr_t h;
        if (!race_store_info(i, &h)) continue;
        char sid[40], tid[40], rid[40], sha[65], shash[65];
        rb_uuid_format(&h.session_id, sid, sizeof(sid));
        rb_uuid_format(&h.track_id, tid, sizeof(tid));
        rb_uuid_format(&h.track_revision_id, rid, sizeof(rid));
        sha_hex(h.data_hash, sha, sizeof(sha));
        source_hash_hex(h.source_hash, shash);
        char t0[72];
        fmt_t0_json(&h, t0, sizeof t0);
        n += snprintf(b + n, cap - n,
            "%s{\"slot\":%d,\"id\":%lu,\"session_uuid\":\"%s\","
            "\"track\":%u,\"track_uuid\":\"%s\",\"track_revision_id\":\"%s\","
            "\"track_version\":%lu,\"track_name\":\"%s\","
            "\"start\":%lu,\"end\":%lu,\"duration_ms\":%lu,"
            "\"samples\":%lu,\"sample_size\":%u,\"g_available\":%d%s,"
            "\"laps\":%lu,\"mode\":%u,"
            "\"content_hash\":\"%s\",\"source_hash\":\"%s\"}",
            first ? "" : ",", i, (unsigned long)h.id, sid,
            h.track_slot, tid, rid, (unsigned long)h.track_revision,
            h.track_name, (unsigned long)h.start_epoch,
            (unsigned long)h.end_epoch, (unsigned long)h.duration_ms,
            (unsigned long)h.sample_count,
            (unsigned)(h.sample_size ? h.sample_size : RACE_SAMPLE_V3_SIZE),
            hdr_has_g(&h) ? 1 : 0, t0,
            (unsigned long)h.lap_count, h.mode, sha, shash);
        first = false;
    }
    n += snprintf(b + n, cap - n, "]}");
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, b, n);
    free(b);
    return r;
}

static esp_err_t h_api_session(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    if (req->method == HTTP_DELETE) {
        bool ok = id >= 0 && race_store_delete(id);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
    }
    race_hdr_t h;
    if (id < 0 || !race_store_info(id, &h)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "session not found");
        return ESP_FAIL;
    }
    char sid[40], tid[40], rid[40], sha[65], shash[65];
    rb_uuid_format(&h.session_id, sid, sizeof(sid));
    rb_uuid_format(&h.track_id, tid, sizeof(tid));
    rb_uuid_format(&h.track_revision_id, rid, sizeof(rid));
    sha_hex(h.data_hash, sha, sizeof(sha));
    source_hash_hex(h.source_hash, shash);
    uint32_t nlaps = 0;
    race_lap_t *laps = race_store_load_laps(id, &nlaps);
    uint32_t del_mask = 0;
    for (uint32_t i = 0; i < nlaps && i < 32; i++)
        if (laps[i].flags & 1) del_mask |= (1u << i);
    const int bigcap = 65536;
    char *bb = (char *)heap_caps_malloc(bigcap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!bb) { free(laps); httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    char t0[72];
    fmt_t0_json(&h, t0, sizeof t0);
    int n = snprintf(bb, bigcap,
        "{\"slot\":%d,\"id\":%lu,\"session_uuid\":\"%s\","
        "\"track\":%u,\"track_uuid\":\"%s\",\"track_revision_id\":\"%s\","
        "\"track_version\":%lu,\"track_name\":\"%s\","
        "\"start\":%lu,\"end\":%lu,\"duration_ms\":%lu,"
        "\"samples\":%lu,\"sample_size\":%u,\"g_available\":%d%s,"
        "\"laps\":%lu,\"deleted_laps\":%u,"
        "\"content_hash\":\"%s\",\"source_hash\":\"%s\",\"lap_times\":[", id,
        (unsigned long)h.id, sid,
        h.track_slot, tid, rid, (unsigned long)h.track_revision, h.track_name,
        (unsigned long)h.start_epoch, (unsigned long)h.end_epoch,
        (unsigned long)h.duration_ms, (unsigned long)h.sample_count,
        (unsigned)(h.sample_size ? h.sample_size : RACE_SAMPLE_V3_SIZE),
        hdr_has_g(&h) ? 1 : 0, t0,
        (unsigned long)h.lap_count, (unsigned)del_mask, sha, shash);
    for (uint32_t i = 0; i < nlaps && n < bigcap - 2048; i++)
        n += snprintf(bb + n, bigcap - n, "%s%.3f", i ? "," : "",
                      (double)((laps[i].flags & 1) ? 0.0f : laps[i].time));
    n += snprintf(bb + n, bigcap - n, "],\"lap_ids\":[");
    for (uint32_t i = 0; i < nlaps && n < bigcap - 1024; i++) {
        char lid[40];
        rb_uuid_format(&laps[i].id, lid, sizeof(lid));
        n += snprintf(bb + n, bigcap - n, "%s\"%s\"", i ? "," : "", lid);
    }
    n += snprintf(bb + n, bigcap - n, "],\"lap_sample_start\":[");
    for (uint32_t i = 0; i < nlaps && n < bigcap - 512; i++)
        n += snprintf(bb + n, bigcap - n, "%s%lu", i ? "," : "",
                      (unsigned long)laps[i].sample_start);
    n += snprintf(bb + n, bigcap - n, "],\"lap_sample_end\":[");
    for (uint32_t i = 0; i < nlaps && n < bigcap - 128; i++)
        n += snprintf(bb + n, bigcap - n, "%s%lu", i ? "," : "",
                      (unsigned long)laps[i].sample_end);
    n += snprintf(bb + n, bigcap - n, "]}");
    free(laps);
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, bb, n);
    free(bb);
    return r;
}

static esp_err_t h_api_session_lap_delete(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    int lap = query_int(req, "lap", -1);
    bool ok = id >= 0 && lap > 0 && race_store_delete_lap(id, lap);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
}

static int64_t session_lap1_cutoff_ms(int id, const race_hdr_t *h) {
    if (h->lap_count < 1) return 0;
    race_lap_t lap;
    if (!race_store_get_lap(id, 1, &lap) || lap.time <= 0.0f) return 0;
    int64_t last = -1;
    if (lap.samples > 0 && lap.sample_end < h->sample_count) {
        race_sample_v2_t sm;
        if (race_store_read_sample_v2(id, (int)lap.sample_end, &sm) &&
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
                uint32_t got = race_store_read_samples(id, off, want, buf);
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

static esp_err_t h_api_session_laps(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    race_hdr_t h;
    if (id < 0 || !race_store_info(id, &h)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "session not found");
        return ESP_FAIL;
    }
    int64_t l1cut = session_lap1_cutoff_ms(id, &h);
    uint32_t nlaps = 0;
    race_lap_t *laps = race_store_load_laps(id, &nlaps);
    if (!laps || nlaps == 0) {
        free(laps);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, "{\"laps\":[]}", HTTPD_RESP_USE_STRLEN);
    }
    uint32_t *cnt = (uint32_t *)heap_caps_calloc(nlaps, sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    double *dist = (double *)heap_caps_calloc(nlaps, sizeof(double), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    double *sum_kmh = (double *)heap_caps_calloc(nlaps, sizeof(double), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    float *max_kmh = (float *)heap_caps_calloc(nlaps, sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const uint32_t CHUNK = 512;
    race_sample_v2_t *smp = (race_sample_v2_t *)heap_caps_malloc(
        sizeof(race_sample_v2_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cnt || !dist || !sum_kmh || !max_kmh || !smp) {
        free(cnt); free(dist); free(sum_kmh); free(max_kmh); free(smp); free(laps);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    double prev_lat = 0, prev_lon = 0;
    int prev_lap = -1;
    for (uint32_t off = 0; off < h.sample_count; ) {
        uint32_t want = h.sample_count - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples(id, off, want, smp);
        if (!got) break;
        for (uint32_t k = 0; k < got; k++) {
            race_sample_v2_t *sm = &smp[k];
            if (sm->lap < 1 || sm->lap > nlaps) continue;
            if (sm->lap == 1 && (int64_t)sm->t_ms < l1cut) continue;
            int lap = sm->lap - 1;
            if (!(sm->flags & 1)) continue;
            double lat = sm->lat_e7 / 1e7, lon = sm->lon_e7 / 1e7;
            float kmh = sm->speed10 / 10.0f;
            cnt[lap]++;
            sum_kmh[lap] += kmh;
            if (kmh > max_kmh[lap]) max_kmh[lap] = kmh;
            if (prev_lap == lap) {
                double dlat = (lat - prev_lat) * 111320.0;
                double dlon = (lon - prev_lon) * 111320.0 * cos(lat * M_PI / 180.0);
                dist[lap] += sqrt(dlat * dlat + dlon * dlon);
            }
            prev_lat = lat; prev_lon = lon; prev_lap = lap;
        }
        off += got;
    }
    free(smp);
    const int cap = 65536;
    char *b = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        free(cnt); free(dist); free(sum_kmh); free(max_kmh); free(laps);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    int n = snprintf(b, cap, "{\"slot\":%d,\"laps\":[", id);
    bool first = true;
    for (uint32_t i = 0; i < nlaps && n < cap - 200; i++) {
        bool deleted = (laps[i].flags & 1) != 0;
        double avg = cnt[i] ? sum_kmh[i] / cnt[i] : 0.0;
        n += snprintf(b + n, cap - n,
            "%s{\"lap\":%u,\"time\":%.3f,\"samples\":%lu,\"distance_m\":%.1f,"
            "\"avg_kmh\":%.1f,\"max_kmh\":%.1f,\"deleted\":%d}",
            first ? "" : ",", (unsigned)(i + 1), (double)laps[i].time,
            (unsigned long)cnt[i], dist[i], avg, (double)max_kmh[i], deleted ? 1 : 0);
        first = false;
    }
    n += snprintf(b + n, cap - n, "]}");
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_send(req, b, n);
    free(b);
    free(cnt); free(dist); free(sum_kmh); free(max_kmh); free(laps);
    return r;
}

static int append_lap_arrays(char *b, int n, int cap,
                             const float *sp, const uint32_t *tm, int cnt) {
    n += snprintf(b + n, cap - n, "],\"speeds\":[");
    for (int i = 0; i < cnt && n < cap - 32; i++)
        n += snprintf(b + n, cap - n, "%s%.1f", i ? "," : "", (double)sp[i]);
    n += snprintf(b + n, cap - n, "],\"times\":[");
    for (int i = 0; i < cnt && n < cap - 32; i++)
        n += snprintf(b + n, cap - n, "%s%lu", i ? "," : "", (unsigned long)tm[i]);
    n += snprintf(b + n, cap - n, "]}");
    return n;
}

static esp_err_t h_api_session_traces(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    race_hdr_t h;
    if (id < 0 || !race_store_info(id, &h)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "session not found");
        return ESP_FAIL;
    }
    uint32_t nlaps = 0;
    race_lap_t *laps = race_store_load_laps(id, &nlaps);
    track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool have_tr = tr && h.track_slot < TSTORE_EXT_SLOTS && tstore_load(h.track_slot, tr) && tr->geo;
    int64_t l1cut = session_lap1_cutoff_ms(id, &h);
    double lat0 = 0, lon0 = 0;
    bool first_geo = true;
    uint32_t nslots = h.lap_count > nlaps ? h.lap_count : nlaps;
    if (nslots == 0) nslots = 1;
    const uint32_t CHUNK = 512;
    uint32_t *cnt = (uint32_t *)heap_caps_calloc(nslots, sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t *step = (uint32_t *)heap_caps_calloc(nslots, sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t *seen = (uint32_t *)heap_caps_calloc(nslots, sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    race_sample_v2_t *smp = (race_sample_v2_t *)heap_caps_malloc(
        sizeof(race_sample_v2_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cnt || !step || !seen || !smp) {
        free(cnt); free(step); free(seen); free(smp); free(laps); free(tr);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    for (uint32_t off = 0; off < h.sample_count; ) {
        uint32_t want = h.sample_count - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples(id, off, want, smp);
        if (!got) break;
        for (uint32_t k = 0; k < got; k++) {
            race_sample_v2_t *sm = &smp[k];
            if (sm->lap < 1 || sm->lap > h.lap_count || sm->lap > nslots) continue;
            if (!(sm->flags & 1)) continue;
            if (sm->lap == 1 && (int64_t)sm->t_ms < l1cut) continue;
            if (first_geo) { lat0 = sm->lat_e7 / 1e7; lon0 = sm->lon_e7 / 1e7; first_geo = false; }
            cnt[sm->lap - 1]++;
        }
        off += got;
    }
    for (uint32_t i = 0; i < nslots; i++)
        step[i] = cnt[i] > 96 ? (cnt[i] + 95) / 96 : 1;
    char *b = (char *)heap_caps_malloc(65536, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        free(cnt); free(step); free(seen); free(smp); free(laps); free(tr);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    int n = snprintf(b, 65536, "{\"slot\":%d,\"laps\":[", id);
    bool first_lap = true;
    int cur_lap = -1;
    bool first_point = true;
    float *cur_sp = (float *)heap_caps_malloc(sizeof(float) * 128,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t *cur_tm = (uint32_t *)heap_caps_malloc(sizeof(uint32_t) * 128,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cur_sp || !cur_tm) {
        free(cur_sp); free(cur_tm); free(b); free(tr); free(laps);
        free(cnt); free(step); free(seen); free(smp);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    int cur_n = 0;
    for (uint32_t off = 0; off < h.sample_count && n < 58000; ) {
        uint32_t want = h.sample_count - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples(id, off, want, smp);
        if (!got) break;
        for (uint32_t k = 0; k < got && n < 58000; k++) {
            race_sample_v2_t *sm = &smp[k];
            if (sm->lap < 1 || sm->lap > h.lap_count || sm->lap > nslots) continue;
            if (!(sm->flags & 1)) continue;
            if (sm->lap == 1 && (int64_t)sm->t_ms < l1cut) continue;
            if (laps && sm->lap <= nlaps && (laps[sm->lap - 1].flags & 1)) continue;
            int li = sm->lap - 1;
            if ((seen[li]++ % step[li]) != 0) continue;
            double lat = sm->lat_e7 / 1e7, lon = sm->lon_e7 / 1e7;
            float x, y;
            if (have_tr) {
                pt_t q = track_geo_to_norm(tr, lat, lon);
                x = q.x; y = q.y;
            } else {
                x = (float)((lon - lon0) * 111320.0 * cos(lat0 * M_PI / 180.0));
                y = (float)((lat - lat0) * 111320.0);
            }
            if (sm->lap != cur_lap) {
                if (cur_lap >= 0) n = append_lap_arrays(b, n, 65536, cur_sp, cur_tm, cur_n);
                if (!first_lap) n += snprintf(b + n, 65536 - n, ",");
                n += snprintf(b + n, 65536 - n, "{\"lap\":%d,\"points\":[", sm->lap);
                cur_lap = sm->lap;
                first_lap = false;
                first_point = true;
                cur_n = 0;
            }
            n += snprintf(b + n, 65536 - n, "%s%.5f,%.5f", first_point ? "" : ",",
                          (double)x, (double)y);
            first_point = false;
            if (cur_n < 128) {
                cur_sp[cur_n] = sm->speed10 / 10.0f;
                cur_tm[cur_n] = sm->t_ms;
                cur_n++;
            }
        }
        off += got;
    }
    if (cur_lap >= 0) n = append_lap_arrays(b, n, 65536, cur_sp, cur_tm, cur_n);
    n += snprintf(b + n, 65536 - n, "]}");
    httpd_resp_set_type(req, "application/json");
    esp_err_t rr = httpd_resp_send(req, b, n);
    free(cur_sp); free(cur_tm); free(b); free(tr); free(laps);
    free(cnt); free(step); free(seen); free(smp);
    return rr;
}

static int session_csv_row(const race_hdr_t *h, const race_sample_v4_t *sm,
                           char *line, size_t cap) {
    if (!line || cap == 0 || !h || !sm) return 0;
    bool gcols = hdr_has_g(h);
    if (gcols)
        return snprintf(line, cap,
            "%.3f,0,%u,%.3f,%.7f,%.7f,%.3f,%.2f,%u,%u,%.3f,%.3f\n",
            (double)h->start_epoch + sm->t_ms / 1000.0, sm->lap, sm->t_ms / 1000.0,
            sm->lat_e7 / 1e7, sm->lon_e7 / 1e7, sm->speed10 / 36.0,
            sm->accuracy_cm == 0xFFFFu ? -1.0 : sm->accuracy_cm / 100.0,
            sm->sats, sm->fix_type,
            sm->g_lat_mg / 1000.0, sm->g_long_mg / 1000.0);
    return snprintf(line, cap,
        "%.3f,0,%u,%.3f,%.7f,%.7f,%.3f,%.2f,%u,%u\n",
        (double)h->start_epoch + sm->t_ms / 1000.0, sm->lap, sm->t_ms / 1000.0,
        sm->lat_e7 / 1e7, sm->lon_e7 / 1e7, sm->speed10 / 36.0,
        sm->accuracy_cm == 0xFFFFu ? -1.0 : sm->accuracy_cm / 100.0,
        sm->sats, sm->fix_type);
}

bool netcfg_dbg_first_csv_row(int slot, char *line, int cap) {
    race_hdr_t h;
    if (!line || cap <= 0 || slot < 0 || !race_store_info(slot, &h)) return false;
    race_sample_v4_t sm;
    for (int i = 0; i < (int)h.sample_count && i < 64; i++) {
        if (!race_store_read_sample_v4(slot, i, &sm)) break;
        if (sm.lap == 0 || sm.lap > h.lap_count || !(sm.flags & 1)) continue;
        int n = session_csv_row(&h, &sm, line, (size_t)cap);
        return n > 0;
    }
    return false;
}

static esp_err_t h_api_session_file(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    race_hdr_t h;
    if (id < 0 || !race_store_info(id, &h)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "session not found");
        return ESP_FAIL;
    }
    int64_t l1cut = session_lap1_cutoff_ms(id, &h);
    uint32_t nlaps = 0;
    race_lap_t *laps = race_store_load_laps(id, &nlaps);
    const uint32_t CHUNK = 512;
    bool gcols = hdr_has_g(&h);
    race_sample_v4_t *smp = (race_sample_v4_t *)heap_caps_malloc(
        sizeof(race_sample_v4_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const int OBUF_SZ = 32768;
    char *obuf = (char *)heap_caps_malloc((size_t)OBUF_SZ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!smp || !obuf) {
        free(smp); free(obuf); free(laps);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "text/csv");
    char line[512];
    bool v2 = true;
    int n = snprintf(line, sizeof line,
        "Format,3\nSession title,\"%s\"\nSession type,Lap timing\nTrack name,\"%s\"\n"
        "timestamp,fragment_id,lap_number,elapsed_time,latitude,longitude,speed%s%s\n"
        "unix time,,,s,deg,deg,m/s%s%s\n"
        ",,,,100: gps,100: gps,100: gps%s%s\n", h.track_name, h.track_name,
        v2 ? ",gps_accuracy_m,satellites,fix_type" : "",
        gcols ? ",g_lat_g,g_long_g" : "",
        v2 ? ",m,,count" : "",
        gcols ? ",g,g" : "",
        v2 ? ",100: gps,100: gps,100: gps" : "",
        gcols ? ",100: imu,100: imu" : "");
    httpd_resp_send_chunk(req, line, n);
    int outn = 0;
    for (uint32_t off = 0; off < h.sample_count; ) {
        uint32_t want = h.sample_count - off;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples_v4(id, off, want, smp);
        if (!got) break;
        for (uint32_t k = 0; k < got; k++) {
            race_sample_v4_t *sm = &smp[k];
            if (sm->lap == 0 || sm->lap > h.lap_count) continue;
            if (sm->lap == 1 && (int64_t)sm->t_ms < l1cut) continue;
            if (laps && sm->lap <= nlaps && (laps[sm->lap - 1].flags & 1)) continue;
            if (v2)
                n = session_csv_row(&h, sm, line, sizeof line);
            else
                n = snprintf(line, sizeof line, "%.3f,0,%u,%.3f,%.7f,%.7f,%.3f\n",
                             (double)h.start_epoch + sm->t_ms / 1000.0, sm->lap, sm->t_ms / 1000.0,
                             sm->lat_e7 / 1e7, sm->lon_e7 / 1e7, sm->speed10 / 36.0);
            if (n > 0 && outn + n > OBUF_SZ) {
                httpd_resp_send_chunk(req, obuf, outn);
                outn = 0;
            }
            if (n > OBUF_SZ) {
                httpd_resp_send_chunk(req, line, n);
                continue;
            }
            memcpy(obuf + outn, line, (size_t)n);
            outn += n;
        }
        off += got;
    }
    if (outn > 0) httpd_resp_send_chunk(req, obuf, outn);
    free(obuf);
    free(smp);
    free(laps);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t h_api_session_chunk(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    int seq = query_int(req, "seq", 0);
    int size = query_int(req, "size", 2000);
    race_hdr_t h;
    if (id < 0 || !race_store_info(id, &h)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "session not found");
        return ESP_FAIL;
    }
    if (seq < 0 || size < 1 || size > 8192) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad chunk");
        return ESP_FAIL;
    }
    uint32_t start = (uint32_t)seq * (uint32_t)size;
    if (start >= h.sample_count) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "beyond end");
        return ESP_FAIL;
    }
    uint32_t end = start + (uint32_t)size;
    if (end > h.sample_count) end = h.sample_count;
    char hdr[48];
    snprintf(hdr, sizeof(hdr), "%lu", (unsigned long)start);
    httpd_resp_set_hdr(req, "X-Sample-Start", hdr);
    snprintf(hdr, sizeof(hdr), "%lu", (unsigned long)end);
    httpd_resp_set_hdr(req, "X-Sample-End", hdr);
    snprintf(hdr, sizeof(hdr), "%lu", (unsigned long)h.sample_count);
    httpd_resp_set_hdr(req, "X-Sample-Total", hdr);
    snprintf(hdr, sizeof(hdr), "%d", seq);
    httpd_resp_set_hdr(req, "X-Chunk-Seq", hdr);

    size_t cap = (size_t)size * 128u + 1024u;
    char *out = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    uint32_t nlaps = 0;
    race_lap_t *laps = race_store_load_laps(id, &nlaps);
    const uint32_t CHUNK = 512;
    race_sample_v4_t *smp = (race_sample_v4_t *)heap_caps_malloc(
        sizeof(race_sample_v4_t) * CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!smp) {
        free(out); free(laps);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    bool v2 = true;
    int n = 0;
    char line[320];
    for (uint32_t pos = start; pos < end && (size_t)n < cap - 340; ) {
        uint32_t want = end - pos;
        if (want > CHUNK) want = CHUNK;
        uint32_t got = race_store_read_samples_v4(id, pos, want, smp);
        if (!got) break;
        for (uint32_t k = 0; k < got && (size_t)n < cap - 340; k++) {
            race_sample_v4_t *sm = &smp[k];
            if (sm->lap == 0 || sm->lap > h.lap_count) continue;
            if (laps && sm->lap <= nlaps && (laps[sm->lap - 1].flags & 1)) continue;
            int ln;
            if (v2) {
                ln = session_csv_row(&h, sm, line, sizeof line);
            } else {
                ln = snprintf(line, sizeof(line),
                    "%.3f,0,%u,%.3f,%.7f,%.7f,%.3f\n",
                    (double)h.start_epoch + sm->t_ms / 1000.0, sm->lap, sm->t_ms / 1000.0,
                    sm->lat_e7 / 1e7, sm->lon_e7 / 1e7, sm->speed10 / 36.0);
            }
            memcpy(out + n, line, (size_t)ln);
            n += ln;
        }
        pos += got;
    }
    free(smp);
    unsigned char digest[32];
    size_t digest_len = 0;
    psa_crypto_init();
    psa_status_t hs = psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)out,
                                       (size_t)n, digest, sizeof(digest), &digest_len);
    if (hs != PSA_SUCCESS || digest_len != sizeof(digest)) {
        free(out); free(laps);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "sha256");
        return ESP_FAIL;
    }
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    hex[64] = 0;
    httpd_resp_set_hdr(req, "X-Chunk-SHA256", hex);
    httpd_resp_set_type(req, "text/csv");
    esp_err_t r = httpd_resp_send(req, out, n);
    free(out); free(laps);
    return r;
}

static esp_err_t h_api_transfer(httpd_req_t *req) {
    char q[64] = {0}, v[16] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, "state", v, sizeof v) == ESP_OK) {
        if (!strcmp(v, "begin")) netcfg_transfer_begin();
        else if (!strcmp(v, "end")) netcfg_transfer_end();
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":1}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_control(httpd_req_t *req) {
    char body[64];
    int len = req->content_len;
    if (len >= (int)sizeof(body)) len = sizeof(body) - 1;
    int r = httpd_req_recv(req, body, len);
    if (r <= 0) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body"); return ESP_FAIL; }
    body[r] = 0;
    int cmd = 0;
    if (strstr(body, "cmd=home")) cmd = 1;
    else if (strstr(body, "cmd=perf")) cmd = 2;
    else if (strstr(body, "cmd=race")) cmd = 3;
    else if (strstr(body, "cmd=debug")) cmd = 4;
    else if (strstr(body, "cmd=nav") || strstr(body, "cmd=location")) cmd = 5;
    if (cmd) {
        taskENTER_CRITICAL(&s_mux);
        s_cmd = cmd;
        taskEXIT_CRITICAL(&s_mux);
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, cmd ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
}

/* ---- debug/inspection endpoints ---- */
static esp_err_t h_api_gps(httpd_req_t *req) {
    char q[160] = {0}, v[32];
    double lat = 0, lon = 0;
    float spd = 0, crs = 0;
    bool ok = false;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "lat", v, sizeof v) == ESP_OK) { lat = strtod(v, NULL); ok = true; }
        if (httpd_query_key_value(q, "lon", v, sizeof v) == ESP_OK) { lon = strtod(v, NULL); ok = true; }
        if (httpd_query_key_value(q, "speed", v, sizeof v) == ESP_OK) spd = (float)strtod(v, NULL);
        if (httpd_query_key_value(q, "course", v, sizeof v) == ESP_OK) crs = (float)strtod(v, NULL);
    }
    if (ok) {
        gps_state_t *gp = gps_get();
        gp->lat = lat; gp->lon = lon;
        gp->has_pos = true;
        gp->fix_type = 2; gp->fix_quality = 1;
        gp->sats_used = 12; gp->hdop = 0.8f;
        gp->speed_kmh = spd; gp->course = crs;
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_key(httpd_req_t *req) {
    char q[32] = {0}, v[12];
    int k = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, "b", v, sizeof v) == ESP_OK) {
        if (!strcmp(v, "up")) k = 1;
        else if (!strcmp(v, "down")) k = 2;
        else if (!strcmp(v, "push")) k = 3;
        else if (!strcmp(v, "back")) k = 4;
    }
    if (k) {
        taskENTER_CRITICAL(&s_mux);
        s_key = k;
        taskEXIT_CRITICAL(&s_mux);
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, k ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_goto(httpd_req_t *req) {
    char q[64] = {0}, v[16];
    int n = -1, e = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "n", v, sizeof v) == ESP_OK) n = atoi(v);
        if (httpd_query_key_value(q, "e", v, sizeof v) == ESP_OK) e = atoi(v);
    }
    if (n < 0 || n >= SC_COUNT) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad n");
        return ESP_FAIL;
    }
    taskENTER_CRITICAL(&s_mux);
    s_goto = n; s_goto_enter = e;
    taskEXIT_CRITICAL(&s_mux);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":1}", HTTPD_RESP_USE_STRLEN);
}

/* raw 320x240 RGB565 framebuffer (native little-endian) for UI inspection.
 * ?f=1 freezes the UI (no redraw) for a tear-free dump; ?f=0 unfreezes. */
static esp_err_t h_api_fb(httpd_req_t *req) {
    char q[32] = {0}, v[8];
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, "f", v, sizeof v) == ESP_OK) {
        if (atoi(v) == 1) {
            g_ui_freeze = true;
            vTaskDelay(pdMS_TO_TICKS(80));   /* let the in-flight frame finish */
        } else {
            g_ui_freeze = false;
            httpd_resp_set_type(req, "text/plain");
            return httpd_resp_send(req, "ok", 2);
        }
    }
    httpd_resp_set_type(req, "application/octet-stream");
    return httpd_resp_send(req, (const char *)gfx_fb(), LCD_W * LCD_H * 2);
}

static esp_err_t h_api_track_import(httpd_req_t *req) {
    int slot = query_int(req, "id", -1);
    int len = req->content_len;
    int nsec = query_int(req, "nsec", 0);
    if (nsec < 0) nsec = 0;
    if (nsec > MAX_SECTIONS) nsec = MAX_SECTIONS;
    int npts = query_int(req, "npts", TRK_N);
    if (npts != TRK_N && npts != TRK_N_LEGACY) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid npts");
        return ESP_FAIL;
    }
    const int point_bytes = npts * 2 * (int)sizeof(float);
    if (slot >= (int)TSTORE_EXT_SLOTS || len < point_bytes ||
        len > point_bytes + MAX_SECTIONS * (int)sizeof(float)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid track import");
        return ESP_FAIL;
    }
    uint8_t *body = (uint8_t *)heap_caps_malloc((size_t)len,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    int got = 0;
    while (got < len) {
        int r = httpd_req_recv(req, (char *)body + got, len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) break;
        got += r;
    }
    bool ok = got == len;
    track_t *t = (track_t *)heap_caps_malloc(sizeof(track_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t) { free(body); httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    memset(t, 0, sizeof(*t));
    t->N = TRK_N;
    t->lapTarget = 30.0f;
    t->widthM = (float)query_double(req, "width", TRACK_WIDTH_M);
    if (t->widthM < 1.0f) t->widthM = 1.0f;
    if (t->widthM > 50.0f) t->widthM = 50.0f;
    t->start_width = (float)query_double(req, "start_width", START_LINE_WIDTH_M);
    if (t->start_width < 1.0f) t->start_width = 1.0f;
    if (t->start_width > 50.0f) t->start_width = 50.0f;
    t->start_offset = (float)query_double(req, "offset", 0.0);
    if (t->start_offset < -50.0f) t->start_offset = -50.0f;
    if (t->start_offset > 50.0f) t->start_offset = 50.0f;
    t->geo = query_int(req, "geo", 0) != 0;
    t->glat0 = query_double(req, "glat0", 0.0);
    t->glon0 = query_double(req, "glon0", 0.0);
    t->nscale = (float)query_double(req, "nscale", 0.0);
    t->nox = (float)query_double(req, "nox", 0.0);
    t->noy = (float)query_double(req, "noy", 0.0);
    t->reverse = query_int(req, "reverse", 0) ? 1 : 0;
    t->vehicle = query_int(req, "vehicle", 0);
    t->revision = (uint32_t)query_int(req, "revision", 1);
    if (t->revision == 0) t->revision = 1;
    t->lengthM = (float)query_double(req, "length_m", 1.0);
    if (t->lengthM < 1.0f) t->lengthM = 1.0f;
    char name[64] = {0}, uu[40] = {0}, rv[40] = {0}, parent[40] = {0};
    query_str(req, "name", name, sizeof(name));
    if (!name[0]) snprintf(name, sizeof(name), "RESTORE");
    snprintf(t->name, sizeof(t->name), "%s", name);
    if (query_str(req, "uuid", uu, sizeof(uu)) && uu[0] &&
        !rb_uuid_parse(uu, &t->id)) ok = false;
    if (query_str(req, "revision_id", rv, sizeof(rv)) && rv[0] &&
        !rb_uuid_parse(rv, &t->rev_id)) ok = false;
    if (query_str(req, "parent_revision", parent, sizeof(parent)) && parent[0] &&
        !rb_uuid_parse(parent, &t->parent_rev_id)) ok = false;
    bool exists = false;
    bool storage_full = false;
    if (ok) {
        const float *f = (const float *)body;
        if (npts == TRK_N) {
            for (int i = 0; i < TRK_N; i++) {
                t->points[i].x = f[i * 2];
                t->points[i].y = f[i * 2 + 1];
            }
        } else {
            /* legacy 360-point track: resample to 480 like the legacy loader */
            for (int i = 0; i < TRK_N; i++) {
                double ff = (double)i * TRK_N_LEGACY / TRK_N;
                int i0 = (int)ff;
                int i1 = (i0 + 1) % TRK_N_LEGACY;
                float tt = (float)(ff - i0);
                t->points[i].x = f[i0 * 2] + (f[i1 * 2] - f[i0 * 2]) * tt;
                t->points[i].y = f[i0 * 2 + 1] + (f[i1 * 2 + 1] - f[i0 * 2 + 1]) * tt;
            }
        }
        if (len >= point_bytes + nsec * (int)sizeof(float)) {
            const float *sec = (const float *)(body + point_bytes);
            t->nsec = nsec;
            for (int i = 0; i < nsec; i++) t->sections[i] = sec[i];
        }
        int target_slot = slot;
        int found_slot = -1;
        if (!rb_uuid_is_zero(&t->id)) found_slot = tstore_find_slot_by_uuid(&t->id, NULL);
        if (target_slot < 0) {
            if (found_slot >= 0) { target_slot = found_slot; exists = true; }
            else target_slot = tstore_first_free();
        } else if (found_slot >= 0 && found_slot != target_slot) {
            target_slot = found_slot;
            exists = true;
        }
        if (target_slot < 0 || target_slot >= (int)TSTORE_EXT_SLOTS) {
            ok = false;
            storage_full = true;
        } else {
            slot = target_slot;
            double sf = query_double(req, "start_f", 0.0);
            sf = fmod(sf, 1.0);
            if (sf < 0.0) sf += 1.0;
            pt_t a = track_point_at(t, (float)sf - 0.004f);
            pt_t b = track_point_at(t, (float)sf + 0.004f);
            float hdg = atan2f(b.y - a.y, b.x - a.x);
            if (t->reverse) hdg += (float)M_PI;
            pt_t q = track_point_at(t, (float)sf);
            if (t->geo && t->nscale > 1e-9f) {
                float offn = t->start_offset * t->nscale;
                q.x += sinf(hdg) * offn;
                q.y += -cosf(hdg) * offn;
                geo_ref_t r = { t->glat0, t->glon0 };
                double lat, lon;
                geo_from_meters(&r, (q.x - t->nox) / t->nscale,
                                (q.y - t->noy) / t->nscale, &lat, &lon);
                t->line_lat = lat;
                t->line_lon = lon;
            }
            t->line_hdg = hdg;
            t->start_hdg = hdg;
            t->hasBest = false;
            track_finalize(t);
            /* Geo imports take perimeter from the geometry itself instead of
             * trusting a possibly stale/wrong length_m query parameter. */
            if (t->geo && t->nscale > 1e-9f) {
                float geom = track_geometry_perimeter(t);
                if (geom > 1.0f) t->lengthM = geom;
            }
            if (!exists) {
                bool same_track = false;
                track_t *prior = (track_t *)heap_caps_malloc(sizeof(track_t),
                                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (prior && tstore_load(slot, prior)) {
                    same_track = !rb_uuid_is_zero(&prior->id) &&
                                 rb_uuid_equal(&prior->id, &t->id);
                }
                free(prior);
                ok = tstore_save(slot, t);
                if (ok && !same_track) track_img_clear_legacy_slot(slot);
            }
        }
    }
    char resp[320] = "{\"ok\":0}";
    if (ok) {
        char idbuf[40], revbuf[40];
        rb_uuid_format(&t->id, idbuf, sizeof(idbuf));
        rb_uuid_format(&t->rev_id, revbuf, sizeof(revbuf));
        snprintf(resp, sizeof(resp),
                 "{\"ok\":1,\"id\":%d,\"uuid\":\"%s\",\"version\":%u,"
                 "\"revision_id\":\"%s\",\"exists\":%d}",
                 slot, idbuf, (unsigned)t->revision, revbuf, exists ? 1 : 0);
    } else if (storage_full) {
        snprintf(resp, sizeof(resp), "{\"ok\":0,\"error\":\"storage_full\"}");
    }
    free(t);
    free(body);
    httpd_resp_set_type(req, "application/json");
    if (storage_full && !ok)
        httpd_resp_set_status(req, "507 Insufficient Storage");
    return httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_track_image(httpd_req_t *req) {
    if (query_int(req, "clear", 0) != 0) {
        bool ok = track_img_clear_all();
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}",
                               HTTPD_RESP_USE_STRLEN);
    }
    int id = query_int(req, "id", -1);
    double x0 = query_double(req, "x0", NAN);
    double y0 = query_double(req, "y0", NAN);
    double x1 = query_double(req, "x1", NAN);
    double y1 = query_double(req, "y1", NAN);
    int len = req->content_len;
    if (id < 0 || len <= 6 || len > 127000 ||
        !isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1) ||
        x1 <= x0 || y1 <= y0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid image request");
        return ESP_FAIL;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc((size_t)len,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < len) {
        int r = httpd_req_recv(req, (char *)buf + got, len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) break;
        got += r;
    }
    bool ok = false;
    if (got == len) {
        track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        bool have_tr = tr && tstore_load(id, tr);
        ok = track_img_save_for(id, have_tr ? &tr->id : NULL, buf, len,
                                (float)x0, (float)y0, (float)x1, (float)y1);
        free(tr);
    }
    free(buf);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_perf_records(httpd_req_t *req) {
    const int cap = 65536;
    char *b = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    int n = snprintf(b, cap, "{\"count\":%d,\"records\":[", g.perf_rec_n);
    for (int i = 0; i < g.perf_rec_n && n < cap - 4096; i++) {
        const perf_record_t *r = &g.perf_records[i];
        n += snprintf(b + n, cap - n,
            "%s{\"index\":%d,\"mode\":%u,\"speed_a\":%d,\"speed_b\":%d,"
            "\"seconds\":%.3f,\"distance_m\":%.2f,\"timestamp\":%lu,\"car\":\"%s\",\"samples\":[",
            i ? "," : "", i, (unsigned)r->mode, r->speed_a, r->speed_b,
            (double)r->seconds, (double)r->distance_m,
            (unsigned long)r->timestamp, r->car[0] ? r->car : "unknown");
        for (int k = 0; k < r->sample_count && k < PERF_CURVE_POINTS && n < cap - 64; k++) {
            const perf_sample_t *s = &r->samples[k];
            n += snprintf(b + n, cap - n, "%s[%u,%d,%d]",
                          k ? "," : "", (unsigned)s->t_ms, s->speed10, s->g100);
        }
        n += snprintf(b + n, cap - n, "]}");
    }
    n += snprintf(b + n, cap - n, "]}");
    httpd_resp_set_type(req, "application/json");
    esp_err_t rr = httpd_resp_send(req, b, n);
    free(b);
    return rr;
}
static esp_err_t h_api_perf_rename(httpd_req_t *req) {
    int index = query_int(req, "index", -1);
    char car[16] = {0};
    bool has = query_str(req, "car", car, sizeof(car)) && car[0];
    bool ok = has && app_perf_rename(index, car);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}",
                           HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_font_missing(httpd_req_t *req) {
    char b[768];
    int n = snprintf(b, sizeof b, "{\"cps\":[");
    int cnt = font_extra_missing_count();
    for (int i = 0; i < cnt && n < (int)sizeof(b) - 16; i++) {
        uint32_t cp = font_extra_missing_get(i);
        n += snprintf(b + n, sizeof(b) - n, "%s%lu", i ? "," : "",
                      (unsigned long)cp);
    }
    snprintf(b + n, sizeof(b) - n, "]}");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, b, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_font_glyph(httpd_req_t *req) {
    uint32_t cp = (uint32_t)query_int(req, "cp", -1);
    if (cp < 0x80 || req->content_len != 32) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad glyph");
        return ESP_FAIL;
    }
    uint8_t bits[32];
    int got = 0;
    while (got < 32) {
        int r = httpd_req_recv(req, (char *)bits + got, 32 - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) break;
        got += r;
    }
    bool ok = got == 32 && font_extra_add(cp, bits);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, ok ? "{\"ok\":1}" : "{\"ok\":0}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_track_image_info(httpd_req_t *req) {
    int id = query_int(req, "id", -1);
    int w = 0, h = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool ok = false;
    if (id >= 0) {
        track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (tr && tstore_load(id, tr))
            ok = track_img_info_for(id, &tr->id, &w, &h, &x0, &y0, &x1, &y1);
        free(tr);
    }
    char resp[192];
    if (ok) {
        snprintf(resp, sizeof resp,
                 "{\"ok\":1,\"w\":%d,\"h\":%d,"
                 "\"x0\":%.6f,\"y0\":%.6f,\"x1\":%.6f,\"y1\":%.6f}",
                 w, h, (double)x0, (double)y0, (double)x1, (double)y1);
    } else {
        snprintf(resp, sizeof resp, "{\"ok\":0}");
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
}

static void start_httpd(void) {
    if (s_httpd) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 16384;
    cfg.max_uri_handlers = 48;   /* UI + debug + race storage + satellite + font + import */
    if (httpd_start(&s_httpd, &cfg) != ESP_OK) { s_httpd = NULL; return; }
    httpd_uri_t u1 = { .uri = "/", .method = HTTP_GET, .handler = h_index };
    httpd_uri_t u2 = { .uri = "/status", .method = HTTP_GET, .handler = h_status };
    httpd_uri_t u3 = { .uri = "/save", .method = HTTP_POST, .handler = h_save };
    httpd_uri_t u4 = { .uri = "/api/status", .method = HTTP_GET, .handler = h_api_status };
    httpd_uri_t u5 = { .uri = "/api/tracks", .method = HTTP_GET, .handler = h_api_tracks };
    httpd_uri_t u6 = { .uri = "/api/control", .method = HTTP_POST, .handler = h_api_control };
    httpd_uri_t u7 = { .uri = "/api/scan", .method = HTTP_GET, .handler = h_api_scan };
    httpd_uri_t u8 = { .uri = "/api/rescan", .method = HTTP_GET, .handler = h_api_rescan };
    httpd_uri_t u9 = { .uri = "/api/goto", .method = HTTP_GET, .handler = h_api_goto };
    httpd_uri_t u10 = { .uri = "/api/fb", .method = HTTP_GET, .handler = h_api_fb };
    httpd_uri_t u11 = { .uri = "/api/key", .method = HTTP_GET, .handler = h_api_key };
    httpd_uri_t u12 = { .uri = "/api/gps", .method = HTTP_GET, .handler = h_api_gps };
    httpd_uri_t u13 = { .uri = "/api/track", .method = HTTP_GET, .handler = h_api_track };
    httpd_uri_t u14 = { .uri = "/api/track", .method = HTTP_DELETE, .handler = h_api_track };
    httpd_uri_t u15 = { .uri = "/api/sessions", .method = HTTP_GET, .handler = h_api_sessions };
    httpd_uri_t u16 = { .uri = "/api/session", .method = HTTP_GET, .handler = h_api_session };
    httpd_uri_t u17 = { .uri = "/api/session", .method = HTTP_DELETE, .handler = h_api_session };
    httpd_uri_t u18 = { .uri = "/api/session/lap", .method = HTTP_DELETE, .handler = h_api_session_lap_delete };
    httpd_uri_t u19 = { .uri = "/api/session/file", .method = HTTP_GET, .handler = h_api_session_file };
    httpd_uri_t u20 = { .uri = "/api/track", .method = HTTP_POST, .handler = h_api_track };
    httpd_uri_t u21 = { .uri = "/api/session/laps", .method = HTTP_GET, .handler = h_api_session_laps };
    httpd_uri_t u22 = { .uri = "/api/logs", .method = HTTP_GET, .handler = h_api_logs };
    httpd_uri_t u23 = { .uri = "/api/log", .method = HTTP_GET, .handler = h_api_log };
    httpd_uri_t u24 = { .uri = "/api/log/rename", .method = HTTP_POST, .handler = h_api_log_rename };
    httpd_uri_t u25 = { .uri = "/api/session/traces", .method = HTTP_GET, .handler = h_api_session_traces };
    httpd_uri_t u26 = { .uri = "/api/track/image", .method = HTTP_POST, .handler = h_api_track_image };
    httpd_uri_t u30 = { .uri = "/api/track/import", .method = HTTP_POST, .handler = h_api_track_import };
    httpd_uri_t u31 = { .uri = "/api/track/image", .method = HTTP_GET, .handler = h_api_track_image_info };
    httpd_uri_t u27 = { .uri = "/api/v2/manifest", .method = HTTP_GET, .handler = h_api_v2_manifest };
    httpd_uri_t u28 = { .uri = "/api/session/chunk", .method = HTTP_GET, .handler = h_api_session_chunk };
    httpd_uri_t u29 = { .uri = "/api/transfer", .method = HTTP_POST, .handler = h_api_transfer };
    httpd_uri_t u32 = { .uri = "/api/perf/records", .method = HTTP_GET, .handler = h_api_perf_records };
    httpd_uri_t u33 = { .uri = "/api/perf/rename", .method = HTTP_POST, .handler = h_api_perf_rename };
    httpd_uri_t u34 = { .uri = "/api/font/missing", .method = HTTP_GET, .handler = h_api_font_missing };
    httpd_uri_t u35 = { .uri = "/api/font/glyph", .method = HTTP_POST, .handler = h_api_font_glyph };
    httpd_uri_t u36 = { .uri = "/api/session/import", .method = HTTP_POST, .handler = h_api_session_import };
    httpd_uri_t u37 = { .uri = "/api/log/import", .method = HTTP_POST, .handler = h_api_log_import };
    httpd_register_uri_handler(s_httpd, &u1);
    httpd_register_uri_handler(s_httpd, &u2);
    httpd_register_uri_handler(s_httpd, &u3);
    httpd_register_uri_handler(s_httpd, &u4);
    httpd_register_uri_handler(s_httpd, &u5);
    httpd_register_uri_handler(s_httpd, &u6);
    httpd_register_uri_handler(s_httpd, &u7);
    httpd_register_uri_handler(s_httpd, &u8);
    httpd_register_uri_handler(s_httpd, &u9);
    httpd_register_uri_handler(s_httpd, &u10);
    httpd_register_uri_handler(s_httpd, &u11);
    httpd_register_uri_handler(s_httpd, &u12);
    httpd_register_uri_handler(s_httpd, &u13);
    httpd_register_uri_handler(s_httpd, &u14);
    httpd_register_uri_handler(s_httpd, &u15);
    httpd_register_uri_handler(s_httpd, &u16);
    httpd_register_uri_handler(s_httpd, &u17);
    httpd_register_uri_handler(s_httpd, &u18);
    httpd_register_uri_handler(s_httpd, &u19);
    httpd_register_uri_handler(s_httpd, &u20);
    httpd_register_uri_handler(s_httpd, &u21);
    httpd_register_uri_handler(s_httpd, &u22);
    httpd_register_uri_handler(s_httpd, &u23);
    httpd_register_uri_handler(s_httpd, &u24);
    httpd_register_uri_handler(s_httpd, &u25);
    httpd_register_uri_handler(s_httpd, &u26);
    httpd_register_uri_handler(s_httpd, &u27);
    httpd_register_uri_handler(s_httpd, &u28);
    httpd_register_uri_handler(s_httpd, &u29);
    httpd_register_uri_handler(s_httpd, &u32);
    httpd_register_uri_handler(s_httpd, &u33);
    httpd_register_uri_handler(s_httpd, &u34);
    httpd_register_uri_handler(s_httpd, &u35);
    httpd_register_uri_handler(s_httpd, &u30);
    httpd_register_uri_handler(s_httpd, &u31);
    httpd_register_uri_handler(s_httpd, &u36);
    httpd_register_uri_handler(s_httpd, &u37);
}

static void wifi_hw_init_once(void) {
    if (s_hw_inited) return;
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        ESP_ERROR_CHECK(err);
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        ESP_ERROR_CHECK(err);
    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&ic));
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_evt, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_evt, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &wifi_evt, NULL, NULL);
    s_hw_inited = true;
}

void netcfg_start_ap(void) {
    if (s_started) return;
    wifi_hw_init_once();
    if (!s_ap_ssid_set) {
        uint8_t mac[6] = {0};
        esp_wifi_get_mac(WIFI_IF_AP, mac);
        snprintf(s_ap_ssid, sizeof s_ap_ssid, "RaceBrick-%02X%02X", mac[4], mac[5]);
        s_ap_ssid_set = true;
    }

    wifi_config_t ap;
    memset(&ap, 0, sizeof(ap));
    setstr(ap.ap.ssid, sizeof(ap.ap.ssid), s_ap_ssid);
    ap.ap.ssid_len = (uint8_t)strlen(s_ap_ssid);
    setstr(ap.ap.password, sizeof(ap.ap.password), "racebrick");
    ap.ap.channel = 1;
    ap.ap.max_connection = 2;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    esp_wifi_set_config(WIFI_IF_AP, &ap);

    char ssid[33], pass[65];
    bool have_creds = load_creds(ssid, sizeof ssid, pass, sizeof pass);
    wifi_config_t sta;
    memset(&sta, 0, sizeof(sta));

    /* SoftAP is always kept. If a saved STA network exists, boot APSTA and
     * auto-connect it in the background (failures never stop the AP). */
    s_connected = false;
    s_connecting = false;
    s_connect_failed = false;
    s_sta_inflight = false;
    s_ignore_next_disc = false;
    s_sta_desired = false;
    s_next_retry_us = 0;
    s_retry_count = 0;
    s_ip[0] = 0;
    s_sta_ssid[0] = 0;
    if (have_creds) {
        setstr(sta.sta.ssid, sizeof(sta.sta.ssid), ssid);
        setstr(sta.sta.password, sizeof(sta.sta.password), pass);
        sta.sta.threshold.authmode = WIFI_AUTH_OPEN;
        snprintf(s_sta_ssid, sizeof s_sta_ssid, "%s", ssid);
        s_sta_desired = true;
        s_connecting = true;
        s_connect_t0 = esp_timer_get_time();
    }
    esp_err_t err = esp_wifi_set_mode(have_creds ? WIFI_MODE_APSTA : WIFI_MODE_AP);
    if (err != ESP_OK) ESP_LOGW(TAG, "set_mode failed: %s", esp_err_to_name(err));
    esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (have_creds) esp_wifi_set_config(WIFI_IF_STA, &sta);
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        s_connected = false;
        s_connecting = false;
        s_sta_desired = false;
        s_sta_ssid[0] = 0;
        return;
    }
    s_started = true;
    esp_err_t tx = esp_wifi_set_max_tx_power(WIFI_AP_TX_POWER_QDBM);
    ESP_LOGI(TAG, "AP TX power set %d qdBm: %s", WIFI_AP_TX_POWER_QDBM, esp_err_to_name(tx));

    /* No boot-time AP scan: /api/scan performs it on demand for WiFi Setup.
     * Scanning here blocked the first UI frame for ~3 s. */
    start_httpd();
    ESP_LOGI(TAG, "SoftAP '%s' up, open http://192.168.4.1 (scan: %d APs)", s_ap_ssid, s_naps);
    if (have_creds) {
        ESP_LOGI(TAG, "boot STA saved '%s' connecting (pass len %u)",
                 ssid, (unsigned)strlen(pass));
        sta_connect_now();
    }
}

/* Stop STA + SoftAP RF, HTTP server and scans while keeping NVS credentials.
 * USB dbgcon remains available for recovery; netcfg_power_on() restores the
 * normal APSTA/STA boot behaviour. */
bool netcfg_power_off(void) {
    s_transfer_busy = false;
    s_transfer_until_us = 0;
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    if (s_scan_busy) {
        int64_t t0 = esp_timer_get_time();
        while (s_scan_busy && esp_timer_get_time() - t0 < 2000000LL)
            vTaskDelay(pdMS_TO_TICKS(10));
    }
    s_scanning = false;
    s_connected = false;
    s_connecting = false;
    s_connect_failed = false;
    s_sta_desired = false;
    s_sta_inflight = false;
    s_ignore_next_disc = false;
    s_next_retry_us = 0;
    s_retry_count = 0;
    s_ip[0] = 0;
    s_sta_ssid[0] = 0;
    s_naps = 0;
    s_scan_us = 0;
    if (!s_started) return true;
    esp_wifi_disconnect();
    esp_err_t err = esp_wifi_stop();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED)
        ESP_LOGW(TAG, "esp_wifi_stop: %s", esp_err_to_name(err));
    s_started = false;
    ESP_LOGI(TAG, "WiFi power OFF: STA/AP/HTTP stopped, NVS credentials kept");
    return true;
}

bool netcfg_power_on(void) {
    if (s_started) return true;
    netcfg_start_ap();
    return s_started;
}
