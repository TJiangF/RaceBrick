#!/usr/bin/env python3
"""Generate the Sports / Rowing menu icons for RaceBrick.

Two visual languages, matching the existing sets:
  * pixel   : drawn on a 32x32 grid, upscaled 2x (NEAREST) -> 64x64, <=7 colours,
              flat fills, no outline (see firmware/src/home_logos.h)
  * formula1: drawn at 4x with a dark outline + shading, downscaled (LANCZOS)
              to 56x56, <=15 colours (see firmware/src/f1_home_logos.h)

Output: firmware/src/sport_logos.h  (indexed RGB565, index 0 = transparent)
        plus PNG previews next to this script when --png <dir> is given.

Usage:  python3 tools/gen_sport_icons.py [--png /tmp/icons]
"""
import os
import sys
from PIL import Image, ImageDraw, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_H = os.path.join(ROOT, "src", "sport_logos.h")


def rgb565(c):
    r, g, b = c
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


# ---------------------------------------------------------------- pixel (32x32)
def trophy_px():
    S = 32
    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    LIGHT = (247, 220, 136, 255)
    GOLD = (227, 174, 59, 255)
    DARK = (176, 126, 34, 255)
    BROWN = (107, 74, 26, 255)
    WHITE = (255, 255, 255, 255)

    # handles (drawn first, the bowl overlaps them)
    for sx in (-1, 1):
        pts = [(16 + sx * 7, 7), (16 + sx * 10, 7), (16 + sx * 12, 9),
               (16 + sx * 12, 12), (16 + sx * 10, 14), (16 + sx * 7, 14)]
        for i in range(len(pts) - 1):
            d.line([pts[i], pts[i + 1]], fill=DARK, width=2)
        for i in range(len(pts) - 1):
            d.line([pts[i], pts[i + 1]], fill=GOLD, width=1)
    # bowl
    rows = {6: 8, 7: 8, 8: 8, 9: 8, 10: 8, 11: 7, 12: 7, 13: 6, 14: 5, 15: 4, 16: 3}
    for y, w in rows.items():
        d.line([(16 - w, y), (16 + w, y)], fill=GOLD)
        if w >= 4:
            d.line([(16 - w, y), (16 - w + 1, y)], fill=LIGHT)
            d.line([(16 + w - 1, y), (16 + w, y)], fill=DARK)
    # rim
    d.line([(7, 5), (24, 5)], fill=LIGHT)
    d.line([(7, 4), (24, 4)], fill=GOLD)
    # highlight streak
    d.line([(12, 7), (12, 12)], fill=WHITE)
    d.line([(13, 7), (13, 11)], fill=LIGHT)
    # stem
    d.rectangle([14, 17, 17, 21], fill=DARK)
    d.line([(14, 17), (14, 21)], fill=GOLD)
    # base
    d.rectangle([11, 22, 20, 23], fill=GOLD)
    d.rectangle([9, 24, 22, 26], fill=BROWN)
    d.line([(9, 24), (22, 24)], fill=DARK)
    return im


def rowing_px():
    S = 32
    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    HULL = (239, 231, 210, 255)
    HULL_D = (201, 191, 165, 255)
    SHAFT = (47, 163, 154, 255)
    BLADE = (95, 208, 196, 255)
    RED = (200, 68, 47, 255)
    DARK = (52, 58, 66, 255)

    # water dashes (context, keeps the icon readable at 64px)
    for (x0, y0, x1) in ((3, 28, 8), (23, 28, 28), (11, 30, 20)):
        d.line([(x0, y0), (x1, y0)], fill=(88, 150, 205, 255))
    # oars first (the hull overlaps the oarlocks)
    for sx in (-1, 1):
        x0, y0 = 16 + sx * 4, 15
        x1, y1 = 16 + sx * 11, 21
        d.line([(x0, y0), (x1, y1)], fill=SHAFT, width=2)
        bx, by = x1, y1
        d.polygon([(bx, by), (bx + sx * 4, by + 1), (bx + sx * 4, by + 5), (bx + sx * 1, by + 4)],
                  fill=BLADE)
    # hull: spindle, bow up
    for y in range(2, 29):
        t = (y - 2) / 26.0
        w = int(round(4.0 * (4 * t * (1 - t)) ** 0.5)) if 0 < t < 1 else 0
        w = max(w, 1 if 3 <= y <= 27 else 0)
        if w <= 0:
            continue
        d.line([(16 - w, y), (16 + w, y)], fill=HULL)
        d.point((16 + w, y), fill=HULL_D)
        d.point((16 - w, y), fill=HULL_D)
    # seat + rower
    d.rectangle([13, 16, 19, 17], fill=DARK)
    d.ellipse([13, 10, 19, 16], fill=RED)
    d.point((15, 12), fill=(255, 255, 255, 255))
    return im


def to_indexed(im, size, max_colors):
    """RGBA -> (palette RGB565 list with 0 = transparent, index bytes)."""
    if im.size != (size, size):
        im = im.resize((size, size), Image.LANCZOS)
    px = im.load()
    opaque = [(x, y) for y in range(size) for x in range(size) if px[x, y][3] >= 128]
    rgb = Image.new("RGB", (size, size), (0, 0, 0))
    for x, y in opaque:
        rgb.putpixel((x, y), px[x, y][:3])
    q = rgb.quantize(colors=max_colors - 1, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = q.getpalette()[: (max_colors - 1) * 3]
    cols = [tuple(pal[i * 3:i * 3 + 3]) for i in range(max_colors - 1)]
    idx = bytearray(size * size)
    for y in range(size):
        for x in range(size):
            if px[x, y][3] < 128:
                idx[y * size + x] = 0
            else:
                idx[y * size + x] = q.getpixel((x, y)) + 1
    out_pal = [0x0000] + [rgb565(c) for c in cols]
    return out_pal, bytes(idx)


# ------------------------------------------------------- formula1 (56x56, 4x art)
def _f1_canvas(k=4):
    S = 56 * k
    im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im), S


def trophy_f1():
    im, d, S = _f1_canvas()
    k = S / 56.0
    OUT = (42, 33, 24, 255)
    GOLD = (226, 176, 62, 255)
    LIGHT = (250, 226, 150, 255)
    DARK = (176, 126, 36, 255)
    BASE = (120, 84, 34, 255)

    def P(*pts):
        return [(x * k, y * k) for x, y in pts]

    # handles
    for sx in (-1, 1):
        d.arc([(28 + sx * 13 - 9) * k, 13 * k, (28 + sx * 13 + 9) * k, 33 * k],
              90 if sx < 0 else 270, 270 if sx < 0 else 90, fill=OUT, width=int(4.2 * k))
        d.arc([(28 + sx * 13 - 9) * k, 13 * k, (28 + sx * 13 + 9) * k, 33 * k],
              90 if sx < 0 else 270, 270 if sx < 0 else 90, fill=GOLD, width=int(2.2 * k))
    # bowl
    bowl = P((13, 12), (43, 12), (43, 24), (39, 32), (33, 37), (23, 37), (17, 32), (13, 24))
    d.polygon(bowl, fill=GOLD, outline=OUT)
    d.line(P((13, 12), (43, 12)), fill=OUT, width=int(1.6 * k))
    d.line(P((13, 12), (13, 24), (17, 32), (23, 37)), fill=OUT, width=int(1.6 * k))
    d.line(P((43, 12), (43, 24), (39, 32), (33, 37)), fill=OUT, width=int(1.6 * k))
    # highlight + shade
    d.polygon(P((17, 14), (22, 14), (21, 30), (19, 28)), fill=LIGHT)
    d.polygon(P((36, 14), (41, 14), (40, 26), (37, 31), (35, 28)), fill=DARK)
    # stem
    d.polygon(P((25, 37), (31, 37), (32, 44), (24, 44)), fill=DARK, outline=OUT)
    # base
    d.polygon(P((19, 44), (37, 44), (39, 48), (17, 48)), fill=GOLD, outline=OUT)
    d.polygon(P((15, 48), (41, 48), (41, 52), (15, 52)), fill=BASE, outline=OUT)
    return im


def rowing_f1():
    im, d, S = _f1_canvas()
    k = S / 56.0
    OUT = (36, 42, 50, 255)
    HULL = (240, 233, 214, 255)
    HULL_D = (198, 188, 162, 255)
    SHAFT = (44, 158, 150, 255)
    BLADE = (104, 212, 200, 255)
    RED = (204, 70, 48, 255)

    def P(*pts):
        return [(x * k, y * k) for x, y in pts]

    # oars
    for sx in (-1, 1):
        x0, y0 = 28 + sx * 7, 26
        x1, y1 = 28 + sx * 22, 39
        d.line(P((x0, y0), (x1, y1)), fill=OUT, width=int(4.6 * k))
        d.line(P((x0, y0), (x1, y1)), fill=SHAFT, width=int(2.6 * k))
        bl = P((x1 - sx * 2, y1 - 3), (x1 + sx * 7, y1 + 1), (x1 + sx * 6, y1 + 8), (x1 - sx * 3, y1 + 4))
        d.polygon(bl, fill=BLADE, outline=OUT)
        d.line(P((x1 - sx * 2, y1 - 3), (x1 + sx * 7, y1 + 1), (x1 + sx * 6, y1 + 8), (x1 - sx * 3, y1 + 4),
                 (x1 - sx * 2, y1 - 3)), fill=OUT, width=int(1.4 * k))
    # hull (spindle, bow up)
    pts = []
    for i in range(0, 41):
        t = i / 40.0
        y = 6 + t * 44
        w = 6.4 * (4 * t * (1 - t)) ** 0.55
        pts.append((28 - w, y))
    for i in range(40, -1, -1):
        t = i / 40.0
        y = 6 + t * 44
        w = 6.4 * (4 * t * (1 - t)) ** 0.55
        pts.append((28 + w, y))
    d.polygon(P(*pts), fill=HULL)
    d.line(P(*pts + [pts[0]]), fill=OUT, width=int(1.6 * k))
    # right-side shade
    sh = []
    for i in range(0, 41):
        t = i / 40.0
        y = 6 + t * 44
        w = 6.4 * (4 * t * (1 - t)) ** 0.55
        sh.append((28 + w * 0.45, y))
    for i in range(40, -1, -1):
        t = i / 40.0
        y = 6 + t * 44
        w = 6.4 * (4 * t * (1 - t)) ** 0.55
        sh.append((28 + w, y))
    d.polygon(P(*sh), fill=HULL_D)
    # seat + rower
    d.rectangle([(23 * k, 27 * k), (33 * k, 30 * k)], fill=OUT)
    d.ellipse([(23.5 * k, 18.5 * k), (32.5 * k, 27.5 * k)], fill=RED, outline=OUT, width=int(1.4 * k))
    d.ellipse([(25.5 * k, 20.5 * k), (28 * k, 23 * k)], fill=(255, 214, 200, 255))
    return im


def emit(name, pal, idx, w, h):
    lines = [f"static const uint16_t {name}_pal[{len(pal)}] = {{"]
    lines.append("    " + ", ".join("0x%04X" % c for c in pal))
    lines.append("};")
    lines.append(f"static const uint8_t {name}_idx[{w * h}] = {{")
    for y in range(h):
        row = idx[y * w:(y + 1) * w]
        lines.append("    " + ",".join(str(b) for b in row) + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    png_dir = None
    if "--png" in sys.argv:
        png_dir = sys.argv[sys.argv.index("--png") + 1]
        os.makedirs(png_dir, exist_ok=True)

    specs = [
        ("sport_px", trophy_px(), 64, 8),
        ("rowing_px", rowing_px(), 64, 8),
        ("sport_f1", trophy_f1(), 56, 16),
        ("rowing_f1", rowing_f1(), 56, 16),
    ]
    body = []
    tables = []
    for name, im, size, ncol in specs:
        pal, idx = to_indexed(im, size, ncol)
        body.append(emit(name, pal, idx, size, size))
        tables.append((name, size))
        if png_dir:
            im.resize((size, size), Image.LANCZOS).save(os.path.join(png_dir, name + ".png"))

    hdr = ['/* Auto-generated by tools/gen_sport_icons.py — do not edit by hand.',
           ' * Sports / Rowing menu icons. Index 0 = transparent; palettes are RGB565.',
           ' * pixel style  = 64x64 (drawn on a 32x32 grid, upscaled 2x, flat, no outline)',
           ' * formula1 style = 56x56 (outlined + shaded, 4x art downscaled) */',
           '#pragma once',
           '#include <stdint.h>',
           '',
           '#define SPORT_PX_SIZE 64',
           '#define SPORT_F1_SIZE 56',
           '']
    hdr.append("\n\n".join(body))
    hdr.append("")
    hdr.append("typedef struct { const uint8_t *idx; const uint16_t *pal; } sport_logo_t;")
    hdr.append("static const sport_logo_t SPORT_PX_LOGOS[2] = {")
    hdr.append("    { sport_px_idx, sport_px_pal },      /* 0 = SPORTS */")
    hdr.append("    { rowing_px_idx, rowing_px_pal },    /* 1 = ROWING */")
    hdr.append("};")
    hdr.append("static const sport_logo_t SPORT_F1_LOGOS[2] = {")
    hdr.append("    { sport_f1_idx, sport_f1_pal },      /* 0 = SPORTS */")
    hdr.append("    { rowing_f1_idx, rowing_f1_pal },    /* 1 = ROWING */")
    hdr.append("};")
    open(OUT_H, "w").write("\n".join(hdr) + "\n")
    print("wrote", OUT_H)
    for name, size in tables:
        print(" ", name, size)


if __name__ == "__main__":
    main()
