"""Check the real fixed-clock run, then corrupt one signal at a time."""
import gzip
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import audio_budget as ab


def fixture(stem):
    path = ROOT / "evidence/emulator/audio" / (stem + ".txt")
    rows, _, skipped = ab.trace_check.load(path)
    assert not skipped
    return rows


class BudgetTests(unittest.TestCase):
    def test_dark_display_needs_the_power_service(self):
        root = ROOT / "evidence/emulator/audio/sleep"
        for name, frames in (("nobghome", 5941152), ("nolocaldark", 3288096)):
            with self.subTest(control=name):
                with self.assertRaisesRegex(ValueError, f"unexpected mixer empty .*frame {frames}"):
                    ab.continuous_mixer(root / (name + ".csv.gz"))
        for name, frames in (("pinhome", 6978078), ("pinlocaldark", 6978474),
                             ("pinfore", 6978079), ("pinlocal", 6978475),
                             ("crossdark", 6977460), ("crosslocal", 6977901),
                             ("keeplog", 6977901)):
            with self.subTest(capture=name):
                rows, header, skipped = ab.load_trace(root / (name + ".txt.gz"))
                self.assertEqual((header["lost"], skipped), (0, 0))
                self.assertEqual(ab.continuous_mixer(root / (name + ".csv.gz")),
                                 dict(completed_blocks=494, frames=frames, events=990))
                tags = ab.records(rows)
                self.assertTrue(tags["BGPOWER"][0][1] & 8)
                if name.startswith("cross"):
                    self.assertEqual(tags["RAOPEN"][0][1], 1230000)
                    self.assertEqual([ch for ch, _ in tags["RACHMISS"]], [1])
                if name in ("pinlocaldark", "crossdark", "crosslocal"):
                    # Complete PCM does not restore absent timing records.
                    self.assertEqual(tags["RALOST"], [(88, 0)])
                    self.assertIn("RALOST", ab.budget(rows)["errors"])
                if name == "keeplog":
                    self.assertFalse(tags["RALOST"])
                    budget = ab.budget(rows)
                    self.assertEqual(budget["errors"], [])
                    self.assertEqual((budget["links"], budget["margin_us"]), (488, 132547))

    def test_home_uses_the_copied_map_after_app_unload(self):
        rows = fixture("g4/home")
        tags = ab.records(rows)
        self.assertEqual(tags["BGCUES"], [(tags["P8OPEN"][0][0], 9)])
        self.assertEqual(tags["P8CUES"], [(9, 9096)])
        self.assertEqual(tags["P8ATTACH"], [(9614, 1)])
        self.assertEqual([t for t, _, _ in rows if t in ("RAKEYEV", "UNLOAD", "BGKEY", "LAUNCH")],
                         ["LAUNCH", "RAKEYEV", "UNLOAD"] + ["BGKEY"] * 6 + ["LAUNCH"])
        self.assertEqual([code for code, _ in tags["BGKEY"]], [1, 2, 3, 1, 2, 3])
        self.assertEqual(tags["BGRESULT"], [(4641, 0), (7488, 0), (0, 0),
                                            (0, 1), (7488, 1), (7488, 1)])
        self.assertEqual([ms for ms, _ in tags["RAJUMP"]], [7488, 7488])
        events = ab.read_events(ROOT / "evidence/emulator/audio/g4/home.csv")
        self.assertEqual([e for e in events if e[0] not in ("take", "complete")],
                         [("replace", 204782), ("replace", 531268), ("replace", 676700),
                          ("exit", 985533)])

    def test_side_key_replays_with_pause_and_restart(self):
        root = ROOT / "evidence/emulator/audio/g4"
        for suffix, final, frames in (("", 3, 1215371), ("-local", 2, 1215506)):
            for build in ("rc31", "notice"):
                name = build + suffix
                with self.subTest(capture=name):
                    tags = ab.records(fixture("g4/" + name))
                    self.assertEqual([code for code, _ in tags["RAKEYEV"]],
                                     [1, 2, 3, 2, 3, 1, 2, 3, 1, 3])
                    self.assertEqual(tags["RAPHK"], [(0x1009d54e, i) for i in range(1, 11)])
                    self.assertEqual(tags["RAPHKAPP"],
                                     list(enumerate([1, 2, 3, 2, 3, 0, 2, 3, 1, 3], 1)))
                    self.assertEqual(tags["RAKNAV"], [(1, 7488), (2, 0), (1, 7488),
                                                     (3, 7488), (1, 11728), (2, 7488),
                                                     (final, 7488)])
                    if build == "notice":
                        source = dict(tags["RAKFROM"])
                        self.assertEqual(list(source), [2, 3, 4, 5, 7, 8, 10])
                        self.assertLessEqual(source[3] - 7488, 2000)
                        self.assertGreater(source[5] - 7488, 2000)
                        self.assertEqual(source[8], 11728)
                    # The two held seeks must not re-arm the mixer.
                    self.assertEqual([ms for ms, _ in tags["RAJUMP"]], [7488, 0, 7488, 7488, 7488])
                    self.assertEqual(len(tags["RAHAND"]), 5)
                    self.assertTrue(all(0 < cost < left for left, cost in tags["RAHAND"]))
                    self.assertEqual(len(tags["RAPAUS"]), 1)
                    for tag in ("RAUND", "RAKDROP", "RAERR", "RAHWERR", "RALOST"):
                        self.assertFalse(tags[tag])
                    events = ab.read_events(root / (name + ".csv"))
                    self.assertEqual(events[-1], ("exit", frames))
                    self.assertEqual([k for k, _ in events if k not in ("take", "complete")],
                                     ["replace"] * 6 + ["exit"])
                    for i, (event, frame) in enumerate(events):
                        if event == "replace":
                            self.assertEqual(events[i + 1], ("take", frame))

    def test_hidden_chapter_relayout_during_font_change(self):
        base = "library/gear/"
        control = ab.records(fixture(base + "rc31-double"))
        self.assertEqual([ch for ch, _ in control["RACHMISS"]], [1])
        for rate, margin in (("half", 450157), ("normal", 474744), ("double", 433979)):
            with self.subTest(rate=rate):
                rows = fixture(base + "sliced-" + rate)
                by = ab.records(rows)
                self.assertEqual([k & 255 for k, saved in by["RASET"] if saved],
                                 [17, 1, 17, 1, 17, 1, 6, 17])
                self.assertEqual(by["RACHWAIT"], [(1, 28529)] if rate == "double" else [])
                self.assertEqual([ch for ch, _ in by["RACHHIT"]], [1])
                self.assertFalse(by["RACHMISS"] or by["RACHERR"] or by["RAUND"])
                self.assertEqual(by["RAOPEN"][-1], (0, 0x80000000))
                self.assertEqual(by["RAEND"], [(48692, 1073664)])
                if rate == "double":
                    sequence = [k for k, _, _ in rows if k in
                                ("RACHWAIT", "RACHRDY", "RACHHIT", "RAOPEN", "RAEND")]
                    self.assertEqual(sequence[-5:], ["RACHWAIT", "RACHRDY", "RACHHIT",
                                                     "RAOPEN", "RAEND"])
                report = ab.budget(rows)
                self.assertEqual(report["errors"], [])
                self.assertEqual(report["margin_us"], margin)

    def test_two_hour_figure_replay(self):
        root = ROOT / "evidence/emulator/audio/g7"
        rows, header, skipped = ab.load_trace(root / "after.txt.gz")
        self.assertEqual((len(rows), header["lost"], skipped), (31158, 0, 0))
        result = ab.soak(rows, root / "after.csv.gz")
        self.assertEqual(result["errors"], [])
        self.assertEqual((result["reports"], result["sampled_ms"]), (243, 7309756))
        self.assertEqual((result["low"], result["high"]), (4194304, 4194304))
        self.assertEqual((result["total_low"], result["total_high"]), (6683964, 6684228))
        self.assertEqual(result["mixer"], dict(completed_blocks=22898, frames=323147000, events=45798))
        budget = ab.budget(rows)
        self.assertEqual(budget["errors"], [])
        self.assertEqual((budget["margin_us"], budget["max_ui_us"]), (445483, 50740))
        # The physical ring only retains the tail. Its cumulative readings
        # must still cover the same session past the 32-bit us clock wrap.
        self.assertEqual(ab.heap(rows[-256:])["errors"], [])
        power = ab.power(rows[-256:])
        self.assertEqual(power["errors"], [])
        self.assertEqual((power["passes"], power["worker_busy_ms"]), (161671, 208646))

    def test_two_hour_double_speed_figure_replay(self):
        root = ROOT / "evidence/emulator/audio/g7"
        rows, header, skipped = ab.load_trace(root / "double.txt.gz")
        self.assertEqual((len(rows), header["lost"], skipped), (31337, 0, 0))
        tags = ab.records(rows)
        self.assertEqual(tags["RASPEED"], [(2000, 1)])
        self.assertEqual([ch for ch, _ in tags["RACHHIT"]], list(range(1, 12)))
        self.assertEqual(len(tags["RASEG"]), 439)
        start, stop = tags["RATICK"][0], tags["RATICK"][-1]
        self.assertGreaterEqual(stop[0] - start[0], 7200000)
        self.assertGreaterEqual(stop[1] - start[1], 14400000)
        result = ab.soak(rows, root / "double.csv.gz")
        self.assertEqual(result["errors"], [])
        self.assertEqual((result["reports"], result["sampled_ms"]), (244, 7317696))
        self.assertEqual((result["low"], result["high"]), (4194304, 4194304))
        self.assertEqual((result["total_low"], result["total_high"]), (6679196, 6679492))
        self.assertEqual(result["total_last"], result["total_first"])
        self.assertEqual(result["mixer"], dict(completed_blocks=22898, frames=323144727, events=45798))
        budget = ab.budget(rows)
        self.assertEqual(budget["errors"], [])
        self.assertEqual((budget["margin_us"], budget["max_ui_us"]), (420670, 67336))
        self.assertEqual(ab.heap(rows[-256:])["errors"], [])
        power = ab.power(rows[-256:])
        self.assertEqual(power["errors"], [])
        self.assertEqual((power["passes"], power["worker_busy_ms"]), (328212, 776740))

    def test_long_heap_can_pass_during_audio_gaps(self):
        root = ROOT / "evidence/emulator/audio/g7"
        rows, header, skipped = ab.load_trace(root / "before.txt.gz")
        self.assertEqual((len(rows), header["lost"], skipped), (30297, 0, 0))
        result = ab.heap(rows)
        self.assertEqual(result["errors"], [])
        self.assertEqual((result["reports"], result["sampled_ms"]), (243, 7307206))
        errors = ab.soak(rows, root / "before.csv.gz")["errors"]
        self.assertIn("unexpected mixer empty at line 30526, frame 215377344", errors)
        self.assertIn("need one uninterrupted playback session", errors)

    def test_archived_trace_has_to_finish_decompressing(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "trace.txt"
            path.write_bytes(b"RAHEAP 0x00400000 0x00400000\n")
            archive = path.with_suffix(".txt.gz")
            archive.write_bytes(gzip.compress(path.read_bytes()))
            self.assertEqual(ab.load_trace(path), ab.load_trace(archive))
            archive.write_bytes(archive.read_bytes()[:-4])
            with self.assertRaises(EOFError):
                ab.load_trace(archive)

    def test_merged_count_mismatch_even_when_zero_lost(self):
        source = ROOT / "evidence/emulator/audio/g7/after.txt.gz"
        lines = gzip.decompress(source.read_bytes()).splitlines(keepends=True)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "trace.txt.gz"
            wrong_header = lines[0].replace(b"count=31158", b"count=31159")
            for data in (lines[:3] + lines[4:], [wrong_header] + lines[1:]):
                path.write_bytes(gzip.compress(b"".join(data), compresslevel=1))
                result = subprocess.run([sys.executable, ab.__file__, "--heap", path],
                                        capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 1)
                self.assertIn("unreadable or lost trace rows", json.loads(result.stdout)["errors"])

    def test_release_power_after_ring_wrap(self):
        rows = fixture("g8/release")
        for captured in (rows, rows[-256:]):
            report = ab.power(captured)
            self.assertEqual(report["errors"], [])
            self.assertEqual(report["last"], dict(mv=4189, level=15, charger=4))
            self.assertEqual((report["worker_busy_ms"], report["passes"]), (2939, 2240))
            self.assertEqual(report["worker_occupancy_pct"], 2.923)

    def test_scripted_pmu_drain_survives_wrap(self):
        rows = fixture("g8/battery")
        self.assertEqual([w >> 16 for _, w in ab.records(rows)["RABATT"]],
                         [4087, 4071, 4048, 4032])
        for captured in (rows, rows[-256:]):
            report = ab.power(captured)
            self.assertEqual(report["errors"], [])
            self.assertEqual(report["first"], dict(mv=4087, level=14, charger=1))
            self.assertEqual(report["last"], dict(mv=4032, level=13, charger=1))
            self.assertEqual((report["worker_busy_ms"], report["passes"]), (2936, 2240))

    def test_mixer_requires_every_block_and_a_valid_tail(self):
        path = ROOT / "evidence/emulator/audio/g7/pilot.csv"
        self.assertEqual(ab.continuous_mixer(path),
                         dict(completed_blocks=352, frames=4976775, events=706))
        short = ab.soak(fixture("g7/pilot"), path)
        self.assertIn("less than two hours of mixer output", short["errors"])
        rows = path.read_text().splitlines(keepends=True)
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "events.csv"
            for damaged in (rows[:-1], rows + [rows[1]], rows[:1] + rows[3:],
                            rows[:5] + rows[7:], rows[:3] + [rows[3].replace("take", "gap")] + rows[4:],
                            rows[:2] + [rows[2].replace("0x0946afb0", "0x01")] + rows[3:],
                            rows[:1] + [rows[1].replace("14112", "1")] + rows[2:],
                            rows[:-1] + [rows[-1].replace("4976775", "4976774")]):
                bad.write_text("".join(damaged))
                with self.assertRaises(ValueError):
                    ab.continuous_mixer(bad)

    def test_power(self):
        start = 4100 << 16 | 14 << 8
        end = 3970 << 16 | 11 << 8 | 5
        early = [("RAHSPAN", 10000, 10000), ("RABATT", start, start), ("RACUM", 400, 180)]
        late = [("RAHSPAN", 40000, 39999), ("RABATT", start, end), ("RACUM", 1700, 720)]
        result = ab.power(early + [("RAOPEN", 0, 0x80000000)] + late)
        self.assertEqual(result["errors"], [])
        self.assertEqual(result["last"], dict(mv=3970, level=11, charger=5))
        self.assertEqual(result["charger_states"], [0, 5])
        self.assertEqual((result["worker_occupancy_pct"], result["passes_per_s"]), (4.25, 18))
        self.assertEqual(ab.power(early[1:] + late), ab.power(late))
        self.assertEqual(ab.power(early + [("RAOPEN", 1, 0)] + late), ab.power(late))
        for broken in (late[:-1], late[::-1], early, [("RAHSPAN", 40000, 1)] + late[1:],
                       [late[0], ("RABATT", start, 0), late[2]],
                       [late[0], ("RABATT", end, end), late[2]],
                       late[:2] + [("RACUM", 399, 720)], late[:2] + [("RACUM", 50000, 720)],
                       late[:2] + [("RACUM", 1700, 180)]):
            with self.subTest(broken=broken):
                self.assertTrue(ab.power(early + broken)["errors"])

    def test_service_battery_trace_retains_both_endpoints(self):
        path = ROOT / "evidence/emulator/audio/g8/service-battery.txt"
        rows, header, skipped = ab.load_trace(path)
        self.assertEqual((len(rows), header["lost"], skipped), (1019, 0, 0))
        for capture, count in ((rows, 6), (rows[-256:], 2)):
            self.assertEqual(ab.power(capture), dict(
                errors=[], source="p8_foreground", reports=count, wall_ms=150781,
                first=dict(mv=4087, level=14, charger=1),
                last=dict(mv=4005, level=13, charger=1), charger_states=[1]))

    def test_background_service_battery_is_a_foreground_interval(self):
        first = 4100 << 16 | 14 << 8
        last = 4000 << 16 | 12 << 8 | 1
        initial = [("P8BTIME", 0xfffffff0, 0), ("P8BATT", first, first)]
        final = [("P8BTIME", 0xfffffff0, 60000), ("P8BATT", first, last)]
        trace = initial + [("RAHSPAN", 40000, 39555), ("RAOPEN", 0, 0x80000000)] + final
        result = ab.power(trace)
        self.assertEqual(result, dict(errors=[], source="p8_foreground", reports=2,
                                      wall_ms=60000, charger_states=[0, 1],
                                      first=dict(mv=4100, level=14, charger=0),
                                      last=dict(mv=4000, level=12, charger=1)))
        # A wrapped ring can start inside an old pair. The last pair is self-contained.
        self.assertEqual(ab.power(trace[1:]), dict(result, reports=1))
        for reset in ("P8ATTACH", "P8LOCAL", "RAOPEN"):
            self.assertTrue(ab.power(trace + [(reset, 120, 1)])["errors"])
        self.assertTrue(ab.power(trace + initial)["errors"])
        self.assertEqual(ab.power(trace + initial + final), result)
        local = [("RAHSPAN", 10000, 10000), ("RABATT", first, first), ("RACUM", 400, 180)]
        self.assertEqual(ab.power(trace + [("P8LOCAL", 60000, 1)] + local), ab.power(local))
        for bad in (initial, final[:1], initial + final[::-1], trace + final,
                    initial + [("P8BTIME", 42, 60), final[1]], final + local,
                    initial + [final[0], ("P8BATT", first, 0)],
                    initial + [final[0], ("P8BATT", last, last)],
                    [("P8BTIME", 0, 60000), ("P8BATT", first, 3800 << 16 | 16 << 8)]):
            with self.subTest(bad=bad):
                self.assertTrue(ab.power(bad)["errors"])

    def test_guest(self):
        r = ab.budget(fixture("refill"))
        self.assertEqual([], r["errors"])
        self.assertEqual((484000, 405365, 78635, 290788),
                         (r["min_lead_us"], r["reserve_us"], r["margin_us"],
                          r["startup_margin_us"]))
        self.assertEqual((1868, 1868, 1061),
                         (r["frames"], r["vfp_frames"], r["max_decode_us"]))

    def test_power_transition_pull_geometry(self):
        old = ab.budget(fixture("keysdark"))
        self.assertEqual((4, -407360), (old["pulls_per_block"], old["margin_us"]))
        rows = fixture("sl2cap")
        r = ab.budget(rows)
        self.assertEqual([], r["errors"])
        self.assertEqual((2, 77440, -378560, 152), (
            r["pulls_per_block"], r["margin_us"], r["four_interval_margin_us"], r["links"]))
        without = [row for row in rows if row[0] != "RAPULL"]
        self.assertEqual(-378560, ab.budget(without)["margin_us"])
        for bad in [(7056, 0), (1, 1), (7056, 7056), (7056, 1764)]:
            self.assertIn("unknown or inconsistent PCM pull size",
                          ab.budget(rows + [("RAPULL", *bad)])["errors"])

    def test_confirmed_links_and_whole_prefetch_step(self):
        rows = fixture("feed-clean")
        r = ab.budget(rows)
        self.assertEqual([], r["errors"])
        self.assertEqual((292018, 152, 4255, 158213),
                         (r["min_next_us"], r["links"], r["max_prefetch_step_us"],
                          r["margin_us"]))
        for row in [("RAFEED", 1234, 65537), ("RAREAD", 1, 2)]:
            self.assertTrue(ab.budget(rows + [row])["errors"])
        before, late, after = [ab.budget(fixture("feed-" + name))
                               for name in ("before", "late", "recovery")]
        self.assertEqual((57006, 291020), (before["min_next_us"], after["min_next_us"]))
        self.assertIn("output underrun or starvation", late["errors"])
        self.assertEqual(["sampled lead does not cover four ticks and the extra reserve"],
                         after["errors"])

    def test_repeated_storage_fault_would_exceed_reserve(self):
        r = ab.budget(fixture("refill-fault"))
        self.assertLess(r["margin_us"], 0)
        self.assertEqual(425300, r["max_prefetch_call_bound_us"])

    def test_active_seek_handoff_and_voice_events(self):
        for name, count in (("seek-staged", 6), ("seek-scale", 8), ("seek-old", 6)):
            rows = fixture(name)
            events = ab.read_events(ROOT / "evidence/emulator/audio" / (name + ".csv"))
            result = ab.seeks(rows, events)
            self.assertEqual(count, result["jumps"])
            if name == "seek-old":
                self.assertIn("internal empty", result["errors"])
                self.assertIn("handoff exceeded sounding block", result["errors"])
            else:
                self.assertEqual([], result["errors"])
                self.assertEqual(count, result["replacements"])
                self.assertGreater(result["min_handoff_margin_us"], 0)
                self.assertTrue(ab.seeks(rows, events[:-1])["errors"])
                corrupt = [(k, n+1 if k == "replace" else n) for k, n in events]
                self.assertTrue(ab.seeks(rows, corrupt)["errors"])

    def test_prior_guest_has_no_first_link_time(self):
        rows = fixture("chapter")
        self.assertIn("missing RAPRIME", ab.budget(rows)["errors"])
        self.assertEqual([], ab.budget(rows, steady_only=True)["errors"])

    def test_fail_closed(self):
        rows = fixture("refill")
        for tag, a, b in [
            ("RAPRIME", 320000, 320000), ("RAPERF", 0xffff0001, 0xffff0001),
            ("RASEG", 3 << 24, 0), ("RASEG", 2 << 24, 0xffff0000),
            ("RAUND", 0, 65536), ("RAUND", 1, 0), ("RADEC", 0, 2),
            ("RATHREAD", 0, 0), ("RABUSY", 10, 0), ("RAMP3", 0, 1),
            ("RACHERR", 1, 0), ("RALOST", 1, 0), ("RAHWERR", 0, 0),
        ]:
            with self.subTest(tag=tag, a=a):
                self.assertTrue(ab.budget(rows + [(tag, a, b)])["errors"])
        for tag in ("RAHWPOS", "RAFLUSH", "RADRAW", "RATICK", "RASEG", "RABUSY"):
            with self.subTest(missing=tag):
                self.assertTrue(ab.budget([r for r in rows if r[0] != tag])["errors"])

    def test_heap_requires_long_complete_flat_series(self):
        good = [("RAHEAP", 123, 123), ("RAHEXT", 123, 123),
                ("RAHFREE", 234, 225), ("RAHSPAN", 7210001, 7210000)]
        self.assertEqual([], ab.heap(good)["errors"])
        for rows in (good[:-1], good + [("RAOPEN", 0, 0)],
                     good + [("RAHEAP", 123, 123)], fixture("refill"),
                     good + [("RAHEXT", 122, 123)], good + [("RAHFREE", 100, 123)],
                     good + [("RAHSPAN", 7900000, 7209999)],
                     good + [("RAHSPAN", 1, 7210000)]):
            self.assertTrue(ab.heap(rows)["errors"])

    def test_heap_keeps_earlier_extrema_through_library_return(self):
        early = [("RAHEAP", 123, 123), ("RAHEXT", 111, 123),
                 ("RAHFREE", 234, 234), ("RAHSPAN", 10000, 10000)]
        late = [("RAHEAP", 123, 123), ("RAHEXT", 123, 123),
                ("RAHFREE", 234, 225), ("RAHSPAN", 7210001, 7210000)]
        damaged = ab.heap(early + [("RAOPEN", 0, 0x80000000)] + late)
        self.assertTrue(damaged["errors"])
        self.assertEqual((damaged["reports"], damaged["low"]), (2, 111))
        # Only a new playback session can establish a fresh baseline.
        self.assertEqual(ab.heap(early + [("RAOPEN", 1, 0)] + late), ab.heap(late))
        self.assertEqual(ab.heap(early[1:] + late), ab.heap(late))
        early[1] = ("RAHEXT", 123, 123)
        early[2] = ("RAHFREE", 234, 202)
        flat = ab.heap(early + late)
        self.assertEqual(flat["errors"], [])
        self.assertEqual((flat["total_low"], flat["total_high"], flat["total_last"]),
                         (202, 234, 225))
        for altered in (early[:-1], early[:1] + early[2:3] + early[1:2] + early[3:],
                        early[:2] + [("RAHFREE", 242, 234)] + early[3:],
                        early[:3] + [("RAHSPAN", 10000, 10001)], late):
            with self.subTest(altered=altered):
                self.assertTrue(ab.heap(altered + late)["errors"])
