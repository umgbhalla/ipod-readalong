#!/usr/bin/env python3
"""F13: run a NanoEmu replay with ReadAlong locked to landscape on the RC6 runtime.

NanoEmu only, through the bus (one QEMU slot machine-wide):
  trochia run -- nice -n 15 python3 tools/land_emu.py evidence/emulator/F13/landscape-scenario.json \
      --app dist/ReadAlong.zip --work SCRATCH/guest [--out DIR]

Stages the fixture book like tools/voc_guest.py, stages the RC6 wrapped
resident files (the RC6 resident has the A2 rotation API that a landscape
build needs; the kit's stock resident does not), writes the global
settings.cfg (orientation=landscape, hints off) before boot so the reader
opens in 432 x 240 without a tilt, replays the scenario with the fixed
Session 1 timing model and copies the shots and trace.txt to --out.
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("scenario", type=Path)
ap.add_argument("--app", type=Path, required=True)
ap.add_argument("--work", type=Path, required=True)
ap.add_argument("--out", type=Path)
ap.add_argument("--settings", default="theme=light\norientation=landscape\nhints=0\n")
ap.add_argument("--book", type=Path)
ap.add_argument("--runtime", type=Path,
                default=Path("/Users/zeus/hub/NanoApps-platform/docs/platform/releases/NanoApps-RC6.zip"))
ap.add_argument("--emu", type=Path, default=Path("/Users/zeus/hub/NanoEmu"))
ap.add_argument("--platform", type=Path, default=Path("/Users/zeus/hub/NanoApps-platform"))
ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[1])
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
work = Path(tempfile.mkdtemp(prefix="land-", dir=args.work))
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
pkg = args.book or args.repo / "fixture/dist/the-lantern-keeper"
manifest = json.loads((pkg / "manifest.json").read_text())
if manifest.get("audio"):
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
state = files / "Data/ReadAlong/state"
state.mkdir(parents=True, exist_ok=True)
(state / "settings.cfg").write_text(args.settings)
print("staged runtime", args.runtime.name, version, flush=True)
bootcjs = work / "boot.cjs"
bootcjs.write_text(bootcjs.read_text().replace("../../emulator/tools/", str(ra.TOOLS) + "/"))
try:
    ra.launch(opts, work, steps)
finally:
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
        for f in list(work.glob("nano7-run-*/*.png")) + list(work.glob("*.png")) + [work / "trace.txt"]:
            if f.exists():
                shutil.copyfile(f, args.out / f.name)
print("PASS", work, flush=True)
