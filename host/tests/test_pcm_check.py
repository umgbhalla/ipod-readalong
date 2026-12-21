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

            def check(data, status, *options):
                with wave.open(str(audio), "wb") as wav:
                    wav.setparams((2, 2, 44100, 0, "NONE", ""))
                    wav.writeframes(data)
                p = subprocess.run([exe, *options, audio, first, second], capture_output=True)
                self.assertEqual(p.returncode, status, p.stderr)
                return p.stderr

            clean = bytearray(9 * 576 * 2 * 4)
            check(clean, 0)
            # The first playable sample at 1 ms is source sample 23.
            # 161 ms crosses the join into the preroll-bearing second file.
            for ms, skip in ((0, 0), (1, 23), (161, 3551)):
                tail = clean[skip * 8:]
                check(tail, 0, "--start-ms", str(ms))
                check(tail + bytes(8), 2, "--start-ms", str(ms))
                check(tail[:900 * 4], 0, "--prefix-frames", "900", "--start-ms", str(ms))
            for invalid in ("", "-1", "1.2", "161x", "2147483648", "236"):
                check(clean, 2, "--start-ms", invalid)
            check(clean[:-4], 2)
            check(clean + bytes(4), 2)
            # The guest can stop in the middle of a 2x upsampling pair.
            prefix = clean[:9325 * 4]
            opts = ("--mono", "--prefix-frames", "9325")
            check(prefix, 0, *opts)
            check(prefix[:-4], 2, *opts)
            check(clean, 2, *opts)
            check(clean + bytes(4), 2, "--prefix-frames", str(len(clean) // 4 + 1))
            for invalid in ("", "0", "-1", "1.2", "9325x", "4294967296"):
                check(prefix, 2, "--prefix-frames", invalid)
            prefix[-1] = 1
            self.assertIn(b"first mismatch at 9324", check(prefix, 1, *opts))
            clean[4 * 9325 + 3] = 1
            self.assertIn(b"first mismatch at 9325", check(clean, 1))
            clean[4 * 9325 + 3] = 0
            subprocess.run([
                "cc", "-O2", "-ffp-contract=off", "-DRA_PCM_TEMPO", "-I", ROOT / "third_party",
                ROOT / "tools/pcm_check.c", ROOT / "app/minimp3_impl.c",
                ROOT / "app/ra_tempo.c", "-o", exe,
            ], check=True)
            for pct in (50, 100, 200):
                scaled = bytearray(len(clean) * 100 // pct)
                opts = ("--mono", "--speed", str(pct))
                check(scaled, 0, *opts)
                check(scaled[:-4], 2, *opts)
                scaled[-1] = 1
                self.assertIn(b"first mismatch", check(scaled, 1, *opts))
            check(clean, 2, "--speed", "150")
            check(bytes(3168 * 8), 0, "--at", "1152", "200")
            check(bytes(5101 * 4), 0, "--prefix-frames", "5101", "--at", "1152", "200")
            check(clean, 2, "--at", "99999", "50")
            check(clean, 2, "--at", "50", "200", "--at", "30", "100")
            second.write_bytes(bytes(156) + frame * 6)
            check(clean, 2)
