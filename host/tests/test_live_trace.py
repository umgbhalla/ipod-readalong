"""Exercise only in-memory boot reports and trace snapshots."""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import live_trace as trace


class SnapshotTests(unittest.TestCase):
    def setUp(self):
        self.address = 0x09400000
        self.report = bytearray(512)
        for i, x in [(0x2c, 0x32505452), (0x16c, 0x4c495645), (0x150, self.address)]:
            struct.pack_into("<I", self.report, i, x)
        self.data = bytearray(trace.SIZE)
        self.end = self.generate(270)

    def generate(self, count, boot=3):
        for i in range(count):
            struct.pack_into("<8sII", self.data, 16 + i % 256 * 16, b"RAPOS", i, 1)
        h = struct.pack("<IIII", 0x48425452, count % 256, count, boot)
        self.data[:16] = h
        return h

    def read(self, address, size):
        return {(trace.REPORT, 512): self.report, (self.address, trace.SIZE): self.data,
                (self.address, 16): self.end}[(address, size)]

    def test_wrap_and_simultaneous_writer(self):
        self.end = struct.pack("<IIII", 0x48425452, 17, 273, 3)
        boot, count, rows = trace.snapshot(self.read)
        self.assertEqual((boot, count), (3, 270))
        self.assertEqual(rows, [("RAPOS", i, 1) for i in range(18, 270)])
        self.end = self.generate(4)
        self.assertEqual(trace.snapshot(self.read)[2], [("RAPOS", i, 1) for i in range(4)])

    def test_reject_mixed_boot_short_read_bad_pointer_and_torn_index(self):
        self.end = struct.pack("<IIII", 0x48425452, 14, 270, 4)
        with self.assertRaises(ValueError):
            trace.snapshot(self.read)
        self.end = self.generate(270)
        self.data[4] ^= 1
        with self.assertRaises(ValueError):
            trace.snapshot(self.read)
        self.data.pop()
        with self.assertRaises(ValueError):
            trace.snapshot(self.read)
        struct.pack_into("<I", self.report, 0x150, 0xFFFFFFFF)
        with self.assertRaisesRegex(ValueError, "ring address"):
            trace.snapshot(self.read)
