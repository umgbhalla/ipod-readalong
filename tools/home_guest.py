#!/usr/bin/env python3
"""home_guest.py - F11c guest proof: the Library swipe out to Home in NanoEmu on RC6.

NanoEmu only, through the bus (one QEMU slot machine-wide):
  trochia run -- nice -n 15 python3 tools/home_guest.py --app dist/ReadAlong.zip \
      --runtime /Users/zeus/hub/NanoApps-platform/docs/platform/releases/NanoApps-RC6.zip \
      --scenario tools/home_guest.json --work SCRATCH/home-guest

Stages the fixture book (a recorded book, so the P8 service narrates) and the
five RC6 wrapped resident files, replays the scenario with the fixed Session 1
timing model, then grades the trace and the mixer output: the launch Home
picture was copied (RAHOMESN 1), the left-edge swipe at the Library completed
a Home slide (RATRANS kind 7, outcome 1; published at unload when RetailOS
takes Home mid-settle) and queued Home once (RAHOME 1), the stock Home path
ran (the app unloaded) and narration went on in the background service
(mixer buffers taken 5 s and more after the release). Prints one JSON
report and writes report.json in the work dir.
"""
import argparse
import csv
import json
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--app", type=Path, required=True)
ap.add_argument("--runtime", type=Path, required=True)
ap.add_argument("--scenario", type=Path, required=True)
ap.add_argument("--work", type=Path, required=True)
ap.add_argument("--book", type=Path)
ap.add_argument("--emu", type=Path, default=Path("/Users/zeus/hub/NanoEmu"))
ap.add_argument("--platform", type=Path, default=Path("/Users/zeus/hub/NanoApps-platform"))
ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[1])
ap.add_argument("--live", action="store_true", help="QMP-driven real-time input instead of the fixed replay")
ap.add_argument("--timeout", type=int, default=1500)
# The fixed-timing replay needs the replay-enabled QEMU (P5-reader.md), as
# tools/voc_guest.py uses: the stock NanoEmu QEMU boots but never delivers the
# scheduled input, so a replay there stalls at the boot screen until timeout.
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
work = Path(tempfile.mkdtemp(prefix="home-", dir=args.work))
print(work, flush=True)
with zipfile.ZipFile(args.app) as z:
    z.extractall(work / "bundle")
app, = (work / "bundle").glob("*.nanoapp")
opts = argparse.Namespace(kit=ra.KIT, repo=args.repo, package=None, app=app, timeout=args.timeout,
                          qemu=args.qemu)
if args.live:
    opts.fixed, opts.read_us, opts.shift = False, 250, 2
else:
    opts.fixed, opts.model = True, SESSION_1
    opts.read_us, opts.shift = SESSION_1["read_us"], SESSION_1["shift"]

ra.stage_bootstrap(opts.kit, work)
boot = args.repo / "emulator-bootstrap"
subprocess.run(["python3", boot / "patch_boot.py", "--kit-boot", opts.kit / "boot.cjs",
                "--out", work / "boot.cjs"], check=True)
pkg = args.book or args.repo / "fixture/dist/the-lantern-keeper"
pkg, manifest = ra.prepare_book(pkg, work / "rec", args.repo)
subprocess.run(["python3", boot / "stage_demo.py", "--base-disk", opts.kit / "nanoapps-disk/Files",
                "--app", app, "--package", pkg, "--out", work / "Files", "--no-mock",
                "--no-autolaunch", "--no-autoopen"], check=True)
files = work / "Files"
(files / ra.PATH.lstrip("/")).write_bytes(ra.RESERVED)
with zipfile.ZipFile(args.runtime) as z:
    version = json.loads(z.read("build.json"))["resident_version"]
    for name in ("resident", "audiod", "positiond", "resumed", "speechd"):
        key = "Library/%s.hbapp" % name
        slot = z.read(key)
        assert validate_slot(slot)[1] == version
        (files / key).write_bytes(slot)
print("staged runtime", args.runtime.name, version, "book", manifest["book"]["id"], flush=True)
bootcjs = work / "boot.cjs"
bootcjs.write_text(bootcjs.read_text().replace("../../emulator/tools/", str(ra.TOOLS) + "/"))
ra.launch(opts, work, steps)

trace = (work / "trace.txt").read_text().splitlines()


def events(tag):
    out = []
    for row in trace:
        p = row.split()
        if len(p) == 3 and p[0] == tag:
            out.append((int(p[1], 16), int(p[2], 16)))
    return out


rows = []
csvp = work / "out.wav.csv"
if csvp.exists():
    with csvp.open() as f:
        rows = list(csv.DictReader(f))
last_frame = max((int(r["frame"]) for r in rows), default=0)
RA_TR_HOME = 7           # ui/ra_transition.h
home_slides = [(a, b) for a, b in events("RATRANS") if a & 15 == RA_TR_HOME]
# Guest time of the Home swipe's release: the last touch-up of the schedule
# (the replay runs on these virtual deadlines; the mixer log uses guest ns).
import readalong_replay  # noqa: E402
ups = [r[0] for r in readalong_replay.schedule(steps) if r[1] == "touch" and r[4] == 0]
home_us = ups[-1]
takes = [int(r["guest_ns"]) // 1000 for r in rows if r["event"] == "take"]
after = [t for t in takes if t > home_us]
gaps = sum(1 for r in rows if r["event"] in ("gap", "empty") and int(r["guest_ns"]) // 1000 > home_us)
report = dict(
    work=str(work), runtime=version, book=manifest["book"]["id"],
    snapshot=events("RAHOMESN"), home=events("RAHOME"), home_slides=home_slides,
    unload=events("UNLOAD"), launches=events("LAUNCH"), opens=events("RAOPEN"),
    p8open=events("P8OPEN"), bg=events("BGSTART") + events("BGPOS"),
    fps=events("RAFPS"), heap=events("RATRHEAP"), swipes=events("RASWIPE"),
    mixer_last_s=round(last_frame / 44100, 2), mixer_events=len(rows),
    home_release_s=round(home_us / 1e6, 2), takes_before_home=len(takes) - len(after),
    takes_after_home=len(after), last_take_s=round(max(takes, default=0) / 1e6, 2), gaps_after_home=gaps,
    shots=sorted(p.name for p in next(work.glob("nano7-run-*")).glob("*.png")))
checks = dict(
    snapshot_copied=any(a == 1 for a, _ in report["snapshot"]),
    home_requested_once=[a for a, _ in report["home"]] == [1],
    home_slide_done=any((a >> 4) & 15 == 1 for a, _ in home_slides),
    app_left=bool(report["unload"]),
    narrating_before_home=report["takes_before_home"] > 0,
    # The P8 service keeps narrating at Home: buffers still taken 5 s on.
    narrating_at_home=bool(after) and max(after) - home_us >= 5000000)
report["checks"] = checks
(work / "report.json").write_text(json.dumps(report, indent=2) + "\n")
print(json.dumps(report))
sys.exit(0 if all(checks.values()) else 1)
