"""Validate the G8 guest measurement with a real trace and small scoreboards."""
from io import BytesIO
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import reader_load as load


def hud():
    return (["[nano7-replay] 30040000 30040000 trace", "[nano7-hud] cpu 1.000"] +
            ["[nano7-hud] cpu 0.096"] * 292 + ["[nano7-replay] 138040000 138040000 trace"])


class ReaderLoadTests(unittest.TestCase):
    def test_hud_requires_complete_windows(self):
        lines = hud()
        self.assertEqual(load.hud_windows(lines), [96] * 292)
        for bad in (lines[1:], lines[:-1], lines[:1] + lines[2:],
                    lines[:2] + lines[1:], lines[:2] + ["[nano7-hud] cpu 0.097"] + lines[3:]):
            with self.assertRaises(ValueError):
                load.hud_windows(bad)

    def test_service_capture_checks_both_clocks_and_the_window_count(self):
        start = "[nano7-replay] 45000000 45000000 trace"
        stop = "[nano7-replay] 163000000 163000000 trace"
        lines = ([start, "[nano7-hud] cpu 0.964"] +
                 ["[nano7-hud] cpu 0.072"] * 319 + [stop])
        self.assertEqual(load.hud_windows(lines, service=True), [72] * 319)
        for bad in (hud(), lines[1:], lines[:-1], [start] + lines,
                    [start, "[nano7-hud] cpu "] + lines[2:],
                    lines[:1] + lines[2:], lines[:2] + lines[1:],
                    [start.replace("000 trace", "001 trace")] + lines[1:],
                    lines[:-1] + [stop.replace("000 trace", "001 trace")]):
            with self.assertRaises(ValueError):
                load.hud_windows(bad, service=True)

    def test_exact_marker_sequence_and_counter_order(self):
        first = struct.pack("=3Q", 3, 9, 0)
        last = struct.pack("=3Q", 75, 11, 1)
        self.assertEqual(load.instructions(BytesIO(first + last), 4, 2, 2), (75, 3))
        for bad in (first, first + first, first + last[:-1], first + last + b"x",
                    first + struct.pack("=3Q", 75, 8, 1)):
            with self.assertRaises(ValueError):
                load.instructions(BytesIO(bad), 4, 2, 2)

    def test_profile_must_match_the_loaded_app(self):
        trace = (ROOT / "evidence/emulator/audio/g8/release.txt").read_text()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            base = 0x093AC220
            (path / "joined.txt").write_text(trace)
            (path / "profile.txt").write_text(f"base={base},size=4,marker={base+2}")
            (path / "boot.err").write_text("\n".join(hud()))
            (path / "reader-work.bin").write_bytes(
                b"".join(struct.pack("=3Q", i * 70, i * 29, i) for i in range(22)))
            report = load.measure(path)
            self.assertEqual((report["all_insns"], report["app_insns"]), (2100, 630))
            self.assertEqual((report["span_us"], report["busy_pct"]), (105599000, 9.6))
            self.assertEqual(report["margin_us"], 471153)
            for bad in (trace.replace("lost=0", "lost=1"), trace.replace("0x093ac220", "0x093ac222"),
                        trace.replace("RAWORK", "OTHER", 1), trace.replace("RASPEED", "OTHER")):
                (path / "joined.txt").write_text(bad)
                with self.assertRaises(ValueError):
                    load.measure(path)
