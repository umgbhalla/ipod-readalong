#!/usr/bin/env python3
"""make_depth_assets.py - the const assets of the component system
(docs/ux/components.md sections 2 and 7).

Every anti-aliased corner, hairline ring, lit rim, focus ring, shadow, edge
profile and fade the device draws for a component is made here, once, at
build time, from the reference maths of tools/component_mockups.py (the
approved mockups: 4x supersampled rounded-rect masks, two-layer Gaussian
elevations with one light straight above, Dark = Light x 2.2). The device
never computes a blur, a curve or a gradient for a body: ui/ra_comp.c only
places these with lv_draw_image (A8, recoloured to the role colour of the
current theme and accent) and plain rectangle fills.

usage: tools/make_depth_assets.py [--check]
  writes ui/ra_depth_assets.c, ui/ra_depth_assets.h and ui/depth/sheet.png
  --check  regenerate in memory and fail on drift, on a corner cell that is
           not the 4x mask (the anti-alias gate), on a shadow whose Light use
           is not Dark / 2.2 within 1 LSB, or on a contrast failure of the
           Graphite palette (components.md 5)

Everything is A8 and accent- and theme-independent (one set for every
palette): a body corner is the r x r quarter of the 4x mask, recoloured to
the fill role; its edge ring and lit rim are their own r x r masks drawn over
it at the role's opacity; a shadow is a 9-slice at Dark strength, drawn at
opa 255 in Dark and 116 (= 255 / 2.2) in Light. Straight edges and centres
are rectangles and need no asset.
"""
import math
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import component_mockups as cm  # noqa: E402

OUT_C = REPO / "ui" / "ra_depth_assets.c"
OUT_H = REPO / "ui" / "ra_depth_assets.h"
OUT_SHEET = REPO / "ui" / "depth" / "sheet.png"
MID = 8                 # tiled middle cells of a shadow 9-slice
DARK_K = 2.2            # Dark shadow strength over Light (components.md 1.2)
LIGHT_OPA = int(round(255 / DARK_K))   # 116

# Radii with corner, ring and rim masks (components.md 1.3 and 3): xs 2,
# s 4, m 8, track 10, l 12, disc 28 (14), xl 16, pill / disc 40 (20).
RADII = [2, 4, 8, 10, 12, 14, 16, 20]
# Focus rings: 2 px, 2 px outside the body, radius body + 2.
FOCUS = [10, 14, 22]
# Shadows: name, level, radius, corners (TL, TR, BR, BL as PIL), fixed body
# height (None: any height).
SHADOWS = [
    ("e1_r4", 1, 4, (1, 1, 1, 1), None),      # cover
    ("e1_r8", 1, 8, (1, 1, 1, 1), None),      # segmented thumb, text button
    ("e2_r12", 2, 12, (1, 1, 1, 1), None),    # card
    ("e3_r16_top", 3, 16, (1, 1, 0, 0), None),   # portrait sheet (bottom off screen)
    ("e3_r16_left", 3, 16, (1, 0, 0, 1), None),  # landscape sheet (enters from the right)
    ("e4_r20_h40", 4, 20, (1, 1, 1, 1), 40),  # pill
    ("e4_r12", 4, 12, (1, 1, 1, 1), None),    # toast / band / hint card
    # A pressed body sinks a level and keeps its radius (components.md 1.7):
    # its shadow must be made for that radius or a rounder one, never a
    # tighter one (ra_comp.c shadow_kind).
    ("e1_r12", 1, 12, (1, 1, 1, 1), None),    # pressed book card (E2), band (E4)
    ("e1_r16", 1, 16, (1, 1, 1, 1), None),    # pressed notice pill (E4 r16)
    ("e1_r20_h40", 1, 20, (1, 1, 1, 1), 40),  # pressed pill (E4 r20 h40)
]
FADES = [24, 40, 56]    # paper fades, alpha t^1.4 (components.md 3.1)


# ------------------------------------------------------------------ masks

def mask(w, h, r, corners=(1, 1, 1, 1)):
    return cm.rmask(w, h, r, corners)


def quarters(m, r):
    """TL, TR, BL, BR r x r cells of a mask at least 2r x 2r."""
    w, h = m.size
    return [m.crop((0, 0, r, r)), m.crop((w - r, 0, w, r)),
            m.crop((0, h - r, r, h)), m.crop((w - r, h - r, w, h))]


def corner_set(r):
    n = 2 * r + 4
    m = mask(n, n, r)
    ring = cm.ring(n, n, r)
    rim = cm.rim(m, 1)
    return quarters(m, r), quarters(ring, r), quarters(rim, r)[:2] + [None, None]


def focus_set(R):
    """2 px ring of outer radius R (its body is R - 2 inside, 2 px gap)."""
    n = 2 * R + 4
    outer = mask(n, n, R)
    inner = Image.new("L", (n, n), 0)
    inner.paste(mask(n - 4, n - 4, R - 2), (2, 2))
    return quarters(ImageChops.subtract(outer, inner), R)


# ---------------------------------------------------------------- shadows

def shadow_a8(w, h, r, lvl, corners):
    """The mockup's shadow (component_mockups.shadow) at Dark strength as an
    A8 image with the body at (pad, pad)."""
    (dy, ks, ko), (as_, ao) = cm.ELEV[lvl]
    pad = int(3 * max(ks, as_)) + abs(dy) + 2
    base = mask(w, h, r, corners)
    acc = Image.new("L", (w + 2 * pad, h + 2 * pad), 0)
    for off, sig, op in ((dy, ks, ko), (0, as_, ao)):
        m = Image.new("L", acc.size, 0)
        m.paste(base, (pad, pad + off))
        m = m.filter(ImageFilter.GaussianBlur(sig))
        acc = ImageChops.add(acc, cm.scale_mask(m, min(1.0, op * DARK_K)))
    return acc, pad


class Nine:
    def __init__(self, name, cells, cl, cr, ct, cb, ext):
        self.name, self.cells = name, cells
        self.cl, self.cr, self.ct, self.cb = cl, cr, ct, cb
        self.ext = ext


def shadow_nine(name, lvl, r, corners, fixed_h):
    (dy, ks, ko), (as_, ao) = cm.ELEV[lvl]
    reach = int(3 * max(ks, as_)) + abs(dy) + 2
    k = r + reach                      # how far inside the body the 2-D part goes
    bw = 2 * k + 40
    bh = fixed_h if fixed_h else 2 * k + 40
    a, pad = shadow_a8(bw, bh, r, lvl, corners)
    bb = a.point(lambda v: 255 if v > 1 else 0).getbbox()
    x0, y0, x1, y1 = bb
    a = a.crop(bb)
    el, et = pad - x0, pad - y0
    er, eb = x1 - (pad + bw), y1 - (pad + bh)
    W, H = a.size
    cl, cr = el + min(k, bw // 2), er + min(k, bw // 2)
    mx = W // 2 - MID // 2
    if fixed_h:
        ct, cb = H, 0
        cells = [a.crop((0, 0, cl, H)), a.crop((mx, 0, mx + MID, H)), a.crop((W - cr, 0, W, H))] + [None] * 6
    else:
        ct, cb = et + k, eb + k
        my = H // 2
        cells = [a.crop((0, 0, cl, ct)), a.crop((mx, 0, mx + MID, ct)), a.crop((W - cr, 0, W, ct)),
                 a.crop((0, my, cl, my + 1)), None, a.crop((W - cr, my, W, my + 1)),
                 a.crop((0, H - cb, cl, H)), a.crop((mx, H - cb, mx + MID, H)), a.crop((W - cr, H - cb, W, H))]
    return Nine(name, cells, cl, cr, ct, cb, (el, et, max(0, er), max(0, eb)))


def edge_profile(lvl, facing, theme):
    """1-D A8 profile outside a straight edge of a body at lvl, nearest the
    edge first (the transition blit and the raised header use it). Light is
    Dark / 2.2, as the shadows are drawn."""
    a, pad = shadow_a8(120, 120, 0, lvl, (0, 0, 0, 0))
    W, H = a.size
    if facing == "down":
        prof = [a.getpixel((W // 2, pad + 120 + i)) for i in range(pad)]
    elif facing == "up":
        prof = [a.getpixel((W // 2, pad - 1 - i)) for i in range(pad)]
    elif facing == "right":
        prof = [a.getpixel((pad + 120 + i, H // 2)) for i in range(pad)]
    else:
        prof = [a.getpixel((pad - 1 - i, H // 2)) for i in range(pad)]
    if theme == "light":
        prof = [int(round(v / DARK_K)) for v in prof]
    while prof and prof[-1] <= 1:
        prof.pop()
    return prof


def fade(n):
    """Paper fade of n px: alpha 255 at the screen edge (index 0) to 0 at the
    content side, t^1.4 as the mockups (components.md 3.1)."""
    out = []
    for i in range(n):
        t = 1.0 - (i + 0.5) / n           # 1 at the edge
        out.append(int(round(255 * t ** 1.4)))
    return out


# ------------------------------------------------------------------ C output

def c_bytes(name, data, per=24):
    rows = []
    for i in range(0, len(data), per):
        rows.append("    " + ", ".join("0x%02x" % b for b in data[i:i + per]) + ",")
    return "static const uint8_t %s[%d] = {\n%s\n};\n" % (name, len(data), "\n".join(rows))


class Emitter:
    def __init__(self):
        self.parts = []
        self.bytes = 0

    def image(self, name, img):
        if img is None:
            return "NULL"
        w, h = img.size
        data = bytes(img.convert("L").tobytes())
        self.bytes += len(data)
        self.parts.append(c_bytes(name + "_map", data))
        self.parts.append(
            "static const lv_image_dsc_t %s = {\n"
            "    .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = %d, .h = %d, .stride = %d },\n"
            "    .data_size = %d,\n    .data = %s_map,\n};\n" % (name, w, h, w, len(data), name))
        return "&" + name

    def arr(self, name, data):
        self.parts.append(c_bytes(name, bytes(data)))
        self.bytes += len(data)
        return name

    def nine(self, prefix, n):
        refs = [self.image("%s_%d" % (prefix, i), cell) for i, cell in enumerate(n.cells)]
        el, et, er, eb = n.ext
        return ("{ { %s }, %d, %d, %d, %d, %d, %d, %d, %d }" %
                (", ".join(refs), n.cl, n.cr, n.ct, n.cb, el, et, er, eb))


def generate():
    em = Emitter()
    corner_rows = []
    for r in RADII:
        body, ring, rim = corner_set(r)
        refs = []
        for kind, cells in (("m", body), ("e", ring), ("h", rim)):
            refs.append("{ " + ", ".join(em.image("k_%s%d_%d" % (kind, r, i), c) for i, c in enumerate(cells)) + " }")
        corner_rows.append("    { %d, %s }," % (r, ", ".join(refs)))
    focus_rows = []
    for R in FOCUS:
        cells = focus_set(R)
        focus_rows.append("    { %d, { %s } }," % (R, ", ".join(em.image("k_f%d_%d" % (R, i), c) for i, c in enumerate(cells))))
    shadow_rows = []
    for name, lvl, r, corners, fh in SHADOWS:
        shadow_rows.append("    %s, /* %s */" % (em.nine("k_sh_%s" % name, shadow_nine(name, lvl, r, corners, fh)), name))
    prof_rows = []
    order = ["down", "right", "up", "left"]
    for t in ("light", "dark"):
        row = []
        for lvl in (1, 3):
            for f in order:
                p = edge_profile(lvl, f, t)
                nm = em.arr("k_prof_%s_e%d_%s" % (t, lvl, f), p if p else [0])
                row.append("{ %s, %d }" % (nm, len(p)))
        prof_rows.append("    { " + ", ".join(row) + " },")
    fade_rows = []
    for n in FADES:
        fade_rows.append("    { %s, %d }," % (em.arr("k_fade_%d" % n, fade(n)), n))

    c = ["/* ra_depth_assets.c - GENERATED by tools/make_depth_assets.py from the maths of",
         " * tools/component_mockups.py (docs/ux/components.md 2 and 7). Do not edit. Const",
         " * A8 data only: the device never computes a curve, a shadow or a fade. */",
         '#include "ra_depth_assets.h"', ""]
    c += em.parts
    c.append("const ra_corner_t ra_depth_corners[RA_CORNER_COUNT] = {")
    c += corner_rows
    c.append("};\n")
    c.append("const ra_focus_t ra_depth_focus[RA_FOCUS_COUNT] = {")
    c += focus_rows
    c.append("};\n")
    c.append("const ra_depth9_t ra_depth_shadows[RA_DS_COUNT] = {")
    c += shadow_rows
    c.append("};\n")
    c.append("/* [theme][E1 down, right, up, left, E3 down, right, up, left] */")
    c.append("const ra_depth_prof_t ra_depth_profiles[2][8] = {")
    c += prof_rows
    c.append("};\n")
    c.append("const ra_depth_prof_t ra_depth_fades[RA_FADE_COUNT] = {")
    c += fade_rows
    c.append("};")
    c.append("")

    h = ["/* ra_depth_assets.h - GENERATED by tools/make_depth_assets.py. Do not edit.",
         " * Const component assets (docs/ux/components.md 7): %d bytes of .rodata, A8," % em.bytes,
         " * one set for every theme and accent, no heap. */",
         "#ifndef RA_DEPTH_ASSETS_H_INCLUDED", "#define RA_DEPTH_ASSETS_H_INCLUDED", "",
         '#include "lvgl.h"', "#include <stdint.h>", "",
         "#ifdef __cplusplus", 'extern "C" {', "#endif", "",
         "#define RA_DEPTH_ASSET_BYTES %d" % em.bytes,
         "#define RA_DEPTH_LIGHT_SHADOW_OPA %d   /* 255 / 2.2: Light draws the Dark-strength shadows at this */" % LIGHT_OPA,
         "",
         "/* A 9-slice: p[] = TL T TR / L C R / BL B BR (NULL: not drawn). Corner cells",
         " * are drawn once, the others tiled. cl/cr/ct/cb: the cell sizes; el/et/er/eb:",
         " * how far the shadow reaches past its body. */",
         "typedef struct {",
         "    const lv_image_dsc_t *p[9];",
         "    uint8_t cl, cr, ct, cb;",
         "    uint8_t el, et, er, eb;",
         "} ra_depth9_t;", "",
         "/* One radius: r x r quarters TL, TR, BL, BR of the 4x mask (m), of the 1 px",
         " * hairline ring (e) and of the 1 px lit top rim (h; TL, TR only). */",
         "typedef struct {",
         "    uint8_t r;",
         "    const lv_image_dsc_t *m[4], *e[4], *h[4];",
         "} ra_corner_t;", "",
         "/* A 2 px focus ring of outer radius r: quarters TL, TR, BL, BR. */",
         "typedef struct { uint8_t r; const lv_image_dsc_t *q[4]; } ra_focus_t;", "",
         "typedef struct { const uint8_t *a; int len; } ra_depth_prof_t;", "",
         "enum {"]
    h += ["    RA_CORNER_R%d," % r for r in RADII] + ["    RA_CORNER_COUNT", "};", "enum {"]
    h += ["    RA_FOCUS_R%d," % r for r in FOCUS] + ["    RA_FOCUS_COUNT", "};", "enum {"]
    h += ["    RA_DS_%s," % n.upper() for n, _, _, _, _ in SHADOWS] + ["    RA_DS_COUNT", "};", "enum {"]
    h += ["    RA_FADE_%d," % n for n in FADES] + ["    RA_FADE_COUNT", "};",
          "/* Edge facings (the side of the body the profile lies on). */",
          "enum { RA_DEPTH_DOWN, RA_DEPTH_RIGHT, RA_DEPTH_UP, RA_DEPTH_LEFT };", "",
          "extern const ra_corner_t ra_depth_corners[RA_CORNER_COUNT];",
          "extern const ra_focus_t ra_depth_focus[RA_FOCUS_COUNT];",
          "extern const ra_depth9_t ra_depth_shadows[RA_DS_COUNT];",
          "extern const ra_depth_prof_t ra_depth_profiles[2][8];",
          "extern const ra_depth_prof_t ra_depth_fades[RA_FADE_COUNT];", "",
          "#ifdef __cplusplus", "}", "#endif", "#endif", ""]
    return "\n".join(c), "\n".join(h), em.bytes


# --------------------------------------------------------------- the sheet

def compose(n, w, h):
    W, H = w + n.ext[0] + n.ext[2], h + n.ext[1] + n.ext[3]
    out = Image.new("L", (W, H), 0)
    xs = [(0, n.cl), (n.cl, W - n.cr), (W - n.cr, W)]
    ys = [(0, n.ct), (n.ct, H - n.cb), (H - n.cb, H)]
    for k, cell in enumerate(n.cells):
        if cell is None:
            continue
        x0, x1 = xs[k % 3]
        y0, y1 = ys[k // 3]
        if x1 <= x0 or y1 <= y0:
            continue
        cw, ch = cell.size
        corner = (k % 3) != 1 and (k // 3) != 1
        if corner:
            px = x0 if k % 3 == 0 else x1 - cw
            py = y0 if k // 3 == 0 else y1 - ch
            out.paste(cell, (px, py))
            continue
        for ty in range(y0, y1, ch):
            for tx in range(x0, x1, cw):
                out.paste(cell.crop((0, 0, min(cw, x1 - tx), min(ch, y1 - ty))), (tx, ty))
    return out


def sheet():
    p = cm.PALETTES[0]
    rows = []
    for t in ("light", "dark"):
        T = cm.theme(p, t)
        im = Image.new("RGB", (240, 300), T["paper"])
        shs = {n: shadow_nine(n, l, r, c, fh) for n, l, r, c, fh in SHADOWS}
        opa = 1.0 if t == "dark" else 1 / DARK_K

        def put(name, x, y, w, h, fill, r, corners=(1, 1, 1, 1)):
            n = shs[name]
            a = compose(n, w, h).point(lambda v: int(round(v * opa)))
            im.paste(Image.new("RGB", a.size, T["shadow"]), (x - n.ext[0], y - n.ext[1]), a)
            cm.fill_mask(im, fill, mask(w, h, r, corners), (x, y))
            if T["edge"][1] > 0:
                cm.fill_mask(im, T["edge"][0], cm.ring(w, h, r, corners), (x, y), T["edge"][1])
            if T["hi"][1] > 0:
                cm.fill_mask(im, T["hi"][0], cm.rim(mask(w, h, r, corners), 1), (x, y), T["hi"][1])

        put("e2_r12", 16, 16, 208, 100, T["raised"], 12)
        put("e1_r4", 28, 32, 48, 68, T["raised"], 4)
        put("e4_r20_h40", 50, 136, 140, 40, T["float"], 20)
        put("e4_r12", 16, 196, 208, 48, T["float"], 12)
        put("e3_r16_top", 0, 264, 240, 60, T["sheet"], 16, (1, 1, 0, 0))
        rows.append(cm.to565(im))
    out = Image.new("RGB", (480, 300))
    out.paste(rows[0], (0, 0))
    out.paste(rows[1], (240, 0))
    return out.resize((960, 600), Image.NEAREST)


# --------------------------------------------------------------- checks

def check(c_src, h_src):
    bad = []
    if OUT_C.exists() and OUT_C.read_text() != c_src:
        bad.append("ui/ra_depth_assets.c drifted from the generator")
    if OUT_H.exists() and OUT_H.read_text() != h_src:
        bad.append("ui/ra_depth_assets.h drifted from the generator")
    # anti-alias gate: every corner quarter is the 4x box-filtered mask
    for r in RADII:
        body, _, _ = corner_set(r)
        ref = mask(2 * r + 4, 2 * r + 4, r)
        if body[0].tobytes() != ref.crop((0, 0, r, r)).tobytes():
            bad.append("corner r%d is not the 4x mask" % r)
        vals = set(body[0].getdata())
        if r >= 4 and len(vals - {0, 255}) < 2:
            bad.append("corner r%d has no anti-aliased pixels" % r)
    # Light = Dark / 2.2 within 1 LSB (drawn at opa 116)
    for v in range(256):
        if abs(v * LIGHT_OPA / 255 - v / DARK_K) > 1.0:
            bad.append("light opa %d does not give Dark / 2.2 at %d" % (LIGHT_OPA, v))
            break
    # contrast of the palette the assets serve
    _, fails = cm.report(cm.PALETTES[0])
    bad += ["contrast: " + f for f in fails]
    return bad


def main(argv):
    c_src, h_src, nbytes = generate()
    if "--check" in argv:
        bad = check(c_src, h_src)
        for b in bad:
            print("FAIL", b)
        print("component assets: %d bytes, %s" % (nbytes, "FAIL" if bad else "ok"))
        return 1 if bad else 0
    OUT_C.write_text(c_src)
    OUT_H.write_text(h_src)
    OUT_SHEET.parent.mkdir(parents=True, exist_ok=True)
    sheet().save(OUT_SHEET)
    print("wrote %s, %s (%d bytes), %s" % (OUT_C.relative_to(REPO), OUT_H.relative_to(REPO), nbytes,
                                          OUT_SHEET.relative_to(REPO)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
