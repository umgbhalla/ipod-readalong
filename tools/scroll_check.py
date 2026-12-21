#!/usr/bin/env python3
"""Grade reader scroll episodes and optional NanoEmu LCD captures during playback."""
import argparse
from collections import Counter
from pathlib import Path

import trace_check
import transition_lcd


def episodes(entries, *, allow_paused=False):
    result = []
    pending = None
    for tag, a, b in entries:
        if tag == "RASCROLL":
            if pending:
                raise ValueError("missing scroll lead")
            pending = (b >> 28, a & 65535, b & 0xffffff, a >> 16)
        elif tag == "RASCRLD":
            if not pending:
                raise ValueError("orphan scroll lead")
            kind, count, ms, worst = pending
            if kind not in (1, 2) or count < 2 or not ms or not b:
                raise ValueError("incomplete scroll")
            if (a == 0xffffffff and not allow_paused) or a < 400:
                raise ValueError("missing audio lead or below 400 ms")
            result.append((kind, count, ms, worst, a, b))
            pending = None
    if pending or not result:
        raise ValueError("incomplete or missing scroll records")
    return result


def gestures(schedule):
    """Vertical finger sweeps inside the portrait reader, in guest us."""
    down = None
    for line in schedule.splitlines():
        t, event, x, y, phase, *_ = line.split()
        if event != "touch":
            continue
        if phase == "1":
            down = int(t), int(x), int(y)
        if phase == "0" and down:
            start, x0, y0 = down
            if 52 <= y0 < 376 and abs(int(y) - y0) > max(12, abs(int(x) - x0)):
                yield start, int(t)
            down = None


def unique_rows(raw, landscape=False):
    """Ignore chrome, position bar and repeated background scanlines."""
    if not raw.startswith(transition_lcd.HEADER) or len(raw) != len(transition_lcd.HEADER) + 432*720:
        raise ValueError("invalid portrait capture")
    pixels = raw[len(transition_lcd.HEADER):]
    rows = {}
    for y in (range(24, 184) if landscape else range(52, 376)):
        if landscape:
            # Home on the left. A logical row runs up panel column y.
            # The order within a row only has to be consistent.
            row = tuple(pixels[48*720 + 3*y + c:408*720:720] for c in range(3))
        else:
            row = pixels[y*720 + 48:y*720 + 672]
        rows[row] = None if row in rows else y
    return {r: y for r, y in rows.items() if y is not None}


def translation(previous, current):
    """Return a displacement only if at least twelve unique rows agree."""
    votes = Counter(y - previous[r] for r, y in current.items() if r in previous)
    if votes:
        dy, n = votes.most_common(1)[0]
        if n >= 12:
            return dy
    return 0


def visible(folder, log, start, stop):
    """Require at least twelve distinct text scanlines to move together."""
    previous = None
    pulses = []
    for t, pulse, file in log:
        if t < start:
            previous = file
            continue
        if t > stop:
            break
        if not previous:
            raise ValueError("no frame before the swipe")
        if isinstance(previous, str):
            previous = unique_rows((folder / "frames" / previous).read_bytes())
        current = unique_rows((folder / "frames" / file).read_bytes())
        if translation(previous, current):
            pulses.append(pulse)
        previous = current
    if len(pulses) < 2 or any(a >= b for a, b in zip(pulses, pulses[1:])):
        raise ValueError("insufficient or unordered LCD movement")
    return pulses


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--expect", type=int, help="number of finger scrolls")
    parser.add_argument("--lcd", type=Path, help="guest folder with schedule, boot.err and frames")
    parser.add_argument("--min-panel-fps", type=float)
    args = parser.parse_args(argv)
    if args.min_panel_fps is not None and (not args.lcd or not 0 < args.min_panel_fps <= 60):
        parser.error("a panel threshold requires --lcd and a rate in (0, 60]")
    try:
        entries, header, _ = trace_check.load(args.trace)
        if header and header.get("lost"):
            raise ValueError("lost trace records")
        audio = trace_check.grade(entries, min_lead_ms=400, require_perf=True, require_hwpos=True)
        if audio["status"] != "pass":
            raise ValueError(audio["failures"] or "incomplete audio evidence")
        print("Motion Frames App_fps Worst_ms Lead_ms Travel_px")
        drags = []
        for kind, count, ms, worst, lead, dist in episodes(entries):
            label = "finger" if kind == 1 else "glide"
            print(f"{label:6} {count:6} {(count-1)*1000/ms:7.2f} {worst:8} {lead:7} {dist:9}")
            if kind == 1:
                drags.append(ms)
        if args.expect is not None and args.expect != len(drags):
            raise ValueError(f"expected {args.expect} finger scrolls, found {len(drags)}")
        if args.lcd:
            log = transition_lcd.screens(args.lcd)
            windows = list(gestures((args.lcd / "schedule.txt").read_text()))
            if not windows or len(windows) != len(drags):
                raise ValueError("finger sweeps and scroll events disagree")
            print("LCD Frames FirstTE LastTE Worst_ms Panel_fps")
            rates = []
            for j, (start, stop) in enumerate(windows):
                # Bound momentum by the next press. Include the recognition
                # interval and one final compositor turn after release.
                end = max(stop, start + drags[j]*1000) + 200_000
                if j+1 < len(windows):
                    end = min(end, windows[j+1][0] - 1)
                p = visible(args.lcd, log, start, end)
                gap = max(b-a for a, b in zip(p, p[1:]))
                fps = 60 * (len(p)-1) / (p[-1]-p[0])
                print(f"{j+1:3} {len(p):6} {p[0]:7} {p[-1]:6} {gap*1000/60:8.2f} {fps:9.2f}")
                rates.append(fps)
            if args.min_panel_fps and min(rates) < args.min_panel_fps:
                raise ValueError("LCD rate below threshold")
    except (OSError, ValueError) as exc:
        print(f"FAIL {exc}")
        return 1
    print(f"PASS underruns={audio['underruns']} starves={audio['starves']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
