"""MPEG version bits select sample-rate tables independently of bitrate groups."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import stream_prep


def frame(version, rate_index, length):
    # MPEG1 bitrate index 3 and MPEG2/2.5 index 6 are both 48 kbps.
    b1 = 0xE3 | version << 3
    b2 = (0x30 if version == 3 else 0x60) | rate_index << 2
    return bytes([0xFF, b1, b2, 0xC0]) + bytes(length - 4)


class StreamHeaderTests(unittest.TestCase):
    def test_mpeg1_and_lower_rate_tables(self):
        for version, rates in [(3, [44100, 48000, 32000]), (2, [22050, 24000, 16000]),
                               (0, [11025, 12000, 8000])]:
            for i, rate in enumerate(rates):
                with self.subTest(rate=rate):
                    samples = 1152 if version == 3 else 576
                    size = samples * 6000 // rate
                    frames, info = stream_prep.parse_frames(frame(version, i, size)*2)
                    self.assertEqual(frames, [(0, size), (size, size)])
                    self.assertEqual(info["sample_rate"], rate)
                    self.assertEqual(info["bitrate_kbps"], 48)
                    self.assertEqual(info["frame_samples"], samples)

    def test_reserved_and_mixed_versions(self):
        with self.assertRaises(stream_prep.Mp3Error):
            stream_prep.parse_frames(frame(1, 0, 156))
        with self.assertRaises(stream_prep.Mp3Error):
            stream_prep.parse_frames(frame(2, 0, 156) + frame(3, 0, 156))
