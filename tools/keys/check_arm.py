#!/usr/bin/env python3
"""Exercise the wrapped ARM dispatcher in isolation, without an iPod."""
import argparse
from pathlib import Path
import struct
import subprocess
import sys

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0,
                               UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_SP)

BASE, RAM, RETURN = 0x09500000, 0x09900000, 0x09901000
STOCK = 0x0823e520
APP, PREFIX, V2 = 0x1009D54E, 0x52414D44, 0x52414B32
KEY = "HandlePlayPause"
ARGS = UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2


def check(stage):
    sys.path.insert(0, str(stage / "tools"))
    import wrap_resident_slot
    slot = (stage / "ReadAlongKeys-v2.slot").read_bytes()
    blob, version = wrap_resident_slot.validate_slot(slot)
    elf = stage / "system/silver_resident/build/readalong_keys.reloc.elf"
    rows = subprocess.check_output(["arm-none-eabi-nm", elf], text=True).splitlines()
    symbols = {line.split()[-1]: BASE + int(line.split()[0], 16)
               for line in rows if len(line.split()) == 3}
    _, _, size, span, count, _ = struct.unpack_from("<6I", blob)
    image = bytearray(blob[24:24+size])
    for offset, in struct.iter_unpack("<I", blob[24+size:]):
        ptr, = struct.unpack_from("<I", image, offset)
        struct.pack_into("<I", image, offset, ptr+BASE)
    u = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    u.mem_map(BASE, (span + 4095) & ~4095)
    u.mem_write(BASE, bytes(image))
    u.mem_map(RAM, 0x10000)
    u.mem_map(STOCK & ~4095, 4096)
    shared = symbols["s_keys"]
    # Independent layout from hb_shared.h in both 8a4c032 and the app SDK.
    media = shared + 0xe0
    trace, stock = [], []

    def write(addr, *words):
        u.mem_write(addr, struct.pack("<" + "I"*len(words), *words))

    def read(addr, n=1):
        return struct.unpack("<" + "I"*n, u.mem_read(addr, 4*n))

    def observe(cpu, address, size, context):
        a, b, c = (cpu.reg_read(reg) for reg in ARGS)
        if address == STOCK:
            stock.append((a, b, c))
            cpu.reg_write(UC_ARM_REG_R0, 77)
        elif address == symbols["hb_trace_log"]:
            tag = bytes(cpu.mem_read(a, 8)).split(b"\0")[0].rstrip()
            trace.append((tag, b, c))
        else:
            cpu.reg_write(UC_ARM_REG_R0, 123456)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    for addr in [STOCK, symbols["hb_trace_log"], symbols["hb_time_uptime_us"]]:
        u.hook_add(UC_HOOK_CODE, observe, begin=addr, end=addr)

    checks = 0
    def run(name, expected, query=False, app=APP):
        nonlocal checks
        write(symbols["s_cur_app_id"], app)
        u.mem_write(RAM, (name or "").encode() + b"\0")
        args = (0x12345678, RAM if name is not None else 0, 0xdeadbeef if query else 7)
        for reg, value in zip(ARGS, args):
            u.reg_write(reg, value)
        u.reg_write(UC_ARM_REG_SP, RAM + 0xff00)
        u.reg_write(UC_ARM_REG_LR, RETURN | 1)
        trace.clear()
        stock.clear()
        u.emu_start(symbols["ra_global_action_hook"] | 1, RETURN, count=10000)
        assert u.reg_read(UC_ARM_REG_PC) == RETURN
        assert u.reg_read(UC_ARM_REG_R0) == (1 if expected else 77), (name, stock, trace)
        assert stock == ([] if expected else [args]), (name, stock)
        checks += 1

    actions = [KEY, KEY+"DoubleClick", KEY+"TripleClick"]
    other = [None, "", "HandleVolumeUp", "HandleVolumeDown", "HandleHome",
             "HandleSleep", KEY+"PressAndHold", KEY+"Released", KEY+"DoubleClickAndHold",
             KEY+"TripleClickAndHold", KEY+"TV", KEY+"DoubleClickX", "HandleRemoteNext"]
    write(media, PREFIX, 0xfffffffe, V2, 2, 2, 16)
    for name in actions:
        run(name, True, query=True)
        assert not trace
        run(name, False, app=APP+1)
    for name in other:
        run(name, False)
        run(name, False, query=True)
        assert not trace
    assert read(media + 4) == (0xfffffffe,)
    for k in range(39):
        code = 1 + k%3
        run(actions[code-1], True)
        seq = (0xffffffff + k) & 0xffffffff
        assert trace == [(b"RAKEYEV", code, 123456), (b"RAPHK", APP, seq)]
        assert read(media + 4) == (seq,)
        assert read(media + 24 + (seq%16)*12, 3) == (seq, code, 123456)
    for claim in (0, 3):
        write(media + 12, claim)
        for name in actions + other:
            run(name, False)
            assert not trace
    write(media, PREFIX, 99, V2, 1)
    for name in actions:
        run(name, True)
    assert read(media + 4, 3) == (100, 1, 1)
    write(media, 0, 100, V2, 2)
    run(KEY, False)
    write(media, PREFIX, 100, V2, 2, 99, 16)
    run(KEY, False)
    print(f"PASS {checks} ARM dispatch calls, version {version}, {count} relocations, "
          f"hook +0x{symbols['ra_global_action_hook']-BASE:x}, 39 ring events")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", type=Path)
    if not __debug__:
        parser.error("assertions must be enabled")
    check(parser.parse_args().stage)
