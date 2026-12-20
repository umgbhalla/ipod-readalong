"""Stage chapter text and cues against the production core."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ChapterTests(unittest.TestCase):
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
                "-I", ROOT / "app", "-I", ROOT / "core",
                ROOT / "host/tests/output/manifest.c", ROOT / "app/ra_manifest.c",
                ROOT / "app/ra_chapter.c", ROOT / "core/readalong.c", "-o", exe,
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
                "-I", ROOT / "app", "-I", ROOT / "core",
                ROOT / "host/tests/output/chapters.c", ROOT / "app/ra_chapter.c",
                ROOT / "core/readalong.c", "-o", exe,
            ], check=True)
            subprocess.run([exe], check=True, timeout=5)
