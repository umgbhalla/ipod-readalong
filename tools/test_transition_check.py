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


if __name__ == "__main__":
    unittest.main()
