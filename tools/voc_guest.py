#!/usr/bin/env python3
"""voc_guest.py - run ReadAlong with Vocalizer books in NanoEmu on the RC6 runtime.

NanoEmu only, through the bus (one QEMU slot machine-wide):
  trochia run -- nice -n 15 python3 tools/voc_guest.py --app dist/ReadAlong.zip \
      --runtime /Users/zeus/hub/NanoApps-platform/docs/platform/releases/NanoApps-RC6.zip \
      --book OUT/hamming-voice [--book fixture/dist/the-lantern-keeper] \
      --scenario tools/voc_guest.json --work SCRATCH/guest

Stages the books into the ReadAlong Library (a recorded book goes through the
emulator's stream_prep like every other run), stages the five RC6 wrapped
resident files (resident, audiod, positiond, resumed, speechd), replays the
scenario with the fixed Session 1 timing model, then grades the trace and the
mixer output. Prints one JSON report and writes report.json in the work dir.
"""
import argparse
import csv
import json
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--app", type=Path, required=True)
ap.add_argument("--runtime", type=Path, required=True)
ap.add_argument("--book", type=Path, action="append", required=True)
ap.add_argument("--scenario", type=Path, required=True)
ap.add_argument("--work", type=Path, required=True)
ap.add_argument("--emu", type=Path, default=Path("/Users/zeus/hub/NanoEmu"))
ap.add_argument("--platform", type=Path, default=Path("/Users/zeus/hub/NanoApps-platform"))
ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[1])
# The fixed-timing replay needs the replay-enabled QEMU (P5-reader.md).
ap.add_argument("--qemu", type=Path,
                default=Path("/Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm"))
args = ap.parse_args()

sys.path[:0] = [str(args.emu / "emulator/tools"), str(args.platform / "tools")]
import readalong as ra  # noqa: E402
from readalong_perf import SESSION_1  # noqa: E402
from wrap_resident_slot import validate_slot  # noqa: E402

steps = json.loads(args.scenario.read_text())
ra.validate(steps)
args.work.mkdir(parents=True, exist_ok=True)
work = Path(tempfile.mkdtemp(prefix="voc-", dir=args.work))
print(work, flush=True)
with zipfile.ZipFile(args.app) as z:
    z.extractall(work / "bundle")
app, = (work / "bundle").glob("*.nanoapp")
opts = argparse.Namespace(kit=ra.KIT, repo=args.repo, package=None, app=app, timeout=1500, qemu=args.qemu)
opts.fixed, opts.model = True, SESSION_1
opts.read_us, opts.shift = SESSION_1["read_us"], SESSION_1["shift"]

ra.stage_bootstrap(opts.kit, work)
boot = args.repo / "emulator-bootstrap"
subprocess.run(["python3", boot / "patch_boot.py", "--kit-boot", opts.kit / "boot.cjs",
                "--out", work / "boot.cjs"], check=True)
staged = []
for i, pkg in enumerate(args.book):
    manifest = json.loads((pkg / "manifest.json").read_text())
    if manifest.get("audio"):
        pkg, manifest = ra.prepare_book(pkg, work / ("rec%d" % i), args.repo)
    staged.append((pkg, manifest["book"]["id"], manifest.get("narration")))
first = staged[0][0]
subprocess.run(["python3", boot / "stage_demo.py", "--base-disk", opts.kit / "nanoapps-disk/Files",
                "--app", app, "--package", first, "--out", work / "Files", "--no-mock",
                "--no-autolaunch", "--no-autoopen"], check=True)
books = work / "Files/Data/ReadAlong/books"
for pkg, book, _ in staged[1:]:
    shutil.copytree(pkg, books / book)
files = work / "Files"
(files / ra.PATH.lstrip("/")).write_bytes(ra.RESERVED)
with zipfile.ZipFile(args.runtime) as z:
    version = json.loads(z.read("build.json"))["resident_version"]
    for name in ("resident", "audiod", "positiond", "resumed", "speechd"):
        key = "Library/%s.hbapp" % name
        slot = z.read(key)
        assert validate_slot(slot)[1] == version
        (files / key).write_bytes(slot)
print("staged runtime", args.runtime.name, version, "books", [b for _, b, _ in staged], flush=True)
bootcjs = work / "boot.cjs"
bootcjs.write_text(bootcjs.read_text().replace("../../emulator/tools/", str(ra.TOOLS) + "/"))
ra.launch(opts, work, steps)

# ---- grade ------------------------------------------------------------------
trace = (work / "trace.txt").read_text().splitlines()


def events(tag):
    out = []
    for row in trace:
        p = row.split()
        if len(p) == 3 and p[0] == tag:
            out.append((int(p[1], 16), int(p[2], 16)))
    return out


run, = work.glob("nano7-run-*")
rows = []
csvp = work / "out.wav.csv"
if csvp.exists():
    with csvp.open() as f:
        rows = list(csv.DictReader(f))
kinds = {}
for r in rows:
    kinds[r["event"]] = kinds.get(r["event"], 0) + 1
report = dict(
    work=str(work), runtime=version, books=[b for _, b, _ in staged],
    launches=len(events("LAUNCH")), opens=events("RAOPEN"),
    p5marks=events("P5MARK"), p5state=events("P5STATE"), sayfail=events("SAYFAIL"),
    saystart=events("SAYSTART"), sayload=events("SAYLOAD"), sayaway=events("SAYAWAY"),
    p5attach=events("P5ATTACH"), ralibx=events("RALIBX"), saykey=events("SAYKEY"),
    mixer_events=kinds, shots=sorted(p.name for p in run.glob("*.png")))
(work / "report.json").write_text(json.dumps(report, indent=2) + "\n")
print(json.dumps(report))
