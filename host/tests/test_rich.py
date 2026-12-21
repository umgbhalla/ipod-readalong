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
        self.assertEqual(r[self.tid("ch01", "Light the lamp.")][0], "td=0:1")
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
                         ("chapters/ch01.rich", 12, "chapters/ch01.notes", 1))
        self.assertEqual(m["book"]["rich"]["notes"], 1)
        self.assertEqual(rp.validate_package(str(self.pkg))["rich"]["rows"], 15)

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


if __name__ == "__main__":
    unittest.main()
