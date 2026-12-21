"""Replay the release P8 service evidence, including its four-pull budget."""
import csv
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import audio_budget as ab

DATA = ROOT / "evidence/emulator/audio/p8"


class BackgroundPlaybackTests(unittest.TestCase):
    def capture(self, name):
        rows, header, skipped = ab.trace_check.load(DATA / (name + ".txt"))
        self.assertEqual((len(rows), header["merged"], header["lost"], skipped),
                         (header["count"], header["count"], 0, 0))
        tags = ab.records(rows)
        for key in ("RAUND", "RAERR", "RADEC", "RAHWERR", "RALOST", "RACHERR"):
            self.assertFalse(tags[key], (name, key))
        return rows, tags

    def test_manual_home_quiz_and_next_chapter(self):
        for name, attach_ms in (("live", 35303), ("rc31", 35304)):
            with self.subTest(name=name):
                self.check_home_replay(name, attach_ms)

    def check_home_replay(self, name, attach_ms):
        rows, tags = self.capture(name)
        self.assertEqual([a for a, _ in tags["LAUNCH"]], [0x1009D54E, 0x19E6E9F3, 0x1009D54E])
        self.assertEqual(len(tags["UNLOAD"]), 2)
        self.assertEqual(tags["RAKEYABI"], [(2, 16), (2, 16)])
        self.assertEqual(tags["P8OPEN"], [(0x1E7AC820, 1)])
        self.assertEqual(tags["RAPLAY"], [(1, 1)])
        self.assertFalse(tags["RAAUTO"] or tags["RASEEK"] or tags["RAJUMP"])
        self.assertEqual(len(tags["RAPRIME"]), 1)
        self.assertEqual(tags["P8ATTACH"], [(attach_ms, 1)])
        self.assertEqual(tags["RACHRDY"][-1][0], 1)
        self.assertEqual(tags["RAEND"], [(48692, 1073664)])
        self.assertEqual(tags["P8SAVE"][-1], (48692, 8))
        budget = ab.budget(rows)
        self.assertEqual(budget["errors"], [])
        self.assertEqual((budget["pulls_per_block"], budget["links"], budget["margin_us"]),
                         (4, 152, 174502))

        # Only the end of the last short descriptor may go empty.
        with (DATA / (name + ".csv")).open(newline="") as stream:
            events = list(csv.DictReader(stream))
        self.assertEqual(len(events), 308)
        first_ns = int(events[0]["guest_ns"])
        frame = 0
        for i in range(153):
            take, done = events[2*i:2*i+2]
            count = 14112 if i < 152 else 2304
            self.assertEqual((take["event"], int(take["frame"]), int(take["frames"])),
                             ("take", frame, count))
            self.assertEqual(int(take["guest_ns"]), first_ns + i * 320000000)
            frame += count
            self.assertEqual((done["event"], done["descriptor"], int(done["frame"])),
                             ("complete", take["descriptor"], frame))
        self.assertEqual([(e["event"], int(e["frame"])) for e in events[-2:]],
                         [("empty", 2147328), ("exit", 2147328)])

    def test_inline_open_has_insufficient_margin(self):
        inline, _ = self.capture("inline")
        split, _ = self.capture("split")
        self.assertEqual(ab.budget(inline)["margin_us"], -48483)
        self.assertTrue(ab.budget(inline)["errors"])
        self.assertEqual(ab.budget(split)["margin_us"], 21523)

    def test_cold_restore_requires_a_click(self):
        _, paused = self.capture("pause")
        self.assertEqual(paused["P8ATTACH"], [(18686, 1)])
        self.assertEqual(paused["P8SAVE"][-1], (22466, 3))
        self.assertEqual(paused["RAPAUS"][-1][0], 22466)
        rows, cold = self.capture("cold")
        self.assertEqual(cold["P8LOAD"], [paused["P8SAVE"][-1]])
        self.assertFalse(cold["P8ATTACH"])
        index = next(i for i, row in enumerate(rows) if row[0] == "RAKEYEV")
        before = ab.records(rows[:index])
        self.assertFalse(before["RAPLAY"] or before["RATICK"])
        self.assertEqual(before["RAPOS"], [(22466, 0)] * 4)
        self.assertEqual(cold["RAPOS"][-1], (26233, 1))

    def test_rate_handoff_and_local_fallback(self):
        _, speed = self.capture("speed")
        self.assertEqual(speed["RASPEED"], [(1000, 1), (2000, 1)])
        self.assertEqual(speed["P8LOCAL"], [(10086, 1)])
        self.assertEqual(speed["RAPAUS"][0][0], speed["RASTART"][0][0])
        self.assertEqual(speed["RAPOS"][-1][1], (200 << 16) | 1)
        for case, rate in (("missing", 1000), ("fast", 2000)):
            _, tags = self.capture(case)
            self.assertEqual(tags["RASPEED"], [(rate, 1)])
            self.assertFalse(tags["P8OPEN"] or tags["P8ATTACH"])
            self.assertEqual(bool(tags["SVCFAIL"]), case == "missing")
            self.assertEqual(tags["RAPULL"], [(7056, 3528)])
            ab.continuous_mixer(DATA / (case + ".csv"))
