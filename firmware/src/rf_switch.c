#include "rf_switch.h"
#include "config.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "rfsw";

static int s_level;

void rf_switch_init(void) {
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_RF_SWITCH,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    rf_switch_set(RF_SWITCH_DEFAULT);
    ESP_LOGI(TAG, "RF_SWITCH GPIO%d default=%d (%s antenna)", PIN_RF_SWITCH,
             s_level, s_level ? "external" : "internal");
}

void rf_switch_set(int level) {
    s_level = level ? 1 : 0;
    gpio_set_level(PIN_RF_SWITCH, s_level);
}

int rf_switch_get(void) {
    return s_level;
}
