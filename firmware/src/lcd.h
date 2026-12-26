#pragma once
#include <stdint.h>

void lcd_init(void);
void lcd_flush(const uint16_t *fb);
void lcd_flush_rect(const uint16_t *fb, int x, int y, int w, int h);
void lcd_set_brightness(int percent); /* 0..100 */
void lcd_reconfigure(int swap_xy, int mirror_x, int mirror_y, int invert);
void lcd_set_gap(int x, int y);
int  lcd_last_flush_bytes(void); /* bytes sent since the previous call */
void lcd_delta_invalidate(void); /* debug: force next lcd_flush to resend all bands */
