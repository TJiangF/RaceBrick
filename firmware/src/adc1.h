/* Shared ADC1 unit (ESP32-S3) used by battery (GPIO2 / ADC1_CH1) and mic
 * (GPIO1 / ADC1_CH0). Only one adc_oneshot_new_unit(ADC_UNIT_1) handle may
 * exist, so all ADC1 users go through this module. */
#pragma once
#include <stdbool.h>
#include "esp_adc/adc_oneshot.h"

adc_oneshot_unit_handle_t board_adc1_get(void);
bool board_adc1_config_channel(adc_channel_t ch, adc_atten_t atten);
bool board_adc1_read_raw(adc_channel_t ch, int *raw);
bool board_adc1_raw_to_mv(adc_atten_t atten, int raw, int *mv);
