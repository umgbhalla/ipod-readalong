#!/usr/bin/env python3
"""F13: run a NanoEmu replay with ReadAlong locked to landscape.

Stages the guest like NanoEmu's readalong.py, then writes the global
settings.cfg (orientation=landscape) before boot, so the reader opens in
432 x 240 without a tilt. Run it through `trochia run --` (one QEMU at a
time). Usage: tools/land_emu.py SCENARIO --app ZIP [--out DIR]
"""
import argparse
import shutil
import sys
import tempfile
from pathlib import Path
import json

NANOEMU = Path("/Users/zeus/hub/NanoEmu-codex")
sys.path.insert(0, str(NANOEMU / "emulator/tools"))
import readalong as ra  # noqa: E402


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("scenario", type=Path)
    p.add_argument("--app", type=Path, required=True)
    p.add_argument("--settings", default="theme=light\norientation=landscape\nhints=0\n")
    p.add_argument("--out", type=Path)
    p.add_argument("--timeout", type=int, default=240)
    a = p.parse_args()
    steps = json.loads(a.scenario.read_text())
    ra.validate(steps)
    args = argparse.Namespace(kit=ra.KIT.resolve(), repo=Path(__file__).resolve().parents[1], app=a.app.resolve(),
                              package=None, cache_book=False, fixed=False, shift=2, read_us=250,
                              timeout=a.timeout, qemu=ra.ROOT / "emulator/vendor/qemu-9.1.2/build/qemu-system-arm")
    work = Path(tempfile.mkdtemp(prefix="ra-f13-", dir=ra.ROOT / "runs"))
    print("Run", work, flush=True)
    ra.stage(args, work)
    state = work / "Files/Data/ReadAlong/state"
    state.mkdir(parents=True, exist_ok=True)
    (state / "settings.cfg").write_text(a.settings)
    # Launch ReadAlong straight from the resident (the home-grid taps of the
    # older scenarios now land on another app in this kit).
    (work / "Files/Apps/.autolaunch").write_text("hb.readalong\n")
    ra.launch(args, work, steps)
    if a.out:
        a.out.mkdir(parents=True, exist_ok=True)
        for f in list(work.glob("*.png")) + [work / "trace.txt"]:
            if f.exists():
                shutil.copyfile(f, a.out / f.name)
    print("PASS", work, flush=True)


if __name__ == "__main__":
    main()
