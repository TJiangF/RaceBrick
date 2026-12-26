#include <stdlib.h>
#include <sys/cdefs.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_commands.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_compiler.h"

#include "panel_st7796.h"

#define ST7796_CMD_EXT_LOCK_A 0xF0
#define ST7796_CMD_GATE_CTRL  0xB4
#define ST7796_CMD_GATE_VOLT  0xB7
#define ST7796_CMD_PWR_CTRL3  0xB9
#define ST7796_CMD_PWR_CTRL1  0xC0
#define ST7796_CMD_PWR_CTRL2  0xC1
#define ST7796_CMD_PWR_CTRL4  0xC2
#define ST7796_CMD_VCOM       0xC5
#define ST7796_CMD_TIMING_A   0xE8
#define ST7796_CMD_GAMMA_POS  0xE0
#define ST7796_CMD_GAMMA_NEG  0xE1

static const char *TAG = "lcd_panel.st7796";

/* Gamma curve tuning for the high-brightness TK035F9629 IPS panel:
 * the vendor init (POS D0 04 08 09 08 15 2F 42 46 28 15 16 29 2D /
 * NEG D0 04 09 09 08 15 2E 46 46 28 15 15 29 2D) looks slightly lifted in
 * the shadows. Lower the low-gray taps (V1/V2/V4/V6/V13) slightly and raise
 * the mid/high taps (V20/V36/V43/V50/V57/V59/V61/V62) for deeper blacks and
 * firmer contrast (V27 mostly unchanged). Keep positive/negative nearly
 * symmetric to avoid tint.
 * Runtime tuning/restore: dbgcon `lcdgamma ...` (see dbgcon.c). */
const uint8_t ST7796_GAMMA_POS[14] = {
    0xD0, 0x03, 0x06, 0x07, 0x06, 0x14, 0x32,
    0x52, 0x4B, 0x29, 0x17, 0x18, 0x2C, 0x30,
};
const uint8_t ST7796_GAMMA_NEG[14] = {
    0xD0, 0x03, 0x07, 0x07, 0x06, 0x14, 0x31,
    0x53, 0x4B, 0x29, 0x17, 0x18, 0x2C, 0x30,
};

static esp_err_t panel_st7796_del(esp_lcd_panel_t *panel);
static esp_err_t panel_st7796_reset(esp_lcd_panel_t *panel);
static esp_err_t panel_st7796_init(esp_lcd_panel_t *panel);
static esp_err_t panel_st7796_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end,
                                          const void *color_data);
static esp_err_t panel_st7796_invert_color(esp_lcd_panel_t *panel, bool invert_color_data);
static esp_err_t panel_st7796_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y);
static esp_err_t panel_st7796_swap_xy(esp_lcd_panel_t *panel, bool swap_axes);
static esp_err_t panel_st7796_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap);
static esp_err_t panel_st7796_disp_on_off(esp_lcd_panel_t *panel, bool on_off);
static esp_err_t panel_st7796_sleep(esp_lcd_panel_t *panel, bool sleep);

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    gpio_num_t reset_gpio_num;
    bool reset_level;
    int x_gap;
    int y_gap;
    uint8_t fb_bits_per_pixel;
    uint8_t madctl_val;
    uint8_t colmod_val;
} st7796_panel_t;

static esp_err_t st7796_tx(esp_lcd_panel_io_handle_t io, int cmd, const void *param, size_t param_size)
{
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, cmd, param, param_size), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t st7796_module_init(esp_lcd_panel_io_handle_t io)
{
    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_SLPOUT, NULL, 0), TAG, "sleep out failed");
    vTaskDelay(pdMS_TO_TICKS(120));

    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_MADCTL, (uint8_t[]){0x48}, 1), TAG, "madctl failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_COLMOD, (uint8_t[]){0x77}, 1), TAG, "colmod failed");

    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0xC3}, 1), TAG, "unlock 1 failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x96}, 1), TAG, "unlock 2 failed");

    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_GATE_CTRL, (uint8_t[]){0x01}, 1), TAG, "gate ctrl failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_GATE_VOLT, (uint8_t[]){0xC6}, 1), TAG, "gate volt failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_PWR_CTRL3, (uint8_t[]){0x02}, 1), TAG, "pwr ctrl3 failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_PWR_CTRL1, (uint8_t[]){0xF0, 0x65}, 2), TAG, "pwr ctrl1 failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_PWR_CTRL2, (uint8_t[]){0x15}, 1), TAG, "pwr ctrl2 failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_PWR_CTRL4, (uint8_t[]){0xAF}, 1), TAG, "pwr ctrl4 failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_VCOM, (uint8_t[]){0x22}, 1), TAG, "vcom failed");

    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_TIMING_A,
                                  (uint8_t[]){0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33}, 8),
                        TAG, "timing failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_GAMMA_POS, ST7796_GAMMA_POS, 14),
                        TAG, "gamma pos failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_GAMMA_NEG, ST7796_GAMMA_NEG, 14),
                        TAG, "gamma neg failed");

    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x3C}, 1), TAG, "lock 1 failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x69}, 1), TAG, "lock 2 failed");
    vTaskDelay(pdMS_TO_TICKS(1));

    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_DISPON, NULL, 0), TAG, "display on failed");
    vTaskDelay(pdMS_TO_TICKS(20));
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_st7796(const esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *panel_dev_config,
                                   esp_lcd_panel_handle_t *ret_panel)
{
    esp_err_t ret = ESP_OK;
    st7796_panel_t *st7796 = NULL;
    ESP_GOTO_ON_FALSE(io && panel_dev_config && ret_panel, ESP_ERR_INVALID_ARG, err, TAG, "invalid argument");
    ESP_COMPILER_DIAGNOSTIC_PUSH_IGNORE("-Wanalyzer-malloc-leak")
    st7796 = calloc(1, sizeof(st7796_panel_t));
    ESP_GOTO_ON_FALSE(st7796, ESP_ERR_NO_MEM, err, TAG, "no mem for st7796 panel");

    if (panel_dev_config->reset_gpio_num >= 0) {
        gpio_config_t io_conf = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << panel_dev_config->reset_gpio_num,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&io_conf), err, TAG, "configure GPIO for RST line failed");
    }

    switch (panel_dev_config->rgb_ele_order) {
    case LCD_RGB_ELEMENT_ORDER_RGB:
        st7796->madctl_val = 0;
        break;
    case LCD_RGB_ELEMENT_ORDER_BGR:
        st7796->madctl_val = LCD_CMD_BGR_BIT;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported RGB element order");
        break;
    }

    uint8_t fb_bits_per_pixel = 0;
    switch (panel_dev_config->bits_per_pixel) {
    case 16:
        st7796->colmod_val = 0x55;
        fb_bits_per_pixel = 16;
        break;
    case 18:
        st7796->colmod_val = 0x66;
        fb_bits_per_pixel = 24;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported pixel width");
        break;
    }

    st7796->io = io;
    st7796->fb_bits_per_pixel = fb_bits_per_pixel;
    st7796->reset_gpio_num = panel_dev_config->reset_gpio_num;
    st7796->reset_level = panel_dev_config->flags.reset_active_high;
    st7796->base.del = panel_st7796_del;
    st7796->base.reset = panel_st7796_reset;
    st7796->base.init = panel_st7796_init;
    st7796->base.draw_bitmap = panel_st7796_draw_bitmap;
    st7796->base.invert_color = panel_st7796_invert_color;
    st7796->base.set_gap = panel_st7796_set_gap;
    st7796->base.mirror = panel_st7796_mirror;
    st7796->base.swap_xy = panel_st7796_swap_xy;
    st7796->base.disp_on_off = panel_st7796_disp_on_off;
    st7796->base.disp_sleep = panel_st7796_sleep;
    *ret_panel = &(st7796->base);
    ESP_LOGD(TAG, "new st7796 panel @%p", st7796);

    return ESP_OK;

err:
    if (st7796) {
        if (panel_dev_config->reset_gpio_num >= 0) {
            gpio_reset_pin(panel_dev_config->reset_gpio_num);
        }
        free(st7796);
    }
    return ret;
    ESP_COMPILER_DIAGNOSTIC_POP("-Wanalyzer-malloc-leak")
}

static esp_err_t panel_st7796_del(esp_lcd_panel_t *panel)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);

    if (st7796->reset_gpio_num >= 0) {
        gpio_reset_pin(st7796->reset_gpio_num);
    }
    free(st7796);
    return ESP_OK;
}

static esp_err_t panel_st7796_reset(esp_lcd_panel_t *panel)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7796->io;

    if (st7796->reset_gpio_num >= 0) {
        gpio_set_level(st7796->reset_gpio_num, st7796->reset_level);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(st7796->reset_gpio_num, !st7796->reset_level);
        vTaskDelay(pdMS_TO_TICKS(10));
    } else {
        ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_SWRESET, NULL, 0), TAG, "sw reset failed");
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    return ESP_OK;
}

static esp_err_t panel_st7796_init(esp_lcd_panel_t *panel)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7796->io;

    ESP_RETURN_ON_ERROR(st7796_module_init(io), TAG, "module init failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_COLMOD, (uint8_t[]){st7796->colmod_val}, 1), TAG, "colmod failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_MADCTL, (uint8_t[]){st7796->madctl_val}, 1), TAG, "madctl failed");
    return ESP_OK;
}

/* Unlock the extended command set, write one command, then re-lock even if
 * the write failed (used by runtime tuning commands). */
static esp_err_t st7796_ext_tx(esp_lcd_panel_io_handle_t io, int cmd,
                               const uint8_t *param, size_t param_size)
{
    esp_err_t err = st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0xC3}, 1);
    if (err == ESP_OK) err = st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x96}, 1);
    if (err == ESP_OK) err = st7796_tx(io, cmd, param, param_size);
    st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x3C}, 1);
    st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x69}, 1);
    return err;
}

esp_err_t esp_lcd_panel_st7796_set_gamma(esp_lcd_panel_t *panel,
                                         const uint8_t pos[14],
                                         const uint8_t neg[14])
{
    ESP_RETURN_ON_FALSE(panel && pos && neg, ESP_ERR_INVALID_ARG, TAG, "invalid gamma");
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7796->io;
    esp_err_t err = st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0xC3}, 1);
    if (err == ESP_OK) err = st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x96}, 1);
    if (err == ESP_OK) err = st7796_tx(io, ST7796_CMD_GAMMA_POS, pos, 14);
    if (err == ESP_OK) err = st7796_tx(io, ST7796_CMD_GAMMA_NEG, neg, 14);
    st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x3C}, 1);
    st7796_tx(io, ST7796_CMD_EXT_LOCK_A, (uint8_t[]){0x69}, 1);
    vTaskDelay(pdMS_TO_TICKS(1));
    return err;
}

esp_err_t esp_lcd_panel_st7796_write_reg(esp_lcd_panel_t *panel, int cmd,
                                         const uint8_t *params, size_t param_size)
{
    ESP_RETURN_ON_FALSE(panel && cmd >= 0 && cmd <= 255 && param_size <= 32,
                        ESP_ERR_INVALID_ARG, TAG, "invalid reg write");
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    esp_err_t err = st7796_ext_tx(st7796->io, cmd, params, param_size);
    vTaskDelay(pdMS_TO_TICKS(1));
    return err;
}

static esp_err_t panel_st7796_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end,
                                          const void *color_data)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7796->io;

    x_start += st7796->x_gap;
    x_end += st7796->x_gap;
    y_start += st7796->y_gap;
    y_end += st7796->y_gap;

    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_CASET, (uint8_t[]){
        (x_start >> 8) & 0xFF,
        x_start & 0xFF,
        ((x_end - 1) >> 8) & 0xFF,
        (x_end - 1) & 0xFF,
    }, 4), TAG, "caset failed");
    ESP_RETURN_ON_ERROR(st7796_tx(io, LCD_CMD_RASET, (uint8_t[]){
        (y_start >> 8) & 0xFF,
        y_start & 0xFF,
        ((y_end - 1) >> 8) & 0xFF,
        (y_end - 1) & 0xFF,
    }, 4), TAG, "raset failed");

    size_t len = (size_t)(x_end - x_start) * (size_t)(y_end - y_start) * st7796->fb_bits_per_pixel / 8;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len), TAG, "io tx color failed");
    return ESP_OK;
}

static esp_err_t panel_st7796_invert_color(esp_lcd_panel_t *panel, bool invert_color_data)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    return st7796_tx(st7796->io, invert_color_data ? LCD_CMD_INVON : LCD_CMD_INVOFF, NULL, 0);
}

static esp_err_t panel_st7796_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);

    if (mirror_x) {
        st7796->madctl_val |= LCD_CMD_MX_BIT;
    } else {
        st7796->madctl_val &= ~LCD_CMD_MX_BIT;
    }
    if (mirror_y) {
        st7796->madctl_val |= LCD_CMD_MY_BIT;
    } else {
        st7796->madctl_val &= ~LCD_CMD_MY_BIT;
    }
    return st7796_tx(st7796->io, LCD_CMD_MADCTL, (uint8_t[]){st7796->madctl_val}, 1);
}

static esp_err_t panel_st7796_swap_xy(esp_lcd_panel_t *panel, bool swap_axes)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);

    if (swap_axes) {
        st7796->madctl_val |= LCD_CMD_MV_BIT;
    } else {
        st7796->madctl_val &= ~LCD_CMD_MV_BIT;
    }
    return st7796_tx(st7796->io, LCD_CMD_MADCTL, (uint8_t[]){st7796->madctl_val}, 1);
}

static esp_err_t panel_st7796_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);

    st7796->x_gap = x_gap;
    st7796->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_st7796_disp_on_off(esp_lcd_panel_t *panel, bool on_off)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    return st7796_tx(st7796->io, on_off ? LCD_CMD_DISPON : LCD_CMD_DISPOFF, NULL, 0);
}

static esp_err_t panel_st7796_sleep(esp_lcd_panel_t *panel, bool sleep)
{
    st7796_panel_t *st7796 = __containerof(panel, st7796_panel_t, base);
    ESP_RETURN_ON_ERROR(st7796_tx(st7796->io, sleep ? LCD_CMD_SLPIN : LCD_CMD_SLPOUT, NULL, 0), TAG, "sleep failed");
    vTaskDelay(pdMS_TO_TICKS(120));
    return ESP_OK;
}
