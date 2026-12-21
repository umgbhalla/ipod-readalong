import tempfile
import unittest
from pathlib import Path

import scroll_check as sc
import scroll_profile as profile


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

    def test_landscape_rows_move_with_the_panel_turned(self):
        def rows(offset):
            row = b"".join((y + offset).to_bytes(3, "big") for y in range(240))
            return sc.unique_rows(sc.transition_lcd.HEADER + row * 432, landscape=True)

        self.assertEqual(sc.translation(rows(0), rows(7)), -7)
        self.assertEqual(sc.translation(rows(7), rows(0)), 7)
        self.assertEqual(sc.translation(rows(7), rows(7)), 0)

    def test_profile_distinguishes_work_from_missed_pulses(self):
        raw = [("RASCMOVE", 10000, 500 << 20 | 2000),
               ("RASCMOVE", 26000, 460 << 20 | 3000),
               ("RASCMOVE", 76000, 450 << 20 | 11000 | 1 << 31)]
        rows = profile.measure(list(profile.samples(raw)),
                               [(16000, 1, 1), (33000, 2, 1), (83000, 5, 1)],
                               [("playing", 0, 90000)])
        r = rows["playing"]
        self.assertEqual((r["moves"], r["lcd_frames"], r["refused"]), (3, 3, 1))
        self.assertEqual((r["worst_work_ms"], r["lcd_gap_ms"], r["missed"]), (11, 50, 2))
        self.assertEqual((r["lead_ms"], r["mean_fps"]), (450, 30))
        self.assertAlmostEqual(r["ui_percent"], 100 * 16000 / 68000)

    def test_follow_glides_exclude_stationary_reading_time(self):
        times = [20000, 36000, 1020000, 1036000]
        moves = [(t, 4000, 600, 0) for t in times]
        pulses = [(t, p, 2) for t, p in zip(times, (2, 3, 62, 63))]
        windows = [("follow", 0, 1100000)]
        row = profile.measure(moves, pulses, windows)["follow"]
        self.assertEqual((row["gestures"], row["median_fps"], row["missed"]), (2, 60, 0))
        with self.assertRaises(ValueError):
            profile.measure(moves, pulses[:2], windows)
        with self.assertRaises(ValueError):
            profile.measure([], [], windows)

    def test_release_uses_only_real_lcd_pulses(self):
        pulses = [(16000, 1, 5), (33000, 2, 5), (83000, 5, 4), (283000, 17, 2), (300000, 18, 1)]
        follow = profile.measure(None, pulses, [("follow", 0, 310000)])["follow"]
        self.assertEqual((follow["gestures"], follow["lcd_frames"], follow["lcd_gap_ms"]), (2, 5, 50))
        self.assertNotIn("ui_percent", follow)
        drag = profile.measure(None, pulses, [("playing", 0, 310000)])["playing"]
        self.assertEqual((drag["gestures"], drag["lcd_gap_ms"]), (1, 200))
        with self.assertRaises(ValueError):
            profile.measure(None, pulses, [("playing", 0, 90000), ("playing", 80000, 310000)])
        with self.assertRaises(ValueError):
            profile.measure(None, pulses[:1], [("playing", 0, 90000)])

    def test_paused_scroll_does_not_lower_the_playback_lead_gate(self):
        frame = ("RASCROLL", 17 << 16 | 58, 1 << 28 | 999)
        paused = ("RASCRLD", 0xffffffff, 100)
        self.assertEqual(len(sc.episodes([frame, paused], allow_paused=True)), 1)
        with self.assertRaises(ValueError):
            sc.episodes([frame, paused])
        with self.assertRaises(ValueError):
            sc.episodes([frame, ("RASCRLD", 399, 100)], allow_paused=True)

    def test_low_lead_opening_a_list_counts_between_drags(self):
        entries = [("RAPERF", 0, 89 << 16 | 645), ("RATRANS", 0xee000500, 2),
                   ("RATRANS", 0x00eb0112, 380), ("RALABN", 0, 0xffffffff),
                   ("RASCMOVE", 0, 2047 << 20), ("RASCMOVE", 0, 1 << 31 | 502 << 20),
                   ("RASCRLD", 404, 12)]
        self.assertEqual(list(profile.lead_samples(entries)), [645, 380, 502, 404])

    def test_tint_change_alone_is_not_motion(self):
        def tinted(low, high, shift):
            rows = {}
            for i in range(18):
                green = bytes([low] * (10 + i) + [high] * 3 + [low] * (35 - i))
                rows[(b"", green, b"")] = 40 + i + shift
            return profile.outlines(rows)

        before = tinted(20, 200, 0)
        self.assertEqual(sc.translation(before, tinted(45, 251, 0)), 0)
        self.assertEqual(sc.translation(before, tinted(45, 251, -3)), -3)
