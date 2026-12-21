#!/usr/bin/env python3
"""make_classic_assets.py - the Classic (2012) theme's pre-rendered textures (F6).

Original artwork, drawn here from numbers (no Apple assets): silver two-tone
gloss for bars, a brighter gloss for raised segments, a glossy blue for
selected segments, a sunk blue for pressed-selected ones, and a top-lit blue
for pressed rows. Every texture is a strip of identical columns (8 px wide),
so LVGL tiles it horizontally across a body of any width at no extra cost
beyond the blit (docs/ux/depth-system.md rule 2: pre-rendered only, nothing
computed on the device). RGB565 with a 4x4 ordered dither baked in, so the
gradients do not band on the 565 path.

Writes (committed, the device build needs no Python):
  ui/classic/ra_classic_assets.c  const LV_COLOR_FORMAT_RGB565 lv_image_dsc_t
  ui/classic/ra_classic_assets.h  enum RA_CK_*, ra_classic_tex(kind, h)
  ui/classic/sheet.png            every texture at 4x for review

Usage: python3 tools/make_classic_assets.py [--check]
"""
import argparse
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "ui" / "classic"
W = 8
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def hx(c):
    return ((c >> 16) & 255, (c >> 8) & 255, c & 255)


def lerp(a, b, t):
    a, b = hx(a), hx(b)
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def two_tone(h, hi, up0, up1, lo0, lo1, last=None):
    """Classic gloss: a lit top row, an upper half that fades, a hard step at
    the middle, a lower half that fades darker. Returns h RGB float rows."""
    rows = []
    mid = h // 2
    for y in range(h):
        if y == 0:
            rows.append(hx(hi) if isinstance(hi, int) else hi)
        elif y < mid:
            rows.append(lerp(up0, up1, (y - 1) / max(1, mid - 2)))
        else:
            rows.append(lerp(lo0, lo1, (y - mid) / max(1, h - 1 - mid)))
    if last is not None:
        rows[-1] = hx(last)
    return rows


def top_lit(h, hi, c0, c1, span):
    rows = []
    for y in range(h):
        if y == 0:
            rows.append(hx(hi))
        elif y <= span:
            rows.append(lerp(c0, c1, (y - 1) / max(1, span - 1)))
        else:
            rows.append(hx(c1))
    return rows


def q565(rows):
    """Dithered RGB565 pixels, W columns, as a list of rows of (r5, g6, b5)."""
    out = []
    for y, (r, g, b) in enumerate(rows):
        line = []
        for x in range(W):
            t = (BAYER[y & 3][x & 3] + 0.5) / 16.0
            r5 = min(31, int(r * 31 / 255 + t))
            g6 = min(63, int(g * 63 / 255 + t))
            b5 = min(31, int(b * 31 / 255 + t))
            line.append((r5, g6, b5))
        out.append(line)
    return out


# Silver bar gloss (top bar, strip, section headers): the flat stand-in is the
# palette's surface #E4E6E9; the darkest row #CDD2D8 keeps accent 4.62:1 and
# ink_soft 4.57:1 (>= 4.5).
def bar(h):
    return two_tone(h, 0xFFFFFF, 0xFBFCFD, 0xE9ECEF, 0xDCE0E4, 0xCDD2D8)


# Raised segment: brighter, more white in the upper half (a button, not a bar).
def seg(h):
    return two_tone(h, 0xFFFFFF, 0xFFFFFF, 0xF4F5F7, 0xEAECEF, 0xDDE0E4)


# Selected segment: glossy blue; white text keeps >= 4.5 on its lightest row
# under the glint (#3D74C8 4.64:1).
def acc(h):
    return two_tone(h, 0x7DA2DC, 0x3D74C8, 0x3769BE, 0x2A5DB1, 0x2252A2)


# Pressed while selected: sunk, darker, with a soft inner shadow on top.
def acc_down(h):
    rows = two_tone(h, 0x173A70, 0x22498C, 0x264F94, 0x214A8C, 0x1D4383)
    rows[1] = lerp(0x173A70, 0x22498C, 0.5)
    return rows


# Pressed raised segment, figure row or key (not selected): the button sinks
# into a darker silver, an inner shadow under its top edge, lit from below
# (the gloss inverted). Dark ink keeps >= 7:1 on its darkest row #C3C9D1.
def seg_down(h):
    rows = two_tone(h, 0xA9B0BA, 0xC3C9D1, 0xCBD0D7, 0xD3D7DD, 0xDDE0E5)
    rows[1] = lerp(0xA9B0BA, 0xC3C9D1, 0.5)
    return rows


# A pressed row, card or bar button that sinks into a well (depth-system
# section 5) in Classic: a darker top under the lip, then a flat light silver
# (#D6DADF: ink_soft 5.05, accent 5.13). Top-shadowed then flat, so one tall
# strip serves any height.
def well(h):
    return top_lit(h, 0xA9B0BA, 0xC6CCD3, 0xD6DADF, 8)


# Pressed row / pressed bar button: top-lit blue, gradient over 44 px then flat.
def press(h):
    return top_lit(h, 0x5B8AD4, 0x3D74C8, 0x1E56AE, 44)


# Grouped-panel ground (Settings): fine vertical pinstripes in the paper's
# own hue, 4 px paper-light, 3 px a step darker (7 px period; the tile is 17
# periods by 16 rows, 119 x 16, so a full panel is 81 blits). Labels keep their contrast on the darker
# stripe (#EEE7D7: ink_soft 5.71, ink_faint 3.91, line_strong 3.47).
PIN_W = 7


def pin():
    return [[(0xF7, 0xF2, 0xE5)] * 4 + [(0xEE, 0xE7, 0xD7)] * 3]


SETS = [
    # kind, maker, heights
    ("BAR", bar, [8, 36, 44, 48]),   # 8: the Rev 4 state bar ledge
    ("SEG", seg, [26, 32, 34, 36, 40, 44]),   # 26: a bookmark note chip, 32: the segmented thumb (ra_comp), 34: a Search key cap
    ("ACC", acc, [26, 32, 36, 40, 44]),
    ("ACC_DOWN", acc_down, [26, 32, 36, 40, 44]),
    ("PRESS", press, [192]),
    ("SEG_DOWN", seg_down, [26, 32, 34, 36, 40, 44]),   # 32: a held segment (ra_comp)
    ("WELL", well, [192]),
]


def q565_cols(rowsx):
    out = []
    for y, line in enumerate(rowsx):
        o = []
        for x, (r, g, b) in enumerate(line):
            o.append((r * 31 // 255 if r * 31 % 255 < 128 else min(31, r * 31 // 255 + 1),
                      g * 63 // 255 if g * 63 % 255 < 128 else min(63, g * 63 // 255 + 1),
                      b * 31 // 255 if b * 31 % 255 < 128 else min(31, b * 31 // 255 + 1)))
        out.append(o)
    return out


def build():
    textures = []   # (cname, kind, h, pixels); width = len(pixels[0])
    for kind, fn, heights in SETS:
        for h in heights:
            textures.append((f"k_{kind.lower()}_h{h}", kind, h, q565(fn(h))))
    p = q565_cols([pin()[0] * 17] * 16)       # 119 x 16: few tiles per redraw
    textures.append(("k_pin", "PIN", 16, p))
    return textures


def emit_c(textures):
    total = sum(len(px[0]) * h * 2 for _, _, h, px in textures)
    o = ["/* ra_classic_assets.c - GENERATED by tools/make_classic_assets.py. Do not edit.",
         f" * Classic (2012) theme textures: {len(textures)} strips, {total} bytes of .rodata.",
         " * RGB565 (little endian), 8 px wide, ordered dither baked in. */",
         '#include "ra_classic_assets.h"', ""]
    for name, kind, h, px in textures:
        data = []
        for line in px:
            for (r5, g6, b5) in line:
                v = (r5 << 11) | (g6 << 5) | b5
                data += [v & 255, v >> 8]
        o.append(f"static const uint8_t {name}_map[{len(data)}] = {{")
        for i in range(0, len(data), 16):
            o.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
        o.append("};")
        o.append(f"static const lv_image_dsc_t {name} = {{")
        w = len(px[0])
        o.append(f"    .header = {{ .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = {w}, .h = {h}, .stride = {w * 2} }},")
        o.append(f"    .data_size = {len(data)},")
        o.append(f"    .data = {name}_map,")
        o.append("};")
        o.append("")
    o.append("typedef struct { uint8_t kind, h; const lv_image_dsc_t *img; } entry_t;")
    o.append("static const entry_t k_table[] = {")
    for name, kind, h, _ in textures:
        o.append(f"    {{ RA_CK_{kind}, {h}, &{name} }},")
    o.append("};")
    o.append("")
    o.append("const lv_image_dsc_t *ra_classic_tex(int kind, int h)")
    o.append("{")
    o.append("    const lv_image_dsc_t *tall = NULL;")
    o.append("    for(unsigned i = 0; i < sizeof(k_table) / sizeof(k_table[0]); i++) {")
    o.append("        if(k_table[i].kind != kind) continue;")
    o.append("        if(k_table[i].h == h) return k_table[i].img;")
    o.append("        if((kind == RA_CK_PRESS || kind == RA_CK_WELL || kind == RA_CK_PIN) && k_table[i].h >= h) tall = k_table[i].img;")
    o.append("        if(kind == RA_CK_PIN) return k_table[i].img;   /* a tile, any height */")
    o.append("    }")
    o.append("    return tall;   /* PRESS and WELL are top-lit then flat: one tall strip serves any height */")
    o.append("}")
    o.append("")
    o.append("int ra_classic_is_tex(const void *src)")
    o.append("{")
    o.append("    for(unsigned i = 0; i < sizeof(k_table) / sizeof(k_table[0]); i++)")
    o.append("        if((const void *)k_table[i].img == src) return 1;")
    o.append("    return 0;")
    o.append("}")
    return "\n".join(o) + "\n", total


def emit_h(total):
    kinds = "\n".join(f"    RA_CK_{k}," for k, _, _ in SETS) + "\n    RA_CK_PIN,"
    return f"""/* ra_classic_assets.h - GENERATED by tools/make_classic_assets.py. Do not edit.
 * Classic (2012) theme textures, {total} bytes of .rodata, no heap. */
#ifndef RA_CLASSIC_ASSETS_H_INCLUDED
#define RA_CLASSIC_ASSETS_H_INCLUDED

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {{
#endif

#define RA_CLASSIC_ASSET_BYTES {total}

enum {{
{kinds}
    RA_CK_COUNT
}};

/* The strip of kind for a body h px tall: exact heights for the two-tone
 * gloss kinds (NULL when that height was not made: the body stays flat),
 * the shortest strip at least h tall for RA_CK_PRESS and RA_CK_WELL, and the 7 x 8
 * pinstripe tile for RA_CK_PIN (any height). */
const lv_image_dsc_t *ra_classic_tex(int kind, int h);
int ra_classic_is_tex(const void *src);

#ifdef __cplusplus
}}
#endif
#endif
"""


def sheet(textures, path):
    from PIL import Image
    S = 4
    cols = [t for t in textures if t[1] != "BAR" or t[2] in (24, 36, 44, 48, 64)]
    W6 = 48
    wtot = sum(W6 * S + 8 for _ in cols)
    htot = max(h for _, _, h, _ in cols) * S
    im = Image.new("RGB", (wtot, htot), (128, 128, 128))
    x = 0
    for _, _, h, px in cols:
        for y in range(h):
            for xx in range(W6):
                r5, g6, b5 = px[y][xx % len(px[0])]
                c = (r5 * 255 // 31, g6 * 255 // 63, b5 * 255 // 31)
                for dy in range(S):
                    for dx in range(S):
                        im.putpixel((x + xx * S + dx, y * S + dy), c)
        x += W6 * S + 8
    im.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    tex = build()
    c, total = emit_c(tex)
    h = emit_h(total)
    if a.check:
        ok = (OUT / "ra_classic_assets.c").read_text() == c and (OUT / "ra_classic_assets.h").read_text() == h
        print("classic assets", "up to date" if ok else "STALE")
        return 0 if ok else 1
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "ra_classic_assets.c").write_text(c)
    (OUT / "ra_classic_assets.h").write_text(h)
    sheet(tex, OUT / "sheet.png")
    print(f"wrote {len(tex)} textures, {total} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
