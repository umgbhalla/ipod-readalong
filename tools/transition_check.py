#!/usr/bin/env python3
"""Grade F11 slide completion times and the accompanying playback trace.

F11b adds played transitions (a button, not a finger): RATRANS a bits 8..11
are 0 for a drag, 1 for a played BACK and 2 for a played PUSH, kind 4 is the
figure viewer's zoom from its row (played only), and RATRSW (a = kind |
play << 8, b = microseconds in the screen switch) follows each played one.
A played transition always ends done (outcome 1). Kinds 5 and 6 are the
Rev 4 drawer (RA_TR_SHEET rising, RA_TR_SHEET_DOWN dropping), dragged or
played like the slides.
"""
import argparse
from pathlib import Path

import trace_check

KINDS = {1: "Library", 2: "Contents", 3: "Settings", 4: "Zoom", 5: "Drawer", 6: "DrawerDn"}
OUTCOMES = {1: "open", 2: "return", 3: "lead-drop", 4: "allocation",
            5: "low-lead", 6: "abort"}
PLAYS = {1: "back", 2: "push"}
TIMINGS = {"RAFPS", "RAFPSA", "RAFPSB", "RAFPSC", "RAFPSD", "RATRDRAG", "RATRSW"}


def rate(count, span_us):
    """First and last completions enclose count - 1 intervals."""
    return (count - 1) * 1_000_000 / span_us if count >= 2 and span_us > 0 else None


def slides(entries):
    groups, steps = [], []
    for tag, a, b in entries:
        if tag == "RATRSTEP":
            steps.append((a, b & 0xffff, b >> 16))
        elif tag == "RATRANS":
            groups.append(dict(kind=a & 15, outcome=(a >> 4) & 15, play=(a >> 8) & 15,
                               snap_ms=a >> 16, lead=None if b == 0xffffffff else b,
                               steps=steps))
            steps = []
        elif tag in TIMINGS:
            if not groups or tag in groups[-1]:
                raise ValueError(f"orphan or duplicate {tag}")
            groups[-1][tag] = (a, b)
        elif tag == "RATRPOS" and b == 0xffffffff:
            raise ValueError("failed Library position write")
    if steps or not groups:
        raise ValueError("incomplete profile or no transitions")
    for g in groups:
        if g["kind"] not in KINDS or g["outcome"] not in (1, 2):
            raise ValueError(f"slide {g['kind']} ended with {OUTCOMES.get(g['outcome'], 'unknown')}")
        if g["play"]:
            if g["play"] not in PLAYS or g["outcome"] != 1 or "RATRDRAG" in g:
                raise ValueError(f"played slide {g['kind']} not a finished push or back")
            if g.get("RATRSW", (None,))[0] != g["kind"] | g["play"] << 8:
                raise ValueError("played slide without its switch time")
        elif g["kind"] == 4 or "RATRSW" in g:
            raise ValueError("zoom or switch time on a dragged slide")
        if not {"RAFPS", "RAFPSA", "RAFPSB"} <= g.keys():
            raise ValueError("incomplete slide counters")
        n, ms = g["RAFPS"]
        settle = g["RAFPSA"][0] & 0xffff
        direct, span = g.get("RAFPSC", (None, 1000 * ms))
        if n < 2 or not span or span // 1000 != ms or settle > n:
            raise ValueError("inconsistent frame count or elapsed time")
        if direct is not None and (direct > n or "RAFPSD" not in g or
                                   (n > settle and "RATRDRAG" not in g)):
            raise ValueError("incomplete surface counters")
        start, end = g.get("RATRDRAG", (0, 0))
        drag_span = (end - start) & 0xffffffff
        worst, settle_span = g.get("RAFPSD", (None, 0))
        if (drag_span + settle_span > span or (worst is not None and not 0 < worst <= span)
                or (direct is not None and ((n - settle > 1) != bool(drag_span)
                                             or (settle > 1) != bool(settle_span)))):
            raise ValueError("inconsistent drag, settle or gap time")
        g.update(count=n, direct=direct, drag_count=n - settle, worst=worst,
                 switch_us=g.get("RATRSW", (0, None))[1],
                 fps=rate(n, span), drag_fps=rate(n - settle, drag_span),
                 settle_fps=rate(settle, settle_span))
        if g["steps"]:
            profile = g["steps"]
            elapsed = (profile[-1][0] - profile[0][0]) & 0xffffffff
            if len(profile) != direct or elapsed != span or any(
                    phase != int(i >= n - settle) for i, (_, _, phase) in enumerate(profile)):
                raise ValueError("frame profile disagrees with summary")
            if any(x[1] == y[1] for x, y in zip(profile, profile[1:])):
                raise ValueError("repeated position counted as a surface frame")
    return groups


def show(value):
    return "-" if value is None else f"{value:.2f}"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("trace", type=Path)
    ap.add_argument("--expect", type=int, help="number of completed gestures")
    ap.add_argument("--min-fps", type=float, help="minimum whole-slide app rate for each gesture")
    ap.add_argument("--require-direct", action="store_true")
    ap.add_argument("--silent", action="store_true", help="allow a run without playback evidence")
    ap.add_argument("--lcd", type=Path, help="NanoEmu LCD audit directory with boot.err and frames/")
    ap.add_argument("--min-panel-fps", type=float, help="minimum LCD rate for each gesture")
    args = ap.parse_args(argv)
    if args.min_panel_fps is not None and (not args.lcd or not 0 < args.min_panel_fps <= 60):
        ap.error("--min-panel-fps needs --lcd and a value in (0, 60]")
    try:
        entries, header, _ = trace_check.load(args.trace)
        groups = slides(entries)
        print("Target   Action  Lead_ms Snap_ms Frames App_fps Drag_fps Settle_fps "
              "Avg_us Max_us Gap_us Switch_us")
        problems = []
        for g in groups:
            name = KINDS[g["kind"]]
            avg, peak = g["RAFPSB"]
            action = PLAYS[g["play"]] if g["play"] else OUTCOMES[g["outcome"]]
            switch = "-" if g["switch_us"] is None else str(g["switch_us"])
            print(f"{name:8} {action:6} {str(g['lead']):>8} {g['snap_ms']:7} "
                  f"{g['count']:6} {g['fps']:7.2f} {show(g['drag_fps']):>8} "
                  f"{show(g['settle_fps']):>10} {avg:6} {peak:6} {str(g['worst']):>6} {switch:>9}")
            if g["lead"] is None and not args.silent:
                problems.append(f"{name} has no measured audio lead")
            if g["lead"] is not None and g["lead"] < 400:
                problems.append(f"{name} audio lead below 400 ms")
            if args.require_direct and g["direct"] != g["count"]:
                problems.append(f"{name} did not use the surface throughout")
            if args.min_fps is not None and g["fps"] < args.min_fps:
                problems.append(f"{name} below {args.min_fps:g} app fps")
        if args.expect is not None and len(groups) != args.expect:
            problems.append(f"expected {args.expect} gestures, found {len(groups)}")
        if header and header.get("lost"):
            problems.append("missing trace records")
        if not args.silent:
            audio = trace_check.grade(entries, min_lead_ms=400, require_perf=True, require_hwpos=True)
            if audio["status"] != "pass":
                problems.extend(audio["failures"] or ["incomplete audio evidence"])
            print(f"Audio underruns {audio['underruns']}, starves {audio['starves']}")
        if args.lcd:
            import transition_lcd
            rates = transition_lcd.audit(args.lcd, groups)
            if args.min_panel_fps is not None and min(rates) < args.min_panel_fps:
                problems.append(f"LCD below {args.min_panel_fps:g} fps")
        if problems:
            raise ValueError(", ".join(problems))
    except (OSError, ValueError, trace_check.TraceError) as exc:
        print("FAIL", exc)
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
