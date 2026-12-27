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
#define BT_ALBUM_MAX 192
#define BT_ALBUM_LEGACY 96
#define BT_ALBUM_PIXELS (BT_ALBUM_MAX * BT_ALBUM_MAX)
#define BT_ALBUM_BYTES (BT_ALBUM_PIXELS * 2)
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
static uint8_t *s_wire;          /* type-5 phone frame reassembly (PSRAM) */
static uint8_t *s_album_wire;    /* type-6 album cover reassembly (PSRAM, independent) */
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
/* Album bulk has its own strict sequential state; sharing it with phone
 * frames (or reusing seen bits for a new cover with the same id) mixed old
 * and new chunks into a half-updated cover. */
static bool s_alb_active;
static int s_alb_id = -1, s_alb_total, s_alb_parts, s_alb_expected, s_alb_chunk, s_alb_got;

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

/* Accept both the new 192x192 cover and the legacy 96x96 cover. */
static int album_dim_for_total(uint32_t total) {
    if (total == (uint32_t)(BT_ALBUM_MAX * BT_ALBUM_MAX * 2)) return BT_ALBUM_MAX;
    if (total == (uint32_t)(BT_ALBUM_LEGACY * BT_ALBUM_LEGACY * 2)) return BT_ALBUM_LEGACY;
    return 0;
}

static uint32_t art_hash(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void reset_frame_rx(void) {
    s_rx_id = -1;
    s_rx_type = -1;
    s_rx_total = s_rx_parts = s_rx_got = 0;
}

static void reset_album_rx(void) {
    s_alb_active = false;
    s_alb_id = -1;
    s_alb_total = s_alb_parts = s_alb_expected = s_alb_chunk = s_alb_got = 0;
}

static void reset_rx(void) {
    reset_frame_rx();
    reset_album_rx();
}

/* Atomically publish a fully reassembled album wire image into the spare/third
 * buffer ring; the renderer only ever sees a complete previous/current image. */
static void finalize_album(const uint8_t *wire, uint32_t total) {
    if (!(s_album_px && s_album_spare && s_album_third)) return;
    /* The phone can resend the same cover; ignore duplicates. For a new cover,
     * copy into the spare buffer and swap pointers so the renderer never sees
     * a half-written image. */
    uint32_t h = art_hash(wire, (size_t)total);
    bool was_ready = s_album_ready;
    if (h != s_album_hash) {
        memcpy(s_album_spare, wire, (size_t)total);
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
    int dim = album_dim_for_total(total);
    s_album_w = dim;
    s_album_h = dim;
    s_album_ready = true;
    if (s_cover_refresh_pending) {
        char ack[32];
        snprintf(ack, sizeof ack, "#R,COVER,%d,1", s_cover_refresh_token);
        send_line(ack);
        s_cover_refresh_pending = false;
        ESP_LOGI(TAG, "cover refresh ack token=%d", s_cover_refresh_token);
    }
    send_line("#R,ART,OK");
}

/* Album bulk (type 6):
 *  - dedicated buffer/state, so phone map frames (type 5) never reset it;
 *  - starts only at seq=0/off=0;
 *  - seq must advance strictly 0,1,2..; gaps/duplicates/out-of-order are
 *    ignored without copying into the buffer;
 *  - the first chunk defines the payload cap and every chunk must have
 *    off == seq*cap and the expected plen (cap for all but the last);
 *  - a seq=0 packet while a partial transfer is active restarts cleanly
 *    (new cover with same id or full retry), clearing old chunks;
 *  - only a complete validated image is atomically swapped into display. */
static void handle_album_bulk(const uint8_t *b, int id, int parts, int seq,
                              uint32_t total, uint32_t off, int plen) {
    if (!s_album_wire) return;
    if (!album_dim_for_total(total)) {
        reset_album_rx();
        return;
    }
    bool start = false;
    if (!s_alb_active) {
        if (seq != 0 || off != 0) {
            ESP_LOGW(TAG, "album rx stray chunk seq=%d off=%lu (not active)",
                     seq, (unsigned long)off);
            return;
        }
        start = true;
    } else if (id != s_alb_id || (int)total != s_alb_total || parts != s_alb_parts) {
        if (seq != 0 || off != 0) {
            ESP_LOGW(TAG, "album rx reset for new transfer id=%d seq=%d", id, seq);
            reset_album_rx();
            return;
        }
        start = true;
    } else if (seq == 0) {
        /* Same id/header but restarting from chunk 0: either a clean retry or
         * a new cover (legacy fixed id). Drop the old partial state. */
        start = true;
    }
    if (start) {
        reset_album_rx();
        s_alb_active = true;
        s_alb_id = id;
        s_alb_total = (int)total;
        s_alb_parts = parts;
        s_alb_chunk = plen;
        s_alb_expected = 0;
        s_alb_got = 0;
        ESP_LOGI(TAG, "album rx start id=%d parts=%d total=%u chunk=%d",
                 id, parts, (unsigned)total, plen);
    }
    uint32_t cap = (uint32_t)s_alb_chunk;
    if (cap == 0 || s_alb_expected >= s_alb_parts) {
        reset_album_rx();
        return;
    }
    if (off != (uint32_t)seq * cap) {
        ESP_LOGW(TAG, "album rx bad offset seq=%d off=%lu exp=%lu",
                 seq, (unsigned long)off, (unsigned long)((uint32_t)seq * cap));
        reset_album_rx();
        return;
    }
    uint32_t expect_plen = (seq == s_alb_parts - 1) ? (total - off) : cap;
    if ((uint32_t)plen != expect_plen || off + (uint32_t)plen > total) {
        ESP_LOGW(TAG, "album rx bad plen seq=%d plen=%d exp=%lu",
                 seq, plen, (unsigned long)expect_plen);
        reset_album_rx();
        return;
    }
    if (seq != s_alb_expected) {
        if (seq < s_alb_expected) {
            ESP_LOGI(TAG, "album rx duplicate seq=%d (expect %d) ignored",
                     seq, s_alb_expected);
        } else {
            ESP_LOGW(TAG, "album rx gap seq=%d (expect %d) ignored",
                     seq, s_alb_expected);
        }
        return;   /* never copy out-of-order/duplicate chunks */
    }
    memcpy(s_album_wire + off, b + 15, (size_t)plen);
    s_alb_got++;
    s_alb_expected++;
    if (s_alb_expected == s_alb_parts) {
        if (s_alb_got == s_alb_parts && off + (uint32_t)plen == total) {
            finalize_album(s_album_wire, total);
        } else {
            ESP_LOGW(TAG, "album rx incomplete got=%d/%d end=%lu/%lu",
                     s_alb_got, s_alb_parts, (unsigned long)(off + (uint32_t)plen),
                     (unsigned long)total);
        }
        reset_album_rx();
    }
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
        if (type == BT_TYPE_ALBUM) reset_album_rx();
        else reset_frame_rx();
        return;
    }
    if (type == BT_TYPE_ALBUM) {
        handle_album_bulk(b, id, parts, seq, total, off, plen);
        return;
    }
    if (id != s_rx_id || type != s_rx_type || total != s_rx_total || parts != s_rx_parts) {
        reset_frame_rx();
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
        decode_frame(s_wire, (int)total);
        reset_frame_rx();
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
        bool had_rx = s_alb_active;
        reset_album_rx();   /* discard unfinished old cover, keep frame RX intact */
        if (s_album_ready) {
            s_album_ready = false;
            s_album_seq++;
            ESP_LOGI(TAG, "album art cleared by phone seq=%lu rx_reset=%d",
                     (unsigned long)s_album_seq, had_rx ? 1 : 0);
        } else if (had_rx) {
            ESP_LOGI(TAG, "album rx cleared by phone (not ready)");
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
    s_album_wire = heap_caps_malloc(BT_ALBUM_BYTES,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_album_px = heap_caps_malloc(BT_ALBUM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_album_spare = heap_caps_malloc(BT_ALBUM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_album_third = heap_caps_malloc(BT_ALBUM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_lock = xSemaphoreCreateMutex();
    if (!s_front || !s_back || !s_wire || !s_album_wire || !s_album_px ||
        !s_album_spare || !s_album_third || !s_lock) {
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
    int aw = s_album_w, ah = s_album_h;
    if (aw <= 0 || ah <= 0) return 0;
    uint32_t total = (uint32_t)aw * (uint32_t)ah;
    for (int y = 0; y < ah; y++) {
        for (int x = 0; x < aw; x++) {
            uint16_t c = s_album_px[y * aw + x];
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

#ifdef ROW_DEBUG
/* Bench-only synthetic album transfer test (dbgcon `arttest`): exercises
 * partial+ART0, same-id restart, gaps/duplicates, frame interleave, stale
 * duplicate chunks and both 192x192 (new) / 96x96 (legacy) covers. */
static void dbg_album_img(uint8_t *img, uint32_t total, uint8_t seed) {
    for (uint32_t i = 0; i < total; i++)
        img[i] = (uint8_t)(seed + i * 17u + (i >> 7) * 5u);
}
static int dbg_album_chunk(const uint8_t *img, uint32_t total, int id, int capb,
                           int seq, int parts, uint8_t *pkt) {
    uint32_t off = (uint32_t)seq * (uint32_t)capb;
    int plen = (int)((total - off) < (uint32_t)capb ? (total - off) : (uint32_t)capb);
    pkt[0] = 'M';
    pkt[1] = BT_TYPE_ALBUM;
    pkt[2] = (uint8_t)id;
    pkt[3] = (uint8_t)(parts & 0xFF);
    pkt[4] = (uint8_t)((parts >> 8) & 0xFF);
    pkt[5] = (uint8_t)(seq & 0xFF);
    pkt[6] = (uint8_t)((seq >> 8) & 0xFF);
    pkt[7] = (uint8_t)(total & 0xFF);
    pkt[8] = (uint8_t)((total >> 8) & 0xFF);
    pkt[9] = (uint8_t)((total >> 16) & 0xFF);
    pkt[10] = (uint8_t)((total >> 24) & 0xFF);
    pkt[11] = (uint8_t)(off & 0xFF);
    pkt[12] = (uint8_t)((off >> 8) & 0xFF);
    pkt[13] = (uint8_t)((off >> 16) & 0xFF);
    pkt[14] = (uint8_t)((off >> 24) & 0xFF);
    memcpy(pkt + 15, img + off, (size_t)plen);
    return plen;
}
static void dbg_write_line(const char *s) {
    handle_write((const uint8_t *)s, (int)strlen(s));
}
static void dbg_album_send(const uint8_t *img, uint32_t total, int id, int capb,
                           int parts, uint8_t *pkt) {
    for (int sq = 0; sq < parts; sq++) {
        int cn = dbg_album_chunk(img, total, id, capb, sq, parts, pkt);
        handle_bulk(pkt, 15 + cn);
    }
}
bool btmap_dbg_album_rx_test(char *out, int cap) {
    if (!s_album_wire || !s_album_px || !s_album_spare || !s_album_third) {
        if (out && cap > 0) snprintf(out, (size_t)cap, "no buffers");
        return false;
    }
    const uint32_t total = (uint32_t)BT_ALBUM_MAX * BT_ALBUM_MAX * 2;
    const uint32_t total96 = (uint32_t)BT_ALBUM_LEGACY * BT_ALBUM_LEGACY * 2;
    const int capb = 200;
    const int parts = (int)((total + capb - 1) / capb);
    const int parts96 = (int)((total96 + capb - 1) / capb);
    uint8_t *A = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *B = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *C = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *pkt = heap_caps_malloc(15 + capb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!A || !B || !C || !pkt) {
        if (A) free(A); if (B) free(B); if (C) free(C); if (pkt) free(pkt);
        if (out && cap > 0) snprintf(out, (size_t)cap, "oom");
        return false;
    }
    dbg_album_img(A, total, 0x11);
    dbg_album_img(B, total, 0x53);
    dbg_album_img(C, total, 0xA6);
    uint32_t hA = art_hash(A, total), hB = art_hash(B, total), hC = art_hash(C, total);
    uint32_t hD96 = art_hash(A, total96);
    bool ok = true;
    char fail[64] = "";
    const uint8_t clr[7] = {'M', ',', 'A', 'R', 'T', ',', '0'};

    /* 1) old partial id=1 -> M,ART,0 -> new full 192 cover B same id. */
    handle_write(clr, 7);
    for (int sq = 0; sq < parts / 2; sq++) {
        int cn = dbg_album_chunk(A, total, 1, capb, sq, parts, pkt);
        handle_bulk(pkt, 15 + cn);
    }
    if (s_album_ready) { ok = false; snprintf(fail, sizeof fail, "partial displayed"); }
    handle_write(clr, 7);
    dbg_album_send(B, total, 1, capb, parts, pkt);
    if (ok && (!s_album_ready || s_album_w != BT_ALBUM_MAX ||
               art_hash((const uint8_t *)s_album_px, total) != hB)) {
        ok = false; snprintf(fail, sizeof fail, "ART0 same-id mixed");
    }

    /* 2) same id partial old A then restart C from seq0 (no ART0). */
    if (ok) {
        for (int sq = 0; sq < parts / 2; sq++) {
            int cn = dbg_album_chunk(A, total, 1, capb, sq, parts, pkt);
            handle_bulk(pkt, 15 + cn);
        }
        dbg_album_send(C, total, 1, capb, parts, pkt);
        if (!s_album_ready || s_album_w != BT_ALBUM_MAX ||
            art_hash((const uint8_t *)s_album_px, total) != hC) {
            ok = false; snprintf(fail, sizeof fail, "same-id restart mixed");
        }
    }

    /* 3) gap/out-of-order/duplicate must never swap or mix; retry full works. */
    if (ok) {
        handle_write(clr, 7);
        int cn = dbg_album_chunk(A, total, 2, capb, 0, parts, pkt);
        handle_bulk(pkt, 15 + cn);
        for (int sq = 2; sq < parts; sq++) {
            cn = dbg_album_chunk(A, total, 2, capb, sq, parts, pkt);
            handle_bulk(pkt, 15 + cn);
        }
        cn = dbg_album_chunk(A, total, 2, capb, 0, parts, pkt);
        handle_bulk(pkt, 15 + cn);   /* duplicate seq0: restart, still incomplete */
        if (s_album_ready) { ok = false; snprintf(fail, sizeof fail, "gap displayed"); }
    }
    if (ok) {
        dbg_album_send(A, total, 2, capb, parts, pkt);
        if (!s_album_ready || s_album_w != BT_ALBUM_MAX ||
            art_hash((const uint8_t *)s_album_px, total) != hA) {
            ok = false; snprintf(fail, sizeof fail, "gap retry mixed");
        }
    }

    /* 4) interleaved phone frame partial must not reset album. */
    if (ok) {
        uint8_t fpkt[15 + 16];
        memset(fpkt, 0, sizeof fpkt);
        fpkt[0] = 'M'; fpkt[1] = BT_TYPE_FRAME; fpkt[2] = 7;
        fpkt[3] = 2; fpkt[4] = 0; fpkt[5] = 0; fpkt[6] = 0;
        fpkt[7] = 64; /* total */
        fpkt[11] = 0;
        int cn = dbg_album_chunk(B, total, 3, capb, 0, parts, pkt);
        handle_bulk(pkt, 15 + cn);
        handle_bulk(fpkt, 15 + 16);   /* frame partial seq0 of 2 */
        for (int sq = 1; sq < parts; sq++) {
            cn = dbg_album_chunk(B, total, 3, capb, sq, parts, pkt);
            handle_bulk(pkt, 15 + cn);
        }
        if (!s_album_ready || s_album_w != BT_ALBUM_MAX ||
            art_hash((const uint8_t *)s_album_px, total) != hB) {
            ok = false; snprintf(fail, sizeof fail, "frame interleave broke album");
        }
    }

    /* 5) stale duplicate chunk after completed cover must not alter display. */
    if (ok) {
        int cn = dbg_album_chunk(A, total, 3, capb, 0, parts, pkt);
        handle_bulk(pkt, 15 + cn);
        if (!s_album_ready || s_album_w != BT_ALBUM_MAX ||
            art_hash((const uint8_t *)s_album_px, total) != hB) {
            ok = false; snprintf(fail, sizeof fail, "duplicate polluted");
        }
    }

    /* 6) legacy 96x96 cover still accepted and displayed at 96x96. */
    if (ok) {
        handle_write(clr, 7);
        dbg_album_send(A, total96, 4, capb, parts96, pkt);
        if (!s_album_ready || s_album_w != BT_ALBUM_LEGACY || s_album_h != BT_ALBUM_LEGACY ||
            art_hash((const uint8_t *)s_album_px, total96) != hD96) {
            ok = false; snprintf(fail, sizeof fail, "legacy 96 failed");
        }
    }

    /* 7) partial 192 then new 96 cover from seq0 (new total) replaces it. */
    if (ok) {
        for (int sq = 0; sq < parts / 2; sq++) {
            int cn = dbg_album_chunk(C, total, 5, capb, sq, parts, pkt);
            handle_bulk(pkt, 15 + cn);   /* partial 192 */
        }
        dbg_album_send(B, total96, 5, capb, parts96, pkt);
        if (!s_album_ready || s_album_w != BT_ALBUM_LEGACY ||
            art_hash((const uint8_t *)s_album_px, total96) != art_hash(B, total96)) {
            ok = false; snprintf(fail, sizeof fail, "192 offset 96 mixed");
        }
    }

    handle_write(clr, 7);
    reset_rx();
    free(A); free(B); free(C); free(pkt);
    if (out && cap > 0) {
        snprintf(out, (size_t)cap,
                 "album_rx_test ok=%d %s 192[A=%08lx B=%08lx C=%08lx] 96[D=%08lx]",
                 ok ? 1 : 0, ok ? "-" : fail,
                 (unsigned long)hA, (unsigned long)hB, (unsigned long)hC,
                 (unsigned long)hD96);
    }
    return ok;
}

/* Bench-only visual demo for MEDIA screenshots: `artdemo 192|96` injects a
 * synthetic cover + metadata/lyrics/progress through the normal handlers
 * (never persisted); `artdemo off` clears them again. */
static void dbg_demo_img(uint8_t *img, int dim) {
    for (int y = 0; y < dim; y++) {
        for (int x = 0; x < dim; x++) {
            int r = x * 255 / (dim - 1);
            int g = y * 255 / (dim - 1);
            int b = ((x * 2 / dim) ^ (y * 2 / dim)) ? 230 : 50;
            int dx = x - dim / 2, dy = y - dim / 2;
            if (dx * dx + dy * dy < (dim / 4) * (dim / 4)) { r = 240; g = 220; b = 40; }
            if ((x % 16 == 0) || (y % 16 == 0)) { r /= 2; g /= 2; b /= 2; }
            uint16_t c = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            img[(y * dim + x) * 2] = (uint8_t)(c & 0xFF);
            img[(y * dim + x) * 2 + 1] = (uint8_t)(c >> 8);
        }
    }
}
bool btmap_dbg_media_demo(int dim) {
    const uint8_t clr[7] = {'M', ',', 'A', 'R', 'T', ',', '0'};
    if (dim != BT_ALBUM_MAX && dim != BT_ALBUM_LEGACY) {
        handle_write(clr, 7);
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
        s_media_lyric_active = 0;
        s_media_lyrics_valid = false;
        s_album_w = s_album_h = 0;
        s_album_accent_valid = false;
        reset_rx();
        return true;
    }
    if (!s_album_wire || !s_album_px) return false;
    const uint32_t total = (uint32_t)dim * dim * 2;
    const int capb = 240;
    const int parts = (int)((total + capb - 1) / capb);
    uint8_t *img = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *pkt = heap_caps_malloc(15 + capb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!img || !pkt) {
        if (img) free(img);
        if (pkt) free(pkt);
        return false;
    }
    dbg_demo_img(img, dim);
    handle_write(clr, 7);
    dbg_album_send(img, total, 77, capb, parts, pkt);
    free(img);
    free(pkt);
    dbg_write_line("M,TITLE,Midnight City");
    dbg_write_line("M,ARTIST,M83");
    dbg_write_line("M,ALBUM,Hurry Up We're Dreaming");
    dbg_write_line("M,LYRICSRC,NETEASE");
    dbg_write_line("M,LYRIC,0,We're driving through the night");
    dbg_write_line("M,LYRIC,1,穿过霓虹与海风 until the morning light");
    dbg_write_line("M,LYRICPOS,0");
    dbg_write_line("M,VOL,18,30");
    dbg_write_line("M,POS,96000,215000");
    dbg_write_line("M,STATE,1");
    return s_album_ready && s_album_w == dim && s_album_h == dim;
}
#endif
