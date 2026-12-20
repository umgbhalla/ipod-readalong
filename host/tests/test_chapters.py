"""Stage chapter text and cues against the production core."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ChapterTests(unittest.TestCase):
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
