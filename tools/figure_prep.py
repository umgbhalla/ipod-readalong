#!/usr/bin/env python3
"""Render one image the way the packers do for F2 figures (debug helper).

  figure_prep.py IMAGE OUT_PREFIX     -> OUT_PREFIX.bin (+ OUT_PREFIX-2x.bin)

1x: fitted inside 240x340 (the viewer body), never upscaled, RGB565 LE.
2x: a sharper zoom copy only when the source has the detail, <= 256 KiB.
The packers (host/readalong_pack.py pack, tools/duet_pack.py) call the same
host/readalong_pack.prepare_figure_image(). Needs Pillow.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "host"))
import readalong_pack as hp  # noqa: E402


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    fig = hp.prepare_figure_image(Path(argv[0]).read_bytes())
    Path(argv[1] + ".bin").write_bytes(fig["px"])
    msg = "1x %dx%d (%d B)" % (fig["w"], fig["h"], len(fig["px"]))
    if fig["px2"]:
        Path(argv[1] + "-2x.bin").write_bytes(fig["px2"])
        msg += ", 2x %dx%d (%d B)" % (fig["w2"], fig["h2"], len(fig["px2"]))
    print("%s: source %dx%d -> %s" % (argv[0], fig["src_w"], fig["src_h"], msg))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
