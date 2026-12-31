/* ML307C (4G Cat.1) driver: UART0 AT/DTU + mbedtls TLS over the DTU pipe.
 *
 * UART0 (ESP TX=IO43, RX=IO44) is owned exclusively by this file. One worker
 * task owns every UART access and the single TLS session; callers queue HTTP
 * or raw-AT jobs and wait for completion, so the UI/main loop never blocks on
 * AT/TLS. The worker stack lives in PSRAM (TLS ECDSA needs >8 KiB) to keep
 * internal RAM free for WiFi/BLE.
 */
#include "ml307c.h"
#include "config.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver/uart.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/error.h"
#include "mbedtls/ssl.h"

static const char *TAG = "ml307c";

#define UART_4G        UART_NUM_0
#define UART_RX_BUF    16384
#define UART_TX_BUF    4096
#define ML307_HOST     "racebrick.tfworks.cn"
#define ML307_TASK_STACK 16384
#define ML307_BAUD_TARGET 921600
#define EC801_BAUD_TARGET 460800   /* EC801E has no 921600 (AT+IPR=? marks it '*') */
#define SPEED_BODY_CAP (128 * 1024)

static const int PROBE_BAUDS[] = {
    115200, 921600, 230400, 460800, 57600, 38400, 9600,
};
#define PROBE_N ((int)(sizeof(PROBE_BAUDS) / sizeof(PROBE_BAUDS[0])))

enum { JOB_HTTP = 1, JOB_AT = 2 };

typedef struct {
    int type;
    const char *method;
    const char *path;
    const char *extra_headers;
    const char *body;
    int body_len;
    char *out;
    int out_cap;
    int *status_code;
    int *out_total;
    int64_t *date_epoch;   /* optional HTTP Date out (UTC epoch) */
    int timeout_ms;
    char at_cmd[96];
    char *at_out;
    int at_cap;
    char *err;
    int err_cap;
    TaskHandle_t waiter;
    volatile bool cancel;
    volatile bool done;
    int result;
    int status;
    int total;
} job_t;

static TaskHandle_t s_task;
static QueueHandle_t s_job_q;
static SemaphoreHandle_t s_info_mtx;
static SemaphoreHandle_t s_res_mtx;
static SemaphoreHandle_t s_life_mtx;
static volatile bool s_started;
static volatile bool s_uart_ready;
static volatile bool s_suspending;
static volatile bool s_stop_req;
static volatile bool s_task_exit;
static bool s_task_psram;

static volatile int s_state = ML307C_OFF;   /* ml307c_state_t */
static volatile bool s_online;
static volatile bool s_at_ok;
static volatile int s_csq = -1;
static volatile int s_baud = PIN_ML307_BAUD;
static volatile bool s_reconnect_req;
static volatile bool s_speedtest_running;
static volatile bool s_speedtest_pending;
static volatile int s_module = ML307C_MOD_UNKNOWN;   /* ml307c_module_t */
static char s_model[24] = "-";
static char s_dtu[24] = "-";
static char s_link[32] = "-";
static char s_ip[40] = "-";
static char s_err[48] = "";
/* EC801E: UART currently carries raw TCP bytes (AT+QIOPEN access_mode=2). */
static volatile bool s_ec_data_mode;
static int s_retry;
static int64_t s_next_retry_us;
static int64_t s_last_http_us;
static int64_t s_last_idle_poll_us;

static ml307c_speedtest_t s_res;
static uint32_t s_speed_seq;
static uint8_t *s_speed_body;

/* mbedtls context is only touched by the worker task. */
static mbedtls_ssl_context s_ssl;
static mbedtls_ssl_config s_conf;
static bool s_ssl_ready;
static bool s_ssl_up;

static inline int64_t now_us(void) { return esp_timer_get_time(); }

static void set_err(const char *msg) {
    if (xSemaphoreTake(s_info_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        snprintf(s_err, sizeof s_err, "%s", msg ? msg : "");
        xSemaphoreGive(s_info_mtx);
    }
}

static void set_info_str(char *dst, size_t cap, const char *src) {
    if (xSemaphoreTake(s_info_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        snprintf(dst, cap, "%s", src ? src : "");
        xSemaphoreGive(s_info_mtx);
    }
}

static void set_state(ml307c_state_t st) {
    s_state = (int)st;
    s_online = (st == ML307C_ONLINE);
}

/* ---------------- sanitised AT helpers ---------------- */

static void sanitize_line(const char *src, char *dst, int cap) {
    int k = 0;
    if (!dst || cap <= 0) return;
    for (const char *p = src ? src : ""; *p && k < cap - 1; p++) {
        unsigned char c = (unsigned char)*p;
        dst[k++] = (c == '\r' || c == '\n' || c == '\t') ? ' '
                 : (c >= 0x20 && c < 0x7f ? (char)c : '.');
    }
    dst[k] = 0;
    while (k > 0 && dst[k - 1] == ' ') dst[--k] = 0;
}

static void at_summary(const char *reply, char *dst, int cap) {
    if (!dst || cap <= 0) return;
    dst[0] = 0;
    const char *p = reply ? reply : "";
    while (*p) {
        while (*p == '\r' || *p == '\n') p++;
        if (!*p) break;
        char line[128];
        int i = 0;
        while (i < (int)sizeof(line) - 1 && p[i] && p[i] != '\r' && p[i] != '\n') {
            line[i] = p[i];
            i++;
        }
        line[i] = 0;
        if (line[0] && strncmp(line, "AT", 2) != 0) {
            sanitize_line(line, dst, cap);
            return;
        }
        while (*p && *p != '\n') p++;
    }
}

static bool at_reply_complete(const char *s) {
    size_t n = strlen(s);
    if (n < 2 || s[n - 1] != '\n') return false;
    size_t end = n;
    while (end > 0 && (s[end - 1] == '\r' || s[end - 1] == '\n')) end--;
    if (end == 0) return false;
    size_t st = end;
    while (st > 0 && s[st - 1] != '\n') st--;
    size_t len = end - st;
    while (len > 0 && s[st + len - 1] == '\r') len--;
    if (len == 2 && !strncmp(s + st, "OK", 2)) return true;
    if (len >= 5 && !strncmp(s + st, "ERROR", 5)) return true;
    if (len >= 10 && strstr(s + st, "ERROR")) return true;
    if (len >= 3 && !strncmp(s + st, "SEND OK", 7)) return true;
    return false;
}

static void at_flush_input(void) {
    if (s_uart_ready) uart_flush_input(UART_4G);
}

static void at_delay(int ms) {
    while (ms > 0 && !s_stop_req) {
        int chunk = ms > 20 ? 20 : ms;
        vTaskDelay(pdMS_TO_TICKS(chunk));
        ms -= chunk;
    }
}

static int at_cmd_raw(const char *cmd, char *out, int outsz, int wait_ms) {
    if (!s_uart_ready || !out || outsz <= 1 || s_stop_req) return 0;
    out[0] = 0;
    if (cmd && *cmd) {
        uart_write_bytes(UART_4G, cmd, strlen(cmd));
        uart_write_bytes(UART_4G, "\r\n", 2);
    }
    int got = 0;
    int64_t t0 = now_us();
    while (!s_stop_req && now_us() - t0 < (int64_t)wait_ms * 1000) {
        if (got >= outsz - 1) break;
        int n = uart_read_bytes(UART_4G, (uint8_t *)(out + got),
                                (size_t)(outsz - 1 - got), pdMS_TO_TICKS(50));
        if (n > 0) {
            got += n;
            out[got] = 0;
            if (at_reply_complete(out)) break;
        }
    }
    out[got] = 0;
    return got;
}

static int at_cmd(const char *cmd, char *out, int outsz, int wait_ms) {
    at_flush_input();
    return at_cmd_raw(cmd, out, outsz, wait_ms);
}

static bool at_has_ok(const char *s) {
    return s && strstr(s, "OK") != NULL;
}

static int at_parse_csq(const char *reply) {
    if (!reply) return -1;
    const char *p = strstr(reply, "+CSQ:");
    if (!p) return -1;
    p += 5;
    while (*p == ' ' || *p == '\t') p++;
    if (!isdigit((unsigned char)*p)) return -1;
    int v = atoi(p);
    if (v == 99) return -1;
    if (v < 0 || v > 31) return -1;
    return v;
}

static void parse_ipv4(const char *s, char *out, int cap) {
    if (!s || !out || cap < 8) return;
    const char *p = s;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            const char *q = p;
            int dots = 0, digits = 0, len = 0;
            while (*q && (isdigit((unsigned char)*q) || *q == '.')) {
                if (*q == '.') dots++;
                else digits++;
                len++;
                if (len > 15) break;
                q++;
            }
            if (dots == 3 && digits >= 4 && digits <= 12 && (q == p + len)) {
                int n = len < cap - 1 ? len : cap - 1;
                memcpy(out, p, (size_t)n);
                out[n] = 0;
                return;
            }
        }
        p++;
    }
}

/* ---------------- UART setup ---------------- */

bool ml307c_uart_ready(void) { return s_uart_ready; }

static bool uart_setup_once(void) {
    if (s_uart_ready) return true;
    uart_config_t cfg = {
        .baud_rate = s_baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_param_config(UART_4G, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart param failed: %s", esp_err_to_name(err));
        return false;
    }
    err = uart_set_pin(UART_4G, PIN_ML307_TX, PIN_ML307_RX,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart pins failed: %s", esp_err_to_name(err));
        return false;
    }
    if (!uart_is_driver_installed(UART_4G)) {
        err = uart_driver_install(UART_4G, UART_RX_BUF, UART_TX_BUF, 0, NULL, 0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "uart driver install failed: %s", esp_err_to_name(err));
            return false;
        }
    } else {
        /* Single-owner invariant: this should never happen. */
        ESP_LOGW(TAG, "UART%d driver already installed; reusing", (int)UART_4G);
    }
    s_uart_ready = true;
    ESP_LOGI(TAG, "UART%d TX=IO%d RX=IO%d rxbuf=%d txbuf=%d @ %d",
             (int)UART_4G, PIN_ML307_TX, PIN_ML307_RX,
             UART_RX_BUF, UART_TX_BUF, s_baud);
    return true;
}

static bool set_baud(int baud) {
    if (baud <= 0) return false;
    if (uart_set_baudrate(UART_4G, (uint32_t)baud) != ESP_OK) return false;
    s_baud = baud;
    at_delay(30);
    at_flush_input();
    return true;
}

static bool probe_baud(int baud) {
    if (!set_baud(baud)) return false;
    char buf[256];
    for (int attempt = 0; attempt < 3 && !s_stop_req; attempt++) {
        int n = at_cmd("AT", buf, sizeof buf, 550);
        if (n > 0 && at_has_ok(buf)) return true;
        at_delay(60);
    }
    return false;
}

static bool probe_any_baud(int *found) {
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < PROBE_N; i++) {
            if (s_stop_req) return false;
            if (probe_baud(PROBE_BAUDS[i])) {
                *found = PROBE_BAUDS[i];
                return true;
            }
        }
        at_delay(150);
    }
    return false;
}

/* ---------------- DTU/TLS BIO ---------------- */

static int dtubio_send(void *ctx, const unsigned char *buf, size_t len) {
    (void)ctx;
    if (!s_uart_ready) return MBEDTLS_ERR_SSL_WANT_WRITE;
    int w = uart_write_bytes(UART_4G, (const char *)buf, len);
    if (w < 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return w;
}

static int dtubio_recv_to(void *ctx, unsigned char *buf, size_t len, uint32_t timeout_ms) {
    (void)ctx;
    if (!s_uart_ready) return MBEDTLS_ERR_SSL_WANT_READ;
    if (timeout_ms == 0 || timeout_ms > 1000) timeout_ms = 1000;
    int64_t deadline = now_us() + (int64_t)timeout_ms * 1000;
    while (!s_stop_req) {
        int n = uart_read_bytes(UART_4G, buf, len, pdMS_TO_TICKS(50));
        if (n > 0) return n;
        if (now_us() >= deadline) break;
    }
    return MBEDTLS_ERR_SSL_WANT_READ;
}

static int dtubio_recv(void *ctx, unsigned char *buf, size_t len) {
    return dtubio_recv_to(ctx, buf, len, 500);
}

static void tls_close(void) {
    if (s_ssl_ready) {
        mbedtls_ssl_free(&s_ssl);
        mbedtls_ssl_config_free(&s_conf);
        s_ssl_ready = false;
    }
    s_ssl_up = false;
}

static void mark_tls_failure(const char *why, int ret) {
    char eb[64] = "";
    if (ret) mbedtls_strerror(ret, eb, sizeof eb);
    char msg[64];
    sanitize_line(why, msg, sizeof msg);
    char full[120];
    snprintf(full, sizeof full, "%s%s%s", msg, eb[0] ? ": " : "", eb);
    char err[48];
    sanitize_line(full, err, sizeof err);
    set_err(err);
    ESP_LOGW(TAG, "TLS failure: %s (ret=-0x%04X %s)", why, (unsigned)(-ret), eb);
    tls_close();
    s_reconnect_req = true;
    set_state(ML307C_CONNECTING);
    s_at_ok = false;
}

static void tls_flush_twice(void) {
    at_flush_input();
    at_delay(250);
    at_flush_input();
    at_delay(150);
}

static bool tls_ensure(int64_t deadline_us) {
    if (s_ssl_up) return true;
    if (s_stop_req) return false;
    if (s_ssl_ready) tls_close();
    mbedtls_ssl_init(&s_ssl);
    mbedtls_ssl_config_init(&s_conf);
    s_ssl_ready = true;
    int ret = mbedtls_ssl_config_defaults(&s_conf, MBEDTLS_SSL_IS_CLIENT,
                                          MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) { mark_tls_failure("config_defaults", ret); return false; }
    mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    esp_crt_bundle_attach(&s_conf);
    ret = mbedtls_ssl_setup(&s_ssl, &s_conf);
    if (ret != 0) { mark_tls_failure("ssl_setup", ret); return false; }
    ret = mbedtls_ssl_set_hostname(&s_ssl, ML307_HOST);
    if (ret != 0) { mark_tls_failure("hostname", ret); return false; }
    mbedtls_ssl_set_bio(&s_ssl, NULL, dtubio_send, dtubio_recv, dtubio_recv_to);

    tls_flush_twice();
    int64_t t0 = now_us();
    ESP_LOGI(TAG, "TLS handshake start");
    for (;;) {
        if (s_stop_req) { tls_close(); return false; }
        ret = mbedtls_ssl_handshake(&s_ssl);
        if (ret == 0) break;
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            mark_tls_failure("handshake", ret);
            return false;
        }
        if (now_us() >= deadline_us) {
            mark_tls_failure("handshake timeout", 0);
            return false;
        }
    }
    s_ssl_up = true;
    s_last_http_us = now_us();
    ESP_LOGI(TAG, "TLS up in %lld ms (%s)",
             (long long)((now_us() - t0) / 1000),
             mbedtls_ssl_get_ciphersuite(&s_ssl) ? mbedtls_ssl_get_ciphersuite(&s_ssl) : "?");
    return true;
}

/* ---------------- HTTP/1.1 over TLS ---------------- */

static const char *ci_find(const char *hay, const char *needle) {
    if (!hay || !needle) return NULL;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nl) return p;
    }
    return NULL;
}

static int ssl_write_paced(mbedtls_ssl_context *ssl, const unsigned char *p, int n,
                           int64_t deadline_us, int chunk, int gap_ms) {
    int off = 0;
    while (off < n) {
        if (s_stop_req) return -1;
        int want = n - off;
        if (want > chunk) want = chunk;
        int r = mbedtls_ssl_write(ssl, p + off, (size_t)want);
        if (r > 0) {
            off += r;
            if (gap_ms > 0) vTaskDelay(pdMS_TO_TICKS(gap_ms));
            continue;
        }
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (now_us() >= deadline_us) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int ssl_write_all(mbedtls_ssl_context *ssl, const unsigned char *p, int n,
                         int64_t deadline_us) {
    int off = 0;
    while (off < n) {
        if (s_stop_req) return -1;
        int r = mbedtls_ssl_write(ssl, p + off, (size_t)(n - off));
        if (r > 0) { off += r; continue; }
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (now_us() >= deadline_us) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

/* RFC 1123 HTTP Date ("Sun, 28 Dec 2026 08:00:00 GMT") -> Unix UTC seconds. */
static int64_t parse_http_date_epoch(const char *s) {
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

/* Parse HTTP headers and read the body. Returns 0 on complete response. */
static int http_read_response(mbedtls_ssl_context *ssl,
                              char *body, int body_cap,
                              int *status_code, int *body_total,
                              int64_t deadline_us, int64_t *t_first,
                              int64_t *date_out) {
    char hdr[1024];
    char buf[1024];
    int hlen = 0;
    bool hdr_done = false;
    int clen = -1;
    int status = 0;
    int total = 0;
    *status_code = 0;
    *body_total = 0;
    if (date_out) *date_out = 0;

    for (;;) {
        if (s_stop_req || now_us() >= deadline_us) return -1;
        int r = mbedtls_ssl_read(ssl, (unsigned char *)buf, sizeof buf);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r <= 0) {
            if (hdr_done && clen < 0) break;   /* close-delimited body */
            return -1;
        }
        if (*t_first == 0) *t_first = now_us();

        if (!hdr_done) {
            int prev = hlen;
            int copy = r;
            if (hlen + copy > (int)sizeof(hdr) - 1) copy = (int)sizeof(hdr) - 1 - hlen;
            if (copy > 0) memcpy(hdr + hlen, buf, (size_t)copy);
            hlen += copy;
            hdr[hlen] = 0;
            char *e = strstr(hdr, "\r\n\r\n");
            if (!e) {
                if (copy < r) return -1;   /* headers too large */
                continue;
            }
            hdr_done = true;
            int hdr_len = (int)(e + 4 - hdr);
            int used_here = hdr_len - prev;
            if (used_here < 0) used_here = 0;
            if (used_here > r) used_here = r;

            const char *sp = strchr(hdr, ' ');
            status = sp ? atoi(sp + 1) : 0;
            const char *cl = ci_find(hdr, "content-length:");
            if (cl) {
                cl += (int)strlen("content-length:");
                while (*cl == ' ' || *cl == '\t') cl++;
                if (isdigit((unsigned char)*cl)) clen = atoi(cl);
            }
            if (date_out) {
                const char *dt = ci_find(hdr, "\r\ndate:");
                if (dt) {
                    dt += (int)strlen("\r\ndate:");
                    while (*dt == ' ' || *dt == '\t') dt++;
                    *date_out = parse_http_date_epoch(dt);
                }
            }
            int take = r - used_here;
            if (take > 0) {
                if (body && body_cap > 0) {
                    int ncopy = take;
                    int space = body_cap - total;
                    if (space < 0) space = 0;
                    if (ncopy > space) ncopy = space;
                    if (ncopy > 0) memcpy(body + total, buf + used_here, (size_t)ncopy);
                }
                total += take;
            }
            if (clen >= 0 && total >= clen) break;
        } else {
            if (body && body_cap > 0) {
                int ncopy = r;
                int space = body_cap - total;
                if (space < 0) space = 0;
                if (ncopy > space) ncopy = space;
                if (ncopy > 0) memcpy(body + total, buf, (size_t)ncopy);
            }
            total += r;
            if (clen >= 0 && total >= clen) break;
        }
    }
    *status_code = status;
    *body_total = total;
    return 0;
}

static int http_perform(const char *method, const char *path,
                        const char *extra_headers,
                        const char *body, int body_len,
                        char *out, int out_cap, int *status_code,
                        int *out_total, int timeout_ms,
                        int *ttfb_ms, int *total_ms,
                        int64_t *date_epoch) {
    if (!s_online) return -1;
    if (timeout_ms < 2000) timeout_ms = 2000;
    if (status_code) *status_code = 0;
    if (out_total) *out_total = 0;
    if (date_epoch) *date_epoch = 0;
    if (ttfb_ms) *ttfb_ms = 0;
    if (total_ms) *total_ms = 0;
    int64_t t0 = now_us();
    int64_t deadline = t0 + (int64_t)timeout_ms * 1000;
    if (!tls_ensure(deadline)) return -1;

    char hdr[640];
    int hn;
    const char *xh = extra_headers ? extra_headers : "";
    if (body && body_len > 0) {
        hn = snprintf(hdr, sizeof hdr,
            "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: RaceBrick/1.0\r\n"
            "Accept: */*\r\n%sContent-Type: application/json\r\n"
            "Content-Length: %d\r\nConnection: keep-alive\r\n\r\n",
            method, path, ML307_HOST, xh, body_len);
    } else {
        hn = snprintf(hdr, sizeof hdr,
            "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: RaceBrick/1.0\r\n"
            "Accept: */*\r\n%sConnection: keep-alive\r\n\r\n",
            method, path, ML307_HOST, xh);
    }
    if (hn <= 0 || hn >= (int)sizeof hdr) return -1;

    int64_t tw0 = now_us();
    if (ssl_write_all(&s_ssl, (const unsigned char *)hdr, hn, deadline) != 0) {
        mark_tls_failure("write header", 0);
        return -1;
    }
    int64_t tw1 = now_us();
    if (body && body_len > 0) {
        int wrc;
        if (body_len > 8192) {
            /* Pace large 4G uploads (~20 KiB/s): faster bursts overflow the
             * ML307C DTU socket TX queue (queue_size=5, msg_size=4096) and the
             * server then waits for missing bytes. */
            wrc = ssl_write_paced(&s_ssl, (const unsigned char *)body, body_len,
                                  deadline, 1024, 50);
        } else {
            wrc = ssl_write_all(&s_ssl, (const unsigned char *)body, body_len, deadline);
        }
        if (wrc != 0) {
            mark_tls_failure("write body", 0);
            return -1;
        }
    }
    int64_t tw2 = now_us();
    if (body_len > 2048)
        ESP_LOGI(TAG, "4g post body=%d hdr=%lldms body_write=%lldms", body_len,
                 (long long)((tw1 - tw0) / 1000), (long long)((tw2 - tw1) / 1000));

    int status = 0, total = 0;
    int64_t t_first = 0, date_ep = 0;
    if (http_read_response(&s_ssl, out, out_cap, &status, &total, deadline, &t_first,
                           &date_ep) != 0) {
        mark_tls_failure("read response", 0);
        return -1;
    }
    int64_t t_end = now_us();
    s_last_http_us = t_end;
    if (status_code) *status_code = status;
    if (out_total) *out_total = total;
    if (ttfb_ms) *ttfb_ms = t_first ? (int)((t_first - t0) / 1000) : 0;
    if (total_ms) *total_ms = (int)((t_end - t0) / 1000);
    if (date_epoch) *date_epoch = date_ep;
    return 0;
}

/* ---------------- connect state machine ---------------- */

static void run_dtu_config(void) {
    char buf[384];
    char sum[64];
    const struct { const char *cmd; const char *tag; } cfg[] = {
        { "AT+DTUTASK=1,0,\"SOCK\"",                  "DTUOFF" },
        { "AT+SOCK=1,\"racebrick.tfworks.cn\",443,0", "SOCK" },
        { "AT+DTUPSUP=1,\"1\"",                       "PSUP" },
        { "AT+DTUPSDN=1,\"6[1]\"",                    "PSDN" },
        { "AT+DTUTASK=1,1,\"SOCK\"",                  "DTUON" },
    };
    for (unsigned i = 0; i < sizeof(cfg) / sizeof(cfg[0]); i++) {
        int n = at_cmd(cfg[i].cmd, buf, sizeof buf, 2000);
        at_summary(buf, sum, sizeof sum);
        ESP_LOGI(TAG, "cfg %s %s", cfg[i].tag, n > 0 ? sum : "(no reply)");
    }
}

static bool poll_dtu_link(int *csq_out) {
    char buf[256], lbuf[192], sum[48];
    int n = at_cmd("AT+ISLINK?", lbuf, sizeof lbuf, 1200);
    if (n > 0) {
        at_summary(lbuf, sum, sizeof sum);
        set_info_str(s_link, sizeof s_link, sum);
        char ip[40];
        snprintf(ip, sizeof ip, "-");
        parse_ipv4(lbuf, ip, sizeof ip);
        if (ip[0] && strcmp(ip, "-")) set_info_str(s_ip, sizeof s_ip, ip);
    }
    n = at_cmd("AT+DTUSTATE=1", buf, sizeof buf, 1800);
    at_summary(buf, sum, sizeof sum);
    if (n > 0) {
        set_info_str(s_dtu, sizeof s_dtu, sum);
        if (strstr(buf, "1,1")) {
            s_at_ok = true;
            if (csq_out) *csq_out = s_csq;
            return true;
        }
    }
    return false;
}

/* ---------------- Quectel EC801E (-CN) support ----------------
 * Quectel TCP/IP AT stack + TCP transparent mode (AT+QIOPEN ...,2 -> CONNECT).
 * The ESP keeps the existing mbedtls/HTTP code on the raw UART pipe, exactly
 * like the ML307C DTU path. AT text and TLS bytes share UART0, so the module
 * must be switched back to command mode (+++ / AT+QICLOSE=0) before any AT
 * job, reconnect or suspend. */

static bool ec_is_module(void) { return s_module == ML307C_MOD_EC801E; }

/* Exit TCP transparent mode ("+++" with >=1.1 s silence before and >=1 s
 * after). Returns true when the module answers "AT" = OK afterwards.
 * Tolerates modules that already left transparent mode (e.g. NO CARRIER). */
static bool ec_leave_passthrough(void) {
    if (!s_uart_ready) return false;
    if (s_stop_req) return false;
    at_delay(1100);
    if (s_stop_req) return false;
    at_flush_input();
    uart_write_bytes(UART_4G, "+++", 3);
    char buf[128];
    int got = 0;
    int64_t t0 = now_us();
    while (!s_stop_req && now_us() - t0 < 1400000) {
        if (got >= (int)sizeof(buf) - 1) break;
        int n = uart_read_bytes(UART_4G, (uint8_t *)(buf + got),
                                (size_t)(sizeof(buf) - 1 - got), pdMS_TO_TICKS(50));
        if (n > 0) {
            got += n;
            buf[got] = 0;
            if (strstr(buf, "OK")) break;
        }
    }
    s_ec_data_mode = false;
    /* Confirm command mode. If the module was already in command mode the
     * "+++" bytes form an unterminated AT line, so the first AT may report
     * ERROR; retry once and finally clear the line with CRLF. */
    for (int attempt = 0; attempt < 3 && !s_stop_req; attempt++) {
        if (attempt == 2) {
            uart_write_bytes(UART_4G, "\r\n", 2);
            at_delay(150);
        }
        int m = at_cmd("AT", buf, sizeof buf, 650);
        if (m > 0 && at_has_ok(buf)) return true;
    }
    return false;
}

/* Recovery when the ESP was reset/reflashed while EC801E stayed in
 * transparent mode (probe sees no AT reply): try +++ on the likely bauds. */
static bool ec_recovery_probe(int *found) {
    static const int cand[] = { 115200, 460800, 230400, 921600 };
    for (unsigned i = 0; i < sizeof(cand) / sizeof(cand[0]); i++) {
        if (s_stop_req) return false;
        if (!set_baud(cand[i])) continue;
        if (ec_leave_passthrough()) {
            if (found) *found = cand[i];
            return true;
        }
    }
    return false;
}

static bool ec_wait_pin_ready(int timeout_ms) {
    int64_t t0 = now_us();
    for (;;) {
        if (s_stop_req) return false;
        char buf[192];
        int n = at_cmd("AT+CPIN?", buf, sizeof buf, 1200);
        if (n > 0 && strstr(buf, "READY")) return true;
        if (now_us() - t0 >= (int64_t)timeout_ms * 1000) return false;
        at_delay(1000);
    }
}

/* Parse "+CEREG: <n>,<stat>[...]" / "+CGREG: ..." -> stat (or -1). */
static int ec_parse_reg_stat(const char *reply) {
    if (!reply) return -1;
    const char *p = strstr(reply, "+CEREG:");
    if (!p) p = strstr(reply, "+CGREG:");
    if (!p) return -1;
    p = strchr(p, ':');
    if (!p) return -1;
    p++;
    while (*p == ' ') p++;
    if (!isdigit((unsigned char)*p)) return -1;
    while (isdigit((unsigned char)*p)) p++;
    if (*p != ',') return -1;
    p++;
    while (*p == ' ') p++;
    if (!isdigit((unsigned char)*p)) return -1;
    return atoi(p);
}

static bool ec_wait_registered(int timeout_ms) {
    int64_t t0 = now_us();
    int64_t last_csq = 0;
    while (!s_stop_req) {
        char buf[256];
        at_cmd("AT+CEREG?", buf, sizeof buf, 1200);
        int stat = ec_parse_reg_stat(buf);
        if (stat != 1 && stat != 5) {
            at_cmd("AT+CGREG?", buf, sizeof buf, 1200);
            int s2 = ec_parse_reg_stat(buf);
            if (s2 == 1 || s2 == 5) stat = s2;
        }
        if (stat == 1 || stat == 5) {
            ESP_LOGI(TAG, "EC801E registered (stat=%d)", stat);
            return true;
        }
        if (now_us() - last_csq >= 2000000LL) {
            last_csq = now_us();
            at_cmd("AT+CSQ", buf, sizeof buf, 1200);
            int c = at_parse_csq(buf);
            if (c >= 0) s_csq = c;
        }
        if (now_us() - t0 >= (int64_t)timeout_ms * 1000) return false;
        at_delay(1000);
    }
    return false;
}

static bool ec_pdp_active(char *ip, int cap) {
    char buf[384];
    int n = at_cmd("AT+QIACT?", buf, sizeof buf, 2000);
    if (n <= 0) return false;
    const char *p = strstr(buf, "+QIACT: 1,1");
    if (!p) return false;
    if (ip && cap > 0) {
        ip[0] = 0;
        parse_ipv4(p, ip, cap);
        if (!ip[0]) snprintf(ip, (size_t)cap, "-");
    }
    return true;
}

static bool ec_activate_pdp(void) {
    char ip[40];
    if (ec_pdp_active(ip, sizeof ip)) {
        set_info_str(s_ip, sizeof s_ip, ip);
        return true;
    }
    char buf[384];
    int n = at_cmd("AT+QIACT=1", buf, sizeof buf, 30000);
    bool ok = n > 0 && at_has_ok(buf);
    if (ok && ec_pdp_active(ip, sizeof ip)) {
        set_info_str(s_ip, sizeof s_ip, ip);
        return true;
    }
    if (!ok && ec_pdp_active(ip, sizeof ip)) {
        set_info_str(s_ip, sizeof s_ip, ip);
        return true;
    }
    ESP_LOGW(TAG, "EC801E QIACT failed; QIDEACT + retry");
    at_cmd("AT+QIDEACT=1", buf, sizeof buf, 10000);
    at_delay(500);
    n = at_cmd("AT+QIACT=1", buf, sizeof buf, 30000);
    ok = n > 0 && at_has_ok(buf);
    bool act = ec_pdp_active(ip, sizeof ip);
    if (ok && !act) act = ec_pdp_active(ip, sizeof ip);
    if (act) {
        set_info_str(s_ip, sizeof s_ip, ip);
        return true;
    }
    return false;
}

/* Optional runtime speed-up to 460800 (never 921600; not saved with &W, so
 * after a module reset it falls back to 115200 and probe_any_baud finds it). */
static bool ec_set_baud_460800(void) {
    if (s_baud == EC801_BAUD_TARGET) return true;
    int old = s_baud;
    char buf[128];
    int n = at_cmd("AT+IPR=460800", buf, sizeof buf, 1500);
    if (!(n > 0 && at_has_ok(buf))) {
        ESP_LOGW(TAG, "AT+IPR 460800 rejected");
        return false;
    }
    at_delay(500);
    if (!set_baud(EC801_BAUD_TARGET)) {
        set_baud(old);
        return false;
    }
    at_delay(400);
    for (int i = 0; i < 4 && !s_stop_req; i++) {
        n = at_cmd("AT", buf, sizeof buf, 700);
        if (n > 0 && at_has_ok(buf)) {
            ESP_LOGI(TAG, "baud -> %d (applied)", EC801_BAUD_TARGET);
            return true;
        }
        at_delay(200);
    }
    ESP_LOGW(TAG, "AT @460800 verify failed; trying %d", old);
    set_baud(old);
    n = at_cmd("AT", buf, sizeof buf, 700);
    if (n > 0 && at_has_ok(buf)) return false;
    set_baud(EC801_BAUD_TARGET);
    return false;
}

static void ec_qi_close(int wait_ms) {
    if (!s_uart_ready || s_stop_req) return;
    char buf[128];
    int n = at_cmd("AT+QICLOSE=0", buf, sizeof buf, wait_ms);
    if (n <= 0) ESP_LOGW(TAG, "QICLOSE no reply");
}

/* AT+QIOPEN with access_mode=2 (transparent): wait for CONNECT/ERROR or
 * "+QIOPEN: 0,<err>". Success puts the UART in raw TCP data mode. */
static bool ec_qiopen(int timeout_ms, char *why, int why_cap) {
    if (!s_uart_ready || s_stop_req) return false;
    if (why && why_cap > 0) why[0] = 0;
    at_flush_input();
    const char *cmd = "AT+QIOPEN=1,0,\"TCP\",\"" ML307_HOST "\",443,0,2\r\n";
    uart_write_bytes(UART_4G, cmd, strlen(cmd));
    char buf[384];
    int got = 0;
    int64_t t0 = now_us();
    while (!s_stop_req && now_us() - t0 < (int64_t)timeout_ms * 1000) {
        if (got >= (int)sizeof(buf) - 1) break;
        int n = uart_read_bytes(UART_4G, (uint8_t *)(buf + got),
                                (size_t)(sizeof(buf) - 1 - got), pdMS_TO_TICKS(100));
        if (n <= 0) continue;
        got += n;
        buf[got] = 0;
        if (strstr(buf, "CONNECT")) {
            s_ec_data_mode = true;
            return true;
        }
        if (strstr(buf, "ERROR")) {
            if (why && why_cap > 0) snprintf(why, (size_t)why_cap, "QIOPEN error");
            return false;
        }
        const char *q = strstr(buf, "+QIOPEN:");
        if (q) {
            const char *c = strchr(q + 8, ',');
            if (c) {
                int err = atoi(c + 1);
                if (err != 0) {
                    if (why && why_cap > 0)
                        snprintf(why, (size_t)why_cap, "QIOPEN err=%d", err);
                    return false;
                }
            }
        }
    }
    if (s_stop_req) return false;
    if (why && why_cap > 0) snprintf(why, (size_t)why_cap, "QIOPEN timeout");
    return false;
}

/* Identify ML307C vs Quectel EC801E after AT OK (ATE0). Read-only commands
 * with short timeouts and tolerance for ERROR/no reply; defaults to ML307C. */
static void identify_module(void) {
    char cgmi[192] = "";
    char ati[384] = "";
    bool q = false;
    const char *src = "default";
    int n = at_cmd("AT+CGMI", cgmi, sizeof cgmi, 1000);
    if (n > 0 && (ci_find(cgmi, "quectel") || ci_find(cgmi, "ec801") ||
                  ci_find(cgmi, "ec800") || ci_find(cgmi, "ec600"))) {
        q = true;
        src = "CGMI";
    }
    if (!q) {
        n = at_cmd("ATI", ati, sizeof ati, 1000);
        if (n > 0 && (ci_find(ati, "quectel") || ci_find(ati, "ec801") ||
                      ci_find(ati, "ec800") || ci_find(ati, "ec600"))) {
            q = true;
            src = "ATI";
        }
    }
    int kind = ML307C_MOD_ML307C;
    const char *model = "ML307C";
    if (q) {
        kind = ML307C_MOD_EC801E;
        model = "EC801E";
        static const char *ec_models[] = {
            "EC801E", "EC800E", "EC600E", "EC800Z", "EC801", "EC800", "EC600",
        };
        for (unsigned i = 0; i < sizeof(ec_models) / sizeof(ec_models[0]); i++) {
            if (ci_find(ati, ec_models[i]) || ci_find(cgmi, ec_models[i])) {
                model = ec_models[i];
                break;
            }
        }
    }
    s_module = kind;
    if (xSemaphoreTake(s_info_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        snprintf(s_model, sizeof s_model, "%s", model);
        xSemaphoreGive(s_info_mtx);
    }
    ESP_LOGI(TAG, "identify: model=%s mod=%s src=%s",
             model, ml307c_module_name(kind), src);
}

static bool connect_ec801e(void) {
    char buf[384], sum[64];
    if (s_stop_req) return false;
    set_state(ML307C_CONFIGURING);
    s_ec_data_mode = false;
    at_cmd("ATE0", buf, sizeof buf, 600);
    /* Close any stale socket left by a previous session (safe in command mode). */
    at_cmd("AT+QICLOSE=0", buf, sizeof buf, 6000);
    at_flush_input();

    if (!ec_wait_pin_ready(30000)) {
        if (s_stop_req) return false;
        set_state(ML307C_OFFLINE);
        set_err("SIM not ready");
        ESP_LOGW(TAG, "EC801E SIM not ready (CPIN)");
        return false;
    }
    ESP_LOGI(TAG, "EC801E SIM ready");

    int n = at_cmd("AT+QICSGP=1", buf, sizeof buf, 1500);
    if (n <= 0 || !strstr(buf, "CMIOT")) {
        n = at_cmd("AT+QICSGP=1,1,\"CMIOT\",\"\",\"\",1", buf, sizeof buf, 1600);
        at_summary(buf, sum, sizeof sum);
        ESP_LOGI(TAG, "cfg QICSGP %s", n > 0 ? (at_has_ok(buf) ? "ok" : sum) : "(no reply)");
    } else {
        ESP_LOGI(TAG, "cfg QICSGP already CMIOT");
    }

    if (!ec_wait_registered(60000)) {
        if (s_stop_req) return false;
        set_state(ML307C_OFFLINE);
        set_err("not registered");
        ESP_LOGW(TAG, "EC801E not registered (CEREG/CGREG timeout)");
        return false;
    }
    n = at_cmd("AT+CSQ", buf, sizeof buf, 1200);
    {
        int c = at_parse_csq(buf);
        if (c >= 0) s_csq = c;
    }
    ESP_LOGI(TAG, "EC801E CSQ %d", s_csq);

    if (!ec_activate_pdp()) {
        if (s_stop_req) return false;
        set_state(ML307C_OFFLINE);
        set_err("PDP not active");
        ESP_LOGW(TAG, "EC801E PDP not active");
        return false;
    }
    ESP_LOGI(TAG, "EC801E PDP active ip=%s", s_ip);

    ec_set_baud_460800();

    char why[40];
    if (!ec_qiopen(20000, why, sizeof why)) {
        if (s_stop_req) return false;
        ec_qi_close(3000);
        set_state(ML307C_OFFLINE);
        char e[48];
        snprintf(e, sizeof e, "%s", why[0] ? why : "QIOPEN failed");
        set_err(e);
        ESP_LOGW(TAG, "EC801E TCP open failed (%s)", e);
        return false;
    }
    s_ec_data_mode = true;
    set_info_str(s_dtu, sizeof s_dtu, "PDP");
    set_info_str(s_link, sizeof s_link, ML307_HOST ":443");
    s_at_ok = true;
    tls_flush_twice();
    s_last_http_us = now_us();
    s_last_idle_poll_us = now_us();
    set_state(ML307C_ONLINE);
    set_err("");
    ESP_LOGI(TAG, "online: EC801E TCP %s:443 ip=%s csq=%d baud=%d",
             ML307_HOST, s_ip, s_csq, s_baud);
    return true;
}

static bool ec_cfun_reset(void) {
    char buf[192];
    if (s_stop_req) return false;
    int n = at_cmd("AT+CFUN=1,1", buf, sizeof buf, 2000);
    if (!(n > 0 && at_has_ok(buf))) return false;
    ESP_LOGI(TAG, "EC801E CFUN=1,1 reset, waiting for boot");
    at_delay(3000);
    bool ok = false;
    int64_t t0 = now_us();
    while (!s_stop_req && now_us() - t0 < 15000000LL) {
        n = at_cmd("AT", buf, sizeof buf, 700);
        if (n > 0 && at_has_ok(buf)) { ok = true; break; }
        at_delay(1000);
    }
    if (!ok) {
        int fb = 0;
        if (probe_any_baud(&fb)) {
            s_baud = fb;
            ok = true;
        }
    }
    return ok;
}

/* EC801E reconnect: exit transparent mode -> QICLOSE -> ensure PDP -> QIOPEN.
 * Falls back to the full EC801E init (with CFUN reset if unregistered). */
static bool reconnect_ec801e(void) {
    char buf[384];
    if (s_stop_req) return false;
    set_state(ML307C_CONNECTING);
    bool cmd_ok = false;
    if (s_ec_data_mode) {
        cmd_ok = ec_leave_passthrough();
    } else {
        int n = at_cmd("AT", buf, sizeof buf, 700);
        cmd_ok = n > 0 && at_has_ok(buf);
        if (!cmd_ok) cmd_ok = ec_leave_passthrough();
    }
    s_ec_data_mode = false;
    if (!cmd_ok) {
        int fb = 0;
        if (!probe_any_baud(&fb)) {
            if (!ec_recovery_probe(&fb)) {
                set_state(ML307C_NO_MODULE);
                set_err("no AT for reconnect");
                return false;
            }
        }
        s_baud = fb;
    }
    s_at_ok = true;
    at_cmd("ATE0", buf, sizeof buf, 600);
    ec_qi_close(6000);

    char ip[40] = "-";
    bool pdp = ec_pdp_active(ip, sizeof ip);
    if (pdp) set_info_str(s_ip, sizeof s_ip, ip);
    if (!pdp && !s_stop_req) {
        int n = at_cmd("AT+QIACT=1", buf, sizeof buf, 30000);
        if (n > 0 && at_has_ok(buf) && ec_pdp_active(ip, sizeof ip)) {
            set_info_str(s_ip, sizeof s_ip, ip);
            pdp = true;
        }
    }
    if (pdp && !s_stop_req) {
        char why[40];
        if (ec_qiopen(20000, why, sizeof why)) {
            s_ec_data_mode = true;
            set_info_str(s_dtu, sizeof s_dtu, "PDP");
            set_info_str(s_link, sizeof s_link, ML307_HOST ":443");
            tls_flush_twice();
            s_last_http_us = now_us();
            s_last_idle_poll_us = now_us();
            set_state(ML307C_ONLINE);
            set_err("");
            ESP_LOGI(TAG, "online again: EC801E TCP %s:443 ip=%s csq=%d baud=%d",
                     ML307_HOST, ip, s_csq, s_baud);
            return true;
        }
        ec_qi_close(3000);
        ESP_LOGW(TAG, "EC801E soft reconnect failed (%s)", why[0] ? why : "?");
    } else {
        ESP_LOGW(TAG, "EC801E soft reconnect: PDP unavailable");
    }
    if (s_stop_req) return false;
    /* If the module lost network registration, a CFUN reset re-inits it. */
    {
        char reg[256];
        int n = at_cmd("AT+CEREG?", reg, sizeof reg, 1200);
        int stat = ec_parse_reg_stat(reg);
        if (stat != 1 && stat != 5) {
            if (n > 0 && ec_cfun_reset()) {
                ESP_LOGI(TAG, "EC801E re-registering after CFUN reset");
            }
        }
    }
    ESP_LOGI(TAG, "EC801E full connect fallback");
    return connect_ec801e();
}

/* Full startup/retry sequence: probe -> ATE0 -> APN -> UARTQUE -> DTU config
 * -> optional 921600 -> AT+RESET (20 s wait) -> DTUSTATE/ISLINK until 1,1. */
static bool connect_full(void) {
    char buf[384], sum[64];
    if (s_stop_req) return false;
    set_state(ML307C_PROBING);
    at_delay(100);
    if (s_stop_req) return false;

    int found = 0;
    if (!probe_any_baud(&found)) {
        ESP_LOGW(TAG, "no AT response on any baud; trying +++ recovery");
        if (!ec_recovery_probe(&found)) {
            set_state(ML307C_NO_MODULE);
            set_err("no AT response");
            ESP_LOGW(TAG, "no 4G response on any baud");
            return false;
        }
        ESP_LOGI(TAG, "recovered AT command mode @ %d baud", found);
    }
    s_baud = found;
    s_at_ok = true;
    ESP_LOGI(TAG, "AT ok @ %d baud", s_baud);
    set_state(ML307C_CONFIGURING);

    at_cmd("ATE0", buf, sizeof buf, 600);

    identify_module();
    if (ec_is_module()) return connect_ec801e();

    int n = at_cmd("AT+APN?", buf, sizeof buf, 1400);
    if (n <= 0 || !strstr(buf, "CMIOT")) {
        n = at_cmd("AT+APN=1,\"CMIOT\",\"\",\"\"", buf, sizeof buf, 1600);
        at_summary(buf, sum, sizeof sum);
        ESP_LOGI(TAG, "cfg APN %s", n > 0 ? sum : "(no reply)");
    } else {
        ESP_LOGI(TAG, "cfg APN already CMIOT");
    }

    /* 100 ms packet-close interval: longer than the 10 ms default so upload
     * bodies are grouped into full 4 KiB DTU packets instead of tiny ones
     * that overflow the 5-entry socket TX queue. */
    n = at_cmd("AT+UARTQUE=1,8,4096,100", buf, sizeof buf, 1600);
    at_summary(buf, sum, sizeof sum);
    ESP_LOGI(TAG, "cfg UARTQUE %s", n > 0 ? sum : "(no reply)");

    run_dtu_config();

    int pending_baud = 0;
    if (s_baud != ML307_BAUD_TARGET) {
        char bc[48];
        snprintf(bc, sizeof bc, "AT+UART=1,%d,8,0,1", ML307_BAUD_TARGET);
        n = at_cmd(bc, buf, sizeof buf, 1500);
        if (n > 0 && at_has_ok(buf)) {
            int old = s_baud;
            if (set_baud(ML307_BAUD_TARGET)) {
                int m = at_cmd("AT", buf, sizeof buf, 700);
                if (m > 0 && at_has_ok(buf)) {
                    ESP_LOGI(TAG, "baud -> %d (applied)", ML307_BAUD_TARGET);
                } else {
                    set_baud(old);
                    pending_baud = ML307_BAUD_TARGET;
                    ESP_LOGI(TAG, "AT+UART accepted; baud %d after reset", ML307_BAUD_TARGET);
                }
            }
        } else {
            at_summary(buf, sum, sizeof sum);
            ESP_LOGW(TAG, "AT+UART rejected (%s)", n > 0 ? sum : "no reply");
        }
    }

    set_state(ML307C_CONNECTING);
    at_cmd("AT+RESET", buf, sizeof buf, 1000);
    at_delay(300);
    if (pending_baud) set_baud(pending_baud);
    ESP_LOGI(TAG, "reset done, waiting 20s for module boot...");
    at_delay(20000);
    if (s_stop_req) return false;

    /* Recover AT at the expected/new rate; fallback scans all bauds. */
    bool at_ok = false;
    int64_t t0 = now_us();
    while (!s_stop_req && now_us() - t0 < 12000000) {
        n = at_cmd("AT", buf, sizeof buf, 700);
        if (n > 0 && at_has_ok(buf)) { at_ok = true; break; }
        at_delay(300);
    }
    if (!at_ok) {
        int fb = 0;
        if (probe_any_baud(&fb)) {
            s_baud = fb;
            at_ok = true;
            ESP_LOGW(TAG, "AT recovered after fallback scan @ %d", s_baud);
        }
    }
    if (!at_ok || s_stop_req) {
        if (s_stop_req) return false;
        set_state(ML307C_NO_MODULE);
        set_err("no AT after reset");
        ESP_LOGW(TAG, "no AT response after reset");
        return false;
    }
    s_at_ok = true;
    ESP_LOGI(TAG, "module up @ %d baud", s_baud);

    /* CSQ before the DTU socket connects; poll state until 1,1. */
    int csq = -1;
    n = at_cmd("AT+CSQ", buf, sizeof buf, 1400);
    csq = at_parse_csq(buf);
    if (csq >= 0) s_csq = csq;
    at_summary(buf, sum, sizeof sum);
    ESP_LOGI(TAG, "CSQ %d", csq);

    bool linked = false;
    t0 = now_us();
    while (!s_stop_req && now_us() - t0 < 30000000) {
        if (poll_dtu_link(&csq)) {
            linked = true;
            break;
        }
        if (s_csq < 0) {
            n = at_cmd("AT+CSQ", buf, sizeof buf, 1200);
            int c = at_parse_csq(buf);
            if (c >= 0) s_csq = c;
        }
        at_delay(1000);
    }
    if (!linked || s_stop_req) {
        if (s_stop_req) return false;
        set_state(ML307C_OFFLINE);
        set_err("DTU not linked");
        ESP_LOGW(TAG, "DTU did not reach 1,1 (state=%s link=%s)", s_dtu, s_link);
        return false;
    }
    tls_flush_twice();
    s_last_http_us = now_us();
    s_last_idle_poll_us = now_us();
    set_state(ML307C_ONLINE);
    set_err("");
    ESP_LOGI(TAG, "online: DTU %s link %s csq %d baud %d", s_dtu, s_link, s_csq, s_baud);
    return true;
}

/* Lighter reconnect after TLS failure / network switch: reset module, wait,
 * then poll link without redoing APN/DTU configuration (already saved). */
static bool reconnect_reset(void) {
    char buf[192];
    if (s_stop_req) return false;
    set_state(ML307C_CONNECTING);
    at_flush_input();
    int n = at_cmd("AT+RESET", buf, sizeof buf, 1000);
    if (n <= 0) {
        /* module may have lost baud/AT: fall back to full scan */
        int fb = 0;
        if (!probe_any_baud(&fb)) {
            set_state(ML307C_NO_MODULE);
            set_err("no AT for reset");
            return false;
        }
        s_baud = fb;
        at_cmd("AT+RESET", buf, sizeof buf, 1000);
    }
    at_delay(300);
    if (s_baud != ML307_BAUD_TARGET) {
        char b2[256];
        int m = at_cmd("AT", b2, sizeof b2, 700);
        if (!(m > 0 && at_has_ok(b2))) {
            int fb = 0;
            if (probe_any_baud(&fb)) s_baud = fb;
        }
    }
    ESP_LOGI(TAG, "reset done, waiting 20s...");
    at_delay(20000);
    if (s_stop_req) return false;
    bool at_ok = false;
    int64_t t0 = now_us();
    while (!s_stop_req && now_us() - t0 < 10000000) {
        int m = at_cmd("AT", buf, sizeof buf, 700);
        if (m > 0 && at_has_ok(buf)) { at_ok = true; break; }
        at_delay(300);
    }
    if (!at_ok || s_stop_req) {
        if (s_stop_req) return false;
        int fb = 0;
        if (probe_any_baud(&fb)) { s_baud = fb; at_ok = true; }
    }
    if (!at_ok) {
        set_state(ML307C_NO_MODULE);
        set_err("no AT after reset");
        return false;
    }
    s_at_ok = true;
    int csq = -1;
    int m = at_cmd("AT+CSQ", buf, sizeof buf, 1200);
    csq = at_parse_csq(buf);
    if (csq >= 0) s_csq = csq;
    bool linked = false;
    t0 = now_us();
    while (!s_stop_req && now_us() - t0 < 30000000) {
        if (poll_dtu_link(&csq)) { linked = true; break; }
        at_delay(1000);
    }
    if (!linked || s_stop_req) {
        if (s_stop_req) return false;
        set_state(ML307C_OFFLINE);
        set_err("DTU not linked");
        return false;
    }
    tls_flush_twice();
    s_last_http_us = now_us();
    s_last_idle_poll_us = now_us();
    set_state(ML307C_ONLINE);
    set_err("");
    ESP_LOGI(TAG, "online again: DTU %s link %s csq %d baud %d", s_dtu, s_link, s_csq, s_baud);
    return true;
}

/* ---------------- speed test ---------------- */

static void res_update_running(bool running) {
    if (xSemaphoreTake(s_res_mtx, portMAX_DELAY) == pdTRUE) {
        s_res.running = running;
        xSemaphoreGive(s_res_mtx);
    }
}

static void finish_speedtest(bool ok, const char *msg,
                             int hstatus, int hms, int httfb,
                             int nstatus, int nbytes, int nttfb, int ntotalms, int kbps10) {
    ml307c_speedtest_t r;
    memset(&r, 0, sizeof r);
    r.valid = true;
    r.running = false;
    r.ok = ok;
    r.health_status = hstatus;
    r.health_ms = hms;
    r.health_ttfb_ms = httfb;
    r.nav_status = nstatus;
    r.nav_bytes = nbytes;
    r.nav_ttfb_ms = nttfb;
    r.nav_total_ms = ntotalms;
    r.nav_kbps10 = kbps10;
    r.csq = s_csq;
    snprintf(r.msg, sizeof r.msg, "%s", msg ? msg : "");
    if (xSemaphoreTake(s_res_mtx, portMAX_DELAY) == pdTRUE) {
        r.seq = s_res.seq + 1;
        s_res = r;
        xSemaphoreGive(s_res_mtx);
    }
    s_speedtest_running = false;
    ESP_LOGI(TAG, "speedtest %s ok=%d health=%d/%dms/%dms nav=%d/%dB/%dms/%dms dl=%d.%dKB/s csq=%d msg=%s",
             ok ? "OK" : "FAIL", ok ? 1 : 0, hstatus, hms, httfb,
             nstatus, nbytes, nttfb, ntotalms, kbps10 / 10, kbps10 % 10,
             s_csq, msg ? msg : "");
}

static bool run_speedtest(void) {
    s_speedtest_pending = false;
    if (!s_online) {
        finish_speedtest(false, "4G OFFLINE", 0, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    if (!s_speed_body) {
        s_speed_body = (uint8_t *)heap_caps_malloc(SPEED_BODY_CAP,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    char hbuf[128];
    int hstatus = 0, htotal = 0, httfb = 0, hms = 0;
    int rc = http_perform("GET", "/healthz", NULL, NULL, 0,
                          hbuf, sizeof hbuf - 1, &hstatus, &htotal, 12000,
                          &httfb, &hms, NULL);
    if (rc != 0) {
        finish_speedtest(false, "HEALTH TRANSPORT", 0, hms, httfb, 0, 0, 0, 0, 0);
        return false;
    }
    if (hstatus != 200 || htotal <= 0) {
        char msg[48];
        snprintf(msg, sizeof msg, "HEALTH HTTP %d", hstatus);
        finish_speedtest(false, msg, hstatus, hms, httfb, 0, 0, 0, 0, 0);
        return false;
    }

    static uint32_t seq = 0;
    if (seq == 0) seq = esp_random();
    seq++;
    char json[360];
    int jl = snprintf(json, sizeof json,
        "{\"device_id\":\"esp32s3-4g\",\"seq\":%lu,\"lng\":121.6259000,"
        "\"lat\":31.1574000,\"size_m\":400,\"heading\":0.0,\"size\":512,"
        "\"width\":512,\"height\":512,\"zoom\":1.0,\"format\":\"pal16\","
        "\"mode\":\"satellite\",\"coord\":\"wgs84\"}",
        (unsigned long)seq);
    int nstatus = 0, nbytes = 0, nttfb = 0, ntms = 0;
    rc = http_perform("POST", "/api/v1/nav", NULL, json, jl,
                      (char *)s_speed_body, s_speed_body ? SPEED_BODY_CAP : 0,
                      &nstatus, &nbytes, 30000, &nttfb, &ntms, NULL);
    if (rc != 0) {
        finish_speedtest(false, "NAV TRANSPORT", hstatus, hms, httfb, 0, 0, 0, 0, 0);
        return false;
    }
    if (nstatus != 200 || nbytes <= 0) {
        char msg[48];
        snprintf(msg, sizeof msg, "NAV HTTP %d", nstatus);
        finish_speedtest(false, msg, hstatus, hms, httfb, nstatus, nbytes, nttfb, ntms, 0);
        return false;
    }
    if (s_speed_body && nbytes >= 6) {
        int w = s_speed_body[0] | (s_speed_body[1] << 8);
        int h = s_speed_body[2] | (s_speed_body[3] << 8);
        int pc = s_speed_body[4] | (s_speed_body[5] << 8);
        if (w != 512 || h != 512 || pc <= 0 || pc > 16) {
            finish_speedtest(false, "NAV BAD PAL16", hstatus, hms, httfb,
                             nstatus, nbytes, nttfb, ntms, 0);
            return false;
        }
    }
    int xfer = ntms - nttfb;
    if (xfer < 1) xfer = ntms > 0 ? ntms : 1;
    int kbps10 = nbytes > 0
        ? (int)(((int64_t)nbytes * 10000) / ((int64_t)1024 * xfer))
        : 0;
    char msg[64];
    if (s_csq >= 0)
        snprintf(msg, sizeof msg, "4G %d.%dKB/s TTFB%d CSQ%d",
                 kbps10 / 10, kbps10 % 10, nttfb, s_csq);
    else
        snprintf(msg, sizeof msg, "4G %d.%dKB/s TTFB%d CSQ--",
                 kbps10 / 10, kbps10 % 10, nttfb);
    finish_speedtest(true, msg, hstatus, hms, httfb, nstatus, nbytes,
                     nttfb, ntms, kbps10);
    return true;
}

/* ---------------- worker ---------------- */

static void process_at_job(job_t *job) {
    if (!job) return;
    if (job->cancel) {
        job->result = -1;
        return;
    }
    bool need_rc = false;
    if (s_ssl_up) {
        /* AT text cannot share the live TLS byte stream. Drop the TLS state,
         * run the AT command on the DTU UART, then let the worker perform a
         * clean DTU reset in the background before the next HTTPS request. */
        tls_close();
        need_rc = true;
    }
    if (ec_is_module() && (s_online || s_ec_data_mode)) {
        /* EC801E is in TCP transparent mode while online: +++ back to command
         * mode, close socket 0, then run the raw AT and reconnect afterwards. */
        if (s_ec_data_mode) {
            ESP_LOGI(TAG, "AT job: leaving EC801E transparent mode");
            ec_leave_passthrough();
        }
        s_ec_data_mode = false;
        ec_qi_close(5000);
        need_rc = true;
        set_state(ML307C_CONNECTING);
    }
    if (need_rc) s_reconnect_req = true;
    int to = job->timeout_ms;
    if (to < 300) to = 300;
    if (to > 25000) to = 25000;
    char tmp[1024];
    at_flush_input();
    int n = at_cmd_raw(job->at_cmd, tmp, sizeof tmp, to);
    if (job->at_out && job->at_cap > 0) {
        int k = 0;
        for (int i = 0; i < n && k < job->at_cap - 1; i++) {
            char c = tmp[i];
            job->at_out[k++] = (c == '\r' || c == '\n') ? ' '
                             : (c >= 0x20 && c < 0x7f ? c : '.');
        }
        job->at_out[k] = 0;
    }
    at_flush_input();
    job->result = (n > 0) ? 0 : -1;
}

static void process_http_job(job_t *job) {
    if (!job) return;
    if (job->cancel) { job->result = -1; return; }
    if (!s_online) { job->result = -1; return; }
    int st = 0, total = 0, ttfb = 0, tms = 0;
    int64_t date_ep = 0;
    if (job->type == JOB_HTTP) {
        int tmo = job->timeout_ms > 0 ? job->timeout_ms : 12000;
        int rc = http_perform(job->method ? job->method : "GET",
                              job->path ? job->path : "/",
                              job->extra_headers,
                              job->body, job->body_len,
                              job->out, job->out_cap, &st, &total, tmo,
                              &ttfb, &tms, &date_ep);
        if (job->date_epoch) *job->date_epoch = date_ep;
        job->status = st;
        job->total = total;
        job->result = rc;
    } else {
        process_at_job(job);
    }
}

static void process_job(job_t *job) {
    if (!job) return;
    if (job->type == JOB_AT) {
        process_at_job(job);
    } else if (job->type == JOB_HTTP) {
        if (!s_online) {
            job->result = -1;
        } else {
            process_http_job(job);
        }
    } else {
        job->result = -1;
    }
    __sync_synchronize();
    job->done = true;
    if (job->waiter) xTaskNotifyGive(job->waiter);
}

static void idle_net_poll(void) {
    int64_t now = now_us();
    if (now - s_last_idle_poll_us < 15000000LL) return;
    s_last_idle_poll_us = now;
    if (s_ssl_up) return;     /* never inject AT while a TLS stream is up */
    char buf[192], sum[48];
    if (ec_is_module()) {
        /* EC801E online == TCP transparent mode: never inject AT. Only refresh
         * CSQ if we happen to be in command mode (not data mode). */
        if (s_ec_data_mode) return;
        int n = at_cmd("AT+CSQ", buf, sizeof buf, 1200);
        int csq = at_parse_csq(buf);
        if (csq >= 0) s_csq = csq;
        at_flush_input();
        (void)n;
        return;
    }
    int n = at_cmd("AT+CSQ", buf, sizeof buf, 1200);
    int csq = at_parse_csq(buf);
    if (csq >= 0) s_csq = csq;
    int m = at_cmd("AT+DTUSTATE=1", buf, sizeof buf, 1600);
    at_summary(buf, sum, sizeof sum);
    if (m > 0) set_info_str(s_dtu, sizeof s_dtu, sum);
    if (m <= 0 || !strstr(buf, "1,1")) {
        set_err("DTU disconnected");
        ESP_LOGW(TAG, "DTU state lost (%s); scheduling reconnect", m > 0 ? sum : "no reply");
        s_ssl_up = false;
        tls_close();
        s_reconnect_req = true;
        set_state(ML307C_CONNECTING);
        return;
    }
    n = at_cmd("AT+ISLINK?", buf, sizeof buf, 1200);
    if (n > 0) {
        at_summary(buf, sum, sizeof sum);
        set_info_str(s_link, sizeof s_link, sum);
        char ip[40];
        snprintf(ip, sizeof ip, "-");
        parse_ipv4(buf, ip, sizeof ip);
        if (ip[0] && strcmp(ip, "-")) set_info_str(s_ip, sizeof s_ip, ip);
    }
    at_flush_input();
}

static void ml307c_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "worker started (stack %d, internal_free=%u psram_free=%u)",
             ML307_TASK_STACK,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    s_retry = 0;
    s_next_retry_us = 0;
    for (;;) {
        if (s_stop_req) break;
        int64_t now = now_us();

        if (s_reconnect_req) {
            s_reconnect_req = false;
            s_speedtest_pending = false;
            if (s_speedtest_running) {
                finish_speedtest(false, "4G RESET", 0, 0, 0, 0, 0, 0, 0, 0);
            }
            tls_close();
            bool ok = ec_is_module() ? reconnect_ec801e() : reconnect_reset();
            if (s_stop_req) break;
            if (!ok) {
                s_retry++;
                int shift = s_retry > 3 ? 3 : s_retry - 1;
                int64_t backoff = ((int64_t)10 << (shift < 0 ? 0 : shift)) * 1000000LL;
                if (backoff > 40000000LL) backoff = 40000000LL;
                s_next_retry_us = now_us() + backoff;
            }
            continue;
        }

        if (s_state == ML307C_ONLINE) {
            job_t *jp = NULL;
            if (xQueueReceive(s_job_q, &jp, 0) == pdTRUE && jp) {
                process_job(jp);
                if (s_stop_req) break;
                continue;
            }
            if (s_speedtest_pending) {
                s_speedtest_pending = false;
                s_speedtest_running = true;
                res_update_running(true);
                run_speedtest();
                if (s_stop_req) break;
                continue;
            }
            idle_net_poll();
            if (s_stop_req) break;
            if (s_ssl_up && now - s_last_http_us > 45000000LL) {
                ESP_LOGI(TAG, "TLS session idle; resetting DTU in background");
                tls_close();
                s_reconnect_req = true;
                set_state(ML307C_CONNECTING);
                continue;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        /* Not online: service raw AT jobs, fail HTTP jobs, fail pending tests. */
        job_t *jp = NULL;
        if (xQueueReceive(s_job_q, &jp, 0) == pdTRUE && jp) {
            if (jp->type == JOB_AT) process_job(jp);
            else {
                jp->result = -1;
                jp->status = 0;
                jp->total = 0;
                jp->done = true;
                if (jp->waiter) xTaskNotifyGive(jp->waiter);
            }
            continue;
        }
        if (s_speedtest_pending) {
            s_speedtest_pending = false;
            s_speedtest_running = true;
            res_update_running(true);
            finish_speedtest(false, "4G OFFLINE", 0, 0, 0, 0, 0, 0, 0, 0);
            continue;
        }

        if (s_state == ML307C_OFF) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (s_state == ML307C_OFFLINE || s_state == ML307C_NO_MODULE) {
            if (now >= s_next_retry_us) {
                s_retry++;
                bool ok = connect_full();
                if (s_stop_req) break;
                if (!ok) {
                    int shift = s_retry > 3 ? 3 : s_retry - 1;
                    int64_t backoff = ((int64_t)10 << (shift < 0 ? 0 : shift)) * 1000000LL;
                    if (backoff > 40000000LL) backoff = 40000000LL;
                    s_next_retry_us = now_us() + backoff;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        /* CONNECTING / PROBING / CONFIGURING only happen inside
         * connect_full()/reconnect_reset(); if we ever idle here, retry. */
        set_state(ML307C_OFFLINE);
        s_next_retry_us = now;
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    /* ---- suspend cleanup: stop TLS/DTU, fail pending jobs, signal caller ---- */
    tls_close();
    if (s_speedtest_running || s_speedtest_pending) {
        s_speedtest_pending = false;
        finish_speedtest(false, "4G OFF", 0, 0, 0, 0, 0, 0, 0, 0);
    }
    s_speedtest_running = false;
    if (s_uart_ready) {
        if (ec_is_module()) {
            /* EC801E: leave transparent mode (+++ needs >=1 s silence around
             * it), then best-effort AT+QICLOSE=0. No ML307C DTU/QPOWD cmds. */
            if (s_ec_data_mode) {
                vTaskDelay(pdMS_TO_TICKS(1100));
                uart_flush_input(UART_4G);
                uart_write_bytes(UART_4G, "+++", 3);
                vTaskDelay(pdMS_TO_TICKS(1150));
                uart_flush_input(UART_4G);
                s_ec_data_mode = false;
            }
            const char *cl = "AT+QICLOSE=0\r\n";
            uart_write_bytes(UART_4G, cl, strlen(cl));
            vTaskDelay(pdMS_TO_TICKS(150));
            uart_flush_input(UART_4G);
        } else {
            /* Best-effort DTU shutdown so the module stops carrying the socket.
             * Hardware EN is NC and BAT is wired directly, so this cannot remove
             * the module's own idle/registration current. */
            const char *off = "AT+DTUTASK=1,0,\"SOCK\"\r\n";
            uart_flush_input(UART_4G);
            uart_write_bytes(UART_4G, off, strlen(off));
            vTaskDelay(pdMS_TO_TICKS(120));
            uart_flush_input(UART_4G);
        }
    }
    job_t *jp = NULL;
    while (s_job_q && xQueueReceive(s_job_q, &jp, 0) == pdTRUE && jp) {
        jp->cancel = true;
        jp->result = -1;
        jp->status = 0;
        jp->total = 0;
        __sync_synchronize();
        jp->done = true;
        __sync_synchronize();
        if (jp->waiter) xTaskNotifyGive(jp->waiter);
    }
    s_online = false;
    s_at_ok = false;
    s_csq = -1;
    s_reconnect_req = false;
    s_state = ML307C_OFF;
    s_module = ML307C_MOD_UNKNOWN;
    s_ec_data_mode = false;
    set_info_str(s_model, sizeof s_model, "-");
    set_info_str(s_dtu, sizeof s_dtu, "-");
    set_info_str(s_link, sizeof s_link, "-");
    set_info_str(s_ip, sizeof s_ip, "-");
    set_err("");
    ESP_LOGI(TAG, "worker stopped for power save");
    s_task_exit = true;
    __sync_synchronize();
    vTaskSuspend(NULL);
    vTaskDelete(NULL);
}

/* ---------------- public API ---------------- */

void ml307c_start(void) {
    if (s_started) return;
    if (!s_info_mtx) s_info_mtx = xSemaphoreCreateMutex();
    if (!s_res_mtx) s_res_mtx = xSemaphoreCreateMutex();
    if (!s_job_q) s_job_q = xQueueCreate(4, sizeof(job_t *));
    if (!s_life_mtx) s_life_mtx = xSemaphoreCreateMutex();
    if (!s_job_q || !s_info_mtx || !s_res_mtx || !s_life_mtx) {
        ESP_LOGE(TAG, "sync alloc failed");
        return;
    }
    s_suspending = false;
    s_stop_req = false;
    s_task_exit = false;
    s_task_psram = false;
    s_reconnect_req = false;
    s_speedtest_running = false;
    s_speedtest_pending = false;
    s_retry = 0;
    s_next_retry_us = 0;
    s_last_http_us = 0;
    s_last_idle_poll_us = 0;
    s_online = false;
    s_at_ok = false;
    s_csq = -1;
    s_state = ML307C_OFF;
    s_module = ML307C_MOD_UNKNOWN;
    s_ec_data_mode = false;
    set_info_str(s_model, sizeof s_model, "-");
    set_info_str(s_dtu, sizeof s_dtu, "-");
    set_info_str(s_link, sizeof s_link, "-");
    set_info_str(s_ip, sizeof s_ip, "-");
    set_err("");
    if (!uart_setup_once()) {
        set_state(ML307C_NO_MODULE);
        set_err("uart init failed");
        return;
    }
    set_state(ML307C_PROBING);
    BaseType_t ok = xTaskCreateWithCaps(ml307c_task, "ml307c", ML307_TASK_STACK,
                                        NULL, 3, &s_task,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok == pdPASS) {
        s_task_psram = true;
    } else {
        ESP_LOGE(TAG, "worker create failed (PSRAM stack)");
        /* fall back to internal stack only if PSRAM stack is unavailable */
        ok = xTaskCreatePinnedToCore(ml307c_task, "ml307c", 12288, NULL, 3, &s_task, tskNO_AFFINITY);
        if (ok != pdPASS) {
            ESP_LOGE(TAG, "worker create failed (fallback)");
            set_state(ML307C_NO_MODULE);
            set_err("task create failed");
            s_task = NULL;
            s_task_psram = false;
            return;
        }
        s_task_psram = false;
    }
    s_started = true;
}

bool ml307c_suspend(void) {
    if (!s_started) {
        s_online = false;
        s_at_ok = false;
        s_csq = -1;
        s_state = ML307C_OFF;
        return true;
    }
    if (s_life_mtx) xSemaphoreTake(s_life_mtx, portMAX_DELAY);
    s_suspending = true;
    s_stop_req = true;
    s_speedtest_pending = false;
    if (s_life_mtx) xSemaphoreGive(s_life_mtx);
    if (s_task) xTaskNotifyGive(s_task);

    /* EC801E needs ~2.5 s to leave transparent mode (+++ timing) + QICLOSE. */
    int64_t deadline = now_us() + 6000000LL;
    while (s_task && !s_task_exit && now_us() < deadline)
        vTaskDelay(pdMS_TO_TICKS(5));
    if (s_task && !s_task_exit) {
        ESP_LOGW(TAG, "suspend timeout waiting for worker");
        return false;
    }
    int64_t t1 = now_us() + 100000LL;
    while (s_task && eTaskGetState(s_task) != eSuspended && now_us() < t1)
        vTaskDelay(pdMS_TO_TICKS(1));
    if (s_task) {
        if (s_task_psram) vTaskDeleteWithCaps(s_task);
        else vTaskDelete(s_task);
        s_task = NULL;
        s_task_psram = false;
    }
    if (s_job_q) {
        job_t *jp = NULL;
        while (xQueueReceive(s_job_q, &jp, 0) == pdTRUE && jp) {
            jp->cancel = true;
            jp->result = -1;
            jp->status = 0;
            jp->total = 0;
            __sync_synchronize();
            jp->done = true;
            __sync_synchronize();
            if (jp->waiter) xTaskNotifyGive(jp->waiter);
        }
    }
    if (s_uart_ready || uart_is_driver_installed(UART_4G)) {
        uart_driver_delete(UART_4G);
    }
    s_uart_ready = false;
    if (s_life_mtx) xSemaphoreTake(s_life_mtx, portMAX_DELAY);
    s_started = false;
    s_suspending = false;
    s_stop_req = false;
    s_task_exit = false;
    s_online = false;
    s_at_ok = false;
    s_csq = -1;
    s_reconnect_req = false;
    s_speedtest_running = false;
    s_speedtest_pending = false;
    s_state = ML307C_OFF;
    s_module = ML307C_MOD_UNKNOWN;
    s_ec_data_mode = false;
    if (s_life_mtx) xSemaphoreGive(s_life_mtx);
    set_info_str(s_model, sizeof s_model, "-");
    set_info_str(s_dtu, sizeof s_dtu, "-");
    set_info_str(s_link, sizeof s_link, "-");
    set_info_str(s_ip, sizeof s_ip, "-");
    set_err("");
    ESP_LOGI(TAG, "suspended: worker stopped, UART released (module EN=NC/BAT direct)");
    return true;
}

ml307c_state_t ml307c_state(void) { return (ml307c_state_t)s_state; }
const char *ml307c_module_name(int module) {
    switch (module) {
    case ML307C_MOD_ML307C: return "ML307C";
    case ML307C_MOD_EC801E: return "EC801E";
    default: return "unknown";
    }
}
const char *ml307c_model(void) {
    static char m[24];
    if (!s_info_mtx) {
        snprintf(m, sizeof m, "%s", "-");
        return m;
    }
    if (xSemaphoreTake(s_info_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        snprintf(m, sizeof m, "%s", s_model);
        xSemaphoreGive(s_info_mtx);
    } else {
        snprintf(m, sizeof m, "%s", "-");
    }
    return m;
}
bool ml307c_online(void) { return s_online; }
int ml307c_csq(void) { return s_csq; }
int ml307c_baud(void) { return s_baud; }

const char *ml307c_state_name(ml307c_state_t st) {
    switch (st) {
    case ML307C_OFF: return "OFF";
    case ML307C_PROBING: return "PROBING";
    case ML307C_CONFIGURING: return "CONFIGURING";
    case ML307C_CONNECTING: return "CONNECTING";
    case ML307C_ONLINE: return "ONLINE";
    case ML307C_OFFLINE: return "OFFLINE";
    case ML307C_NO_MODULE: return "NO_MODULE";
    default: return "?";
    }
}

void ml307c_get_status(ml307c_status_t *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->state = (ml307c_state_t)s_state;
    out->online = s_online;
    out->at_ok = s_at_ok;
    out->csq = s_csq;
    out->baud = s_baud;
    out->module = s_module;
    if (s_info_mtx && xSemaphoreTake(s_info_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        snprintf(out->model, sizeof out->model, "%s", s_model);
        snprintf(out->dtu, sizeof out->dtu, "%s", s_dtu);
        snprintf(out->link, sizeof out->link, "%s", s_link);
        snprintf(out->ip, sizeof out->ip, "%s", s_ip);
        snprintf(out->err, sizeof out->err, "%s", s_err);
        xSemaphoreGive(s_info_mtx);
    } else {
        snprintf(out->model, sizeof out->model, "%s", "-");
        snprintf(out->dtu, sizeof out->dtu, "-");
        snprintf(out->link, sizeof out->link, "-");
        snprintf(out->ip, sizeof out->ip, "-");
    }
}

void ml307c_status_text(char *out, int cap) {
    if (!out || cap <= 0) return;
    ml307c_status_t st;
    ml307c_get_status(&st);
    snprintf(out, (size_t)cap,
             "state=%s online=%d csq=%d baud=%d model=%s mod=%s AT=%s DTU=%s link=%s ip=%s err=%s",
             ml307c_state_name(st.state), st.online ? 1 : 0, st.csq, st.baud,
             st.model, ml307c_module_name(st.module),
             st.at_ok ? "ok" : "-", st.dtu, st.link, st.ip, st.err[0] ? st.err : "-");
}

static int submit_job(job_t *job, int timeout_ms, int extra_wait_ms) {
    if (!job) return -1;
    if (s_life_mtx) xSemaphoreTake(s_life_mtx, portMAX_DELAY);
    if (!s_job_q || !s_started || s_suspending || s_stop_req) {
        if (s_life_mtx) xSemaphoreGive(s_life_mtx);
        return -1;
    }
    job->cancel = false;
    job->done = false;
    job->result = -1;
    job->status = 0;
    job->total = 0;
    job->waiter = xTaskGetCurrentTaskHandle();
    ulTaskNotifyTake(pdTRUE, 0);
    __sync_synchronize();
    if (xQueueSend(s_job_q, &job, pdMS_TO_TICKS(1500)) != pdTRUE) {
        if (s_life_mtx) xSemaphoreGive(s_life_mtx);
        return -1;
    }
    if (s_life_mtx) xSemaphoreGive(s_life_mtx);
    int64_t deadline = now_us() + (int64_t)(timeout_ms + extra_wait_ms) * 1000;
    bool canceled = false;
    for (;;) {
        if (job->done) break;
        int64_t now = now_us();
        if (!canceled && now >= deadline) {
            job->cancel = true;
            canceled = true;
            deadline = now + 5000000LL;
            continue;
        }
        if (canceled && now >= deadline) {
            /* Keep waiting until the worker clears this caller-owned job so
             * no dangling stack pointer can remain in the queue. */
            ESP_LOGW(TAG, "job cancel slow (type=%d), waiting for worker", job->type);
        }
        int ms = 100;
        if (!canceled) {
            int64_t rem = deadline - now;
            if (rem < 100000) ms = (int)(rem / 1000 + 1);
        }
        if (ms < 1) ms = 1;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms));
    }
    __sync_synchronize();
    return job->done ? 0 : -1;
}

int ml307c_http_request_ex(const char *method, const char *path,
                           const char *extra_headers,
                           const char *body, int body_len,
                           char *out, int out_cap, int *status_code,
                           int *out_total, int timeout_ms,
                           int64_t *date_epoch) {
    if (status_code) *status_code = 0;
    if (out_total) *out_total = 0;
    if (date_epoch) *date_epoch = 0;
    if (!s_online || !s_started || s_suspending || !path) return -1;
    if (s_speedtest_running) return -1;   /* speedtest owns the TLS session */
    job_t job;
    memset(&job, 0, sizeof job);
    job.type = JOB_HTTP;
    job.method = method ? method : "GET";
    job.path = path;
    job.extra_headers = extra_headers;
    job.body = body;
    job.body_len = body_len;
    job.out = out;
    job.out_cap = out_cap;
    job.status_code = status_code;
    job.out_total = out_total;
    job.date_epoch = date_epoch;
    job.timeout_ms = timeout_ms > 0 ? timeout_ms : 12000;
    int rc = submit_job(&job, job.timeout_ms, 4000);
    if (rc != 0) return -1;
    if (status_code) *status_code = job.status;
    if (out_total) *out_total = job.total;
    return job.result;
}

int ml307c_http_request(const char *method, const char *path,
                        const char *body, int body_len,
                        char *out, int out_cap, int *status_code,
                        int *out_total, int timeout_ms) {
    return ml307c_http_request_ex(method, path, NULL, body, body_len,
                                  out, out_cap, status_code, out_total, timeout_ms,
                                  NULL);
}

int ml307c_debug_at(const char *cmd, char *out, int cap, int timeout_ms) {
    if (!s_uart_ready || !s_started || s_suspending) {
        if (out && cap > 0) snprintf(out, (size_t)cap, "4G OFF");
        return -1;
    }
    if (!cmd || !*cmd) cmd = "AT";
    /* Refuse sensitive identity/SIM queries so they can never end up in logs. */
    char up[96];
    int n = 0;
    for (; cmd[n] && n < (int)sizeof(up) - 1; n++)
        up[n] = (char)toupper((unsigned char)cmd[n]);
    up[n] = 0;
    if (strstr(up, "IMEI") || strstr(up, "ICCID") || strstr(up, "IMSI") ||
        strstr(up, "SIMINFO") || strstr(up, "QCCID") || strstr(up, "CGSN")) {
        if (out && cap > 0) snprintf(out, (size_t)cap, "blocked: sensitive identity/SIM command");
        return -1;
    }
    if (s_speedtest_running) {
        if (out && cap > 0) snprintf(out, (size_t)cap, "busy: 4G speed test running");
        return -1;
    }
    job_t job;
    memset(&job, 0, sizeof job);
    job.type = JOB_AT;
    snprintf(job.at_cmd, sizeof job.at_cmd, "%s", cmd);
    job.at_out = out;
    job.at_cap = cap;
    job.timeout_ms = timeout_ms > 0 ? timeout_ms : 3000;
    job.out = out;
    job.out_cap = cap;
    int rc = submit_job(&job, job.timeout_ms, 3000);
    return rc == 0 ? job.result : -1;
}

bool ml307c_speedtest_start(void) {
    if (!s_online || !s_started || s_suspending) return false;
    if (s_speedtest_running || s_speedtest_pending) return false;
    s_speedtest_pending = true;
    s_speedtest_running = true;
    if (s_res_mtx && xSemaphoreTake(s_res_mtx, portMAX_DELAY) == pdTRUE) {
        s_res.running = true;
        xSemaphoreGive(s_res_mtx);
    }
    if (s_task) xTaskNotifyGive(s_task);
    return true;
}

bool ml307c_speedtest_running(void) { return s_speedtest_running; }

bool ml307c_speedtest_get(ml307c_speedtest_t *out) {
    if (!out) return false;
    if (!s_res_mtx) { memset(out, 0, sizeof *out); return false; }
    xSemaphoreTake(s_res_mtx, portMAX_DELAY);
    *out = s_res;
    xSemaphoreGive(s_res_mtx);
    return true;
}

void ml307c_request_reconnect(void) {
    if (!s_started || s_suspending) return;
    s_reconnect_req = true;
    if (s_task) xTaskNotifyGive(s_task);
}
