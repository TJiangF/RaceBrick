/* ML307C (4G Cat.1) driver over UART0 (RaceBrick 6.0: ESP TX=IO43, RX=IO44).
 *
 * One background FreeRTOS task owns UART0 exclusively (RX 16 KiB, TX 4 KiB),
 * probes the module baud rate, configures APN/UART queue/DTU and keeps the
 * DTU link up. Public HTTP requests are executed by that task through mbedtls
 * over the DTU UART pipe, so the UI/main loop never blocks on AT/TLS and only
 * one TLS session/UART owner exists.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ML307C_OFF = 0,       /* driver stopped / not started */
    ML307C_PROBING,       /* scanning UART baud / AT probe */
    ML307C_CONFIGURING,   /* APN / UARTQUE / DTU configuration + reset wait */
    ML307C_CONNECTING,    /* reset done, waiting for DTU 1,1 / ISLINK */
    ML307C_ONLINE,        /* DTU linked and ready for TLS */
    ML307C_OFFLINE,       /* module answered but no data link */
    ML307C_NO_MODULE,     /* no AT response on any baud */
} ml307c_state_t;

/* Detected 4G module kind (auto-probed after AT OK at boot). */
typedef enum {
    ML307C_MOD_UNKNOWN = 0,
    ML307C_MOD_ML307C,    /* ML307C: AT+APN / UARTQUE / DTU transparent link */
    ML307C_MOD_EC801E,    /* Quectel EC801E-CN (LTE Standard E): QICSGP/QIACT/QIOPEN */
} ml307c_module_t;

typedef struct {
    ml307c_state_t state;
    bool online;
    bool at_ok;
    int csq;              /* -1 unknown, 0..31 RSSI code */
    int baud;
    int module;           /* ml307c_module_t */
    char model[24];       /* detected model, e.g. "ML307C" / "EC801E" */
    char dtu[24];         /* last DTUSTATE summary, e.g. "1,1" (EC: "PDP") */
    char link[32];        /* last ISLINK summary (EC: "racebrick:443") */
    char ip[40];          /* IPv4 if reported by the module, else "-" */
    char err[48];         /* last recoverable error summary */
} ml307c_status_t;

typedef struct {
    bool valid;
    bool running;
    bool ok;
    int health_status, health_ms, health_ttfb_ms;
    int nav_status, nav_bytes, nav_ttfb_ms, nav_total_ms;
    int nav_kbps10;       /* download KB/s * 10 (transfer phase, after TTFB) */
    int csq;
    char msg[64];
    uint32_t seq;
} ml307c_speedtest_t;

/* Install UART0 once and start the background worker (non-blocking). */
void ml307c_start(void);
/* Stop worker/AT/TLS/DTU and release UART0 for power save; NVS/APN config on
 * the module is preserved. ml307c_start() resumes from scratch. */
bool ml307c_suspend(void);
bool ml307c_uart_ready(void);

ml307c_state_t ml307c_state(void);
const char *ml307c_state_name(ml307c_state_t st);
const char *ml307c_module_name(int module);
const char *ml307c_model(void);
bool ml307c_online(void);
int  ml307c_csq(void);
int  ml307c_baud(void);
void ml307c_get_status(ml307c_status_t *out);
void ml307c_status_text(char *out, int cap);

/* Generic HTTPS request over ML307C DTU TLS (host racebrick.tfworks.cn).
 * Serialized through the worker task/unique TLS session.
 * Returns 0 when a complete HTTP response was received (check *status_code),
 * -1 on transport/TLS/timeout/offline error. Body is copied up to out_cap
 * bytes; *out_total (optional) receives the full body byte count. */
int ml307c_http_request(const char *method, const char *path,
                        const char *body, int body_len,
                        char *out, int out_cap, int *status_code,
                        int *out_total, int timeout_ms);

/* Same as ml307c_http_request() plus optional extra request headers
 * (e.g. "X-Device-Secret: ...\r\n"; every line must end with CRLF). The
 * header text is never logged. */
int ml307c_http_request_ex(const char *method, const char *path,
                           const char *extra_headers,
                           const char *body, int body_len,
                           char *out, int out_cap, int *status_code,
                           int *out_total, int timeout_ms,
                           int64_t *date_epoch);

/* Settings 4G speed test (runs on the ML307C worker task). start() is
 * non-blocking and returns false if offline or a test is already running. */
bool ml307c_speedtest_start(void);
bool ml307c_speedtest_running(void);
bool ml307c_speedtest_get(ml307c_speedtest_t *out);

/* Request a clean DTU/TLS reset in the background (e.g. after network switch). */
void ml307c_request_reconnect(void);

/* Raw AT for debug console (serialized with TLS job; blocks caller until done).
 * Returns response length >=0, or -1 on error/offline/cancel; output is capped
 * and null-terminated. Sensitive identity commands are rejected. */
int ml307c_debug_at(const char *cmd, char *out, int cap, int timeout_ms);

#ifdef __cplusplus
}
#endif
