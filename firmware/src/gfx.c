#include "gfx.h"
#include "font_cn_data.h"
#include "font_cn_big_data.h"
#include "config.h"
#include "font5x7.h"
#include "font_f1.h"
#include "i18n.h"
#include "font_extra.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <math.h>
#include <string.h>

/* The framebuffer lives in PSRAM (150 KB) so internal DRAM is free for WiFi;
 * fall back to internal RAM if PSRAM is unavailable. */
static uint16_t *s_fb = NULL;

/* view transform */
static int s_dx = 0, s_dy = 0;
static int s_cx0 = 0, s_cy0 = 0, s_cx1 = LCD_W, s_cy1 = LCD_H;
static float s_scale = 1.0f;
static bool s_scale_43;   /* fast integer path for the 480/360 = 4/3 UI scale */
static int s_f1 = 0;
static bool s_in_i18n = false;

/* On the 480x320 panel the logical canvas is 360x240: bump the smallest
 * (scale 0) fine-print one step so it stays readable after scaling. */
static inline int eff_font_scale(int scale) {
#if UI_W > 320
    if (scale <= 0) return 1;
#endif
    return scale;
}

static bool has_utf8(const char *s) {
    if (!s) return false;
    for (; *s; s++) if ((unsigned char)*s >= 0x80) return true;
    return false;
}
static char up(char c);

void gfx_init(void) {
    size_t bytes = (size_t)LCD_W * LCD_H * sizeof(uint16_t);
    if (!s_fb) s_fb = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fb) s_fb = (uint16_t *)heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    if (!s_fb) return;
    for (int i = 0; i < LCD_W * LCD_H; i++) s_fb[i] = 0;
}
uint16_t *gfx_fb(void) { return s_fb; }
static void flush_clear(void);
void gfx_flush_pending(void) { flush_clear(); }
void gfx_set_font(int f1) { s_f1 = f1 ? 1 : 0; }
int gfx_font_is_f1(void) { return s_f1; }

static inline void blit_logical_px(int x, int y, uint16_t c);
static inline int ceil_mul_43(int x);
static inline int floor_mul_34(int v);

/* Fast physical write for a scaled logical pixel block (all in-bounds). */
static inline void fb_put_block(int x0, int x1, int y0, int y1, uint16_t c) {
    int w = x1 - x0;
    if (w <= 0 || y1 <= y0) return;
    if (w == 1) {
        for (int yy = y0; yy < y1; yy++)
            s_fb[(size_t)yy * LCD_W + x0] = c;
    } else if (w == 2) {
        for (int yy = y0; yy < y1; yy++) {
            uint16_t *d = &s_fb[(size_t)yy * LCD_W + x0];
            d[0] = c; d[1] = c;
        }
    } else {
        for (int yy = y0; yy < y1; yy++) {
            uint16_t *d = &s_fb[(size_t)yy * LCD_W + x0];
            for (int k = 0; k < w; k++) d[k] = c;
        }
    }
}

static const f1font_t *f1_font_for_scale(int scale) {
    if (scale <= 0) return &F1_8;
    if (scale == 1) return &F1_12;
    if (scale == 2) return &F1_16;
    if (scale == 3) return &F1_24;
    if (scale == 4) return &F1_24;
    if (scale <= 5) return &F1_32;
    return &F1_48;
}

static void f1_draw_text(int x, int y, const char *s, uint16_t c, int scale) {
    flush_clear();
    const f1font_t *f = f1_font_for_scale(scale);
    int cx = x;
    if (s_scale_43) {
        int string_y0 = ceil_mul_43(y) + s_dy;
        int string_y1 = ceil_mul_43(y + f->h) + s_dy;
        bool y_inside = (string_y0 >= s_cy0 && string_y1 <= s_cy1);
        for (; *s; s++) {
            unsigned char ch = (unsigned char)up(*s);
            int idx = ch - 32;
            if (idx < 0 || idx >= 96) { cx += f->h / 2; continue; }
            const f1glyph_t *g = &f->glyphs[idx];
            if (g->w == 0) { cx += g->adv; continue; }
            int rowbytes = (g->w + 7) / 8;
            const uint8_t *p = f->bits + g->off;
            int px0 = ceil_mul_43(cx) + s_dx;
            int px1 = ceil_mul_43(cx + g->w) + s_dx;
            if (px1 <= s_cx0 || px0 >= s_cx1 || string_y1 <= s_cy0 ||
                string_y0 >= s_cy1) {
                cx += g->adv;
                continue;
            }
            if (y_inside && px0 >= s_cx0 && px1 <= s_cx1) {
                for (int ty = 0; ty < f->h; ty++) {
                    const uint8_t *row = p + ty * rowbytes;
                    int y0 = ceil_mul_43(y + ty) + s_dy;
                    int y1 = ceil_mul_43(y + ty + 1) + s_dy;
                    for (int tx = 0; tx < g->w; tx++) {
                        if (!(row[tx >> 3] & (0x80 >> (tx & 7)))) continue;
                        int x0 = ceil_mul_43(cx + tx) + s_dx;
                        int x1 = ceil_mul_43(cx + tx + 1) + s_dx;
                        fb_put_block(x0, x1, y0, y1, c);
                    }
                }
            } else {
                for (int ty = 0; ty < f->h; ty++) {
                    const uint8_t *row = p + ty * rowbytes;
                    for (int tx = 0; tx < g->w; tx++) {
                        if (row[tx >> 3] & (0x80 >> (tx & 7)))
                            blit_logical_px(cx + tx, y + ty, c);
                    }
                }
            }
            cx += g->adv;
        }
        return;
    }
    for (; *s; s++) {
        unsigned char ch = (unsigned char)up(*s);
        int idx = ch - 32;
        if (idx < 0 || idx >= 96) { cx += f->h / 2; continue; }
        const f1glyph_t *g = &f->glyphs[idx];
        if (g->w == 0) { cx += g->adv; continue; }
        int rowbytes = (g->w + 7) / 8;
        const uint8_t *p = f->bits + g->off;
        for (int ty = 0; ty < f->h; ty++) {
            const uint8_t *row = p + ty * rowbytes;
            for (int tx = 0; tx < g->w; tx++) {
                if (row[tx >> 3] & (0x80 >> (tx & 7)))
                    blit_logical_px(cx + tx, y + ty, c);
            }
        }
        cx += g->adv;
    }
}

static int f1_text_width(const char *s, int scale) {
    const f1font_t *f = f1_font_for_scale(scale);
    int w = 0;
    for (; *s; s++) {
        unsigned char ch = (unsigned char)up(*s);
        int idx = ch - 32;
        if (idx < 0 || idx >= 96) { w += f->h / 2; continue; }
        w += f->glyphs[idx].adv;
    }
    return w;
}

/* Identity view (no scale, no offset, full clip): write straight into the
 * framebuffer instead of going through gfx_pixel's transform + clip tests. */
static inline bool view_identity(void) {
    return s_scale == 1.0f && s_dx == 0 && s_dy == 0 &&
           s_cx0 == 0 && s_cy0 == 0 && s_cx1 == LCD_W && s_cy1 == LCD_H;
}

static inline void put_px(int x, int y, uint16_t c) {
    if ((unsigned)x < (unsigned)LCD_W && (unsigned)y < (unsigned)LCD_H)
        s_fb[(size_t)y * LCD_W + x] = c;
}

void gfx_reset_view(void) {
    s_dx = 0; s_dy = 0; s_scale = 1.0f; s_scale_43 = false;
    s_cx0 = 0; s_cy0 = 0; s_cx1 = LCD_W; s_cy1 = LCD_H;
}
void gfx_set_offset(int dx, int dy) { s_dx = dx; s_dy = dy; }
void gfx_set_scale(float s) {
    s_scale = s > 0.01f ? s : 1.0f;
    s_scale_43 = fabsf(s_scale - (4.0f / 3.0f)) < 1e-4f;
}
static inline int round_mul_43(int x) {
    return x >= 0 ? (x * 8 + 3) / 6 : -(((-x) * 8 + 3) / 6);
}
static inline int ceil_mul_43(int x) {
    return x >= 0 ? (x * 4 + 2) / 3 : -(((-x) * 4) / 3);
}
static inline int floor_mul_34(int v) {
    return v >= 0 ? (v * 3) / 4 : -(((-v) * 3 + 3) / 4);
}
static inline int vx(int x) {
    return (s_scale_43 ? round_mul_43(x) : (int)lroundf((float)x * s_scale)) + s_dx;
}
static inline int vy(int y) {
    return (s_scale_43 ? round_mul_43(y) : (int)lroundf((float)y * s_scale)) + s_dy;
}
/* clip rect is specified in the active logical coordinate space */
void gfx_set_clip(int x, int y, int w, int h) {
    int x0 = vx(x), y0 = vy(y), x1 = vx(x + w), y1 = vy(y + h);
    s_cx0 = x0 < 0 ? 0 : x0;
    s_cy0 = y0 < 0 ? 0 : y0;
    s_cx1 = x1 > LCD_W ? LCD_W : x1;
    s_cy1 = y1 > LCD_H ? LCD_H : y1;
}

static bool     s_clear_pending;
static uint16_t s_clear_color;

static void do_clear(uint16_t c) {
    uint32_t v = (uint32_t)c | ((uint32_t)c << 16);
    uint64_t v64 = (uint64_t)v | ((uint64_t)v << 32);
    uint64_t *p64 = (uint64_t *)s_fb;
    int words = LCD_W * LCD_H / 4;
    for (int i = 0; i < words; i++) p64[i] = v64;
}

/* The frame loop clears the panel every frame, but nearly every screen starts
 * with a full-canvas background fill. Defer the clear so that fill can replace
 * it instead of paying for two 307 KB PSRAM passes. */
void gfx_clear(uint16_t c) {
    s_clear_pending = true;
    s_clear_color = c;
}

static inline void flush_clear(void) {
    if (!s_clear_pending) return;
    s_clear_pending = false;
    do_clear(s_clear_color);
}

#if defined(ROW_DEBUG) && defined(GFX_DEBUG_WATCH)
/* Bench-only: catch the fill that paints a full-panel block with a non-palette
 * colour (the stray band seen in the tour dumps). */
static void gfx_dbg_watch(const char *fn, int x, int y, int w, int h, uint16_t c) {
    if (c == 0xDFF7 || (int64_t)w * h > 40000) {
        ESP_LOGW("gfxwatch", "%s x=%d y=%d w=%d h=%d c=%04x caller=%p",
                 fn, x, y, w, h, c, __builtin_return_address(0));
    }
}
#else
#define gfx_dbg_watch(fn, x, y, w, h, c) ((void)0)
#endif

/* One logical pixel covers the physical block whose edges are ceil(x*scale):
 * contiguous, no skipped columns (unlike rounding each pixel independently),
 * so scaled bitmap fonts keep unbroken strokes. */
static inline void blit_logical_px(int x, int y, uint16_t c) {
    int x0, y0, x1, y1;
    if (s_scale_43) {
        x0 = ceil_mul_43(x) + s_dx;
        y0 = ceil_mul_43(y) + s_dy;
        x1 = ceil_mul_43(x + 1) + s_dx;
        y1 = ceil_mul_43(y + 1) + s_dy;
    } else {
        x0 = (int)ceilf((float)x * s_scale) + s_dx;
        y0 = (int)ceilf((float)y * s_scale) + s_dy;
        x1 = (int)ceilf((float)(x + 1) * s_scale) + s_dx;
        y1 = (int)ceilf((float)(y + 1) * s_scale) + s_dy;
    }
    if (x1 <= x0) x1 = x0 + 1;
    if (y1 <= y0) y1 = y0 + 1;
    if (x0 < s_cx0) x0 = s_cx0;
    if (y0 < s_cy0) y0 = s_cy0;
    if (x1 > s_cx1) x1 = s_cx1;
    if (y1 > s_cy1) y1 = s_cy1;
    if (x1 <= x0 || y1 <= y0) return;
    int w = x1 - x0;
    for (int yy = y0; yy < y1; yy++) {
        uint16_t *row = &s_fb[(size_t)yy * LCD_W + x0];
        if (w == 1) row[0] = c;
        else if (w == 2) { row[0] = c; row[1] = c; }
        else {
            int xx = 0;
            if ((uintptr_t)row & 2u) row[xx++] = c;
            uint32_t v = (uint32_t)c | ((uint32_t)c << 16);
            if ((((uintptr_t)(row + xx)) & 3u) == 0) {
                uint32_t *wp = (uint32_t *)(row + xx);
                while (xx + 1 < w) { *wp++ = v; xx += 2; }
            }
            while (xx < w) row[xx++] = c;
        }
    }
}

void gfx_pixel(int x, int y, uint16_t c) {
    flush_clear();
#if defined(ROW_DEBUG) && defined(GFX_DEBUG_WATCH)
    if (c == 0xDFF7) {
        static int s_hits;
        if (s_hits++ < 8)
            ESP_LOGW("gfxwatch", "pixel x=%d y=%d caller=%p", x, y, __builtin_return_address(0));
    }
#endif
    blit_logical_px(x, y, c);
}

/* Chinese glyph pixels follow the same view transform as all other UI. */
static void gfx_pixel_raw(int x, int y, uint16_t c) {
    flush_clear();
    blit_logical_px(x, y, c);
}

/* Scaled blit: source sw x sh into logical destination box (dw x dh), then
 * through the active view transform to the physical framebuffer. */
void gfx_blit_rect(int x, int y, const uint16_t *src, int sw, int sh, int stride,
                   int dw, int dh) {
    if (!src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    flush_clear();
#if defined(ROW_DEBUG) && defined(GFX_DEBUG_WATCH)
    if ((int64_t)sw * sh > 2000)
        ESP_LOGW("gfxwatch", "blit x=%d y=%d w=%d h=%d stride=%d src=%p c0=%04x caller=%p",
                 x, y, dw, dh, stride, (const void *)src, src[0],
                 __builtin_return_address(0));
#endif
    if (s_scale == 1.0f && sw == dw && sh == dh) {
        for (int r = 0; r < sh; r++) {
            int dy = vy(y + r);
            if (dy < s_cy0 || dy >= s_cy1) continue;
            int sx = vx(x);
            int x0 = sx, x1 = sx + sw;
            if (x0 < s_cx0) x0 = s_cx0;
            if (x1 > s_cx1) x1 = s_cx1;
            if (x1 <= x0) continue;
            const uint16_t *s = src + (size_t)r * stride + (x0 - sx);
            memcpy(&s_fb[(size_t)dy * LCD_W + x0], s, (size_t)(x1 - x0) * sizeof(uint16_t));
        }
        return;
    }
    int dx0 = vx(x), dy0 = vy(y);
    int dx1 = vx(x + dw), dy1 = vy(y + dh);
    int pw = dx1 - dx0, ph = dy1 - dy0;
    if (pw <= 0 || ph <= 0) return;
    int cx0 = dx0 < s_cx0 ? s_cx0 : dx0;
    int cy0 = dy0 < s_cy0 ? s_cy0 : dy0;
    int cx1 = dx1 > s_cx1 ? s_cx1 : dx1;
    int cy1 = dy1 > s_cy1 ? s_cy1 : dy1;
    if (cx1 <= cx0 || cy1 <= cy0) return;
    int sx_base = (cx0 - dx0) * sw / pw;
    for (int yy = cy0; yy < cy1; yy++) {
        int sy = (yy - dy0) * sh / ph;
        if (sy >= sh) sy = sh - 1;
        const uint16_t *srow = src + (size_t)sy * stride;
        uint16_t *drow = s_fb + (size_t)yy * LCD_W;
        int rel = cx0 - dx0;
        int sx = rel * sw / pw;
        int acc = rel * sw - sx * pw;
        for (int xx = cx0; xx < cx1; xx++) {
            drow[xx] = srow[sx];
            acc += sw;
            while (acc >= pw && sx < sw - 1) { acc -= pw; sx++; }
        }
    }
    (void)sx_base;
}

void gfx_blit(int x, int y, const uint16_t *src, int w, int h, int stride) {
    gfx_blit_rect(x, y, src, w, h, stride, w, h);
}

void gfx_blit_indexed_rect(int x, int y, const uint8_t *idx, const uint16_t *pal,
                           int sw, int sh, int stride, int dw, int dh) {
    if (!idx || !pal || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    flush_clear();
#if defined(ROW_DEBUG) && defined(GFX_DEBUG_WATCH)
    if ((int64_t)sw * sh > 2000)
        ESP_LOGW("gfxwatch", "blitidx x=%d y=%d w=%d h=%d stride=%d src=%p caller=%p",
                 x, y, dw, dh, stride, (const void *)idx, __builtin_return_address(0));
#endif
    if (s_scale == 1.0f && sw == dw && sh == dh) {
        for (int r = 0; r < sh; r++) {
            int dy = vy(y + r);
            if (dy < s_cy0 || dy >= s_cy1) continue;
            const uint8_t *src = idx + (size_t)r * stride;
            int sx = vx(x);
            int x0 = sx, x1 = sx + sw;
            if (x0 < s_cx0) x0 = s_cx0;
            if (x1 > s_cx1) x1 = s_cx1;
            if (x1 <= x0) continue;
            uint16_t *dst = s_fb + (size_t)dy * LCD_W + x0;
            for (int xx = x0; xx < x1; xx++) {
                uint8_t v = src[xx - sx];
                if (v) dst[xx - x0] = pal[v];
            }
        }
        return;
    }
    int dx0 = vx(x), dy0 = vy(y);
    int dx1 = vx(x + dw), dy1 = vy(y + dh);
    int pw = dx1 - dx0, ph = dy1 - dy0;
    if (pw <= 0 || ph <= 0) return;
    int cx0 = dx0 < s_cx0 ? s_cx0 : dx0;
    int cy0 = dy0 < s_cy0 ? s_cy0 : dy0;
    int cx1 = dx1 > s_cx1 ? s_cx1 : dx1;
    int cy1 = dy1 > s_cy1 ? s_cy1 : dy1;
    if (cx1 <= cx0 || cy1 <= cy0) return;
    for (int yy = cy0; yy < cy1; yy++) {
        int sy = (yy - dy0) * sh / ph;
        if (sy >= sh) sy = sh - 1;
        const uint8_t *srow = idx + (size_t)sy * stride;
        uint16_t *drow = s_fb + (size_t)yy * LCD_W;
        int rel = cx0 - dx0;
        int sx = rel * sw / pw;
        int acc = rel * sw - sx * pw;
        for (int xx = cx0; xx < cx1; xx++) {
            uint8_t v = srow[sx];
            if (v) drow[xx] = pal[v];
            acc += sw;
            while (acc >= pw && sx < sw - 1) { acc -= pw; sx++; }
        }
    }
}

void gfx_blit_indexed(int x, int y, const uint8_t *idx, const uint16_t *pal,
                      int w, int h, int stride) {
    gfx_blit_indexed_rect(x, y, idx, pal, w, h, stride, w, h);
}

void gfx_fill(int x, int y, int w, int h, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    gfx_dbg_watch("fill", x, y, w, h, c);
    int x0 = (int)lroundf(x * s_scale) + s_dx;
    int y0 = (int)lroundf(y * s_scale) + s_dy;
    int x1 = (int)lroundf((x + w) * s_scale) + s_dx;
    int y1 = (int)lroundf((y + h) * s_scale) + s_dy;
    if (s_clear_pending) {
        /* a full-canvas fill replaces the pending clear */
        if (x0 <= 0 && y0 <= 0 && x1 >= LCD_W && y1 >= LCD_H) s_clear_pending = false;
        else flush_clear();
    }
    if (x0 < s_cx0) x0 = s_cx0;
    if (y0 < s_cy0) y0 = s_cy0;
    if (x1 > s_cx1) x1 = s_cx1;
    if (y1 > s_cy1) y1 = s_cy1;
    uint32_t v = (uint32_t)c | ((uint32_t)c << 16);
    uint64_t v64 = (uint64_t)v | ((uint64_t)v << 32);
    for (int yy = y0; yy < y1; yy++) {
        uint16_t *row = &s_fb[yy * LCD_W];
        int xx = x0;
        if ((xx & 1) && xx < x1) row[xx++] = c;
        if ((((uintptr_t)(row + xx)) & 7) == 0) {
            uint64_t *wp64 = (uint64_t *)(row + xx);
            while (xx + 3 < x1) { *wp64++ = v64; xx += 4; }
        }
        uint32_t *wp = (uint32_t *)(row + xx);
        while (xx + 1 < x1) { *wp++ = v; xx += 2; }
        if (xx < x1) row[xx] = c;
    }
}

void gfx_hline(int x, int y, int w, uint16_t c) { gfx_fill(x, y, w, 1, c); }
void gfx_vline(int x, int y, int h, uint16_t c) { gfx_fill(x, y, 1, h, c); }

void gfx_rect(int x, int y, int w, int h, uint16_t c) {
    gfx_hline(x, y, w, c);
    gfx_hline(x, y + h - 1, w, c);
    gfx_vline(x, y, h, c);
    gfx_vline(x + w - 1, y, h, c);
}

void gfx_rect2(int x, int y, int w, int h, int t, uint16_t c) {
    gfx_fill(x, y, w, t, c);
    gfx_fill(x, y + h - t, w, t, c);
    gfx_fill(x, y, t, h, c);
    gfx_fill(x + w - t, y, t, h, c);
}

void gfx_line(int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = x1 - x0; if (dx < 0) dx = -dx;
    int dy = y1 - y0; if (dy < 0) dy = -dy;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    bool fast = view_identity();
    if (fast) flush_clear();
    for (;;) {
        if (fast) put_px(x0, y0, c);
        else gfx_pixel(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

void gfx_circle(int cx, int cy, int r, uint16_t c) {
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        gfx_pixel(cx + x, cy + y, c); gfx_pixel(cx + y, cy + x, c);
        gfx_pixel(cx - y, cy + x, c); gfx_pixel(cx - x, cy + y, c);
        gfx_pixel(cx - x, cy - y, c); gfx_pixel(cx - y, cy - x, c);
        gfx_pixel(cx + y, cy - x, c); gfx_pixel(cx + x, cy - y, c);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x) + 1; }
    }
}

void gfx_disc(int cx, int cy, int r, uint16_t c) {
    for (int y = -r; y <= r; y++) {
        int f = r * r - y * y;
        if (f < 0) continue;
        int w = (int)(sqrtf((float)f) + 0.5f);
        gfx_hline(cx - w, cy + y, 2 * w + 1, c);
    }
}

void gfx_poly_fill(const int *xs, const int *ys, int n, uint16_t c) {
#if defined(ROW_DEBUG) && defined(GFX_DEBUG_WATCH)
    if (n >= 3) {
        int minx = xs[0], maxx = xs[0], miny = ys[0], maxy = ys[0];
        for (int i = 1; i < n; i++) {
            if (xs[i] < minx) minx = xs[i];
            if (xs[i] > maxx) maxx = xs[i];
            if (ys[i] < miny) miny = ys[i];
            if (ys[i] > maxy) maxy = ys[i];
        }
        if ((int64_t)(maxx - minx) * (maxy - miny) > 5000)
            ESP_LOGW("gfxwatch", "poly n=%d bbox=%d,%d..%d,%d c=%04x caller=%p",
                     n, minx, miny, maxx, maxy, c, __builtin_return_address(0));
    }
#endif
    if (n < 3) return;
    int miny = ys[0], maxy = ys[0];
    for (int i = 1; i < n; i++) {
        if (ys[i] < miny) miny = ys[i];
        if (ys[i] > maxy) maxy = ys[i];
    }
    int xi[64];
    for (int y = miny; y <= maxy; y++) {
        int nx = 0;
        for (int i = 0; i < n && nx < 63; i++) {
            int j = (i + 1) % n;
            int yi = ys[i], yj = ys[j];
            if ((yi <= y && yj > y) || (yj <= y && yi > y)) {
                int x = xs[i] + (int)((float)(y - yi) / (float)(yj - yi) * (xs[j] - xs[i]));
                xi[nx++] = x;
            }
        }
        for (int a = 0; a < nx; a++)
            for (int b = a + 1; b < nx; b++)
                if (xi[b] < xi[a]) { int t = xi[a]; xi[a] = xi[b]; xi[b] = t; }
        for (int k = 0; k + 1 < nx; k += 2)
            gfx_hline(xi[k], y, xi[k + 1] - xi[k] + 1, c);
    }
}

void gfx_dim(int x, int y, int w, int h, uint16_t c) {
    flush_clear();
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++)
            if (((xx + yy) & 1) == 0) gfx_pixel(xx, yy, c);
}

void gfx_pxbox(int x, int y, int w, int h, uint16_t border, int filled, uint16_t fill) {
    gfx_dbg_watch("pxbox", x, y, w, h, fill);
    if (filled) gfx_fill(x + 2, y + 2, w - 4, h - 4, fill);
    gfx_fill(x + 3, y, w - 6, 2, border);
    gfx_fill(x + 3, y + h - 2, w - 6, 2, border);
    gfx_fill(x, y + 3, 2, h - 6, border);
    gfx_fill(x + w - 2, y + 3, 2, h - 6, border);
    gfx_fill(x + 1, y + 1, 2, 2, border);
    gfx_fill(x + w - 3, y + 1, 2, 2, border);
    gfx_fill(x + 1, y + h - 3, 2, 2, border);
    gfx_fill(x + w - 3, y + h - 3, 2, 2, border);
}

static char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

/* scale semantics:
 *   0  -> 1.0x  (raw 5x7, for dense info grids)      cell 5x7   advance 6
 *   1  -> 1.5x  (default readable UI text)           cell 8x11  advance 9
 *   >=2-> Nx    (headlines / big numbers)            cell 5Nx7N advance 6N
 */
static void glyph_metrics(int scale, int *W, int *H, int *adv) {
    if (scale <= 0) { *W = 5; *H = 7; *adv = 6; }
    else if (scale == 1) { *W = 8; *H = 11; *adv = 9; }
    else { *W = 5 * scale; *H = 7 * scale; *adv = 6 * scale; }
}

void gfx_text(int x, int y, const char *s, uint16_t c, int scale) {
    scale = eff_font_scale(scale);
    if (!s_in_i18n) {
        const char *tr = i18n_tr(s);
        if (tr != s || has_utf8(s)) {
            gfx_text_i18n(x, y, tr != s ? tr : s, c, scale);
            return;
        }
    }
    if (s_f1) { f1_draw_text(x, y, s, c, scale); return; }
    int W, H, adv;
    glyph_metrics(scale, &W, &H, &adv);
    int cx = x;
    bool fast = view_identity();
    flush_clear();
    if (s_scale_43) {
        int string_y0 = ceil_mul_43(y) + s_dy;
        int string_y1 = ceil_mul_43(y + H) + s_dy;
        bool y_inside = (string_y0 >= s_cy0 && string_y1 <= s_cy1);
        for (; *s; s++) {
            char ch = up(*s);
            if (ch == ' ') { cx += adv; continue; }
            int idx = ch - 32;
            if (idx < 0 || idx >= 96) { cx += adv; continue; }
            const uint8_t *g = FONT5X7[idx];
            int px0 = ceil_mul_43(cx) + s_dx;
            int px1 = ceil_mul_43(cx + W) + s_dx;
            if (px1 <= s_cx0 || px0 >= s_cx1 || string_y1 <= s_cy0 ||
                string_y0 >= s_cy1) {
                cx += adv;
                continue;
            }
            bool inside = y_inside && px0 >= s_cx0 && px1 <= s_cx1;
            for (int ty = 0; ty < H; ty++) {
                uint8_t bits;
                if (scale <= 0) bits = g[ty];
                else if (scale == 1) bits = g[ty * 7 / H];
                else bits = g[(ty / scale) > 6 ? 6 : (ty / scale)];
                if (!bits) continue;
                int y0 = ceil_mul_43(y + ty) + s_dy;
                int y1 = ceil_mul_43(y + ty + 1) + s_dy;
                for (int tx = 0; tx < W; tx++) {
                    int col;
                    if (scale <= 0) col = tx;
                    else if (scale == 1) col = tx * 5 / W;
                    else col = tx / scale;
                    if (col > 4) col = 4;
                    if (!(bits & (1 << (4 - col)))) continue;
                    if (inside) {
                        int x0 = ceil_mul_43(cx + tx) + s_dx;
                        int x1 = ceil_mul_43(cx + tx + 1) + s_dx;
                        fb_put_block(x0, x1, y0, y1, c);
                    } else {
                        blit_logical_px(cx + tx, y + ty, c);
                    }
                }
            }
            cx += adv;
        }
        return;
    }
    for (; *s; s++) {
        char ch = up(*s);
        if (ch == ' ') { cx += adv; continue; }
        int idx = ch - 32;
        if (idx < 0 || idx >= 96) { cx += adv; continue; }
        const uint8_t *g = FONT5X7[idx];
        if (fast && scale <= 0) {
            for (int r = 0; r < 7; r++) {
                uint8_t bits = g[r];
                if (!bits) continue;
                for (int col = 0; col < 5; col++)
                    if (bits & (1 << (4 - col))) put_px(cx + col, y + r, c);
            }
        } else if (fast && scale == 1) {
            for (int ty = 0; ty < H; ty++) {
                uint8_t bits = g[ty * 7 / H];
                if (!bits) continue;
                for (int tx = 0; tx < W; tx++)
                    if (bits & (1 << (4 - (tx * 5 / W)))) put_px(cx + tx, y + ty, c);
            }
        } else if (scale <= 0) {
            for (int r = 0; r < 7; r++) {
                uint8_t bits = g[r];
                if (!bits) continue;
                for (int col = 0; col < 5; col++)
                    if (bits & (1 << (4 - col))) blit_logical_px(cx + col, y + r, c);
            }
        } else if (scale == 1) {
            for (int ty = 0; ty < H; ty++) {
                uint8_t bits = g[ty * 7 / H];
                if (!bits) continue;
                for (int tx = 0; tx < W; tx++)
                    if (bits & (1 << (4 - (tx * 5 / W)))) blit_logical_px(cx + tx, y + ty, c);
            }
        } else {
            for (int r = 0; r < 7; r++) {
                uint8_t bits = g[r];
                if (!bits) continue;
                for (int col = 0; col < 5; col++) {
                    if (bits & (1 << (4 - col))) {
                        gfx_fill(cx + col * scale, y + r * scale, scale, scale, c);
                    }
                }
            }
        }
        cx += adv;
    }
}

static int ext_px(int v, int from, int to) {
    return from > 0 ? (v * to + from / 2) / from : v;
}

void gfx_text_ext(int x, int y, const char *s, uint16_t c, int scale, int extra_h) {
    scale = eff_font_scale(scale);
    if (extra_h < 0) extra_h = 0;
    flush_clear();
    if (!s_in_i18n) {
        const char *tr = i18n_tr(s);
        if (tr != s || has_utf8(s)) {
            gfx_text_i18n(x, y, tr != s ? tr : s, c, scale);
            return;
        }
    }
    if (s_f1) {
        const f1font_t *f = f1_font_for_scale(scale);
        int sh = f->h;
        int th = sh + extra_h;
        int cx = x;
        for (; *s; s++) {
            unsigned char ch = (unsigned char)up(*s);
            int idx = ch - 32;
            if (idx < 0 || idx >= 96) { cx += ext_px(sh / 2, sh, th); continue; }
            const f1glyph_t *g = &f->glyphs[idx];
            int gw = g->w ? ext_px(g->w, sh, th) : 0;
            int ga = ext_px(g->adv, sh, th);
            if (!gw) { cx += ga; continue; }
            int rowbytes = (g->w + 7) / 8;
            const uint8_t *p = f->bits + g->off;
            for (int ty = 0; ty < th; ty++) {
                int sy = ty * sh / th;
                if (sy >= sh) sy = sh - 1;
                for (int tx = 0; tx < gw; tx++) {
                    int sx = tx * g->w / gw;
                    if (sx >= g->w) sx = g->w - 1;
                    uint8_t b = p[sy * rowbytes + sx / 8];
                    if (b & (0x80 >> (sx & 7))) blit_logical_px(cx + tx, y + ty, c);
                }
            }
            cx += ga;
        }
        return;
    }

    int sh = scale <= 0 ? 7 : (scale == 1 ? 11 : 7 * scale);
    int th = sh + extra_h;
    int gw = (5 * th + 3) / 7;
    int adv = (6 * th + 3) / 7;
    if (gw < 1) gw = 1;
    if (adv < gw + 1) adv = gw + 1;
    int cx = x;
    for (; *s; s++) {
        char ch = up(*s);
        if (ch == ' ') { cx += adv; continue; }
        int idx = ch - 32;
        if (idx < 0 || idx >= 96) { cx += adv; continue; }
        const uint8_t *g = FONT5X7[idx];
        for (int ty = 0; ty < th; ty++) {
            int sy = ty * 7 / th;
            if (sy > 6) sy = 6;
            uint8_t bits = g[sy];
            if (!bits) continue;
            for (int tx = 0; tx < gw; tx++) {
                int sx = tx * 5 / gw;
                if (sx > 4) sx = 4;
                if (bits & (1 << (4 - sx))) blit_logical_px(cx + tx, y + ty, c);
            }
        }
        cx += adv;
    }
}

int gfx_text_ext_w(const char *s, int scale, int extra_h) {
    scale = eff_font_scale(scale);
    if (extra_h < 0) extra_h = 0;
    if (!s_in_i18n) {
        const char *tr = i18n_tr(s);
        if (tr != s || has_utf8(s)) return gfx_text_i18n_w(tr != s ? tr : s, scale);
    }
    if (s_f1) {
        const f1font_t *f = f1_font_for_scale(scale);
        int sh = f->h, th = sh + extra_h;
        int w = 0;
        for (; *s; s++) {
            unsigned char ch = (unsigned char)up(*s);
            int idx = ch - 32;
            if (idx < 0 || idx >= 96) { w += ext_px(sh / 2, sh, th); continue; }
            w += ext_px(f->glyphs[idx].adv, sh, th);
        }
        return w;
    }
    int sh = scale <= 0 ? 7 : (scale == 1 ? 11 : 7 * scale);
    int th = sh + extra_h;
    int adv = (6 * th + 3) / 7;
    int gw = (5 * th + 3) / 7;
    if (gw < 1) gw = 1;
    if (adv < gw + 1) adv = gw + 1;
    int n = 0;
    for (; *s; s++) n++;
    return n * adv;
}

void gfx_text_ext_center(int cx, int y, const char *s, uint16_t c, int scale, int extra_h) {
    gfx_text_ext(cx - gfx_text_ext_w(s, scale, extra_h) / 2, y, s, c, scale, extra_h);
}

void gfx_text_ext_right(int rx, int y, const char *s, uint16_t c, int scale, int extra_h) {
    gfx_text_ext(rx - gfx_text_ext_w(s, scale, extra_h), y, s, c, scale, extra_h);
}

static int text_width_raw(const char *s, int scale);

int gfx_text_w(const char *s, int scale) {
    return text_width_raw(s, eff_font_scale(scale));
}

void gfx_text_center(int cx, int y, const char *s, uint16_t c, int scale) {
    gfx_text(cx - gfx_text_w(s, scale) / 2, y, s, c, scale);
}
void gfx_text_right(int rx, int y, const char *s, uint16_t c, int scale) {
    gfx_text(rx - gfx_text_w(s, scale), y, s, c, scale);
}

/* ---- UTF-8 Chinese fallback ---- */
static int utf8_next(const char **sp, uint32_t *cp) {
    const unsigned char *p = (const unsigned char *)*sp;
    if (!*p) return 0;
    int n = 1;
    uint32_t v;
    if (p[0] < 0x80) { v = p[0]; }
    else if ((p[0] & 0xE0) == 0xC0) { n = 2; v = p[0] & 0x1F; }
    else if ((p[0] & 0xF0) == 0xE0) { n = 3; v = p[0] & 0x0F; }
    else if ((p[0] & 0xF8) == 0xF0) { n = 4; v = p[0] & 0x07; }
    else { *sp += 1; *cp = 0xFFFD; return 1; }
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) { *sp += 1; *cp = 0xFFFD; return 1; }
        v = (v << 6) | (p[i] & 0x3F);
    }
    *sp += n;
    *cp = v;
    return n;
}

static int cn_lookup(uint32_t cp) {
    int lo = 0, hi = CN_GLYPH_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (CN_CODEPOINTS[mid] == cp) return mid;
        if (CN_CODEPOINTS[mid] < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

typedef struct { const uint8_t *bits; int box; } cn_font_t;

static int s_cn_size_override;

void gfx_set_cn_size(int px) {
    s_cn_size_override = (px == 20 || px == 24) ? px : 0;
}

int gfx_cn_size(void) { return s_cn_size_override; }

static void draw_extra_glyph(int x, int y, int box, const uint8_t bits[32], uint16_t c) {
    for (int py = 0; py < box; py++) {
        int sy = py * 16 / box;
        for (int px = 0; px < box; px++) {
            int sx = px * 16 / box;
            int bit = sy * 16 + sx;
            if (bits[bit >> 3] & (0x80 >> (bit & 7)))
                blit_logical_px(x + px, y + py, c);
        }
    }
}

static cn_font_t cn_font_for(int scale) {
    if (s_cn_size_override == 24) return (cn_font_t){ &CN_NOTO24[0][0], 24 };
    if (s_cn_size_override == 20) return (cn_font_t){ &CN_NOTO20[0][0], 20 };
    if (gfx_font_is_f1()) {
        if (scale >= 2) return (cn_font_t){ &CN_NOTO16[0][0], 16 };
        return (cn_font_t){ &CN_NOTO12[0][0], 12 };
    }
    if (scale >= 2) return (cn_font_t){ &CN_FUSION16[0][0], 16 };
    return (cn_font_t){ &CN_FUSION12[0][0], 12 };
}

int gfx_text_i18n_w(const char *s, int scale) {
    scale = eff_font_scale(scale);
    bool prev = s_in_i18n;
    s_in_i18n = true;
    int w = 0;
    while (s && *s) {
        uint32_t cp = 0;
        utf8_next(&s, &cp);
        if (cp < 0x80) {
            char tmp[2] = { (char)cp, 0 };
            w += gfx_text_w(tmp, scale);
        } else {
            int idx = cn_lookup(cp);
            if (idx >= 0) {
                cn_font_t f = cn_font_for(scale);
                w += f.box;
            } else if (font_extra_has(cp)) {
                cn_font_t f = cn_font_for(scale);
                w += f.box;
            } else {
                w += gfx_text_w("?", scale);
            }
        }
    }
    s_in_i18n = prev;
    return w;
}

static int text_width_ascii_raw(const char *s, int scale) {
    if (s_f1) return f1_text_width(s, scale);
    int W, H, adv;
    glyph_metrics(scale, &W, &H, &adv);
    (void)W; (void)H;
    int n = 0;
    for (; *s; s++) n++;
    return n * adv;
}

static int text_width_i18n_raw(const char *s, int scale) {
    bool prev = s_in_i18n;
    s_in_i18n = true;
    int w = 0;
    while (s && *s) {
        uint32_t cp = 0;
        utf8_next(&s, &cp);
        if (cp < 0x80) {
            char tmp[2] = { (char)cp, 0 };
            w += text_width_ascii_raw(tmp, scale);
        } else {
            int idx = cn_lookup(cp);
            if (idx >= 0 || font_extra_has(cp)) {
                cn_font_t f = cn_font_for(scale);
                w += f.box;
            } else {
                w += text_width_ascii_raw("?", scale);
            }
        }
    }
    s_in_i18n = prev;
    return w;
}

static int text_width_raw(const char *s, int scale) {
    if (!s_in_i18n) {
        const char *tr = i18n_tr(s);
        if (tr != s || has_utf8(s))
            return text_width_i18n_raw(tr != s ? tr : s, scale);
    }
    return text_width_ascii_raw(s, scale);
}

#ifdef ROW_DEBUG
int gfx_text_w_raw(const char *s, int scale) {
    return text_width_raw(s, scale);
}
#endif

void gfx_text_i18n(int x, int y, const char *s, uint16_t c, int scale) {
    scale = eff_font_scale(scale);
    flush_clear();
    bool prev = s_in_i18n;
    s_in_i18n = true;
    int cx = x;
    while (s && *s) {
        uint32_t cp = 0;
        utf8_next(&s, &cp);
        if (cp < 0x80) {
            char tmp[2] = { (char)cp, 0 };
            gfx_text(cx, y, tmp, c, scale);
            cx += gfx_text_w(tmp, scale);
            continue;
        }
        int idx = cn_lookup(cp);
        if (idx < 0) {
            uint8_t extra[32];
            if (font_extra_get(cp, extra)) {
                cn_font_t ef = cn_font_for(scale);
                draw_extra_glyph(cx, y, ef.box, extra, c);
                cx += ef.box;
            } else {
                font_extra_missing_add(cp);
                gfx_text(cx, y, "?", c, scale);
                cx += gfx_text_w("?", scale);
            }
            continue;
        }
        cn_font_t f = cn_font_for(scale);
        int stride = (f.box * f.box + 7) / 8;
        const uint8_t *g = f.bits + (size_t)idx * stride;
        for (int py = 0; py < f.box; py++)
            for (int px = 0; px < f.box; px++) {
                int bit = py * f.box + px;
                if (g[bit >> 3] & (0x80 >> (bit & 7)))
                    blit_logical_px(cx + px, y + py, c);
            }
        cx += f.box;
    }
    s_in_i18n = prev;
}
