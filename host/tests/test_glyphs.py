#!/usr/bin/env python3
"""F1 glyph coverage: the packer and validate report codepoints the book fonts
(ui/fonts, tools/font_prep.py) do not draw.

    python3 -m unittest discover -s host/tests -v
"""

import contextlib
import io
import json
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
HOST = HERE.parent
REPO = HOST.parent
sys.path.insert(0, str(HOST))

import readalong_pack as rp  # noqa: E402

FIXTURE = REPO / "fixture" / "dist" / "the-lantern-keeper"


class GlyphCoverageTests(unittest.TestCase):
    def test_font_metadata_present_and_covers_book_typography(self):
        covered = rp.load_font_coverage()
        self.assertIsNotNone(covered, "ui/fonts/ra_fonts.json missing: run tools/font_prep.py")
        for cp in list(range(0x20, 0x7F)) + [0x2014, 0x2013, 0x2018, 0x2019, 0x201C, 0x201D,
                                             0x2026, 0x00D7, 0x00B0, 0x2022, 0x00F6, 0x00B1,
                                             0x00E1, 0x00E9, 0x00F7]:
            self.assertIn(cp, covered, "U+%04X" % cp)

    def test_counts_and_uncovered(self):
        text = "It\u2019s \u201cnine\u201d \u2014 2 \u00d7 3\u2026 na\u00efve \u6f22\nnext line"
        g = rp.glyph_coverage([text])
        self.assertEqual(g["non_ascii"]["U+2019"], 1)
        self.assertEqual(g["non_ascii"]["U+201C"], 1)
        self.assertEqual(g["non_ascii"]["U+2014"], 1)
        self.assertEqual(sorted(g["uncovered"]), ["U+00EF", "U+6F22"])
        self.assertNotIn("U+000A", g["non_ascii"])
        w = rp.glyph_warning(g)
        self.assertIn("2 codepoint(s) not covered", w)
        self.assertIn("U+00EF", w)
        self.assertIsNone(rp.glyph_warning(rp.glyph_coverage(["plain \u2014 text"])))

    def test_custom_coverage_set(self):
        g = rp.glyph_coverage(["ab\u2014"], covered=set(range(0x20, 0x7F)))
        self.assertEqual(g["uncovered"], {"U+2014": 1})

    @unittest.skipUnless(FIXTURE.is_file() or FIXTURE.is_dir(), "fixture package not built")
    def test_validate_reports_and_warns(self):
        summary = rp.validate_package(str(FIXTURE))
        self.assertEqual(summary["glyphs"]["uncovered"], {})
        with tempfile.TemporaryDirectory() as tmp:
            pkg = Path(tmp) / "book"
            shutil.copytree(FIXTURE, pkg)
            man = json.loads((pkg / "manifest.json").read_text(encoding="utf-8"))
            man["chapters"][0]["title"] = "Na\u00efve \u2014 Dusk"
            (pkg / "manifest.json").write_text(json.dumps(man, ensure_ascii=False), encoding="utf-8")
            summary = rp.validate_package(str(pkg))
            self.assertEqual(summary["glyphs"]["uncovered"], {"U+00EF": 1})
            self.assertEqual(summary["glyphs"]["non_ascii"]["U+2014"], 1)

            class A:
                dir = str(pkg)

            err = io.StringIO()
            with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(rp.cmd_validate(A()), 0)
            self.assertIn("not covered by the book fonts", err.getvalue())
            self.assertIn("U+00EF", err.getvalue())


if __name__ == "__main__":
    unittest.main()
