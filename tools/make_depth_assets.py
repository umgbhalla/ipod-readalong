#!/usr/bin/env python3
"""make_depth_assets.py - the const depth assets of docs/ux/depth-system.md.

Every shadow, lit-edge gradient, highlight, inner wall and rounded corner the
device draws for depth is made here, once, at build time, from the reference
maths in tools/depth_mockups.py (one light, five levels, 565-exact tones,
ordered dither). The device never computes a blur, a gradient or a dither.

usage: tools/make_depth_assets.py [--check]
  writes ui/ra_depth_assets.c, ui/ra_depth_assets.h and ui/depth/sheet.png
  --check  regenerate in memory and fail on drift, on a banding limit
           (depth-system 7.3) or on a contrast threshold (3.2)

Formats (LVGL 9 software renderer, depth-system section 4):
  A8        shadows and edge profiles, Dark strength. Dark draws them recoloured
            #000000 at opa 255, Light recoloured umber #3A2A18 at opa 115
            (Light = Dark x 0.45, one asset for both themes).
  RGB565    flat or dithered body pieces with no transparent pixel.
  RGB565A8  body pieces with anti-aliased corners (alpha plane after RGB).
Every body and every shadow is a 9-slice (ra_depth9_t): corner cells drawn
once, edge and centre cells tiled (lv_draw_image_dsc_t.tile). A body of fixed
height (segment, band, pill) has no middle row; a body of any height (card,
well, sheet) has a 1 px middle row that tiles down.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import depth_mockups as dm  # noqa: E402

OUT_C = REPO / "ui" / "ra_depth_assets.c"
OUT_H = REPO / "ui" / "ra_depth_assets.h"
OUT_SHEET = REPO / "ui" / "depth" / "sheet.png"
THEMES = ("light", "dark")
MID = 8          # tiled middle cells: two dither periods wide


# --------------------------------------------------------------- body images

def canvas(theme):
    return dm.Canvas(4, 4, theme)


def body_rgba(theme, w, h, r, tone, lit=None, border=None, corners=(1, 1, 1, 1), hi=True):
    """A raised body (Canvas.raised without its shadow) as RGBA: lit-edge
    gradient from <tone>_top to <tone>_bot (dithered, phase at the body
    origin), 1 px <tone>_hi row, optional 1 px border, AA rounded corners."""
    c = canvas(theme)
    D = c.D
    body = c.grad_region(w, h, D[tone + "_top"], D[tone + "_bot"], True, lit)
    inset = 1 if border else 0
    if hi:
        ImageDraw.Draw(body).line([(max(inset, r // 2), inset), (w - 1 - max(inset, r // 2), inset)],
                                  fill=dm.solid(D[tone + "_hi"]))
    mask = c.rrect_mask(w, h, r, corners)
    if border:
        rgb = Image.new("RGB", (w, h), dm.solid(border))
        inner = c.rrect_mask(w - 2, h - 2, max(0, r - 1), corners)
        rgb.paste(body.crop((1, 1, w - 1, h - 1)), (1, 1), inner)
    else:
        rgb = body
    out = rgb.convert("RGBA")
    out.putalpha(mask)
    return out


def well_rgba(theme, w, h, r, kind="press"):
    """L-1 sunk body (Canvas.well): well or accent fill, inner wall from the
    top-left light (4 rows, 2 columns), lit lip on the last row."""
    c = canvas(theme)
    D, R = c.D, c.R
    if kind == "press":
        base, lip = D["well"], D["lip"]
        sh, k = D["shadow"], (dm.LIGHT_K if theme == "light" else 1.0)
    else:
        base = R["accent_fill"] if kind == "accent" else R["accent_down"]
        wall, lip = dm.sunk_tones(base, theme)
        sh, k = (0, 0, 0), 0.55
    base = dm.e565(dm.q565(base))           # flat tones are 565-exact
    body = Image.new("RGB", (w, h), dm.solid(base))
    a = Image.new("L", (w, h), 0)
    ap = a.load()
    for y, v in enumerate(dm.WELL_TOP):
        for x in range(w):
            ap[x, y] = int(round(255 * v * k))
    for x, v in enumerate(dm.WELL_LEFT):
        for y in range(h):
            ap[x, y] = min(255, ap[x, y] + int(round(255 * v * k)))
    body.paste(Image.new("RGB", (w, h), dm.solid(sh)), (0, 0), a)
    ImageDraw.Draw(body).line([(r // 2, h - 1), (w - 1 - r // 2, h - 1)],
                              fill=dm.solid(dm.mix(base, lip, 0.7)))
    # every pixel to its 565 level: the snapshot keeps it bit for bit
    px = body.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = dm.e565(dm.q565(px[x, y]))
    out = body.convert("RGBA")
    out.putalpha(c.rrect_mask(w, h, r))
    return out


# ------------------------------------------------------------------ slicing

class Nine:
    """A 9-slice: cells TL T TR / L C R / BL B BR (None = not drawn)."""

    def __init__(self, name, cells, cl, cr, ct, cb, ext=(0, 0, 0, 0), a8=False):
        self.name, self.cells = name, cells
        self.cl, self.cr, self.ct, self.cb = cl, cr, ct, cb
        self.ext = ext       # left, top, right, bottom: reach past the body
        self.a8 = a8


def slice_body(name, img, cl, cr, ct, cb):
    """img is exactly cl + MID + cr wide and ct + m + cb tall (m 0 or 1)."""
    W, H = img.size
    assert W == cl + MID + cr, (name, W)
    m = H - ct - cb
    assert m in (0, 1), (name, m)
    xs = [(0, cl), (cl, cl + MID), (W - cr, W)]
    ys = [(0, ct), (ct, ct + m), (H - cb, H)]
    cells = []
    for (y0, y1) in ys:
        for (x0, x1) in xs:
            cells.append(img.crop((x0, y0, x1, y1)) if x1 > x0 and y1 > y0 else None)
    return Nine(name, cells, cl, cr, ct, cb)


def trim_alpha(a, pad):
    """Crop an A8 shadow (body at (pad, pad)) to its non-zero pixels; return
    the image and how far it reaches past the body on each side."""
    bb = a.point(lambda v: 255 if v > 0 else 0).getbbox()
    x0, y0, x1, y1 = bb
    return a.crop(bb), (pad - x0, pad - y0, x1 - (a.size[0] - pad), y1 - (a.size[1] - pad))


def shadow_nine(name, lvl, r, h=None, reach=None):
    """Shadow 9-slice of a body of radius r at level lvl (Dark strength).
    h: fixed body height (no middle row); None: any height. The straight
    edge cells come from the middle of a large reference body, so they are
    the true edge profile; corner cells reach past the corner's influence."""
    L = dm.LEVELS[lvl]
    sig = max(L["ks"], L["as_"])
    k = reach if reach is not None else r + int(3 * sig + 0.999) + 2
    bw = 2 * k + 40
    bh = h if h is not None else 2 * k + 40
    a, pad = dm.shadow_alpha(bw, bh, r, lvl, "dark")
    a, (el, et, er, eb) = trim_alpha(a, pad)
    W, H = a.size
    cl, cr = el + k, er + k
    if h is None:
        ct, cb = et + k, eb + k
        mrow = (H // 2, H // 2 + 1)
    else:
        ct, cb = H, 0
        mrow = None
    mx = W // 2 - MID // 2
    cells = [a.crop((0, 0, cl, ct)), a.crop((mx, 0, mx + MID, ct)), a.crop((W - cr, 0, W, ct))]
    if mrow:
        cells += [a.crop((0, mrow[0], cl, mrow[1])), None, a.crop((W - cr, mrow[0], W, mrow[1]))]
        cells += [a.crop((0, H - cb, cl, H)), a.crop((mx, H - cb, mx + MID, H)), a.crop((W - cr, H - cb, W, H))]
    else:
        cells += [None] * 6
    return Nine(name, cells, cl, cr, ct, cb, (el, et, er, eb), a8=True)


def edge_strip(facing, lvl):
    prof = dm.edge_profile(lvl, "dark", facing)
    n = len(prof)
    if facing in ("up", "down"):
        im = Image.new("L", (MID, n))
        for i, v in enumerate(prof):
            row = i if facing == "down" else n - 1 - i
            for x in range(MID):
                im.putpixel((x, row), v)
    else:
        im = Image.new("L", (n, MID))
        for i, v in enumerate(prof):
            col = i if facing == "right" else n - 1 - i
            for y in range(MID):
                im.putpixel((col, y), v)
    return prof, im


# ------------------------------------------------------------------ the set

def bodies(theme):
    c = canvas(theme)
    R = c.R
    out = []
    # L2 segments and the reader's figure row: 44 tall, r6, lit over 44 px
    out.append(slice_body("seg_raised", body_rgba(theme, 6 + MID + 6, 44, 6, "l2", border=R["line_strong"]), 6, 6, 22, 22))
    out.append(slice_body("seg_accent", well_rgba(theme, 6 + MID + 6, 44, 6, "accent"), 6, 6, 22, 22))
    out.append(slice_body("seg_accent_down", well_rgba(theme, 6 + MID + 6, 44, 6, "accent_down"), 6, 6, 22, 22))
    out.append(slice_body("seg_press", well_rgba(theme, 6 + MID + 6, 44, 6, "press"), 6, 6, 22, 22))
    out.append(slice_body("fig_row", body_rgba(theme, 6 + MID + 6, 44, 6, "l2", border=R["line"]), 6, 6, 22, 22))
    # L2 current card: r8, lit over its top 24 px, flat l2_bot below, any height
    out.append(slice_body("card", body_rgba(theme, 8 + MID + 8, 24 + 1 + 8, 8, "l2", lit=24), 8, 8, 24, 8))
    # L4 band (60 tall) and hint card (48 tall): r8, lit over the body, line_strong border
    out.append(slice_body("band", body_rgba(theme, 8 + MID + 8, 60, 8, "l4", border=R["line_strong"]), 8, 8, 30, 30))
    out.append(slice_body("hint", body_rgba(theme, 8 + MID + 8, 48, 8, "l4", border=R["line_strong"]), 8, 8, 24, 24))
    # L4 pill (32 tall, r16, line border): the viewer state pill and toasts
    out.append(slice_body("pill", body_rgba(theme, 16 + MID + 16, 32, 16, "l4", border=R["line"]), 16, 16, 16, 16))
    # L3 sheet (portrait drawer): top corners r12, lit over the top 64 px, any height
    out.append(slice_body("sheet", body_rgba(theme, 12 + MID + 12, 64 + 1, 12, "l3", lit=64, corners=(1, 1, 0, 0)),
                          12, 12, 64, 0))
    # L-1 press wells: r8 (rows) and r12 (44 px icon targets), any height
    out.append(slice_body("well8", well_rgba(theme, 8 + MID + 8, 8 + 1 + 8, 8), 8, 8, 8, 8))
    out.append(slice_body("well12", well_rgba(theme, 12 + MID + 12, 12 + 1 + 12, 12), 12, 12, 12, 12))
    return out


BODY_KINDS = ["seg_raised", "seg_accent", "seg_accent_down", "seg_press", "fig_row", "card", "band", "hint",
              "pill", "sheet", "well8", "well12"]


def shadows():
    return [
        shadow_nine("l2_r6_h44", 2, 6, h=44),
        shadow_nine("l2_r8", 2, 8),
        shadow_nine("l2_r2", 2, 2),
        shadow_nine("l3_r12", 3, 12),
        shadow_nine("l4_r8_h60", 4, 8, h=60),
        shadow_nine("l4_r8_h48", 4, 8, h=48),
        shadow_nine("l4_r16_h32", 4, 16, h=32, reach=16),
    ]


SHADOW_KINDS = ["l2_r6_h44", "l2_r8", "l2_r2", "l3_r12", "l4_r8_h60", "l4_r8_h48", "l4_r16_h32"]
EDGES = [("l1_up", "up", 1), ("l1_left", "left", 1), ("l1_down", "down", 1),
         ("l3_up", "up", 3), ("l3_left", "left", 3), ("l3_down", "down", 3), ("l3_right", "right", 3)]
TONES = ["l1", "l1_hi", "l3_bot", "l3_hi", "well", "shadow"]


# ----------------------------------------------------------------- C output

def c_bytes(name, data, per=24):
    rows = []
    for i in range(0, len(data), per):
        rows.append("    " + ", ".join("0x%02x" % b for b in data[i:i + per]) + ",")
    return "static const uint8_t %s[%d] = {\n%s\n};\n" % (name, len(data), "\n".join(rows))


def enc_rgb565(img):
    px = img.convert("RGBA").load()
    w, h = img.size
    rgb, alpha, opaque = bytearray(), bytearray(), True
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            v = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
            rgb += bytes((v & 0xff, v >> 8))
            alpha.append(a)
            opaque &= a == 255
    return rgb, alpha, opaque


class Emitter:
    def __init__(self):
        self.parts = []
        self.bytes = 0

    def image(self, name, img, a8=False):
        if img is None:
            return "NULL"
        w, h = img.size
        if a8:
            data = bytes(img.convert("L").tobytes())
            cf, stride = "LV_COLOR_FORMAT_A8", w
        else:
            rgb, alpha, opaque = enc_rgb565(img)
            if opaque:
                data, cf = bytes(rgb), "LV_COLOR_FORMAT_RGB565"
            else:
                data, cf = bytes(rgb) + bytes(alpha), "LV_COLOR_FORMAT_RGB565A8"
            stride = w * 2
        self.bytes += len(data)
        self.parts.append(c_bytes(name + "_map", data))
        self.parts.append(
            "static const lv_image_dsc_t %s = {\n"
            "    .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = %s, .w = %d, .h = %d, .stride = %d },\n"
            "    .data_size = %d,\n    .data = %s_map,\n};\n" % (name, cf, w, h, stride, len(data), name))
        return "&" + name

    def nine(self, prefix, n):
        refs = [self.image("%s_%d" % (prefix, i), cell, n.a8) for i, cell in enumerate(n.cells)]
        el, et, er, eb = n.ext
        return ("{ { %s }, %d, %d, %d, %d, %d, %d, %d, %d }" %
                (", ".join(refs), n.cl, n.cr, n.ct, n.cb, el, et, er, eb))


def hexrgb(c):
    return "0x%02X%02X%02X" % tuple(c)


def generate():
    em = Emitter()
    body_rows = {}
    for t in THEMES:
        bs = {b.name: b for b in bodies(t)}
        body_rows[t] = [em.nine("k_%s_%s" % (t, k), bs[k]) for k in BODY_KINDS]
    sh = {s.name: s for s in shadows()}
    shadow_rows = [em.nine("k_sh_%s" % k, sh[k]) for k in SHADOW_KINDS]
    edge_rows, prof_rows = [], []
    for name, facing, lvl in EDGES:
        prof, im = edge_strip(facing, lvl)
        edge_rows.append(em.image("k_edge_%s" % name, im, a8=True))
    # transition profiles (L3, per facing, per theme: Light = Dark x 0.45)
    order = [("down", "RA_DEPTH_DOWN"), ("right", "RA_DEPTH_RIGHT"), ("up", "RA_DEPTH_UP"), ("left", "RA_DEPTH_LEFT")]
    for t in THEMES:
        row = []
        for facing, _ in order:
            prof = dm.edge_profile(3, "dark", facing)
            if t == "light":
                prof = [int(round(v * dm.LIGHT_K)) for v in prof]
            nm = "k_prof_%s_%s" % (t, facing)
            em.parts.append(c_bytes(nm, bytes(prof)))
            em.bytes += len(prof)
            row.append("{ %s, %d }" % (nm, len(prof)))
        prof_rows.append("    { " + ", ".join(row) + " },")
    tone_rows = []
    for t in THEMES:
        D = canvas(t).D
        tone_rows.append("    { " + ", ".join(hexrgb(D[k]) for k in TONES) + " },")

    c = ["/* ra_depth_assets.c - GENERATED by tools/make_depth_assets.py from the maths of",
         " * tools/depth_mockups.py (docs/ux/depth-system.md). Do not edit. Const data only:",
         " * the device never computes a shadow, a gradient or a dither. */",
         '#include "ra_depth_assets.h"', ""]
    c += em.parts
    c.append("const ra_depth9_t ra_depth_bodies[2][RA_DK_COUNT] = {")
    for t in THEMES:
        c.append("    { /* %s */" % t)
        for k, row in zip(BODY_KINDS, body_rows[t]):
            c.append("        %s, /* %s */" % (row, k))
        c.append("    },")
    c.append("};\n")
    c.append("const ra_depth9_t ra_depth_shadows[RA_DS_COUNT] = {")
    for k, row in zip(SHADOW_KINDS, shadow_rows):
        c.append("    %s, /* %s */" % (row, k))
    c.append("};\n")
    c.append("const lv_image_dsc_t *const ra_depth_edges[RA_DE_COUNT] = {")
    for (name, _, _), ref in zip(EDGES, edge_rows):
        c.append("    %s, /* %s */" % (ref, name))
    c.append("};\n")
    c.append("const ra_depth_prof_t ra_depth_profiles[2][4] = {")
    c += prof_rows
    c.append("};\n")
    c.append("const uint32_t ra_depth_tones[2][RA_DT_COUNT] = {")
    c += tone_rows
    c.append("};")
    c.append("")

    h = ["/* ra_depth_assets.h - GENERATED by tools/make_depth_assets.py. Do not edit.",
         " * Const depth assets (docs/ux/depth-system.md sections 3, 4, 10): %d bytes of" % em.bytes,
         " * .rodata, no heap. Index [0] Light, [1] Dark. */",
         "#ifndef RA_DEPTH_ASSETS_H_INCLUDED", "#define RA_DEPTH_ASSETS_H_INCLUDED", "",
         '#include "lvgl.h"', "#include <stdint.h>", "",
         "#ifdef __cplusplus", 'extern "C" {', "#endif", "",
         "#define RA_DEPTH_ASSET_BYTES %d" % em.bytes, "",
         "/* A 9-slice: p[] = TL T TR / L C R / BL B BR (NULL: not drawn). Corner cells",
         " * are drawn once, the others tiled. cl/cr/ct/cb: the cell sizes; el/et/er/eb:",
         " * how far a shadow reaches past its body (0 for bodies). */",
         "typedef struct {",
         "    const lv_image_dsc_t *p[9];",
         "    uint8_t cl, cr, ct, cb;",
         "    uint8_t el, et, er, eb;",
         "} ra_depth9_t;", "",
         "typedef struct { const uint8_t *a; int len; } ra_depth_prof_t;", "",
         "enum {"]
    h += ["    RA_DK_%s," % k.upper() for k in BODY_KINDS] + ["    RA_DK_COUNT", "};", "enum {"]
    h += ["    RA_DS_%s," % k.upper() for k in SHADOW_KINDS] + ["    RA_DS_COUNT", "};", "enum {"]
    h += ["    RA_DE_%s," % n.upper() for n, _, _ in EDGES] + ["    RA_DE_COUNT", "};", "enum {"]
    h += ["    RA_DT_%s," % k.upper() for k in TONES] + ["    RA_DT_COUNT", "};",
          "/* Edge facings (the side of the moving body the light hits or not). */",
          "enum { RA_DEPTH_DOWN, RA_DEPTH_RIGHT, RA_DEPTH_UP, RA_DEPTH_LEFT };", "",
          "extern const ra_depth9_t ra_depth_bodies[2][RA_DK_COUNT];",
          "extern const ra_depth9_t ra_depth_shadows[RA_DS_COUNT];",
          "extern const lv_image_dsc_t *const ra_depth_edges[RA_DE_COUNT];",
          "extern const ra_depth_prof_t ra_depth_profiles[2][4];",
          "extern const uint32_t ra_depth_tones[2][RA_DT_COUNT];", "",
          "#ifdef __cplusplus", "}", "#endif", "#endif", ""]
    return "\n".join(c), "\n".join(h), em.bytes


# --------------------------------------------------------------- the sheet

def compose(n, w, h, theme, shadow=False):
    """Draw a 9-slice into a w x h body (for the sheet and the checks)."""
    W, H = w + n.ext[0] + n.ext[2], h + n.ext[1] + n.ext[3]
    if shadow:
        out = Image.new("L", (W, H), 0)
    else:
        out = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    xs = [(0, n.cl), (n.cl, W - n.cr), (W - n.cr, W)]
    mid_h = H - n.ct - n.cb
    ys = [(0, n.ct), (n.ct, n.ct + max(0, mid_h)), (H - n.cb, H)]
    for k, cell in enumerate(n.cells):
        if cell is None:
            continue
        x0, x1 = xs[k % 3]
        y0, y1 = ys[k // 3]
        if x1 <= x0 or y1 <= y0:
            continue
        cw, ch = cell.size
        for ty in range(y0, y1, ch):
            for tx in range(x0, x1, cw):
                piece = cell.crop((0, 0, min(cw, x1 - tx), min(ch, y1 - ty)))
                out.paste(piece, (tx, ty))
    return out


def sheet():
    rows = []
    for t in THEMES:
        c = dm.Canvas(240, 300, t)
        bs = {b.name: b for b in bodies(t)}
        sh = {s.name: s for s in shadows()}
        shade = dm.hx(dm.DEPTH[t]["shadow"])
        opa = 1.0 if t == "dark" else dm.LIGHT_K

        def put_shadow(name, x, y, w, h):
            n = sh[name]
            a = compose(n, w, h, t, shadow=True).point(lambda v: int(v * opa))
            c.im.paste(Image.new("RGB", a.size, shade), (x - n.ext[0], y - n.ext[1]), a)

        def put_body(name, x, y, w, h):
            img = compose(bs[name], w, h, t)
            c.im.paste(img, (x, y), img)

        put_shadow("l2_r6_h44", 12, 12, 100, 44); put_body("seg_raised", 12, 12, 100, 44)
        put_body("seg_accent", 128, 12, 100, 44)
        put_body("seg_press", 12, 68, 100, 44); put_body("seg_accent_down", 128, 68, 100, 44)
        put_shadow("l2_r8", 12, 124, 216, 60); put_body("card", 12, 124, 216, 60)
        put_shadow("l4_r8_h60", 12, 200, 216, 60); put_body("band", 12, 200, 216, 60)
        put_body("well8", 12, 270, 100, 24)
        put_shadow("l4_r16_h32", 128, 266, 100, 32); put_body("pill", 128, 266, 100, 32)
        rows.append(c.im)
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
    for t in THEMES:
        D, R = dm.Canvas(4, 4, t).D, dm.Canvas(4, 4, t).R
        for a, b, n in (("l2_top", "l2_bot", 44), ("l3_top", "l3_bot", 64), ("l4_top", "l4_bot", 60),
                        ("l4_top", "l4_bot", 32)):
            m = dm.band_metrics(D[a], D[b], n)
            if m["err_dit"] > 1.5:
                bad.append("%s %s..%s over %d: dithered error %.2f > 1.5" % (t, a, b, n, m["err_dit"]))
        for fill in ("l1", "l2_bot", "l3_bot", "l4_bot", "well"):
            for role, need in (("ink", 7), ("ink_body", 7), ("ink_soft", 4.5), ("accent", 4.5),
                               ("ink_faint", 3), ("line_strong", 3)):
                cr = dm.contrast(R[role], D[fill])
                if cr < need - 0.005:
                    bad.append("%s %s on %s: %.2f < %s" % (t, role, fill, cr, need))
    return bad


def main(argv):
    c_src, h_src, nbytes = generate()
    if "--check" in argv:
        bad = check(c_src, h_src)
        for b in bad:
            print("FAIL", b)
        print("depth assets: %d bytes, %s" % (nbytes, "drift or limit" if bad else "ok"))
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
