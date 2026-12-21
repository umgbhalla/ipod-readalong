#!/usr/bin/env python3
"""F5 rich text: EPUB emphasis, blocks and footnotes into chapters/*.rich.

    python3 -m unittest discover -s host/tests -v
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(ROOT / "tools"))

import readalong_pack as rp  # noqa: E402
import epub_rich  # noqa: E402


class StyledWalkTest(unittest.TestCase):
    def test_clean_matches_leaf_duet_and_keeps_styles(self):
        import xml.etree.ElementTree as ET
        node = ET.fromstring('<p>  The <em>quick</em>\n <b>brown  fox</b><span class="en-ref"><a href="n.x#1">1</a></span> ran.</p>')
        book = epub_rich.Book.__new__(epub_rich.Book)
        book.css, book._trees = {}, {}
        text, masks, refs = epub_rich.clean_styled(*epub_rich.styled(book, node, 0))
        self.assertEqual(text, "The quick brown fox ran.")
        self.assertEqual([m for c, m in zip(text, masks) if c in "quick"][:5], [epub_rich.ITALIC] * 5)
        self.assertEqual(masks[text.index("fox")], epub_rich.BOLD)
        self.assertEqual(refs, [(len("The quick brown fox"), "1", "n.x#1")])
        runs = epub_rich.runs_of(masks, text, 0, len(text))
        self.assertEqual(epub_rich.format_runs(runs), "4-9:i,10-19:b")

    def test_css_classes(self):
        css = epub_rich.parse_css(".I{font-style: italic} p.Q { margin-left: 2em } span.B, .C {font-weight:700}"
                                  " .sc {font-variant: small-caps}")
        self.assertTrue(css["I"]["italic"])
        self.assertTrue(css["Q"]["indent"])
        self.assertTrue(css["B"]["bold"] and css["C"]["bold"])
        self.assertTrue(css["sc"]["sc"])

    def test_paragraph_rows_bytes_and_notes(self):
        text = "Caf\u00e9 is open. It is late."
        masks = [0] * len(text)
        for k in range(0, 4):
            masks[k] = epub_rich.ITALIC
        info = {"masks": masks, "block": {"q": 1}, "notes": [(len("Caf\u00e9 is open."), "7", "A note.")]}
        rows = epub_rich.paragraph_rows(text, info, ["Caf\u00e9 is open.", "It is late."],
                                        {"Caf\u00e9 is open.", "It is late."}, set())
        self.assertEqual(rows[0]["runs"], "0-5:i")          # 4 characters, 5 UTF-8 bytes
        self.assertEqual(rows[0]["block"], "q")
        self.assertEqual(rows[0]["notes"], [(len("Caf\u00e9 is open.".encode()), "7", "A note.")])
        self.assertEqual(rows[1]["notes"], [])


class HeadingLabelTest(unittest.TestCase):
    """A CSS block child of a heading is a line of its own, not glued on."""

    HTML = ('<html><body><h1 id="t"><small class="chapter-label">Chapter 1</small>The Light on the Point</h1>'
            '<p>She <span class="x">walked</span> on.</p></body></html>')

    def test_css_block_classes(self):
        got = rp.css_block_classes("/* c */ .chapter-label { display: block; font-size: .6em }"
                                   " h1 > span.sub, .k{display:flex} .inl { display: inline }"
                                   " p { display: block } .a .b { color: red }")
        self.assertEqual(got, frozenset({"chapter-label", "sub", "k"}))

    def test_heading_lines_split_at_css_block(self):
        doc = rp.extract_xhtml(self.HTML, True, frozenset({"chapter-label"}))
        self.assertEqual(doc.paragraphs[:2], [["Chapter 1"], ["The Light on the Point"]])
        self.assertEqual(doc.heading, "Chapter 1 The Light on the Point")
        self.assertEqual(doc.paragraphs[2], ["She walked on."])

    def test_title_never_fused(self):
        doc = rp.extract_xhtml(self.HTML, False, frozenset({"chapter-label"}))
        self.assertEqual(doc.heading, "Chapter 1 The Light on the Point")
        self.assertEqual(doc.paragraphs, [["She walked on."]])
        br = rp.extract_xhtml("<h1>Part One<br/>The Sea</h1><p>Go.</p>", True)
        self.assertEqual(br.heading, "Part One The Sea")
        self.assertEqual(br.paragraphs[0], ["Part One The Sea"])

    def test_chapter_rows_split_heading_both_marked(self):
        text = "Chapter 1The Light on the Point"
        scanned = [{"text": text, "rich": {"masks": [0] * len(text), "block": {"h": 1}, "notes": []}},
                   {"text": "Go on.", "rich": {"masks": [0] * 6, "block": {"q": 1}, "notes": []}}]
        rows = epub_rich.chapter_rows(scanned, [["Chapter 1"], ["The Light on the Point"], ["Go on."]])
        self.assertEqual([(r["line"], r["block"]) for r in rows],
                         [("Chapter 1", "h=1"), ("The Light on the Point", "h=1"), ("Go on.", "q")])


class RichFixtureTest(unittest.TestCase):
    """fixture/make_rich_fixture.py end to end: pack, rows, validation."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp()
        sys.path.insert(0, str(ROOT / "fixture"))
        import make_rich_fixture
        cls.pkg = Path(cls.tmp) / "pkg"
        make_rich_fixture.build(Path(cls.tmp) / "rich.epub", cls.pkg)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def rows(self, cid):
        out = {}
        for line in (self.pkg / "chapters" / ("%s.rich" % cid)).read_text().splitlines():
            tid, block, runs, refs = line.split("\t")
            out[tid] = (block, runs, refs)
        return out

    def tid(self, cid, line):
        return rp.make_text_id(cid, line)

    def test_rows(self):
        r = self.rows("ch01")
        self.assertEqual(r[self.tid("ch01", "She carried a small brass lantern carefully in her right hand.")][1], "20-33:c")
        self.assertEqual(r[self.tid("ch01", "The Keeper\u2019s Rules")][0], "h=3")
        self.assertEqual(r[self.tid("ch01", "Trim the wick at dusk.")][0], "li=1:\u2022")
        self.assertEqual(r[self.tid("ch01", "A light that is kept is a promise that is kept.")][0], "q")
        self.assertEqual(r[self.tid("ch01", "The stair had 102 steps, and every one of them was worn.")][1], "16-17:p")
        self.assertEqual(r[self.tid("ch01", "Light the lamp and wind the clockwork before the boats come in.")][0], "td=0:1")
        # --heading-lines: the host packer carries <h1>/<h2> as lines marked h=N
        self.assertEqual(r[self.tid("ch01", "The Log")][0], "h=2")
        # the chapter label is a CSS block (.chapter-label { display: block }):
        # its own h=1 line above the title, never fused into "Chapter 1The ..."
        self.assertEqual(r[self.tid("ch01", "Chapter 1")][0], "h=1")
        self.assertEqual(r[self.tid("ch01", "The Light on the Point")][0], "h=1")
        self.assertEqual(self.rows("ch02")[self.tid("ch02", "Chapter 2")][0], "h=1")
        for cid in ("ch01", "ch02"):
            text = (self.pkg / "chapters" / ("%s.txt" % cid)).read_text()
            self.assertNotRegex(text, r"Chapter \d[A-Z]")
        self.assertEqual(r[self.tid("ch01", "Northwesterly")][0], "td=1:2")
        fn = r[self.tid("ch01", "Its warm golden beam swept slowly across the quiet harbor and the sleeping boats.")]
        self.assertEqual(fn[2], "81:1")
        notes = (self.pkg / "chapters" / "ch01.notes").read_text()
        self.assertTrue(notes.startswith("1\t1\tThe harbor at the point held twelve boats"))
        r2 = self.rows("ch02")
        self.assertEqual(r2[self.tid("ch02", "Then the lamp.")][0], "li=1:2.")

    def test_text_and_cues_unchanged_by_styles(self):
        # The footnote label is not part of the sentence: same text IDs as the plain fixture.
        plain = (ROOT / "fixture" / "dist" / "the-lantern-keeper" / "chapters" / "ch01.txt").read_text().split("\n\n")
        rich = (self.pkg / "chapters" / "ch01.txt").read_text()
        for para in plain:
            self.assertIn(para.strip(), rich)

    def test_manifest_and_validate(self):
        m = json.loads((self.pkg / "manifest.json").read_text())
        ch = m["chapters"][0]
        self.assertEqual((ch["rich"], ch["rich_count"], ch["notes"], ch["note_count"]),
                         ("chapters/ch01.rich", 24, "chapters/ch01.notes", 1))
        self.assertEqual(m["book"]["rich"]["notes"], 1)
        self.assertEqual(rp.validate_package(str(self.pkg))["rich"]["rows"], 28)

    def test_wide_table_is_also_a_figure(self):
        # The five-column table cannot sit side by side in 208 px: a figure row
        # before its first cell; the two-column table gets none.
        text = (self.pkg / "chapters" / "ch01.txt").read_text().split("\n")
        lines = [ln for ln in text if ln]
        k = lines.index("[Figure 1] Table")
        self.assertEqual(lines[k - 1], "The Log")
        self.assertEqual(lines[k + 1], "Season")
        figs = (self.pkg / "chapters" / "ch01.figs").read_text().splitlines()
        self.assertEqual(len(figs), 1)
        self.assertTrue(figs[0].startswith(self.tid("ch01", "[Figure 1] Table") + "\t"))
        m = json.loads((self.pkg / "manifest.json").read_text())
        self.assertEqual(m["book"]["figures"]["count"], 1)

    def test_without_heading_lines_headings_stay_titles(self):
        out = Path(self.tmp) / "plain-headings"
        narration = ROOT / "fixture" / "src" / "narration.mp3"
        subprocess.run([sys.executable, str(ROOT / "host" / "readalong_pack.py"), "pack", "--smil",
                        "--epub", str(Path(self.tmp) / "rich.epub"), "--audio", str(narration), "--out", str(out),
                        "--book-id", "x", "--no-audio-copy"], check=True, capture_output=True)
        txt = (out / "chapters" / "ch01.txt").read_text()
        self.assertNotIn("The Log", txt)
        rich = (out / "chapters" / "ch01.rich").read_text()
        self.assertNotIn("h=1", rich)
        self.assertNotIn("h=2", rich)


    def test_validate_rejects_bad_rows(self):
        bad = Path(self.tmp) / "bad"
        shutil.copytree(self.pkg, bad, symlinks=True)
        f = bad / "chapters" / "ch01.rich"
        good = f.read_text()
        tid = self.tid("ch01", "She carried a small brass lantern carefully in her right hand.")
        for repl, why in (("20-33:c", "20-999:c"), ("20-33:c", "20-33:z"), ("20-33:c", "21-20:c")):
            f.write_text(good.replace(repl, why))
            with self.assertRaises(rp.PackError):
                rp.validate_package(str(bad))
        f.write_text(good.replace(tid, "ch01-00000000"))
        with self.assertRaises(rp.PackError):
            rp.validate_package(str(bad))
        f.write_text(good)
        rp.validate_package(str(bad))


class TableTest(unittest.TestCase):
    """Wide-table detection matches the reader's side-by-side rule."""

    def grid(self, xml):
        import xml.etree.ElementTree as ET
        return epub_rich.table_grid(ET.fromstring(xml))

    def test_grid_rows_header_and_note_refs(self):
        g, head = self.grid('<table><thead><tr><th>A</th><th>B</th></tr></thead><tbody><tr><td>x<span class="en-ref">'
                            '<a href="#fn1">1</a></span> y</td><td>z</td></tr></tbody></table>')
        self.assertEqual(g, [["A", "B"], ["x y", "z"]])
        self.assertEqual(head, [True, False])

    def test_too_wide(self):
        self.assertFalse(epub_rich.table_too_wide([["Dusk", "Light the lamp and wind the clockwork."]]))
        self.assertFalse(epub_rich.table_too_wide([["only one column, however long it is"]]))
        self.assertTrue(epub_rich.table_too_wide([["Season", "Moon", "Wind", "Lamp", "Keeper"],
                                                  ["Spring", "Waxing", "Northwesterly", "Trimmed", "Mara"]]))
        self.assertTrue(epub_rich.table_too_wide([["a"] * 9]))        # more columns than the reader keeps
        # Thinking in Systems ch15 (two prose columns) stays side by side
        self.assertFalse(epub_rich.table_too_wide([["Systems thinkers see the world", "The behavior of a system"]]))

    def test_scan_places_wide_table_figure_for_duet_pack(self):
        # tools/duet_pack.py takes images from epub_images.scan: the rendered
        # table is a figure record before the table's first cell paragraph.
        try:
            import PIL  # noqa: F401
        except ImportError:
            self.skipTest("Pillow")
        import epub_images
        paras, imgs = epub_images.scan(str(ROOT / "fixture" / "src" / "the-lantern-keeper-rich.epub"))
        epub_images.classify(paras, imgs, lambda s: (1, 1))
        tabs = [r for r in imgs if r["src"].endswith("#table-1")]
        self.assertEqual(len(tabs), 1)
        self.assertEqual((tabs[0]["kind"], tabs[0]["where"]), ("figure", "before"))
        self.assertEqual(paras[tabs[0]["para"]]["text"], "Season")
        self.assertTrue(tabs[0]["data"].startswith(b"\x89PNG"))

    def test_render_png(self):
        try:
            import PIL  # noqa: F401
        except ImportError:
            self.skipTest("Pillow")
        import io
        from PIL import Image
        png = epub_rich.render_table_png([["Season", "Moon"], ["Spring", "Waxing"]], [True, False])
        im = Image.open(io.BytesIO(png))
        self.assertGreater(im.size[0], 60)
        self.assertGreater(im.size[1], 30)
        self.assertLess(im.getextrema()[0], 64)     # ink



if __name__ == "__main__":
    unittest.main()
