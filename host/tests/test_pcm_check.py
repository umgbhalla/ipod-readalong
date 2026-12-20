"""Guard the SFX content check independently of time and descriptor events."""
import pathlib
import subprocess
import tempfile
import unittest
import wave

ROOT = pathlib.Path(__file__).resolve().parents[2]


class PCMCheckTests(unittest.TestCase):
    def test_silence_corruption_length_and_preroll(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = pathlib.Path(tmp)
            exe = folder / "check"
            subprocess.run([
                "cc", "-O2", "-ffp-contract=off", "-I", ROOT / "third_party",
                ROOT / "tools/pcm_check.c", ROOT / "app/minimp3_impl.c", "-o", exe,
            ], check=True)
            # MPEG2 Layer III, 48 kbps, mono, 22050 Hz. Empty granules.
            frame = bytes.fromhex("fff360c0") + bytes(152)
            first, second = folder / "a.mp3", folder / "b.mp3"
            first.write_bytes(frame * 6)
            second.write_bytes(frame * (4 + 3))
            audio = folder / "out.wav"

            def check(data, status):
                with wave.open(str(audio), "wb") as wav:
                    wav.setparams((2, 2, 44100, 0, "NONE", ""))
                    wav.writeframes(data)
                p = subprocess.run([exe, audio, first, second], capture_output=True)
                self.assertEqual(p.returncode, status, p.stderr)
                return p.stderr

            clean = bytearray(9 * 576 * 2 * 4)
            check(clean, 0)
            check(clean[:-4], 2)
            check(clean + bytes(4), 2)
            clean[4 * 9325 + 3] = 1
            self.assertIn(b"first mismatch at 9325", check(clean, 1))
            clean[4 * 9325 + 3] = 0
            second.write_bytes(bytes(156) + frame * 6)
            check(clean, 2)
