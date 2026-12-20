#!/usr/bin/env python3
"""Print the current NanoApps trace on macOS with the iPod already ejected.

Leave the USB cable connected. Uses only the SDK's ejected, read-only
transport. No mounting, media load, fallback to disk mode or device writes.
"""
import argparse
from pathlib import Path
import struct
import sys
from types import SimpleNamespace

REPORT = 0x086C9B84
SLOTS = 256
SIZE = 16 * (1 + SLOTS)


def header(data):
    if len(data) < 16:
        raise ValueError("short trace header")
    magic, idx, count, seq = struct.unpack_from("<4I", data)
    if magic != 0x48425452 or idx != count % SLOTS or not count:
        raise ValueError("missing or transitioning trace header")
    return count, seq


def snapshot(read):
    report = read(REPORT, 512)
    if (len(report) != 512 or struct.unpack_from("<I", report, 0x2C)[0] != 0x32505452
            or struct.unpack_from("<I", report, 0x16C)[0] != 0x4C495645):
        raise ValueError("no live NanoApps boot report")
    address, = struct.unpack_from("<I", report, 0x150)
    if address % 16 or not 0x08D00000 <= address < 0x0A000000 - SIZE:
        raise ValueError("no supported current ring address")
    data = read(address, SIZE)
    if len(data) != SIZE:
        raise ValueError("incomplete trace")
    count, boot = header(data)
    new_count, new_boot = header(read(address, 16))
    if new_boot != boot or not count <= new_count < count + SLOTS - 1:
        raise ValueError("trace changed boots or overtook the read")
    # Ring bytes span several USB reads. Drop every slot that could have
    # been overwritten since the first header, including the one in progress.
    first = max(0, new_count - SLOTS + 1)
    rows = []
    for index in range(first, count):
        tag, a, b = struct.unpack_from("<8sII", data, 16 + index % SLOTS * 16)
        rows.append((tag.rstrip(b" \0").decode("ascii", "replace"), a, b))
    return boot, count, rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path, help="NanoApps checkout with built macOS transport")
    args = parser.parse_args()
    root = args.sdk.resolve()
    if sys.platform != "darwin" or not (root / "tools/macos/ipod_sg_raw").is_file():
        parser.error("requires macOS and the prebuilt NanoApps SCSI reader")
    sys.path.insert(0, str(root / "tools"))
    from macos_transport import MacDevice
    # MacDevice.__init__ can reload ejected media. The SDK's ejected read
    # needs only the tools path, and never calls __init__ or scsi().
    location = SimpleNamespace(root=root)
    boot, count, rows = snapshot(lambda a, n: MacDevice.peek_ejected(location, a, n))
    print(f"boot={boot} entries={count} retained={len(rows)}", file=sys.stderr)
    for tag, a, b in rows:
        print(f"{tag:<8} 0x{a:08x} 0x{b:08x}")


if __name__ == "__main__":
    main()
