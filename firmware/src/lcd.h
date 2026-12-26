#pragma once
#include <stddef.h>
#include <stdint.h>

void lcd_init(void);
void lcd_flush(const uint16_t *fb);
void lcd_flush_rect(const uint16_t *fb, int x, int y, int w, int h);
void lcd_set_brightness(int percent); /* 0..100 */
uint32_t lcd_brightness_duty(int percent); /* 0..1023 backlight PWM duty */
void lcd_reconfigure(int swap_xy, int mirror_x, int mirror_y, int invert);
void lcd_set_gap(int x, int y);
int  lcd_last_flush_bytes(void); /* bytes sent since the previous call */
void lcd_delta_invalidate(void); /* debug: force next lcd_flush to resend all bands */
#if defined(LCD_PANEL_ST7796)
void lcd_st7796_set_gamma(const uint8_t pos[14], const uint8_t neg[14]);
void lcd_st7796_default_gamma(void);
void lcd_st7796_write_reg(int cmd, const uint8_t *params, size_t n);
#endif
