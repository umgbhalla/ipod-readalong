#!/usr/bin/env python3
"""relaunch_guest.py - launch, Home, relaunch in NanoEmu on RC6 at the device heap.

NanoEmu only, through the bus (one QEMU slot machine-wide):
  trochia run -- nice -n 15 python3 tools/relaunch_guest.py --app dist/ReadAlong.zip \
      --book BOOKDIR [--book BOOKDIR] --state DEVICE_STATE_COPY --cycles 5 \
      --exits play,paused,drawer,settings --work SCRATCH/relaunch

The device refuses a launch when the OS heap's largest free block is under
span + alignment + 256 KB (HEAVYNO in hb_reloc_file.c). The nano reports a
2 MiB block at a fresh launch, so whatever the first run leaves in the heap
decides the second. Here the heap is real: emulator-bootstrap/patch_boot.py
takes ballast at the first load so the largest block is 2 MiB (RA_DEVICE_HEAP)
and every later query is the guest heap's own answer (RA_HEAP_LOG=1 logs each
loader query to boot.log). --heap-free caps the total free heap at launch as
well (RA_DEVICE_HEAP_FREE).

Each cycle: tap the Home icon, open the first Library book, start narration,
then leave by the cycle's exit (play: Home while playing; paused: Home
paused; drawer / settings: Home with that panel open; slide: Home during a
Library slide) and press Home. Grades every load: PASS needs one load per
cycle, no HEAVYNO/HEAVYREF, no out-of-memory screen, every block query at or
above the gate, and a book opened and played in every cycle. Prints one JSON report, writes report.json, and deletes the
guest disk and RAM images (--keep keeps them).
"""
import argparse
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("--app", type=Path, required=True)
ap.add_argument("--book", type=Path, action="append", required=True)
ap.add_argument("--state", type=Path, help="copy of the device's Data/ReadAlong/state")
ap.add_argument("--orientation", choices=("keep", "portrait", "landscape"), default="keep",
                help="rewrite orientation= in the staged settings.cfg")
ap.add_argument("--cycles", type=int, default=5)
ap.add_argument("--exits", default="play", help="comma list, used in turn: play,paused,drawer,settings,slide")
ap.add_argument("--heap-free", type=int, default=0, help="cap the total free heap at launch (bytes)")
ap.add_argument("--device-heap", type=int, default=2 * 1024 * 1024,
                help="largest free block at the first launch (the nano: 2 MiB fresh, 1 MiB after some use)")
ap.add_argument("--fragment", action="store_true",
                help="cut the free heap into pinned pieces that each read --device-heap (a nano after some use)")
ap.add_argument("--work", type=Path, required=True)
ap.add_argument("--keep", action="store_true")
ap.add_argument("--runtime", type=Path,
                default=Path("/Users/zeus/hub/NanoApps-platform/docs/platform/releases/NanoApps-RC6.zip"))
ap.add_argument("--emu", type=Path, default=Path("/Users/zeus/hub/NanoEmu"))
ap.add_argument("--platform", type=Path, default=Path("/Users/zeus/hub/NanoApps-platform"))
ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[1])
ap.add_argument("--timeout", type=int, default=3000)
ap.add_argument("--qemu", type=Path,
                default=Path("/Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm"))
args = ap.parse_args()

sys.path[:0] = [str(args.emu / "emulator/tools"), str(args.platform / "tools")]
import readalong as ra  # noqa: E402
from readalong_perf import SESSION_1  # noqa: E402
from wrap_resident_slot import validate_slot  # noqa: E402

ICON = ["tap", 180, 215, 180]          # ReadAlong on the Home page reached below
BOOK = ["tap", 120, 100, 160]          # first Library row
EXIT_STEPS = {
    "play": [],
    "paused": [["key", "play-pause", 210], ["wait", 1500]],
    # Reader chrome: tap the page for the bar, the bar's Contents for the drawer.
    "drawer": [["tap", 120, 422, 160], ["wait", 900], ["tap", 120, 398, 160], ["wait", 1500]],
    "settings": [["tap", 120, 422, 160], ["wait", 900], ["tap", 215, 410, 160], ["wait", 1500]],
    # Library slide from the left edge, Home pressed while it settles.
    "slide": [["swipe", 4, 214, 200, 214, 400], ["wait", 150]],
}


def scenario(cycles, exits):
    steps = [["wait", 2600], ["tap", 139, 110, 180], ["wait", 700], ["tap", 180, 50, 180], ["wait", 10500]]
    for _ in range(6):
        steps += [["swipe", 210, 216, 25, 216, 350], ["wait", 850]]
    for i in range(cycles):
        how = exits[i % len(exits)]
        steps += [ICON, ["wait", 6000], ["assert-trace", "^.+"], ["shot", "c%d_library.png" % i],
                  BOOK, ["wait", 7000], ["key", "play-pause", 210], ["wait", 4000]]
        steps += EXIT_STEPS[how]
        steps += [["shot", "c%d_%s.png" % (i, how)], ["key", "home", 210], ["wait", 3500],
                  ["assert-trace", "^.+"], ["shot", "c%d_home.png" % i]]
    steps += [ICON, ["wait", 6000], ["assert-trace", "^.+"], ["shot", "final.png"]]
    return steps


exits = [e for e in args.exits.split(",") if e]
for e in exits:
    if e not in EXIT_STEPS:
        sys.exit("unknown exit %s" % e)
steps = scenario(args.cycles, exits)
ra.validate(steps)
args.work.mkdir(parents=True, exist_ok=True)
work = Path(tempfile.mkdtemp(prefix="rl-", dir=args.work))
print(work, flush=True)
with zipfile.ZipFile(args.app) as z:
    z.extractall(work / "bundle")
app, = (work / "bundle").glob("*.nanoapp")
opts = argparse.Namespace(kit=ra.KIT, repo=args.repo, package=None, app=app, timeout=args.timeout, qemu=args.qemu)
opts.fixed, opts.model = True, SESSION_1
opts.read_us, opts.shift = SESSION_1["read_us"], SESSION_1["shift"]
ra.stage_bootstrap(opts.kit, work)
boot = args.repo / "emulator-bootstrap"
env = dict(__import__("os").environ, RA_HEAP_LOG="1", RA_DEVICE_HEAP=str(args.device_heap))
if args.fragment:
    env["RA_DEVICE_HEAP_FRAG"] = "1"
if args.heap_free:
    env["RA_DEVICE_HEAP_FREE"] = str(args.heap_free)
subprocess.run(["python3", boot / "patch_boot.py", "--kit-boot", opts.kit / "boot.cjs", "--out", work / "boot.cjs"],
               check=True, env=env)
subprocess.run(["python3", boot / "stage_demo.py", "--base-disk", opts.kit / "nanoapps-disk/Files",
                "--app", app, "--package", args.book[0], "--out", work / "Files", "--no-mock",
                "--no-autolaunch", "--no-autoopen"], check=True)
files = work / "Files"
books = files / "Data/ReadAlong/books"
for pkg in args.book[1:]:
    bid = json.loads((pkg / "manifest.json").read_text())["book"]["id"]
    shutil.copytree(pkg, books / bid, ignore=shutil.ignore_patterns(".DS_Store", "._*"))
state = files / "Data/ReadAlong/state"
if args.state:
    if state.exists():
        shutil.rmtree(state)
    shutil.copytree(args.state, state, ignore=shutil.ignore_patterns("._*"))
if args.orientation != "keep":
    state.mkdir(parents=True, exist_ok=True)
    cfg = state / "settings.cfg"
    lines = [l for l in (cfg.read_text().splitlines() if cfg.exists() else []) if not l.startswith("orientation=")]
    cfg.write_text("\n".join(lines + ["orientation=" + args.orientation]) + "\n")
(files / ra.PATH.lstrip("/")).write_bytes(ra.RESERVED)
with zipfile.ZipFile(args.runtime) as z:
    version = json.loads(z.read("build.json"))["resident_version"]
    for name in ("resident", "audiod", "positiond", "resumed", "speechd"):
        key = "Library/%s.hbapp" % name
        slot = z.read(key)
        assert validate_slot(slot)[1] == version
        (files / key).write_bytes(slot)
bootcjs = work / "boot.cjs"
bootcjs.write_text(bootcjs.read_text().replace("../../emulator/tools/", str(ra.TOOLS) + "/"))
with zipfile.ZipFile(args.app) as z:
    name, = [n for n in z.namelist() if n.endswith("app.hbapp")]
    h = struct.unpack_from("<6I", z.read(name))
    size = len(z.read(name))
need = max(h[3], size) + h[5] + 256 * 1024
error = None
try:
    ra.launch(opts, work, steps)
except Exception as exc:  # grade what ran
    error = repr(exc)

run = next(work.glob("nano7-run-*"), None)
# Merge the ring snapshots by absolute record number.
records = {}
for ring in sorted(run.glob("ring-*.bin")) if run else []:
    data = ring.read_bytes()
    magic, index, count, seq = struct.unpack_from("<4I", data)
    for i in range(max(0, count - 256), count):
        tag, a, b = struct.unpack_from("<8sII", data, 16 + i % 256 * 16)
        records[i] = (tag.decode("latin-1").rstrip(), a, b)
trace = [records[i] for i in sorted(records)]
(work / "trace-merged.txt").write_text("".join("%s 0x%08x 0x%08x\n" % r for r in trace))
log = (work / "boot.log").read_text(errors="replace") if (work / "boot.log").exists() else ""
loads = [int(m.group(1)) for m in re.finditer(r"^HEAPQ HEAPMAX (\d+)", log, re.M)]
ballast = re.search(r"^HEAPBALLAST (.*)$", log, re.M)
heap = ["%s %d %d" % (t, a, b) for t, a, b in trace if t.startswith(("RAHEAP", "RALVPOOL", "RANOMEM"))]
refused = [t for t, a, b in trace if t in ("HEAVYNO", "HEAVYREF", "APPBUSY")]
# Loading is not enough: every cycle must open its book and play it.
nomem = sum(1 for t, a, b in trace if t == "RANOMEM")
opens = sum(1 for t, a, b in trace if t == "RAHEAPO")
plays = sum(1 for t, a, b in trace if t == "RAPLAY")
launches = sum(1 for t, a, b in trace if t == "LAUNCH")
report = dict(app=str(args.app), cycles=args.cycles, exits=exits, heap_free_cap=args.heap_free,
              device_heap=args.device_heap,
              need=need, ballast=json.loads(ballast.group(1)) if ballast else None,
              load_largest=loads, spare=[l - need for l in loads], refused_in_ring=refused,
              launch_records=launches, no_memory=nomem, books_opened=opens, plays=plays, raheap=heap[-40:], error=error, work=str(work))
ok = (error is None and len(loads) == args.cycles + 1 and all(l >= need for l in loads)
      and loads and not refused
      and not nomem and opens >= args.cycles and plays >= args.cycles)
report["result"] = "PASS" if ok else "FAIL"
(work / "report.json").write_text(json.dumps(report, indent=2))
print(json.dumps(report, indent=2))
if not args.keep:
    shutil.rmtree(work / "Files", ignore_errors=True)
    shutil.rmtree(work / "bundle", ignore_errors=True)
    shutil.rmtree(work / "nanoapps-bootstrap", ignore_errors=True)
    for guest in work.glob("nano7-run-*"):
        for name in ("prefix.bin", "iram-region.bin", "bootrom-vrom.bin", "retail-disk.raw"):
            (guest / name).unlink(missing_ok=True)
        shutil.rmtree(guest / "trial-state", ignore_errors=True)
sys.exit(0 if ok else 1)
