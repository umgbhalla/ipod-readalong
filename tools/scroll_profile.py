#!/usr/bin/env python3
"""F12 NanoEmu profile. Count actual LCD translations, not UI callbacks.

Use --capture with a NANO7_LCD_AUDIT guest before removing the PPM files.
Each row in windows.json is [case, start_us, stop_us], in replay time.
Give repeated gestures the same case name. Include the entire coast and
settle. A no-touch window can contain several distinct follow glides.
Use --release for a second run with the production ZIP. It verifies the
same LCD and audio gates without inventing missing profiling counters.
"""
import argparse
import json
import operator
import re
from collections import defaultdict
from pathlib import Path
from statistics import median

import scroll_check
import trace_check
import transition_lcd


def outlines(rows):
    """Match a moving line across a simultaneous change of sentence tint.

    The word and sentence colours can change every RGB row on the
    display. Preserve the direction of each antialiased edge in the
    green plane. A uniform row or a repeated shape casts no vote.
    """
    shapes = {}
    for key, y in rows.items():
        green = key[1] if isinstance(key, tuple) else key[1::3]
        green = green[8:-8]
        if max(green) - min(green) < 48:
            continue
        shape = (bytes(map(operator.lt, green, green[1:])),
                 bytes(map(operator.gt, green, green[1:])))
        shapes[shape] = None if shape in shapes else y
    return {shape: y for shape, y in shapes.items() if y is not None}


def capture(guest, landscape=False):
    """Check console and bridge, then retain only the timing and motion."""
    out, previous = [], {}
    for us, pulse, filename in transition_lcd.screens(guest):
        rows = scroll_check.unique_rows((guest / "frames" / filename).read_bytes(), landscape)
        dy = scroll_check.translation(previous, rows)
        if not dy and previous and previous != rows:
            dy = scroll_check.translation(outlines(previous), outlines(rows))
        if dy:
            out.append((us, pulse, dy))
        previous = rows
    return out


def samples(entries):
    # RASCMOVE counts the full input-to-present callback, including any
    # time the draw task was descheduled. This is a UI time share, not
    # the host QEMU process or the sum of UI and audio worker CPU.
    for tag, a, b in entries:
        if tag == "RASCMOVE":
            lead = (b >> 20) & 2047
            yield a, b & 0xfffff, None if lead == 2047 else lead, b >> 31


def lead_samples(entries):
    """Include low points between gestures, such as opening a long list."""
    for tag, a, b in entries:
        if tag == "RAPERF":
            yield b & 0xffff
        elif tag == "RASCRLD" and a != 0xffffffff:
            yield a
        elif tag == "RASCMOVE" and (b >> 20 & 2047) != 2047:
            yield b >> 20 & 2047
        elif b != 0xffffffff and (tag == "RALABN" or (tag == "RATRANS" and a >> 24 != 0xee)):
            # RATRANS with RA_TR_WHY_MARK carries diagnostic coordinates.
            yield b


def bursts(name, frames):
    # Only no-touch windows include long pauses for stationary reading.
    # Verify their number against RASCROLL in both kinds of build.
    group = []
    for f in frames:
        if name == "follow" and group and f[0] - group[-1][0] > 150000:
            yield group
            group = []
        group.append(f)
    if group:
        yield group


def measure(moves, pulses, windows):
    if not windows:
        raise ValueError("no measured windows")
    cases = defaultdict(list)
    last_stop = 0
    for name, start, stop in windows:
        if start < last_stop or stop <= start:
            raise ValueError(f"{name}: overlapping or reversed window")
        last_stop = stop
        frames = [f for f in (pulses if moves is None else moves) if start <= f[0] < stop]
        if not frames:
            raise ValueError(f"{name}: missing scroll frames")
        for group in bursts(name, frames):
            if len(group) < 2:
                raise ValueError(f"{name}: isolated scroll frame")
            if moves is None:
                te = [p for _, p, dy in group if dy]
                work, span = [], 0
            else:
                begin, end = group[0][0] - group[0][1], group[-1][0]
                # Time on the LCD log is rounded to ms. Allow up to three
                # refreshes for the compositor to display the last move.
                te = [p for t, p, dy in pulses if dy and begin - 500 <= t <= end + 50000]
                work, span = group, end - begin
            if len(te) < 2 or any(a >= b for a, b in zip(te, te[1:])):
                raise ValueError(f"{name}: insufficient or unordered LCD translations")
            cases[name].append((work, te, span))
    result = {}
    for name, groups in cases.items():
        gaps = [b - a for _, te, _ in groups for a, b in zip(te, te[1:])]
        row = dict(gestures=len(groups), lcd_frames=len(gaps) + len(groups),
                   missed=sum(gaps) - len(gaps), median_fps=median(60 / gap for gap in gaps),
                   mean_fps=60 * len(gaps) / sum(gaps), lcd_gap_ms=1000 * max(gaps) / 60)
        if moves is not None:
            frames = [f for group, _, _ in groups for f in group]
            work = [f[1] for f in frames]
            leads = [f[2] for f in frames if f[2] is not None]
            span = sum(dt for _, _, dt in groups)
            row.update(moves=len(work), worst_work_ms=max(work) / 1000,
                       median_work_ms=median(work) / 1000, ui_percent=100 * sum(work) / span,
                       lead_ms=min(leads, default=None), refused=sum(f[3] for f in frames))
            if leads and len(leads) != len(work):
                raise ValueError(f"{name}: playback changed during a gesture")
        result[name] = row
    return result


def report(folder, release=False):
    entries, header, skipped = trace_check.load(folder / "trace.txt")
    if skipped or not header or header.get("lost") != 0 or header.get("merged") != len(entries):
        raise ValueError("need a complete merged trace without missing entries")
    if not any(t == "HEAPMAX" and a == 2097152 for t, a, b in entries):
        raise ValueError("no 2 MiB device heap evidence")
    ballast = re.search(r'^HEAPBALLAST (\{.*\})$', (folder / "boot.log").read_text(), re.M)
    if not ballast or json.loads(ballast.group(1)).get("L1") != 2097152:
        raise ValueError("no 2 MiB boot heap ballast")
    grade = trace_check.grade(entries, min_lead_ms=400, require_hwpos=True, require_perf=True)
    moves = list(samples(entries))
    if release and (moves or any(t == "RASCRP" for t, _, _ in entries)):
        raise ValueError("the release should not contain profiling counters")
    rows = measure(None if release else moves, json.loads((folder / "motion.json").read_text()),
                   json.loads((folder / "windows.json").read_text()))
    failures = list(grade["failures"])
    lead_ms = min(lead_samples(entries), default=None)
    if (grade["status"] != "pass" or grade["underruns"] or grade["starves"]
            or lead_ms is None or lead_ms < 400):
        failures.append("audio gate failed")
    episodes = scroll_check.episodes(entries, allow_paused=True)
    for name, kind, playing in [("follow", 2, True), ("playing", 1, True), ("paused", 1, False)]:
        count = sum(k == kind and (lead != 0xffffffff) == playing for k, _, _, _, lead, _ in episodes)
        if name not in rows or count != rows[name]["gestures"]:
            failures.append(f"{name}: unmatched reader episodes")
    full = None
    if not release:
        stats = [(a, b) for t, a, b in entries if t == "RASCRP"]
        if len(stats) != len(episodes) or not all(copied for copied, _ in stats):
            failures.append("missing reader copy evidence")
        full = sum(b for _, b in stats)
        if full:
            failures.append(f"{full} full reader redraws")
    for name, r in rows.items():
        if not release:
            if r["refused"] or r["worst_work_ms"] > 25:
                failures.append(f"{name}: copy or frame work")
            if (name in ("follow", "playing") or name.endswith("_play")) and r["lead_ms"] is None:
                failures.append(f"{name}: audio lead")
        if r["median_fps"] < 55:
            failures.append(f"{name}: median FPS below 55")
        if r["lcd_gap_ms"] > 25:
            failures.append(f"{name}: visible gap above 25 ms")
    return dict(rows=rows, full=full, underruns=grade["underruns"], starves=grade["starves"],
                min_lead_ms=lead_ms, min_perf_lead_ms=(grade.get("raperf") or {}).get("worst_min_lead_ms"),
                failures=failures)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("folder", type=Path, help="trace.txt, boot.log, windows.json, motion.json")
    ap.add_argument("--capture", type=Path, help="guest with boot.err and frames/")
    ap.add_argument("--landscape", action="store_true")
    ap.add_argument("--release", action="store_true", help="check the uninstrumented build")
    args = ap.parse_args()
    if args.capture:
        pulses = capture(args.capture, args.landscape)
        (args.folder / "motion.json").write_text(json.dumps(pulses))
    data = report(args.folder, args.release)
    print(json.dumps(data, indent=2))
    return int(bool(data["failures"]))


if __name__ == "__main__":
    raise SystemExit(main())
