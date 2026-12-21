#!/usr/bin/env python3
"""Check ReadAlong refill margin, heap, or power telemetry."""
import argparse
from collections import defaultdict
import csv
import gzip
import json
from pathlib import Path
import sys
import zlib

if __package__:
    from . import trace_check
else:
    import trace_check


def records(entries):
    data = defaultdict(list)
    for tag, a, b in entries:
        data[tag].append((a, b))
    return data


def budget(entries, steady_only=False):
    data = records(entries)
    errors = []
    report = {"errors": errors}
    required = ["RATICK", "RAPERF", "RASEG", "RADECUS", "RAMP3", "RABUSY",
                "RAUI", "RADRAW", "RAFLUSH", "RATHREAD", "RAHWPOS"]
    if not steady_only:
        required.append("RAPRIME")
    missing = [tag for tag in required if not data[tag]]
    if missing:
        errors.append("missing " + ", ".join(missing))
        return report
    timing = trace_check.grade(entries, require_perf=True, require_hwpos=True)
    if timing["status"] != "pass":
        errors.append("trace_check failed or has insufficient position data")
    if any(a != 1 or not b for a, b in data["RATHREAD"]):
        errors.append("refill worker unavailable")
    for tag in ("RAERR", "RADEC", "RALOST", "RAHWERR", "RACHERR"):
        if data[tag]:
            errors.append(tag)
    if any(a or b >> 16 for a, b in data["RAUND"]):
        errors.append("output underrun or starvation")
    if any(kind >> 24 not in (1, 2) for kind, _ in data["RASEG"]):
        errors.append("prefetch failure, miss, or playback-time synchronous read")
    chunks = [(v >> 16) for k, v in data["RASEG"] if k >> 24 == 2]
    if not chunks:
        errors.append("no completed segment prefetch")
    if any(n == 65535 for n in chunks):
        errors.append("saturated prefetch call field")
    if any(not (a and b) for a, b in [data["RAFLUSH"][-1], data["RADRAW"][-1]]):
        errors.append("both full and partial draws must be observed")
    if any(a > b or not b for a, b in data["RABUSY"]):
        errors.append("invalid worker occupancy window")
    if any(not a or a < b for a, b in data["RADECUS"]):
        errors.append("invalid synthesis sample")
    if len(data["RADECUS"]) != len(data["RAMP3"]) or any(
            not a or b > a for a, b in data["RAMP3"]):
        errors.append("missing or inconsistent synthesis counts")
    if any(not (a >> 16) or (a & 65535) > (a >> 16) for a, _ in data["RAPERF"]):
        errors.append("invalid tick interval")
    if any((a >> 16) == 65535 or (b >> 16) == 65535 for a, b in data["RAPERF"]):
        errors.append("saturated tick or interval field")

    # Packed maxima are rounded down. Charge the full next unit. Lead
    # is already rounded down. Older traces used four scheduling intervals
    # per block. Only use the shorter bound for the measured two-pull build.
    # Keep the four-interval result visible for comparisons.
    pulls = 4
    if data["RAPULL"]:
        layout = set(data["RAPULL"])
        if layout == {(7056, 3528)}:
            pulls = 2
        elif layout != {(7056, 1764)}:
            errors.append("unknown or inconsistent PCM pull size")
    cycle = (1 + max(a >> 16 for a, _ in data["RAPERF"])) * 1000
    tick = (1 + max(b >> 16 for _, b in data["RAPERF"])) * 100
    lead = min(b & 65535 for _, b in data["RAPERF"]) * 1000
    full, partial = map(max, zip(*data["RADRAW"]))
    chunk = (max(chunks, default=0) + 1) * 100
    step = chunk
    if data["RAREAD"]:
        read_lead = min(a for a, _ in data["RAREAD"])
        step = max(step, max(b for _, b in data["RAREAD"]))
        report.update(min_prefetch_lead_us=read_lead, max_prefetch_step_us=step,
                      read_margin_us=read_lead-step)
        if not read_lead or read_lead <= step:
            errors.append("prefetch step exceeds confirmed read headroom")
    if data["RAFEED"]:
        minimum = min(a for a, _ in data["RAFEED"])
        report.update(min_next_us=minimum, links=data["RAFEED"][-1][1] & 65535)
        if not minimum or any(v >> 16 or not v for _, v in data["RAFEED"]):
            errors.append("unconfirmed NEXT link")
    if bool(data["RAREAD"]) != bool(data["RAFEED"]):
        errors.append("incomplete read or link measurements")
    service = pulls * cycle + tick
    reserve = service + max(full, partial) + step
    if lead <= reserve:
        count = "two" if pulls == 2 else "four"
        errors.append(f"sampled lead does not cover {count} ticks and the extra reserve")
    busy, span = map(sum, zip(*data["RABUSY"]))
    frames, vfp = map(sum, zip(*data["RAMP3"]))
    report.update(min_lead_us=lead, max_interval_bound_us=cycle, max_tick_bound_us=tick,
                  max_decode_us=max(a for a, _ in data["RADECUS"]),
                  max_full_us=full, max_partial_us=partial, max_prefetch_call_bound_us=chunk,
                  max_ui_us=max(a for a, _ in data["RAUI"]), service_bound_us=service,
                  pulls_per_block=pulls, reserve_us=reserve, margin_us=lead-reserve,
                  four_interval_margin_us=lead-reserve-(4-pulls)*cycle,
                  frames=frames, vfp_frames=vfp,
                  worker_occupancy_pct=round(100*busy/span, 3) if span else None)
    if data["RAPRIME"]:
        slack = min(b-a for a, b in data["RAPRIME"])
        report["startup_margin_us"] = slack
        if slack <= 0 or any(not a for a, _ in data["RAPRIME"]):
            errors.append("first link late")
    return report


def seeks(entries, events):
    """Grade playing jumps without pauses. An exit may cut off the last voice."""
    data = records(entries)
    errors = []
    jumps = data["RAJUMP"]
    handoffs = data["RAHAND"]
    if not jumps or len(jumps) != len(handoffs):
        errors.append("missing jump or handoff")
    for tag in ("RAERR", "RADEC", "RAHWERR", "RAUND", "RALOST", "RAPAUS", "RARESUM"):
        if data[tag]:
            errors.append(tag)
    if any(not cost or cost >= left for left, cost in handoffs):
        errors.append("handoff exceeded sounding block")
    if any(not elapsed for _, elapsed in jumps):
        errors.append("missing seek cost")
    previous = None
    replaced = 0
    for event, frame in events:
        if previous:
            kind, prior = previous
            if (frame < prior or kind == "exit" or event in ("empty", "take") and
                    (kind not in ("replace", "complete") or frame != prior)):
                errors.append("discontinuous voice timeline")
                break
            if kind == "empty" and event != "exit":
                errors.append("internal empty")
                break
            if kind == "replace" and event != "take":
                errors.append("missing replacement voice")
                break
        elif (event, frame) != ("take", 0):
            errors.append("missing initial take")
        if event not in ("take", "replace", "complete", "empty", "exit"):
            errors.append("unexpected event " + event)
            break
        replaced += event == "replace"
        previous = event, frame
    if not previous or previous[0] != "exit" or replaced != len(jumps):
        errors.append("incomplete capture or unmatched replacements")
    return dict(errors=errors, jumps=len(jumps), replacements=replaced,
                max_jump_us=max((b for _, b in jumps), default=None),
                max_handoff_us=max((b for _, b in handoffs), default=None),
                min_handoff_margin_us=min((a-b for a, b in handoffs), default=None))


def read_events(path):
    with path.open(newline="") as f:
        return [(row["event"], int(row["frame"])) for row in csv.DictReader(f)]


def continuous_mixer(path):
    """Check a single uninterrupted 320 ms SFX chain, stopped mid-book."""
    opener = gzip.open if path.suffix == ".gz" else open
    start = exit_frame = descriptor = None
    blocks = 0
    with opener(path, "rt", newline="") as f:
        for i, row in enumerate(csv.DictReader(f), 2):
            event = row["event"]
            time, frame = int(row["guest_ns"]), int(row["frame"])
            addr, size = int(row["descriptor"], 0), int(row["frames"])
            if start is None:
                start = time
            if exit_frame is not None:
                raise ValueError(f"mixer line {i} after exit")
            if event == "exit" and descriptor:
                tail = frame - blocks * 14112
                # The last sample time can be rounded to an integer ns.
                if not (addr == descriptor and size == 0 and 0 <= tail <= 14112 and
                        abs((time - start) * 44100 - frame * 10**9) <= 44100):
                    raise ValueError(f"invalid mixer exit at line {i}")
                exit_frame = frame
                continue
            if event == "complete" and descriptor and descriptor == addr and not size:
                descriptor = None
                blocks += 1
            elif event == "take" and not descriptor and addr > 0 and size == 14112:
                descriptor = addr
            else:
                raise ValueError(f"unexpected mixer {event} at line {i}, frame {frame}")
            if frame != blocks * 14112 or time - start != blocks * 320000000:
                raise ValueError(f"non-contiguous mixer clock at line {i}")
    if not exit_frame or not blocks:
        raise ValueError("need complete mixer blocks and an exit")
    return dict(completed_blocks=blocks, frames=exit_frame, events=2 * blocks + 2)


def heap(entries):
    """Check every visible report for the last open, including a partial ring."""
    order = ("RAHEAP", "RAHEXT", "RAHFREE", "RAHSPAN")
    series = []
    for tag, a, b in entries:
        # Returning from Library to the same reader keeps the audio owner.
        if tag == "RAOPEN" and b != 0x80000000:
            series.clear()
        # A ring may begin part way through the previous four-tag report.
        elif tag == "RAHEAP" or (series and tag in order):
            series.append((tag, a, b))
    if not series or len(series) % len(order):
        return {"errors": ["missing complete heap report"]}
    if any(tag != order[i % len(order)] for i, (tag, _, _) in enumerate(series)):
        return {"errors": ["out-of-order heap report"]}
    first, free = series[0][1], series[2][1]
    errors = set()
    elapsed = sampled = 0
    low = high = first
    total_low = total_high = free
    for i in range(0, len(series), len(order)):
        report = series[i:i+len(order)]
        (_, base, last), (_, minimum, maximum), (_, initial, current), (_, now, at) = report
        low = min(low, minimum, base, last)
        high = max(high, maximum, base, last)
        total_low = min(total_low, current)
        total_high = max(total_high, current)
        if not first or not first == base == minimum == maximum == last:
            errors.add("largest free block did not stay flat")
        if initial != free:
            errors.add("total free baseline changed during playback")
        if initial < base or current < last:
            errors.add("total free smaller than largest block")
        if at <= sampled or now <= elapsed or at > now:
            errors.add("inconsistent heap sample clock")
        elapsed, sampled = now, at
    if sampled < 7_210_000:
        errors.add("less than two hours of valid measurements after warmup")
    return dict(errors=sorted(errors), reports=len(series) // len(order),
                elapsed_ms=elapsed, sampled_ms=sampled,
                largest_first=first, largest_last=last, low=low, high=high,
                total_first=free, total_last=current,
                total_low=total_low, total_high=total_high)


def soak(entries, events):
    """Grade heap and continuous output separately from the timing reserve."""
    result = heap(entries)
    try:
        result["mixer"] = continuous_mixer(events)
        if result["mixer"]["frames"] < 7200 * 44100:
            result["errors"].append("less than two hours of mixer output")
    except ValueError as exc:
        result["errors"].append(str(exc))
    data = records(entries)
    if len(data["RASTART"]) != 1 or any(data[t] for t in (
            "RAUND", "RAERR", "RAHWERR", "RASEEK", "RASTOP", "RAPAUS", "RALOST")):
        result["errors"].append("need one uninterrupted playback session")
    return result


def _battery(word):
    return dict(mv=word >> 16, level=(word >> 8) & 255, charger=word & 255)


def _service_power(rows):
    """Only the attached app sampled the PMU. No service CPU counter is available."""
    if len(rows) % 2 or any(row[0] != ("P8BTIME", "P8BATT")[i % 2] for i, row in enumerate(rows)):
        return {"errors": ["need complete P8BTIME/P8BATT pairs"]}
    start, first = rows[0][1], _battery(rows[1][1])
    chargers = {first["charger"]}
    errors = set()
    elapsed = -1
    for i in range(0, len(rows), 2):
        (_, base, now), (_, initial, latest) = rows[i:i+2]
        last = _battery(latest)
        if base != start or _battery(initial) != first or (not now and first != last):
            errors.add("P8 battery baseline changed")
        if now <= elapsed:
            errors.add("invalid P8 sample time")
        if any(not b["mv"] or b["level"] > 15 for b in (first, last)):
            errors.add("invalid battery reading")
        chargers.add(last["charger"])
        elapsed = now
    if not elapsed:
        errors.add("only one P8 battery sample")
    return dict(errors=sorted(errors), source="p8_foreground", reports=len(rows) // 2,
                wall_ms=elapsed, first=first, last=last, charger_states=sorted(chargers))


def power(entries):
    """Report the local worker or P8 foreground readings, even after trace wrap."""
    order = ("RAHSPAN", "RABATT", "RACUM")
    rows, service = [], []
    for tag, a, b in entries:
        if ((tag == "RAOPEN" and b != 0x80000000) or
                tag in ("P8OPEN", "P8ATTACH", "P8LOCAL")):
            rows.clear()
            service.clear()
        elif tag == "P8BTIME" or (service and tag == "P8BATT"):
            if tag == "P8BTIME" and not b:  # first save after play or resume
                service.clear()
            service.append((tag, a, b))
        elif tag == order[0] or (rows and tag in order):
            rows.append((tag, a, b))
    if service:
        if any(tag in ("RABATT", "RACUM") for tag, _, _ in rows):
            return {"errors": ["mixed service and local power reports"]}
        return _service_power(service)
    if not rows or len(rows) % 3 or any(r[0] != order[i % 3] for i, r in enumerate(rows)):
        return {"errors": ["need complete RAHSPAN/RABATT/RACUM worker reports"]}

    errors = set()
    first = _battery(rows[1][1])
    chargers = {first["charger"]}
    elapsed = sampled = busy = passes = 0
    for i in range(0, len(rows), 3):
        (_, now, at), (_, base, latest), (_, ms, count) = rows[i:i + 3]
        last = _battery(latest)
        if _battery(base) != first:
            errors.add("battery baseline changed")
        if any(not b["mv"] or b["level"] > 15 for b in (first, last)):
            errors.add("invalid battery reading")
        chargers.add(last["charger"])
        if now <= elapsed or at <= sampled or at > now or now - at >= 5000:
            errors.add("invalid power sample time")
        if ms < busy or ms > now or count <= passes:
            errors.add("invalid cumulative worker counts")
        elapsed, sampled, busy, passes = now, at, ms, count
    return dict(errors=sorted(errors), reports=len(rows) // 3, elapsed_ms=elapsed,
                sampled_ms=sampled, first=first, last=last, charger_states=sorted(chargers),
                worker_busy_ms=busy, passes=passes,
                worker_occupancy_pct=round(100 * busy / elapsed, 3) if elapsed else None,
                passes_per_s=round(1000 * passes / elapsed, 3) if elapsed else None)


def load_trace(path):
    """Read an archived text trace or use the existing text and raw-ring loader."""
    if path.suffix == ".gz":
        with gzip.open(path, "rt", encoding="utf-8") as stream:
            return trace_check.parse_text(stream.read())
    return trace_check.load(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path, help="text trace, text trace.gz or raw ring image")
    kind = parser.add_mutually_exclusive_group()
    kind.add_argument("--steady-only", action="store_true", help="omit startup check for older traces")
    kind.add_argument("--heap", action="store_true", help="grade heap reports since the last audio open")
    kind.add_argument("--power", action="store_true", help="show PMU readings and local worker occupancy when available")
    kind.add_argument("--soak-events", type=Path, metavar="CSV",
                      help="check a continuous two-hour heap trace and its mixer CSV or CSV.gz")
    kind.add_argument("--seek-events", type=Path, metavar="CSV",
                      help="grade playing seek handoffs against the guest SFX event CSV")
    args = parser.parse_args()
    try:
        entries, header, skipped = load_trace(args.trace)
        if args.seek_events:
            result = seeks(entries, read_events(args.seek_events))
        elif args.power:
            result = power(entries)
        elif args.soak_events:
            result = soak(entries, args.soak_events)
        else:
            result = heap(entries) if args.heap else budget(entries, args.steady_only)
    except (OSError, EOFError, ValueError, TypeError, KeyError, csv.Error, zlib.error,
            trace_check.TraceError) as exc:
        parser.error(str(exc))
    incomplete = (header and "merged" in header and
                  not header["count"] == header["merged"] == len(entries))
    if skipped or incomplete or (header and header.get("lost")):
        result["errors"].append("unreadable or lost trace rows")
    print(json.dumps(result, indent=2))
    return int(bool(result["errors"]))


if __name__ == "__main__":
    sys.exit(main())
