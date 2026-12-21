import contextlib
import io
from pathlib import Path
import tempfile
import unittest

import transition_check as check
import transition_lcd as lcd


def sample():
    # Four completions make three intervals, including one across release.
    return [
        ("RATRSTEP", 1000, 20), ("RATRSTEP", 17000, 30),
        ("RATRSTEP", 34000, 65536 + 17), ("RATRSTEP", 51000, 65536 + 4),
        ("RATRANS", 0x00100021, 400), ("RAFPS", 4, 50),
        ("RAFPSA", (17 << 16) | 2, 34), ("RAFPSB", 1511, 2300),
        ("RAFPSC", 4, 50000), ("RAFPSD", 17000, 17000),
        ("RATRDRAG", 1000, 17000),
    ]


class TransitionCheckTests(unittest.TestCase):
    def test_rate_and_phases(self):
        g, = check.slides(sample())
        self.assertEqual(g["fps"], 60.0)
        self.assertEqual(g["drag_fps"], 62.5)
        self.assertAlmostEqual(g["settle_fps"], 1e6 / 17000)
        self.assertIsNone(check.rate(1, 4000))

    def test_wrap(self):
        rows = [(tag, (a - 4000) & 0xffffffff if tag.startswith("RATR") and tag != "RATRANS" else a,
                 b - 4000 if tag == "RATRDRAG" else b) for tag, a, b in sample()]
        self.assertEqual(check.slides(rows)[0]["drag_fps"], 62.5)

    def test_incomplete_or_invalid(self):
        for rows in ([], sample()[1:], sample()[:-1], sample() + [sample()[-1]],
                     sample() + [("RATRPOS", 100, 0xffffffff)],
                     [sample()[0], ("RATRSTEP", 17000, 20), *sample()[2:]],
                     [*sample()[:4], ("RATRANS", 0x31, 399), *sample()[5:]]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                check.slides(rows)

    def test_cli_requires_evidence(self):
        with tempfile.TemporaryDirectory() as td, contextlib.redirect_stdout(io.StringIO()):
            trace = Path(td) / "trace"
            rows = sample()[4:]
            trace.write_text("".join(f"{k} 0x{a:x} 0x{b:x}\n" for k, a, b in rows))
            self.assertEqual(check.main([str(trace)]), 1)
            args = [str(trace), "--silent", "--require-direct"]
            self.assertEqual(check.main(args), 0)
            self.assertEqual(check.main(args + ["--expect", "2"]), 1)
            self.assertEqual(check.main(args + ["--min-fps", "61"]), 1)
            trace.write_text(trace.read_text().replace("0x190", "0x18f"))
            self.assertEqual(check.main(args), 1)

    def test_played(self):
        # F11b: a played zoom PUSH (bits 8..11 = 2), all settle frames, with
        # its switch time; then a played Library BACK.
        rows = [("RATRANS", 0x00140214, 640), ("RAFPS", 4, 50),
                ("RAFPSA", (20 << 16) | 4, 60), ("RAFPSB", 7600, 10400),
                ("RATRSW", 0x204, 8184),
                ("RATRANS", 0x00110111, 650), ("RAFPS", 3, 34),
                ("RAFPSA", (17 << 16) | 3, 40), ("RAFPSB", 3400, 4500),
                ("RATRSW", 0x101, 3249)]
        zoom, back = check.slides(rows)
        self.assertEqual((zoom["kind"], zoom["play"], zoom["switch_us"]), (4, 2, 8184))
        self.assertEqual(zoom["fps"], 60.0)
        self.assertEqual((back["play"], back["switch_us"], back["drag_count"]), (1, 3249, 0))
        bad = ([*rows[:4], *rows[5:]],                                  # no switch time
               [*rows[:4], ("RATRSW", 0x104, 8184), *rows[5:]],         # wrong play
               [("RATRANS", 0x00140224, 640), *rows[1:]],               # played spring
               [("RATRANS", 0x00140014, 640), *rows[1:4], *rows[5:]],   # dragged zoom
               [*rows[:5], ("RATRDRAG", 0, 1), *rows[5:]],              # drag on a played one
               [("RATRANS", 0x00140314, 640), *rows[1:4], ("RATRSW", 0x304, 1), *rows[5:]],
               [*sample(), ("RATRSW", 0x01, 1)])                        # switch on a drag
        for r in bad:
            with self.subTest(rows=r), self.assertRaises(ValueError):
                check.slides(r)
        with tempfile.TemporaryDirectory() as td, contextlib.redirect_stdout(io.StringIO()) as out:
            trace = Path(td) / "trace"
            trace.write_text("".join(f"{k} 0x{a:x} 0x{b:x}\n" for k, a, b in rows))
            self.assertEqual(check.main([str(trace), "--silent", "--expect", "2"]), 0)
        self.assertIn("Zoom     push", out.getvalue())
        self.assertIn("Library  back", out.getvalue())

    def test_pixels(self):
        # Even an otherwise valid RGB565 pixel cannot change in the
        # translated reader. A dimmed white component cannot equal 255.
        black, white = (b"\0",) * 3, (b"\xff",) * 3
        self.assertTrue(lcd.matches([black, white, black], [white, black], 1))
        self.assertFalse(lcd.matches([black, white, white], [white, black], 1))
        self.assertFalse(lcd.matches([white, white, black], [white, black], 1))

    def test_panel_counts_lost_pulse(self):
        with tempfile.TemporaryDirectory() as td, contextlib.redirect_stdout(io.StringIO()):
            p = Path(td)
            (p / "frames").mkdir()
            log = []
            # Two updates separated by two panel intervals, with different
            # shadow edges and no intermediate presentation.
            for i, (time, pulse, offset) in enumerate([(0.017, 1, 20), (0.050, 3, 30)], 1):
                name = f"screen-{i:07}.ppm"
                rgb = (bytes(3 * offset) + b"\xff" * (3 * (240 - offset))) * 432
                (p / "frames" / name).write_bytes(lcd.HEADER + rgb)
                log += [f"present {i} bridge TE {pulse} region 0,0-240,432",
                        f"console {i} match", f"t={time:.3f} s TE {pulse} screen -> frames/{name}"]
            (p / "boot.err").write_text("\n".join(log))
            group = {"kind": 1, "count": 2, "steps": [(1000, 20, 0), (33000, 30, 0)]}
            self.assertEqual(lcd.audit(p, [group]), [30])
            (p / "boot.err").write_text("\n".join(log).replace("2 match", "2 mismatch"))
            with self.assertRaises(ValueError):
                lcd.audit(p, [group])

    def test_drawer_kinds(self):
        # The Rev 4 drawer: RA_TR_SHEET (5) rising and RA_TR_SHEET_DOWN (6)
        # dropping, dragged like the slides, are graded (they used to fail
        # as "slide 5 ended with open" before any grading).
        rows = sample()
        up = [(t, (a & ~15) | 5 if t == "RATRANS" else a, b) for t, a, b in rows]
        down = [(t, (a & ~15) | 6 if t == "RATRANS" else a, b) for t, a, b in rows]
        g, = check.slides(up)
        self.assertEqual((g["kind"], g["fps"]), (5, 60.0))
        self.assertEqual(check.slides(down)[0]["kind"], 6)
        with tempfile.TemporaryDirectory() as td, contextlib.redirect_stdout(io.StringIO()) as out:
            trace = Path(td) / "trace"
            trace.write_text("".join(f"{k} 0x{a:x} 0x{b:x}\n" for k, a, b in up + down))
            self.assertEqual(check.main([str(trace), "--silent", "--expect", "2"]), 0)
        self.assertIn("Drawer   return", out.getvalue())
        self.assertIn("DrawerDn return", out.getvalue())
        with self.assertRaises(ValueError):
            check.slides([(t, (a & ~15) | 7 if t == "RATRANS" else a, b) for t, a, b in rows])

    def test_drawer_panel_rate(self):
        # The drawer's LCD rate counts each changed frame in the profiled
        # span; a repeated picture is not a new frame.
        with tempfile.TemporaryDirectory() as td, contextlib.redirect_stdout(io.StringIO()):
            p = Path(td)
            (p / "frames").mkdir()
            log = []
            shots = [(0.017, 1, 1), (0.034, 2, 2), (0.051, 3, 2), (0.068, 4, 3)]
            for i, (time, pulse, level) in enumerate(shots, 1):
                name = f"screen-{i:07}.ppm"
                (p / "frames" / name).write_bytes(lcd.HEADER + bytes([level]) * (240 * 432 * 3))
                log += [f"present {i} bridge TE {pulse} region 0,0-240,432",
                        f"console {i} match", f"t={time:.3f} s TE {pulse} screen -> frames/{name}"]
            (p / "boot.err").write_text("\n".join(log))
            group = {"kind": 5, "count": 3, "steps": [(17000, 10, 0), (34000, 40, 0), (68000, 120, 1)]}
            self.assertEqual(lcd.audit(p, [group]), [40])


if __name__ == "__main__":
    unittest.main()
