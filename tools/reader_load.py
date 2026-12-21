#!/usr/bin/env python3
"""Measure the fixed G8 playing replay from NanoEmu HUD and reader_counts.c."""
import argparse
import json
from pathlib import Path
import re
import struct

if __package__:
    from . import audio_budget
else:
    import audio_budget


def hud_windows(lines):
    """Keep whole 250-sample windows between two replay trace boundaries."""
    started = False
    samples = []
    for line in lines:
        if line.startswith("[nano7-replay] "):
            fields = line.split()
            if len(fields) < 4 or fields[3] != "trace":
                continue
            if fields[1] == "30040000":
                started = True
            if fields[1] == "138040000":
                # The first HUD interval straddles the opening boundary.
                if len(samples) != 293:
                    break
                return samples[1:]
        elif started and line.startswith("[nano7-hud] cpu "):
            value = line.split()[2]
            if not re.fullmatch(r"[01]\.\d{3}", value):
                raise ValueError("malformed HUD reading")
            permille = int(value.replace(".", ""))
            if permille > 1000 or permille % 4:
                raise ValueError("expected a fraction of 250 HUD readings")
            samples.append(permille)
    raise ValueError("expected 292 whole HUD windows in the G8 replay")


def instructions(stream, size, offset, snapshots):
    """Check every marker hit, then subtract cumulative native uint64 counters."""
    if not 0 <= offset < size <= 2 * 1024 * 1024 or offset % 2 or snapshots < 2:
        raise ValueError("invalid text size, marker offset or sample count")
    length = (1 + (size + 1) // 2) * 8
    for index in range(snapshots):
        chunk = stream.read(length)
        if len(chunk) != length or struct.unpack_from("=Q", chunk, 8 * (1 + offset // 2))[0] != index:
            raise ValueError(f"missing or inconsistent marker at snapshot {index + 1}")
        current = memoryview(chunk).cast("Q")
        if index == 0:
            first = current
        elif any(a < b for a, b in zip(current, previous)):
            raise ValueError("counter moved backwards")
        previous = current
    if stream.read(1):
        raise ValueError("unexpected data after last marker")
    total = sum(current) - sum(first)
    return total, total - (current[0] - first[0])


def measure(folder):
    rows, header, bad = audio_budget.trace_check.load(folder / "joined.txt")
    if (bad or not header or header.get("lost") != 0 or
            header["count"] != len(rows) or header.get("merged") != len(rows)):
        raise ValueError("need complete merged trace")
    tags = audio_budget.records(rows)
    budget = audio_budget.budget(rows)
    if (budget["errors"] or tags["RASTART"] != [(0, 0)] or tags["RASPEED"] != [(1000, 1)] or
            any(tags[k] for k in ("RAPAUS", "RASEEK", "RAJUMP", "RASTOP", "RAEND", "RATEMPO"))):
        raise ValueError("need uninterrupted G8 playback with positive reserve")
    match = re.search(r"base=(\d+),size=(\d+),marker=(\d+)\s*$",
                      (folder / "profile.txt").read_text())
    if not match:
        raise ValueError("expected decimal base, size and marker in plugin arguments")
    base, size, pc = map(int, match.groups())
    if len(tags["RLBASE"]) != 1 or base != tags["RLBASE"][0][0]:
        raise ValueError("plugin base differs from loaded image")
    windows = tags["RABUSY"]
    order = [k for k, _, _ in rows if k in ("RAWORK", "RABUSY")]
    if order != ["RAWORK", "RABUSY"] * 22:
        raise ValueError("expected 22 paired worker reports")
    with (folder / "boot.err").open(errors="replace") as f:
        hud = hud_windows(f)
    with (folder / "reader-work.bin").open("rb") as f:
        total, app = instructions(f, size, pc - base, len(windows))
    # Snapshot one is already at the end of the first worker interval.
    span = sum(us for _, us in windows[1:])
    return dict(base=hex(base), text_bytes=size, sample_pc=hex(pc), snapshots=len(windows),
                span_us=span, all_insns=total, app_insns=app, app_per_s=round(app * 1e6 / span),
                hud_windows=len(hud), busy_pct=round(sum(hud) / (10 * len(hud)), 5),
                worker_pct=budget["worker_occupancy_pct"], peak_ui_us=budget["max_ui_us"],
                margin_us=budget["margin_us"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path, nargs="+", help="G8 profile capture folder")
    args = parser.parse_args()
    try:
        for path in args.capture:
            print(json.dumps({"capture": path.name, **measure(path)}))
    except (OSError, ValueError, audio_budget.trace_check.TraceError) as exc:
        parser.error(str(exc))
