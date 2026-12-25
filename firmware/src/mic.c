#include "mic.h"
#include "adc1.h"
#include "config.h"
#include "esp_log.h"

static const char *TAG = "mic";

#define MIC_ADC_CH    ADC_CHANNEL_0   /* GPIO1 = ADC1_CH0 on ESP32-S3 */
#define MIC_ADC_ATTEN ADC_ATTEN_DB_12 /* ~0..3.3V full scale */

static bool s_ok;

void mic_init(void) {
    s_ok = board_adc1_config_channel(MIC_ADC_CH, MIC_ADC_ATTEN);
    ESP_LOGI(TAG, "MIC_ADC GPIO%d (ADC1_CH0) %s", PIN_MIC_ADC, s_ok ? "ready" : "FAILED");
}

int mic_read_raw(int samples) {
    if (!s_ok || samples < 1) return -1;
    long sum = 0;
    int n = 0;
    for (int i = 0; i < samples; i++) {
        int raw = 0;
        if (board_adc1_read_raw(MIC_ADC_CH, &raw)) { sum += raw; n++; }
    }
    if (!n) return -1;
    return (int)(sum / n);
}

int mic_read_mv(int samples) {
    int raw = mic_read_raw(samples);
    if (raw < 0) return -1;
    int mv = 0;
    if (!board_adc1_raw_to_mv(MIC_ADC_ATTEN, raw, &mv)) return -1;
    return mv;
}
