"""Exercise the soak verdict independently of the C playback assertions."""
import csv
import io
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import no_choke


class SoakTests(unittest.TestCase):
    def setUp(self):
        self.info = {"chapters": [{}, {}],
                     "audio_files": [{"stream": {"duration_ms": 10000, "segment_count": 2}}]}
        row = dict(played_ms=30, position_ms=30, segments=0, chapter=1, underruns=0, starves=0,
                   overflow=0, max_drift_ms=0, lead_samples=2, min_lead_ms=620, max_loop_us=0,
                   max_tick_us=20000, max_host_us=123, largest_free=1000000, lv_largest=900000,
                   lv_frag=1)
        mid = dict(row, played_ms=5010, position_ms=5010, max_loop_us=100000,
                   min_lead_ms=400, lead_samples=250)
        self.rows = [row, mid, dict(mid, played_ms=10000, position_ms=10000, chapter=2,
                                    lead_samples=480, segments=1, max_drift_ms=1)]

    def grade(self, speed=100):
        buf = io.StringIO()
        writer = csv.DictWriter(buf, fieldnames=self.rows[0].keys())
        writer.writeheader()
        writer.writerows(self.rows)
        return no_choke.grade(buf.getvalue(), self.info, speed)

    def test_eof_and_exact_floor(self):
        result = self.grade()
        self.assertEqual(result["errors"], [])
        self.assertEqual((result["lead_ms"], result["worst_loop_us"]), (400, 100000))
        self.assertEqual(result["segments"], 2)
        for row in self.rows:
            row["played_ms"] //= 2
        self.assertEqual(self.grade(200)["errors"], [])
        self.assertIn("incomplete playback", self.grade()["errors"])

    def test_bad_sample_cannot_be_hidden_by_good_end(self):
        for key, value in [("underruns", 1), ("starves", 1), ("overflow", 1), ("min_lead_ms", 399),
                           ("max_loop_us", 190000), ("max_drift_ms", 2), ("largest_free", 999999),
                           ("lv_largest", 0)]:
            with self.subTest(key=key):
                old = self.rows[1][key]
                self.rows[1][key] = value
                self.assertTrue(self.grade()["errors"])
                self.rows[1][key] = old

    def test_sample_holes_and_partial_books(self):
        middle = self.rows.pop(1)
        self.assertIn("missing or disordered samples", self.grade()["errors"])
        self.rows[1] = middle
        self.assertIn("incomplete playback", self.grade()["errors"])
        with self.assertRaises(ValueError):
            no_choke.grade("", self.info, 100)

    def test_entirely_buffered_short_clip_cannot_prove_refill(self):
        for row in self.rows:
            row.update(min_lead_ms=0xffffffff, lead_samples=0)
        self.assertIn("insufficient refill measurements", self.grade()["errors"])
