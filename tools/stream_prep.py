#!/usr/bin/env python3
"""Prepare a long audiobook for ReadAlong's on-device PCM player.

The iPod app has no random-access file read, so the Mac transcodes the source
audio to a compact speech MP3 (mono, 22.05 kHz, CBR) and cuts it on MP3 frame
boundaries into small, self-contained segment files. Every segment carries a
few preroll frames from the previous segment so the decoder can start cleanly
from any segment while seeking.

The app reads one segment at a time, decodes it with minimp3 and feeds PCM to
the OS audio voice engine. Metadata is returned as JSON for the package
manifest (`audio.files[].stream`).

Usage:
  stream_prep.py --audio SRC --out-dir PKG/audio --metadata-out stream.json
"""
from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

# Layer III bitrate tables (kbps) by (version_group, bitrate_index).
# version_group is 1 for MPEG1 and 2 for MPEG2/MPEG2.5.
BITRATES = {
    1: [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0],
    2: [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0],
}
SAMPLE_RATES = {
    1: [44100, 48000, 32000],
    2: [22050, 24000, 16000],
    0: [11025, 12000, 8000],
}


class Mp3Error(Exception):
    pass


def parse_frames(data: bytes):
    """Return (frames, info) where frames is [(offset, length)] and info has
    the stream parameters of the first frame. Raises Mp3Error on bad data."""
    pos = 0
    if data[:3] == b"ID3" and len(data) >= 10:
        size = ((data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) | ((data[8] & 0x7F) << 7) | (data[9] & 0x7F)
        pos = 10 + size
        if data[5] & 0x10:
            pos += 10
    frames = []
    info = None
    n = len(data)
    while pos + 4 <= n:
        if data[pos] != 0xFF or (data[pos + 1] & 0xE0) != 0xE0:
            raise Mp3Error("lost MP3 sync at byte %d" % pos)
        b1, b2, b3 = data[pos + 1], data[pos + 2], data[pos + 3]
        version_bits = (b1 >> 3) & 3
        layer_bits = (b1 >> 1) & 3
        if layer_bits != 1:
            raise Mp3Error("not Layer III at byte %d" % pos)
        if version_bits == 3:
            vgroup, vgroup_id = 1, 3
        elif version_bits == 2:
            vgroup, vgroup_id = 2, 2
        elif version_bits == 0:
            vgroup, vgroup_id = 2, 0
        else:
            raise Mp3Error("reserved MPEG version at byte %d" % pos)
        br_idx = (b2 >> 4) & 15
        sr_idx = (b2 >> 2) & 3
        if br_idx in (0, 15) or sr_idx == 3:
            raise Mp3Error("invalid bitrate/sample-rate at byte %d" % pos)
        bitrate = BITRATES[vgroup][br_idx] * 1000
        sample_rate = SAMPLE_RATES[vgroup_id][sr_idx]
        padding = (b2 >> 1) & 1
        channels = 1 if ((b3 >> 6) & 3) == 3 else 2
        coef = 144 if vgroup == 1 else 72
        length = (coef * bitrate) // sample_rate + padding
        if length < 24 or pos + length > n:
            raise Mp3Error("truncated frame at byte %d" % pos)
        cur = {
            "version": vgroup,
            "bitrate_kbps": bitrate // 1000,
            "sample_rate": sample_rate,
            "channels": channels,
            "frame_samples": 1152 if vgroup == 1 else 576,
            "length": length,
        }
        if info is None:
            info = cur
        else:
            for k in ("version", "bitrate_kbps", "sample_rate", "channels", "frame_samples"):
                if cur[k] != info[k]:
                    raise Mp3Error("non-constant MP3 stream (%s changed at frame %d)" % (k, len(frames)))
        frames.append((pos, length))
        pos += length
    if not frames:
        raise Mp3Error("no MP3 frames found")
    if n - pos >= 4:
        raise Mp3Error("trailing bytes after last MP3 frame")
    return frames, info


def encode_mp3(audio: Path, out_mp3: Path, rate: int, bitrate_kbps: int, ffmpeg: str):
    cmd = [
        ffmpeg, "-v", "error", "-y", "-i", str(audio), "-vn",
        "-map_metadata", "-1", "-ac", "1", "-ar", str(rate),
        "-c:a", "libmp3lame", "-b:a", f"{bitrate_kbps}k",
        "-write_xing", "0", "-id3v2_version", "0", "-f", "mp3", str(out_mp3),
    ]
    subprocess.run(cmd, check=True)
    if not out_mp3.is_file() or out_mp3.stat().st_size == 0:
        raise Mp3Error("ffmpeg produced no MP3 output")


def prepare(
    audio: Path,
    out_dir: Path,
    rate: int = 22050,
    bitrate_kbps: int = 48,
    frames_per_segment: int = 1280,
    preroll_frames: int = 4,
    ffmpeg: str = "ffmpeg",
):
    """Transcode `audio` and write segment files under `out_dir/seg`.

    Returns the `stream` metadata dict for the manifest. Segment files are named
    `s0000.mp3`, `s0001.mp3`, ... under `seg/`."""
    if not audio.is_file():
        raise Mp3Error("audio not found: %s" % audio)
    if audio.suffix.lower() in (".m4p", ".aax", ".aa"):
        raise Mp3Error("DRM-protected audio is not accepted")
    if frames_per_segment < 32 or preroll_frames < 0 or preroll_frames > 32:
        raise Mp3Error("bad segment/preroll size")
    out_dir = Path(out_dir)
    seg_dir = out_dir / "seg"
    if seg_dir.exists():
        shutil.rmtree(seg_dir)
    seg_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="readalong-stream-") as td:
        tmp_mp3 = Path(td) / "stream.mp3"
        encode_mp3(Path(audio), tmp_mp3, rate, bitrate_kbps, ffmpeg)
        data = tmp_mp3.read_bytes()

    frames, info = parse_frames(data)
    if info["sample_rate"] != rate or info["bitrate_kbps"] != bitrate_kbps or info["channels"] != 1:
        raise Mp3Error("unexpected encoded stream parameters: %r" % (info,))
    total = len(frames)
    count = (total + frames_per_segment - 1) // frames_per_segment
    if count > 9999:
        raise Mp3Error("too many audio segments (%d); increase frames_per_segment" % count)
    for k in range(count):
        start = k * frames_per_segment
        stop = min(total, start + frames_per_segment)
        pre = min(preroll_frames, start) if k else 0
        first = start - pre
        parts = []
        for i in range(first, stop):
            off, ln = frames[i]
            parts.append(data[off:off + ln])
        (seg_dir / ("s%04d.mp3" % k)).write_bytes(b"".join(parts))

    frame_samples = info["frame_samples"]
    duration_ms = int(round(total * frame_samples * 1000.0 / info["sample_rate"]))
    meta = {
        "format": "mp3-cbr-segments",
        "codec": "mp3",
        "sample_rate": info["sample_rate"],
        "channels": info["channels"],
        "bitrate_kbps": info["bitrate_kbps"],
        "frame_samples": frame_samples,
        "frames_per_segment": frames_per_segment,
        "preroll_frames": preroll_frames,
        "total_frames": total,
        "segment_count": count,
        "dir": "audio/seg",
        "pattern": "s%04d.mp3",
        "duration_ms": duration_ms,
    }
    return meta


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--audio", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--rate", type=int, default=22050)
    ap.add_argument("--bitrate-kbps", type=int, default=48)
    ap.add_argument("--frames-per-segment", type=int, default=1280)
    ap.add_argument("--preroll-frames", type=int, default=4)
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--metadata-out", type=Path, default=None)
    args = ap.parse_args(argv)
    try:
        meta = prepare(args.audio, args.out_dir, args.rate, args.bitrate_kbps,
                       args.frames_per_segment, args.preroll_frames, args.ffmpeg)
    except subprocess.CalledProcessError as exc:
        print("ffmpeg failed: %s" % exc, file=sys.stderr)
        return 2
    except Mp3Error as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 2
    text = json.dumps(meta, indent=2) + "\n"
    if args.metadata_out:
        args.metadata_out.write_text(text, encoding="utf-8")
    print("prepared %d segments, %d frames, %d ms -> %s" % (
        meta["segment_count"], meta["total_frames"], meta["duration_ms"], args.out_dir / "seg"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
