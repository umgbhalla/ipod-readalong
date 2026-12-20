#!/usr/bin/env python3
"""Replay only the 39A10023 LPCM mixer and its stream cursor in Unicorn 2.

Supply a local NanoInspector SDRAM capture. No device I/O. No image patches.
The synthetic 16-bit ramp makes skipped or duplicated samples visible.
"""
import argparse
import hashlib
from pathlib import Path
import struct

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_MEM_READ, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                               UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_FPSCR)

SHA = "1fb98d792cad14218087eb8f24d8aeb3944d0ea17eb757abae450f91efd7cfc5"
BASE = 0x08000000
VOICE, SOURCE, INPUT, OUTPUT, STACK, STOP = 0x10000, 0x11000, 0x20000, 0x30000, 0x50000, 0x51000


def probe(dump, rate, frames, demand=512, gain=32767, channels=2):
    m = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    m.mem_map(VOICE, 0x50000)
    for start, end in ((0x0842D000, 0x0842F000), (0x08631000, 0x08634000),
                       (0x0865E000, 0x08665000), (0x086C6000, 0x086C7000),
                       (0x087B6000, 0x087B7000)):
        m.mem_map(start, end - start)
        m.mem_write(start, dump[start - BASE:end - BASE])
    m.reg_write(UC_ARM_REG_C1_C0_2, 0xF << 20)
    m.reg_write(UC_ARM_REG_FPEXC, 1 << 30)
    m.reg_write(UC_ARM_REG_FPSCR, 0x03000F00)

    def store(addr, *values):
        m.mem_write(addr, struct.pack("<" + "I" * len(values), *values))

    def load(addr):
        return int.from_bytes(m.mem_read(addr, 4), "little")

    def call(pc, *args):
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            m.reg_write(reg, value)
        m.reg_write(UC_ARM_REG_SP, STACK)
        m.reg_write(UC_ARM_REG_LR, STOP)
        m.emu_start(pc, STOP, timeout=2_000_000, count=1_000_000)
        if m.reg_read(UC_ARM_REG_PC) != STOP or m.reg_read(UC_ARM_REG_SP) != STACK:
            raise RuntimeError("incomplete mixer call")
        return m.reg_read(UC_ARM_REG_R0)

    # Format setup and the initial copy from 0x08631324..54.
    store(VOICE + 0x0C, 44100, 16, 2)
    if call(0x08631610, VOICE, rate, 16, channels) != 1:
        raise ValueError("format rejected")
    store(VOICE + 0x24, load(VOICE + 0x28))
    store(VOICE + 0x2C, load(VOICE + 0x30))
    store(VOICE + 0x34, load(VOICE + 0x38))
    store(VOICE + 0x7C, load(VOICE + 0x84), load(VOICE + 0x88))
    store(VOICE + 0x50, frames)
    store(VOICE + 0x64, gain, gain)
    store(VOICE + 0xA8, SOURCE)
    # Build the PCM source as in setSource, 0x08630060..94.
    store(SOURCE, 0x087B6DD4)
    stride = channels*2
    store(SOURCE + 0x18, stride)
    store(SOURCE + 0x30, INPUT, INPUT, INPUT + frames * stride)
    m.mem_write(INPUT, b"".join(struct.pack("<hh", 2*i, -2*i)[:stride] for i in range(frames)))
    overread, work = 0, 0

    def outside(_, access, address, size, value, data):
        nonlocal overread
        overread = max(overread, address + size - (INPUT + frames*stride))

    def instruction(*_):
        nonlocal work
        work += 1

    m.hook_add(UC_HOOK_MEM_READ, outside, begin=INPUT+frames*stride, end=OUTPUT-1)
    hook = m.hook_add(UC_HOOK_CODE, instruction)
    rendered = 0
    for turn in range(1 + frames*2 // demand + 4):
        got = call(0x08632574, VOICE, demand, OUTPUT + rendered*4)
        if not turn:
            m.hook_del(hook)
            m.ctl_flush_tb()
        if got == 0:
            break
        if got > demand:
            raise ValueError("excess output")
        rendered += got
    else:
        raise RuntimeError("did not drain")
    if gain == 32767:
        for i, (left, right) in enumerate(struct.iter_unpack("<hh", m.mem_read(OUTPUT, rendered*4))):
            x = i * 2 * rate // 44100
            if (left, right) != (x, -x if channels == 2 else x):
                raise ValueError(f"wrong ramp at {i}: {left} {right}")
    remaining = load(VOICE+0x50)
    if load(SOURCE+0x30) != INPUT + stride*(frames-remaining):
        raise ValueError("source counter disagrees with cursor")
    print(f"{rate}Hz channels={channels} n={frames} gain={gain} request={demand} mix={load(VOICE+0x7C):08x} "
          f"first_instructions={work} output={rendered} remaining={remaining} overread={overread}")
    return rendered, remaining, overread


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("capture", type=Path)
    dump = ap.parse_args().capture.read_bytes()
    if hashlib.sha256(dump).hexdigest() != SHA:
        ap.error("unrecognized image")
    for rate, n in ((44100, 14112), (22050, 7056)):
        for gain in (32767, 16000):
            probe(dump, rate, n, 512, gain)
    for gain in (32767, 16000):
        probe(dump, 44100, 14112, 512, gain, channels=1)
    for demand in (127, 256, 441, 1024):
        probe(dump, 22050, 7056, demand)
