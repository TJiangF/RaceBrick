#include "btmap.h"
#include "config.h"
#include "gps.h"
#include "netcfg.h"

#include <string.h>
#include <math.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "host/ble_att.h"
#include "host/ble_sm.h"
#include "host/ble_hs_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "os/os_mbuf.h"

void ble_store_config_init(void);

static const char *TAG = "btmap";

#define BT_W BT_FRAME_W
#define BT_H BT_FRAME_H
#define BT_FRAME_MAX (80 * 1024)
#define BT_MAX_PARTS 4000
#define BT_TYPE_FRAME 5
#define BT_TYPE_ALBUM 6
#define BT_ALBUM_W 96
#define BT_ALBUM_H 96
#define BT_DEVICE_NAME "RaceBrick"

/* 6e400001-b5a3-f393-e0a9-e50e24dcca9e */
static const ble_uuid128_t s_svc_uuid = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
/* 6e400002-... (phone -> device) */
static const ble_uuid128_t s_rx_uuid = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
/* 6e400003-... (device -> phone) */
static const ble_uuid128_t s_tx_uuid = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

static bool s_started, s_enabled, s_synced;
static bool s_connected, s_subscribed;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_tx_handle;
static uint8_t s_own_addr_type;

static uint16_t *s_front, *s_back;
static uint8_t *s_wire;
static uint16_t *volatile s_album_px;
static uint16_t *s_album_spare;
static uint16_t *s_album_third;
static uint32_t s_album_hash;
static volatile bool s_album_ready;
static volatile uint32_t s_album_seq;
static uint16_t s_album_accent;
static uint32_t s_album_accent_seq;
static bool s_album_accent_valid;
static bool s_album_black_dominant;
static int s_near_black = 40;
static int s_black_majority = 50;
static volatile int s_album_w, s_album_h;
static SemaphoreHandle_t s_lock;
static volatile bool s_have;
static volatile int s_w, s_h;
static volatile int s_frames, s_last_bytes;
static volatile int64_t s_last_us;

static volatile bool s_media_playing;
static volatile int s_media_pos_ms = 0;
static volatile int s_media_dur_ms = 0;
static volatile int s_media_vol = -1;
static volatile int s_media_volmax = 0;
static char s_media_title[128];
static char s_media_artist[128];
static char s_media_album[128];
static char s_media_lyric_src[16] = "NONE";
static int s_media_lyric_mode;
static int s_media_lyric_offset = 0;
static char s_media_lyrics[5][192];
static int s_media_lyric_active;
static bool s_media_lyrics_valid;
static volatile int s_nav_remain = -1;
static volatile int s_nav_total = 0;
static volatile bool s_ready_pending;
static volatile bool s_k_pending;
static bool s_cover_refresh_pending;
static int s_cover_refresh_token;
static volatile int s_k_id;
static int64_t s_last_gps_us;

/* WiFi provisioning commands are queued from the NimBLE GATT callback and
 * executed by the main task in btmap_poll(), never inside the BLE host call. */
static char s_wifi_cmd[256];
static volatile bool s_wifi_pending;
static portMUX_TYPE s_wifi_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_last_wifi_status_us;

static uint8_t s_write_buf[512];
static uint8_t s_seen[(BT_MAX_PARTS + 7) / 8];
static int s_rx_id = -1, s_rx_type = -1, s_rx_total, s_rx_parts, s_rx_got;

static int gap_event(struct ble_gap_event *event, void *arg);

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void advertise(void) {
    if (!s_enabled || !s_synced || s_connected) return;

    struct ble_hs_adv_fields fields;
    memset(&fields, 0, sizeof fields);
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &s_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGW(TAG, "adv fields: %d", rc);
        return;
    }

    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof rsp);
    const char *name = ble_svc_gap_device_name();
    rsp.name = (uint8_t *)name;
    rsp.name_len = strlen(name);
    rsp.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);

    struct ble_gap_adv_params params;
    memset(&params, 0, sizeof params);
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_FAST_INTERVAL1_MIN;
    params.itvl_max = BLE_GAP_ADV_FAST_INTERVAL1_MAX;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc == 0) ESP_LOGI(TAG, "advertising as %s", BT_DEVICE_NAME);
    else if (rc != BLE_HS_EALREADY) ESP_LOGW(TAG, "adv start: %d", rc);
}

static void send_line(const char *text) {
    if (!s_subscribed || s_conn == BLE_HS_CONN_HANDLE_NONE || s_tx_handle == 0) return;
    uint16_t len = (uint16_t)strlen(text);
    struct os_mbuf *om = ble_hs_mbuf_from_flat(text, len);
    if (!om) return;
    int rc = ble_gatts_notify_custom(s_conn, s_tx_handle, om);
    if (rc != 0) ESP_LOGD(TAG, "notify %d", rc);
}

static void send_gps(void) {
    gps_state_t *gp = gps_get();
    if (!(gp->fix_type >= 1 && gp->has_pos)) return;
    float acc = gp->hdop * 5.0f;
    if (!isfinite(acc) || acc <= 0 || acc > 99.9f) acc = 99.9f;
    char b[160];
    snprintf(b, sizeof b, "#G,%.7f,%.7f,%.1f,%.2f,%.1f,%.1f,0",
             gp->lat, gp->lon, gp->course, gp->speed_kmh / 3.6f, acc, gp->alt);
    send_line(b);
}

static bool decode_frame(const uint8_t *d, int n) {
    if (n < 48 || !s_back) return false;
    const uint8_t *p = d;
    uint16_t frame_id = rd16(p); p += 2;
    p += 4 + 4;                              /* x0, y0 */
    uint16_t w = rd16(p); p += 2;
    uint16_t h = rd16(p); p += 2;
    uint16_t flags = rd16(p); p += 2;
    if (w != BT_W || h != BT_H || !(flags & 0x8000)) {
        ESP_LOGW(TAG, "bad frame hdr %ux%u flags=%04x", w, h, flags);
        return false;
    }
    uint16_t pal[16];
    for (int i = 0; i < 16; i++) { pal[i] = rd16(p); p += 2; }

    const uint8_t *end = d + n;
    int total = BT_W * BT_H, idx = 0;
    while (idx < total && p < end) {
        uint8_t v = *p++;
        int run = (v >> 4) + 1;
        int col = v & 15;
        if ((v >> 4) == 15) {
            if (p >= end) break;
            run = 16 + *p++;
        }
        if (run > total - idx) run = total - idx;
        uint16_t c = pal[col];
        for (int k = 0; k < run; k++) s_back[idx++] = c;
    }
    if (idx != total) {
        ESP_LOGW(TAG, "short frame %d/%d id=%u", idx, total, frame_id);
        return false;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint16_t *t = s_front; s_front = s_back; s_back = t;
    s_w = BT_W; s_h = BT_H; s_have = true; s_frames++;
    xSemaphoreGive(s_lock);
    s_last_bytes = n;
    s_last_us = esp_timer_get_time();
    s_k_id = frame_id;
    s_k_pending = true;
    if (s_frames == 1 || (s_frames % 10) == 0)
        ESP_LOGI(TAG, "frame %d: %dx%d, %d bytes", s_frames, BT_W, BT_H, n);
    return true;
}

static uint32_t art_hash(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void reset_rx(void) {
    s_rx_id = -1;
    s_rx_type = -1;
    s_rx_total = s_rx_parts = s_rx_got = 0;
}

static void handle_bulk(const uint8_t *b, int len) {
    if (len < 15) return;
    int type = b[1];
    int id = b[2];
    int parts = rd16(b + 3);
    int seq = rd16(b + 5);
    uint32_t total = rd32(b + 7);
    uint32_t off = rd32(b + 11);
    int plen = len - 15;

    if (type != BT_TYPE_FRAME && type != BT_TYPE_ALBUM) return;
    if (parts <= 0 || parts > BT_MAX_PARTS || seq >= parts || plen <= 0 ||
        total == 0 || total > BT_FRAME_MAX || off > total ||
        (uint32_t)plen > total - off) {
        reset_rx();
        return;
    }
    if (type == BT_TYPE_ALBUM && total != (uint32_t)(BT_ALBUM_W * BT_ALBUM_H * 2)) {
        reset_rx();
        return;
    }
    if (id != s_rx_id || type != s_rx_type || total != s_rx_total || parts != s_rx_parts) {
        reset_rx();
        s_rx_id = id;
        s_rx_type = type;
        s_rx_total = (int)total;
        s_rx_parts = parts;
        memset(s_seen, 0, sizeof s_seen);
    }
    if (!(s_seen[seq >> 3] & (1u << (seq & 7)))) {
        s_seen[seq >> 3] |= (uint8_t)(1u << (seq & 7));
        s_rx_got++;
    }
    memcpy(s_wire + off, b + 15, plen);
    if (s_rx_got == s_rx_parts) {
        if (type == BT_TYPE_FRAME) {
            decode_frame(s_wire, (int)total);
        } else if (s_album_px && s_album_spare && s_album_third) {
            /* The phone can resend the same cover; ignore duplicates. For a
             * new cover, decode into the spare buffer and swap pointers so the
             * renderer never sees a half-written image (visible flicker). */
            uint32_t h = art_hash(s_wire, (size_t)total);
            bool was_ready = s_album_ready;
            if (h != s_album_hash) {
                memcpy(s_album_spare, s_wire, (size_t)total);
                uint16_t *old = s_album_px;
                s_album_px = s_album_spare;
                s_album_spare = s_album_third;
                s_album_third = old;
                s_album_hash = h;
                s_album_seq++;
                s_album_accent_valid = false;
                ESP_LOGI(TAG, "album art updated (%u bytes) hash=%08lx seq=%lu",
                         (unsigned)total, (unsigned long)h, (unsigned long)s_album_seq);
            } else {
                if (!was_ready) {
                    s_album_seq++;
                    s_album_accent_valid = false;
                    ESP_LOGI(TAG, "album art restored duplicate hash=%08lx seq=%lu",
                             (unsigned long)h, (unsigned long)s_album_seq);
                } else {
                    ESP_LOGI(TAG, "album art duplicate hash=%08lx", (unsigned long)h);
                }
            }
            s_album_w = BT_ALBUM_W;
            s_album_h = BT_ALBUM_H;
            s_album_ready = true;
            if (s_cover_refresh_pending) {
                char ack[32];
                snprintf(ack, sizeof ack, "#R,COVER,%d,1", s_cover_refresh_token);
                send_line(ack);
                s_cover_refresh_pending = false;
                ESP_LOGI(TAG, "cover refresh ack token=%d", s_cover_refresh_token);
            }
            /* Unsolicited display-side acknowledgement lets the phone run a
             * 5-second watchdog and resend a cover that was lost in transit. */
            send_line("#R,ART,OK");
        }
        reset_rx();
    }
}

static void pct_encode(const char *in, char *out, int cap) {
    static const char hex[] = "0123456789ABCDEF";
    int n = 0;
    if (cap <= 1) return;
    for (const unsigned char *p = (const unsigned char *)in; *p && n < cap - 1; p++) {
        unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out[n++] = (char)c;
        } else if (n + 3 <= cap - 1) {
            out[n++] = '%'; out[n++] = hex[c >> 4]; out[n++] = hex[c & 15];
        } else break;
    }
    out[n] = 0;
}

static int utf8_char_len(const char *p) {
    unsigned char c = (unsigned char)*p;
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

static void utf8_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t n = 0;
    while (src[n]) {
        int l = utf8_char_len(src + n);
        if (n + (size_t)l > cap - 1) break;
        n += (size_t)l;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int pct_decode(const char *in, char *out, int cap) {
    int n = 0;
    if (cap <= 0) return 0;
    while (*in && n < cap - 1) {
        if (in[0] == '%' && in[1] && in[2]) {
            int hi = in[1] >= 'A' ? (in[1] & 0xDF) - 'A' + 10 : in[1] - '0';
            int lo = in[2] >= 'A' ? (in[2] & 0xDF) - 'A' + 10 : in[2] - '0';
            if (hi >= 0 && hi < 16 && lo >= 0 && lo < 16) {
                out[n++] = (char)((hi << 4) | lo);
                in += 3;
                continue;
            }
        }
        out[n++] = *in++;
    }
    out[n] = 0;
    return n;
}

static void send_wifi_status(void) {
    char st[80], enc[240];
    netcfg_status(st, sizeof st);
    pct_encode(st, enc, sizeof enc);
    char line[300];
    snprintf(line, sizeof line, "#W,STATUS,%s", enc);
    send_line(line);
}

static void wifi_poll(void) {
    bool pending;
    char cmd[256];
    taskENTER_CRITICAL(&s_wifi_mux);
    pending = s_wifi_pending;
    if (pending) {
        memcpy(cmd, s_wifi_cmd, sizeof cmd);
        s_wifi_pending = false;
    }
    taskEXIT_CRITICAL(&s_wifi_mux);
    if (pending) {
        if (!strcmp(cmd, "#W,SCAN")) {
            send_line("#W,SCAN_START");
            int n = netcfg_wifi_scan();
            char line[200];
            snprintf(line, sizeof line, "#W,SCAN_BEGIN,%d", n);
            send_line(line);
            for (int i = 0; i < n; i++) {
                char ssid[33], enc[160];
                int rssi = 0, auth = 0;
                if (!netcfg_wifi_scan_get(i, ssid, sizeof ssid, &rssi, &auth)) continue;
                pct_encode(ssid, enc, sizeof enc);
                snprintf(line, sizeof line, "#W,AP,%d,%s,%d,%d", i, enc, rssi, auth);
                send_line(line);
            }
            snprintf(line, sizeof line, "#W,SCAN_END,%d", n);
            send_line(line);
            send_wifi_status();
        } else if (!strcmp(cmd, "#W,LIST")) {
            int n = netcfg_wifi_saved_count();
            char line[200];
            for (int i = 0; i < n; i++) {
                char ssid[33], enc[160];
                if (!netcfg_wifi_saved_get(i, ssid, sizeof ssid)) continue;
                pct_encode(ssid, enc, sizeof enc);
                snprintf(line, sizeof line, "#W,SAVED,%d,%s", i, enc);
                send_line(line);
            }
            snprintf(line, sizeof line, "#W,SAVED_END,%d", n);
            send_line(line);
        } else if (!strcmp(cmd, "#W,STATUS")) {
            send_wifi_status();
        } else if (strncmp(cmd, "#W,CONNECT,", 11) == 0) {
            char ssid[33], pass[65];
            const char *p = cmd + 11;
            const char *comma = strchr(p, ',');
            if (comma) {
                size_t sl = (size_t)(comma - p);
                if (sl >= sizeof ssid) sl = sizeof ssid - 1;
                memcpy(ssid, p, sl); ssid[sl] = 0;
                pct_decode(ssid, ssid, sizeof ssid);
                pct_decode(comma + 1, pass, sizeof pass);
                if (ssid[0]) {
                    netcfg_wifi_connect(ssid, pass);
                    send_wifi_status();
                }
            }
        } else if (strncmp(cmd, "#W,CONNECT_SAVED,", 17) == 0) {
            char ssid[33], enc[160];
            pct_decode(cmd + 17, ssid, sizeof ssid);
            if (ssid[0] && netcfg_wifi_connect_saved(ssid)) {
                send_wifi_status();
            } else {
                pct_encode(ssid, enc, sizeof enc);
                char line[200];
                snprintf(line, sizeof line, "#W,ERR,SAVED NOT FOUND,%s", enc);
                send_line(line);
            }
        } else if (strncmp(cmd, "#W,FORGET,", 10) == 0) {
            char ssid[33], enc[160];
            pct_decode(cmd + 10, ssid, sizeof ssid);
            if (ssid[0] && netcfg_wifi_forget(ssid)) {
                pct_encode(ssid, enc, sizeof enc);
                char line[200];
                snprintf(line, sizeof line, "#W,FORGOTTEN,%s", enc);
                send_line(line);
            } else {
                pct_encode(ssid, enc, sizeof enc);
                char line[200];
                snprintf(line, sizeof line, "#W,ERR,SAVED NOT FOUND,%s", enc);
                send_line(line);
            }
        }
    }
    int64_t now = esp_timer_get_time();
    if (s_subscribed && now - s_last_wifi_status_us > 1500000LL) {
        s_last_wifi_status_us = now;
        send_wifi_status();
    }
}

static int pct_decode(const char *in, char *out, int cap);

static void handle_write(const uint8_t *b, int len) {
    if (len <= 0) return;
    if (len >= 3 && b[0] == '#' && b[1] == 'W' && b[2] == ',') {
        int n = len < (int)sizeof(s_wifi_cmd) - 1 ? len : (int)sizeof(s_wifi_cmd) - 1;
        taskENTER_CRITICAL(&s_wifi_mux);
        memcpy(s_wifi_cmd, b, n);
        s_wifi_cmd[n] = 0;
        s_wifi_pending = true;
        taskEXIT_CRITICAL(&s_wifi_mux);
        return;
    }
    /* Bulk frames start with M followed by the numeric type. Text media lines
     * also start with M, but their second byte is ','. Check the type byte,
     * otherwise M,POS/M,VOL longer than 14 bytes was swallowed as bulk. */
    if (len >= 15 && b[0] == 'M' &&
        (b[1] == BT_TYPE_FRAME || b[1] == BT_TYPE_ALBUM)) {
        handle_bulk(b, len);
        return;
    }
    if (len >= 4 && memcmp(b, "#GB?", 4) == 0) s_ready_pending = true;
    else if (len >= 4 && memcmp(b, "#CR,", 4) == 0) {
        char t[16];
        int n = len < (int)sizeof t - 1 ? len : (int)sizeof t - 1;
        memcpy(t, b, n); t[n] = 0;
        int token = atoi(t + 4);
        if (token > 0) {
            s_cover_refresh_token = token;
            s_cover_refresh_pending = true;
            ESP_LOGI(TAG, "cover refresh request token=%d", token);
        }
    }
    else if (len >= 8 && memcmp(b, "M,TITLE,", 8) == 0) {
        char tmp[512], dec[512];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        pct_decode(tmp + 8, dec, sizeof dec);
        if (strcmp(s_media_title, dec) != 0) ESP_LOGI(TAG, "media title: %s", dec);
        utf8_copy(s_media_title, sizeof s_media_title, dec);
    }
    else if (len >= 9 && memcmp(b, "M,ARTIST,", 9) == 0) {
        char tmp[512], dec[512];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        pct_decode(tmp + 9, dec, sizeof dec);
        if (strcmp(s_media_artist, dec) != 0) ESP_LOGI(TAG, "media artist: %s", dec);
        utf8_copy(s_media_artist, sizeof s_media_artist, dec);
    }
    else if (len >= 8 && memcmp(b, "M,ALBUM,", 8) == 0) {
        char tmp[512], dec[512];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        pct_decode(tmp + 8, dec, sizeof dec);
        if (strcmp(s_media_album, dec) != 0) ESP_LOGI(TAG, "media album: %s", dec);
        utf8_copy(s_media_album, sizeof s_media_album, dec);
    }
    else if (len >= 9 && memcmp(b, "M,LYROFF,", 9) == 0) {
        char tmp[20];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        int ms = atoi(tmp + 9);
        btmap_set_media_lyric_offset(ms);
    }
    else if (len >= 10 && memcmp(b, "M,LYRMODE,", 10) == 0) {
        char tmp[20];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        int mode = atoi(tmp + 10);
        if (mode < 0) mode = 0;
        if (mode > 4) mode = 4;
        s_media_lyric_mode = mode;
    }
    else if (len >= 11 && memcmp(b, "M,LYRICSRC,", 11) == 0) {
        char tmp[24];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        snprintf(s_media_lyric_src, sizeof s_media_lyric_src, "%s", tmp + 11);
    }
    else if (len >= 7 && memcmp(b, "M,ART,", 6) == 0 && b[6] == '0') {
        if (s_album_ready) {
            s_album_ready = false;
            s_album_seq++;
            ESP_LOGI(TAG, "album art cleared by phone seq=%lu", (unsigned long)s_album_seq);
        }
    }
    else if (len >= 11 && memcmp(b, "M,LYRIC,CLR", 11) == 0) {
        memset(s_media_lyrics, 0, sizeof(s_media_lyrics));
        s_media_lyric_active = 0;
        s_media_lyrics_valid = false;
    }
    else if (len >= 8 && memcmp(b, "M,LYRIC,", 8) == 0) {
        char tmp[1024], dec[512];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        char *p = tmp + 8;
        int slot = 0;
        while (*p >= '0' && *p <= '9') { slot = slot * 10 + (*p - '0'); p++; }
        if (*p == ',') p++;
        if (slot >= 0 && slot < 5) {
            pct_decode(p, dec, sizeof dec);
            utf8_copy(s_media_lyrics[slot], sizeof s_media_lyrics[slot], dec);
            s_media_lyrics_valid = true;
        }
    }
    else if (len >= 11 && memcmp(b, "M,LYRICPOS,", 11) == 0) {
        /* b is a raw BLE write buffer, not NUL-terminated. atoi() here could
         * read into stale/adjacent bytes and turn "0" into 4, which made the
         * display start at the fifth lyric line. Parse only this packet. */
        char tmp[20];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        int slot = atoi(tmp + 11);
        if (slot < 0) slot = 0;
        if (slot > 4) slot = 4;
        s_media_lyric_active = slot;
        ESP_LOGI(TAG, "lyric active slot=%d", slot);
    }
    else if (len >= 9 && memcmp(b, "M,STATE,", 8) == 0) s_media_playing = (b[8] == '1');
    else if (len >= 6 && memcmp(b, "M,VOL,", 6) == 0) {
        char tmp[48];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n); tmp[n] = 0;
        int cur = -1, max = 0;
        if (sscanf(tmp + 6, "%d,%d", &cur, &max) == 2 && max > 0) {
            if (cur < 0) cur = 0;
            if (cur > max) cur = max;
            s_media_vol = cur;
            s_media_volmax = max;
        }
    }
    else if (len >= 6 && memcmp(b, "M,POS,", 6) == 0) {
        char tmp[64];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n);
        tmp[n] = 0;
        int pos = 0, dur = 0;
        if (sscanf(tmp + 6, "%d,%d", &pos, &dur) == 2 && dur > 0) {
            if (pos < 0) pos = 0;
            if (pos > dur) pos = dur;
            s_media_pos_ms = pos;
            s_media_dur_ms = dur;
        }
    }
    else if (len >= 4 && memcmp(b, "#P,", 3) == 0) {
        char tmp[64];
        int n = len < (int)sizeof tmp - 1 ? len : (int)sizeof tmp - 1;
        memcpy(tmp, b, n);
        tmp[n] = 0;
        int rem = -1, total = 0;
        if (sscanf(tmp + 3, "%d,%d", &rem, &total) == 2) {
            if (rem >= 0 && total > 0) {
                s_nav_remain = rem;
                s_nav_total = total;
            } else {
                s_nav_remain = -1;
                s_nav_total = 0;
            }
        }
    }
    /* #t/#m/#n and route/HUD text are ignored: the phone renders the whole frame. */
}

static int gatt_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)conn_handle; (void)attr_handle; (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len == 0) return 0;
        if (len > sizeof s_write_buf) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (os_mbuf_copydata(ctxt->om, 0, len, s_write_buf) != 0)
            return BLE_ATT_ERR_UNLIKELY;
        handle_write(s_write_buf, len);
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_chr_def s_chrs[] = {
    {
        .uuid = &s_rx_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
    },
    {
        .uuid = &s_tx_uuid.u,
        .access_cb = gatt_access,
        .flags = BLE_GATT_CHR_F_NOTIFY,
    },
    { 0 }
};

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = s_chrs,
    },
    { 0 }
};

static void find_tx(void) {
    uint16_t val = 0;
    if (ble_gatts_find_chr(&s_svc_uuid.u, &s_tx_uuid.u, NULL, &val) == 0)
        s_tx_handle = val;
    if (s_tx_handle) ESP_LOGI(TAG, "tx handle %u", s_tx_handle);
}

static int gap_event(struct ble_gap_event *event, void *arg) {
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_conn = event->connect.conn_handle;
            s_connected = true;
            s_subscribed = false;
            s_last_gps_us = 0;
            reset_rx();
            struct ble_gap_upd_params up = {
                .itvl_min = 6, .itvl_max = 12, .latency = 0,
                .supervision_timeout = 400, .min_ce_len = 0, .max_ce_len = 0,
            };
            ble_gap_update_params(s_conn, &up);
            ble_gap_set_prefered_le_phy(s_conn, BLE_GAP_LE_PHY_2M_MASK,
                                        BLE_GAP_LE_PHY_2M_MASK,
                                        BLE_GAP_LE_PHY_CODED_ANY);
            ESP_LOGI(TAG, "connected (handle %u)", s_conn);
        } else {
            s_connected = false;
            advertise();
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        s_connected = false;
        s_subscribed = false;
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_ready_pending = false;
        s_k_pending = false;
        s_cover_refresh_pending = false;
        s_nav_remain = -1;
        s_nav_total = 0;
        s_media_playing = false;
        s_media_pos_ms = 0;
        s_media_dur_ms = 0;
        s_media_vol = -1;
        s_media_volmax = 0;
        s_media_title[0] = 0;
        s_media_artist[0] = 0;
        s_media_album[0] = 0;
        snprintf(s_media_lyric_src, sizeof s_media_lyric_src, "NONE");
        s_media_lyric_mode = 0;
        memset(s_media_lyrics, 0, sizeof(s_media_lyrics));
        s_media_lyrics_valid = false;
        s_album_ready = false;
        reset_rx();
        ESP_LOGI(TAG, "disconnected (reason %d)", event->disconnect.reason);
        advertise();
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_tx_handle) {
            s_subscribed = event->subscribe.cur_notify;
            if (s_subscribed) {
                s_ready_pending = true;
                s_last_gps_us = 0;
                ESP_LOGI(TAG, "notifications on");
            }
        }
        return 0;
    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGI(TAG, "encryption change status=%d", event->enc_change.status);
        if (event->enc_change.status == 0 && s_subscribed) s_ready_pending = true;
        return 0;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "mtu %d", event->mtu.value);
        return 0;
    case BLE_GAP_EVENT_CONN_UPDATE: {
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0)
            ESP_LOGI(TAG, "conn itvl %.2f ms latency %u",
                     desc.conn_itvl * 1.25f, desc.conn_latency);
        return 0;
    }
    case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE:
        ESP_LOGI(TAG, "phy update status=%d tx=%d rx=%d", event->phy_updated.status,
                 event->phy_updated.tx_phy, event->phy_updated.rx_phy);
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
            ble_store_util_delete_peer(&desc.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    default:
        return 0;
    }
}

static void on_sync(void) {
    s_synced = true;
    ble_hs_util_ensure_addr(0);
    if (ble_hs_id_infer_auto(0, &s_own_addr_type) != 0) {
        ESP_LOGE(TAG, "no BLE address");
        return;
    }
    if (!s_tx_handle) find_tx();
    advertise();
}

static void on_reset(int reason) {
    s_synced = false;
    s_connected = false;
    s_subscribed = false;
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    ESP_LOGW(TAG, "host reset %d", reason);
}

static void host_task(void *param) {
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void btmap_start(void) {
    if (s_started) return;
    if (!s_enabled) return;

    s_front = heap_caps_malloc((size_t)BT_W * BT_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_back = heap_caps_malloc((size_t)BT_W * BT_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_wire = heap_caps_malloc(BT_FRAME_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_album_px = heap_caps_malloc((size_t)BT_ALBUM_W * BT_ALBUM_H * 2,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_album_spare = heap_caps_malloc((size_t)BT_ALBUM_W * BT_ALBUM_H * 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_album_third = heap_caps_malloc((size_t)BT_ALBUM_W * BT_ALBUM_H * 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_lock = xSemaphoreCreateMutex();
    if (!s_front || !s_back || !s_wire || !s_album_px || !s_album_spare ||
        !s_album_third || !s_lock) {
        ESP_LOGE(TAG, "alloc failed");
        return;
    }

    ESP_LOGI(TAG, "nimble init begin");
    int rc = nimble_port_init();
    ESP_LOGI(TAG, "nimble init end rc=%d", rc);
    if (rc != 0) {
        ESP_LOGE(TAG, "nimble init %d", rc);
        return;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(BT_DEVICE_NAME);

    rc = ble_gatts_count_cfg(s_svcs);
    if (rc == 0) rc = ble_gatts_add_svcs(s_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "gatt add %d", rc);
        return;
    }
    find_tx();
    ble_store_config_init();
    ble_att_set_preferred_mtu(517);
    ESP_LOGI(TAG, "nimble host start");
    nimble_port_freertos_init(host_task);
    s_started = true;
    ESP_LOGI(TAG, "BLE up, waiting for phone");
}

void btmap_set_enabled(bool on) {
    if (on == s_enabled) return;
    s_enabled = on;
    if (on) {
        if (!s_started) btmap_start();
        else advertise();
    } else {
        if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, 0x13);
        ble_gap_adv_stop();
        ESP_LOGI(TAG, "BLE disabled");
    }
}

bool btmap_enabled(void) { return s_enabled; }
bool btmap_connected(void) { return s_connected; }
bool btmap_subscribed(void) { return s_subscribed; }
int btmap_frames(void) { return s_frames; }
int btmap_last_bytes(void) { return s_last_bytes; }
bool btmap_has_frame(void) { return s_have; }
bool btmap_nav_active(void) { return s_nav_remain >= 0 && s_nav_total > 0; }
int btmap_nav_remain(void) { return s_nav_remain; }
int btmap_nav_total(void) { return s_nav_total; }

bool btmap_media_playing(void) { return s_media_playing; }
bool btmap_media_volume(int *cur, int *max) {
    if (s_media_vol < 0 || s_media_volmax <= 0) return false;
    if (cur) *cur = s_media_vol;
    if (max) *max = s_media_volmax;
    return true;
}
bool btmap_media_progress(int *pos_ms, int *dur_ms) {
    if (s_media_dur_ms <= 0) return false;
    if (pos_ms) *pos_ms = s_media_pos_ms;
    if (dur_ms) *dur_ms = s_media_dur_ms;
    return true;
}
const char *btmap_media_title(void) { return s_media_title; }
const char *btmap_media_artist(void) { return s_media_artist; }
const char *btmap_media_album(void) { return s_media_album; }
const char *btmap_media_lyric_src(void) { return s_media_lyric_src; }
int btmap_media_lyric_mode(void) { return s_media_lyric_mode; }
int btmap_media_lyric_offset(void) { return s_media_lyric_offset; }
void btmap_set_media_lyric_offset(int ms) {
    if (ms < -2000) ms = -2000;
    if (ms > 2000) ms = 2000;
    s_media_lyric_offset = ms;
}
const uint16_t *btmap_album_art(int *w, int *h) {
    if (!s_album_ready) return NULL;
    if (w) *w = s_album_w;
    if (h) *h = s_album_h;
    return (const uint16_t *)s_album_px;
}
uint32_t btmap_album_art_seq(void) { return s_album_seq; }

/* Quantise every non-black cover pixel into 16 fixed colour families. This
 * makes light green and dark green both count as "green" instead of producing
 * dozens of near-identical 4-bit RGB bins. */
enum {
    C_BLACK = 0, C_RED, C_ORANGE, C_BROWN, C_YELLOW, C_LIME, C_GREEN,
    C_TEAL, C_CYAN, C_AZURE, C_BLUE, C_VIOLET, C_MAGENTA, C_PINK,
    C_GRAY, C_WHITE, C_COUNT
};
static const uint8_t s_pal16[C_COUNT][3] = {
    {0, 0, 0}, {224, 48, 48}, {244, 132, 32}, {150, 92, 48},
    {240, 220, 40}, {150, 210, 50}, {44, 190, 88}, {20, 184, 144},
    {32, 204, 218}, {44, 152, 236}, {54, 84, 232}, {118, 64, 224},
    {210, 56, 210}, {238, 92, 152}, {132, 132, 132}, {240, 240, 240},
};

static int classify16(int r, int g, int b) {
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int d = mx - mn;
    if (mx < s_near_black) return C_BLACK;
    if (d < 26) return mx > 205 ? C_WHITE : C_GRAY;
    float h;
    if (mx == r) h = 60.0f * (g - b) / d;
    else if (mx == g) h = 120.0f + 60.0f * (b - r) / d;
    else h = 240.0f + 60.0f * (r - g) / d;
    if (h < 0) h += 360.0f;
    if (h < 15 || h >= 345) return C_RED;
    if (h < 45) return (mx < 140 && d < 120) ? C_BROWN : C_ORANGE;
    if (h < 70) return C_YELLOW;
    if (h < 100) return C_LIME;
    if (h < 165) return C_GREEN;
    if (h < 190) return C_TEAL;
    if (h < 205) return C_CYAN;
    if (h < 225) return C_AZURE;
    if (h < 260) return C_BLUE;
    if (h < 290) return C_VIOLET;
    if (h < 320) return C_MAGENTA;
    return C_PINK;
}

void btmap_set_color_tuning(int near_black, int black_pct) {
    if (near_black < 0) near_black = 0;
    if (near_black > 100) near_black = 100;
    if (black_pct < 0) black_pct = 0;
    if (black_pct > 100) black_pct = 100;
    s_near_black = near_black;
    s_black_majority = black_pct;
    s_album_accent_valid = false;
}

uint16_t btmap_album_accent565(void) {
    if (!s_album_ready || !s_album_px) return 0;
    if (s_album_accent_valid && s_album_accent_seq == s_album_seq) return s_album_accent;

    uint32_t cnt[C_COUNT] = {0};
    uint32_t total = (uint32_t)BT_ALBUM_W * BT_ALBUM_H;
    for (int y = 0; y < BT_ALBUM_H; y++) {
        for (int x = 0; x < BT_ALBUM_W; x++) {
            uint16_t c = s_album_px[y * BT_ALBUM_W + x];
            int r = ((c >> 11) & 31) * 255 / 31;
            int g = ((c >> 5) & 63) * 255 / 63;
            int b = (c & 31) * 255 / 31;
            cnt[classify16(r, g, b)]++;
        }
    }

    s_album_black_dominant =
        (cnt[C_BLACK] * 100u > total * (uint32_t)s_black_majority);
    if (s_album_black_dominant) {
        s_album_accent = 0;
    } else {
        int best = C_RED;
        for (int i = C_RED; i < C_COUNT; i++) {
            if (cnt[i] > cnt[best]) best = i;
        }
        const uint8_t *pc = s_pal16[best];
        s_album_accent = (uint16_t)(((pc[0] & 0xF8) << 8) |
                                    ((pc[1] & 0xFC) << 3) | (pc[2] >> 3));
    }
    s_album_accent_seq = s_album_seq;
    s_album_accent_valid = true;
    return s_album_accent;
}

bool btmap_album_black_dominant(void) {
    if (!s_album_ready || !s_album_accent_valid) return false;
    if (s_album_accent_seq != s_album_seq) return false;
    return s_album_black_dominant;
}
bool btmap_media_lyrics(int *active, char lines[5][192]) {
    if (!s_media_lyrics_valid) return false;
    if (active) *active = s_media_lyric_active;
    if (lines) memcpy(lines, s_media_lyrics, sizeof(s_media_lyrics));
    return true;
}

void btmap_media_cmd(const char *cmd) {
    char b[32];
    snprintf(b, sizeof b, "M,%s", cmd);
    send_line(b);
    ESP_LOGI(TAG, "media -> %s", cmd);
}
int btmap_age_ms(void) { return s_last_us ? (int)((esp_timer_get_time() - s_last_us) / 1000) : -1; }

const char *btmap_state(void) {
    if (!s_enabled) return "BT OFF";
    if (!s_started) return "BT START";
    if (!s_connected) return "ADVERTISING";
    if (!s_subscribed) return "CONNECTED";
    if (s_have) return "STREAMING";
    return "READY";
}

const uint16_t *btmap_frame_lock(int *w, int *h) {
    if (!s_lock) { if (w) *w = 0; if (h) *h = 0; return NULL; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (w) *w = s_w;
    if (h) *h = s_h;
    return s_have ? s_front : NULL;
}
void btmap_frame_unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }

void btmap_poll(void) {
    if (s_enabled) wifi_poll();
    if (!s_started || !s_enabled) return;
    if (s_ready_pending && s_subscribed) {
        s_ready_pending = false;
        send_line("U,1");
        ESP_LOGI(TAG, "phone verified");
    }
    if (s_k_pending && s_subscribed) {
        s_k_pending = false;
        char b[20];
        snprintf(b, sizeof b, "K,5,%d", s_k_id);
        send_line(b);
    }
    int64_t now = esp_timer_get_time();
    if (s_subscribed && now - s_last_gps_us >= 1000000) {
        s_last_gps_us = now;
        send_gps();
    }
}
