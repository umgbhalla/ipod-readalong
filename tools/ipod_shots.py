#!/usr/bin/env python3
"""Copy ReadAlong screen captures off the iPod and turn them into PNGs.

The nano 7 only offers USB disk mode, so ReadAlong writes captures to
Data/ReadAlong/shots on the device (docs/device-debugging.md):

  NNNN.raw  the panel pixels, row-major, little-endian, no header
            (XRGB8888: 4 bytes B G R X per pixel; RGB565: one u16 per pixel)
  NNNN.txt  the sidecar: "key=value" lines (width, height, format, stride,
            rotation, uptime_ms, clock, app_sha, mode, burst_frame, screen,
            state, theme, accent, lead_ms, heap_largest, ...) and after
            "trace:" the last trace lines. A .raw without its .txt is an
            incomplete capture (the app was closed while writing).

Usage:
  tools/ipod_shots.py                       # /Volumes/IPOD -> ./ipod-shots/<time>/
  tools/ipod_shots.py --out ~/Desktop/shots --clear
  tools/ipod_shots.py --source path/to/shots --out /tmp/x   # a copied folder
  tools/ipod_shots.py --panel               # keep the panel's portrait orientation

Writes <out>/raw/ (verified copies), <out>/NNNN.png (upright: a landscape
capture is turned back by its rotation), <out>/grid.png (numbered contact
sheet with the sidecar summary; grid-2.png ... past 24) and
<out>/index.txt. --clear deletes from the device only captures whose
copies were verified byte for byte (SHA-256). Never writes anything else.
"""
import argparse
import array
import datetime
import hashlib
import re
import shutil
import sys
from pathlib import Path

DEVICE = Path("/Volumes/IPOD")
SHOTS_REL = Path("Data/ReadAlong/shots")
NAME = re.compile(r"^(\d{4})\.(raw|txt)$")
PER_SHEET = 24


def parse_sidecar(text):
    """Return (fields, trace_lines) from a sidecar's text."""
    fields, trace = {}, []
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line == "trace:":
            trace = lines[i + 1:]
            break
        if "=" in line:
            k, v = line.split("=", 1)
            fields[k.strip()] = v.strip()
    return fields, trace


def decode(raw, fields):
    """Panel pixels -> PIL RGB image in panel orientation."""
    from PIL import Image
    w, h = int(fields["width"]), int(fields["height"])
    fmt = fields.get("format", "XRGB8888")
    if fmt == "XRGB8888":
        if len(raw) != w * h * 4:
            raise ValueError("XRGB8888 %dx%d needs %d bytes, file has %d" % (w, h, w * h * 4, len(raw)))
        return Image.frombytes("RGB", (w, h), bytes(raw), "raw", "BGRX")
    if fmt == "RGB565":
        if len(raw) != w * h * 2:
            raise ValueError("RGB565 %dx%d needs %d bytes, file has %d" % (w, h, w * h * 2, len(raw)))
        px = array.array("H")
        px.frombytes(bytes(raw))
        if sys.byteorder != "little":
            px.byteswap()
        out = bytearray(w * h * 3)
        for i, c in enumerate(px):
            r, g, b = c >> 11, (c >> 5) & 63, c & 31
            out[3 * i] = (r << 3) | (r >> 2)
            out[3 * i + 1] = (g << 2) | (g >> 4)
            out[3 * i + 2] = (b << 3) | (b >> 2)
        return Image.frombytes("RGB", (w, h), bytes(out))
    raise ValueError("unknown pixel format %r" % fmt)


def upright(image, rotation):
    """Undo the app's landscape rotation (hb_landscape.h): 90 was written
    turned clockwise onto the panel, 270 counter-clockwise."""
    from PIL import Image
    if rotation == 90:
        return image.transpose(Image.Transpose.ROTATE_90)
    if rotation == 270:
        return image.transpose(Image.Transpose.ROTATE_270)
    return image


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def scan(source):
    """{index: {"raw": Path, "txt": Path}} for the NNNN files in source."""
    shots = {}
    for p in sorted(source.iterdir()):
        m = NAME.match(p.name)
        if m and p.is_file():
            shots.setdefault(int(m.group(1)), {})[m.group(2)] = p
    return shots


def caption(index, fields):
    mode = fields.get("mode", "?")
    if mode == "burst":
        mode = "burst %s" % fields.get("burst_frame", "?")
    rot = fields.get("rotation", "0")
    return [
        "#%04d %s" % (index, mode),
        "%s %s" % (fields.get("screen", "?"), fields.get("state", "")),
        "%s/%s%s" % (fields.get("theme_shown", fields.get("theme", "?")), fields.get("accent", "?"),
                     "" if rot == "0" else " r%s" % rot),
        "%s %s" % (fields.get("format", "?"), fields.get("app_sha", "?")[:12]),
        fields.get("clock", "t=%s ms" % fields.get("uptime_ms", "?")),
    ]


def grid(entries, out_dir):
    """Numbered contact sheets: half-size thumbnails with sidecar captions."""
    from PIL import Image, ImageDraw, ImageFont
    font = ImageFont.load_default()
    sheets = []
    for start in range(0, len(entries), PER_SHEET):
        chunk = entries[start:start + PER_SHEET]
        cols = min(6, len(chunk))
        rows = (len(chunk) + cols - 1) // cols
        cell_w, cell_h, text_h, pad = 220, 220, 64, 8
        sheet = Image.new("RGB", (cols * (cell_w + pad) + pad, rows * (cell_h + text_h + pad) + pad), (40, 40, 44))
        draw = ImageDraw.Draw(sheet)
        for k, (index, image, fields) in enumerate(chunk):
            thumb = image.copy()
            thumb.thumbnail((cell_w, cell_h))
            x = pad + (k % cols) * (cell_w + pad)
            y = pad + (k // cols) * (cell_h + text_h + pad)
            sheet.paste(thumb, (x + (cell_w - thumb.width) // 2, y))
            for j, line in enumerate(caption(index, fields)):
                draw.text((x, y + cell_h + 2 + 12 * j), line, fill=(230, 230, 230) if j else (255, 214, 10), font=font)
        name = "grid.png" if start == 0 else "grid-%d.png" % (start // PER_SHEET + 1)
        sheet.save(out_dir / name)
        sheets.append(out_dir / name)
    return sheets


def run(source, out_dir, clear=False, panel=False, log=print):
    """Copy, verify, convert and index. Returns a summary dict."""
    if not source.is_dir():
        raise SystemExit("no captures folder at %s (is the iPod mounted in disk mode?)" % source)
    shots = scan(source)
    raw_dir = out_dir / "raw"
    raw_dir.mkdir(parents=True, exist_ok=True)
    done, incomplete, bad, verified = [], [], [], []
    for index, files in sorted(shots.items()):
        if "raw" not in files or "txt" not in files:
            incomplete.append(index)
            log("%04d: incomplete (%s only), skipped" % (index, "/".join(sorted(files))))
            continue
        ok = True
        for kind in ("raw", "txt"):
            dst = raw_dir / files[kind].name
            shutil.copyfile(files[kind], dst)
            ok = ok and sha256(dst) == sha256(files[kind])
        if not ok:
            bad.append(index)
            log("%04d: copy does not match the device, kept on the device" % index)
            continue
        verified.append(index)
        text = (raw_dir / files["txt"].name).read_text(errors="replace")
        fields, _trace = parse_sidecar(text)
        try:
            image = decode((raw_dir / files["raw"].name).read_bytes(), fields)
        except (KeyError, ValueError) as e:
            bad.append(index)
            log("%04d: cannot decode: %s" % (index, e))
            continue
        if not panel:
            image = upright(image, int(fields.get("rotation", "0") or 0))
        image.save(out_dir / ("%04d.png" % index))
        done.append((index, image, fields))
    sheets = grid(done, out_dir) if done else []
    with open(out_dir / "index.txt", "w") as f:
        for index, image, fields in done:
            f.write("%04d.png  %dx%d  %s\n" % (index, image.width, image.height, "  ".join(caption(index, fields))))
        for index in incomplete:
            f.write("%04d  incomplete\n" % index)
    cleared = []
    if clear:
        for index in verified:
            for p in shots[index].values():
                p.unlink()
            cleared.append(index)
        log("cleared %d verified capture(s) from %s" % (len(cleared), source))
    log("%d image(s), %d incomplete, %d failed -> %s" % (len(done), len(incomplete), len(bad), out_dir))
    return {"images": [i for i, _, _ in done], "incomplete": incomplete, "failed": bad,
            "cleared": cleared, "sheets": sheets}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--device", type=Path, default=DEVICE, help="iPod mount point (default /Volumes/IPOD)")
    ap.add_argument("--source", type=Path, help="a shots folder to read instead of the device's")
    ap.add_argument("--out", type=Path, help="Mac folder (default ./ipod-shots/<date-time>)")
    ap.add_argument("--clear", action="store_true", help="delete verified captures from the device afterwards")
    ap.add_argument("--panel", action="store_true", help="keep the panel orientation (no landscape turn)")
    args = ap.parse_args(argv)
    source = args.source or args.device / SHOTS_REL
    out = args.out or Path("ipod-shots") / datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    result = run(source, out, clear=args.clear, panel=args.panel)
    return 1 if result["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
