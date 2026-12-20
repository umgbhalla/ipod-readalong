"""Run the device queue on the host with a simulated SFX consumer."""
import pathlib
import subprocess
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
APP = HERE.parents[1] / "app"


class OutputTests(unittest.TestCase):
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
