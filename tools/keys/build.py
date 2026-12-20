#!/usr/bin/env python3
"""Build the ReadAlong media-key candidate in a private source copy."""
import argparse
import difflib
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
BASE = "8a4c032485f60548de416a4fddafc4e95f42320a"
MODULE = Path("system/silver_resident")
PARTS = ["sdk", str(MODULE), "tools/mkrelocapp.py", "tools/check_no_thumb_fp.py",
         "tools/runtime_compat.py", "tools/wrap_resident_slot.py"]


def build(repo, version):
    build_dir = ROOT / "build"
    build_dir.mkdir(exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix="g4-", dir=build_dir))
    print("staging", stage, flush=True)
    # Isolate every build product. Use the same pinned inputs for both
    # header offsets and the changed dispatcher, regardless of local edits.
    sources = subprocess.check_output(["git", "-C", repo, "archive", BASE, *PARTS])
    subprocess.run(["tar", "-xf", "-"], input=sources, cwd=stage, check=True)
    patch = (HERE / "dispatch.patch").read_text()
    subprocess.run(["patch", "-p1", "-F", "0"], input=patch, text=True,
                   cwd=stage, check=True)
    for path in (ROOT / "app/ra_keys.h", HERE / "ra_keys_dispatch.h"):
        dst = MODULE / path.name
        text = path.read_text()
        (stage / dst).write_text(text)
        patch += "".join(difflib.unified_diff([], text.splitlines(True),
                                             fromfile="/dev/null", tofile="b/" + str(dst)))
    (stage / "keys.patch").write_text(patch)
    subprocess.run(["make", "-j2", "APP_NAME=readalong_keys", "CHECK_NO_THUMB_FP=1"],
                   cwd=stage / MODULE, check=True)
    raw = stage / MODULE / "build/readalong_keys.hbapp"
    out = stage / "ReadAlongKeys-v2.slot"
    subprocess.run([sys.executable, stage / "tools/wrap_resident_slot.py", raw, out,
                    "--version", str(version)], check=True)
    sys.path.insert(0, str(stage / "tools"))
    import wrap_resident_slot
    payload = out.read_bytes()
    if wrap_resident_slot.validate_slot(payload) != (raw.read_bytes(), version):
        raise ValueError("slot round trip failed")
    print("source", BASE, "version", version, "sha256", hashlib.sha256(payload).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="n7airpods source repository")
    parser.add_argument("--version", type=int, default=int(time.time()))
    args = parser.parse_args()
    build(args.checkout, args.version)
