#!/usr/bin/env python3
"""F2 figure tests for host/readalong_pack.py (needs Pillow for the pack tests).

    python3 -m unittest discover -s host/tests -v
"""
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))

import readalong_pack as rp  # noqa: E402
from test_packer import build_epub, run_cli, CH1_TITLE, CH2_TITLE  # noqa: E402

try:
    from PIL import Image
    HAVE_PIL = True
except ImportError:  # pragma: no cover
    HAVE_PIL = False


def png(w, h, color=(200, 40, 40), alpha=False):
    im = Image.new("RGBA" if alpha else "RGB", (w, h), color + ((0,) if alpha else ()))
    b = io.BytesIO()
    im.save(b, format="PNG")
    return b.getvalue()


def smil(doc, ids, times):
    pars = "".join(
        '<par><text src="%s#%s"/><audio src="audio.mp3" clipBegin="%.3fs" clipEnd="%.3fs"/></par>' % (doc, i, a / 1000.0, b / 1000.0)
        for i, (a, b) in zip(ids, times))
    return ('<?xml version="1.0" encoding="UTF-8"?><smil xmlns="http://www.w3.org/ns/SMIL" version="3.0">'
            '<body><seq>%s</seq></body></smil>' % pars)


class ExtractTests(unittest.TestCase):
    def test_figure_with_figcaption(self):
        doc = rp.extract_xhtml(
            "<html><body><p>One sentence here.</p>"
            "<figure><img src='img/a.png' alt='A thing'/><figcaption>Figure 4. How stocks fill. More text.</figcaption></figure>"
            "<p>After it.</p></body></html>")
        self.assertEqual(len(doc.figures), 1)
        f = doc.figures[0]
        self.assertEqual(f["para"], 1)
        self.assertEqual(f["src"], "img/a.png")
        self.assertTrue(f["caption"].startswith("Figure 4. How stocks fill."))
        # the bare "Figure 4." label stays on the caption sentence's line
        self.assertEqual(doc.paragraphs[1][0], "Figure 4. How stocks fill.")

    def test_svg_cover_and_heading_images_ignored(self):
        doc = rp.extract_xhtml(
            "<html><body><svg><image href='cover.jpg'/></svg><h1><img src='h.png'/>Title</h1>"
            "<p>Text only.</p><p><img src='data:image/png;base64,AAA'/></p></body></html>")
        self.assertEqual(doc.figures, [])

    def test_inline_image_without_caption_uses_alt(self):
        doc = rp.extract_xhtml("<html><body><p>Before.</p><p><img src='x.jpg' alt='Figure 9: Flows'/></p><p>After.</p></body></html>")
        self.assertEqual(doc.figures[0]["caption"], "")
        num, short = rp.figure_caption(doc.figures[0]["caption"], doc.figures[0]["alt"], 1)
        self.assertEqual((num, short), ("9", "Flows"))

    def test_caption_short_and_running_number(self):
        num, short = rp.figure_caption("", "", 7)
        self.assertEqual(rp.figure_marker_line(num, short), "[Figure 7]")
        num, short = rp.figure_caption("Figure 12. A very long caption that keeps going well past the limit of the marker line.", "", 3)
        self.assertEqual(num, "12")
        self.assertTrue(short.endswith("\u2026"))
        self.assertLessEqual(len(short), rp.FIGURE_CAPTION_CHARS + 1)
        self.assertTrue(rp.FIGURE_MARKER_RE.match(rp.figure_marker_line(num, short)))


@unittest.skipUnless(HAVE_PIL, "Pillow not installed")
class ImageTests(unittest.TestCase):
    def test_fit_no_upscale_and_zoom_copy(self):
        big = rp.prepare_figure_image(png(960, 480))
        self.assertEqual((big["w"], big["h"]), (240, 120))
        self.assertEqual(len(big["px"]), 240 * 120 * 2)
        self.assertEqual((big["w2"], big["h2"]), (480, 240))
        self.assertEqual(len(big["px2"]), 480 * 240 * 2)
        tall = rp.prepare_figure_image(png(480, 1200))
        self.assertEqual(tall["h"], 352)
        self.assertLessEqual(tall["w2"] * tall["h2"] * 2, rp.FIGURE_ZOOM_MAX_BYTES)
        small = rp.prepare_figure_image(png(100, 60))
        self.assertEqual((small["w"], small["h"], small["px2"]), (100, 60, None))

    def test_rgb565_little_endian_and_alpha_on_white(self):
        red = rp.prepare_figure_image(png(30, 30, (255, 0, 0)))
        self.assertEqual(red["px"][:2], bytes([0x00, 0xF8]))
        clear = rp.prepare_figure_image(png(30, 30, (0, 0, 0), alpha=True))
        self.assertEqual(clear["px"][:2], bytes([0xFF, 0xFF]))

    def test_decoration_and_garbage_rejected(self):
        with self.assertRaises(rp.PackError):
            rp.prepare_figure_image(png(10, 10))
        with self.assertRaises(rp.PackError):
            rp.prepare_figure_image(b"not an image")


@unittest.skipUnless(HAVE_PIL, "Pillow not installed")
class PackFigureTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(prefix="readalong-fig-")
        self.tmp = Path(self._tmp.name)
        self.addCleanup(self._tmp.cleanup)
        body1 = ("<h1>%s</h1><p><span id='a1'>Mara climbed the steps.</span> <span id='a2'>The bell rang.</span></p>"
                 "<figure><img src='images/tower.png' alt='Tower'/><figcaption>Figure 1. The bell tower.</figcaption></figure>"
                 "<p><span id='a3'>She listened.</span></p>" % CH1_TITLE)
        body2 = ("<h1>%s</h1><p><span id='b1'>A letter came.</span></p><p><img src='images/missing.png'/></p>"
                 "<p><img src='images/chart.png' alt='Figure 2: Tides'/></p><p><span id='b2'>Mara read it.</span></p>" % CH2_TITLE)
        docs = [
            {"id": "c1", "href": "ch1.xhtml", "title": CH1_TITLE, "body": body1, "overlay": "o1"},
            {"id": "c2", "href": "ch2.xhtml", "title": CH2_TITLE, "body": body2, "overlay": "o2"},
        ]
        overlays = {
            "o1": ("ch1.smil", smil("ch1.xhtml", ["a1", "a2", "a3"], [(0, 1000), (1000, 2000), (2000, 3000)])),
            "o2": ("ch2.smil", smil("ch2.xhtml", ["b1", "b2"], [(4000, 5000), (5000, 6000)])),
        }
        self.epub = build_epub(self.tmp / "book.epub", docs, overlays=overlays)
        with zipfile.ZipFile(self.epub, "a") as z:
            z.writestr("OEBPS/images/tower.png", png(480, 640))
            z.writestr("OEBPS/images/chart.png", png(200, 100))
        self.audio = self.tmp / "audio.mp3"
        self.audio.write_bytes(b"\xff\xfb" * 1024)

    def pack(self, *extra):
        out = self.tmp / ("pkg" + "".join(e.strip("-") for e in extra))
        rc, so, se = run_cli("pack", "--smil", "--epub", self.epub, "--audio", self.audio, "--out", out,
                             "--book-id", "figs", "--duration-ms", "10000", "--copy-audio", *extra)
        self.assertEqual(rc, 0, se)
        return out, se

    def test_pack_markers_figs_and_validate(self):
        out, se = self.pack()
        self.assertIn("figure skipped", se)            # missing.png is reported, not guessed
        t1 = (out / "chapters/ch01.txt").read_text(encoding="utf-8")
        self.assertIn("\n\n[Figure 1] The bell tower.\n\nFigure 1. The bell tower.\n", t1)
        t2 = (out / "chapters/ch02.txt").read_text(encoding="utf-8")
        self.assertIn("[Figure 2] Tides", t2)
        m = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(m["book"]["figures"]["count"], 2)
        self.assertEqual(m["chapters"][0]["figure_count"], 1)
        rows = (out / "chapters/ch01.figs").read_text().strip().split("\t")
        self.assertEqual(rows[0], rp.make_text_id("ch01", "[Figure 1] The bell tower."))
        self.assertEqual(rows[1:4], ["images/fig-001.bin", "240", "320"])
        self.assertEqual(len(rows), 7)                    # 2x zoom copy
        self.assertEqual(os.path.getsize(out / rows[1]), 240 * 320 * 2)
        rows2 = (out / "chapters/ch02.figs").read_text().strip().split("\t")
        self.assertEqual(rows2[1:], ["images/fig-002.bin", "200", "100"])   # small: no 2x
        cues = (out / "chapters/ch01.cues").read_text()
        self.assertNotIn(rows[0], cues)
        s = rp.validate_package(str(out))
        self.assertEqual(s["figures"], 2)
        self.assertEqual(m["chapters"][0]["narrated_sentences"], 3)
        rep = json.loads((out / "alignment-report.json").read_text(encoding="utf-8"))
        self.assertEqual(rep["figures"]["count"], 2)
        self.assertEqual(len(rep["figures"]["skipped"]), 1)

    def test_report_coverage_leaves_out_markers(self):
        out, se = self.pack()
        rep = json.loads((out / "alignment-report.json").read_text(encoding="utf-8"))
        m = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
        # 'sentences' in the manifest counts text lines (markers included) ...
        self.assertEqual(m["chapters"][0]["sentences"], 5)
        # ... the report's narrated-coverage denominator does not.
        self.assertEqual(rep["summary"]["figure_markers"], 2)
        self.assertEqual(rep["summary"]["sentences"], m["chapters"][0]["sentences"] + m["chapters"][1]["sentences"] - 2)
        self.assertEqual(rep["chapters"][0]["figure_markers"], 1)
        self.assertEqual(rep["chapters"][0]["sentences"], 4)
        for u in rep["unmatched_epub"]:
            self.assertFalse(u["text"].startswith("[Figure "), u)
        s = rp.validate_package(str(out))
        self.assertEqual(s["narratable_sentences"], s["sentences"] - 2)

    def test_dedupe_sentences_keeps_markers(self):
        out, se = self.pack("--dedupe-sentences")
        t1 = (out / "chapters/ch01.txt").read_text(encoding="utf-8")
        self.assertIn("[Figure 1] The bell tower.", t1)
        s = rp.validate_package(str(out))        # every .figs row has its marker line
        self.assertEqual(s["figures"], 2)

    def test_dedupe_sentences_on_figures_fixture(self):
        repo = HERE.parents[1]
        epub = repo / "fixture/src/the-lantern-keeper-figures.epub"
        audio = repo / "fixture/src/narration.mp3"
        if not epub.is_file() or not audio.is_file():
            self.skipTest("figures fixture not present")
        out = self.tmp / "fixture-dedupe"
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "the-lantern-keeper-figures", "--copy-audio", "--dedupe-sentences")
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("validate", out)
        self.assertEqual(rc, 0, se)
        m = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(m["book"]["figures"]["count"], 2)
        rep = json.loads((out / "alignment-report.json").read_text(encoding="utf-8"))
        self.assertEqual(rep["summary"]["figure_markers"], 2)
        self.assertEqual(rep["summary"]["sentences"], 11)          # 9/11 as before F2, not 9/13
        self.assertEqual(rep["summary"]["narrated_sentences"], 9)
        self.assertFalse(any(u["text"].startswith("[Figure ") for u in rep["unmatched_epub"]))

    def test_missing_pillow_packs_without_figures(self):
        saved = sys.modules.get("PIL")
        sys.modules["PIL"] = None              # "import PIL" now raises ImportError
        try:
            out, se = self.pack()
        finally:
            if saved is None:
                del sys.modules["PIL"]
            else:
                sys.modules["PIL"] = saved
        self.assertEqual(se.count("Pillow is not installed (pip install pillow)"), 1)
        self.assertNotIn("[Figure", (out / "chapters/ch01.txt").read_text(encoding="utf-8"))
        self.assertNotIn("figures", json.loads((out / "manifest.json").read_text())["book"])
        rep = json.loads((out / "alignment-report.json").read_text(encoding="utf-8"))
        reasons = [s["reason"] for s in rep["figures"]["skipped"]]
        self.assertEqual(reasons.count("Pillow is not installed"), 2)
        rp.validate_package(str(out))

    def test_no_figures_flag(self):
        out, _ = self.pack("--no-figures")
        self.assertFalse((out / "images").exists())
        self.assertNotIn("[Figure", (out / "chapters/ch01.txt").read_text(encoding="utf-8"))
        self.assertNotIn("figures", json.loads((out / "manifest.json").read_text())["book"])

    def _broken(self, mutate):
        out, _ = self.pack()
        bad = self.tmp / ("bad%d" % len(list(self.tmp.iterdir())))
        shutil.copytree(out, bad)
        mutate(bad)
        with self.assertRaises(rp.PackError) as cm:
            rp.validate_package(str(bad))
        return str(cm.exception)

    def test_validate_rejects_wrong_size(self):
        msg = self._broken(lambda p: (p / "images/fig-001.bin").write_bytes(b"\0" * 10))
        self.assertIn("expected", msg)

    def test_validate_rejects_count_mismatch(self):
        def mut(p):
            m = json.loads((p / "manifest.json").read_text())
            m["chapters"][0]["figure_count"] = 2
            (p / "manifest.json").write_text(json.dumps(m))
        self.assertIn("figure_count", self._broken(mut))

    def test_validate_rejects_non_marker_and_cued_marker(self):
        def non_marker(p):
            f = p / "chapters/ch01.figs"
            cols = f.read_text().rstrip("\n").split("\t")
            cols[0] = rp.make_text_id("ch01", "She listened.")
            f.write_text("\t".join(cols) + "\n")
        self.assertIn("not a figure marker", self._broken(non_marker))

        def cued(p):
            tid = (p / "chapters/ch01.figs").read_text().split("\t")[0]
            c = p / "chapters/ch01.cues"
            c.write_text(c.read_text() + "%s\t3000\t3001\ttext\n" % tid)
            m = json.loads((p / "manifest.json").read_text())
            m["chapters"][0]["narrated_sentences"] = 4
            m["chapters"][0]["end_ms"] = 3001
            (p / "manifest.json").write_text(json.dumps(m))
        self.assertIn("must not have a text cue", self._broken(cued))

    def test_validate_rejects_missing_book_block_and_oversize(self):
        def nobook(p):
            m = json.loads((p / "manifest.json").read_text())
            del m["book"]["figures"]
            (p / "manifest.json").write_text(json.dumps(m))
        self.assertIn("book.figures is missing", self._broken(nobook))

        def oversize(p):
            f = p / "chapters/ch02.figs"
            cols = f.read_text().rstrip("\n").split("\t")
            cols[2], cols[3] = "300", "100"
            (p / "images/fig-002.bin").write_bytes(b"\0" * 300 * 100 * 2)
            f.write_text("\t".join(cols) + "\n")
        self.assertIn("outside", self._broken(oversize))


if __name__ == "__main__":
    unittest.main()
