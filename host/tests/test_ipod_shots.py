"""tools/ipod_shots.py: decode, orientation, incomplete captures, verified clear."""
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import ipod_shots  # noqa: E402

try:
    from PIL import Image  # noqa: F401
    HAVE_PIL = True
except ImportError:
    HAVE_PIL = False

W, H = 240, 432


def pixel(x, y):
    return ((x * 7) & 255, (y * 3) & 255, (x ^ y) & 255)


def sidecar(index, fmt="XRGB8888", rotation=0, mode="single"):
    bpp = 4 if fmt == "XRGB8888" else 2
    return ("readalong-shot 1\nfile=%04d.raw\nindex=%d\nwidth=%d\nheight=%d\nformat=%s\nstride=%d\n"
            "rotation=%d\nmode=%s\nscreen=reader\nstate=playing\ntheme=light\naccent=blue\napp_sha=abc1234\n"
            "trace_lines=64\ntrace:\n1 RATICK   00000001 00000002\nkey=not-a-field\n"
            % (index, index, W, H, fmt, W * bpp, rotation, mode))


def raw8888():
    out = bytearray()
    for y in range(H):
        for x in range(W):
            r, g, b = pixel(x, y)
            out += bytes((b, g, r, 0xFF))
    return bytes(out)


def raw565():
    out = bytearray()
    for y in range(H):
        for x in range(W):
            r, g, b = pixel(x, y)
            out += struct.pack("<H", (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3))
    return bytes(out)


@unittest.skipUnless(HAVE_PIL, "Pillow not installed")
class IpodShots(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        self.src, self.out = base / "IPOD/Data/ReadAlong/shots", base / "mac"
        self.src.mkdir(parents=True)

    def tearDown(self):
        self.tmp.cleanup()

    def put(self, index, raw, text):
        (self.src / ("%04d.raw" % index)).write_bytes(raw)
        if text is not None:
            (self.src / ("%04d.txt" % index)).write_text(text)

    def test_sidecar_stops_at_trace(self):
        fields, trace = ipod_shots.parse_sidecar(sidecar(3))
        self.assertEqual(fields["width"], "240")
        self.assertNotIn("key", fields)
        self.assertEqual(trace, ["1 RATICK   00000001 00000002", "key=not-a-field"])

    def test_formats_rotation_grid_and_clear(self):
        from PIL import Image
        self.put(0, raw8888(), sidecar(0))
        self.put(1, raw565(), sidecar(1, "RGB565", mode="burst"))
        self.put(2, raw8888(), sidecar(2, rotation=270))
        self.put(3, raw8888(), sidecar(3, rotation=90))
        self.put(4, raw8888()[:1000], None)                       # incomplete: no sidecar
        self.put(5, raw8888()[:1000], sidecar(5))                 # truncated raw
        res = ipod_shots.run(self.src, self.out, clear=True, log=lambda *a: None)
        self.assertEqual(res["images"], [0, 1, 2, 3])
        self.assertEqual(res["incomplete"], [4])
        self.assertEqual(res["failed"], [5])
        a = Image.open(self.out / "0000.png").convert("RGB")
        self.assertEqual(a.size, (W, H))
        for x, y in ((0, 0), (17, 300), (239, 431)):
            self.assertEqual(a.getpixel((x, y)), pixel(x, y))
        b = Image.open(self.out / "0001.png").convert("RGB")
        for x, y in ((5, 9), (200, 400)):
            for got, want in zip(b.getpixel((x, y)), pixel(x, y)):
                self.assertLessEqual(abs(got - want), 7)
        # 270 (hb_landscape_copy right): logical (x, y) sits at panel (y, 431 - x).
        c = Image.open(self.out / "0002.png").convert("RGB")
        self.assertEqual(c.size, (H, W))
        self.assertEqual(c.getpixel((10, 20)), pixel(20, 431 - 10))
        # 90: logical (x, y) sits at panel (239 - y, x).
        d = Image.open(self.out / "0003.png").convert("RGB")
        self.assertEqual(d.getpixel((10, 20)), pixel(239 - 20, 10))
        self.assertTrue((self.out / "grid.png").is_file())
        self.assertIn("0001.png", (self.out / "index.txt").read_text())
        # Captures copied and verified byte for byte left the device (0005
        # is kept on the Mac in raw/ though it does not decode); the
        # incomplete one stays.
        left = sorted(p.name for p in self.src.iterdir())
        self.assertEqual(left, ["0004.raw"])
        self.assertTrue((self.out / "raw/0005.raw").is_file())
        self.assertTrue((self.out / "raw/0002.txt").is_file())

    def test_no_clear_keeps_everything(self):
        self.put(0, raw8888(), sidecar(0))
        ipod_shots.run(self.src, self.out, log=lambda *a: None)
        self.assertEqual(len(list(self.src.iterdir())), 2)

    def test_missing_device(self):
        with self.assertRaises(SystemExit):
            ipod_shots.run(self.src / "nope", self.out, log=lambda *a: None)


if __name__ == "__main__":
    unittest.main()
