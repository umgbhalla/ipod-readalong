"""Run the device queue on the host with a simulated SFX consumer."""
import os
import pathlib
import subprocess
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
APP = HERE.parents[1] / "app"


class OutputTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("NANOAPPS_PLATFORM"), "requires P8 SDK checkout")
    def test_background_audio(self):
        sdk = pathlib.Path(os.environ["NANOAPPS_PLATFORM"]) / "sdk"
        with tempfile.TemporaryDirectory() as tmp:
            exe = pathlib.Path(tmp) / "background"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                "-I", APP, "-I", APP.parent / "core", "-I", APP.parent / "ui", "-I", sdk,
                APP / "tests/test_background.c", APP / "ra_background.c",
                APP / "ra_chapter.c", APP.parent / "ui/ra_inline_map.c", APP.parent / "ui/ra_rich_map.c",
                APP.parent / "core/readalong.c", "-o", exe,
            ], check=True)
            subprocess.run([exe], check=True, timeout=5)

    @unittest.skipUnless(os.environ.get("NANOAPPS_PLATFORM"), "requires P2 SDK checkout")
    def test_p2_interop(self):
        platform = pathlib.Path(os.environ["NANOAPPS_PLATFORM"])
        with tempfile.TemporaryDirectory() as tmp:
            exe = pathlib.Path(tmp) / "p2"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", APP, "-I", APP.parent / "core", "-I", platform / "sdk",
                "-I", platform / "system/silver_resident",
                HERE / "output/keys_p2.c", "-o", exe,
            ], check=True)
            subprocess.run([exe], check=True, timeout=5)

    def test_media_keys(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = pathlib.Path(tmp) / "keys"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(APP), "-I", str(HERE / "output"),
                str(HERE / "output/keys.c"), "-o", str(exe),
            ], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_sentence_gestures(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = pathlib.Path(tmp) / "nav"
            core = APP.parent / "core"
            subprocess.run([
                "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                "-I", APP, "-I", HERE / "output", "-I", core,
                HERE / "output/nav.c", core / "readalong.c", "-o", exe,
            ], check=True)
            subprocess.run([exe], check=True, timeout=5)

    def test_chain(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = pathlib.Path(tmp) / "chain"
            subprocess.run([
                "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                "-I", str(APP), "-I", str(HERE / "output"),
                str(HERE / "output/chain.c"), "-o", str(exe),
            ], check=True)
            subprocess.run([str(exe)], check=True, timeout=20)
            subprocess.run([str(exe), "mono"], check=True, timeout=20)

    def test_refill_thread(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = pathlib.Path(tmp) / "refill"
            subprocess.run([
                "cc", "-std=c11", "-pthread", "-O2", "-Wall", "-Wextra", "-Werror",
                "-I", str(APP), "-I", str(HERE / "output"),
                str(HERE / "output/refill.c"), "-o", str(exe),
            ], check=True)
            for args in ([], ["fail-spawn"]):
                subprocess.run([str(exe), *args], check=True, timeout=5)
