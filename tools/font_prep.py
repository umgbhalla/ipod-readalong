#!/usr/bin/env python3
"""Generate the ReadAlong book fonts (F1) as LVGL C sources.

    python3 tools/font_prep.py [--scan PKG_DIR ...] [--out ui/fonts]

The glyph set is the union of
  * printable ASCII,
  * a fixed typography set (curly quotes, dashes, ellipsis, primes, bullet,
    degree, multiply/divide, plus-minus, guillemets, ...),
  * every codepoint found in the scanned packages (chapters/*.txt plus the
    book/chapter titles of manifest.json), and
  * the codepoints recorded by the previous run in ui/fonts/ra_fonts.json,
    so re-running without the private packages never drops a glyph.

Outputs (committed, so a normal build needs neither node nor the TTFs):
  ui/fonts/ra_font_body16.c   Inter Regular 16 px  - reader sentences, Contents
  ui/fonts/ra_font_ui14.c     Inter Regular 14 px  - bars, Library rows; also the
                              three FontAwesome LV_SYMBOLs the UI uses
  ui/fonts/ra_font_head20.c   Inter SemiBold 20 px - Library header and titles
  ui/fonts/ra_fonts.c/.h      covered-codepoint table + ra_font_covers()
  ui/fonts/ra_fonts.json      codepoints, sizes and sources; read by the packer
                              (host/readalong_pack.py) to warn about glyphs no
                              font covers.

lv_font_conv 1.5.3 runs through npx (bpp 4, kerning kept). RLE compression is
measured and reported but not used: the NanoApps liblvgl.a is prebuilt with
LV_USE_FONT_COMPRESSED 0, so a compressed font would draw garbage there.
Italic and bold body fonts are not generated; see docs/fonts.md.
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
LV_FONT_CONV = "lv_font_conv@1.5.3"
INTER_DIR = REPO / "third_party" / "fonts" / "inter"
VIBES_DIR = REPO / "fonts" / "vibes-mono"
NANOAPPS = Path(os.environ.get("NANOAPPS", "/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps"))
FONTAWESOME = NANOAPPS / "lvgl" / "scripts" / "built_in_font" / "FontAwesome5-Solid+Brands+Regular.woff"
# LV_SYMBOL_OK, LV_SYMBOL_SETTINGS, LV_SYMBOL_PLAY, LV_SYMBOL_PAUSE, LV_SYMBOL_LEFT,
# LV_SYMBOL_RIGHT (the only symbols ui/ uses).
SYMBOLS = [0xF00C, 0xF013, 0xF04B, 0xF04C, 0xF053, 0xF054]

ASCII = list(range(0x20, 0x7F))
TYPOGRAPHY = [
    0x00A0, 0x00A9, 0x00AB, 0x00AE, 0x00B0, 0x00B1, 0x00B7, 0x00BB, 0x00BD, 0x00D7, 0x00F7,
    0x2010, 0x2011, 0x2012, 0x2013, 0x2014, 0x2015,
    0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E,
    0x2022, 0x2026, 0x2032, 0x2033, 0x2039, 0x203A, 0x2122, 0x2212,
]
# Codepoints that are never glyphs: the packer turns them into spaces or drops them.
NON_GLYPH = set(range(0x00, 0x20)) | {0x7F, 0xFEFF, 0x200B, 0x200C, 0x200D, 0x00AD}

FONTS = [
    # name, ttf, size, uses symbols
    ("ra_font_body16", "Inter-Regular.ttf", 16, False),
    ("ra_font_ui14", "Inter-Regular.ttf", 14, True),
    ("ra_font_head20", "Inter-SemiBold.ttf", 20, False),
]

# F8: Vibes Mono (OFL 1.1, fonts/vibes-mono) is the default family. Each font
# carries only the glyphs Vibes has; LVGL's font fallback chain hands every
# other codepoint (U+2010/2012/2015/2032/2033 and the FontAwesome LV_SYMBOLs)
# to the Inter font of the same role, so coverage equals the Inter set.
# name, ttf, size, fallback, aliases (same glyph data, distinct lv_font_t so a
# font switch can tell the reader body from the UI labels)
# Component type scale (docs/ux/components.md 1.5): SemiBold 14 / 16 for
# selected labels, headings and card titles, Inter 12 for captions and
# SemiBold 11 caps for overlines. name, ttf, size, glyph set ("ui": ASCII +
# typography, "book": + every book codepoint, "caps": caps, digits, space,
# dot, middle dot and the slash only).
COMP_FONTS = [
    ("ra_font_ui14sb", "Inter-SemiBold.ttf", 14, "ui"),
    ("ra_font_row16sb", "Inter-SemiBold.ttf", 16, "book"),
    ("ra_font_cap12", "Inter-Regular.ttf", 12, "ui"),
    ("ra_font_over11", "Inter-SemiBold.ttf", 11, "caps"),
]
CAPS = [0x20, 0x25, 0x2E, 0x2F, 0x3A, 0xB7] + list(range(0x30, 0x3A)) + list(range(0x41, 0x5B))

VIBES_FONTS = [
    ("ra_font_vibes14", "VibesMono-Regular.ttf", 14, "ra_font_ui14", ["ra_font_vibes_ui14"]),
    ("ra_font_vibes20b", "VibesMono-Bold.ttf", 20, "ra_font_head20", []),
]


def scan_package(pkg: Path) -> dict:
    counts = {}

    def add(text):
        for ch in text:
            cp = ord(ch)
            if cp >= 0x80:
                counts[cp] = counts.get(cp, 0) + 1

    for txt in sorted(glob.glob(str(pkg / "chapters" / "*.txt"))):
        add(Path(txt).read_text(encoding="utf-8"))
    man = pkg / "manifest.json"
    if man.is_file():
        m = json.loads(man.read_text(encoding="utf-8"))
        book = m.get("book", {})
        add(str(book.get("title", "")) + str(book.get("author", "")))
        for ch in m.get("chapters", []):
            add(str(ch.get("title", "")))
    return counts


def ttf_cmap(path: Path) -> set:
    """Codepoints of a TTF/OTF cmap (formats 4 and 12), no fontTools needed."""
    import struct
    data = path.read_bytes()
    num = struct.unpack(">H", data[4:6])[0]
    cmap_off = None
    for i in range(num):
        tag, _cs, off, _ln = struct.unpack(">4sIII", data[12 + 16 * i:28 + 16 * i])
        if tag == b"cmap":
            cmap_off = off
    out = set()
    if cmap_off is None:
        return out
    n = struct.unpack(">H", data[cmap_off + 2:cmap_off + 4])[0]
    for i in range(n):
        _pid, _eid, sub = struct.unpack(">HHI", data[cmap_off + 4 + 8 * i:cmap_off + 12 + 8 * i])
        so = cmap_off + sub
        fmt = struct.unpack(">H", data[so:so + 2])[0]
        if fmt == 4:
            segx2 = struct.unpack(">H", data[so + 6:so + 8])[0]
            ends = struct.unpack(">%dH" % (segx2 // 2), data[so + 14:so + 14 + segx2])
            starts = struct.unpack(">%dH" % (segx2 // 2), data[so + 16 + segx2:so + 16 + 2 * segx2])
            for s, e in zip(starts, ends):
                if s != 0xFFFF:
                    out.update(range(s, e + 1))
        elif fmt == 12:
            ng = struct.unpack(">I", data[so + 12:so + 16])[0]
            for g in range(ng):
                s, e, _ = struct.unpack(">III", data[so + 16 + 12 * g:so + 28 + 12 * g])
                out.update(range(s, e + 1))
    return out


def ranges(cps):
    cps = sorted(cps)
    out = []
    i = 0
    while i < len(cps):
        j = i
        while j + 1 < len(cps) and cps[j + 1] == cps[j] + 1:
            j += 1
        out.append("0x%X" % cps[i] if i == j else "0x%X-0x%X" % (cps[i], cps[j]))
        i = j + 1
    return ",".join(out)


def run_conv(name, ttf, size, cps, symbols, out_path, compress):
    cmd = ["npx", "-y", LV_FONT_CONV, "--size", str(size), "--bpp", "4", "--format", "lvgl",
           "--font", str(ttf), "-r", ranges(cps)]
    if symbols:
        cmd += ["--font", str(FONTAWESOME), "-r", ranges(SYMBOLS)]
    if not compress:
        cmd += ["--no-compress", "--no-prefilter"]
    cmd += ["--lv-font-name", name, "--lv-include", "lvgl.h", "-o", str(out_path)]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)


def patch_vibes(src, name, fallback, aliases):
    """Chain the Inter fallback and add alias descriptors sharing the glyph data."""
    src = src.replace('#include "lvgl.h"', '#include "lvgl.h"\n#include "ra_fonts.h"', 1)
    if ".fallback = NULL," not in src:
        sys.exit("font_prep: no fallback field in generated %s" % name)
    src = src.replace(".fallback = NULL,", ".fallback = &%s," % fallback)
    m = re.search(r"#if LVGL_VERSION_MAJOR >= 8\nconst lv_font_t %s = \{.*?\n\};\n" % name, src, re.S)
    if m is None:
        sys.exit("font_prep: no public descriptor in generated %s" % name)
    extra = "".join("\n/*Alias of %s: same glyphs, its own address (see ra_fonts.h)*/\n%s"
                    % (name, m.group(0).replace(" %s = {" % name, " %s = {" % a)) for a in aliases)
    return src[:m.end()] + extra + src[m.end():]


def glyph_bytes(c_path: Path) -> int:
    """Size of the glyph bitmap array in a generated font (the bulk of .rodata)."""
    src = c_path.read_text()
    m = re.search(r"glyph_bitmap\[\] = \{(.*?)\};", src, re.S)
    return len(re.findall(r"0x[0-9a-fA-F]{1,2}\b", m.group(1))) if m else 0


def comp_fonts(out: Path) -> int:
    """The component type scale (COMP_FONTS), from the codepoints the last
    full run recorded, without touching the reader fonts."""
    meta_path = out / "ra_fonts.json"
    meta = json.loads(meta_path.read_text())
    book = {int(x[2:], 16) for x in meta.get("book_codepoints", [])}
    sets = {"ui": set(ASCII) | set(TYPOGRAPHY), "caps": set(CAPS)}
    sets["book"] = sets["ui"] | book
    rows = [f for f in meta["fonts"] if f["name"] not in {c[0] for c in COMP_FONTS}]
    for name, ttf_name, size, which in COMP_FONTS:
        ttf = INTER_DIR / ttf_name
        have = ttf_cmap(ttf)
        cps = sorted(c for c in sets[which] - NON_GLYPH if c in have)
        c_path = out / (name + ".c")
        run_conv(name, ttf, size, cps, False, c_path, False)
        src = c_path.read_text()
        src = re.sub(r'#ifdef LV_LVGL_H_INCLUDE_SIMPLE\n#include "lvgl.h"\n#else\n#include "lvgl.h"\n#endif',
                     '#include "lvgl.h"', src)
        src = src.replace(str(REPO) + "/", "").replace(str(NANOAPPS), "$NANOAPPS")
        c_path.write_text(src)
        raw = glyph_bytes(c_path)
        rows.append({"name": name, "source": ttf_name, "size": size, "bpp": 4, "glyphs": len(cps),
                     "bitmap_bytes": raw, "compressed": False, "set": which})
        print("%-16s %-20s %2d px  %3d glyphs  bitmap %6d B" % (name, ttf_name, size, len(cps), raw))
    meta["fonts"] = rows
    meta_path.write_text(json.dumps(meta, indent=1) + "\n")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--scan", nargs="*", default=None,
                    help="package dirs to scan (default: fixture/dist/* and private/*/package)")
    ap.add_argument("--out", default=str(REPO / "ui" / "fonts"))
    ap.add_argument("--fresh", action="store_true", help="ignore codepoints recorded by a previous run")
    ap.add_argument("--comp-only", action="store_true",
                    help="only (re)generate the component fonts (COMP_FONTS) from ra_fonts.json's codepoints")
    args = ap.parse_args(argv)
    if args.comp_only:
        return comp_fonts(Path(args.out))
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    pkgs = args.scan
    if pkgs is None:
        pkgs = sorted(glob.glob(str(REPO / "fixture" / "dist" / "*"))) + \
            sorted(glob.glob(str(REPO / "private" / "*" / "package")))
    scanned = {}
    per_pkg = {}
    for p in pkgs:
        c = scan_package(Path(p))
        per_pkg[Path(p).name if Path(p).name != "package" else Path(p).parent.name] = len(c)
        for k, v in c.items():
            scanned[k] = scanned.get(k, 0) + v

    meta_path = out / "ra_fonts.json"
    previous = []
    if meta_path.is_file() and not args.fresh:
        previous = [int(x[2:], 16) for x in json.loads(meta_path.read_text()).get("book_codepoints", [])]

    book_cps = (set(scanned) | set(previous)) - NON_GLYPH
    want = set(ASCII) | set(TYPOGRAPHY) | book_cps
    missing = {}
    fonts_meta = []
    covered = None
    for name, ttf_name, size, symbols in FONTS:
        ttf = INTER_DIR / ttf_name
        if not ttf.is_file():
            sys.exit("font_prep: missing %s (vendor Inter 4.0 into third_party/fonts/inter)" % ttf)
        have = ttf_cmap(ttf)
        cps = sorted(c for c in want if c in have)
        miss = sorted(c for c in want if c not in have)
        for c in miss:
            missing[c] = missing.get(c, []) + [name]
        covered = set(cps) if covered is None else covered & set(cps)
        c_path = out / (name + ".c")
        tmp = out / (name + ".rle.c")
        run_conv(name, ttf, size, cps, symbols, tmp, True)
        rle = glyph_bytes(tmp)
        tmp.unlink()
        run_conv(name, ttf, size, cps, symbols, c_path, False)
        raw = glyph_bytes(c_path)
        # Keep the generated include portable for the flat device build and the mock.
        src = c_path.read_text()
        src = re.sub(r'#ifdef LV_LVGL_H_INCLUDE_SIMPLE\n#include "lvgl.h"\n#else\n#include "lvgl.h"\n#endif',
                     '#include "lvgl.h"', src)
        src = src.replace(str(REPO) + "/", "").replace(str(NANOAPPS), "$NANOAPPS")
        c_path.write_text(src)
        fonts_meta.append({"name": name, "source": ttf_name, "size": size, "bpp": 4, "glyphs": len(cps) + (len(SYMBOLS) if symbols else 0),
                           "bitmap_bytes": raw, "bitmap_bytes_if_rle": rle, "compressed": False})
        print("%-15s %-20s %2d px  %3d glyphs  bitmap %6d B (RLE would be %6d B, unusable: LV_USE_FONT_COMPRESSED 0)"
              % (name, ttf_name, size, len(cps), raw, rle))

    for name, ttf_name, size, fallback, aliases in VIBES_FONTS:
        ttf = VIBES_DIR / ttf_name
        if not ttf.is_file():
            sys.exit("font_prep: missing %s (download Vibes Mono into fonts/vibes-mono)" % ttf)
        have = ttf_cmap(ttf)
        cps = sorted(c for c in want if c in have)
        fell = sorted(c for c in want if c not in have)
        c_path = out / (name + ".c")
        tmp = out / (name + ".rle.c")
        run_conv(name, ttf, size, cps, False, tmp, True)
        rle = glyph_bytes(tmp)
        tmp.unlink()
        run_conv(name, ttf, size, cps, False, c_path, False)
        raw = glyph_bytes(c_path)
        src = c_path.read_text()
        src = re.sub(r'#ifdef LV_LVGL_H_INCLUDE_SIMPLE\n#include "lvgl.h"\n#else\n#include "lvgl.h"\n#endif',
                     '#include "lvgl.h"', src)
        src = src.replace(str(REPO) + "/", "").replace(str(NANOAPPS), "$NANOAPPS")
        c_path.write_text(patch_vibes(src, name, fallback, aliases))
        fonts_meta.append({"name": name, "source": ttf_name, "size": size, "bpp": 4, "glyphs": len(cps),
                           "bitmap_bytes": raw, "bitmap_bytes_if_rle": rle, "compressed": False,
                           "fallback": fallback, "aliases": aliases,
                           "fallback_codepoints": [("U+%04X" % c) for c in fell]})
        print("%-15s %-20s %2d px  %3d glyphs  bitmap %6d B (RLE would be %6d B); %d via %s"
              % (name, ttf_name, size, len(cps), raw, rle, len(fell), fallback))

    cov = sorted(covered)
    meta = {
        "version": 1,
        "generator": LV_FONT_CONV,
        "fonts": fonts_meta,
        "covered": [("U+%04X" % c) for c in cov],
        "book_codepoints": [("U+%04X" % c) for c in sorted(book_cps)],
        "scanned_packages": per_pkg,
        "missing_in_ttf": {("U+%04X" % c): v for c, v in sorted(missing.items())},
    }
    meta_path.write_text(json.dumps(meta, indent=1) + "\n")

    rows = []
    for i in range(0, len(cov), 10):
        rows.append("    " + ", ".join("0x%04X" % c for c in cov[i:i + 10]) + ",")
    (out / "ra_fonts.c").write_text(
        "/* Generated by tools/font_prep.py - do not edit. */\n"
        "#include \"ra_fonts.h\"\n\n"
        "/* Codepoints every ReadAlong font draws (sorted). */\n"
        "static const uint16_t k_covered[%d] = {\n%s\n};\n\n"
        "int ra_font_covers(uint32_t cp)\n{\n"
        "    int lo = 0, hi = %d - 1;\n"
        "    if(cp > 0xFFFFu) return 0;\n"
        "    while(lo <= hi) {\n"
        "        int mid = (lo + hi) / 2;\n"
        "        if(k_covered[mid] == cp) return 1;\n"
        "        if(k_covered[mid] < cp) lo = mid + 1; else hi = mid - 1;\n"
        "    }\n"
        "    return 0;\n}\n\n"
        "int ra_font_covered_count(void)\n{\n    return %d;\n}\n" % (len(cov), "\n".join(rows), len(cov), len(cov)))
    print("covered %d codepoints (%d non-ASCII), %d from books; missing in TTF: %s"
          % (len(cov), sum(1 for c in cov if c >= 0x80), len(book_cps),
             ", ".join("U+%04X" % c for c in sorted(missing)) or "none"))
    return comp_fonts(out)


if __name__ == "__main__":
    sys.exit(main())
