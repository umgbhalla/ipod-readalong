import tempfile
import unittest
from pathlib import Path

import scroll_check as sc


class ScrollTest(unittest.TestCase):
    def test_counts_only_complete_episodes_with_lead(self):
        frame = ("RASCROLL", 23 << 16 | 57, 1 << 28 | 971)
        lead = ("RASCRLD", 400, 123)
        self.assertEqual(sc.episodes([frame, lead]), [(1, 57, 971, 23, 400, 123)])
        for records in ([], [frame], [lead], [frame, frame, lead], [frame, lead, lead],
                        [frame, ("RASCRLD", 399, 123)], [frame, ("RASCRLD", 0xffffffff, 123)],
                        [("RASCROLL", 1, 1 << 28 | 1), lead]):
            with self.subTest(records=records), self.assertRaises(ValueError):
                sc.episodes(records)

    def test_excludes_taps_and_edge_gestures(self):
        lines = ["0 touch 55 44 1 0 0", "10 touch 55 180 0 0 0",
                 "20 touch 101 95 1 0 0", "30 touch 101 95 0 0 0",
                 "40 touch 2 199 1 0 0", "50 touch 176 205 0 0 0",
                 "60 touch 115 261 1 0 0", "70 touch 118 116 0 0 0"]
        self.assertEqual(list(sc.gestures("\n".join(lines))), [(60, 70)])

    def test_counts_translation_once_per_pulse_and_ignores_chrome(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            (folder / "frames").mkdir()
            log = []
            for p, offset in enumerate((0, 4, 4, 8, 6)):
                rgb = b"".join((p if y < 52 else y+offset).to_bytes(3, "big")*240
                               for y in range(432))
                (folder / "frames" / str(p)).write_bytes(sc.transition_lcd.HEADER + rgb)
                log.append((p*16667, p, str(p)))
            self.assertEqual(sc.visible(folder, log, 1, 70000), [1, 3, 4])
            with self.assertRaises(ValueError):
                sc.visible(folder, log, 1, 49000)
            with self.assertRaises(ValueError):
                sc.unique_rows(b"bad")
