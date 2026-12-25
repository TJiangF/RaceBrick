#include "ml307.h"
#include "config.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "ml307";

#define ML307_UART UART_NUM_0
/* Keep the UART0 driver ring buffers small: internal RAM is tight once WiFi +
 * BLE are up. The BLE controller allocates 4 KiB DMA-capable internal blocks
 * at init, so a 4 KiB UART ring buffer here starves it ("Malloc failed"). */
#define ML307_RX_BUF 1024
#define ML307_TX_BUF 0      /* 0 = FIFO blocking write, no tx ring buffer */

static bool s_ready;
static int  s_baud = PIN_ML307_BAUD;

void ml307_init(void) {
    if (s_ready) return;
    esp_err_t err = uart_driver_install(ML307_UART, ML307_RX_BUF, ML307_TX_BUF, 0, NULL, 0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "uart%d driver install failed: %s", (int)ML307_UART, esp_err_to_name(err));
        return;
    }
    uart_config_t cfg = {
        .baud_rate = s_baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    err = uart_param_config(ML307_UART, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart%d param config failed: %s", (int)ML307_UART, esp_err_to_name(err));
        return;
    }
    err = uart_set_pin(ML307_UART, PIN_ML307_TX, PIN_ML307_RX,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart%d set_pin failed: %s", (int)ML307_UART, esp_err_to_name(err));
        return;
    }
    uart_flush_input(ML307_UART);
    s_ready = true;
    ESP_LOGI(TAG, "ML307C UART%d TX=GPIO%d RX=GPIO%d @ %d 8N1",
             (int)ML307_UART, PIN_ML307_TX, PIN_ML307_RX, s_baud);
}

bool ml307_ready(void) { return s_ready; }

void ml307_set_baudrate(int baud) {
    if (baud <= 0) return;
    s_baud = baud;
    if (!s_ready) return;
    if (uart_set_baudrate(ML307_UART, baud) == ESP_OK)
        ESP_LOGI(TAG, "UART%d baudrate -> %d", (int)ML307_UART, baud);
    else
        ESP_LOGW(TAG, "UART%d baudrate %d failed", (int)ML307_UART, baud);
}

int ml307_get_baud(void) { return s_baud; }

int ml307_write(const void *data, size_t len, uint32_t timeout_ms) {
    if (!s_ready || !data || len == 0) return -1;
    int n = uart_write_bytes(ML307_UART, data, len);
    if (n > 0 && timeout_ms) {
        uart_wait_tx_done(ML307_UART, pdMS_TO_TICKS(timeout_ms));
    }
    return n;
}

int ml307_read(void *buf, size_t len, uint32_t timeout_ms) {
    if (!s_ready || !buf || len == 0) return -1;
    TickType_t ticks = timeout_ms ? pdMS_TO_TICKS(timeout_ms) : 0;
    return uart_read_bytes(ML307_UART, buf, len, ticks);
}

void ml307_flush_input(void) {
    if (s_ready) uart_flush_input(ML307_UART);
}
