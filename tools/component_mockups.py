#!/usr/bin/env python3
"""component_mockups.py - palette candidates and component mockups for
docs/ux/components.md.

Renders the same six portrait screens (240 x 432, 1:1 device pixels, every
pixel quantised to RGB565 as the LCD shows it) for each candidate palette in
Light and Dark, composed only from the components of docs/ux/components.md:

  1 reader playing (floating status pill)   4 Settings (heading / segmented)
  2 reader browsing away (pill: Back)       5 Library (book cards)
  3 drawer open over the page (sheet+scrim) 6 Contents (chapter card, rows)

Rounded bodies are drawn through 4x-supersampled alpha masks (the same
masks tools/make_depth_assets.py is to pre-render), shadows from the
elevation tokens E0..E4. No numpy: Pillow only.

usage: tools/component_mockups.py OUTDIR [--report]
  writes OUTDIR/pal-1.png, pal-2.png, pal-3.png, pal-all.png
  --report  print the 565 hex, contrast and banding tables (markdown)
"""
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

REPO = Path(__file__).resolve().parent.parent
W, H = 240, 432
SS = 4                                   # supersampling for masks and icons

F_VIBES = str(REPO / "fonts/vibes-mono/VibesMono-Regular.ttf")
F_INTER = str(REPO / "third_party/fonts/inter/Inter-Regular.ttf")
F_INTER_SB = str(REPO / "third_party/fonts/inter/Inter-SemiBold.ttf")
_fonts = {}


def font(kind, size):
    k = (kind, size)
    if k not in _fonts:
        path = {"book": F_VIBES, "ui": F_INTER, "sb": F_INTER_SB}[kind]
        _fonts[k] = ImageFont.truetype(path, size)
    return _fonts[k]


# Type scale (components.md 1.5): role -> (face, px, line height)
TYPE = {
    "book": ("book", 14, 20), "title": ("sb", 20, 28), "row": ("ui", 16, 24),
    "row_sb": ("sb", 16, 24), "ui": ("ui", 14, 20), "ui_sb": ("sb", 14, 20),
    "caption": ("ui", 12, 16), "overline": ("sb", 11, 16),
}


def tf(role):
    k, s, _ = TYPE[role]
    return font(k, s)


# ------------------------------------------------------------------ colour

def hx(s):
    s = s.lstrip("#")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def q565(c):
    r, g, b = c
    return (round(r * 31 / 255), round(g * 63 / 255), round(b * 31 / 255))


def e565(q):
    r, g, b = q
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def _lab(c):
    def f(t):
        return t ** (1 / 3) if t > 216 / 24389 else (24389 / 27 * t + 16) / 116
    r, g, b = (lin(x) for x in c)
    X = (0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047
    Y = 0.2126 * r + 0.7152 * g + 0.0722 * b
    Z = (0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883
    fx, fy, fz = f(X), f(Y), f(Z)
    return (116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz))


_snaps = {}


def snap(c):
    """Nearest RGB565 level in CIELAB (dE76) among the 8 neighbours of the
    per-channel rounding: the device colour of a design hex."""
    c = tuple(c)
    if c not in _snaps:
        L0 = _lab(c)
        r, g, b = c
        best = None
        for qr in {r * 31 // 255, min(31, r * 31 // 255 + 1)}:
            for qg in {g * 63 // 255, min(63, g * 63 // 255 + 1)}:
                for qb in {b * 31 // 255, min(31, b * 31 // 255 + 1)}:
                    e = e565((qr, qg, qb))
                    L1 = _lab(e)
                    d = sum((L0[i] - L1[i]) ** 2 for i in range(3)) ** 0.5
                    if best is None or d < best[0]:
                        best = (d, e)
        _snaps[c] = best[1]
    return _snaps[c]


def tohex(c):
    return "#%02X%02X%02X" % tuple(c)


def lin(v):
    v /= 255
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def lum(c):
    r, g, b = (lin(x) for x in c)
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def contrast(a, b):
    la, lb = lum(a), lum(b)
    if la < lb:
        la, lb = lb, la
    return (la + 0.05) / (lb + 0.05)


def mix(a, b, t):
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


# ---------------------------------------------------------------- palettes
# Design hexes; every role is snapped to its RGB565 level before use, and the
# docs list the snapped (565-exact) value. Roles: components.md 1.1.

PALETTES = [
    {
        "id": 1, "name": "Graphite",
        "about": "cool near-white paper, graphite ink, one blue accent",
        "light": dict(
            paper="#F7F9FC", raised="#FFFFFF", sheet="#FFFFFF", float="#FFFFFF", well="#E6EAEF",
            line="#DCE0E6", line_strong="#7A828E", ink="#1C1F24", ink_body="#2B2F36", ink_soft="#5A616C",
            ink_faint="#7A828E", accent="#2858C8", accent_fill="#2858C8", on_accent="#FFFFFF",
            mark_tint="#E2EAFA", mark_ink="#151820", mark_bar="#2858C8", warn="#B3261E",
            shadow="#0C1424", scrim="#0C1424", scrim_a=0.30, hi=("#FFFFFF", 0.0), edge=("#0C1424", 0.07),
            sk=1.0),
        "dark": dict(
            paper="#121418", raised="#1C1F25", sheet="#22262D", float="#2A2F37", well="#0B0D10",
            line="#2B3038", line_strong="#7A8291", ink="#ECEFF4", ink_body="#C8CED8", ink_soft="#9BA3AF",
            ink_faint="#7A8291", accent="#82A8FF", accent_fill="#3463D6", on_accent="#FFFFFF",
            mark_tint="#1F2B46", mark_ink="#F4F7FC", mark_bar="#82A8FF", warn="#FF8A80",
            shadow="#000000", scrim="#000000", scrim_a=0.50, hi=("#FFFFFF", 0.07), edge=("#FFFFFF", 0.05),
            sk=2.2),
    },
    {
        "id": 2, "name": "Ink & Slate",
        "about": "pure neutral greys, deep teal accent",
        "light": dict(
            paper="#F7F7F7", raised="#FFFFFF", sheet="#FFFFFF", float="#FFFFFF", well="#E7E7E7",
            line="#DEDEDE", line_strong="#7F7F7F", ink="#191919", ink_body="#262626", ink_soft="#5C5C5C",
            ink_faint="#7F7F7F", accent="#0B6B68", accent_fill="#0B6B68", on_accent="#FFFFFF",
            mark_tint="#DCECEA", mark_ink="#121212", mark_bar="#0B6B68", warn="#B3261E",
            shadow="#000000", scrim="#000000", scrim_a=0.30, hi=("#FFFFFF", 0.0), edge=("#000000", 0.07),
            sk=1.0),
        "dark": dict(
            paper="#181818", raised="#202020", sheet="#282828", float="#303030", well="#101010",
            line="#383838", line_strong="#858585", ink="#EDEDED", ink_body="#CDCDCD", ink_soft="#A0A0A0",
            ink_faint="#858585", accent="#4CBDB3", accent_fill="#127A74", on_accent="#FFFFFF",
            mark_tint="#173331", mark_ink="#F5F5F5", mark_bar="#4CBDB3", warn="#FF8A80",
            shadow="#000000", scrim="#000000", scrim_a=0.50, hi=("#FFFFFF", 0.07), edge=("#FFFFFF", 0.05),
            sk=2.2),
    },
    {
        "id": 3, "name": "Night-first",
        "about": "true-black dark built first, cool blue-grey light, indigo accent",
        "light": dict(
            paper="#EDF0F4", raised="#FFFFFF", sheet="#FFFFFF", float="#FFFFFF", well="#E0E4EA",
            line="#D3D8E0", line_strong="#737B88", ink="#0E1116", ink_body="#1D222A", ink_soft="#515967",
            ink_faint="#737B88", accent="#4B44C9", accent_fill="#4B44C9", on_accent="#FFFFFF",
            mark_tint="#E1E0FA", mark_ink="#0E1116", mark_bar="#4B44C9", warn="#B3261E",
            shadow="#0A0F1E", scrim="#0A0F1E", scrim_a=0.32, hi=("#FFFFFF", 0.0), edge=("#0A0F1E", 0.08),
            sk=1.0),
        "dark": dict(
            paper="#000000", raised="#121418", sheet="#171A1F", float="#1E2228", well="#0C0E12",
            line="#262A31", line_strong="#6A7280", ink="#F2F4F7", ink_body="#CDD2DA", ink_soft="#959CA8",
            ink_faint="#6A7280", accent="#A3A1FF", accent_fill="#5048D8", on_accent="#FFFFFF",
            mark_tint="#1D1C40", mark_ink="#F6F7FF", mark_bar="#A3A1FF", warn="#FF8A80",
            shadow="#000000", scrim="#000000", scrim_a=0.60, hi=("#FFFFFF", 0.10), edge=("#FFFFFF", 0.08),
            sk=2.2),
    },
]

COLOR_ROLES = ["paper", "raised", "sheet", "float", "well", "line", "line_strong", "ink", "ink_body",
               "ink_soft", "ink_faint", "accent", "accent_fill", "on_accent", "mark_tint", "mark_ink",
               "mark_bar", "warn", "shadow", "scrim"]


def theme(p, t):
    d = p[t]
    out = {k: snap(hx(d[k])) for k in COLOR_ROLES}
    out.update(scrim_a=d["scrim_a"], sk=d["sk"], dark=(t == "dark"),
               hi=(snap(hx(d["hi"][0])), d["hi"][1]), edge=(snap(hx(d["edge"][0])), d["edge"][1]))
    return out


# ---------------------------------------------------------------- tokens
# Elevation (components.md 1.2): two Gaussian layers, light from straight
# above. (dy, sigma, opacity) for key and (sigma, opacity) for ambient, at
# Light strength; Dark multiplies opacity by the theme's sk (2.2).
ELEV = {
    0: None,
    1: ((1, 1.0, 0.10), (0.6, 0.06)),
    2: ((2, 2.5, 0.12), (0.8, 0.07)),
    3: ((4, 10.0, 0.16), (3.0, 0.08)),
    4: ((6, 9.0, 0.18), (2.5, 0.08)),
}
RADIUS = {"xs": 2, "s": 4, "m": 8, "l": 12, "xl": 16, "full": 999}
SPACE = [0, 4, 8, 12, 16, 20, 24, 32, 40, 48]


# ---------------------------------------------------------------- drawing

_masks = {}


def rmask(w, h, r, corners=(1, 1, 1, 1)):
    """Anti-aliased rounded-rect alpha mask, drawn at 4x and box-filtered:
    the corner masks make_depth_assets.py pre-renders."""
    r = min(r, w // 2, h // 2)
    k = (w, h, r, corners)
    if k not in _masks:
        m = Image.new("L", (w * SS, h * SS), 0)
        d = ImageDraw.Draw(m)
        d.rounded_rectangle([0, 0, w * SS - 1, h * SS - 1], r * SS, fill=255,
                            corners=tuple(bool(c) for c in corners))
        _masks[k] = m.resize((w, h), Image.BOX)
    return _masks[k]


def scale_mask(m, a):
    return m.point(lambda v: int(round(v * a)))


def fill_mask(img, color, mask, xy, alpha=1.0):
    if alpha <= 0:
        return
    if alpha < 1:
        mask = scale_mask(mask, alpha)
    img.paste(Image.new("RGB", mask.size, color), xy, mask)


def rect(img, x, y, w, h, color, alpha=1.0):
    fill_mask(img, color, Image.new("L", (w, h), 255), (x, y), alpha)


def shadow(img, T, x, y, w, h, r, level, corners=(1, 1, 1, 1), only_up=False):
    e = ELEV.get(level)
    if not e:
        return
    (dy, ks, ko), (as_, ao) = e
    k = T["sk"]
    pad = int(3 * max(ks, as_)) + abs(dy) + 2
    base = rmask(w, h, r, corners)
    acc = Image.new("L", (w + 2 * pad, h + 2 * pad), 0)
    for off, sig, op in ((dy, ks, ko), (0, as_, ao)):
        m = Image.new("L", acc.size, 0)
        m.paste(base, (pad, pad + off))
        m = m.filter(ImageFilter.GaussianBlur(sig))
        acc = ImageChops.add(acc, scale_mask(m, min(1.0, op * k)))
    fill_mask(img, T["shadow"], acc, (x - pad, y - pad))


def rim(mask, dy):
    """The mask minus itself shifted by dy: a 1 px rim that follows the
    rounded corners (top rim for dy=1)."""
    sh = Image.new("L", mask.size, 0)
    sh.paste(mask, (0, dy))
    return ImageChops.subtract(mask, sh)


def ring(w, h, r, corners=(1, 1, 1, 1)):
    outer = rmask(w, h, r, corners)
    inner = Image.new("L", (w, h), 0)
    inner.paste(rmask(w - 2, h - 2, max(0, r - 1), corners), (1, 1))
    return ImageChops.subtract(outer, inner)


def body(img, T, x, y, w, h, r, fill, level=0, corners=(1, 1, 1, 1), edge=True, hi=True):
    """One raised body: shadow, AA fill, lit top rim, hairline edge."""
    shadow(img, T, x, y, w, h, r, level, corners)
    m = rmask(w, h, r, corners)
    fill_mask(img, fill, m, (x, y))
    if edge and T["edge"][1] > 0:
        fill_mask(img, T["edge"][0], ring(w, h, r, corners), (x, y), T["edge"][1])
    if hi and T["hi"][1] > 0:
        fill_mask(img, T["hi"][0], rim(m, 1), (x, y), T["hi"][1])


def text(img, s, x, y, role, color, anchor="ls", track=0.0):
    d = ImageDraw.Draw(img)
    f = tf(role)
    if not track:
        d.text((x, y), s, font=f, fill=color, anchor=anchor)
        return f.getlength(s)
    if anchor[0] == "r":
        x -= width(s, role, track)
    cx = x
    for ch in s:
        d.text((cx, y), ch, font=f, fill=color, anchor="l" + anchor[1])
        cx += f.getlength(ch) + track
    return cx - x


def wrap(s, role, maxw, maxlines):
    out, cur = [], ""
    for wd in s.split():
        t = (cur + " " + wd).strip()
        if width(t, role) <= maxw or not cur:
            cur = t
        else:
            out.append(cur)
            cur = wd
    out.append(cur)
    if len(out) > maxlines:
        out = out[:maxlines]
        while width(out[-1] + "…", role) > maxw:
            out[-1] = out[-1][:-1]
        out[-1] += "…"
    return out


def width(s, role, track=0.0):
    return tf(role).getlength(s) + track * max(0, len(s) - 1)


# ------------------------------------------------------------------ icons
# 24 px (or 16/20) stroke icons, drawn at 4x and box-filtered: 2 px stroke.

def icon(img, name, x, y, size, color, alpha=1.0):
    S = size * SS
    m = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(m)
    u = S / 24.0                       # design units: 24 grid
    sw = max(1, int(round(2 * u)))

    def P(px, py):
        return (px * u, py * u)

    def line(pts, w=sw):
        d.line([P(*p) for p in pts], fill=255, width=w, joint="curve")
        for p in (pts[0], pts[-1]):
            cx, cy = P(*p)
            d.ellipse([cx - w / 2, cy - w / 2, cx + w / 2, cy + w / 2], fill=255)

    if name == "play":
        d.polygon([P(8, 5.5), P(19, 12), P(8, 18.5)], fill=255)
    elif name == "pause":
        d.rounded_rectangle([P(7, 5.5), P(10.5, 18.5)], 1 * u, fill=255)
        d.rounded_rectangle([P(13.5, 5.5), P(17, 18.5)], 1 * u, fill=255)
    elif name == "chev":
        line([(9.5, 6), (15.5, 12), (9.5, 18)])
    elif name == "library":                 # two books on a shelf
        d.rounded_rectangle([P(4, 4), P(9, 20)], 1.2 * u, outline=255, width=sw)
        d.rounded_rectangle([P(11, 4), P(16, 20)], 1.2 * u, outline=255, width=sw)
        line([(17.2, 5.2), (21, 19.2)])
    elif name == "contents":
        for yy in (7, 12, 17):
            d.ellipse([P(4, yy - 1.4), P(6.8, yy + 1.4)], fill=255)
            line([(10, yy), (20, yy)])
    elif name == "bookmark":
        d.line([P(6.5, 4), P(17.5, 4), P(17.5, 20.5), P(12, 16), P(6.5, 20.5), P(6.5, 4)],
               fill=255, width=sw, joint="curve")
    elif name == "settings":                # gear: ring + 8 teeth + hub
        import math
        cx, cy = P(12, 12)
        for i in range(8):
            a = i * math.pi / 4
            pts = []
            for da, rr in ((-0.22, 6.2), (0.22, 6.2), (0.16, 9.6), (-0.16, 9.6)):
                pts.append((cx + math.cos(a + da) * rr * u, cy + math.sin(a + da) * rr * u))
            d.polygon(pts, fill=255)
        rr = 7 * u
        d.ellipse([cx - rr, cy - rr, cx + rr, cy + rr], fill=255)
        rr = 3 * u
        d.ellipse([cx - rr, cy - rr, cx + rr, cy + rr], fill=0)
    elif name == "now":                     # now reading: dot + two waves
        d.ellipse([P(3.5, 9), P(9.5, 15)], fill=255)
        d.arc([P(5, 5), P(17, 19)], -50, 50, fill=255, width=sw)
        d.arc([P(3, 1.5), P(21.5, 22.5)], -50, 50, fill=255, width=sw)
    elif name == "eq":                      # equaliser bars (playing)
        for bx, top in ((5, 9), (10.5, 4.5), (16, 12)):
            d.rounded_rectangle([P(bx, top), P(bx + 3, 19.5)], 1.2 * u, fill=255)
    m = m.resize((size, size), Image.BOX)
    fill_mask(img, color, m, (x, y), alpha)


# ------------------------------------------------------------ components
# Each is defined once (components.md 2) and used by every screen.

def page(T):
    return Image.new("RGB", (W, H), T["paper"])


def fade(img, T, y0, y1, top):
    """Paper fade over scrolling content (Surface/Page fade token)."""
    h = y1 - y0
    g = Image.linear_gradient("L").resize((1, h))       # 0 at top -> 255 bottom
    if top:
        g = g.point(lambda v: 255 - v)
    g = g.point(lambda v: int(255 * (v / 255) ** 1.4)).resize((W, h))
    fill_mask(img, T["paper"], g, (0, y0))


def reader_fades(img, T):
    """Reader viewport insets: 8 px solid + 24 px fade at the top, a 48 px
    fade ending 8 px above the pill and solid paper under it."""
    rect(img, 0, 0, W, 8, T["paper"])
    fade(img, T, 8, 32, top=True)
    fade(img, T, H - 120, H - 64, top=False)
    rect(img, 0, H - 64, W, 64, T["paper"])


def header(img, T, title, meta=None, raised=False):
    if raised:
        shadow(img, T, -8, -20, W + 16, 72, 0, 1)
        rect(img, 0, 0, W, 52, T["paper"])
    text(img, title, 20, 36, "title", T["ink"])
    if meta:
        text(img, meta, W - 20, 35, "ui", T["ink_soft"], anchor="rs")


def section(img, T, label, y, x=20):
    """Section header: Inter SemiBold 11 caps, tracking +0.8, ink_soft."""
    text(img, label.upper(), x, y, "overline", T["ink_soft"], track=0.8)


def progress(img, T, x, y, w, frac, h=4, track=None):
    fill_mask(img, track or T["well"], rmask(w, h, h // 2), (x, y))
    fw = max(h, int(round(w * frac)))
    fill_mask(img, T["accent"], rmask(fw, h, h // 2), (x, y))


def disc(img, T, x, y, d, kind):
    """State disc inside the pill / icon button: filled accent when
    playing, outlined when paused / idle."""
    if kind in ("playing", "button"):
        fill_mask(img, T["accent_fill"], rmask(d, d, d // 2), (x, y))
        icon(img, "pause", x + (d - 16) // 2, y + (d - 16) // 2, 16, T["on_accent"])
    elif kind == "button_play":
        fill_mask(img, T["accent_fill"], rmask(d, d, d // 2), (x, y))
        icon(img, "play", x + (d - 16) // 2 + 1, y + (d - 16) // 2, 16, T["on_accent"])
    elif kind == "paused":
        fill_mask(img, T["line_strong"], ring(d, d, d // 2), (x, y))
        icon(img, "play", x + (d - 16) // 2 + 1, y + (d - 16) // 2, 16, T["ink"])
    elif kind == "now":
        fill_mask(img, T["mark_tint"], rmask(d, d, d // 2), (x, y))
        icon(img, "now", x + (d - 16) // 2, y + (d - 16) // 2, 16, T["accent"])


def pill(img, T, state, pct="41%", left="12 min left"):
    """Floating status pill, E4, h 40, r full, bottom-centre, 16 px above
    the bottom edge."""
    h, d = 40, 28
    if state == "back":
        label = "Back"
        w = 6 + d + 8 + int(width(label, "ui_sb")) + 16
    else:
        w = 6 + d + 10 + int(width(pct, "ui_sb")) + 8 + int(width(left, "ui")) + 16
    x, y = (W - w) // 2, H - 16 - h
    body(img, T, x, y, w, h, h // 2, T["float"], level=4)
    disc(img, T, x + 6, y + 6, d, "now" if state == "back" else state)
    cx = x + 6 + d + 10
    if state == "back":
        text(img, label, x + 6 + d + 8, y + 25, "ui_sb", T["accent"])
    else:
        cx += text(img, pct, cx, y + 25, "ui_sb", T["ink"]) + 8
        text(img, left, cx, y + 25, "ui", T["ink_soft"])


# ------------------------------------------------------------- the book

BOOK = [
    ("Every evening, just as the sun slipped behind the hills, Mara climbed the winding "
     "path to the old stone lighthouse.", 0),
    ("She carried a small brass lantern carefully in her right hand.", 0),
    ("At the top of the tower, she trimmed the wick and lit the great lamp.", 1),
    ("Its beam swept slowly across the quiet harbor and the sleeping boats.", 1),
    ("The fishermen on the shore knew that the lantern keeper was watching over them.", 2),
    ("Some nights the fog rolled in thick and grey, and the lamp was the only star "
     "left in the sky.", 3),
    ("On those nights Mara stayed until dawn, counting the slow turns of the light.", 3),
    ("When the boats came home she waved from the gallery, and they blinked their "
     "lanterns back at her.", 4),
]
LMARGIN, LWIDTH, LH = 20, 200, 20


def layout():
    """Greedy wrap; returns lines of [(word, sentence index, x)], paragraph
    breaks as None."""
    f = tf("book")
    sp = f.getlength(" ")
    lines, cur, cx, par = [], [], 0, None
    for si, (s, p) in enumerate(BOOK):
        if par is not None and p != par:
            lines.append(cur)
            lines.append(None)
            cur, cx = [], 0
        par = p
        for wd in s.split():
            wl = f.getlength(wd)
            if cur and cx + wl > LWIDTH:
                lines.append(cur)
                cur, cx = [], 0
            cur.append((wd, si, cx, wl))
            cx += wl + sp
    lines.append(cur)
    return lines


def book_text(img, T, top, current=None):
    y = top
    for ln in layout():
        if ln is None:
            y += LH // 2
            continue
        if current is not None:
            ws = [w for w in ln if w[1] == current]
            if ws:
                x0 = LMARGIN + ws[0][2] - 3
                x1 = LMARGIN + ws[-1][2] + ws[-1][3] + 3
                fill_mask(img, T["mark_tint"], rmask(int(x1 - x0), LH, RADIUS["s"]), (int(x0), y))
        for wd, si, wx, wl in ln:
            col = T["mark_ink"] if si == current else T["ink_body"]
            text(img, wd, LMARGIN + wx, y + 15, "book", col)
        y += LH
    return y


# ---------------------------------------------------------------- screens

def scr_reader(T, state="playing"):
    img = page(T)
    if state == "back":
        book_text(img, T, -128)          # scrolled away: a line passes under the top fade
    else:
        book_text(img, T, 24, current=2)
    reader_fades(img, T)
    pill(img, T, state)
    return img


def scr_drawer(T):
    img = page(T)
    book_text(img, T, 32, current=2)
    reader_fades(img, T)
    rect(img, 0, 0, W, H, T["scrim"], T["scrim_a"])
    top = 116
    sh = H - top + 24
    body(img, T, 0, top, W, sh, RADIUS["xl"], T["sheet"], level=3, corners=(1, 1, 0, 0))
    fill_mask(img, T["line_strong"], rmask(36, 4, 2), ((W - 36) // 2, top + 8), 0.55)
    y = top + 24
    text(img, "CHAPTER 3 OF 12", 20, y + 12, "overline", T["ink_soft"], track=0.8)
    text(img, "The Lighthouse", 20, y + 38, "title", T["ink"])
    disc(img, T, W - 20 - 40, y + 6, 40, "button_play")
    y += 56
    progress(img, T, 20, y, W - 40, 0.41)
    text(img, "Paused  ·  41%", 20, y + 22, "caption", T["ink_soft"])
    text(img, "12 min left", W - 20, y + 22, "caption", T["ink_soft"], anchor="rs")
    y += 36
    for name, label in (("contents", "Contents"), ("bookmark", "Bookmarks"),
                        ("library", "Library"), ("settings", "Settings")):
        icon(img, name, 20, y + 12, 24, T["ink_soft"])
        text(img, label, 56, y + 30, "row", T["ink"])
        icon(img, "chev", W - 20 - 16, y + 16, 16, T["ink_faint"])
        y += 48
    return img


def segmented(img, T, x, y, w, options, sel, disabled=False):
    h = 36
    fill_mask(img, T["well"], rmask(w, h, 10), (x, y))
    if not T["dark"]:
        fill_mask(img, T["shadow"], rim(rmask(w, h, 10), 1), (x, y), 0.06)
    n = len(options)
    sw = (w - 4) / n
    for i, o in enumerate(options):
        sx = int(round(x + 2 + i * sw))
        ex = int(round(x + 2 + (i + 1) * sw))
        if i == sel:
            body(img, T, sx, y + 2, ex - sx, h - 4, RADIUS["m"], T["float"] if T["dark"] else T["raised"], level=1)
        role = "ui_sb" if i == sel else "ui"
        col = T["ink"] if i == sel else T["ink_soft"]
        if disabled:
            col = T["ink_faint"]
        text(img, o, (sx + ex) / 2, y + 23, role, col, anchor="ms")


def scr_settings(T):
    img = page(T)
    header(img, T, "Settings")
    y = 64
    rows = [("Theme", ["Light", "Dark", "Auto"], 0), ("Book font", ["Vibes", "Inter"], 0),
            ("Text size", ["Small", "Medium", "Large"], 1), ("Speed", ["0.8×", "1×", "1.25×", "1.5×"], 1),
            ("Orientation", ["Auto", "Portrait", "Wide"], 0)]
    for label, opts, sel in rows:
        text(img, label, 20, y + 14, "ui_sb", T["ink"])
        segmented(img, T, 16, y + 24, W - 32, opts, sel)
        y += 76
    fade(img, T, H - 40, H, top=False)
    return img


COVERS = [("#2D4B73", "#D8E2F0"), ("#1F5E5B", "#D4ECE8"), ("#4A4F5A", "#E4E6EA"), ("#5A4A6E", "#E7E0F0")]


def cover(img, T, x, y, i, title):
    w, h = 48, 68
    bg, fg = hx(COVERS[i][0]), hx(COVERS[i][1])
    shadow(img, T, x, y, w, h, RADIUS["s"], 1)
    c = Image.new("RGB", (w, h), bg)
    d = ImageDraw.Draw(c)
    d.ellipse([w // 2 - 9, 14, w // 2 + 9, 32], outline=mix(bg, fg, 0.6), width=2)
    d.rectangle([0, h - 18, w, h], fill=mix(bg, (0, 0, 0), 0.25))
    words = title.split()
    ini = "".join(wd[0] for wd in words if wd[0].isupper())[:2]
    d.text((w // 2, h - 6), ini, font=font("sb", 11), fill=fg, anchor="ms")
    c.paste(Image.new("RGB", (w, 1), mix(bg, (255, 255, 255), 0.25)), (0, 0))   # lit top rim
    img.paste(c, (x, y), rmask(w, h, RADIUS["s"]))


def book_card(img, T, x, y, w, i, title, status, frac, current=False):
    h = 100
    body(img, T, x, y, w, h, RADIUS["l"], T["raised"], level=2)
    cover(img, T, x + 12, y + 16, i, title)
    tx = x + 12 + 48 + 12
    tl = wrap(title, "row_sb", x + w - 16 - tx, 2)
    ty = y + 32 if len(tl) == 1 else y + 28
    for i2, ln in enumerate(tl):
        text(img, ln, tx, ty + 20 * i2, "row_sb", T["ink"])
    sy = ty + 20 * (len(tl) - 1) + 22
    if current:
        icon(img, "eq", tx - 1, sy - 13, 16, T["accent"])
        text(img, status, tx + 18, sy, "ui", T["accent"])
    else:
        text(img, status, tx, sy, "ui", T["ink_soft"])
    if frac is not None:
        progress(img, T, tx, y + h - 20, x + w - 16 - tx, frac)


def scr_library(T):
    img = page(T)
    header(img, T, "Library", "4 books")
    x, w, y = 16, W - 32, 60
    books = [("The Lantern Keeper", "Ch 3 · Playing", 0.41, True),
             ("The Tide Almanac", "62% · 1 h 5 min left", 0.62, False),
             ("Thinking in Systems", "New", None, False),
             ("Harbor Lights", "Finished", 1.0, False)]
    for i, (t, s, f, cur) in enumerate(books):
        book_card(img, T, x, y, w, i, t, s, f, cur)
        y += 100 + 12
    fade(img, T, H - 40, H, top=False)
    return img


def chapter_card(img, T, x, y, w, n, title, sub, frac):
    h = 72
    body(img, T, x, y, w, h, RADIUS["l"], T["raised"], level=2)
    fill_mask(img, T["mark_bar"], rmask(3, h - 24, 2), (x + 6, y + 12))
    text(img, str(n), x + 16, y + 28, "ui", T["accent"])
    text(img, title, x + 40, y + 28, "row_sb", T["ink"])
    text(img, sub, x + 40, y + 48, "ui", T["accent"])
    progress(img, T, x + 40, y + 58, w - 40 - 16, frac)


def list_row(img, T, y, n, title, right, ico=None):
    if ico:
        icon(img, ico, 20, y + 14, 20, T["ink_soft"])
    else:
        text(img, str(n), 20, y + 30, "ui", T["ink_faint"])
    text(img, title, 44, y + 30, "row", T["ink"])
    text(img, right, W - 20, y + 30, "ui", T["ink_soft"], anchor="rs")


def scr_contents(T):
    img = page(T)
    header(img, T, "Contents", "Ch 3 of 12")
    y = 56
    for n, t, tm in ((1, "The Path", "6:12"), (2, "The Lantern", "8:40")):
        list_row(img, T, y, n, t, tm)
        y += 44
    y += 4
    chapter_card(img, T, 12, y, W - 24, 3, "The Lighthouse", "Now reading · 41%", 0.41)
    y += 72 + 4
    for n, t, tm in ((4, "Fog", "7:05"), (5, "The Gallery", "9:31")):
        list_row(img, T, y, n, t, tm)
        y += 44
    y += 16
    section(img, T, "Bookmarks", y)
    y += 4
    for t, tm in (("The only star left", "Ch 3"), ("Boats come home", "Ch 5")):
        list_row(img, T, y, 0, t, tm, ico="bookmark")
        y += 44
    fade(img, T, H - 40, H, top=False)
    return img


SCREENS = [("Reader · playing", lambda T: scr_reader(T, "playing")),
           ("Reader · browsing", lambda T: scr_reader(T, "back")),
           ("Drawer", scr_drawer),
           ("Settings", scr_settings),
           ("Library", scr_library),
           ("Contents", scr_contents)]


def to565(img):
    lr = [e565((round(v * 31 / 255), 0, 0))[0] for v in range(256)]
    lg = [e565((0, round(v * 63 / 255), 0))[1] for v in range(256)]
    return img.point(lr + lg + lr)


# ------------------------------------------------------------- the sheet

GAP, TOP, LAB = 24, 72, 28


def palette_sheet(p):
    n = len(SCREENS)
    SW = n * W + (n + 1) * GAP
    SH = TOP + 2 * (LAB + H + GAP) + 72
    sheet = Image.new("RGB", (SW, SH), (226, 228, 232))
    d = ImageDraw.Draw(sheet)
    d.rectangle([0, TOP + LAB + H + GAP // 2, SW, SH], fill=(28, 30, 34))
    d.text((GAP, 40), "%d  %s" % (p["id"], p["name"]), font=font("sb", 24), fill=(20, 22, 26), anchor="ls")
    d.text((GAP + font("sb", 24).getlength("%d  %s" % (p["id"], p["name"])) + 16, 40), p["about"],
           font=font("ui", 15), fill=(80, 86, 96), anchor="ls")
    d.text((GAP, 62), "240 x 432 at 1:1, RGB565.  Top: Light.  Bottom: Dark.", font=font("ui", 12),
           fill=(100, 106, 116), anchor="ls")
    for row, t in enumerate(("light", "dark")):
        T = theme(p, t)
        y0 = TOP + row * (LAB + H + GAP)
        lab = (40, 44, 52) if t == "light" else (200, 204, 212)
        for i, (name, fn) in enumerate(SCREENS):
            x0 = GAP + i * (W + GAP)
            d.text((x0, y0 + 18), "%d  %s" % (i + 1, name), font=font("sb", 13), fill=lab, anchor="ls")
            d.text((x0 + W, y0 + 18), t, font=font("ui", 12), fill=lab, anchor="rs")
            sheet.paste(to565(fn(T)), (x0, y0 + LAB))
    # swatches
    for t in ("light", "dark"):
        T = theme(p, t)
        y = SH - (64 if t == "light" else 34)
        x = GAP
        d.text((x, y + 13), t, font=font("sb", 11), fill=(200, 204, 212), anchor="ls")
        x += 40
        for role in ("paper", "raised", "sheet", "float", "well", "ink", "ink_body", "ink_soft", "accent", "accent_fill", "mark_tint"):
            d.rounded_rectangle([x, y, x + 18, y + 18], 4, fill=T[role], outline=(90, 94, 100))
            d.text((x + 24, y + 13), "%s %s" % (role, tohex(T[role])), font=font("ui", 11),
                   fill=(200, 204, 212), anchor="ls")
            x += 24 + int(font("ui", 11).getlength("%s %s" % (role, tohex(T[role])))) + 18
    return sheet


# ------------------------------------------------------------- reporting

TEXT_PAIRS = [("ink", 7.0), ("ink_body", 7.0), ("ink_soft", 4.5), ("accent", 4.5),
              ("ink_faint", 3.0), ("line_strong", 3.0)]


def report(p):
    out = ["### %d. %s\n" % (p["id"], p["name"])]
    out.append("| Role | Light | Dark |\n|---|---|---|")
    L, D = theme(p, "light"), theme(p, "dark")
    for r in COLOR_ROLES:
        out.append("| %s | %s | %s |" % (r, tohex(L[r]), tohex(D[r])))
    out.append("| scrim opacity | %.2f | %.2f |" % (L["scrim_a"], D["scrim_a"]))
    out.append("\nContrast (WCAG 2), worst surface first:\n")
    out.append("| Theme | Fill | " + " | ".join("%s (%.1f)" % (r, t) for r, t in TEXT_PAIRS)
               + " | mark_ink on mark_tint (7) | on_accent on accent_fill (4.5) | mark_bar on paper (3) |")
    out.append("|" + "---|" * (len(TEXT_PAIRS) + 5))
    worst = 99
    fails = []
    for tname, T in (("light", L), ("dark", D)):
        for fill in ("paper", "raised", "sheet", "float", "well"):
            cs = []
            for r, th in TEXT_PAIRS:
                c = contrast(T[r], T[fill])
                cs.append(c)
                if c < th:
                    fails.append("%s %s on %s %.2f < %.1f" % (tname, r, fill, c, th))
            row = "| %s | %s | " % (tname, fill) + " | ".join("%.2f" % c for c in cs)
            if fill == "paper":
                a = contrast(T["mark_ink"], T["mark_tint"])
                b = contrast(T["on_accent"], T["accent_fill"])
                c = contrast(T["mark_bar"], T["paper"])
                for v, th, nm in ((a, 7, "mark_ink"), (b, 4.5, "on_accent"), (c, 3, "mark_bar")):
                    if v < th:
                        fails.append("%s %s %.2f" % (tname, nm, v))
                row += " | %.2f | %.2f | %.2f |" % (a, b, c)
            else:
                row += " | | | |"
            out.append(row)
    # banding: the E3 sheet shadow and E4 pill shadow down-edge over paper,
    # blended at 8 bit then quantised to 565; widest flat run in px.
    out.append("\nRGB565 banding (shadow ramps over paper, no dither; widest flat run, distinct levels):\n")
    for tname, T in (("light", L), ("dark", D)):
        cells = []
        for lvl in (2, 3, 4):
            (dy, ks, ko), (as_, ao) = ELEV[lvl]
            img = Image.new("RGB", (40, 120), T["paper"])
            shadow(img, T, 0, 10, 40, 40, 0, lvl)
            col = [img.getpixel((20, y)) for y in range(50, 120)]
            q = [snap(c) for c in col if c != T["paper"]] or [T["paper"]]
            runs, best, last = 0, 0, None
            for c in q:
                runs = runs + 1 if c == last else 1
                best = max(best, runs)
                last = c
            dE = max(abs(a - b) for c, c2 in zip(col, [snap(c) for c in col]) for a, b in zip(c, c2))
            cells.append("E%d: %d px ramp, %d levels, widest %d px, max error %d/255" % (
                lvl, len(q), len(set(q)), best, dE))
        out.append("- %s: %s" % (tname, "; ".join(cells)))
    drift = []
    for t in ("light", "dark"):
        for r in COLOR_ROLES:
            a, b = hx(p[t][r]), snap(hx(p[t][r]))
            if a != b:
                drift.append("%s %s %s->%s" % (t, r, p[t][r].upper(), tohex(b)))
    out.append("\n565 snap (design -> device): " + ("; ".join(drift) if drift else "none"))
    out.append("\nContrast failures: " + ("; ".join(fails) if fails else "none"))
    return "\n".join(out), fails


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    outdir = Path(argv[0])
    outdir.mkdir(parents=True, exist_ok=True)
    sheets = []
    bad = []
    for p in PALETTES:
        s = palette_sheet(p)
        s.save(outdir / ("pal-%d.png" % p["id"]))
        sheets.append(s)
        txt, fails = report(p)
        bad += fails
        if "--report" in argv:
            print(txt + "\n")
    allw = max(s.size[0] for s in sheets)
    allh = sum(s.size[1] for s in sheets) + 8 * (len(sheets) - 1)
    a = Image.new("RGB", (allw, allh), (255, 255, 255))
    y = 0
    for s in sheets:
        a.paste(s, (0, y))
        y += s.size[1] + 8
    a.save(outdir / "pal-all.png")
    if bad:
        print("CONTRAST FAILURES:\n  " + "\n  ".join(bad), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
