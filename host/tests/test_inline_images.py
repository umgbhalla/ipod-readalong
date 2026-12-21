#!/usr/bin/env python3
"""Inline images: classification, packing and validation (needs Pillow).

Images in an EPUB without caption markup (Hamming's *The Art of Doing Science
and Engineering*): equations and symbols set as pictures become "[Image K]"
rows of chapters/chNN.imgs; a picture next to a plain "Figure 9.I" paragraph
is an F2 figure.

    python3 -m unittest discover -s host/tests -v
"""
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(ROOT / "tools"))

import readalong_pack as rp  # noqa: E402

try:
    from PIL import Image, ImageDraw
    HAVE_PIL = True
except ImportError:  # pragma: no cover
    HAVE_PIL = False


def png(w, h, ink=True, gray=False):
    im = Image.new("RGB", (w, h), (255, 255, 255))
    d = ImageDraw.Draw(im)
    if ink:
        d.rectangle([1, 1, max(1, w // 2), max(1, h - 2)], fill=(0, 0, 0))
    if gray:
        d.rectangle([w // 2 + 1, 1, w - 2, h - 2], fill=(128, 128, 128))
    b = io.BytesIO()
    im.save(b, format="PNG")
    return b.getvalue()


def make_epub(path, chapters, images):
    """chapters: [(file name, body xhtml)]; images: {zip member: bytes}."""
    items = "".join('<item id="c%d" href="%s" media-type="application/xhtml+xml"/>' % (i, n)
                    for i, (n, _) in enumerate(chapters))
    items += "".join('<item id="i%d" href="%s" media-type="image/png"/>' % (i, n[len("OEBPS/"):])
                     for i, n in enumerate(images))
    spine = "".join('<itemref idref="c%d"/>' % i for i in range(len(chapters)))
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/epub+zip")
        z.writestr("META-INF/container.xml",
                   '<?xml version="1.0"?><container version="1.0" '
                   'xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>'
                   '<rootfile full-path="OEBPS/package.opf" media-type="application/oebps-package+xml"/>'
                   '</rootfiles></container>')
        z.writestr("OEBPS/package.opf",
                   '<?xml version="1.0"?><package xmlns="http://www.idpf.org/2007/opf" version="3.0" '
                   'unique-identifier="id"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
                   '<dc:identifier id="id">x</dc:identifier><dc:title>T</dc:title><dc:language>en</dc:language>'
                   '</metadata><manifest>%s</manifest><spine>%s</spine></package>' % (items, spine))
        for name, body in chapters:
            z.writestr("OEBPS/" + name,
                       '<?xml version="1.0" encoding="utf-8"?><html xmlns="http://www.w3.org/1999/xhtml">'
                       '<head><title>c</title></head><body>%s</body></html>' % body)
        for name, data in images.items():
            z.writestr(name, data)


class RulesTests(unittest.TestCase):
    def test_figure_label(self):
        for t in ("Figure 9.I", "Figure 9. II", "Figure 1.1", "Fig. 3", "Figure 12"):
            self.assertTrue(rp.is_figure_label(t), t)
        for t in ("Figure", "Figures show the trend.", "Figure out the answer", "A" * 10,
                  "Figure 1. " + "word " * 60):
            self.assertFalse(rp.is_figure_label(t), t)

    def test_dotted_figure_numbers(self):
        self.assertEqual(rp.figure_caption("Figure 9. II", "", 4)[0], "9.II")
        self.assertEqual(rp.figure_caption("Figure 1.1", "", 1)[0], "1.1")
        self.assertEqual(str(rp.figure_caption("", "", 7)[0]), "7")
        for line in ("[Figure 1.1]", "[Figure 9.II] Paths", "[Figure 3a]", "[Figure 12] Caption"):
            self.assertRegex(line, rp.FIGURE_MARKER_RE, line)

    def test_classify_image(self):
        c = rp.classify_image
        self.assertEqual(c(2, 40, True, False), "skip")             # rules and spacers
        self.assertEqual(c(14, 18, False, False), "inline")         # a symbol in a sentence
        self.assertEqual(c(204, 44, True, False), "inline")         # a display equation
        self.assertEqual(c(446, 145, True, False), "figure")        # wider than the column can zoom
        self.assertEqual(c(300, 240, True, False), "figure")        # a tall block picture
        self.assertEqual(c(120, 60, True, True), "figure")          # anything with a "Figure N" label
        self.assertEqual(c(300, 20, True, True), "inline")          # too thin for a figure
        self.assertEqual(c(200, 200, False, False), "figure")       # tall even inside a paragraph


@unittest.skipUnless(HAVE_PIL, "Pillow not installed")
class PrepareTests(unittest.TestCase):
    def test_one_bit_when_only_ink_and_paper(self):
        img = rp.prepare_inline_image(png(20, 10))
        self.assertEqual((img["w"], img["h"], img["bpp"]), (20, 10, 1))
        self.assertEqual(len(img["px"]), 10 * rp.inline_stride(20, 1))
        self.assertEqual(img["px"][0:3], b"\x00\x00\x00")       # row 0 is paper
        self.assertEqual(img["px"][3] & 0x40, 0x40)                 # x=1, y=1 is ink (MSB first)

    def test_gray_is_four_bit_and_scaled(self):
        img = rp.prepare_inline_image(png(416, 60, gray=True))
        self.assertEqual((img["w"], img["h"], img["bpp"]), (208, 30, 4))
        self.assertEqual(len(img["px"]), 30 * rp.inline_stride(208, 4))
        levels = {b >> 4 for b in img["px"]} | {b & 15 for b in img["px"]}
        self.assertTrue(levels - {0, 15}, "mid-gray levels kept")

    def test_tall_images_are_capped(self):
        img = rp.prepare_inline_image(png(100, 400))
        self.assertEqual(img["h"], rp.INLINE_MAX_H)
        self.assertEqual(img["w"], 40)

    def test_transparent_background_is_paper(self):
        im = Image.new("RGBA", (8, 8), (0, 0, 0, 0))
        im.putpixel((2, 2), (0, 0, 0, 255))
        b = io.BytesIO()
        im.save(b, format="PNG")
        img = rp.prepare_inline_image(b.getvalue())
        self.assertEqual(img["bpp"], 1)
        self.assertEqual(sum(bin(x).count("1") for x in img["px"]), 1)


@unittest.skipUnless(HAVE_PIL, "Pillow not installed")
class ScanTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_scan_and_classify(self):
        import epub_images
        epub = self.root / "b.epub"
        make_epub(epub, [
            ("c1.xhtml", '<p>The distance is</p><div><img src="eq.png"/></div>'
                         '<p>for a sphere. The angle <img src="th.png"/> grows each second.</p>'),
            ("c2.xhtml", '<p>Paths in the plane.</p><div><img src="fig.png"/></div><p>Figure 9.I</p>'
                         '<p>Figure 9.II</p><div><img src="fig2.png"/></div><p>After the second figure.</p>'),
            ("cover.xhtml", '<div><img src="cover.png"/></div>'),
        ], {"OEBPS/eq.png": png(204, 44), "OEBPS/th.png": png(14, 18),
            "OEBPS/fig.png": png(300, 200), "OEBPS/fig2.png": png(300, 200),
            "OEBPS/cover.png": png(600, 800)})
        paras, images = epub_images.scan(str(epub))
        self.assertEqual([p["text"] for p in paras],
                         ["The distance is", "for a sphere. The angle grows each second.",
                          "Paths in the plane.", "Figure 9.I", "Figure 9.II", "After the second figure."])
        self.assertEqual(len(images), 4)                            # the cover file has no text
        eq, th, f1, f2 = images
        self.assertEqual((eq["para"], eq["where"]), (0, "after"))
        self.assertEqual((th["para"], th["where"], th["word"]), (1, "inside", 5))
        self.assertEqual((f1["para"], f1["where"]), (2, "after"))
        with zipfile.ZipFile(epub) as z:
            def size(src):
                return rp.image_size(z.read(src))
            epub_images.classify(paras, images, size)
        self.assertEqual([i["kind"] for i in images], ["inline", "inline", "figure", "figure"])
        self.assertEqual(f1["caption"], "Figure 9.I")               # the label after it
        self.assertEqual(f2["caption"], "Figure 9.II")              # the label before it


@unittest.skipUnless(HAVE_PIL, "Pillow not installed")
class FixturePackTests(unittest.TestCase):
    """fixture/make_inline_fixture.py output, as committed."""
    PKG = ROOT / "fixture" / "dist" / "the-lantern-keeper-inline"

    def test_committed_fixture_validates(self):
        if not (self.PKG / "manifest.json").exists():
            self.skipTest("inline fixture not built")
        summary = rp.validate_package(str(self.PKG))
        self.assertEqual(summary["inline_images"], 2)
        m = json.loads((self.PKG / "manifest.json").read_text())
        self.assertEqual(m["book"]["inline_images"]["count"], 2)
        self.assertEqual(m["chapters"][0]["inline_image_count"], 2)
        rows = (self.PKG / "chapters" / "ch01.imgs").read_text().splitlines()
        self.assertEqual(len(rows), 2)
        for row in rows:
            tid, f, w, h, bpp = row.split("\t")
            self.assertTrue(tid.startswith("ch01-"))
            self.assertEqual(os.path.getsize(self.PKG / f), int(h) * rp.inline_stride(int(w), int(bpp)))
        text = (self.PKG / "chapters" / "ch01.txt").read_text().splitlines()
        i = text.index("[Image 2]")
        self.assertEqual(text[i - 1], "Seen from a boat the beam swept an angle of")   # same paragraph
        self.assertEqual(text[i + 1], "each second.")
        self.assertIn("[Image 1]", text)
        self.assertEqual(text[text.index("[Image 1]") - 1], "")                       # a block of its own
        self.assertIn("[Figure 1.1]", (self.PKG / "chapters" / "ch02.txt").read_text().splitlines())

    def copy(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        dst = Path(tmp.name) / "pkg"
        shutil.copytree(self.PKG, dst, symlinks=False)
        if not (dst / "audio" / "narration.mp3").exists():
            self.skipTest("fixture audio missing")
        return dst

    def test_validation_rejects_bad_rows(self):
        if not (self.PKG / "manifest.json").exists():
            self.skipTest("inline fixture not built")
        cases = {
            "bpp": lambda r: r[:4] + ["8"],
            "width": lambda r: r[:2] + ["300", r[3], r[4]],
            "columns": lambda r: r[:4],
            "text id": lambda r: ["ch01-00000000"] + r[1:],
        }
        for name, mut in cases.items():
            with self.subTest(name):
                dst = self.copy()
                p = dst / "chapters" / "ch01.imgs"
                rows = [r.split("\t") for r in p.read_text().splitlines()]
                rows[0] = mut(rows[0])
                p.write_text("\n".join("\t".join(r) for r in rows) + "\n")
                with self.assertRaises(rp.PackError):
                    rp.validate_package(str(dst))
        with self.subTest("size"):
            dst = self.copy()
            f = dst / "images" / "inl-0002.bin"
            f.write_bytes(f.read_bytes() + b"\0")
            with self.assertRaises(rp.PackError):
                rp.validate_package(str(dst))


@unittest.skipUnless(HAVE_PIL, "Pillow not installed")
class DuetInlineTests(unittest.TestCase):
    """tools/duet_pack.py places images from the EPUB walk, not only from
    leaf-duet's caption links; cue timings stay as aligned."""

    def test_skip_equations_even_when_later_prose_matches_a_marker(self):
        import duet_pack
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        audio, epub = root / "voice.mp3", root / "b.epub"
        audio.write_bytes(b"audio hash test")
        text = ["Start the example.", "[Image 1]", "Continue with the result."]
        make_epub(epub, [("c1.xhtml",
                          '<p>Start the example.<img src="eq.png"/></p>'
                          '<p>[Image 1]</p><div><img src="eq.png"/></div>'
                          '<p>Continue with the result.</p>')],
                  {"OEBPS/eq.png": png(60, 20)})
        duet = {
            "sections": [{"name": "One", "p": 0, "t": 0}],
            "paragraphs": [{"text": s, "section": 0} for s in text],
            "duration": 8,
            "cues": [
                {"t": 0, "end": 2, "text": text[0], "p": 0, "word": 1, "kind": "match"},
                {"t": 2, "end": 4, "text": text[1], "p": 1, "word": 1, "kind": "match"},
                {"t": 4, "end": 6, "text": "x squared", "p": None, "kind": "audio"},
                {"t": 6, "end": 8, "text": text[2], "p": 2, "word": 1, "kind": "match"},
            ],
        }
        src = root / "book.json"
        src.write_text(json.dumps(duet))
        def pack(name, *extra):
            out = root / name
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                duet_pack.main(["--duet-json", str(src), "--audio", str(audio), "--epub", str(epub),
                                "--book-id", "sample", "--no-stream", "--no-audio-copy", "--no-cover",
                                "--out", str(out), *extra])
            return (out / "chapters/ch01.cues").read_text()
        plain = pack("plain", "--no-figures")
        cues = pack("illustrated")
        self.assertEqual(plain, cues)
        self.assertIn("-\t4000\t6000\tunmatched", cues)
        imgs = (root / "illustrated/chapters/ch01.imgs").read_text().splitlines()
        self.assertEqual(len(imgs), 2)
        for row in imgs:
            self.assertNotIn(row.split("\t")[0], cues)
        for line in text:
            self.assertIn(rp.make_text_id("ch01", line), cues)
        report = json.loads((root / "illustrated/alignment-report.json").read_text())
        self.assertEqual(report["summary"]["narrated_sentences"], 3)
        self.assertEqual(report["summary"]["sentences"], 3)

    def test_inline_and_uncaptioned_figure(self):
        import duet_pack
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        audio, epub = root / "voice.mp3", root / "b.epub"
        audio.write_bytes(b"audio hash test")
        text = "Early birds return through the valley. Sail home. Mountain winds bend the trees again."
        make_epub(epub, [("c1.xhtml",
                          '<p>Early birds return through the valley. Sail home. <img src="eq.png"/> '
                          'Mountain winds bend the trees again.</p>'
                          '<div><img src="valley.png"/></div><p>Figure 1.1</p>')],
                  {"OEBPS/eq.png": png(60, 20), "OEBPS/valley.png": png(480, 320)})
        duet = {
            "sections": [{"name": "One", "p": 0, "t": 0}],
            "paragraphs": [{"text": text, "section": 0}, {"text": "Figure 1.1", "section": 0}],
            "epub": str(epub), "duration": 8,
            "cues": [
                {"t": 0, "end": 4, "text": "Early birds return through the valley. Sail home.",
                 "p": 0, "word": 3, "kind": "match"},
                {"t": 4, "end": 8, "text": "Mountain winds bend the trees again.", "p": 0, "word": 10, "kind": "match"},
            ],
        }
        src, out = root / "book.json", root / "package"
        src.write_text(json.dumps(duet))
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            duet_pack.main(["--duet-json", str(src), "--audio", str(audio), "--epub", str(epub),
                            "--book-id", "sample", "--no-stream", "--no-audio-copy", "--no-cover",
                            "--out", str(out)])
        lines = (out / "chapters/ch01.txt").read_text(encoding="utf-8").splitlines()
        i = lines.index("[Image 1]")
        self.assertEqual(lines[i - 1], "Sail home.")
        self.assertEqual(lines[i + 1], "Mountain winds bend the trees again.")
        self.assertTrue(any(l.startswith("[Figure 1.1]") for l in lines), lines)
        report = json.loads((out / "alignment-report.json").read_text())
        self.assertEqual(report["inline_images"]["count"], 1)
        self.assertEqual(report["figures"]["count"], 1)
        rows = (out / "chapters/ch01.imgs").read_text().splitlines()
        self.assertEqual(len(rows), 1)
        cues = (out / "chapters/ch01.cues").read_text()
        self.assertNotIn(rows[0].split("\t")[0], cues)                # an image row has no cue


if __name__ == "__main__":
    unittest.main()
