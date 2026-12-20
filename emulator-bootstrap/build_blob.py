#!/usr/bin/env python3
"""Relocate the emulator-only bring-up bootstrap to a fixed high-RAM address.

This is NOT firmware and must never be flashed. It exists only so the
NanoEmu + NanoApps test rig can launch the official disk resident from the
assisted RetailOS snapshot.
"""
import argparse
import json
import re
import struct
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent
DEFAULT_HBAPP = ROOT / "build/bringup_bootstrap.hbapp"
DEFAULT_ELF = ROOT / "build/bringup_bootstrap.reloc.elf"


def symbols(elf: Path):
    text = subprocess.check_output(["arm-none-eabi-nm", "-n", str(elf)], text=True)
    wanted = {"wait_action", "wait_raw", "wait_template", "payload_entry"}
    found = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] in wanted:
            found[parts[2]] = int(parts[0], 16)
    missing = wanted - found.keys()
    if missing:
        raise SystemExit(f"missing symbols in {elf}: {sorted(missing)}")
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--hbapp", type=Path, default=DEFAULT_HBAPP)
    ap.add_argument("--elf", type=Path, default=DEFAULT_ELF)
    ap.add_argument("--base", type=lambda s: int(s, 0), default=0x09F00000)
    ap.add_argument("--out-dir", type=Path, default=ROOT / "generated")
    args = ap.parse_args()

    src = args.hbapp.read_bytes()
    magic, entry, image, span, nrel, align = struct.unpack_from("<6I", src, 0)
    if magic != 0x314C5248:
        raise SystemExit(f"not an HRL1 .hbapp: {args.hbapp}")
    if 24 + image + 4 * nrel != len(src):
        raise SystemExit("unexpected HRL1 layout")
    base = args.base
    if base & 0xF or base + span > 0x0A000000:
        raise SystemExit("base must be 16-byte aligned and fit in the 32 MiB os-image")
    blob = bytearray(span)
    blob[:image] = src[24:24 + image]
    for i in range(nrel):
        off = struct.unpack_from("<I", src, 24 + image + 4 * i)[0]
        value = struct.unpack_from("<I", blob, off)[0]
        struct.pack_into("<I", blob, off, (value + base) & 0xFFFFFFFF)

    sym = symbols(args.elf)
    meta = {
        "base": base,
        "entry": entry,
        "image": image,
        "span": span,
        "relocs": nrel,
        "wait_action": sym["wait_action"],
        "wait_raw": sym["wait_raw"],
        "wait_template": sym["wait_template"],
        "payload_entry": sym["payload_entry"],
        "note": "emulator bring-up only; not firmware",
    }
    args.out_dir.mkdir(parents=True, exist_ok=True)
    (args.out_dir / "disk_bootstrap.relocated.bin").write_bytes(blob)
    (args.out_dir / "meta.json").write_text(json.dumps(meta, indent=2) + "\n")
    print(f"wrote {args.out_dir / 'disk_bootstrap.relocated.bin'} ({len(blob)} bytes)")
    print(f"wrote {args.out_dir / 'meta.json'}")


if __name__ == "__main__":
    main()
