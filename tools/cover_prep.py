#!/usr/bin/env python3
"""Extract the EPUB cover and prepare raw RGB565 little-endian covers for the iPod.

The NanoApps LVGL build has no PNG/JPEG decoders, so covers are pre-rendered on
the Mac into raw RGB565 pixel buffers:

  images/cover.bin        120 x 168 (hero cover on the Library screen)
  images/cover_thumb.bin   52 x 72  (row cover in the Library list)

Metadata is stored in manifest.json under book.cover. The device/mock builds an
lv_image_dsc_t pointing at the loaded buffer.

Usage:
  cover_prep.py --epub BOOK.epub --package PKG_DIR
  cover_prep.py --epub BOOK.epub --image COVER.JPG --package PKG_DIR
"""
from __future__ import annotations

import argparse
import io
import json
import posixpath
import sys
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path
from urllib.parse import unquote

HERO_W, HERO_H = 120, 168
THUMB_W, THUMB_H = 52, 72
IMAGE_SUFFIXES = (".jpg", ".jpeg", ".png", ".gif", ".bmp", ".webp")


def _find_cover_in_epub(epub_path: Path):
    """Return (name_in_zip, bytes) of the cover image, or raise ValueError."""
    with zipfile.ZipFile(epub_path) as z:
        names = set(z.namelist())
        opf_path = None
        try:
            root = ET.fromstring(z.read("META-INF/container.xml"))
            for el in root.iter():
                if el.tag.split("}")[-1] == "rootfile" and el.get("full-path"):
                    opf_path = el.get("full-path")
                    break
        except Exception:
            opf_path = None
        candidates = []
        if opf_path and opf_path in names:
            opf_dir = posixpath.dirname(opf_path)
            try:
                opf = ET.fromstring(z.read(opf_path))
                items = {}
                for el in opf.iter():
                    tag = el.tag.split("}")[-1]
                    if tag == "item" and el.get("id") and el.get("href"):
                        items[el.get("id")] = el
                cover_id = None
                for el in opf.iter():
                    tag = el.tag.split("}")[-1]
                    if tag == "meta" and (el.get("name") or "").lower() == "cover":
                        cover_id = el.get("content")
                for iid, el in items.items():
                    href = unquote(el.get("href") or "")
                    name = posixpath.normpath(posixpath.join(opf_dir, href))
                    props = (el.get("properties") or "").lower()
                    if name not in names:
                        continue
                    if "cover-image" in props:
                        candidates.append((0, name))
                    if cover_id and iid == cover_id:
                        candidates.append((0, name))
                    low = (iid + " " + href).lower()
                    if "cover" in low and name.lower().endswith(IMAGE_SUFFIXES):
                        candidates.append((1, name))
                    if name.lower().endswith(IMAGE_SUFFIXES):
                        candidates.append((3, name))
                candidates.sort(key=lambda x: x[0])
            except Exception:
                pass
        if not candidates:
            for n in sorted(names):
                if n.lower().endswith(IMAGE_SUFFIXES):
                    candidates.append((4, n))
        seen = set()
        for _, name in candidates:
            if name in seen or name not in names:
                continue
            seen.add(name)
            data = z.read(name)
            if len(data) < 200:
                continue
            try:
                from PIL import Image
                im = Image.open(io.BytesIO(data))
                im.load()
                if im.width >= 80 and im.height >= 120:
                    return name, data
            except Exception:
                continue
        # last resort: any image at all
        for name in sorted(names):
            if name.lower().endswith(IMAGE_SUFFIXES):
                try:
                    from PIL import Image
                    im = Image.open(io.BytesIO(z.read(name)))
                    im.load()
                    if im.width >= 40 and im.height >= 40:
                        return name, z.read(name)
                except Exception:
                    continue
    raise ValueError("no usable cover image found in EPUB")


def _encode_rgb565le(im) -> bytes:
    rgb = im.convert("RGB")
    data = rgb.tobytes()
    out = bytearray(len(data) // 3 * 2)
    j = 0
    for i in range(0, len(data), 3):
        r, g, b = data[i], data[i + 1], data[i + 2]
        v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        out[j] = v & 0xFF
        out[j + 1] = (v >> 8) & 0xFF
        j += 2
    return bytes(out)


def _render(im, w: int, h: int) -> bytes:
    from PIL import Image, ImageOps
    fitted = ImageOps.fit(im.convert("RGB"), (w, h), method=Image.Resampling.LANCZOS,
                          centering=(0.5, 0.5))
    return _encode_rgb565le(fitted)


def prepare_cover(epub_path: Path, out_dir: Path, image_path: Path | None = None):
    """Render cover.bin and cover_thumb.bin under out_dir/images and return metadata."""
    from PIL import Image
    if image_path is not None:
        im = Image.open(image_path)
        im.load()
        source = str(image_path.name)
    else:
        name, data = _find_cover_in_epub(Path(epub_path))
        im = Image.open(io.BytesIO(data))
        im.load()
        source = name
    img_dir = Path(out_dir) / "images"
    img_dir.mkdir(parents=True, exist_ok=True)
    hero = _render(im, HERO_W, HERO_H)
    thumb = _render(im, THUMB_W, THUMB_H)
    (img_dir / "cover.bin").write_bytes(hero)
    (img_dir / "cover_thumb.bin").write_bytes(thumb)
    return {
        "hero": "images/cover.bin",
        "thumb": "images/cover_thumb.bin",
        "format": "rgb565le",
        "width": HERO_W,
        "height": HERO_H,
        "thumb_width": THUMB_W,
        "thumb_height": THUMB_H,
        "source": source,
    }


def attach_cover(epub_path: Path, pkg_dir: Path, image_path: Path | None = None):
    pkg_dir = Path(pkg_dir)
    meta = prepare_cover(Path(epub_path), pkg_dir, image_path)
    mp = pkg_dir / "manifest.json"
    manifest = json.loads(mp.read_text(encoding="utf-8"))
    manifest.setdefault("book", {})["cover"] = meta
    mp.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    return meta


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--epub", type=Path, required=True)
    ap.add_argument("--package", type=Path, required=True)
    ap.add_argument("--image", type=Path, default=None, help="use this image instead of the EPUB cover")
    args = ap.parse_args(argv)
    try:
        meta = attach_cover(args.epub, args.package, args.image)
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    print(f"cover: {meta['source']} -> {meta['hero']} ({meta['width']}x{meta['height']}), "
          f"{meta['thumb']} ({meta['thumb_width']}x{meta['thumb_height']})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
