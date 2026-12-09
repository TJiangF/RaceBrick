/* ST7789 SPI driver for the RaceBrick panel.
 *
 * The panel is physically 240x360 portrait; we drive it as a 360x240 landscape
 * framebuffer (see config.h). The framebuffer is RGB565 in native (little)
 * endianness and the panel is configured with LCD_RGB_DATA_ENDIAN_LITTLE so no
 * byte swapping is needed anywhere.
 */
#include "lcd.h"
#include "config.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#if defined(LCD_PANEL_ST7796)
#include "panel_st7796.h"
#endif

static const char *TAG = "lcd";

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t    s_panel;
static SemaphoreHandle_t         s_flush_done;
static uint16_t                 *s_bounce[2];   /* internal DMA strip buffers */
static int                       s_last_bytes;  /* payload bytes of the last flush */
#define BOUNCE_LINES 16

/* Band-hash delta flush: the panel only receives the 16-row bands whose
 * pixels actually changed since the previous frame. A static screen costs one
 * PSRAM read pass (~15 ms) instead of a 307 KB SPI transfer. */
#define NBANDS (LCD_H / BOUNCE_LINES)
static uint64_t s_band_hash[NBANDS];
static uint8_t  s_band_valid[NBANDS];

static uint64_t band_hash(const uint16_t *p, size_t n) {
    /* n is always a multiple of 4 pixels for a full-width band */
    const uint64_t *w = (const uint64_t *)p;
    size_t nw = n / 4;
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < nw; i++) { h ^= w[i]; h *= 1099511628211ULL; }
    return h;
}

#define BL_LEDC_MODE  LEDC_LOW_SPEED_MODE
#define BL_LEDC_TIMER LEDC_TIMER_0
#define BL_LEDC_CHAN  LEDC_CHANNEL_0
#define BL_LEDC_RES   LEDC_TIMER_10_BIT
#define BL_LEDC_FREQ  5000

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx) {
    (void)io; (void)edata;
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)user_ctx, &hp);
    return hp == pdTRUE;
}

/* backlight PWM */
static void bl_init(void) {
    ledc_timer_config_t tcfg = {
        .speed_mode = BL_LEDC_MODE,
        .duty_resolution = BL_LEDC_RES,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = BL_LEDC_FREQ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));

    ledc_channel_config_t ccfg = {
        .gpio_num = LCD_BL,
        .speed_mode = BL_LEDC_MODE,
        .channel = BL_LEDC_CHAN,
        .timer_sel = BL_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ccfg));
}

void lcd_set_brightness(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    uint32_t duty = (uint32_t)((percent * 1023) / 100);
    ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHAN, duty);
    ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHAN);
}

void lcd_init(void) {
    s_flush_done = xSemaphoreCreateCounting(32, 0);
    for (int i = 0; i < 2; i++) {
        s_bounce[i] = (uint16_t *)heap_caps_malloc(
            (size_t)LCD_W * BOUNCE_LINES * sizeof(uint16_t),
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA);
    }

    /* ---- SPI bus ---- */
    spi_bus_config_t buscfg = {
        .sclk_io_num = LCD_SCLK,
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_W * 40 * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    /* ---- panel IO ---- */
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = LCD_CS,
        .dc_gpio_num = LCD_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = on_color_trans_done,
        .user_ctx = s_flush_done,
        .lcd_cmd_bits = LCD_CMD_BITS,
        .lcd_param_bits = LCD_PARAM_BITS,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                             &io_config, &s_io));

    /* ---- panel ---- */
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_COLOR_ORDER_BGR ? LCD_RGB_ELEMENT_ORDER_BGR
                                             : LCD_RGB_ELEMENT_ORDER_RGB,
#if defined(LCD_PANEL_ST7796)
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,   /* swapped in copy_strip() */
#else
        .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE,
#endif
        .bits_per_pixel = 16,
    };
#if defined(LCD_PANEL_ST7796)
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7796(s_io, &panel_config, &s_panel));
#else
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel));
#endif

    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, LCD_INVERT));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_panel, LCD_SWAP_XY));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, LCD_MIRROR_X, LCD_MIRROR_Y));
    if (LCD_GAP_X || LCD_GAP_Y) {
        ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, LCD_GAP_Y));
    }
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

    bl_init();
    lcd_set_brightness(60);

#if defined(LCD_PANEL_ST7796)
    ESP_LOGI(TAG, "ST7796 ready  %dx%d", LCD_W, LCD_H);
#else
    ESP_LOGI(TAG, "ST7789 ready  %dx%d", LCD_W, LCD_H);
#endif
}

static void bands_invalidate(void) {
    for (int i = 0; i < NBANDS; i++) s_band_valid[i] = 0;
}

void lcd_reconfigure(int swap_xy, int mirror_x, int mirror_y, int invert) {
    esp_lcd_panel_swap_xy(s_panel, swap_xy);
    esp_lcd_panel_mirror(s_panel, mirror_x, mirror_y);
    esp_lcd_panel_invert_color(s_panel, invert);
    bands_invalidate();   /* panel mapping changed: resend everything */
}

void lcd_set_gap(int x, int y) {
    esp_lcd_panel_set_gap(s_panel, x, y);
    bands_invalidate();
}

static void copy_strip(uint16_t *dst, const uint16_t *src, size_t n) {
#if defined(LCD_PANEL_ST7796)
    /* ST7796 has no RAMCTRL little-endian bit (0xB0 is IFMODE), so RGB565 has
     * to leave the MCU MSB first. */
    for (size_t i = 0; i < n; i++) {
        uint16_t v = src[i];
        dst[i] = (uint16_t)((v >> 8) | (v << 8));
    }
#else
    memcpy(dst, src, n * sizeof(uint16_t));
#endif
}

static void flush_strips(const uint16_t *fb, int x, int y, int w, int h, int stride) {
    int buf = 0;
    int queued = 0;
    s_last_bytes += (int)((size_t)w * h * sizeof(uint16_t));
    for (int yy = 0; yy < h; yy += BOUNCE_LINES) {
        int n = (h - yy) < BOUNCE_LINES ? (h - yy) : BOUNCE_LINES;
        if (queued >= 2) {
            xSemaphoreTake(s_flush_done, portMAX_DELAY);
            queued--;
        }
        for (int r = 0; r < n; r++) {
            copy_strip(s_bounce[buf] + (size_t)r * w,
                       fb + (size_t)(y + yy + r) * stride + x,
                       (size_t)w);
        }
        esp_lcd_panel_draw_bitmap(s_panel, x, y + yy, x + w, y + yy + n, s_bounce[buf]);
        buf ^= 1;
        queued++;
    }
    while (queued-- > 0) xSemaphoreTake(s_flush_done, portMAX_DELAY);
}

static bool strips_ready(void) {
    return s_bounce[0] && s_bounce[1];
}

/* Send one 16-row band (full panel width). */
static void flush_band(const uint16_t *fb, int band) {
    int y = band * BOUNCE_LINES;
    int buf = 0, queued = 0;
    s_last_bytes += (int)((size_t)LCD_W * BOUNCE_LINES * sizeof(uint16_t));
    for (int r = 0; r < BOUNCE_LINES; r += BOUNCE_LINES / 2) {
        int n = BOUNCE_LINES / 2;
        if (queued >= 2) { xSemaphoreTake(s_flush_done, portMAX_DELAY); queued--; }
        for (int k = 0; k < n; k++)
            copy_strip(s_bounce[buf] + (size_t)k * LCD_W,
                       fb + (size_t)(y + r + k) * LCD_W, LCD_W);
        esp_lcd_panel_draw_bitmap(s_panel, 0, y + r, LCD_W, y + r + n, s_bounce[buf]);
        buf ^= 1;
        queued++;
    }
    while (queued-- > 0) xSemaphoreTake(s_flush_done, portMAX_DELAY);
}

void lcd_flush_rect(const uint16_t *fb, int x, int y, int w, int h) {
    if (!fb || w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0) return;
    if (!strips_ready()) { lcd_flush(fb); return; }
    for (int b = y / BOUNCE_LINES; b <= (y + h - 1) / BOUNCE_LINES && b < NBANDS; b++)
        s_band_valid[b] = 0;   /* panel no longer matches the band hash */
    flush_strips(fb, x, y, w, h, LCD_W);
}

int lcd_last_flush_bytes(void) {
    int b = s_last_bytes;
    s_last_bytes = 0;
    return b;
}

void lcd_flush(const uint16_t *fb) {
    if (!fb) return;
    if (strips_ready()) {
        int changed[NBANDS], nc = 0, b = 0;
        for (; b < NBANDS; b++) {
            uint64_t h = band_hash(fb + (size_t)b * BOUNCE_LINES * LCD_W,
                                   (size_t)BOUNCE_LINES * LCD_W);
            if (!s_band_valid[b] || h != s_band_hash[b]) {
                changed[nc++] = b;
                s_band_hash[b] = h;
                s_band_valid[b] = 1;
            }
            /* Mostly-dynamic frame: stop hashing and push the whole panel. */
            if (nc >= 4 && b < 6) break;
        }
        if (nc == 0) return;                      /* identical frame */
        if (b >= NBANDS && nc <= NBANDS / 2) {    /* few bands changed */
            for (int i = 0; i < nc; i++) flush_band(fb, changed[i]);
            return;
        }
        /* full frame: refresh the hashes of the bands we did not scan */
        for (int i = b; i < NBANDS; i++) {
            s_band_hash[i] = band_hash(fb + (size_t)i * BOUNCE_LINES * LCD_W,
                                       (size_t)BOUNCE_LINES * LCD_W);
            s_band_valid[i] = 1;
        }
    }
    if (!strips_ready()) {   /* fallback (may not work with a PSRAM framebuffer) */
#if defined(LCD_PANEL_ST7796)
        /* No bounce strips means no byte swap and no DMA-safe buffer: this
         * panel cannot be fed straight from the PSRAM framebuffer. */
        ESP_LOGE(TAG, "bounce strips unavailable, flush skipped");
#else
        esp_lcd_panel_draw_bitmap(s_panel, 0, 0, LCD_W, LCD_H, fb);
        xSemaphoreTake(s_flush_done, portMAX_DELAY);
#endif
        return;
    }
    /* Two internal strips are queued at a time: PSRAM copy of strip N+1
     * overlaps the SPI DMA of strip N. */
    flush_strips(fb, 0, 0, LCD_W, LCD_H, LCD_W);
}
