#!/usr/bin/env python3
"""Unit tests for tools/trace_check.py (S4).

Run: python3 -m unittest tools/test_trace_check.py -v
"""
import io
import json
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stdout, redirect_stderr
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import trace_check as tc  # noqa: E402

DEVICE_TRACE = HERE.parent / "evidence" / "device" / "trace-20261220-launch-audio.txt"


def line(tag, v1, v2):
    return "%-8s 0x%08x 0x%08x" % (tag, v1 & 0xFFFFFFFF, v2 & 0xFFFFFFFF)


def play(positions, start=True, hwpos=True):
    out = []
    if start:
        out += [line("RAPLAY", 1, 1), line("RASTART", 0, 0)]
    if hwpos:
        out.append(line("RAHWPOS", 100, 7056))
    out += [line("RAPOS", p, 1) for p in positions]
    return out


def steady(n=12, step=1000, base=0):
    return [base + i * step for i in range(n)]


def run_cli(text_or_bytes, *args):
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "trace"
        if isinstance(text_or_bytes, bytes):
            p.write_bytes(text_or_bytes)
        else:
            p.write_text(text_or_bytes)
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = tc.main([str(p), *args])
        return code, out.getvalue() + err.getvalue()


def grade_lines(lines, **kw):
    entries, _, _ = tc.parse_text("\n".join(lines))
    return tc.grade(entries, **kw)


class DeviceSample(unittest.TestCase):
    def test_device_trace_passes_with_caveats(self):
        """The 2026-12-20 device excerpt passes A1 on cadence alone (1.013),
        but the grade is inconclusive (slow bound 0.92) and the steps are
        320 ms quantized. Underruns are UNKNOWN (no S3 markers yet)."""
        self.assertTrue(DEVICE_TRACE.is_file(), DEVICE_TRACE)
        code, out = run_cli(DEVICE_TRACE.read_text())
        self.assertEqual(code, 0, out)
        entries, _, _ = tc.load(DEVICE_TRACE)
        rep = tc.grade(entries)
        self.assertEqual(rep["status"], "pass")
        self.assertAlmostEqual(rep["speed"]["rate"], 1.013, places=3)
        self.assertFalse(rep["speed"]["conclusive"])
        self.assertEqual(rep["underruns"], "UNKNOWN")
        self.assertTrue(any("quantized-320" in w for w in rep["warnings"]))
        self.assertTrue(any("not conclusive" in w for w in rep["warnings"]))

    def test_device_trace_fails_strict(self):
        code, out = run_cli(DEVICE_TRACE.read_text(), "--strict-cadence")
        self.assertEqual(code, 1, out)
        code, out = run_cli(DEVICE_TRACE.read_text(), "--require-perf")
        self.assertEqual(code, 1, out)


class Parsing(unittest.TestCase):
    def test_header_and_junk_lines(self):
        text = "HBTR idx=40 count=300  (last 3 of 256, oldest first)\nnoise here\n\n" + line("RAPOS", 5, 1)
        entries, header, skipped = tc.parse_text(text)
        self.assertEqual(entries, [("RAPOS", 5, 1)])
        self.assertEqual(header, {"idx": 40, "count": 300})
        self.assertEqual(skipped, 1)

    def test_merged_header_from_emulator(self):
        body = "\n".join(play(steady()))
        code, out = run_cli("HBTR idx=71 count=327 merged=327 lost=0  (7 ring polls)\n" + body)
        self.assertEqual(code, 0, out)
        self.assertNotIn("wrapped", out)
        code, out = run_cli("HBTR idx=71 count=600 merged=500 lost=100  (7 ring polls)\n" + body)
        self.assertIn("missed 100", out)

    def test_stock_binary_tags_preserve_row_count(self):
        good = "583e930941b34208 0x00000018 0x00000000"
        bad = good.replace("58", "xx")
        entries, _, skipped = tc.parse_text(good + "\n" + bad)
        self.assertEqual(entries, [("583e930941b34208", 24, 0)])
        self.assertEqual(skipped, 1)

    def test_jsonl(self):
        text = "\n".join(json.dumps({"tag": "RAPOS", "v1": p, "v2": 1}) for p in steady())
        entries, _, _ = tc.parse_text(text)
        self.assertEqual(len(entries), 12)

    def test_raw_ring_wrapped(self):
        cap = tc.RING_SLOTS
        data = bytearray(tc.RING_BYTES)
        count = cap + 10                      # wrapped once
        idx = count % cap
        struct.pack_into("<IIII", data, 0, tc.TRACE_MAGIC, idx, count, 0)
        for seq in range(count):              # write entries in order, wrapping
            s = seq % cap
            struct.pack_into("<8sII", data, 16 + s * 16, b"RAPOS   ", seq * 1000, 1)
        entries, header = tc.decode_ring(bytes(data))
        self.assertEqual(len(entries), cap)
        self.assertEqual(entries[0][1], 10 * 1000)          # oldest kept
        self.assertEqual(entries[-1][1], (count - 1) * 1000)
        code, out = run_cli(bytes(data))
        self.assertIn("ring wrapped", out)

    def test_unreadable_and_empty(self):
        code, _ = run_cli("nothing useful\n")
        self.assertEqual(code, 2)
        code, _ = run_cli(b"\xff\xfe\x00garbage")
        self.assertEqual(code, 2)


class Speed(unittest.TestCase):
    def test_steady_pass(self):
        rep = grade_lines(play(steady()))
        self.assertEqual(rep["status"], "pass", rep["failures"])
        self.assertAlmostEqual(rep["speed"]["rate"], 1.0)

    def test_too_fast_fails(self):
        rep = grade_lines(play(steady(step=1200)))
        self.assertEqual(rep["status"], "fail")
        self.assertTrue(any("A1 speed" in f for f in rep["failures"]))

    def test_too_slow_fails(self):
        rep = grade_lines(play(steady(step=900)))
        self.assertEqual(rep["status"], "fail")

    def test_stall_repeated_pos_fails(self):
        pos = steady(6) + [5000] + steady(5, base=6000)   # 5000 repeats once
        rep = grade_lines(play(pos))
        self.assertEqual(rep["status"], "fail")
        self.assertEqual(len(rep["speed"]["stalls"]), 1)

    def test_backwards_fails(self):
        pos = steady(6) + [4000] + steady(6, base=5000)
        rep = grade_lines(play(pos))
        self.assertTrue(any("backwards" in f for f in rep["failures"]))

    def test_seek_resets_baseline(self):
        lines = play(steady(8)) + [line("RASEEK", 30000, 661500)] + [line("RAPOS", p, 1) for p in steady(8, base=30000)]
        rep = grade_lines(lines)
        self.assertEqual(rep["status"], "pass", rep["failures"])
        self.assertEqual(len(rep["speed"]["runs"]), 2)

    def test_pause_window_not_a_stall(self):
        lines = play(steady(8))
        lines += [line("RAPAUS", 7000, 1)] + [line("RAPOS", 7000, 0)] * 5
        lines += [line("RAPLAY", 1, 1), line("RARESUM", 7000, 0)]
        lines += [line("RAPOS", p, 1) for p in steady(8, base=7000)]
        rep = grade_lines(lines)
        self.assertEqual(rep["status"], "pass", rep["failures"])

    def test_jump_warns(self):
        pos = steady(6) + [9000] + steady(6, base=10000)
        rep = grade_lines(play(pos), tol=1.0)
        self.assertTrue(any("jump" in w for w in rep["warnings"]))

    def test_too_few_samples_is_nodata(self):
        code, out = run_cli("\n".join(play(steady(3))))
        self.assertEqual(code, 2, out)

    def test_stuck_at_zero_fails(self):
        # NanoEmu baseline: RASTART then RAPOS stuck at 0 (SFX path not modelled).
        code, out = run_cli("\n".join(play([0] * 12)))
        self.assertEqual(code, 1, out)
        self.assertIn("stall", out)

    def test_ratick_timestamped(self):
        lines = [line("RAPLAY", 1, 1), line("RASTART", 0, 0), line("RAHWPOS", 1, 7056)]
        t = 5000
        for i in range(10):
            t += 1080
            lines.append(line("RATICK", t, i * 1080))
        rep = grade_lines(lines)
        self.assertTrue(rep["speed"]["mode"].startswith("timestamped"))
        self.assertAlmostEqual(rep["speed"]["rate"], 1.0)
        self.assertEqual(rep["status"], "pass", rep["failures"])

    def test_tempo_in_wrapped_trace(self):
        for pct in (50, 100, 200):
            for tick in (True, False):
                lines = []
                for i in range(12):
                    pos = i * pct * 10
                    if tick:
                        lines.append(line("RATICK", 0xfffff000 + i * 1000, pos))
                    lines.append(line("RAPOS", pos, 1 | (pct << 16)))
                rep = grade_lines(lines)
                self.assertEqual(rep["status"], "pass", rep["failures"])
                self.assertEqual(rep["speed"]["rate"], pct / 100)
                self.assertFalse(rep["speed"]["jumps"])

    def test_queued_tempo_changes_and_stall(self):
        lines = []
        t = pos = 0
        for pct in (100, 50, 200):
            for i in range(9):
                t += 1000
                pos += 10 * pct if i else 750
                if i == 8:
                    lines.append(line("RATEMPO", 200 if pct == 50 else 50, pos + 200))
                lines += [line("RATICK", t, pos), line("RAPOS", pos, 1 | (pct << 16))]
        rep = grade_lines(lines)
        self.assertEqual(rep["status"], "pass", rep["failures"])
        self.assertEqual([run["rate"] for run in rep["speed"]["runs"]], [1, 0.5, 2])
        self.assertEqual(rep["speed"]["intervals"], 23)
        self.assertEqual(rep["speed"]["rate"], rep["speed"]["expected"])
        lines.append(line("RAPOS", pos, 1 | (50 << 16)))
        self.assertEqual(grade_lines(lines)["status"], "fail")

    def test_bad_rates_cannot_cancel_each_other(self):
        lines = []
        pos = 0
        for pct, step in ((50, 700), (200, 1800)):
            for _ in range(8):
                pos += step
                lines.append(line("RAPOS", pos, 1 | (pct << 16)))
        rep = grade_lines(lines, warmup=0)
        self.assertEqual(rep["speed"]["rate"], rep["speed"]["expected"])
        self.assertEqual(rep["status"], "fail")
        self.assertEqual(sum("A1 speed" in f for f in rep["failures"]), 2)
        bad = play(steady()) + [line("RAPOS", 12000, 1 | (150 << 16))]
        self.assertIn("invalid RAPOS speed", " ".join(grade_lines(bad)["failures"]))

    def test_ratick_sets_rate_over_slow_rapos_cadence(self):
        # Emulator: RAPOS lands every ~1060 ms (poll jitter), so the cadence
        # grade reads 1.06; sparse RATICK samples carry real time and win.
        lines = [line("RAPLAY", 1, 1), line("RASTART", 0, 0), line("RAHWPOS", 1, 7056)]
        t, pos = 5000, 0
        for i in range(60):
            t += 1060
            pos += 1060
            lines.append(line("RAPOS", pos, 1))
            if i % 5 == 0:
                lines.append(line("RATICK", t, pos))
        rep = grade_lines(lines)
        self.assertTrue(rep["speed"]["mode"].startswith("timestamped"), rep["speed"]["mode"])
        self.assertAlmostEqual(rep["speed"]["rate"], 1.0)
        self.assertEqual(rep["status"], "pass", rep["failures"])

    def test_few_ratick_falls_back_to_cadence(self):
        lines = play(steady(10))
        lines[3:3] = [line("RATICK", 1000, 0)]
        lines.append(line("RATICK", 6000, 5000))
        rep = grade_lines(lines)
        self.assertTrue(rep["speed"]["mode"].startswith("cadence"), rep["speed"]["mode"])
        self.assertEqual(rep["status"], "pass", rep["failures"])

    def test_ratick_still_catches_rapos_stall(self):
        lines = [line("RAPLAY", 1, 1), line("RASTART", 0, 0), line("RAHWPOS", 1, 7056)]
        t, pos = 5000, 0
        for i in range(40):
            t += 1000
            if i != 20:
                pos += 1000
            lines.append(line("RAPOS", pos, 1))
            if i % 5 == 0:
                lines.append(line("RATICK", t, pos))
        rep = grade_lines(lines, tol=0.2)
        self.assertTrue(rep["speed"]["mode"].startswith("timestamped"))
        self.assertEqual(len(rep["speed"]["stalls"]), 1)
        self.assertEqual(rep["status"], "fail")


class Errors(unittest.TestCase):
    def test_raerr_fails(self):
        rep = grade_lines(play(steady()) + [line("RAERR", 3, 7)])
        self.assertEqual(rep["status"], "fail")

    def test_rahwerr_once_warns_repeat_fails(self):
        rep = grade_lines(play(steady()) + [line("RAHWERR", 44100, 2)])
        self.assertEqual(rep["status"], "pass")
        self.assertTrue(any("RAHWERR" in w for w in rep["warnings"]))
        rep = grade_lines(play(steady()) + [line("RAHWERR", 44100, 2)] * 2)
        self.assertEqual(rep["status"], "fail")

    def test_radec_repeat_fails(self):
        rep = grade_lines(play(steady()) + [line("RADEC", 4, 2)])
        self.assertEqual(rep["status"], "pass")
        rep = grade_lines(play(steady()) + [line("RADEC", 4, 2), line("RADEC", 5, 2)])
        self.assertEqual(rep["status"], "fail")

    def test_missing_hwpos(self):
        rep = grade_lines(play(steady(), hwpos=False))
        self.assertEqual(rep["status"], "pass")
        rep = grade_lines(play(steady(), hwpos=False), require_hwpos=True)
        self.assertEqual(rep["status"], "fail")


class Perf(unittest.TestCase):
    def test_raund_fails(self):
        rep = grade_lines(play(steady()) + [line("RAUND", 1, (200 << 16) | 4)])
        self.assertEqual(rep["status"], "fail")
        self.assertEqual(rep["underruns"], 1)

    def test_raund_zero_passes(self):
        rep = grade_lines(play(steady()) + [line("RAUND", 0, 0)], require_perf=True)
        self.assertEqual(rep["status"], "pass", rep["failures"])

    def test_frames_and_word_underline(self):
        lines = play(steady())
        lines += [line("RAUI", 9000, 4000), line("RACAD", 150, 5000000),
                  line("RAUI", 12000, 4200), line("RACAD", 140, 5000000),
                  line("RAWORD", 10, (800 << 16) | 300), line("RAWORD", 25, (900 << 16) | 350)]
        rep = grade_lines(lines)
        self.assertEqual(rep["status"], "pass", rep["failures"])
        self.assertEqual(rep["frames"]["fps_min"], 28.0)
        self.assertEqual(rep["frames"]["fps_mean"], 29.0)
        self.assertEqual(rep["frames"]["worst_frame_us"], 12000)
        self.assertEqual(rep["words"], {"samples": 2, "moves": 25, "worst_move_us": 900, "mean_move_us": 350})
        self.assertIn("RAWORD (2): 25 underline moves, worst 900 us", tc.format_report(rep))
        # A move over the budget fails (the gate runs with the default).
        rep = grade_lines(play(steady()) + [line("RAWORD", 3, (2500 << 16) | 900)])
        self.assertEqual(rep["status"], "fail")
        self.assertIn("RAWORD", rep["failures"][0])
        rep = grade_lines(play(steady()) + [line("RAWORD", 3, (2500 << 16) | 900)], max_word_us=3000)
        self.assertEqual(rep["status"], "pass", rep["failures"])

    def test_raperf_and_raseg_worst(self):
        lines = play(steady())
        lines += [line("RAPERF", (45 << 16) | 33, (12 << 16) | 700),
                  line("RAPERF", (210 << 16) | 35, (40 << 16) | 410),
                  line("RASEG", (2 << 24) | 1, (9 << 16) | 16),
                  line("RASEG", (0 << 24) | 2, (85 << 16) | 196)]
        rep = grade_lines(lines, require_perf=True)
        self.assertEqual(rep["status"], "pass", rep["failures"])
        self.assertEqual(rep["underruns"], 0)
        self.assertEqual(rep["raperf"]["worst_max_loop_ms"], 210)
        self.assertEqual(rep["raperf"]["worst_max_tick_ms"], 4.0)     # 40 x 0.1 ms
        self.assertEqual(rep["raperf"]["worst_min_lead_ms"], 410)
        self.assertEqual(rep["raseg"]["worst_call_ms"], 8.5)           # 85 x 0.1 ms
        self.assertEqual(rep["raseg"]["worst_total_ms"], 196)
        self.assertEqual(rep["raseg"]["worst_seg"], 2)
        self.assertTrue(any("blocking segment read" in w for w in rep["warnings"]))
        rep = grade_lines(lines, max_loop_ms=200)
        self.assertEqual(rep["status"], "fail")
        rep = grade_lines(lines, min_lead_ms=500)
        self.assertEqual(rep["status"], "fail")


def clamp16(v):
    return 0xFFFF if v > 0xFFFF else v


# Packers that mirror app/ra_audio.c exactly (perf_account, seg_trace,
# und_check), so a unit mismatch between app and checker shows up here.
def pack_raperf(max_loop_us, avg_us, max_tick_us, min_lead_ms):
    return ((clamp16(max_loop_us // 1000) << 16) | clamp16(avg_us // 1000),
            (clamp16(max_tick_us // 100) << 16) | clamp16(min_lead_ms))


def pack_raseg(kind, seg, max_us, sum_us):
    return ((kind << 24) | (seg & 0xFFFFFF),
            (clamp16(max_us // 100) << 16) | clamp16(sum_us // 1000))


def pack_raund(underruns, starves, pos_s):
    return underruns, (clamp16(starves) << 16) | clamp16(pos_s)


class PackingMatchesApp(unittest.TestCase):
    def test_raperf_units(self):
        v1, v2 = pack_raperf(33_400, 33_100, 25_500, 640)     # tick 25.5 ms -> 255
        self.assertEqual(v2 >> 16, 255)
        p = tc.unpack_raperf(v1, v2)
        self.assertEqual(p["max_loop_ms"], 33)
        self.assertEqual(p["avg_loop_ms"], 33)
        self.assertAlmostEqual(p["max_tick_ms"], 25.5)
        self.assertEqual(p["min_lead_ms"], 640)

    def test_raseg_units(self):
        v1, v2 = pack_raseg(3, 7, 40_000, 575_400)            # 40.0 ms call, 575 ms total
        s = tc.unpack_raseg(v1, v2)
        self.assertEqual((s["kind"], s["seg"]), (3, 7))
        self.assertAlmostEqual(s["max_call_ms"], 40.0)
        self.assertEqual(s["total_ms"], 575)
        self.assertNotIn("kb", s)

    def test_raseg_new_kinds(self):
        self.assertEqual(tc.RASEG_KINDS[4], "prefetch-fail")
        self.assertEqual(tc.RASEG_KINDS[5], "prefetch-off")
        # kind 5: v2 is the heap's largest block, not timings
        s = tc.unpack_raseg(5 << 24, 700 * 1024)
        self.assertIsNone(s["max_call_ms"])
        self.assertEqual(s["heap_largest"], 700 * 1024)
        lines = play(steady()) + [line("RASEG", 5 << 24, 700 * 1024),
                                  line("RASEG", *pack_raseg(4, 1, 15_000, 15_000)),
                                  line("RASEG", *pack_raseg(1, 0, 116_300, 116_300))]
        rep = grade_lines(lines)
        self.assertEqual(rep["raseg"]["by_kind"], {"prefetch-off": 1, "prefetch-fail": 1, "sync-seek": 1})
        self.assertAlmostEqual(rep["raseg"]["worst_call_ms"], 116.3)
        self.assertEqual(rep["raseg"]["prefetch_off_heap_largest"], 700 * 1024)
        self.assertTrue(any("prefetch off" in w for w in rep["warnings"]))
        code, out = run_cli("\n".join(lines))
        self.assertIn("slowest OS call 116.3 ms", out)

    def test_report_prints_tenths(self):
        lines = play(steady()) + [line("RAPERF", *pack_raperf(33_000, 33_000, 25_500, 500))]
        code, out = run_cli("\n".join(lines))
        self.assertEqual(code, 0, out)
        self.assertIn("worst tick 25.5 ms", out)


class Starves(unittest.TestCase):
    def test_starve_only_raund_fails(self):
        """und_check logs RAUND when only starves rise (v1 = 0): must not pass."""
        lines = play(steady()) + [line("RAUND", *pack_raund(0, 1, 16))]
        rep = grade_lines(lines)
        self.assertEqual(rep["underruns"], 0)
        self.assertEqual(rep["starves"], 1)
        self.assertEqual(rep["status"], "fail")
        self.assertTrue(any("starve" in f for f in rep["failures"]))
        code, out = run_cli("\n".join(lines))
        self.assertEqual(code, 1, out)
        self.assertIn("underruns: 0  starves: 1", out)

    def test_both_counts_reported(self):
        lines = play(steady()) + [line("RAUND", *pack_raund(2, 0, 4)), line("RAUND", *pack_raund(3, 1, 9))]
        rep = grade_lines(lines)
        self.assertEqual((rep["underruns"], rep["starves"]), (3, 1))
        self.assertEqual(rep["status"], "fail")


class Cli(unittest.TestCase):
    def test_json_output(self):
        code, out = run_cli("\n".join(play(steady())), "--json")
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(out)["status"], "pass")


if __name__ == "__main__":
    unittest.main()
