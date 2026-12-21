#!/usr/bin/env python3
"""emu_audio_check.py: play ReadAlong with real audio in NanoEmu and grade it (S6).

Emulator only: never flashes firmware and never talks to a physical iPod.

Steps
  1. Build a segmented-stream copy of the book package in the work dir (the
     fixture is a legacy single-file package, which MOCK_CLOCK=0 cannot play).
  2. Stage a private disk (base NanoApps disk + dist/ReadAlong.zip + package,
     no demo clock, .autoopen on) and boot NanoEmu headless with PCM capture
     (PCM=<work>/pcm.wav records every byte the guest DMA writes to I2S0).
  3. tools/emu_audio_check.cjs taps into ReadAlong (run_demo.sh sequence),
     lets .autoopen start playback, plays --play-s seconds, samples
     {guest us, PCM bytes} every second and polls the resident trace ring out
     of guest RAM over QMP. The ring lives only in RAM: lasttrace.bin is only
     written after a panic reboot, and the per-run disk image is never copied
     back, so "the trace from the staged disk" does not exist. RAM is the source.
  4. Grades:
       audio   the capture must hold non-silent PCM; otherwise exit 3
               ("no I2S audio": SFX path not modelled or not playing)
       gaps    runs of exact digital zero >= --gap-ms between the first and last
               non-silent sample of the continuous play window
       rate    PCM bytes per guest second while playing, vs. 4 x sample rate
       trace   tools/trace_check.py on the merged ring (its exit code folds in)

Outputs (OUT, default evidence/emulator/audio-check-<ts>): report.json,
trace.txt, trace-ring.bin, events.jsonl, end.png, emulator-run.log. Big files
(staged disk, package copy, pcm.wav) stay in the work dir (--work, default a
temp dir).

Exit: 0 pass, 1 fail, 2 setup error, 3 no I2S audio captured.

Examples
  tools/emu_audio_check.py --dry-run          # build package + staging only
  tools/emu_audio_check.py --play-s 20 --pause-test
  tools/emu_audio_check.py --analyze OUT_DIR  # re-grade a finished run
"""
from __future__ import annotations

import argparse
import array
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
DEFAULT_KIT = Path("/Users/zeus/hub/NanoEmu/runs/retailos-working-v2")
sys.path.insert(0, str(HERE))


def log(*a):
    print("[emu_audio_check]", *a, flush=True)


# ---------------------------------------------------------------- package
def build_stream_package(src: Path, dst: Path, frames_per_segment: int, ffmpeg: str) -> dict:
    """Copy a package and give its first audio file a segmented stream."""
    import stream_prep
    m = json.loads((src / "manifest.json").read_text(encoding="utf-8"))
    entry = m["audio"]["files"][0]
    if entry.get("stream", {}).get("segment_count"):
        if dst.exists():
            shutil.rmtree(dst)
        shutil.copytree(src, dst)
        return entry["stream"]
    audio_rel = entry.get("file")
    if not audio_rel or not (src / audio_rel).is_file():
        raise SystemExit("package %s has neither a stream nor an audio file" % src)
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(src, dst, ignore=shutil.ignore_patterns("*.mp3", "*.m4a", "*.wav"))
    meta = stream_prep.prepare(src / audio_rel, dst / "audio", frames_per_segment=frames_per_segment,
                               ffmpeg=ffmpeg)
    entry = dict(entry)
    entry.pop("file", None)
    entry["original_file"] = Path(audio_rel).name
    entry["stream"] = meta
    m["audio"]["files"][0] = entry
    (dst / "manifest.json").write_text(json.dumps(m, indent=2) + "\n", encoding="utf-8")
    if not meta.get("segment_count"):
        raise SystemExit("stream_prep produced no segments")
    return meta


# ---------------------------------------------------------------- PCM analysis
def read_pcm(path: Path, default_rate: int = 44100):
    """Return (samples array('h') interleaved stereo, rate, channels)."""
    data = path.read_bytes() if path.exists() else b""
    rate, ch, off = default_rate, 2, 0
    if data[:4] == b"RIFF" and data[8:12] == b"WAVE":
        p = 12
        while p + 8 <= len(data):
            cid, size = data[p:p + 4], int.from_bytes(data[p + 4:p + 8], "little")
            if cid == b"fmt ":
                ch = int.from_bytes(data[p + 10:p + 12], "little") or 2
                r = int.from_bytes(data[p + 12:p + 16], "little")
                if 8000 <= r <= 96000:
                    rate = r
            if cid == b"data":
                off = p + 8      # size may be unpatched (0) if QEMU was killed; read to EOF
                break
            p += 8 + size
        else:
            off = 44
    body = data[off:]
    body = body[: len(body) - (len(body) % (2 * ch))]
    pcm = array.array("h")
    pcm.frombytes(body)
    if sys.byteorder != "little":
        pcm.byteswap()
    return pcm, rate, ch, off


def find_gaps(pcm, rate, ch, start_frame, end_frame, gap_ms):
    """Exact-zero runs >= gap_ms between the first and last loud frame of
    [start_frame, end_frame). Returns (gaps, first_loud, last_loud, peak)."""
    n = min(end_frame, len(pcm) // ch)
    start_frame = max(0, start_frame)
    min_run = max(1, rate * gap_ms // 1000)
    first = last = None
    peak = 0
    gaps, run, run_start = [], 0, 0
    for i in range(start_frame, n):
        loud = False
        for c in range(ch):
            v = pcm[i * ch + c]
            if v:
                loud = True
                av = -v if v < 0 else v
                if av > peak:
                    peak = av
        if loud:
            if first is None:
                first = i
            elif run >= min_run:
                gaps.append({"at_s": round(run_start / rate, 3), "ms": round(run * 1000.0 / rate, 1)})
            last = i
            run = 0
        else:
            if run == 0:
                run_start = i
            run += 1
    return gaps, first, last, peak


def load_events(path: Path):
    if not path.exists():
        return []
    out = []
    for line in path.read_text().splitlines():
        try:
            out.append(json.loads(line))
        except ValueError:
            pass
    return out


def scroll_report(trace_txt: Path) -> dict:
    """F12: RASCROLL a = frames | worst_gap_ms << 16, b = ms | kind << 28;
    RASCRLD a = min audio lead in ms (0xffffffff none), b = distance px."""
    eps, leads = [], []
    if trace_txt.exists():
        for line in trace_txt.read_text(errors="replace").splitlines():
            f = line.split()
            if len(f) < 3 or f[0] not in ("RASCROLL", "RASCRLD"):
                continue
            try:
                a, b = int(f[1], 16), int(f[2], 16)
            except ValueError:
                continue
            if f[0] == "RASCROLL":
                eps.append({"frames": a & 0xFFFF, "worst_ms": a >> 16, "ms": b & 0x0FFFFFFF,
                            "kind": "finger" if b >> 28 == 1 else "glide"})
            elif a != 0xFFFFFFFF:
                leads.append(a)
    frames = sum(e["frames"] for e in eps)
    ms = sum(e["ms"] for e in eps)
    return {
        "episodes": len(eps),
        "frames": frames,
        "fps": round(frames * 1000.0 / ms, 1) if ms else None,
        "worst_frame_ms": max((e["worst_ms"] for e in eps), default=None),
        "min_lead_ms": min(leads) if leads else None,
        "by_kind": {k: sum(1 for e in eps if e["kind"] == k) for k in ("finger", "glide")},
    }


def analyze(out: Path, pcm_path: Path, gap_ms: int, rate_tol: float, trace_args):
    rep = {"out": str(out), "pcm": str(pcm_path), "checks": {}}
    events = load_events(out / "events.jsonl")
    ev = {}
    for e in events:
        ev.setdefault(e["kind"], e)
    pcm, rate, ch, hdr = read_pcm(pcm_path)
    frames = len(pcm) // ch
    rep["pcm_seconds"] = round(frames / rate, 2) if rate else 0
    rep["pcm_rate"] = rate
    bpf = 2 * ch

    def frame_of(e):
        return max(0, (e["pcm_bytes"] - hdr) // bpf) if e else None

    play_lo = frame_of(ev.get("play_begin")) or 0
    if ev.get("audio_flowing"):
        play_lo = min(play_lo, frame_of(ev["audio_flowing"]))
    play_hi = frame_of(ev.get("play_end")) or frames
    gaps, first, last, peak = find_gaps(pcm, rate, ch, 0, play_hi, gap_ms)
    _, _, _, peak_all = find_gaps(pcm, rate, ch, 0, frames, 10 ** 9) if play_hi < frames else (None, None, None, peak)
    rep["peak"] = max(peak, peak_all or 0)
    audio_ok = frames > 0 and rep["peak"] > 0
    rep["checks"]["audio"] = {
        "status": "pass" if audio_ok else "no-audio",
        "detail": ("%.2f s captured, peak %d" % (frames / rate, rep["peak"])) if audio_ok else
                  "no I2S audio: SFX path not modelled or not playing (%d bytes captured)" % (frames * bpf),
    }
    if audio_ok:
        rep["checks"]["gaps"] = {
            "status": "fail" if gaps else "pass",
            "gap_ms": gap_ms, "count": len(gaps), "first": gaps[:20],
            "window_s": [round((first or 0) / rate, 3), round((last or 0) / rate, 3)],
        }
    # rate: bytes per guest second across the play window samples
    samples = [e for e in events if e["kind"] in ("play_begin", "sample", "play_end") and e.get("guest_us")]
    play_end_t = ev.get("play_end", {}).get("t_ms")
    if play_end_t is not None:
        samples = [e for e in samples if e["t_ms"] <= play_end_t]
    samples = [e for e in samples if e["pcm_bytes"] > hdr]
    if audio_ok and len(samples) >= 3:
        a, b = samples[0], samples[-1]
        dus = b["guest_us"] - a["guest_us"]
        expected = rate * bpf
        if dus > 0:
            got = (b["pcm_bytes"] - a["pcm_bytes"]) * 1e6 / dus
            ratio = got / expected
            worst = None
            for x, y in zip(samples, samples[1:]):
                d = y["guest_us"] - x["guest_us"]
                if d > 0:
                    r = (y["pcm_bytes"] - x["pcm_bytes"]) * 1e6 / d / expected
                    worst = r if worst is None else min(worst, r)
            rep["checks"]["rate"] = {
                "status": "pass" if abs(ratio - 1) <= rate_tol else "fail",
                "bytes_per_guest_s": round(got), "expected": expected, "ratio": round(ratio, 4),
                "worst_1s_ratio": None if worst is None else round(worst, 4),
            }
    elif audio_ok:
        rep["checks"]["rate"] = {"status": "skip", "detail": "not enough guest-clock samples"}
    if ev.get("resume_tap") and audio_ok:
        after = [e for e in events if e["kind"] == "sample" and e["t_ms"] > ev["resume_tap"]["t_ms"]]
        grew = len(after) >= 2 and after[-1]["pcm_bytes"] > ev["resume_tap"]["pcm_bytes"] + 8192
        rep["checks"]["resume"] = {"status": "pass" if grew else "fail",
                                   "detail": "PCM kept flowing after resume" if grew else "no PCM after resume"}
    # trace
    trace = out / "trace.txt"
    if trace.exists():
        p = subprocess.run([sys.executable, str(HERE / "trace_check.py"), str(trace), "--json", *trace_args],
                           capture_output=True, text=True)
        try:
            tr = json.loads(p.stdout)
        except ValueError:
            tr = {"status": "error", "stderr": p.stderr.strip()[-400:]}
        status = {0: "pass", 1: "fail"}.get(p.returncode, "nodata")
        rep["checks"]["trace"] = {"status": status, "exit": p.returncode,
                                  "failures": tr.get("failures"), "warnings": tr.get("warnings"),
                                  "rate": (tr.get("speed") or {}).get("rate"),
                                  "underruns": tr.get("underruns"), "tags": tr.get("tags")}
    else:
        rep["checks"]["trace"] = {"status": "nodata", "detail": "no trace.txt (ring not read)"}
    ring_ev = [e for e in events if e["kind"].startswith("ring_")]
    if ring_ev:
        rep["ring_events"] = ring_ev[:5]

    st = [c["status"] for c in rep["checks"].values()]
    if rep["checks"]["audio"]["status"] == "no-audio":
        rep["status"], code = "no-audio", 3
    elif any(s in ("fail", "nodata", "error") for s in st):
        rep["status"], code = "fail", 1
    else:
        rep["status"], code = "pass", 0
    return rep, code


def print_report(rep):
    log("result:", rep["status"].upper())
    for name, c in rep["checks"].items():
        extra = {k: v for k, v in c.items() if k not in ("status", "tags", "warnings")}
        log("  %-7s %-8s %s" % (name, c["status"], json.dumps(extra)[:400]))
        for w in c.get("warnings") or []:
            log("          warn: " + w)


# ---------------------------------------------------------------- run
def build_running():
    """True when trochia shows an unfinished app build (another agent)."""
    if not shutil.which("trochia"):
        return False
    try:
        p = subprocess.run(["trochia", "runs"], capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return False
    for line in p.stdout.splitlines():
        if "exit=" not in line and ("build_nanoapp" in line or "ReadAlong" in line):
            return True
    return False


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kit", type=Path, default=Path(os.environ.get("KIT", DEFAULT_KIT)))
    ap.add_argument("--app", type=Path, default=REPO / "dist" / "ReadAlong.zip")
    ap.add_argument("--package", type=Path, default=REPO / "fixture" / "dist" / "the-lantern-keeper")
    ap.add_argument("--out", type=Path, default=None, help="small artifacts (default evidence/emulator/audio-check-<ts>)")
    ap.add_argument("--work", type=Path, default=None, help="big artifacts: stage disk, package, pcm.wav (default temp dir)")
    ap.add_argument("--play-s", type=int, default=20, help="seconds of continuous play to grade (default 20)")
    ap.add_argument("--pause-test", action="store_true", help="after the play window, tap Pause, wait 3 s, tap Play")
    ap.add_argument("--scroll-test", action="store_true",
                    help="F12: drag, fling, catch and overscroll the reader while playing; report RASCROLL fps and min lead")
    ap.add_argument("--gap-ms", type=int, default=20, help="digital-silence run that counts as a dropout (default 20)")
    ap.add_argument("--rate-tol", type=float, default=0.05, help="PCM byte-rate tolerance (default 0.05)")
    ap.add_argument("--frames-per-segment", type=int, default=256,
                    help="MP3 frames per stream segment (default 256 = 6.7 s, several crossings in 20 s)")
    ap.add_argument("--ffmpeg", default=shutil.which("ffmpeg") or "/opt/homebrew/bin/ffmpeg")
    ap.add_argument("--host-audio", action="store_true", help="also play through CoreAudio (HOST_AUDIO=1)")
    ap.add_argument("--boot-timeout", type=int, default=90, help="seconds to wait for the emulator (default 90)")
    ap.add_argument("--trace-arg", action="append", default=[], help="extra argument for trace_check.py (repeatable)")
    ap.add_argument("--force", action="store_true", help="run even if trochia shows an app build in progress")
    ap.add_argument("--dry-run", action="store_true", help="build the package and stage the disk, do not boot")
    ap.add_argument("--analyze", type=Path, default=None, metavar="OUT", help="only re-grade a finished OUT dir")
    args = ap.parse_args(argv)

    if args.analyze:
        rp = args.analyze / "report.json"
        pcm = Path(json.loads(rp.read_text())["pcm"]) if rp.exists() else args.analyze / "pcm.wav"
        rep, code = analyze(args.analyze, pcm, args.gap_ms, args.rate_tol, args.trace_arg)
        (args.analyze / "report.json").write_text(json.dumps(rep, indent=2) + "\n")
        print_report(rep)
        return code

    kit = args.kit.resolve()
    qemu = kit / "NanoEmu-fixed.app/Contents/MacOS/qemu-system-arm"
    base_disk = kit / "nanoapps-disk/Files"
    for p, what in ((qemu, "QEMU"), (base_disk / "Apps", "NanoApps base disk"), (args.app, "ReadAlong app (run app/build_nanoapp.sh)"),
                    (args.package / "manifest.json", "book package")):
        if not p.exists():
            log("missing %s: %s" % (what, p))
            return 2
    if build_running() and not args.force and not args.dry_run:
        log("an app build is in progress (trochia runs); rerun when it finishes or pass --force")
        return 2

    ts = time.strftime("%Y%m%d-%H%M%S")
    out = (args.out or REPO / "evidence" / "emulator" / ("audio-check-" + ts)).resolve()
    work = (args.work or Path(tempfile.mkdtemp(prefix="emu_audio_check-"))).resolve()
    out.mkdir(parents=True, exist_ok=True)
    work.mkdir(parents=True, exist_ok=True)
    log("out:", out)
    log("work:", work)

    pkg = work / "pkg"
    meta = build_stream_package(args.package.resolve(), pkg, args.frames_per_segment, args.ffmpeg)
    log("stream package: %d segments x %d frames, %d ms" % (meta["segment_count"], meta["frames_per_segment"], meta["duration_ms"]))
    stage = work / "stage"
    boot = REPO / "emulator-bootstrap"
    subprocess.run([sys.executable, str(boot / "stage_demo.py"), "--base-disk", str(base_disk), "--app", str(args.app.resolve()),
                    "--package", str(pkg), "--out", str(stage), "--no-autolaunch", "--no-mock"], check=True)
    if args.dry_run:
        log("dry run: package and stage ready; emulator not started")
        log("would run: cd %s && NANO7_FILES=%s NO_WEB=1 SCREEN=none HOST_AUDIO=%d PCM=%s NANO7_RTC=snapshot ICOUNT=off MS=... "
            "node boot-nanoapps-bootstrap.cjs ..." % (kit, stage, int(args.host_audio), work / "pcm.wav"))
        return 0
    subprocess.run(["make", "-s", "-C", str(boot)], check=True, stdout=subprocess.DEVNULL)
    subprocess.run([sys.executable, str(boot / "build_blob.py"), "--out-dir", str(kit / "nanoapps-bootstrap")], check=True)
    subprocess.run([sys.executable, str(boot / "patch_boot.py"), "--kit-boot", str(kit / "boot.cjs"),
                    "--out", str(kit / "boot-nanoapps-bootstrap.cjs")], check=True)

    pcm = work / "pcm.wav"
    if pcm.exists():
        pcm.unlink()
    backstop_ms = (args.boot_timeout + 40 + args.play_s + (12 if args.pause_test else 0) + 30) * 1000
    env = dict(os.environ, NANO7_FILES=str(stage), NO_WEB="1", SCREEN="none", HOST_AUDIO="1" if args.host_audio else "0",
               PCM=str(pcm), NANO7_RTC="snapshot", ICOUNT="off", MS=str(backstop_ms))
    run_log = out / "emulator-run.log"
    lf = open(run_log, "w")
    proc = subprocess.Popen(["node", "boot-nanoapps-bootstrap.cjs", str(qemu), str(kit / "NanoInspector-39A10023-SDRAM-32MiB.bin"),
                             str(kit / "Firmware.MSE"), str(kit / "bootrom-vrom.bin")],
                            cwd=str(kit), env=env, stdout=lf, stderr=subprocess.STDOUT, start_new_session=True)
    code = 2
    try:
        run = None
        deadline = time.time() + args.boot_timeout
        while time.time() < deadline and proc.poll() is None:
            text = run_log.read_text(errors="replace")
            for line in text.splitlines():
                if line.startswith("Test directory: "):
                    run = line.split(": ", 1)[1].strip()
            if run and Path(run, "qmp.sock").exists() and "paused T05" in text:
                break
            time.sleep(0.25)
        else:
            log("emulator did not reach the snapshot; see", run_log)
            return 2
        log("run:", run)
        drv = ["node", str(HERE / "emu_audio_check.cjs"), "--kit", str(kit), "--run", run, "--out", str(out),
               "--pcm", str(pcm), "--play-s", str(args.play_s)]
        if args.pause_test:
            drv.append("--pause-test")
        if args.scroll_test:
            drv.append("--scroll-test")
        d = subprocess.run(drv, timeout=args.play_s + 120)
        if d.returncode != 0:
            log("driver failed (exit %d)" % d.returncode)
    finally:
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGTERM)   # boot script stops QEMU, which patches the WAV sizes
            except ProcessLookupError:
                pass
            try:
                proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
        lf.close()
    rep, code = analyze(out, pcm, args.gap_ms, args.rate_tol, args.trace_arg)
    if args.scroll_test:
        rep["scroll"] = scroll_report(out / "trace.txt")
    rep["work"] = str(work)
    rep["stream"] = {k: meta[k] for k in ("segment_count", "frames_per_segment", "duration_ms")}
    tail = [l for l in run_log.read_text(errors="replace").splitlines() if "audio" in l.lower() or "pcm" in l.lower()]
    rep["emulator_audio_lines"] = tail[-5:]
    (out / "report.json").write_text(json.dumps(rep, indent=2) + "\n")
    print_report(rep)
    log("report:", out / "report.json")
    return code


if __name__ == "__main__":
    raise SystemExit(main())
