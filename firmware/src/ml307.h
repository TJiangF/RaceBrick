/* ML307C 4G module on UART0 (RaceBrick 6.0: ESP TX=GPIO43, ESP RX=GPIO44).
 * UART0 is exclusive to this driver; the debug console uses USB Serial/JTAG.
 * Minimal non-blocking/read-with-timeout transport; no AT flow lives here. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void ml307_init(void);
bool ml307_ready(void);
void ml307_set_baudrate(int baud);   /* e.g. 921600 for fast data */
int  ml307_get_baud(void);
int  ml307_write(const void *data, size_t len, uint32_t timeout_ms);
int  ml307_read(void *buf, size_t len, uint32_t timeout_ms); /* 0 = non-blocking */
void ml307_flush_input(void);
