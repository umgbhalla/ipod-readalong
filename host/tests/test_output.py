"""Run the device queue on the host with a simulated SFX consumer."""
import pathlib
import subprocess
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
APP = HERE.parents[1] / "app"


class OutputTests(unittest.TestCase):
    def test_chain(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = pathlib.Path(tmp) / "chain"
            subprocess.run([
                "cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                "-I", str(APP), "-I", str(HERE / "output"),
                str(HERE / "output/chain.c"), "-o", str(exe),
            ], check=True)
            subprocess.run([str(exe)], check=True, timeout=20)
