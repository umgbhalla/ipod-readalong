#!/usr/bin/env python3
"""depth_mockups.py - ReadAlong depth system reference (docs/ux/depth-system.md).

Builds every depth asset the way tools/make_depth_assets.py will (565-exact
fills, ordered-dither gradient strips, A8 shadow 9-slices and edge profiles,
the sunk press well, the paper grain tile), prints the numbers the doc quotes
(asset bytes, contrast pairs, shadow profiles, banding before and after
dithering) and renders mockups of every screen of landscape-spec Rev 3 / Rev 4
(text page + state bar, the drawer as the only control surface, full-screen
Library / Contents / Settings with a compact header, figure viewer) in
portrait 240 x 432 and landscape 432 x 240, Light and Dark.

usage: tools/depth_mockups.py OUTDIR [--report] [--scale N]
  OUTDIR    gets depth-<screen>-<orient>-<theme>.png (1x, true pixels) and
            depth-sheet-<portrait|landscape>.png (all screens, scaled)
  --report  print the asset, contrast, profile and banding tables (markdown)

Pure Python + Pillow; icons come from ui/icons/src through tools/make_icons.py.
Nothing here runs on the device: the device gets const data only.
"""
import math
import random
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import make_icons  # noqa: E402

# ---------------------------------------------------------------- colour math

def hx(s):
    s = s.lstrip("#")
    return (int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16))


def to_hex(c):
    return "#%02X%02X%02X" % tuple(c)


def q565(c):
    """8-bit RGB -> the RGB565 levels LVGL's snapshot (and the asset tool) stores."""
    r, g, b = c
    return (r >> 3, g >> 2, b >> 3)


def e565(l):
    """RGB565 levels -> XRGB8888 the way LVGL and ra_transition expand them."""
    r, g, b = l
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def solid(c):
    """A solid fill as LVGL draws it at rest (XRGB8888): the design value."""
    return tuple(c)


def trunc565(c):
    """What a solid fill becomes in an RGB565 transition snapshot (LVGL truncates)."""
    return e565(q565(c))


def lab(c):
    def f(t):
        return t ** (1 / 3) if t > 216 / 24389 else (24389 / 27 * t + 16) / 116
    r, g, b = (lin(v) for v in c)
    X = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047
    Y = 0.2126 * r + 0.7152 * g + 0.0722 * b
    Z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883
    fx, fy, fz = f(X), f(Y), f(Z)
    return (116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz))


def de76(a, b):
    la, lb = lab(a), lab(b)
    return math.sqrt(sum((la[i] - lb[i]) ** 2 for i in range(3)))


def snap(c):
    """The 565-exact colour nearest in CIELAB (used only for the advisory table)."""
    best = None
    for dr in (-1, 0, 1):
        for dg in (-1, 0, 1):
            for db in (-1, 0, 1):
                r, g, b = q565(c)
                l = (min(31, max(0, r + dr)), min(63, max(0, g + dg)), min(31, max(0, b + db)))
                e = e565(l)
                d = de76(e, c)
                if best is None or d < best[0]:
                    best = (d, e)
    return best[1]


def u16(c):
    r, g, b = q565(c)
    return (r << 11) | (g << 5) | b


def lin(v):
    v /= 255.0
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def lum(c):
    return 0.2126 * lin(c[0]) + 0.7152 * lin(c[1]) + 0.0722 * lin(c[2])


def contrast(a, b):
    la, lb = lum(a), lum(b)
    if la < lb:
        la, lb = lb, la
    return (la + 0.05) / (lb + 0.05)


def mix(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def over(dst, src, a):
    return tuple(int(round(dst[i] * (1 - a) + src[i] * a)) for i in range(3))


# ------------------------------------------------------------------- palettes
# polish-spec section 3 roles (ui/ra_theme.c), unchanged.
ROLES = {
    "light": dict(paper="F6F0E4", surface="EDE5D4", line="D6C9B0", line_strong="887D69", ink="2A2520",
                  ink_body="332C25", ink_soft="6E6455", ink_faint="857964", accent="4A5E73",
                  accent_fill="4A5E72", accent_down="394A5C", on_accent="FFFAF0", mark_tint="DCE4EB",
                  mark_ink="1F1B17", mark_bar="4A5E74", track="DDD0B8", warn="9A4A1E"),
    "dark": dict(paper="1B1916", surface="25221E", line="3A352E", line_strong="7A7163", ink="F2EADB",
                 ink_body="D6CCBA", ink_soft="A99E8C", ink_faint="7A7062", accent="9DB4CC",
                 accent_fill="3D5166", accent_down="2C3B4B", on_accent="F4ECDE", mark_tint="2A3440",
                 mark_ink="F6EFE2", mark_bar="9DB4CD", track="3A342C", warn="E0A070"),
}

# Depth tones (docs/ux/depth-system.md section 3.2). Design hex, drawn as
# XRGB8888 at rest. Every tone drawn as a plain lv_draw_fill (l1, the flat
# body below a lit edge l2_bot / l3_bot, the well centre) is snapped to its
# nearest RGB565 level in CIELAB by snap() at load, so a snapshot keeps it.
DEPTH = {
    "light": dict(
        l1="FFF7EF", l1_hi="FFFFFF",                       # state bar / rail / scrolled header
        l2_top="FDFAF5", l2_bot="F7EBDE", l2_hi="FFFFFF",  # segments, cards, figure row
        l3_top="FDFAF5", l3_bot="F7F3E7", l3_hi="FFFFFF",  # drawer, a moving page
        l4_top="FEFCF8", l4_bot="F5F0E6", l4_hi="FFFFFF",  # band, toast, viewer pill
        well="EFE3D6", lip="FBF8F2",                       # a pressed (sunk) control
        shadow="3A2A18",                                   # warm umber, never black on cream
        grain_d=(0, -1, 0), grain_l=(0, 1, 0),
    ),
    "dark": dict(
        l1="23201C", l1_hi="37322C",
        l2_top="2A2723", l2_bot="24211D", l2_hi="453F37",
        l3_top="2A2723", l3_bot="221F1B", l3_hi="413B34",
        l4_top="2A2723", l4_bot="25221E", l4_hi="4A433B",
        well="161411", lip="302B26",
        shadow="000000",
        grain_d=(0, -1, 0), grain_l=(0, 1, 0),
    ),
}
for _t in DEPTH.values():
    for _k in ("l1", "l2_bot", "l3_bot", "well"):
        _t[_k] = to_hex(snap(hx(_t[_k])))[1:]

# Elevation: virtual height z (px); key shadow offset (dx, dy) away from the
# top-left light, key blur sigma and opacity; ambient (all-round, unoffset)
# blur sigma and opacity. Opacities are Dark (black). Light draws the same A8
# asset recoloured umber at image_opa LIGHT_OPA, so Light = Dark x LIGHT_K.
LIGHT_K = 0.45
LIGHT_OPA = round(255 * LIGHT_K)   # 115
LEVELS = {
    1: dict(z=1, dx=0, dy=1, ks=1.2, kd=0.30, as_=2.4, ad=0.78),
    2: dict(z=3, dx=1, dy=2, ks=1.6, kd=0.62, as_=1.0, ad=0.34),
    3: dict(z=8, dx=2, dy=4, ks=5.0, kd=0.62, as_=4.0, ad=0.86),
    4: dict(z=12, dx=3, dy=6, ks=6.0, kd=0.72, as_=3.0, ad=0.52),
}
for _L in LEVELS.values():
    _L["ko"] = (_L["kd"] * LIGHT_K, _L["kd"])
    _L["ao"] = (_L["ad"] * LIGHT_K, _L["ad"])
DIM = {"light": 0.75, "dark": 0.75}   # page under a sheet at full cover: x0.75 (25% dim, Rev 3)

# The sunk well's inner shadow (A8 over the well fill, from the top-left
# light): rows from the top edge, columns from the left edge, Dark opacity.
WELL_TOP = (0.62, 0.34, 0.14, 0.05)
WELL_LEFT = (0.36, 0.12)

BAYER4 = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def sunk_tones(base, theme):
    """A selected (accent) segment's inner wall and lit lip, from its fill:
    wall = base x 0.72, lip = base + 14% (Light) / 10% (Dark) toward white."""
    base = tuple(base)
    wall = tuple(int(round(v * 0.72)) for v in base)
    t = 0.14 if theme == "light" else 0.10
    lip = tuple(int(round(v + (255 - v) * t)) for v in base)
    return wall, lip

def dither_px(c, x, y):
    """Ordered (Bayer 4x4) dither of an ideal float colour to a 565-exact colour."""
    t = (BAYER4[y & 3][x & 3] + 0.5) / 16.0
    r = min(31, int(math.floor(c[0] * 31 / 255 + t)))
    g = min(63, int(math.floor(c[1] * 63 / 255 + t)))
    b = min(31, int(math.floor(c[2] * 31 / 255 + t)))
    return e565((r, g, b))


def nearest_px(c):
    r = min(31, int(round(c[0] * 31 / 255)))
    g = min(63, int(round(c[1] * 63 / 255)))
    b = min(31, int(round(c[2] * 31 / 255)))
    return e565((r, g, b))


def grad_ideal(a, b, n):
    return [tuple(a[i] + (b[i] - a[i]) * (k / max(1, n - 1)) for i in range(3)) for k in range(n)]


def grad_strip(a, b, n, vertical=True, dither=True):
    """A 4-wide (vertical) or 4-tall (horizontal) RGB565 strip, tiled along the
    other axis. Its pattern is anchored to screen x & 3, y & 3."""
    ideal = grad_ideal(a, b, n)
    w, h = (4, n) if vertical else (n, 4)
    im = Image.new("RGB", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            c = ideal[y] if vertical else ideal[x]
            px[x, y] = dither_px(c, x, y) if dither else nearest_px(c)
    return im


def band_metrics(a, b, n):
    """Low-pass error (8-bit units, worst channel) of undithered vs dithered."""
    ideal = grad_ideal(a, b, n)
    und = [nearest_px(c) for c in ideal]
    st = grad_strip(a, b, n).load()
    # undithered: distinct steps and the tallest flat run
    runs, cur, steps = [], 1, 1
    for k in range(1, n):
        if und[k] == und[k - 1]:
            cur += 1
        else:
            runs.append(cur)
            cur = 1
            steps += 1
    runs.append(cur)
    def lp_err(get):
        worst = 0.0
        for y in range(1, n - 1):
            for ch in range(3):
                s = 0.0
                cnt = 0
                for yy in range(max(0, y - 2), min(n, y + 2)):
                    for x in range(4):
                        s += get(x, yy)[ch]
                        cnt += 1
                worst = max(worst, abs(s / cnt - sum(ideal[yy][ch] for yy in range(max(0, y - 2), min(n, y + 2))) / (cnt / 4)))
        return worst
    e_und = lp_err(lambda x, y: und[y])
    e_dit = lp_err(lambda x, y: st[x, y])
    return dict(steps=steps, max_run=max(runs), err_und=e_und, err_dit=e_dit)


def grain_tile(theme, size=(64, 32), seed=1207):
    """Paper grain: 64 x 32, every pixel a 565 level (stored XRGB8888) over the 565-exact paper. Sparse +-1 LSB
    green speckle, clustered in 2-px fibres, so 8-px groups stay mostly flat."""
    D = DEPTH[theme]
    base = snap(hx(ROLES[theme]["paper"]))  # the grain needs a 565 base: the page under it is the tile
    lv = q565(base)
    rnd = random.Random(seed)
    W_, H_ = size
    im = Image.new("RGB", size, base)
    px = im.load()
    # At most one fibre per row, inside one 8-px-aligned group, so at least
    # 3 of the 4 groups in every row stay flat (the blit's solid-run path).
    p_row = 0.70 if theme == "light" else 0.55
    for y in range(H_):
        if rnd.random() >= p_row:
            continue
        g0 = 8 * rnd.randrange(W_ // 8)
        n = rnd.choice((2, 2, 3, 4))
        x = g0 + rnd.randrange(8 - n + 1)
        d = D["grain_d"] if rnd.random() < 0.62 else D["grain_l"]
        L = (lv[0] + d[0], lv[1] + d[1], lv[2] + d[2])
        for k in range(n):
            px[x + k, y] = e565(L)
    return im


def tile(dst, src, box):
    x0, y0, x1, y1 = box
    w, h = src.size
    region = Image.new("RGB", (x1 - x0, y1 - y0))
    # anchor to screen coordinates so a tile is continuous across objects
    sx = (x0 // w) * w
    sy = (y0 // h) * h
    for ty in range(sy, y1, h):
        for tx in range(sx, x1, w):
            region.paste(src, (tx - x0, ty - y0))
    dst.paste(region, (x0, y0))


# --------------------------------------------------------------- shadow math

def shadow_alpha(w, h, r, lvl, theme, pad=None):
    """A8 shadow of a w x h rounded rect (radius r) at level lvl, as an image
    (w + 2*pad) x (h + 2*pad) with the rect at (pad, pad). Key + ambient."""
    L = LEVELS[lvl]
    ti = 0 if theme == "light" else 1
    if pad is None:
        pad = int(math.ceil(max(abs(L["dx"]), abs(L["dy"])) + 3 * max(L["ks"], L["as_"]))) + 1
    W, H = w + 2 * pad, h + 2 * pad

    def blur_rect(dx, dy, s, opa):
        m = Image.new("L", (W, H), 0)
        ImageDraw.Draw(m).rounded_rectangle([pad + dx, pad + dy, pad + dx + w - 1, pad + dy + h - 1], r, fill=255)
        if s > 0:
            m = m.filter(ImageFilter.GaussianBlur(s))
        return m.point(lambda v: int(round(v * opa)))

    k = blur_rect(L["dx"], L["dy"], L["ks"], L["ko"][ti])
    a = blur_rect(0, 0, L["as_"], L["ao"][ti])
    kp, ap = k.load(), a.load()
    out = Image.new("L", (W, H), 0)
    op = out.load()
    for y in range(H):
        for x in range(W):
            op[x, y] = min(255, kp[x, y] + ap[x, y])   # additive: Light = Dark x LIGHT_K holds
    return out, pad


def edge_profile(lvl, theme, facing):
    """1-D A8 profile outside a straight edge. facing: 'down'/'right' get the
    key light's offset shadow; 'up'/'left' only the ambient term."""
    L = LEVELS[lvl]
    ti = 0 if theme == "light" else 1
    # the key shadow is the layer shifted (dx, dy) away from the light: it
    # reaches past a bottom/right edge by the offset and leaks past a
    # top/left edge only by its blur, less the offset
    off = {"down": L["dy"], "right": L["dx"], "up": -L["dy"], "left": -L["dx"]}[facing]
    ks, ko = L["ks"], L["ko"][ti]
    as_, ao = L["as_"], L["ao"][ti]
    ext = int(math.ceil(max(off + 3 * ks, 3 * as_))) + 1
    prof = []
    for d in range(ext):
        t = d + 0.5
        cov_k = 0.5 * math.erfc((t - off) / (ks * math.sqrt(2))) if ks > 0 else 0.0
        cov_a = 0.5 * math.erfc(t / (max(as_, 0.01) * math.sqrt(2)))
        a = min(1.0, ko * cov_k + ao * cov_a)
        prof.append(int(round(255 * a)))
    while prof and prof[-1] <= 1:      # alpha 1 is invisible on either paper: trim
        prof.pop()
    return prof


# ------------------------------------------------------------------ drawing

FONTS = {
    "vibes": REPO / "fonts/vibes-mono/VibesMono-Regular.ttf",
    "inter": REPO / "third_party/fonts/inter/Inter-Regular.ttf",
    "semi": REPO / "third_party/fonts/inter/Inter-SemiBold.ttf",
}
_fc = {}


def font(name, px):
    k = (name, px)
    if k not in _fc:
        _fc[k] = ImageFont.truetype(str(FONTS[name]), px)
    return _fc[k]


_ic = {}


def icon(name, px):
    k = (name, px)
    if k not in _ic:
        if name == "close":
            big = px * 8
            m = Image.new("L", (big, big), 0)
            d = ImageDraw.Draw(m)
            a, b = big * 0.27, big * 0.73
            wdt = int(1.75 * 8)
            d.line([(a, a), (b, b)], fill=255, width=wdt)
            d.line([(a, b), (b, a)], fill=255, width=wdt)
            _ic[k] = m.reduce(8)
        else:
            _ic[k] = make_icons.render(make_icons.source_for(name, px), px)
    return _ic[k]



class Canvas:
    def __init__(self, w, h, theme):
        self.w, self.h, self.theme = w, h, theme
        self.R = {k: hx(v) for k, v in ROLES[theme].items()}
        self.D = {k: (hx(v) if isinstance(v, str) else v) for k, v in DEPTH[theme].items()}
        self.im = Image.new("RGB", (w, h), solid(self.R["paper"]))
        self.dr = ImageDraw.Draw(self.im)
        self.ti = 0 if theme == "light" else 1

    # -- primitives
    def fill(self, box, color):
        x0, y0, x1, y1 = box
        if x1 > x0 and y1 > y0:
            self.dr.rectangle([x0, y0, x1 - 1, y1 - 1], fill=solid(color))

    def grad_region(self, w, h, a, b, vertical=True, lit=None):
        """Ordered-dither gradient, phase anchored to the object origin. lit:
        gradient over the first lit px from the lit edge, then flat b."""
        n = (h if vertical else w) if lit is None else min(lit, h if vertical else w)
        ideal = grad_ideal(solid(a), solid(b), n)
        im = Image.new("RGB", (w, h), solid(b))
        px = im.load()
        for y in range(h if vertical else h):
            for x in range(w):
                k = y if vertical else x
                if k < n:
                    px[x, y] = dither_px(ideal[k], x, y)
        return im

    def rrect_mask(self, w, h, r, corners=(1, 1, 1, 1)):
        """Anti-aliased rounded-rect coverage; corners = (TL, TR, BR, BL) on/off."""
        big = 4
        m = Image.new("L", (w * big, h * big), 0)
        d = ImageDraw.Draw(m)
        d.rounded_rectangle([0, 0, w * big - 1, h * big - 1], r * big, fill=255)
        R = r * big
        if not corners[0]:
            d.rectangle([0, 0, R, R], fill=255)
        if not corners[1]:
            d.rectangle([w * big - 1 - R, 0, w * big - 1, R], fill=255)
        if not corners[2]:
            d.rectangle([w * big - 1 - R, h * big - 1 - R, w * big - 1, h * big - 1], fill=255)
        if not corners[3]:
            d.rectangle([0, h * big - 1 - R, R, h * big - 1], fill=255)
        return m.resize((w, h), Image.LANCZOS)

    def shade(self, xy, a_img, color):
        self.im.paste(Image.new("RGB", a_img.size, solid(color)), (int(xy[0]), int(xy[1])), a_img)

    def drop(self, box, r, lvl):
        """L2 / L3 / L4 shadow of a rounded body (the 9-slice the asset tool cuts)."""
        x0, y0, x1, y1 = box
        a, pad = shadow_alpha(x1 - x0, y1 - y0, r, lvl, self.theme)
        self.shade((x0 - pad, y0 - pad), a, self.D["shadow"])

    def edge(self, lvl, facing, at, span):
        """A straight edge's profile, tiled along the edge (a strip asset)."""
        prof = edge_profile(lvl, self.theme, facing)
        n = len(prof)
        if not n:
            return
        s0, s1 = span
        if facing in ("down", "up"):
            a = Image.new("L", (s1 - s0, n))
            p = a.load()
            for i, v in enumerate(prof):
                row = i if facing == "down" else n - 1 - i
                for x in range(s1 - s0):
                    p[x, row] = v
            self.shade((s0, at if facing == "down" else at - n), a, self.D["shadow"])
        else:
            a = Image.new("L", (n, s1 - s0))
            p = a.load()
            for i, v in enumerate(prof):
                col = i if facing == "right" else n - 1 - i
                for y in range(s1 - s0):
                    p[col, y] = v
            self.shade((at if facing == "right" else at - n, s0), a, self.D["shadow"])

    def dim(self, box, k):
        x0, y0, x1, y1 = [int(v) for v in box]
        if x1 <= x0 or y1 <= y0:
            return
        reg = self.im.crop((x0, y0, x1, y1)).point(lambda v: int(v * k))
        self.im.paste(reg, (x0, y0))

    # -- bodies
    def raised(self, box, r, lvl=2, lit=None, border=None, shadow=True, tone="l2", corners=(1, 1, 1, 1)):
        """A raised body: shadow, lit-edge gradient (top -> bot), 1 px highlight row."""
        x0, y0, x1, y1 = box
        w, h = x1 - x0, y1 - y0
        D = self.D
        if shadow:
            self.drop(box, r, lvl)
        body = self.grad_region(w, h, D[tone + "_top"], D[tone + "_bot"], True, lit)
        bd = ImageDraw.Draw(body)
        inset = 1 if border else 0
        bd.line([(max(inset, r // 2), inset), (w - 1 - max(inset, r // 2), inset)], fill=solid(D[tone + "_hi"]))
        mask = self.rrect_mask(w, h, r, corners)
        if border:
            self.im.paste(Image.new("RGB", (w, h), solid(border)), (x0, y0), mask)
            inner = self.rrect_mask(w - 2, h - 2, max(0, r - 1), corners)
            self.im.paste(body.crop((1, 1, w - 1, h - 1)), (x0 + 1, y0 + 1), inner)
        else:
            self.im.paste(body, (x0, y0), mask)

    def well(self, box, r, kind="press"):
        """L-1: a pressed control sinks. press: a darker paper well; accent /
        accent_down: a selected segment. Inner shadow from the top-left light,
        a lit lip on the bottom row; never a flood of accent on a press."""
        x0, y0, x1, y1 = box
        w, h = x1 - x0, y1 - y0
        D, R = self.D, self.R
        if kind == "press":
            base, lip = D["well"], D["lip"]
            sh, k = D["shadow"], (LIGHT_K if self.theme == "light" else 1.0)
        else:
            base = R["accent_fill"] if kind == "accent" else R["accent_down"]
            wall, lip = sunk_tones(base, self.theme)
            sh, k = (0, 0, 0), 0.55
        body = Image.new("RGB", (w, h), solid(base))
        a = Image.new("L", (w, h), 0)
        ap = a.load()
        for y, v in enumerate(WELL_TOP):
            for x in range(w):
                ap[x, y] = int(round(255 * v * k))
        for x, v in enumerate(WELL_LEFT):
            for y in range(h):
                ap[x, y] = min(255, ap[x, y] + int(round(255 * v * k)))
        body.paste(Image.new("RGB", (w, h), solid(sh)), (0, 0), a)
        ImageDraw.Draw(body).line([(r // 2, h - 1), (w - 1 - r // 2, h - 1)], fill=solid(mix(base, lip, 0.7)))
        self.im.paste(body, (x0, y0), self.rrect_mask(w, h, r))

    def bar(self, box, facing):
        """L1 ledge (state bar, rail, scrolled header): flat l1, 1 px highlight
        on its lit edge, ambient contact shadow on the page side."""
        x0, y0, x1, y1 = box
        D = self.D
        self.fill(box, D["l1"])
        if facing == "up":          # bottom bar: page above it
            self.fill((x0, y0, x1, y0 + 1), D["l1_hi"])
            self.edge(1, "up", y0, (x0, x1))
        elif facing == "left":      # right rail: page left of it
            self.fill((x0, y0, x0 + 1, y1), D["l1_hi"])
            self.edge(1, "left", x0, (y0, y1))
        else:                       # header: page below it; lit top is the screen edge
            self.edge(1, "down", y1, (x0, x1))

    # -- content
    def text(self, xy, s, fnt, px, color, anchor="la"):
        self.dr.text(xy, s, font=font(fnt, px), fill=solid(color), anchor=anchor)

    def textw(self, s, fnt, px):
        return self.dr.textlength(s, font=font(fnt, px))

    def ico(self, name, px, xy, color):
        m = icon(name, px)
        self.im.paste(Image.new("RGB", m.size, solid(color)), (int(xy[0]), int(xy[1])), m)

    def dot(self, cx, cy, d, color):
        m = self.rrect_mask(d, d, d // 2)
        self.im.paste(Image.new("RGB", (d, d), solid(color)), (cx - d // 2, cy - d // 2), m)


# ----------------------------------------------------------------- content

BOOK = [
    "Every evening, just as the sun slipped behind the hills, Mara climbed the winding path to the old stone lighthouse.",
    "She carried a small brass lantern carefully in her right hand.",
    "At the top of the tower, she trimmed the wick and lit the great lamp.",
    "Its warm golden beam swept slowly across the quiet harbor and the sleeping boats.",
    "The fishermen on the shore knew that the lantern keeper was watching over them.",
    "One cold night, a fierce wind shook the tower and rain tapped on the glass.",
    "Mara kept the flame steady through the long hours while tall waves broke on the rocks below.",
    "She whispered a quiet promise to the dark and restless water.",
    "Near dawn, a small fishing boat followed the golden beam safely home.",
]
CHAPTER = "The Light on the Point"


def wrap(c, text, fnt, px, width):
    words, lines, cur = text.split(), [], ""
    for wd in words:
        t = (cur + " " + wd).strip()
        if c.textw(t, fnt, px) <= width:
            cur = t
        else:
            lines.append(cur)
            cur = wd
    if cur:
        lines.append(cur)
    return lines


def page_text(c, x0, x1, y0, nrows, pitch, bar_x, tint, hl=1, fig_after=None):
    """Book text on the baseline grid: nrows whole rows from y0, never a
    partial row (the page shows whole lines at rest). A figure row takes three
    grid rows (an L2 card 44 tall, 8 px above and below)."""
    R = c.R
    rows = []
    for i, s in enumerate(BOOK):
        for ln in wrap(c, s, "vibes", 14, x1 - x0):
            rows.append(("t", i, ln))
        if fig_after == i:
            rows += [("fig",), ("pad",), ("pad",)]
    rows = rows[:nrows]
    if any(r[0] == "fig" for r in rows[nrows - 3:]):
        rows = rows[:max(k for k, r in enumerate(rows) if r[0] == "fig")]
    for k, row in enumerate(rows):
        y = y0 + k * pitch
        if row[0] == "fig":
            box = (tint[0], y + 8, tint[1], y + 52)
            c.raised(box, 6, 2, border=R["line"])
            c.ico("figure", 16, (box[0] + 10, y + 22), R["accent"])
            c.text((box[0] + 34, y + 30), "Figure 1 · Lighthouse", "inter", 14, R["accent"], "lm")
            c.ico("chevron_right", 16, (box[2] - 24, y + 22), R["ink_soft"])
        elif row[0] == "t":
            if row[1] == hl:
                c.fill((tint[0], y, tint[1], y + pitch), R["mark_tint"])
                c.fill((bar_x, y, bar_x + 4, y + pitch), R["mark_bar"])
            c.text((x0, y + pitch // 2 + 1), row[2], "vibes", 14, R["mark_ink"] if row[1] == hl else R["ink_body"], "lm")


def pill(c, box, color):
    x0, y0, x1, y1 = box
    m = c.rrect_mask(x1 - x0, y1 - y0, min(x1 - x0, y1 - y0) // 2)
    c.im.paste(Image.new("RGB", m.size, solid(color)), (x0, y0), m)


def band(c, box, lines=("Audio doesn't match", "Text only, no sound")):
    """L4 temporary band: r8, lit gradient, l4_hi row, line_strong border, L4 shadow."""
    R = c.R
    x0, y0, x1, y1 = box
    c.raised(box, 8, 4, border=R["line_strong"], tone="l4")
    cy = (y0 + y1) // 2
    c.ico("warning", 20, (x0 + 12, cy - 10), R["warn"])
    c.text((x0 + 44, cy - 9), lines[0], "inter", 14, R["warn"], "lm")
    c.text((x0 + 44, cy + 11), lines[1], "inter", 14, R["ink_soft"], "lm")


def header(c, W, title, count, scrolled, x=20):
    """Compact header 0..W x 0..40. Flat paper at the top of the list; L1
    (l1 fill + down contact shadow into a 6 px strip that is part of the
    header, never over the scrolling viewport) once the list is scrolled."""
    R = c.R
    if scrolled:
        c.fill((0, 0, W, 46), R["paper"])
        c.bar((0, 0, W, 40), "down")
    else:
        c.fill((0, 0, W, 46), R["paper"])
    c.text((x, 27), title, "semi", 20, R["ink"], "ls")
    if count:
        c.text((W - x, 26), count, "inter", 13, R["ink_soft"], "rs")


def raised_card(c, box, active_bar=True):
    """The current item (Contents chapter, Library book): an L2 card, r8,
    lit over its top 24 px, with a 3 px accent ribbon inside its left edge."""
    x0, y0, x1, y1 = box
    c.raised(box, 8, 2, lit=24)
    if active_bar:
        pill(c, (x0 + 5, y0 + 12, x0 + 8, y1 - 12), c.R["mark_bar"])


def cover(c, box, mono, hue):
    """Library cover: L2 drop shadow (r2) + a 1 px rim baked into the cover at
    pack time (Light: hue toward ink; Dark: lit top/left, shaded bottom/right)."""
    R = c.R
    x0, y0, x1, y1 = box
    c.drop(box, 2, 2)
    w, h = x1 - x0, y1 - y0
    im = Image.new("RGB", (w, h), hue)
    d = ImageDraw.Draw(im)
    hi = mix(hue, (255, 255, 255), 0.22)
    d.line([(1, 1), (w - 2, 1)], fill=hi)
    if c.theme == "light":
        rim = mix(hue, R["ink"], 0.45)
        d.rectangle([0, 0, w - 1, h - 1], outline=rim)
    else:
        lt, dk = mix(hue, (255, 255, 255), 0.30), mix(hue, (0, 0, 0), 0.45)
        d.line([(0, 0), (w - 1, 0)], fill=lt)
        d.line([(0, 0), (0, h - 1)], fill=lt)
        d.line([(0, h - 1), (w - 1, h - 1)], fill=dk)
        d.line([(w - 1, 0), (w - 1, h - 1)], fill=dk)
    d.line([(3, 1), (3, h - 2)], fill=mix(hue, (0, 0, 0), 0.18))   # spine fold
    c.im.paste(im, (x0, y0), c.rrect_mask(w, h, 2))
    c.text(((x0 + x1) // 2 + 1, (y0 + y1) // 2), mono, "semi", 15, (250, 246, 238), "mm")


BOOKS = [
    ("The Lantern Keeper", "LK", (74, 94, 114), "Ch 1 · Playing", "ReadAlong Fixture", 0.41, True),
    ("The Tide Almanac", "TA", (128, 88, 52), "New", "Another Author", 0.0, False),
    ("Thinking in Systems", "TS", (82, 108, 74), "Ch 4 · 37%", "Donella H. Meadows", 0.37, False),
    ("The Art of Doing Science", "AD", (118, 62, 60), "Ch 2 · 12%", "Richard Hamming", 0.12, False),
]

SETTINGS = [
    ("Theme", ["Light", "Dark"]),
    ("Font", ["Mono", "Sans"]),
    ("Orientation", ["Auto", "Portrait", "Landscape"]),
    ("Speed", ["0.5×", "1×", "2×"]),
    ("Sleep timer", ["Off", "15", "30", "60 min"]),
    ("Figures", ["On", "Off"]),
]


def selected_of(theme, name):
    return {"Theme": 0 if theme == "light" else 1, "Speed": 1}.get(name, 0)


def segment(c, box, label, selected, pressed=False, px=14):
    R = c.R
    x0, y0, x1, y1 = box
    cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
    if selected:
        c.well(box, 6, "accent_down" if pressed else "accent")
        c.text((cx, cy + 1), label, "inter", px, R["on_accent"], "mm")
    elif pressed:
        c.well(box, 6, "press")
        c.text((cx, cy + 1), label, "inter", px - 1, R["ink"], "mm")
    else:
        c.raised(box, 6, 2, border=R["line_strong"])
        c.text((cx, cy), label, "inter", px, R["ink"], "mm")


def seg_row(c, x0, x1, y0, y1, name, opts, pressed=None, gap=6, px=14):
    n = len(opts)
    w = (x1 - x0 - gap * (n - 1)) / n
    for k, o in enumerate(opts):
        a = int(round(x0 + k * (w + gap)))
        b = int(round(x0 + k * (w + gap) + w))
        segment(c, (a, y0, b, y1), o, k == selected_of(c.theme, name), pressed == (name, k), px)


def figure_art(c, box):
    R = c.R
    x0, y0, x1, y1 = box
    c.dr.line([(x0, y0), (x0, y1), (x1, y1)], fill=solid(R["ink_soft"]), width=1)
    pts = []
    for k in range(x1 - x0):
        t = (k / (x1 - x0) - 0.5) * 6
        pts.append((x0 + k, y1 - 4 - (y1 - y0 - 16) * math.exp(-t * t / 2)))
    c.dr.line(pts, fill=solid(R["accent"]), width=2)
    for k, s in enumerate(("8pm", "12am", "4am")):
        c.text((x0 + 14 + k * (x1 - x0 - 28) // 2, y1 + 14), s, "inter", 12, R["ink_soft"], "mm")


# ------------------------------------------------------------ portrait (Rev 4)
PW, PH = 240, 432
P_TEXT = dict(x0=20, x1=220, y0=12, rows=20, pitch=20, bar_x=8, tint=(16, 224))   # clip 12..412
P_BAR = (0, 424, PW, PH)        # L1 state bar
P_DRAWER_T = 110                # drawer top at rest: 0..240 x 110..432
P_BAND = (12, 352, 228, 412)     # exactly the last three grid rows


def p_state_bar(c, progress=0.35, playing=True):
    R = c.R
    c.bar(P_BAR, "up")
    x0, x1 = 16, 224
    hx_ = int(x0 + (x1 - x0) * progress)
    c.fill((x0, 427, x1, 429), R["track"])
    c.fill((x0, 427, hx_, 429), R["accent"])
    c.dot(hx_, 428, 6, R["accent"] if playing else R["ink_soft"])


def p_drawer(c, T, pressed=None):
    R, D = c.R, c.D
    c.drop((0, T, PW, PH + 60), 12, 3)
    c.raised((0, T, PW, PH), 12, 3, lit=64, tone="l3", shadow=False, corners=(1, 1, 0, 0))
    pill(c, (102, T + 8, 138, T + 12), R["line_strong"] if c.theme == "light" else R["ink_faint"])
    c.ico("back", 20, (14, T + 22), R["accent"])
    c.text((38, T + 32), "Library", "inter", 16, R["accent"], "lm")
    c.ico("settings", 20, (206, T + 22), R["ink_soft"])
    c.text((20, T + 72), "Chapter 1 of 2", "inter", 13, R["ink_soft"], "ls")
    for k, ln in enumerate(wrap(c, CHAPTER, "semi", 20, 200)[:2]):
        c.text((20, T + 98 + 24 * k), ln, "semi", 20, R["ink"], "ls")
    c.fill((20, T + 140, 220, T + 142), R["track"])
    c.fill((20, T + 140, 20 + 82, T + 142), R["accent"])
    c.text((20, T + 162), "41% of book", "inter", 13, R["ink_soft"], "ls")
    c.text((220, T + 162), "0:25 left", "inter", 13, R["ink_soft"], "rs")
    rows = [("contents", "Contents", None), ("bookmark", "Bookmarks", "3"), ("pause", "Pause", "0:32 left")]
    for k, (ic, label, right) in enumerate(rows):
        y = T + 178 + 44 * k
        c.fill((20, y, 220, y + 1), R["line"])
        d = 0
        if pressed == ic:
            c.well((4, y + 4, 236, y + 40), 8)
            d = 1
        c.ico(ic, 20, (18, y + 12 + d), R["accent"] if ic == "pause" else R["ink_soft"])
        c.text((48, y + 22 + d), label, "inter", 16 if not d else 15, R["ink"], "lm")
        rx = 220
        if ic != "pause":
            c.ico("chevron_right", 16, (204, y + 14 + d), R["ink_soft"])
            rx = 198
        if right:
            c.text((rx, y + 22 + d), right, "inter", 14, R["ink_soft"], "rm")


def portrait_reader(theme, drawer=0.0, band_on=False, pressed=None, fig=True):
    c = Canvas(PW, PH, theme)
    t = P_TEXT
    page_text(c, t["x0"], t["x1"], t["y0"], t["rows"], t["pitch"], t["bar_x"], t["tint"], 1, 2 if fig else None)
    p_state_bar(c)
    if band_on:
        band(c, P_BAND)
    if drawer > 0:
        T = int(round(P_DRAWER_T + (PH - P_DRAWER_T) * (1 - drawer)))
        c.dim((0, 0, PW, T + 12), 1 - (1 - DIM[theme]) * drawer)
        p_drawer(c, T, pressed)
    return c.im


def portrait_library(theme, scrolled=False):
    c = Canvas(PW, PH, theme)
    R = c.R
    y = 46
    for title, mono, hue, status, author, prog, cur in BOOKS:
        if cur:
            raised_card(c, (8, y + 2, 232, y + 94))
        cover(c, (24, y + 16, 68, y + 78), mono, hue)
        lines = wrap(c, title, "semi", 16, 136)[:2]
        for k, ln in enumerate(lines):
            c.text((80, y + 31 + 20 * k), ln, "semi", 16, R["ink"], "ls")
        yy = y + 31 + 20 * len(lines)
        c.text((80, yy), status, "inter", 13, R["accent"] if cur else R["ink_soft"], "ls")
        if len(lines) == 1:      # the author only when the title takes one line
            c.text((80, yy + 18), author, "inter", 13, R["ink_soft"], "ls")
        if prog:
            c.fill((80, y + 80, 216, y + 82), R["track"])
            c.fill((80, y + 80, 80 + int(136 * prog), y + 82), R["accent"])
        y += 96
    header(c, PW, "Library", "4 books", scrolled)
    return c.im


def portrait_contents(theme):
    c = Canvas(PW, PH, theme)
    R = c.R
    y = 46
    for n, title, sub, cur in (("1", CHAPTER, "Now reading · 0:25 left", True), ("2", "A Storm on the Water", "0:19", False)):
        if cur:
            raised_card(c, (8, y + 2, 232, y + 62))
        c.text((24, y + 27), n, "inter", 15, R["ink_soft"], "ls")
        c.text((42, y + 27), title, "inter", 15, R["ink"], "ls")
        c.text((42, y + 46), sub, "inter", 13, R["accent"] if cur else R["ink_soft"], "ls")
        c.ico("chevron_right", 16, (206, y + 24), R["ink_soft"])
        y += 64
    for sec, items in (("FIGURES", [("Figure 1 · Ch 1", "The lighthouse on the point")]),
                       ("BOOKMARKS", [("Ch 1 · 0:12", "“She carried a small brass…"),
                                      ("Ch 2 · 0:31", "“Mara kept the flame steady…")])):
        c.text((20, y + 24), sec, "inter", 11, R["ink_soft"], "ls")
        c.fill((20, y + 31, 220, y + 32), R["line"])
        y += 36
        for a, b in items:
            c.text((20, y + 23), a, "inter", 15, R["ink"], "ls")
            c.text((20, y + 42), b, "inter", 13, R["ink_soft"], "ls")
            c.ico("chevron_right", 16, (206, y + 20), R["ink_soft"])
            y += 56
    header(c, PW, "Contents", "Ch 1 of 2", False)
    return c.im


def portrait_settings(theme, scrolled=True, pressed=("Font", 1)):
    c = Canvas(PW, PH, theme)
    R = c.R
    y = 30 if scrolled else 50
    for name, opts in SETTINGS:
        c.text((20, y + 13), name, "inter", 13, R["ink_soft"], "ls")
        seg_row(c, 16, 224, y + 22, y + 66, name, opts, pressed, 6, 14 if len(opts) < 3 else 13)
        y += 80
    header(c, PW, "Settings", None, scrolled)
    return c.im


def viewer_pill(c, W, y, label):
    w = int(c.textw(label, "inter", 13)) + 32
    x0 = (W - w) // 2
    c.raised((x0, y, x0 + w, y + 32), 16, 4, border=c.R["line"], tone="l4")
    c.text((W // 2, y + 16), label, "inter", 13, c.R["ink"], "mm")


def portrait_viewer(theme):
    c = Canvas(PW, PH, theme)
    figure_art(c, (24, 120, 220, 300))
    viewer_pill(c, PW, 380, "Figure 1 · Fit")
    return c.im


def portrait_slide(theme, t=0.5):
    """F11: the reader (an L3 sheet while it moves) slides right off the
    Library; the Library beneath is dimmed and lags by 1/3."""
    top = portrait_reader(theme)
    dest = portrait_library(theme)
    c = Canvas(PW, PH, theme)
    d = int(PW * t)
    lag = (PW - d) // 3
    c.im.paste(dest.crop((lag, 0, lag + d, PH)), (0, 0))
    c.dim((0, 0, d, PH), 1 - (1 - DIM[theme]) * (1 - t))
    c.edge(3, "left", d, (0, PH))
    c.im.paste(top.crop((0, 0, PW - d, PH)), (d, 0))
    return c.im


# ----------------------------------------------------------- landscape (Rev 3/4)
LW, LH = 432, 240
L_TEXT = dict(x0=24, x1=384, y0=20, rows=10, pitch=20, bar_x=12, tint=(20, 388))   # clip 20..220
L_RAIL = (408, 0, LW, LH)
L_DRAWER_X = 152                # drawer at rest: 152..432 x 0..240
L_BAND = (24, 160, 384, 220)     # exactly the last three grid rows


def l_rail(c, progress=0.35, playing=True):
    R = c.R
    c.bar(L_RAIL, "left")
    y0, y1 = 20, 220
    hy = int(y0 + (y1 - y0) * progress)
    c.fill((419, y0, 421, y1), R["track"])
    c.fill((419, y0, 421, hy), R["accent"])
    c.dot(420, hy, 6, R["accent"] if playing else R["ink_soft"])


def l_drawer(c, S, pressed=None):
    """Landscape drawer, 280 wide, drawn at its own origin S (it moves as one
    layer; at rest S = L_DRAWER_X). Lit from the left (toward the light): 1 px
    l3_hi column on the leading edge, lit gradient over the top 64 px."""
    R = c.R
    DW = LW - L_DRAWER_X
    E = S + DW
    c.drop((S, -60, E + 60, LH + 60), 12, 3)
    c.raised((S, 0, E, LH), 12, 3, lit=64, tone="l3", shadow=False, corners=(1, 0, 0, 1))
    c.fill((S, 12, S + 1, LH - 12), c.D["l3_hi"])
    x0, x1 = S + 24, E - 20
    LW_ = E
    c.ico("back", 20, (x0 - 4, 12), R["accent"])
    c.text((x0 + 22, 22), "Library", "inter", 16, R["accent"], "lm")
    c.ico("settings", 20, (x1 - 20, 12), R["ink_soft"])
    c.text((x0, 60), "Chapter 1 of 2", "inter", 13, R["ink_soft"], "ls")
    for k, ln in enumerate(wrap(c, CHAPTER, "semi", 20, x1 - x0)[:2]):
        c.text((x0, 84 + 24 * k), ln, "semi", 20, R["ink"], "ls")
    c.fill((x0, 122, x1, 124), R["track"])
    c.fill((x0, 122, x0 + int((x1 - x0) * 0.41), 124), R["accent"])
    c.text((x0, 142), "41% of book", "inter", 13, R["ink_soft"], "ls")
    c.text((x1, 142), "0:25 left", "inter", 13, R["ink_soft"], "rs")
    mid = (S + LW_) // 2
    c.fill((x0, 152, x1, 153), R["line"])
    c.fill((mid, 162, mid + 1, 188), R["line"])
    c.fill((x0, 196, x1, 197), R["line"])
    for ic, label, a, b, right in (("contents", "Contents", S, mid, None), ("bookmark", "Bookmarks", mid, LW_, None),
                                   ("pause", "Pause", S, LW_, "0:32 left")):
        y = 152 if ic != "pause" else 196
        d = 0
        if pressed == ic:
            c.well((a + 6, y + 4, b - 6, y + 40), 8)
            d = 1
        ix = x0 - 2 if a == S else a + 14
        c.ico(ic, 20, (ix, y + 12 + d), R["accent"] if ic == "pause" else R["ink_soft"])
        c.text((ix + 28, y + 22 + d), label, "inter", 15, R["ink"], "lm")
        if right and ic == "bookmark":
            c.text((ix + 28 + c.textw(label, "inter", 15) + 8, y + 22 + d), right, "inter", 14, R["ink_soft"], "lm")
        elif right:
            c.text((x1, y + 22 + d), right, "inter", 14, R["ink_soft"], "rm")


def landscape_reader(theme, drawer=0.0, band_on=False, pressed=None):
    c = Canvas(LW, LH, theme)
    t = L_TEXT
    page_text(c, t["x0"], t["x1"], t["y0"], t["rows"], t["pitch"], t["bar_x"], t["tint"], 1, None)
    l_rail(c)
    if band_on:
        band(c, L_BAND)
    if drawer > 0:
        S = int(round(L_DRAWER_X + (LW - L_DRAWER_X) * (1 - drawer)))
        c.dim((0, 0, S + 12, LH), 1 - (1 - DIM[theme]) * drawer)
        l_drawer(c, S, pressed)
    return c.im


def landscape_library(theme):
    c = Canvas(LW, LH, theme)
    R = c.R
    for k, (title, mono, hue, status, author, prog, cur) in enumerate(BOOKS):
        x = 16 + (k % 2) * 208
        y = 46 + (k // 2) * 96
        if cur:
            raised_card(c, (x, y + 2, x + 192, y + 92))
        cover(c, (x + 16, y + 16, x + 60, y + 78), mono, hue)
        lines = wrap(c, title, "semi", 15, 116)
        for j, ln in enumerate(lines[:2]):
            c.text((x + 72, y + 30 + 19 * j), ln, "semi", 15, R["ink"], "ls")
        yy = y + 30 + 19 * (len(lines[:2]) - 1)
        c.text((x + 72, yy + 19), status, "inter", 13, R["accent"] if cur else R["ink_soft"], "ls")
        if prog:
            c.fill((x + 72, y + 78, x + 180, y + 80), R["track"])
            c.fill((x + 72, y + 78, x + 72 + int(108 * prog), y + 80), R["accent"])
    header(c, LW, "Library", "4 books", False, 24)
    return c.im


def landscape_contents(theme):
    c = Canvas(LW, LH, theme)
    R = c.R
    y = 46
    for n, title, sub, cur in (("1", CHAPTER, "Now reading · 0:25 left · 41%", True), ("2", "A Storm on the Water", "0:19", False)):
        if cur:
            raised_card(c, (16, y + 2, 416, y + 54))
        c.text((32, y + 24), n, "inter", 15, R["ink_soft"], "ls")
        c.text((50, y + 24), title, "inter", 15, R["ink"], "ls")
        c.text((50, y + 42), sub, "inter", 13, R["accent"] if cur else R["ink_soft"], "ls")
        c.ico("chevron_right", 16, (388, y + 20), R["ink_soft"])
        y += 56
    c.text((24, y + 22), "FIGURES", "inter", 11, R["ink_soft"], "ls")
    c.fill((24, y + 29, 408, y + 30), R["line"])
    y += 32
    c.text((24, y + 22), "Figure 1 · Ch 1", "inter", 15, R["ink"], "ls")
    c.text((24, y + 40), "The lighthouse on the point", "inter", 13, R["ink_soft"], "ls")
    c.ico("chevron_right", 16, (388, y + 18), R["ink_soft"])
    header(c, LW, "Contents", "Ch 1 of 2", False, 24)
    return c.im


def landscape_settings(theme, scrolled=False, pressed=("Font", 1)):
    c = Canvas(LW, LH, theme)
    R = c.R
    y = 46
    for name, opts in SETTINGS[:4]:
        c.text((24, y + 26), name, "inter", 15, R["ink"], "lm")
        seg_row(c, 168, 408, y + 4, y + 48, name, opts, pressed, 6)
        y += 52
    header(c, LW, "Settings", None, scrolled, 24)
    return c.im


def landscape_viewer(theme):
    c = Canvas(LW, LH, theme)
    figure_art(c, (80, 20, 352, 160))
    viewer_pill(c, LW, 200, "Figure 1 · 150%")
    return c.im


# ------------------------------------------------------------- inventory

def nine_ext(r, lvl, th="dark"):
    a, pad = shadow_alpha(64, 64, r, lvl, th)
    bb = a.getbbox()
    return (pad - bb[0], pad - bb[1], bb[2] - pad - 64, bb[3] - pad - 64), a


def inventory():
    """The const assets tools/make_depth_assets.py writes (ui/depth/ra_depth.c).
    Rows (name, format, w, h, bytes, scope). Shared A8 shadows are stored at
    Dark strength; Light draws them umber at image_opa LIGHT_OPA."""
    rows = []

    def nine(name, r, lvl, corners_only=False):
        (el, et, er, eb), _ = nine_ext(r, lvl)
        parts = [("TL", r + el, r + et), ("TR", r + er, r + et), ("BL", r + el, r + eb), ("BR", r + er, r + eb)]
        if not corners_only:
            parts += [("T", 8, et), ("B", 8, eb), ("L", el, 8), ("R", er, 8)]
        for p, w, h in parts:
            rows.append((f"{name}.{p}", "A8", w, h, w * h, "shared"))
        return (el, et, er, eb)

    ext = {}
    for lvl, f, use in ((1, "up", "state bar"), (1, "left", "rail"), (1, "down", "header"),
                        (3, "up", "portrait drawer, F11 up"), (3, "left", "landscape drawer, F11 slides"),
                        (3, "down", "F11 down"), (3, "right", "F11 right")):
        n = len(edge_profile(lvl, "dark", f))
        w, h = (8, n) if f in ("up", "down") else (n, 8)
        rows.append((f"edge_l{lvl}_{f} ({use})", "A8", w, h, w * h, "shared"))
    ext["l2_r6"] = nine("shadow_l2_r6 (segment, figure row)", 6, 2)
    ext["l2_r2"] = nine("shadow_l2_r2 (cover)", 2, 2)
    ext["l2_r8"] = nine("shadow_l2_r8 (card)", 8, 2)
    ext["l3_r12"] = nine("shadow_l3_r12 (drawer corners)", 12, 3, corners_only=True)
    ext["l4_r8"] = nine("shadow_l4_r8 (band)", 8, 4)
    ext["l4_r16"] = nine("shadow_l4_r16 (viewer pill)", 16, 4)
    for t in ("light", "dark"):
        for st in ("raised", "sunk_accent", "sunk_down", "press_well"):
            rows.append((f"{t}.segment_{st}.caps", "RGB565A8", 6, 44, 2 * 6 * 44 * 3, t))
            rows.append((f"{t}.segment_{st}.mid", "RGB565", 8, 44, 8 * 44 * 2, t))
        rows.append((f"{t}.figure_row.caps", "RGB565A8", 6, 44, 2 * 6 * 44 * 3, t))
        rows.append((f"{t}.figure_row.mid", "RGB565", 8, 44, 8 * 44 * 2, t))
        rows.append((f"{t}.card.lit_edge", "RGB565", 8, 24, 8 * 24 * 2, t))
        rows.append((f"{t}.card.corners", "RGB565A8", 8, 8, 4 * 8 * 8 * 3, t))
        rows.append((f"{t}.sheet.lit_edge", "RGB565", 8, LIT, 8 * LIT * 2, t))
        rows.append((f"{t}.sheet.corners (TL, TR lit; BL flat)", "RGB565A8", 12, 12, 3 * 12 * 12 * 3, t))
        rows.append((f"{t}.band.caps (both orientations)", "RGB565A8", 8, 60, 2 * 8 * 60 * 3, t))
        rows.append((f"{t}.band.mid", "RGB565", 8, 60, 8 * 60 * 2, t))
        rows.append((f"{t}.pill.caps", "RGB565A8", 16, 32, 2 * 16 * 32 * 3, t))
        rows.append((f"{t}.pill.mid", "RGB565", 8, 32, 8 * 32 * 2, t))
        for r in (8, 12):
            rows.append((f"{t}.well_r{r}.corners", "RGB565A8", r, r, 4 * r * r * 3, t))
            rows.append((f"{t}.well_r{r}.edges (top 8x4, left 2x8, lip 8x1)", "RGB565", 8, 4, (32 + 16 + 8) * 2, t))
        rows.append((f"{t}.grain (phase 2)", "XRGB8888", 64, 32, 64 * 32 * 4, t + "-grain"))
    return rows, ext


LIT = 64


def asset_table():
    rows = []
    for th in ("light", "dark"):
        D = DEPTH[th]
        for name, (a, b, n) in {
            "L2 segment / figure row, 44 px": (D["l2_top"], D["l2_bot"], 44),
            "L2 card lit edge, 24 px": (D["l2_top"], D["l2_bot"], 24),
            "L3 sheet lit edge, 64 px": (D["l3_top"], D["l3_bot"], LIT),
            "L4 band, 60 px": (D["l4_top"], D["l4_bot"], 60),
            "L4 pill, 32 px": (D["l4_top"], D["l4_bot"], 32),
            "(reference) one gradient over the whole 322 px drawer": (D["l3_top"], D["l3_bot"], 322),
        }.items():
            rows.append((th, name, n * 8 * 2, band_metrics(solid(hx(a)), solid(hx(b)), n)))
    return rows


def report():
    P = print
    rows, ext = inventory()
    P("## Asset inventory (const, .rodata)\n")
    P("| Asset | Format | w x h | Bytes | Scope |")
    P("|---|---|---|---|---|")
    tot = {}
    for n, f, w, h, b, s in rows:
        P(f"| {n} | {f} | {w} x {h} | {b} | {s} |")
        tot[s] = tot.get(s, 0) + b
    P("\n" + ", ".join(f"{k}: {v} B" for k, v in tot.items()) +
      f"; total without grain {sum(v for k, v in tot.items() if 'grain' not in k)} B, with grain {sum(tot.values())} B")
    P("9-slice extents (left, top, right, bottom): " + ", ".join(f"{k} {v}" for k, v in ext.items()) + "\n")
    P("## Tones (design hex; in an RGB565 snapshot; dE76)\n")
    P("| Theme | Tone | Design | In a snapshot | dE76 |")
    P("|---|---|---|---|---|")
    for th in ("light", "dark"):
        for k, v in DEPTH[th].items():
            if isinstance(v, str):
                c = hx(v)
                P(f"| {th} | {k} | #{v} | {to_hex(trunc565(c))} | {de76(c, trunc565(c)):.2f} |")
    P("\n## Contrast (WCAG 2) on each depth fill, worst end of its gradient\n")
    P("| Theme | Fill | ink | ink_body | ink_soft | accent | ink_faint | line_strong | warn |")
    P("|---|---|---|---|---|---|---|---|---|")
    need = dict(ink=7, ink_body=7, ink_soft=4.5, accent=4.5, ink_faint=3, line_strong=3, warn=4.5)
    fails = []
    for th in ("light", "dark"):
        R = {k: hx(v) for k, v in ROLES[th].items()}
        D = {k: hx(v) for k, v in DEPTH[th].items() if isinstance(v, str)}
        for nm, ends in (("paper", [R["paper"]]), ("L1 bar / header", [D["l1"]]),
                         ("L2 body", [D["l2_top"], D["l2_bot"]]), ("L3 sheet", [D["l3_top"], D["l3_bot"]]),
                         ("L4 float", [D["l4_top"], D["l4_bot"]]), ("L-1 well", [D["well"]])):
            cells = []
            for role in ("ink", "ink_body", "ink_soft", "accent", "ink_faint", "line_strong", "warn"):
                v = min(contrast(R[role], e) for e in ends)
                if v < need[role] and not (nm == "L-1 well" and role in ("ink_faint", "line_strong", "warn", "ink_body")):
                    fails.append(f"{th} {nm} {role} {v:.2f}")
                cells.append("%.2f" % v)
            P(f"| {th} | {nm} | " + " | ".join(cells) + " |")
    P("\n| Theme | Selected segment | Wall | Lip | on_accent on fill | on_accent on wall |")
    P("|---|---|---|---|---|---|")
    for th in ("light", "dark"):
        R = {k: hx(v) for k, v in ROLES[th].items()}
        for nm in ("accent_fill", "accent_down"):
            w, l = sunk_tones(R[nm], th)
            P(f"| {th} | {nm} #{ROLES[th][nm]} | {to_hex(w)} | {to_hex(l)} | {contrast(R['on_accent'], R[nm]):.2f} | {contrast(R['on_accent'], w):.2f} |")
    P("\nthreshold failures: " + (", ".join(fails) if fails else "none"))
    P("\n## Separation (decorative): body top vs paper, highlight vs body top\n")
    for th in ("light", "dark"):
        R = {k: hx(v) for k, v in ROLES[th].items()}
        D = {k: hx(v) for k, v in DEPTH[th].items() if isinstance(v, str)}
        P(f"- {th}: L1 {contrast(D['l1'], R['paper']):.3f}, L2 {contrast(D['l2_top'], R['paper']):.3f}, "
          f"L3 {contrast(D['l3_top'], R['paper']):.3f}, L4 {contrast(D['l4_top'], R['paper']):.3f}, well {contrast(D['well'], R['paper']):.3f}; "
          f"hi/top L1 {contrast(D['l1_hi'], D['l1']):.3f}, L2 {contrast(D['l2_hi'], D['l2_top']):.3f}, "
          f"L3 {contrast(D['l3_hi'], D['l3_top']):.3f}, L4 {contrast(D['l4_hi'], D['l4_top']):.3f}")
    P("\n## Edge profiles (A8 as stored = Dark; Light = x%.2f; nearest pixel first)\n" % LIGHT_K)
    for lvl in (1, 2, 3, 4):
        for f in ("up", "left", "down", "right"):
            p = edge_profile(lvl, "dark", f)
            pl = edge_profile(lvl, "light", f)
            P(f"- L{lvl} {f}: {len(p)} px, peak D {p[0] * 100 // 255 if p else 0}% L {pl[0] * 100 / 255 if pl else 0:.1f}%: {p}")
    P("")
    for lvl, r in ((2, 6), (2, 2), (2, 8), (3, 12), (4, 8), (4, 16)):
        e, a = nine_ext(r, lvl)
        P(f"- L{lvl} r{r}: extends {e}, peak alpha D {max(a.tobytes())} (L {round(max(a.tobytes()) * LIGHT_K)})")
    for th in ("light", "dark"):
        R = {k: hx(v) for k, v in ROLES[th].items()}
        k = DIM[th]
        dp = tuple(int(v * k) for v in R["paper"])
        di = tuple(int(v * k) for v in R["ink_body"])
        P(f"- {th} dim x{k:.2f}: paper -> {to_hex(dp)} (paper/dimmed {contrast(R['paper'], dp):.2f}), ink_body on dimmed paper {contrast(di, dp):.2f}")
    P("\n## Gradient strips: banding without and with ordered dithering\n")
    P("| Theme | Gradient (8 px wide strip) | Bytes | 565 steps | Tallest flat band, undithered (px) | Error undithered | Error dithered |")
    P("|---|---|---|---|---|---|---|")
    for th, nm, by, m in asset_table():
        P(f"| {th} | {nm} | {by} | {m['steps']} | {m['max_run']} | {m['err_und']:.2f} | {m['err_dit']:.2f} |")
    P("")
    for th in ("light", "dark"):
        g = grain_tile(th)
        gp = g.load()
        flat = sum(1 for y in range(32) for x0 in range(0, 64, 8) if len({gp[x, y] for x in range(x0, x0 + 8)}) == 1)
        base = snap(hx(ROLES[th]["paper"]))
        diff = sum(1 for y in range(32) for x in range(64) if gp[x, y] != base)
        P(f"- grain {th}: 64 x 32 XRGB8888, 8192 B; {diff} of 2048 px differ from {to_hex(base)}; {flat}/256 8-px groups flat")


# ------------------------------------------------------------------- main

def shots_all():
    s = {}
    for th in ("light", "dark"):
        s[("reader", "portrait", th)] = portrait_reader(th)
        s[("band", "portrait", th)] = portrait_reader(th, band_on=True)
        s[("drawer", "portrait", th)] = portrait_reader(th, drawer=1.0)
        s[("drawer-mid", "portrait", th)] = portrait_reader(th, drawer=0.5)
        s[("drawer-pressed", "portrait", th)] = portrait_reader(th, drawer=1.0, pressed="contents")
        s[("library", "portrait", th)] = portrait_library(th)
        s[("contents", "portrait", th)] = portrait_contents(th)
        s[("settings", "portrait", th)] = portrait_settings(th)
        s[("viewer", "portrait", th)] = portrait_viewer(th)
        s[("slide-library", "portrait", th)] = portrait_slide(th)
        s[("reader", "landscape", th)] = landscape_reader(th)
        s[("band", "landscape", th)] = landscape_reader(th, band_on=True)
        s[("drawer", "landscape", th)] = landscape_reader(th, drawer=1.0)
        s[("drawer-mid", "landscape", th)] = landscape_reader(th, drawer=0.5)
        s[("drawer-pressed", "landscape", th)] = landscape_reader(th, drawer=1.0, pressed="pause")
        s[("library", "landscape", th)] = landscape_library(th)
        s[("contents", "landscape", th)] = landscape_contents(th)
        s[("settings", "landscape", th)] = landscape_settings(th)
        s[("viewer", "landscape", th)] = landscape_viewer(th)
    return s


def main(argv):
    if not argv or argv[0].startswith("-"):
        print(__doc__)
        return 2
    out = Path(argv[0])
    out.mkdir(parents=True, exist_ok=True)
    scale = int(argv[argv.index("--scale") + 1]) if "--scale" in argv else 2
    shots = shots_all()
    for (s, o, th), im in shots.items():
        im.save(out / f"depth-{s}-{o}-{th}.png")
    for o, cols in (("portrait", 5), ("landscape", 3)):
        names = [n for (n, oo, th) in shots if oo == o and th == "light"]
        w, h = shots[(names[0], o, "light")].size
        cells = [(n, th) for n in names for th in ("light", "dark")]
        cols2 = cols * 2
        rows = (len(cells) + cols2 - 1) // cols2
        pad = 8
        sheet = Image.new("RGB", (pad + cols2 * (w * scale + pad), pad + rows * (h * scale + pad)), (44, 44, 48))
        for k, (n, th) in enumerate(cells):
            im = shots[(n, o, th)].resize((w * scale, h * scale), Image.NEAREST)
            sheet.paste(im, (pad + (k % cols2) * (w * scale + pad), pad + (k // cols2) * (h * scale + pad)))
        sheet.save(out / f"depth-sheet-{o}.png")
    if "--report" in argv:
        report()
    print(f"{len(shots)} mockups -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
