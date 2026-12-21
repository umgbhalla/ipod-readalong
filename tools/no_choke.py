#!/usr/bin/env python3
"""Play each package to EOF on the host using the app decoder and simulated SFX clock."""
import argparse
import csv
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile

if __package__:
    from . import stream_prep
else:
    import stream_prep

ROOT = Path(__file__).resolve().parents[1]
PLAYER = ROOT / "mock/build/test-book"
sys.path.insert(0, str(ROOT / "host"))
import readalong_pack as hp


def prepare(package, work):
    """Use shipped segments directly. Stage a stream only for source-only packages."""
    info = hp.validate_reader_package(str(package))
    if len(info["audio_files"]) != 1:
        raise ValueError("expected one continuous recording")
    track = info["audio_files"][0]
    if track["stream"]:
        return package, info
    if not track["present"]:
        raise ValueError("no recording or segments supplied")
    for item in package.iterdir():
        if item.name not in ("audio", "manifest.json"):
            (work / item.name).symlink_to(item.resolve())
    manifest = json.loads((package / "manifest.json").read_bytes())
    audio = manifest["audio"]["files"][0]
    original = package / audio.pop("file")
    audio["stream"] = stream_prep.prepare(original, work / "audio")
    (work / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    return work, hp.validate_reader_package(str(work))


def grade(output, info, speed):
    """Check full coverage independently of the C harness's per-tick assertions."""
    rows = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(io.StringIO(output))]
    if not rows:
        raise ValueError("missing playback samples")
    last = rows[-1]
    stream = info["audio_files"][0]["stream"]
    errors = []
    if (abs(last["position_ms"] - stream["duration_ms"]) > 1 or
            abs(last["played_ms"] * speed - stream["duration_ms"] * 100) > 200 or
            last["segments"] + 1 != stream["segment_count"] or
            last["chapter"] != len(info["chapters"])):
        errors.append("incomplete playback")
    if (rows[0]["played_ms"] >= 5000 or
            any(not 0 < b["played_ms"] - a["played_ms"] <= 5500 for a, b in zip(rows, rows[1:]))):
        errors.append("missing or disordered samples")
    heap = min(r["largest_free"] for r in rows)
    lv_heap = min(r["lv_largest"] for r in rows)
    if not heap or heap != max(r["largest_free"] for r in rows) or not lv_heap:
        errors.append("heap exhausted or largest audio block changed")
    for key in ("underruns", "starves", "overflow"):
        if any(r[key] for r in rows):
            errors.append(key)
    if max(r["max_drift_ms"] for r in rows) > 1:
        errors.append("position drift")
    lead = min((r["min_lead_ms"] for r in rows if r["lead_samples"]), default=None)
    loop = max(r["max_loop_us"] for r in rows)
    tick = max(r["max_tick_us"] for r in rows)
    if lead is None or lead == 0xffffffff or not loop or not tick:
        errors.append("insufficient refill measurements")
        lead = None
    elif lead < 400 or lead * 1000 <= 2 * loop + tick:
        # app/ra_audio_out.c builds one PCM block in two pulls.
        errors.append("insufficient audio lead")
    return dict(errors=errors, played_ms=last["played_ms"], samples=len(rows),
                lead_ms=lead, underruns=last["underruns"], starves=last["starves"],
                worst_loop_us=loop, worst_tick_us=tick, host_work_us=last["max_host_us"],
                heap_bytes=heap, lv_largest_bytes=lv_heap, lv_frag_pct=max(r["lv_frag"] for r in rows),
                drift_ms=last["max_drift_ms"], segments=last["segments"] + 1)


def play(package, speed):
    with tempfile.TemporaryDirectory(prefix="readalong-soak-") as tmp:
        root, info = prepare(package, Path(tmp))
        run = subprocess.run([str(PLAYER), str(speed)], cwd=root, capture_output=True, text=True)
        if not run.stdout.strip() or len(run.stdout.splitlines()) < 2:
            raise ValueError(run.stderr.strip() or f"player exited {run.returncode}")
        result = grade(run.stdout, info, speed)
        if run.returncode or "PASS ticks=" not in run.stderr:
            result["errors"].append(run.stderr.strip() or f"player exited {run.returncode}")
        result["source"] = "segments" if root == package else "temporary stream"
        return result


def main(argv=None):
    parser = argparse.ArgumentParser(prog="tools/gate soak", description=__doc__)
    parser.add_argument("packages", type=Path, nargs="+", metavar="PACKAGE")
    parser.add_argument("--speed", type=int, choices=(50, 100, 200), default=100, help="percent of normal speed")
    args = parser.parse_args(argv)
    try:
        subprocess.run(["make", "-s", "-C", str(ROOT / "mock"), "-j2", "SDLRENDER=software",
                        str(PLAYER)], check=True)
    except (OSError, subprocess.CalledProcessError) as exc:
        print(f"FAIL building the host player ({exc})", file=sys.stderr)
        return 1
    failed = False
    for package in args.packages:
        try:
            result = play(package.resolve(), args.speed)
        except (OSError, ValueError, KeyError, TypeError, csv.Error, hp.PackError,
                subprocess.CalledProcessError, stream_prep.Mp3Error) as exc:
            result = dict(errors=[str(exc)], lead_ms=None, underruns=None,
                          worst_loop_us=None, heap_bytes=None)
        failed |= bool(result["errors"])
        status = "FAIL" if result["errors"] else "PASS"
        print(f"{status} host simulation {package.name} {args.speed}% {json.dumps(result)}", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
