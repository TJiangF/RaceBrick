/* ST7789 SPI driver for the RaceBrick panel.
 *
 * The panel is physically 240x360 portrait; we drive it as a 360x240 landscape
 * framebuffer (see config.h). The framebuffer is RGB565 in native (little)
 * endianness and the panel is configured with LCD_RGB_DATA_ENDIAN_LITTLE so no
 * byte swapping is needed anywhere.
 */
#include "lcd.h"
#include "config.h"

#include <math.h>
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
/* Two internal DMA strip buffers: 480*BOUNCE_LINES*2*2 bytes. Eight lines keep
 * them at 15 KiB instead of 30 KiB, leaving internal RAM for the ML307C 16 KiB
 * UART0 RX ring + larger main stack; delta flush stays 8-row granular
 * (40 strips/frame, 320/8 and 240/8 are exact). */
#define BOUNCE_LINES 8

/* Band-hash delta flush: the panel only receives the 16-row bands whose
 * pixels actually changed since the previous frame. A static screen costs one
 * PSRAM read pass (~15 ms) instead of a 307 KB SPI transfer. */
#define NBANDS (LCD_H / BOUNCE_LINES)
static uint64_t s_band_hash[NBANDS];
static uint8_t  s_band_valid[NBANDS];

static uint64_t band_hash(const uint16_t *p, size_t n) {
    /* Two independent 32-bit FNV lanes over 32-bit words: much faster than
     * 64-bit multiply on Xtensa while still sensitive to any changed pixel.
     * n is always even for full-width bands (LCD_W is even). */
    const uint32_t *w = (const uint32_t *)p;
    size_t nw = n / 2;
    uint32_t a = 0x811c9dc5u, b = 0x9e3779b9u;
    uint32_t c = 0x85ebca6bu, d = 0xc2b2ae35u;
    size_t i = 0;
    for (; i + 3 < nw; i += 4) {
        a = ((a << 5) | (a >> 27)) ^ w[i];
        b = ((b << 7) | (b >> 25)) ^ w[i + 1];
        c = ((c << 11) | (c >> 21)) ^ w[i + 2];
        d = ((d << 13) | (d >> 19)) ^ w[i + 3];
    }
    for (; i < nw; i++) a = ((a << 5) | (a >> 27)) ^ w[i];
    uint32_t lo = a ^ ((b << 13) | (b >> 19));
    uint32_t hi = c ^ ((d << 7) | (d >> 25));
    return ((uint64_t)hi << 32) | lo;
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

uint32_t lcd_brightness_duty(int percent) {
    if (percent <= 0) return 0;
    if (percent > 100) percent = 100;
#if defined(LCD_PANEL_ST7796)
    /* The 3.5" high-brightness IPS panel looks washed out at the old linear
     * 60% duty (613/1023). Use a softer perceptual curve capped at ~86%
     * (880/1023): setting 10 maps to ~8% duty (80) so the 10% floor stays
     * visible, 60 maps to ~40% duty (411) — which also tames a saved NVS
     * brightness of 60 — and 100 still reaches a bright 86% for daylight. */
    if (percent <= 10) return (uint32_t)percent * 8u;
    float t = (float)(percent - 10) / 90.0f;
    return 80u + (uint32_t)(800.0f * t * sqrtf(t) + 0.5f);
#else
    return (uint32_t)((percent * 1023) / 100);
#endif
}

void lcd_set_brightness(int percent) {
    uint32_t duty = lcd_brightness_duty(percent);
    ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHAN, duty);
    ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHAN);
}

#if defined(LCD_PANEL_ST7796)
void lcd_st7796_set_gamma(const uint8_t pos[14], const uint8_t neg[14]) {
    esp_err_t err = esp_lcd_panel_st7796_set_gamma(s_panel, pos, neg);
    if (err != ESP_OK) ESP_LOGW(TAG, "gamma write failed: %d", (int)err);
}

void lcd_st7796_default_gamma(void) {
    lcd_st7796_set_gamma(ST7796_GAMMA_POS, ST7796_GAMMA_NEG);
}

void lcd_st7796_write_reg(int cmd, const uint8_t *params, size_t n) {
    esp_err_t err = esp_lcd_panel_st7796_write_reg(s_panel, cmd, params, n);
    if (err != ESP_OK) ESP_LOGW(TAG, "reg %02X write failed: %d", cmd & 0xFF, (int)err);
}
#endif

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
    lcd_set_brightness(START_BRIGHTNESS);

#if defined(LCD_PANEL_ST7796)
    ESP_LOGI(TAG, "ST7796 ready  %dx%d SPI %d MHz", LCD_W, LCD_H,
             (int)(LCD_PCLK_HZ / 1000000));
#else
    ESP_LOGI(TAG, "ST7789 ready  %dx%d SPI %d MHz", LCD_W, LCD_H,
             (int)(LCD_PCLK_HZ / 1000000));
#endif
}

static void bands_invalidate(void) {
    for (int i = 0; i < NBANDS; i++) s_band_valid[i] = 0;
}
void lcd_delta_invalidate(void) { bands_invalidate(); }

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
     * to leave the MCU MSB first. Batch two pixels per 32-bit load/store when
     * both pointers are 4-byte aligned (all full-width bands are): byte-swap
     * each half independently with one mask/shift pair. */
    size_t i = 0;
    if ((((uintptr_t)dst | (uintptr_t)src) & 3u) == 0) {
        for (; i + 1 < n; i += 2) {
            uint32_t v = *(const uint32_t *)(src + i);
            v = ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
            *(uint32_t *)(dst + i) = v;
        }
    }
    for (; i < n; i++) {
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
        if (x == 0 && w == stride) {
            copy_strip(s_bounce[buf], fb + (size_t)(y + yy) * stride,
                       (size_t)w * (size_t)n);
        } else {
            for (int r = 0; r < n; r++) {
                copy_strip(s_bounce[buf] + (size_t)r * w,
                           fb + (size_t)(y + yy + r) * stride + x,
                           (size_t)w);
            }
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

/* Send changed 16-row full-width bands: one SPI transaction per band, two
 * internal bounce buffers queued so PSRAM copy overlaps the previous DMA. */
static void flush_bands(const uint16_t *fb, const int *bands, int n) {
    if (n <= 0) return;
    int buf = 0, queued = 0;
    s_last_bytes += n * (int)((size_t)LCD_W * BOUNCE_LINES * sizeof(uint16_t));
    for (int i = 0; i < n; i++) {
        if (queued >= 2) { xSemaphoreTake(s_flush_done, portMAX_DELAY); queued--; }
        int y = bands[i] * BOUNCE_LINES;
        copy_strip(s_bounce[buf], fb + (size_t)y * LCD_W,
                   (size_t)LCD_W * BOUNCE_LINES);
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_W, y + BOUNCE_LINES, s_bounce[buf]);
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
        int changed[NBANDS], nc = 0;
        bool full = false;
        for (int b = 0; b < NBANDS; b++) {
            uint64_t h = band_hash(fb + (size_t)b * BOUNCE_LINES * LCD_W,
                                   (size_t)BOUNCE_LINES * LCD_W);
            if (!s_band_valid[b] || h != s_band_hash[b]) {
                changed[nc++] = b;
                s_band_hash[b] = h;
                s_band_valid[b] = 1;
            }
            /* Mostly-dynamic frame: stop hashing early and push whole panel.
             * Hashes for unscanned bands stay stale; the next frame re-checks
             * them (correct, never skips a change). */
            if (nc >= 4 && b < 6) { full = true; break; }
        }
        if (!full && nc == 0) return;             /* identical frame */
        if (!full && nc <= NBANDS / 2) {          /* few bands changed */
            flush_bands(fb, changed, nc);
            return;
        }
        /* fall through to full-frame refresh (also handles nc > NBANDS/2) */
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
