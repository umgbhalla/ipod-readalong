#!/usr/bin/env python3
"""Build the Lantern Keeper fixture with inline images, CC0.

Derives fixture/src/the-lantern-keeper-inline.epub from the committed
the-lantern-keeper.epub. Like Hamming's *The Art of Doing Science and
Engineering* it has no caption class anywhere:

  ch01  a display equation set as an image between two text paragraphs
        (<div><img/></div>, 204x44) and a symbol image inside a sentence
        (<p>... <img/> ...</p>, 14x18): both become "[Image K]" rows
  ch02  a diagram followed by a plain paragraph "Figure 1.1" (no caption
        class): an F2 figure "[Figure 1.1]" with the on-demand viewer

then packs it with host/readalong_pack.py (EPUB 3 Media Overlays) into
fixture/dist/the-lantern-keeper-inline. The narration is not copied: the
package's audio/narration.mp3 is a relative symlink to the plain fixture's copy.

Needs Pillow. Usage: python3 fixture/make_inline_fixture.py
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
OUT_EPUB = HERE / "src" / "the-lantern-keeper-inline.epub"
OUT_PKG = HERE / "dist" / "the-lantern-keeper-inline"
ZIP_DATE = (2026, 12, 21, 0, 0, 0)

CH01_ADD = (
    '<p>The keeper knew how far the beam could reach, set high above the sea:</p>\n'
    '      <div class="eq"><img src="images/range.png" alt=""/></div>\n'
    '      <p>where h is the height of the lamp above the water, in metres.</p>\n'
    '      <p>Seen from a boat the beam swept an angle of <img src="images/theta.png" alt=""/> each second.</p>\n      '
)
CH02_ADD = (
    '<div class="fig"><img src="images/harbor.png" alt=""/>\n'
    '      <p>Figure 1.1</p></div>\n      '
)


def font(size, serif=True):
    from PIL import ImageFont
    names = (("/System/Library/Fonts/Supplemental/Times New Roman.ttf", "/Library/Fonts/Times New Roman.ttf")
             if serif else ("/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Helvetica.ttc"))
    for p in names:
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except OSError:
                pass
    return ImageFont.load_default()


def _png(im) -> bytes:
    b = io.BytesIO()
    im.save(b, format="PNG", optimize=True)
    return b.getvalue()


def range_png() -> bytes:
    """d = 3.57 sqrt(h) km, typeset like a scanned display equation."""
    from PIL import Image, ImageDraw
    im = Image.new("L", (204, 44), 255)
    d = ImageDraw.Draw(im)
    f = font(22)
    fi = font(22)
    d.text((6, 9), "d = 3.57", fill=0, font=f)
    x = 6 + int(d.textlength("d = 3.57 ", font=f))
    # radical sign over h
    d.line([(x, 24), (x + 4, 21), (x + 9, 36), (x + 15, 7), (x + 42, 7)], fill=0, width=2)
    d.text((x + 18, 9), "h", fill=0, font=fi)
    d.text((x + 50, 9), "km,", fill=0, font=f)
    return _png(im.convert("RGB"))


def theta_png() -> bytes:
    from PIL import Image, ImageDraw
    im = Image.new("L", (14, 18), 255)
    d = ImageDraw.Draw(im)
    d.text((1, -1), "\u03b8", fill=0, font=font(18))
    return _png(im)


def harbor_png() -> bytes:
    from PIL import Image, ImageDraw
    w, h = 360, 240
    im = Image.new("RGB", (w, h), (255, 255, 255))
    d = ImageDraw.Draw(im)
    fs = font(15, serif=False)
    d.rectangle([0, 170, w, h], fill=(214, 228, 240))                     # water
    d.polygon([(0, 170), (90, 120), (150, 170)], fill=(170, 170, 160))      # the point
    d.rectangle([62, 60, 82, 128], fill=(250, 250, 250), outline=(40, 40, 40), width=2)
    d.rectangle([58, 44, 86, 60], fill=(255, 210, 80), outline=(40, 40, 40), width=2)
    d.polygon([(86, 52), (330, 20), (330, 84)], fill=(255, 240, 170))      # beam
    d.polygon([(250, 186), (300, 186), (290, 198), (258, 198)], fill=(120, 70, 40))   # boat
    d.line([(274, 186), (274, 160)], fill=(60, 40, 30), width=2)
    d.text((12, 8), "lamp", fill=(30, 30, 30), font=fs)
    d.line([(44, 18), (60, 48)], fill=(30, 30, 30), width=1)
    d.text((230, 214), "fishing boat", fill=(30, 30, 30), font=fs)
    d.text((200, 96), "beam", fill=(30, 30, 30), font=fs)
    return _png(im)


def build_epub():
    with zipfile.ZipFile(SRC_EPUB) as zin:
        items = [(i, zin.read(i.filename)) for i in zin.infolist()]
    out = []
    for info, data in items:
        name = info.filename
        if name == "OEBPS/ch01.xhtml":
            t = data.decode("utf-8")
            i = t.index('<p><span id="s1-5"')
            t = t[:i] + CH01_ADD + t[i:]
            data = t.encode("utf-8")
        elif name == "OEBPS/ch02.xhtml":
            t = data.decode("utf-8")
            i = t.index("</p>") + 4
            t = t[:i] + "\n      " + CH02_ADD + t[i:]
            data = t.encode("utf-8")
        elif name == "OEBPS/package.opf":
            t = data.decode("utf-8")
            t = t.replace('<item id="audio"', '<item id="img1" href="images/range.png" media-type="image/png"/>\n'
                          '    <item id="img2" href="images/theta.png" media-type="image/png"/>\n'
                          '    <item id="img3" href="images/harbor.png" media-type="image/png"/>\n    <item id="audio"')
            t = t.replace(">The Lantern Keeper<", ">The Lantern Keeper (Equations)<")
            data = t.encode("utf-8")
        out.append((name, data))
    out.append(("OEBPS/images/range.png", range_png()))
    out.append(("OEBPS/images/theta.png", theta_png()))
    out.append(("OEBPS/images/harbor.png", harbor_png()))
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
           "--book-id", "the-lantern-keeper-inline", "--no-audio-copy"]
    subprocess.run(cmd, check=True)
    (OUT_PKG / "audio").mkdir(exist_ok=True)
    os.symlink("../../the-lantern-keeper/audio/narration.mp3", OUT_PKG / "audio" / "narration.mp3")
    subprocess.run([sys.executable, str(REPO / "host" / "readalong_pack.py"), "validate", str(OUT_PKG)], check=True)


if __name__ == "__main__":
    main()
