/* Tiny pixel graphics library: RGB565 framebuffer + primitives + 5x7 font. */
#pragma once
#include <stdint.h>

void gfx_init(void);
uint16_t *gfx_fb(void);

/* view transform: clip rect is in screen space, offset translates every draw */
void gfx_reset_view(void);
void gfx_set_offset(int dx, int dy);
void gfx_set_clip(int x, int y, int w, int h);
/* global visual scale (used to fit the 360x240 design into a 320x240 panel) */
void gfx_set_scale(float s);

void gfx_clear(uint16_t c);
/* Materialise any deferred full-screen clear before writing the raw framebuffer. */
void gfx_flush_pending(void);
void gfx_pixel(int x, int y, uint16_t c);
/* Copy a raw RGB565 image into the framebuffer (scale must be 1). */
void gfx_blit(int x, int y, const uint16_t *src, int w, int h, int stride);
void gfx_blit_indexed(int x, int y, const uint8_t *idx, const uint16_t *pal, int w, int h, int stride);
/* Draw a sw x sh indexed image scaled into a logical dw x dh box (then through
 * the active UI view transform), nearest-neighbour. Keeps logos crisp. */
void gfx_blit_indexed_rect(int x, int y, const uint8_t *idx, const uint16_t *pal,
                           int sw, int sh, int stride, int dw, int dh);
/* Draw a RGB565 image scaled into a logical dw x dh box. */
void gfx_blit_rect(int x, int y, const uint16_t *src, int sw, int sh, int stride,
                   int dw, int dh);
void gfx_fill(int x, int y, int w, int h, uint16_t c);
void gfx_rect(int x, int y, int w, int h, uint16_t c);      /* 1px outline */
void gfx_rect2(int x, int y, int w, int h, int t, uint16_t c);
void gfx_hline(int x, int y, int w, uint16_t c);
void gfx_vline(int x, int y, int h, uint16_t c);
void gfx_line(int x0, int y0, int x1, int y1, uint16_t c);
void gfx_circle(int cx, int cy, int r, uint16_t c);         /* outline */
void gfx_disc(int cx, int cy, int r, uint16_t c);
/* darken a region with a 50% checkerboard (used for modal backdrops) */
void gfx_dim(int x, int y, int w, int h, uint16_t c);

/* filled polygon (scanline). xs/ys are screen-space vertices, n >= 3 */
void gfx_poly_fill(const int *xs, const int *ys, int n, uint16_t c);

/* pixel-corner box (web .pxbox): 2px border, 3px stepped corners */
void gfx_pxbox(int x, int y, int w, int h, uint16_t border, int filled, uint16_t fill);

/* switch between the built-in 5x7 pixel font and the Formula 1 bitmap font */
void gfx_set_font(int f1);
int gfx_font_is_f1(void);

/* text (uppercased), integer scale */
void gfx_text(int x, int y, const char *s, uint16_t c, int scale);
int  gfx_text_w(const char *s, int scale);
#ifdef ROW_DEBUG
/* Bench: measure at the exact scale (no 480 logical bump), emulating 320. */
int  gfx_text_w_raw(const char *s, int scale);
#endif
void gfx_text_center(int cx, int y, const char *s, uint16_t c, int scale);
void gfx_text_right(int rx, int y, const char *s, uint16_t c, int scale);
/* Same fonts with extra_h pixels added to the glyph height (vertical stretch). */
void gfx_text_ext(int x, int y, const char *s, uint16_t c, int scale, int extra_h);
int  gfx_text_ext_w(const char *s, int scale, int extra_h);
void gfx_text_ext_center(int cx, int y, const char *s, uint16_t c, int scale, int extra_h);
void gfx_text_ext_right(int rx, int y, const char *s, uint16_t c, int scale, int extra_h);
/* UTF-8 text: ASCII keeps the active F1/pixel font; Chinese uses Noto Sans
 * CJK Black for F1 and Fusion Pixel 12px for the pixel UI. */
void gfx_text_i18n(int x, int y, const char *s, uint16_t c, int scale);
void gfx_set_cn_size(int px);
int gfx_cn_size(void);
int  gfx_text_i18n_w(const char *s, int scale);
