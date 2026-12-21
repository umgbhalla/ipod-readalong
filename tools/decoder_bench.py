#!/usr/bin/env python3
"""Compare ARM minimp3 builds on a 22050 or 44100 Hz mono first segment.

Needs arm-none-eabi-gcc, the NanoApps SDK, and Python unicorn 2. Counts
guest instructions, not iPod cycles. No device access.
"""
import argparse
import hashlib
import os
from pathlib import Path
import statistics
import struct
import subprocess
import tempfile

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm_const import (
    UC_ARM_REG_FPEXC, UC_ARM_REG_FPSCR, UC_ARM_REG_C1_C0_2, UC_ARM_REG_R0, UC_ARM_REG_R1,
    UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_LR, UC_ARM_REG_SP,
)

ROOT = Path(__file__).resolve().parents[1]
BASE, DEC, AUDIO, PCM, INFO, STACK, STOP = (
    0x10000, 0x80000, 0x90000, 0xe0000, 0xf0000, 0x1f0000, 0x1ff000
)


def build(folder, sdk, flags):
    elf = folder / "bench.elf"
    raw = folder / "bench.bin"
    # Keep SDK memory functions and libgcc in the same Thumb build as the app.
    obj = folder / "decoder.o"
    common = ["arm-none-eabi-gcc", "-Os", "-mcpu=cortex-a8", "-mthumb",
        "-mfloat-abi=soft", "-mfpu=neon", "-mword-relocations", "-nostdlib",
        "-ffreestanding", "-fno-builtin", "-fno-strict-aliasing",
        "-fno-jump-tables", "-ffunction-sections", "-fdata-sections",
        "-I", ROOT / "third_party", "-I", sdk / "freestanding"]
    subprocess.run([*common, *flags, "-c", ROOT / "app/minimp3_impl.c", "-o", obj],
                   check=True)
    subprocess.run([*common,
        "-Wl,-Ttext=0x10000,--gc-sections,-e,mp3dec_decode_frame",
        obj, sdk / "hb_blob_mem.c", "-lgcc", "-o", elf,
    ], check=True)
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", elf, raw], check=True)
    symbols = subprocess.check_output(["arm-none-eabi-nm", elf], text=True)
    addr = next(int(line.split()[0], 16) for line in symbols.splitlines()
                if line.endswith(" T mp3dec_decode_frame"))
    return raw.read_bytes(), addr | int("-marm" not in flags)


def measure(folder, sdk, flags, audio, frames, sample, sample_rate):
    image, entry = build(folder, sdk, flags)
    m = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    m.mem_map(BASE, 0x200000 - BASE)
    m.mem_write(BASE, image)
    m.mem_write(AUDIO, audio)
    m.reg_write(UC_ARM_REG_C1_C0_2, 0xf << 20)
    m.reg_write(UC_ARM_REG_FPEXC, 1 << 30)
    m.reg_write(UC_ARM_REG_FPSCR, 0x03000f00)  # SDK default for new FP tasks
    m.mem_write(STACK, struct.pack("<I", INFO))
    output = bytearray()
    pos = 0
    counts = []
    count = 0

    def instruction(*_):
        nonlocal count
        count += 1

    for i in range(frames):
        for reg, value in (
            (UC_ARM_REG_R0, DEC), (UC_ARM_REG_R1, AUDIO + pos),
            (UC_ARM_REG_R2, len(audio) - pos), (UC_ARM_REG_R3, PCM),
            (UC_ARM_REG_SP, STACK), (UC_ARM_REG_LR, STOP),
        ):
            m.reg_write(reg, value)
        count = 0
        hook = m.hook_add(UC_HOOK_CODE, instruction) if i in sample else None
        # Unicorn instruments translated blocks at first execution. Discard
        # translations on both hook transitions or warm code will be missed.
        if hook is not None:
            m.ctl_flush_tb()
        m.emu_start(entry, STOP, timeout=10_000_000)
        if hook is not None:
            m.hook_del(hook)
            m.ctl_flush_tb()
            if count < 1000:
                raise RuntimeError("incomplete instruction trace")
            counts.append(count)
        n = m.reg_read(UC_ARM_REG_R0)
        size, _, ch, rate = struct.unpack("<4i", m.mem_read(INFO, 16))
        if (n, ch, rate) != (576 * (sample_rate // 22050), 1, sample_rate) or not 0 < size <= len(audio) - pos:
            raise ValueError(f"unexpected MP3 frame {i}: {(n, size, ch, rate)}")
        pos += size
        output.extend(m.mem_read(PCM, n * 2))
    return output, counts, len(image)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("segment", type=Path)
    ap.add_argument("--sdk", type=Path, default=Path(os.environ.get(
        "NANOAPPS", ROOT.parent / "ipod-nano7-repos/nfzerox__NanoApps")) / "sdk")
    ap.add_argument("--frames", type=int, default=100)
    ap.add_argument("--samples", type=int, default=5)
    ap.add_argument("--rate", type=int, choices=(22050, 44100), default=22050)
    ap.add_argument("--vfp-only", action="store_true", help="compare only the ARM VFP variants")
    args = ap.parse_args()
    audio = args.segment.read_bytes()
    if not 1 <= args.samples <= args.frames or len(audio) > PCM - AUDIO:
        ap.error("need 1 <= samples <= frames and a segment <= 320 KiB")
    sample = {((i + 1) * args.frames // args.samples) - 1 for i in range(args.samples)}
    print("sampled frames", sorted(sample), "input", hashlib.sha256(audio).hexdigest())
    reference = None
    mismatch = False
    vfp = ["-marm", "-mfloat-abi=softfp", "-mfpu=vfpv3-d16", "-ffp-contract=off"]
    with tempfile.TemporaryDirectory() as tmp:
        for name, flags in (
            ("thumb-soft", []),
            ("thumb-soft-O2", ["-O2"]),
            ("arm-soft", ["-marm"]),
            ("arm-vfp", vfp),
            ("arm-vfp-O3", [*vfp, "-O3"]),
            ("arm-vfp-blocks", [*vfp, "-O3", "-DRA_MP3_BLOCKS"]),
        ):
            if args.vfp_only and not name.startswith("arm-vfp"):
                continue
            pcm, counts, size = measure(Path(tmp), args.sdk, flags, audio, args.frames, sample, args.rate)
            if reference is None:
                reference = pcm
            mismatch |= pcm != reference
            print(name, "bytes", size, "median", statistics.median(counts), "max", max(counts),
                  "counts", counts, "PCM equal", pcm == reference,
                  hashlib.sha256(pcm).hexdigest(), flush=True)
    if mismatch:
        raise SystemExit("PCM mismatch")


if __name__ == "__main__":
    main()
