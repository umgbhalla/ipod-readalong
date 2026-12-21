#!/usr/bin/env python3
"""Build the illustrated Lantern Keeper fixture (F2 figures), CC0.

Derives fixture/src/the-lantern-keeper-figures.epub from the committed
the-lantern-keeper.epub by adding two original, generated figures:

  ch01  <figure><img/><figcaption>Figure 1. ...</figcaption></figure> after the
        second paragraph (portrait 480x640 diagram: 1x 240x320 plus a 2x zoom copy)
  ch02  a bare <img alt="Figure 2. ..."/> after the first paragraph
        (landscape 960x480 chart: 1x 240x120 plus a 2x zoom copy)

then packs it with host/readalong_pack.py (EPUB 3 Media Overlays) into
fixture/dist/the-lantern-keeper-figures. The narration is not copied: the
package's audio/narration.mp3 is a relative symlink to the plain fixture's copy.

Needs Pillow. Usage: python3 fixture/make_figures_fixture.py
"""
from __future__ import annotations

import io
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
SRC_EPUB = HERE / "src" / "the-lantern-keeper.epub"
OUT_EPUB = HERE / "src" / "the-lantern-keeper-figures.epub"
OUT_PKG = HERE / "dist" / "the-lantern-keeper-figures"
ZIP_DATE = (2026, 12, 20, 0, 0, 0)

FIG1 = ('<figure id="fig1"><img src="images/lighthouse.png" alt="The lighthouse"/>'
        '<figcaption>Figure 1. The lighthouse on the point, with its lamp room and beam.</figcaption></figure>')
FIG2 = '<p><img src="images/storm.png" alt="Figure 2. Wave height through the storm night"/></p>'


def font(size):
    from PIL import ImageFont
    for p in ("/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Helvetica.ttc",
              "/Library/Fonts/Arial.ttf"):
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except OSError:
                pass
    return ImageFont.load_default()


def lighthouse_png() -> bytes:
    from PIL import Image, ImageDraw
    w, h = 480, 640
    im = Image.new("RGB", (w, h), (236, 242, 248))
    d = ImageDraw.Draw(im)
    for y in range(0, 420):                      # dusk sky gradient
        t = y / 420
        d.line([(0, y), (w, y)], fill=(int(40 + 180 * t), int(60 + 140 * t), int(110 + 110 * t)))
    d.polygon([(0, 470), (120, 430), (300, 455), (480, 420), (480, 640), (0, 640)], fill=(86, 92, 80))
    d.rectangle([0, 520, w, 640], fill=(52, 84, 120))
    for x in range(0, w, 24):                    # sea ripples
        d.arc([x, 540 + (x % 48) // 4, x + 20, 552 + (x % 48) // 4], 200, 340, fill=(150, 180, 210), width=2)
    d.polygon([(205, 450), (275, 450), (262, 170), (218, 170)], fill=(245, 240, 230), outline=(60, 50, 40))
    for k, y in enumerate(range(200, 450, 50)):  # red bands
        top = 170 + (y - 170)
        d.rectangle([218 - (y - 170) * 13 // 280, y, 262 + (y - 170) * 13 // 280, y + 22], fill=(178, 52, 42))
    d.rectangle([206, 150, 274, 172], fill=(60, 60, 64))           # gallery
    d.rectangle([216, 104, 264, 150], fill=(255, 214, 90), outline=(60, 60, 64), width=3)  # lamp room
    d.polygon([(210, 104), (270, 104), (240, 74)], fill=(60, 60, 64))
    d.polygon([(264, 118), (480, 60), (480, 190)], fill=(255, 236, 150))                  # beam
    d.polygon([(216, 118), (0, 70), (0, 160)], fill=(255, 236, 150))
    # Sizes for the 1x copy (half size): labels 14 px, title 15 px, readable
    # at Fit on the 202 ppi panel.
    f = font(30)
    fs = font(28)
    def label(x, y, text, tx, ty):
        d.line([(x, y), (tx, ty)], fill=(20, 24, 30), width=2)
        d.rectangle([tx - 4, ty - 20, tx + 12 + d.textlength(text, font=fs), ty + 18], fill=(255, 255, 255))
        d.text((tx + 4, ty - 17), text, fill=(20, 24, 30), font=fs)
    label(264, 128, "lamp room", 318, 246)
    label(272, 160, "gallery", 318, 300)
    label(262, 360, "tower", 318, 362)
    label(150, 470, "the point", 30, 596)
    d.text((24, 16), "The Light on the Point", fill=(255, 255, 255), font=f)
    return _png(im)


def storm_png() -> bytes:
    from PIL import Image, ImageDraw
    w, h = 960, 480
    im = Image.new("RGB", (w, h), (255, 255, 255))
    d = ImageDraw.Draw(im)
    # The 1x copy is a quarter size: 44 px labels and a 48 px title land at
    # 11 and 12 px, readable at Fit.
    f = font(48)
    fs = font(44)
    x0, y0, x1, y1 = 130, 84, 920, 390
    d.rectangle([x0, y0, x1, y1], outline=(40, 40, 40), width=3)
    for i in range(1, 5):
        y = y1 - (y1 - y0) * i // 5
        d.line([(x0, y), (x1, y)], fill=(210, 214, 220), width=2)
        d.text((12, y - 24), "%d m" % (i * 2), fill=(40, 40, 40), font=fs)
    hours = ["8pm", "10pm", "12am", "2am", "4am", "6am"]
    for i, lab in enumerate(hours):
        x = x0 + (x1 - x0) * i // (len(hours) - 1)
        d.text((x - 44, y1 + 12), lab, fill=(40, 40, 40), font=fs)
    heights = [1.0, 2.4, 5.1, 8.2, 9.1, 6.0, 3.2, 1.6]
    pts = []
    for i, v in enumerate(heights):
        x = x0 + (x1 - x0) * i // (len(heights) - 1)
        y = y1 - int((y1 - y0) * v / 10.0)
        pts.append((x, y))
    d.line(pts, fill=(52, 84, 140), width=6)
    for (x, y) in pts:
        d.ellipse([x - 9, y - 9, x + 9, y + 9], fill=(178, 52, 42))
    d.text((20, 12), "Wave height through the storm night", fill=(20, 20, 20), font=f)
    return _png(im)


def _png(im) -> bytes:
    b = io.BytesIO()
    im.save(b, format="PNG", optimize=True)
    return b.getvalue()


def build_epub():
    with zipfile.ZipFile(SRC_EPUB) as zin:
        items = [(i, zin.read(i.filename)) for i in zin.infolist()]
    out = []
    for info, data in items:
        name = info.filename
        if name == "OEBPS/ch01.xhtml":
            t = data.decode("utf-8")
            parts = t.split("</p>")
            assert len(parts) >= 3, "ch01 layout changed"
            t = "</p>".join(parts[:2]) + "</p>\n      " + FIG1 + "</p>".join([""] + parts[2:])
            data = t.encode("utf-8")
        elif name == "OEBPS/ch02.xhtml":
            t = data.decode("utf-8")
            i = t.index("</p>") + 4
            t = t[:i] + "\n      " + FIG2 + t[i:]
            data = t.encode("utf-8")
        elif name == "OEBPS/package.opf":
            t = data.decode("utf-8")
            t = t.replace('<item id="audio"', '<item id="fig1" href="images/lighthouse.png" media-type="image/png"/>\n'
                          '    <item id="fig2" href="images/storm.png" media-type="image/png"/>\n    <item id="audio"')
            t = t.replace(">The Lantern Keeper<", ">The Lantern Keeper (Illustrated)<")
            data = t.encode("utf-8")
        out.append((name, data))
    out.append(("OEBPS/images/lighthouse.png", lighthouse_png()))
    out.append(("OEBPS/images/storm.png", storm_png()))
    with zipfile.ZipFile(OUT_EPUB, "w") as z:
        for name, data in out:
            zi = zipfile.ZipInfo(name, ZIP_DATE)
            zi.compress_type = zipfile.ZIP_STORED if name == "mimetype" else zipfile.ZIP_DEFLATED
            z.writestr(zi, data)


def main():
    build_epub()
    if OUT_PKG.exists():
        shutil.rmtree(OUT_PKG)
    narration = HERE / "src" / "narration.mp3"
    cmd = [sys.executable, str(REPO / "host" / "readalong_pack.py"), "pack", "--smil",
           "--epub", str(OUT_EPUB), "--audio", str(narration), "--out", str(OUT_PKG),
           "--book-id", "the-lantern-keeper-figures", "--no-audio-copy"]
    subprocess.run(cmd, check=True)
    (OUT_PKG / "audio").mkdir(exist_ok=True)
    os.symlink("../../the-lantern-keeper/audio/narration.mp3", OUT_PKG / "audio" / "narration.mp3")
    subprocess.run([sys.executable, str(REPO / "host" / "readalong_pack.py"), "validate", str(OUT_PKG)], check=True)


if __name__ == "__main__":
    main()
