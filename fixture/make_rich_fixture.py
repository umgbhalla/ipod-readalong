#!/usr/bin/env python3
"""Build the Lantern Keeper fixture with rich text (F5), CC0.

Derives fixture/src/the-lantern-keeper-rich.epub from the committed
the-lantern-keeper.epub and adds, without touching the narrated sentences'
words (so the Media Overlay cues stay the same):

  ch01  <em> and <strong> words, a CSS small-caps span, a footnote reference
        (span.en-ref -> notes.xhtml, a file outside the spine), a bold-only
        heading paragraph, a bulleted list, a block quote, a superscript, a
        two-column table (side by side in the reader), an <h2> heading and a
        five-column table too wide for the column (stacked, plus a figure)
  ch02  an italic CSS class and a numbered list

then packs it with host/readalong_pack.py --heading-lines (EPUB 3 Media
Overlays; headings are lines, so the sidecar marks them h=N) into
fixture/dist/the-lantern-keeper-rich (chapters/*.rich, chapters/ch01.notes).
The narration is a relative symlink to the plain fixture's copy.

Usage: python3 fixture/make_rich_fixture.py
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
SRC_EPUB = HERE / "src" / "the-lantern-keeper.epub"
OUT_EPUB = HERE / "src" / "the-lantern-keeper-rich.epub"
OUT_PKG = HERE / "dist" / "the-lantern-keeper-rich"
ZIP_DATE = (2026, 12, 21, 0, 0, 0)

CH01_SUBS = (
    ("Every evening, just as", "<em>Every evening</em>, just as"),
    ("Mara climbed", "<strong>Mara</strong> climbed"),
    ("small brass lantern", "small <span class=\"sc\">brass lantern</span>"),
    ("the sleeping boats.</span>", "the sleeping boats.</span><span class=\"en-ref\"><a href=\"notes.xhtml#n1\" id=\"r1\">1</a></span>"),
)
CH01_ADD = (
    '<p><strong>The Keeper\u2019s Rules</strong></p>\n'
    '      <ul><li>Trim the wick at dusk.</li><li>Polish the glass at noon and wind the clockwork.</li></ul>\n'
    '      <blockquote><p>A light that is kept is a promise that is kept.</p></blockquote>\n'
    '      <p>The stair had 10<sup>2</sup> steps, and every one of them was worn.</p>\n'
    '      <table><tr><td>Dusk</td><td>Light the lamp and wind the clockwork before the boats come in.</td></tr>'
    '<tr><td>Dawn</td><td>Put it out.</td></tr></table>\n'
    '      <h2>The Log</h2>\n'
    '      <table><tr><th>Season</th><th>Moon</th><th>Wind</th><th>Lamp</th><th>Keeper</th></tr>'
    '<tr><td>Spring</td><td>Waxing</td><td>Northwesterly</td><td>Trimmed</td><td>Mara</td></tr></table>\n'
    '    '
)
CH02_ADD = (
    '\n      <p class="aside">The gulls were the only ones who never thanked her.</p>\n'
    '      <ol><li>First the bell.</li><li>Then the lamp.</li></ol>\n    '
)
NOTES = (
    '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE html>\n'
    '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" lang="en">\n'
    '<head><meta charset="utf-8"/><title>Notes</title></head>\n<body>\n'
    '<p class="note"><a href="ch01.xhtml#r1" id="n1">1</a>. The harbor at the point held twelve boats '
    'in winter and more than forty in summer, when the herring came in.</p>\n</body>\n</html>\n'
)
CSS_ADD = "\n.sc { font-variant: small-caps; }\n.aside { font-style: italic; }\n"


def build_epub(out_epub=OUT_EPUB):
    with zipfile.ZipFile(SRC_EPUB) as zin:
        items = [(i, zin.read(i.filename)) for i in zin.infolist()]
    out = []
    for info, data in items:
        name = info.filename
        if name == "OEBPS/ch01.xhtml":
            t = data.decode("utf-8")
            for a, b in CH01_SUBS:
                assert a in t, a
                t = t.replace(a, b, 1)
            i = t.index("</section>")
            t = t[:i] + CH01_ADD + t[i:]
            data = t.encode("utf-8")
        elif name == "OEBPS/ch02.xhtml":
            t = data.decode("utf-8")
            i = t.index("</section>")
            t = t[:i] + CH02_ADD + t[i:]
            data = t.encode("utf-8")
        elif name == "OEBPS/style.css":
            data = data + CSS_ADD.encode("utf-8")
        elif name == "OEBPS/package.opf":
            t = data.decode("utf-8")
            t = t.replace('<item id="audio"', '<item id="notes" href="notes.xhtml" media-type="application/xhtml+xml"/>\n'
                          '    <item id="audio"')
            t = t.replace(">The Lantern Keeper<", ">The Lantern Keeper (Rich)<")
            data = t.encode("utf-8")
        out.append((name, data))
    out.append(("OEBPS/notes.xhtml", NOTES.encode("utf-8")))
    with zipfile.ZipFile(out_epub, "w") as z:
        for name, data in out:
            zi = zipfile.ZipInfo(name, ZIP_DATE)
            zi.compress_type = zipfile.ZIP_STORED if name == "mimetype" else zipfile.ZIP_DEFLATED
            z.writestr(zi, data)


def build(out_epub=OUT_EPUB, out_pkg=OUT_PKG):
    out_epub, out_pkg = Path(out_epub), Path(out_pkg)
    build_epub(out_epub)
    if out_pkg.exists():
        shutil.rmtree(out_pkg)
    narration = HERE / "src" / "narration.mp3"
    cmd = [sys.executable, str(REPO / "host" / "readalong_pack.py"), "pack", "--smil",
           "--epub", str(out_epub), "--audio", str(narration), "--out", str(out_pkg),
           "--book-id", "the-lantern-keeper-rich", "--no-audio-copy", "--heading-lines"]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    (out_pkg / "audio").mkdir(exist_ok=True)
    target = HERE / "dist" / "the-lantern-keeper" / "audio" / "narration.mp3"
    os.symlink(os.path.relpath(target.resolve(), (out_pkg / "audio").resolve()), out_pkg / "audio" / "narration.mp3")
    subprocess.run([sys.executable, str(REPO / "host" / "readalong_pack.py"), "validate", str(out_pkg)], check=True)


if __name__ == "__main__":
    build()
