/* Phone-assisted WiFi provisioning: the ESP32 starts a SoftAP and a tiny web
 * page. Connect the phone to the AP, open http://192.168.4.1, enter the home
 * WiFi SSID/password; it is saved to NVS and the STA connects. */
#pragma once
#include <stdbool.h>

void netcfg_start_ap(void);      /* idempotent: start AP + web server */
bool netcfg_power_off(void);     /* stop STA+AP+HTTP+scan, keep NVS creds */
bool netcfg_power_on(void);      /* resume AP(+STA) after netcfg_power_off() */
bool netcfg_has_creds(void);     /* saved home-WiFi credentials present */
bool netcfg_running(void);
bool netcfg_connected(void);
const char *netcfg_ip(void);
const char *netcfg_ap_ssid(void);
const char *netcfg_sta_ssid(void);
bool netcfg_wifi_desired(void);
void netcfg_status(char *buf, int cap);
void netcfg_poll(void);          /* non-blocking STA retry/timeout pump (main loop) */

/* Phone/BLE WiFi provisioning helpers. All scan/connect calls are from the
 * main task; the BLE bridge queues commands to avoid running WiFi work inside
 * the NimBLE GATT callback. */
#define NETCFG_SAVED_MAX 8
int  netcfg_wifi_scan(void);       /* blocking; returns AP count */
int  netcfg_wifi_scan_count(void);
bool netcfg_wifi_scan_get(int idx, char *ssid, int cap, int *rssi, int *auth);
int  netcfg_wifi_saved_count(void);
bool netcfg_wifi_saved_get(int idx, char *ssid, int cap);
bool netcfg_wifi_connect(const char *ssid, const char *pass);
bool netcfg_wifi_saved_has(const char *ssid);
bool netcfg_wifi_connect_saved(const char *ssid);
bool netcfg_wifi_forget(const char *ssid);
bool netcfg_wifi_stop(void);     /* stop STA (SoftAP stays up); credentials remain */
/* Disable/enable WiFi modem sleep for low-latency frame fetch (nav screen). */
void netcfg_set_low_latency(bool on);
void netcfg_transfer_begin(void);
void netcfg_transfer_end(void);
bool netcfg_transfer_active(void);

/* Remote commands from the phone, polled by the main loop:
 * 1 = HOME, 2 = PERFORMANCE, 3 = START RACE, 4 = GPS DEBUG, 5 = NAV, 0 = none. */
int  netcfg_take_cmd(void);

/* Debug: jump to any screen id (see scid_t). Returns -1 when none pending. */
int  netcfg_take_goto(int *enter);

/* Debug: inject a short button press for bench automation.
 * Returns 0=none, 1=UP, 2=DOWN, 3=PUSH, 4=BACK. */
int  netcfg_take_key(void);

bool netcfg_dbg_first_csv_row(int slot, char *line, int cap);
