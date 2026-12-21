#!/usr/bin/env python3
"""fps lab: calibrated NanoEmu motion baseline for ReadAlong (emulator only).

Runs two Session 1 replays with the LCD audit on and 8 ms finger samples
for the measured gestures (F11/F12 "dense" input), then prints one table:

  visible fps / worst gap   NanoEmu panel: frames whose pixels changed,
                            60 * (n - 1) / (last TE - first TE)
  draw avg/max ms           app: LVGL refreshes that flushed (render + flush)
  flush avg ms              app: the display flush callback only
  cpu %                     app: UI callback time / burst span (60 Hz budget)
  min lead ms               app: queued audio during the burst

The app numbers come from RALAB* records, built only with RA_TR_PROFILE=1.
Run A uses the Lantern fixture (reader drag, fling, drawer, left-edge slide).
Run B adds 22 short chapters so the Contents list can scroll.

Never flashes or touches a device. Start it only through the bus:
  trochia run -- tools/fps_lab.sh
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
EMU = Path(os.environ.get("NANOEMU", "/Users/zeus/hub/NanoEmu-codex"))
sys.path.insert(0, str(EMU / "emulator/tools"))
sys.path.insert(0, str(HERE))

DENSE_MS = 8
SCREEN = re.compile(r"\[nano7-lcd\] t=([\d.]+) s TE (\d+) screen .*screen-(\d+)\.ppm")

# Home -> page 7 -> ReadAlong -> the Lantern book (F12 scroll-gestures.json).
PREFIX = [["wait", 2600], ["tap", 139, 110, 180], ["wait", 700], ["tap", 180, 50, 180],
          ["wait", 10500], ["assert-trace", "^.+"]]
for _ in range(2):
    for _ in range(3):
        PREFIX += [["swipe", 210, 216, 25, 216, 350], ["wait", 850]]
    PREFIX += [["assert-trace", "^.+"]]
PREFIX += [["tap", 180, 215, 180], ["wait", 2700], ["assert-trace", "^RASTART "], ["wait", 400]]

READER_DRAG = ["swipe", 118, 285, 118, 145, 1100]
FLING = ["swipe", 118, 294, 118, 104, 460]
DRAWER = ["swipe", 120, 428, 120, 61, 1450]
EDGE = ["swipe", 2, 216, 229, 216, 1450]
CONTENTS = ["swipe", 120, 380, 120, 120, 900]
BACK = ["tap", 30, 22, 180]
# The sheet's Contents row (RA_UI_SHEET_ROW_Y 212, 44 tall in ui/ra_ui.h: y 212..256).
POLL = ["assert-trace", "^RA"]

RUNS = {
    "A": dict(package=None, gestures=[
        ("reader slow drag", READER_DRAG, [["wait", 1400], POLL]),
        ("reader fling", FLING, [["wait", 2600], POLL]),
        ("drawer open", DRAWER, [["wait", 780], POLL, BACK, ["wait", 1200], POLL]),
        ("left-edge slide", EDGE, [["wait", 780], POLL, ["tap", 139, 110, 180], ["wait", 1500], POLL]),
    ]),
    "B": dict(package="lab24", gestures=[
        ("drawer open (24 ch)", DRAWER, [["wait", 780], POLL, ["tap", 120, 234, 150], ["wait", 1500], POLL]),
        ("Contents scroll", CONTENTS, [["wait", 2500], POLL, ["wait", 3000], POLL]),
    ]),
}
ORDER = ["reader slow drag", "reader fling", "drawer open", "left-edge slide", "Contents scroll"]


def steps_for(run):
    steps = [list(s) for s in PREFIX]
    marks = {}
    for label, gesture, tail in RUNS[run]["gestures"]:
        marks[len(steps)] = label
        steps.append(list(gesture))
        steps += [list(s) for s in tail]
    return steps, marks


def schedule(steps, dense_from=None, spans=None):
    """readalong_replay.schedule with 8 ms samples for swipes at or after
    dense_from (F11 dense replay). Identical output when dense_from is None."""
    from readalong_replay import BUTTONS
    rows, us = [], 0

    def emit(op, *args):
        rows.append((us, op, *args, *([0] * (5 - len(args)))))

    for index, (op, *a) in enumerate(steps):
        if op == "wait":
            us += a[0] * 1000
        elif op == "battery":
            emit("battery", a[0])
        elif op == "key":
            name = a[0]
            hold = a[1] if len(a) == 2 else 200
            button = BUTTONS.index("power" if name in ("sleep", "wake") else name)
            emit("key", button, 1)
            us += hold * 1000
            emit("key", button, 0)
            us += 500000 if name in ("sleep", "wake") else 50000
        elif op in ("tap", "swipe", "pinch"):
            pair = op == "pinch"
            if op == "tap":
                start = end = a[:2]
                duration = a[2] if len(a) == 3 else 200
            elif pair:
                start, end = [p[0] + p[1] for p in a[:2]]
                duration = a[2] if len(a) == 3 else 400
            else:
                start, end = a[:2], a[2:4]
                duration = a[4] if len(a) == 5 else 400
            kind = "pair" if pair else "touch"
            emit(kind, *start, 1)
            begin = us
            if op != "tap":
                step = DENSE_MS if dense_from is not None and index >= dense_from else 25
                n = max(2, round(duration / step))
                for i in range(1, n + 1):
                    us = begin + duration * 1000 * i // n
                    emit(kind, *(round(x + (y - x) * i / n) for x, y in zip(start, end)), 2)
            us = begin + duration * 1000
            emit(kind, *end, 0)
            if spans is not None:
                spans[index] = (begin, us)
        elif op == "shot":
            emit("frame", index)
        elif op == "assert-trace":
            re.compile(a[0])
            emit("trace", index)
        else:
            raise ValueError(op)
    emit("trace", len(steps))
    emit("finish")
    return rows


def make_package(out, chapters=24):
    src = REPO / "fixture/dist/the-lantern-keeper"
    dst = out / "lab24"
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst)
    m = json.loads((dst / "manifest.json").read_text())
    base = m["chapters"][-1]
    dur = m["audio"]["files"][0]["duration_ms"]
    step = (dur - base["end_ms"] - 20) // (chapters - len(m["chapters"]))
    t = base["end_ms"] + 10
    for i in range(len(m["chapters"]) + 1, chapters + 1):
        m["chapters"].append(dict(base, id="ch%02d" % i, order=i, title="Lab chapter %d" % i,
                                  start_ms=t, end_ms=t + step - 1, narrated_sentences=0))
        t += step
    (dst / "manifest.json").write_text(json.dumps(m))
    return dst


def wait_for_qemu_slot(limit_s=7200):
    t0 = time.time()
    while True:
        procs = subprocess.check_output(["ps", "-axo", "comm"], text=True).split("\n")
        if not any(Path(p.strip()).name == "qemu-system-arm" for p in procs):
            return
        if time.time() - t0 > limit_s:
            raise RuntimeError("QEMU slot stayed busy")
        print("[fps_lab] QEMU busy, waiting", flush=True)
        time.sleep(30)


def emulate(run, app, out, timeout):
    import readalong
    import readalong_replay
    steps, marks = steps_for(run)
    readalong.validate(steps)
    dense_from = len(PREFIX)
    original = getattr(readalong_replay, "stock_schedule", readalong_replay.schedule)
    assert schedule(steps) == original(steps), "replay schedule drifted"
    readalong_replay.stock_schedule = original
    readalong_replay.schedule = lambda s: schedule(s, dense_from)
    scen = out / f"scenario-{run}.json"
    scen.write_text(json.dumps(steps))
    argv = [str(scen), "--session-1", "--app", str(app), "--repo", str(REPO), "--timeout", str(timeout)]
    if RUNS[run]["package"]:
        argv += ["--package", str(make_package(out))]
    os.environ["NANO7_LCD_AUDIT"] = "1"
    for attempt in range(120):
        wait_for_qemu_slot()
        try:
            work = readalong.main(argv)
            break
        except (BlockingIOError, RuntimeError) as exc:
            if not isinstance(exc, BlockingIOError) and "slot occupied" not in str(exc):
                raise
            print("[fps_lab] QEMU slot taken, retrying", flush=True)
            time.sleep(30)
    else:
        raise RuntimeError("no QEMU slot")
    guest = next(work.glob("nano7-run-*"))
    (out / f"guest-{run}.txt").write_text(str(guest) + "\n")
    return guest


# ---------------------------------------------------------------- analysis
def merged_trace(guest):
    """Merge every ring snapshot by absolute record index."""
    records, last = {}, None
    for ring in sorted(guest.glob("ring-*.bin"), key=lambda p: int(p.stem.split("-")[1])):
        data = ring.read_bytes()
        magic, index, count, seq = struct.unpack_from("<4I", data)
        if magic != 0x48425452 or not count:
            continue
        for i in range(max(0, count - 256), count):
            tag, a, b = struct.unpack_from("<8sII", data, 16 + i % 256 * 16)
            name = tag.rstrip(b"\0 ")
            name = name.decode() if name.isascii() and name.decode().isprintable() else tag.hex()
            records[i] = (name, a, b)
        last = (index, count)
    if not records:
        raise ValueError(f"no trace rings in {guest}")
    first = min(records)
    lost = first + sum(1 for i in range(first, max(records) + 1) if i not in records)
    body = "".join(f"{t} 0x{a:08x} 0x{b:08x}\n" for i, (t, a, b) in sorted(records.items()))
    header = f"HBTR idx={last[0]} count={last[1]} merged={len(records)} lost={lost}\n"
    return header + body, [records[i] for i in sorted(records)], lost


def lab_bursts(entries):
    bursts, cur = [], None
    for tag, a, b in entries:
        if tag == "RALABT":
            cur = dict(first=a, last=b)
            bursts.append(cur)
        elif cur is not None and tag in ("RALABN", "RALABC", "RALABD", "RALABF"):
            cur[tag] = (a, b)
    return [x for x in bursts if len(x) == 6]


def lcd_frames(guest):
    log = (guest / "boot.err").read_text(errors="replace")
    frames, prev = [], None
    for t, te, n in SCREEN.findall(log):
        path = guest / "frames" / f"screen-{n}.ppm"
        digest = hashlib.blake2b(path.read_bytes(), digest_size=16).digest()
        if digest != prev:
            frames.append((round(float(t) * 1e6), int(te)))
        prev = digest
    return frames


def measure(frames, bursts, down, up, stop):
    shown = [(t, te) for t, te in frames if down <= t <= stop]
    # After release stop at the first pause longer than 150 ms (momentum or
    # settle has ended; a later change is narration, not this gesture).
    kept = []
    for t, te in shown:
        if kept and t > up and te - kept[-1][1] > 9:
            break
        kept.append((t, te))
    row = dict(frames=len(kept))
    if len(kept) >= 2:
        tes = [te for _, te in kept]
        row["fps"] = 60 * (len(tes) - 1) / (tes[-1] - tes[0])
        row["worst_ms"] = max(b - a for a, b in zip(tes, tes[1:])) * 1000 / 60
        end = kept[-1][0]
    else:
        end = up
    hit = [x for x in bursts if x["first"] <= end + 50_000 and x["last"] >= down]
    if hit:
        n = sum(x["RALABN"][0] & 0xffff for x in hit)
        span = sum(max(1, x["last"] - x["first"]) for x in hit)
        row.update(app_frames=n,
                   draw_avg=sum(x["RALABD"][0] * (x["RALABN"][0] & 0xffff) for x in hit) / n / 1000,
                   draw_max=max(x["RALABD"][1] for x in hit) / 1000,
                   flush_avg=sum(x["RALABF"][0] * (x["RALABN"][0] & 0xffff) for x in hit) / n / 1000,
                   flush_max=max(x["RALABF"][1] for x in hit) / 1000,
                   cpu=100 * sum(x["RALABC"][0] for x in hit) / span,
                   cpu_frame_ms=sum(x["RALABC"][0] for x in hit) / n / 1000,
                   cpu_max=max(x["RALABC"][1] for x in hit) / 1000)
        leads = [x["RALABN"][1] for x in hit if x["RALABN"][1] != 0xffffffff]
        row["lead"] = min(leads) if leads else None
    return row


def analyze(run, guest, out):
    import trace_check
    text, entries, lost = merged_trace(guest)
    trace = out / f"trace-{run}.txt"
    trace.write_text(text)
    loaded, _, _ = trace_check.load(trace)
    audio = trace_check.grade(loaded, min_lead_ms=400, require_perf=True, require_hwpos=True)
    steps, marks = steps_for(run)
    spans = {}
    schedule(steps, len(PREFIX), spans)
    frames, bursts = lcd_frames(guest), lab_bursts(entries)
    downs = sorted(b for b, _ in spans.values())
    rows = {}
    for index, label in marks.items():
        down, up = spans[index]
        later = [d for d in downs if d > down]
        stop = min([up + 1_500_000] + [d - 1 for d in later])
        rows[label] = measure(frames, bursts, down, up, stop)
    return dict(rows=rows, lost=lost, underruns=audio.get("underruns"), starves=audio.get("starves"),
                audio=audio.get("status"), min_lead=(audio.get("raperf") or {}).get("worst_min_lead_ms"),
                failures=audio.get("failures"), guest=str(guest), lcd_frames=len(frames))


def fmt(v, spec):
    return "-" if v is None else format(v, spec)


def table(results):
    rows = {}
    for run in sorted(results):
        for label, row in results[run]["rows"].items():
            rows.setdefault(label.replace(" (24 ch)", ""), row) if "24 ch" in label else rows.__setitem__(label, row)
    head = ("| Gesture | Visible fps | Worst gap ms | Draw avg/max ms | Flush avg/max ms "
            "| CPU % | CPU ms/frame (max) | Min lead ms |")
    lines = [head, "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for label in ORDER:
        r = rows.get(label, {})
        lines.append(f"| {label} | {fmt(r.get('fps'), '.2f')} | {fmt(r.get('worst_ms'), '.2f')} | "
                     f"{fmt(r.get('draw_avg'), '.2f')}/{fmt(r.get('draw_max'), '.2f')} | "
                     f"{fmt(r.get('flush_avg'), '.2f')}/{fmt(r.get('flush_max'), '.2f')} | "
                     f"{fmt(r.get('cpu'), '.0f')} | {fmt(r.get('cpu_frame_ms'), '.2f')} "
                     f"({fmt(r.get('cpu_max'), '.2f')}) | {fmt(r.get('lead'), 'd')} |")
    for run in sorted(results):
        x = results[run]
        lines.append(f"run {run}: audio {x['audio']} underruns={x['underruns']} starves={x['starves']} "
                     f"min_lead={x['min_lead']} trace_lost={x['lost']} lcd_changes={x['lcd_frames']}"
                     + (f" failures={x['failures']}" if x.get("failures") else ""))
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", type=Path, help="ReadAlong.zip built with RA_TR_PROFILE=1")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--runs", default="AB")
    ap.add_argument("--timeout", type=int, default=2400)
    ap.add_argument("--keep-frames", action="store_true")
    ap.add_argument("--analyze", action="store_true", help="re-grade guest-*.txt in --out")
    args = ap.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)
    results = {}
    for run in args.runs:
        if args.analyze:
            guest = Path((args.out / f"guest-{run}.txt").read_text().strip())
        else:
            guest = emulate(run, args.app.resolve(), args.out, args.timeout)
        results[run] = analyze(run, guest, args.out)
        (args.out / f"results-{run}.json").write_text(json.dumps(results[run], indent=2))
        if not args.keep_frames and not args.analyze:
            shutil.rmtree(guest / "frames", ignore_errors=True)
    (args.out / "results.json").write_text(json.dumps(results, indent=2))
    text = table(results)
    (args.out / "table.md").write_text(text + "\n")
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
