"""F2 figures through tools/duet_pack.py on synthetic leaf-duet input."""
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import duet_pack  # noqa: E402

try:
    from PIL import Image
    HAVE_PIL = True
except ImportError:  # pragma: no cover
    HAVE_PIL = False


class DuetFigureTests(unittest.TestCase):
    text = "Early birds return through the valley. Sail home. Mountain winds bend the trees again."
    caption = "Figure 1. The valley at dawn."

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.audio, self.epub = self.root / "voice.mp3", self.root / "test.epub"
        self.audio.write_bytes(b"audio hash test")
        self.duet = {
            "sections": [{"name": "One", "p": 0, "t": 0}],
            "paragraphs": [{"text": self.text, "section": 0},
                           {"text": self.caption, "section": 0, "figure": "OEBPS/images/valley.png"}],
            "epub": str(self.epub), "duration": 8,
            "cues": [
                {"t": 0, "end": 4, "text": "Early birds return through the valley. Sail home.",
                 "p": 0, "word": 3, "kind": "match"},
                {"t": 4, "end": 8, "text": "Mountain winds bend the trees again.", "p": 0, "word": 10, "kind": "match"},
            ],
        }

    def pack(self):
        src, out = self.root / "book.json", self.root / "package"
        src.write_text(json.dumps(self.duet))
        args = ["--duet-json", str(src), "--audio", str(self.audio), "--epub", str(self.epub),
                "--book-id", "sample", "--no-stream", "--no-audio-copy", "--no-cover", "--out", str(out)]
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            duet_pack.main(args)
        report = json.loads((out / "alignment-report.json").read_text())
        return out, report, err.getvalue()

    def write_zip_epub(self):
        b = io.BytesIO()
        Image.new("RGB", (480, 320), (30, 90, 160)).save(b, format="PNG")
        with zipfile.ZipFile(self.epub, "w") as z:
            z.writestr("mimetype", "application/epub+zip")
            z.writestr("OEBPS/images/valley.png", b.getvalue())

    def test_stub_epub_bytes_pack_without_figures(self):
        self.epub.write_bytes(b"epub hash test")          # not a zip: as in test_duet_timing
        out, report, err = self.pack()
        self.assertIn("figures left out", err)
        self.assertNotIn("[Figure", (out / "chapters/ch01.txt").read_text(encoding="utf-8"))
        self.assertEqual(report["figures"]["count"], 0)
        self.assertEqual(report["summary"]["sentences"], 5)

    def test_no_figure_links_still_scan_the_epub(self):
        # Images are found by walking the EPUB itself (tools/epub_images.py),
        # not only through leaf-duet's caption links; an unreadable EPUB
        # still packs the text.
        self.epub.write_bytes(b"epub hash test")
        del self.duet["paragraphs"][1]["figure"]
        out, report, err = self.pack()
        self.assertIn("figures left out", err)
        self.assertEqual(report["summary"]["sentences"], 5)
        self.assertEqual(report["inline_images"]["count"], 0)

    @unittest.skipUnless(HAVE_PIL, "Pillow not installed")
    def test_figure_marker_out_of_coverage(self):
        self.write_zip_epub()
        out, report, err = self.pack()
        text = (out / "chapters/ch01.txt").read_text(encoding="utf-8")
        self.assertIn("[Figure 1] The valley at dawn.", text)
        m = json.loads((out / "manifest.json").read_text())
        self.assertEqual(m["chapters"][0]["figure_count"], 1)
        self.assertEqual(m["chapters"][0]["sentences"], 6)          # every text line
        self.assertEqual(report["summary"]["sentences"], 5)         # narratable only (caption is 2)
        self.assertEqual(report["summary"]["figure_markers"], 1)
        self.assertEqual(report["chapters"][0]["sentences"], 5)

    @unittest.skipUnless(HAVE_PIL, "Pillow not installed")
    def test_missing_pillow_skips_figure(self):
        self.write_zip_epub()
        saved = sys.modules.get("PIL")
        sys.modules["PIL"] = None
        try:
            out, report, err = self.pack()
        finally:
            if saved is None:
                del sys.modules["PIL"]
            else:
                sys.modules["PIL"] = saved
        self.assertIn("Pillow", err)
        self.assertEqual(report["figures"]["count"], 0)
        self.assertEqual(len(report["figures"]["skipped"]), 1)


if __name__ == "__main__":
    unittest.main()
