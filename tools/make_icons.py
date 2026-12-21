#!/usr/bin/env python3
"""make_icons.py - ReadAlong icon set (docs/ux/polish-spec.md section 5).

Reads ui/icons/src/<name>.svg (24-unit viewBox, optional <name>@<px>.svg
hand-hinted overrides), rasterises each at 16x supersampling with Pillow,
box-downsamples to 8-bit alpha and writes:

  ui/icons/ra_icons.c   const LV_COLOR_FORMAT_A8 lv_image_dsc_t data (stride = w)
  ui/icons/ra_icons.h   enum RA_ICON_*, ra_icon(id, px)
  ui/icons/sheet.png    every icon at 1x and 4x for review

Outputs are committed like ui/fonts; the device build needs no Python.

SVG subset (enough for this set, no external renderer needed):
  elements  path, rect, circle, line, polyline, polygon
  path      M L H V C Q A Z (absolute and relative)
  fill      any colour paints; "none" does not; subpaths of one element
            combine even-odd
  stroke    round caps and joins; stroke-width="auto" = the size rule
            (2.0 px at 24, 1.75 at 20, 1.5 at 16, in output pixels)
  class="erase"  the element clears coverage instead of painting (holes)

Usage: python3 tools/make_icons.py [--check]
  --check  regenerate in memory and fail if the committed outputs differ.
"""
import argparse
import math
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw

REPO = Path(__file__).resolve().parent.parent
SRC = REPO / "ui" / "icons" / "src"
OUT = REPO / "ui" / "icons"
SS = 16  # supersampling factor
STROKE_PX = {16: 1.5, 20: 1.75, 24: 2.0}

# name -> sizes (polish spec section 5). Order fixes the enum.
ICONS = [
    ("back", (20,)),
    ("contents", (16, 20, 24)),
    ("settings", (20, 24)),
    ("chevron_right", (16, 20)),
    ("chevron_left", (20,)),
    ("play", (16, 20)),
    ("pause", (16, 20)),
    ("next_sentence", (16,)),
    ("prev_sentence", (16,)),
    ("unavailable", (16,)),
    ("now_reading", (16, 20)),
    ("return", (20,)),
    ("bookmark", (16, 20, 24)),
    ("figure", (16,)),
    ("audio_off", (16, 20)),
    ("warning", (20,)),
    ("check", (16, 20)),
    ("sleep_timer", (20,)),
    ("theme_light", (16,)),
    ("theme_dark", (16,)),
    ("zoom_out", (24,)),
    ("zoom_in", (24,)),
    ("fit", (24,)),
    ("chevron_down", (20,)),
    ("chevron_up", (20,)),
    ("search", (16, 20, 24)),
    ("backspace", (20,)),
    ("voice", (16,)),
    ("library", (20, 24)),     # components.md 3.3: drawer row
    ("eq", (16,)),             # components.md 3.2: playing book status
]

NUM = re.compile(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")
TOK = re.compile(r"[MmLlHhVvCcQqAaZz]|[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")


def arc_points(x1, y1, rx, ry, phi, fa, fs, x2, y2):
    """SVG endpoint arc -> list of points (excluding the start)."""
    if rx == 0 or ry == 0:
        return [(x2, y2)]
    rx, ry = abs(rx), abs(ry)
    cp, sp = math.cos(math.radians(phi)), math.sin(math.radians(phi))
    dx, dy = (x1 - x2) / 2, (y1 - y2) / 2
    x1p, y1p = cp * dx + sp * dy, -sp * dx + cp * dy
    lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry)
    if lam > 1:
        s = math.sqrt(lam)
        rx, ry = rx * s, ry * s
    num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p
    den = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    co = math.sqrt(max(0.0, num / den)) if den else 0.0
    if fa == fs:
        co = -co
    cxp, cyp = co * rx * y1p / ry, -co * ry * x1p / rx
    cx = cp * cxp - sp * cyp + (x1 + x2) / 2
    cy = sp * cxp + cp * cyp + (y1 + y2) / 2

    def ang(ux, uy, vx, vy):
        a = math.atan2(ux * vy - uy * vx, ux * vx + uy * vy)
        return a

    t1 = ang(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry)
    dt = ang((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry)
    if not fs and dt > 0:
        dt -= 2 * math.pi
    elif fs and dt < 0:
        dt += 2 * math.pi
    n = max(4, int(abs(dt) / (math.pi / 64)))
    pts = []
    for i in range(1, n + 1):
        t = t1 + dt * i / n
        x, y = rx * math.cos(t), ry * math.sin(t)
        pts.append((cp * x - sp * y + cx, sp * x + cp * y + cy))
    return pts


def parse_path(d):
    """-> list of (points, closed) subpaths in viewBox units."""
    toks = TOK.findall(d)
    subs, cur, closed = [], [], False
    x = y = sx = sy = 0.0
    i, cmd = 0, None

    def num():
        nonlocal i
        v = float(toks[i])
        i += 1
        return v

    def flush():
        nonlocal cur, closed
        if len(cur) > 1:
            subs.append((cur, closed))
        cur, closed = [], False

    while i < len(toks):
        if re.fullmatch(r"[A-Za-z]", toks[i]):
            cmd = toks[i]
            i += 1
            if cmd in "Zz":
                closed = True
                x, y = sx, sy
                flush()
                continue
        elif cmd is None:
            raise ValueError("path data must start with a command")
        rel = cmd.islower()
        c = cmd.upper()
        if c == "M":
            flush()
            nx, ny = num(), num()
            x, y = (x + nx, y + ny) if rel else (nx, ny)
            sx, sy = x, y
            cur = [(x, y)]
            cmd = "l" if rel else "L"
        elif c == "L":
            nx, ny = num(), num()
            x, y = (x + nx, y + ny) if rel else (nx, ny)
            cur.append((x, y))
        elif c == "H":
            nx = num()
            x = x + nx if rel else nx
            cur.append((x, y))
        elif c == "V":
            ny = num()
            y = y + ny if rel else ny
            cur.append((x, y))
        elif c in "CQ":
            k = 3 if c == "C" else 2
            p = [(num(), num()) for _ in range(k)]
            if rel:
                p = [(x + a, y + b) for a, b in p]
            ctrl = [(x, y)] + p
            for s in range(1, 25):
                t = s / 24
                pts = ctrl[:]
                while len(pts) > 1:
                    pts = [((1 - t) * a[0] + t * b[0], (1 - t) * a[1] + t * b[1]) for a, b in zip(pts, pts[1:])]
                cur.append(pts[0])
            x, y = p[-1]
        elif c == "A":
            rx, ry, phi, fa, fs, nx, ny = num(), num(), num(), num(), num(), num(), num()
            if rel:
                nx, ny = x + nx, y + ny
            cur.extend(arc_points(x, y, rx, ry, phi, int(fa), int(fs), nx, ny))
            x, y = nx, ny
        else:
            raise ValueError("unsupported path command " + cmd)
    flush()
    return subs


def circle_sub(cx, cy, r):
    n = 96
    return [([(cx + r * math.cos(2 * math.pi * k / n), cy + r * math.sin(2 * math.pi * k / n)) for k in range(n)], True)]


def element_subs(el):
    tag = el.tag.split("}")[-1]
    g = lambda k, dflt=0.0: float(el.get(k, dflt))
    if tag == "path":
        return parse_path(el.get("d", ""))
    if tag == "rect":
        x, y, w, h = g("x"), g("y"), g("width"), g("height")
        return [([(x, y), (x + w, y), (x + w, y + h), (x, y + h)], True)]
    if tag == "circle":
        return circle_sub(g("cx"), g("cy"), g("r"))
    if tag == "line":
        return [([(g("x1"), g("y1")), (g("x2"), g("y2"))], False)]
    if tag in ("polyline", "polygon"):
        v = [float(n) for n in NUM.findall(el.get("points", ""))]
        return [(list(zip(v[0::2], v[1::2])), tag == "polygon")]
    return []


def render(svg_path, px):
    root = ET.parse(svg_path).getroot()
    vb = [float(v) for v in root.get("viewBox", "0 0 24 24").split()]
    big = px * SS
    sc = big / vb[2]
    canvas = Image.new("L", (big, big), 0)
    for el in root.iter():
        subs = element_subs(el)
        if not subs:
            continue
        erase = "erase" in (el.get("class") or "").split()
        fill = el.get("fill", "#000")
        stroke = el.get("stroke", "none")
        mask = Image.new("L", (big, big), 0)
        tf = lambda p: ((p[0] - vb[0]) * sc, (p[1] - vb[1]) * sc)
        if fill != "none":
            acc = Image.new("L", (big, big), 0)
            for pts, _closed in subs:
                if len(pts) < 3:
                    continue
                m = Image.new("L", (big, big), 0)
                ImageDraw.Draw(m).polygon([tf(p) for p in pts], fill=255)
                acc = ImageChops.logical_xor(acc.convert("1"), m.convert("1")).convert("L")
            mask = ImageChops.lighter(mask, acc)
        if stroke != "none":
            sw = el.get("stroke-width", "1")
            w = STROKE_PX.get(px, 2.0) * SS if sw == "auto" else float(sw) * sc
            m = Image.new("L", (big, big), 0)
            dr = ImageDraw.Draw(m)
            r = w / 2
            for pts, closed in subs:
                q = [tf(p) for p in pts]
                if closed:
                    q = q + [q[0]]
                for a, b in zip(q, q[1:]):
                    dr.line([a, b], fill=255, width=max(1, int(round(w))))
                for p in q:
                    dr.ellipse([p[0] - r, p[1] - r, p[0] + r, p[1] + r], fill=255)
            mask = ImageChops.lighter(mask, m)
        if erase:
            canvas = ImageChops.subtract(canvas, mask)
        else:
            canvas = ImageChops.lighter(canvas, mask)
    return canvas.reduce(SS)


def source_for(name, px):
    hinted = SRC / f"{name}@{px}.svg"
    return hinted if hinted.exists() else SRC / f"{name}.svg"


def generate():
    images = {}
    for name, sizes in ICONS:
        for px in sizes:
            images[(name, px)] = render(source_for(name, px), px)
    c = ["/* ra_icons.c - GENERATED by tools/make_icons.py from the SVGs in ui/icons/src.",
         " * Do not edit. A8 alpha masks (stride = width), drawn with lv_image and",
         " * image_recolor_opa = COVER so a style picks the colour. */",
         '#include "ra_icons.h"', ""]
    total = 0
    for (name, px), im in images.items():
        data = im.tobytes()
        total += len(data)
        sym = f"{name}_{px}"
        c.append(f"static const uint8_t k_{sym}_map[{len(data)}] = {{")
        for row in range(px):
            line = data[row * px:(row + 1) * px]
            c.append("    " + ", ".join(f"0x{b:02x}" for b in line) + ",")
        c.append("};")
        c.append(f"static const lv_image_dsc_t k_{sym} = {{")
        c.append(f"    .header = {{ .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = {px}, .h = {px}, .stride = {px} }},")
        c.append(f"    .data_size = {len(data)},")
        c.append(f"    .data = k_{sym}_map,")
        c.append("};")
        c.append("")
    c.append("typedef struct { const lv_image_dsc_t *s16, *s20, *s24; } icon_sizes_t;")
    c.append("static const icon_sizes_t k_icons[RA_ICON_COUNT] = {")
    for name, sizes in ICONS:
        refs = [f"&k_{name}_{px}" if px in sizes else "NULL" for px in (16, 20, 24)]
        c.append(f"    [RA_ICON_{name.upper()}] = {{ {', '.join(refs)} }},")
    c.append("};")
    c.append("")
    c.append("const lv_image_dsc_t *ra_icon(int id, int px)")
    c.append("{")
    c.append("    if(id < 0 || id >= RA_ICON_COUNT) return NULL;")
    c.append("    const icon_sizes_t *s = &k_icons[id];")
    c.append("    /* Exact size first, else the nearest baked size (never scaled at run time). */")
    c.append("    if(px <= 16) return s->s16 ? s->s16 : s->s20 ? s->s20 : s->s24;")
    c.append("    if(px <= 20) return s->s20 ? s->s20 : s->s16 ? s->s16 : s->s24;")
    c.append("    return s->s24 ? s->s24 : s->s20 ? s->s20 : s->s16;")
    c.append("}")
    c.append("")
    c.append("const char *ra_icon_name(int id)")
    c.append("{")
    c.append("    static const char *const names[RA_ICON_COUNT] = {")
    for name, _ in ICONS:
        c.append(f'        "{name}",')
    c.append("    };")
    c.append("    return (id >= 0 && id < RA_ICON_COUNT) ? names[id] : \"\";")
    c.append("}")
    c_src = "\n".join(c) + "\n"

    h = ["/* ra_icons.h - GENERATED by tools/make_icons.py (polish spec section 5).",
         " * Icons are images, not glyphs: every icon is a pre-baked A8 lv_image_dsc_t",
         " * in .rodata (no heap), recoloured by style. %d icons, %d images, %d bytes. */" % (len(ICONS), len(images), total),
         "#ifndef RA_ICONS_H_INCLUDED", "#define RA_ICONS_H_INCLUDED", "",
         '#include "lvgl.h"', "", "#ifdef __cplusplus", 'extern "C" {', "#endif", "",
         "enum {"]
    for k, (name, sizes) in enumerate(ICONS):
        h.append(f"    RA_ICON_{name.upper()} = {k},   /* {', '.join(str(s) for s in sizes)} px */")
    h += [f"    RA_ICON_COUNT = {len(ICONS)}", "};", "",
          f"#define RA_ICON_BYTES {total}", "",
          "/* Icon id at px (16, 20 or 24): the exact baked size, else the nearest one.",
          " * NULL only for an unknown id. */",
          "const lv_image_dsc_t *ra_icon(int id, int px);",
          "const char *ra_icon_name(int id);", "",
          "#ifdef __cplusplus", "}", "#endif", "#endif", ""]
    h_src = "\n".join(h)
    return images, c_src, h_src


def sheet(images):
    cols = 6
    cell = 24 * 4 + 40
    names = [n for n, _ in ICONS]
    rows = (len(names) + cols - 1) // cols
    W, H = cols * cell * 2, rows * (cell + 16)
    out = Image.new("RGB", (W, H), (0xF6, 0xF0, 0xE4))
    half = cols * cell
    dark = Image.new("RGB", (half, H), (0x1B, 0x19, 0x16))
    out.paste(dark, (half, 0))
    dr = ImageDraw.Draw(out)
    for idx, name in enumerate(names):
        for side, (ink, txt) in enumerate((((0x2A, 0x25, 0x20), (0x6E, 0x64, 0x55)), ((0xF2, 0xEA, 0xDB), (0xA9, 0x9E, 0x8C)))):
            ox = side * half + (idx % cols) * cell + 6
            oy = (idx // cols) * (cell + 16) + 6
            x = ox
            for (n, px), im in images.items():
                if n != name:
                    continue
                solid = Image.new("RGB", im.size, ink)
                out.paste(solid, (x, oy), im)
                if px == max(dict(ICONS)[name]):
                    big = im.resize((px * 4, px * 4), Image.NEAREST)
                    out.paste(Image.new("RGB", big.size, ink), (ox, oy + 28), big)
                x += px + 6
            dr.text((ox, oy + 28 + 96 + 2), name, fill=txt)
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args(argv)
    images, c_src, h_src = generate()
    if args.check:
        ok = (OUT / "ra_icons.c").read_text() == c_src and (OUT / "ra_icons.h").read_text() == h_src
        print("icons up to date" if ok else "icons out of date: run tools/make_icons.py")
        return 0 if ok else 1
    (OUT / "ra_icons.c").write_text(c_src)
    (OUT / "ra_icons.h").write_text(h_src)
    sheet(images).save(OUT / "sheet.png")
    total = sum(len(im.tobytes()) for im in images.values())
    print(f"{len(ICONS)} icons, {len(images)} images, {total} bytes -> {OUT}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
