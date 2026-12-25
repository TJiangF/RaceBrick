#include "adc1.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

static const char *TAG = "adc1";

#define ADC1_CH_MAX 10
static adc_oneshot_unit_handle_t s_unit = NULL;
static int s_chan_atten[ADC1_CH_MAX];   /* -1 = channel not configured */
static adc_cali_handle_t s_cali = NULL;
static int s_cali_atten = -1;
static bool s_cali_ok = false;

adc_oneshot_unit_handle_t board_adc1_get(void) {
    if (s_unit) return s_unit;
    for (int i = 0; i < ADC1_CH_MAX; i++) s_chan_atten[i] = -1;
    adc_oneshot_unit_init_cfg_t uc = { .unit_id = ADC_UNIT_1 };
    if (adc_oneshot_new_unit(&uc, &s_unit) != ESP_OK) {
        ESP_LOGE(TAG, "adc1 unit init failed");
        s_unit = NULL;
    }
    return s_unit;
}

bool board_adc1_config_channel(adc_channel_t ch, adc_atten_t atten) {
    if ((int)ch < 0 || (int)ch >= ADC1_CH_MAX) return false;
    adc_oneshot_unit_handle_t unit = board_adc1_get();
    if (!unit) return false;
    if (s_chan_atten[(int)ch] == (int)atten) return true;
    adc_oneshot_chan_cfg_t cc = { .atten = atten, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_oneshot_config_channel(unit, ch, &cc) != ESP_OK) return false;
    s_chan_atten[(int)ch] = (int)atten;
    return true;
}

bool board_adc1_read_raw(adc_channel_t ch, int *raw) {
    if (!raw) return false;
    adc_oneshot_unit_handle_t unit = board_adc1_get();
    if (!unit) return false;
    return adc_oneshot_read(unit, ch, raw) == ESP_OK;
}

static bool adc1_cali_ready(adc_atten_t atten) {
    if (s_cali && s_cali_atten == (int)atten) return s_cali_ok;
    if (s_cali) {
        adc_cali_delete_scheme_curve_fitting(s_cali);
        s_cali = NULL;
    }
    s_cali_atten = (int)atten;
    adc_cali_curve_fitting_config_t cal = {
        .unit_id = ADC_UNIT_1,
        .atten = atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    s_cali_ok = (adc_cali_create_scheme_curve_fitting(&cal, &s_cali) == ESP_OK);
    return s_cali_ok;
}

bool board_adc1_raw_to_mv(adc_atten_t atten, int raw, int *mv) {
    if (!mv) return false;
    if (adc1_cali_ready(atten)) {
        return adc_cali_raw_to_voltage(s_cali, raw, mv) == ESP_OK;
    }
    *mv = raw * 3300 / 4095;
    return true;
}
