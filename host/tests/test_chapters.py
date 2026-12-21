"""Stage chapter text and cues against the production core."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ChapterTests(unittest.TestCase):
    def test_duet_pack_chapter_limit(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            audio, epub, src = root / "voice.mp3", root / "book.epub", root / "book.json"
            audio.write_bytes(b"audio")
            epub.write_bytes(b"epub")
            out = root / "package"
            command = [sys.executable, ROOT / "tools/duet_pack.py", "--duet-json", src,
                       "--audio", audio, "--book-id", "many", "--out", out,
                       "--no-stream", "--no-cover", "--no-audio-copy"]

            def pack(n, *options, empty_first=False):
                lines = [f"Part {i+1} begins here." for i in range(n)]
                cues = [dict(t=i, end=i+1, p=i, word=0, text=s, kind="match")
                        for i, s in enumerate(lines)]
                if empty_first:
                    cues[0]["end"] = 0
                src.write_text(json.dumps({
                    "duration": n, "epub": str(epub),
                    "sections": [dict(name=s, p=i, t=i) for i, s in enumerate(lines)],
                    "paragraphs": [dict(text=s, section=i) for i, s in enumerate(lines)],
                    "cues": cues,
                }))
                return subprocess.run([*command, *options], capture_output=True, text=True, timeout=15)

            result = pack(128)
            self.assertEqual(result.returncode, 0, result.stderr)
            manifest = (out / "manifest.json").read_bytes()
            chapters = json.loads(manifest)["chapters"]
            self.assertEqual(len(chapters), 128)
            self.assertEqual(chapters[-1]["id"], "ch128")
            self.assertTrue((out / chapters[-1]["cues"]).read_text().startswith("ch128-"))
            for n, args in [(129, ()), (129, ("--max-chapters", "129")),
                            (33, ("--max-chapters", "32"))]:
                with self.subTest(n=n, args=args):
                    result = pack(n, *args)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("chapters", result.stderr)
                    self.assertEqual((out / "manifest.json").read_bytes(), manifest)
            result = pack(129, empty_first=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            chapters = json.loads((out / "manifest.json").read_bytes())["chapters"]
            self.assertEqual(len(chapters), 128)
            self.assertEqual(chapters[0]["start_ms"], 1000)
            self.assertTrue((out / chapters[-1]["cues"]).read_text().startswith("ch128-"))

    def test_device_manifest_keeps_all_chapters_or_fails(self):
        rows = []
        for i in range(129):
            chapter = f"ch{i + 1:03d}"
            row = dict(id=chapter, title="Curly “quotes”" if i else "",
                       text=f"chapters/{chapter}.txt", cues=f"chapters/{chapter}.tsv",
                       audio_id="main", start_ms=i * 1000, end_ms=(i + 1) * 1000)
            if i % 2:
                row["figures"] = f"chapters/{chapter}.figs"
            rows.append(row)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "manifest"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                "-I", ROOT / "app", "-I", ROOT / "core", "-I", ROOT / "ui",
                ROOT / "host/tests/output/manifest.c", ROOT / "app/ra_manifest.c",
                ROOT / "app/ra_chapter.c", ROOT / "ui/ra_inline_map.c", ROOT / "ui/ra_rich_map.c", ROOT / "core/readalong.c", "-o", exe,
            ], check=True)
            for n in (1, 32, 33, 64, 65, 128, 129):
                with self.subTest(count=n):
                    blob = json.dumps(dict(book={"id": "book"}, chapters=rows[:n],
                                           audio={"files": [{"id": "main", "duration_ms": 200000}]}),
                                      indent=2).encode()
                    if n == 128:
                        self.assertGreater(len(blob), 24576)
                    subprocess.run([exe, str(n if n <= 128 else -1)], input=blob,
                                   check=True, timeout=5)
            digest = "0123456789abcdef" * 4
            for value in (digest, digest[:-1], digest + "1", digest + "\0", digest.upper(), "x" * 64):
                file = dict(id="main", duration_ms=200000, sha256=value)
                blob = json.dumps(dict(book={"id": "book"}, chapters=rows[:1],
                                       audio={"files": [file]})).encode()
                subprocess.run([exe, "1", digest if value == digest else ""], input=blob,
                               check=True, timeout=5)
            for bad in ([], [dict(rows[0], id="")], [dict(rows[0], cues="")]):
                blob = json.dumps(dict(book={"id": "book"}, chapters=bad)).encode()
                subprocess.run([exe, "0"], input=blob, check=True, timeout=5)
            good = json.dumps(dict(book={"id": "book"}, chapters=rows[:1])).encode()
            for blob in (good[:-1], good + b"X", good.ljust(131073)):
                subprocess.run([exe, "0"], input=blob, check=True, timeout=5)

    def test_staged_reads_order_and_recovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "chapters"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                "-I", ROOT / "app", "-I", ROOT / "core", "-I", ROOT / "ui",
                ROOT / "host/tests/output/chapters.c", ROOT / "app/ra_chapter.c",
                ROOT / "ui/ra_inline_map.c", ROOT / "ui/ra_rich_map.c", ROOT / "core/readalong.c", "-o", exe,
            ], check=True)
            subprocess.run([exe], check=True, timeout=5)
