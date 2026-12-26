#include "battery.h"
#include "adc1.h"
#include "audio.h"
#include "config.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "batt";

#define VBAT_EN_GPIO  PIN_VBAT_EN     /* GPIO47: HIGH = divider connected */
#define VBAT_ADC_CH   ADC_CHANNEL_1   /* GPIO2 = ADC1_CH1 on ESP32-S3 (6.0) */
#define VBAT_ATTEN    ADC_ATTEN_DB_12 /* ~0..3.3V full scale */

static bool s_ok = false;
static bool s_use_audio = false;
static int  s_mv = 0;
static int64_t s_last = 0;
static int64_t s_win_t0 = 0;
static int  s_win_phase = 0;

void battery_init(void) {
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << VBAT_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(VBAT_EN_GPIO, 0);   /* normally low */
    s_use_audio = audio_ready();
    if (!s_use_audio) {
        s_ok = board_adc1_config_channel(VBAT_ADC_CH, VBAT_ATTEN);
        ESP_LOGI(TAG, "battery sense ready (GPIO%d ADC1_CH1 oneshot, %s)",
                 PIN_VBAT_ADC, s_ok ? "ok" : "FAILED");
    } else {
        s_ok = true;
        ESP_LOGI(TAG, "battery sense ready (GPIO%d ADC1_CH1 audio stream)",
                 PIN_VBAT_ADC);
    }
}

void battery_update(void) {
    if (!s_ok) return;
    int64_t now = esp_timer_get_time();
    if (s_use_audio) {
        /* Non-blocking window: enable divider and arm a sample-counted
         * capture. The audio worker skips 32 ms (divider settle + any stale
         * DMA backlog) then averages 12 ms of VBAT samples. We poll back after
         * 80 ms to close the window/disconnect, so the main loop never waits
         * for the ADC and heavy UI frames cannot produce stale readings. */
        if (s_win_phase == 0) {
            if (now - s_last < 1000000) return;
            s_last = now;
            s_win_t0 = now;
            gpio_set_level(VBAT_EN_GPIO, 1);
            audio_bat_window_start(now);
            s_win_phase = 1;
            return;
        }
        if (now - s_win_t0 < 80000) return;
        int raw = 0;
        int n = audio_bat_window_end(&raw);
        gpio_set_level(VBAT_EN_GPIO, 0);
        s_win_phase = 0;
        if (n < 64) return;   /* incomplete / stale window: keep old value */
        int mv = 0;
        if (!board_adc1_raw_to_mv(VBAT_ATTEN, raw, &mv)) mv = raw * 3300 / 4095;
        s_mv = mv * 2;
        ESP_LOGI(TAG, "VBAT %d mV (raw=%d, pin=%d mV, n=%d audio)",
                 s_mv, raw, mv, n);
        return;
    }

    if (now - s_last < 1000000) return;   /* ~1 Hz */
    s_last = now;

    gpio_set_level(VBAT_EN_GPIO, 1);      /* connect divider */
    vTaskDelay(pdMS_TO_TICKS(5));         /* let it settle */
    int sum = 0, n = 0;
    for (int i = 0; i < 16; i++) {
        int raw = 0;
        if (board_adc1_read_raw(VBAT_ADC_CH, &raw)) { sum += raw; n++; }
    }
    gpio_set_level(VBAT_EN_GPIO, 0);      /* back to low */

    if (!n) return;
    int raw = sum / n;
    int mv = 0;
    if (!board_adc1_raw_to_mv(VBAT_ATTEN, raw, &mv)) mv = raw * 3300 / 4095;
    s_mv = mv * 2;                        /* divider 1:2 -> real battery voltage */
    ESP_LOGI(TAG, "VBAT %d mV (raw=%d, pin=%d mV)", s_mv, raw, mv);
}

int battery_mv(void) { return s_mv; }
