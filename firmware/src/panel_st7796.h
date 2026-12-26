#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Default positive/negative gamma tables (14 bytes each). Also exposed so
 * dbgcon can restore them after runtime tuning. */
extern const uint8_t ST7796_GAMMA_POS[14];
extern const uint8_t ST7796_GAMMA_NEG[14];

esp_err_t esp_lcd_new_panel_st7796(const esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *panel_dev_config,
                                   esp_lcd_panel_handle_t *ret_panel);

/* Runtime tuning helpers (extended command lock is handled internally). */
esp_err_t esp_lcd_panel_st7796_set_gamma(esp_lcd_panel_t *panel,
                                         const uint8_t pos[14],
                                         const uint8_t neg[14]);
esp_err_t esp_lcd_panel_st7796_write_reg(esp_lcd_panel_t *panel, int cmd,
                                         const uint8_t *params, size_t param_size);

#ifdef __cplusplus
}
#endif
