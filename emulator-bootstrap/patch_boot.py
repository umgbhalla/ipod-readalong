#!/usr/bin/env python3
"""Create the emulator-only NanoApps bring-up launcher from the NanoEmu kit.

The kit's boot.cjs deliberately restores stock hooks and the stock Home
triple-click function because the captured RAM contains a stale NanoApps
resident. This variant keeps the stock restoration for Home triple-click, then
installs our current bring-up bootstrap at 0x09F00000 and points the three UI
slots at its handlers. Nothing here touches a physical iPod.
"""
import argparse
from pathlib import Path

PATCH_OLD = """// NanoApps hb_silver_uitask.h and silver_resident.c, stock Thumb targets.
for(const [slot,target] of [[0x7cba1c,0x085b49ad],[0x7cbb64,0x081c4505],[0x7cbb6c,0x082ae8dd],[0x7ab8a4,0x081e0a03]])patched.writeUInt32LE(target,slot);
"""

PATCH_NEW = """// NanoApps hb_silver_uitask.h and silver_resident.c, stock Thumb targets.
for(const [slot,target] of [[0x7cba1c,0x085b49ad],[0x7cbb64,0x081c4505],[0x7cbb6c,0x082ae8dd],[0x7ab8a4,0x081e0a03]])patched.writeUInt32LE(target,slot);
// Emulator-only bring-up: install our bootstrap copy in high RAM and route the
// three UI slots it owns to its relocated handlers. Never flash this.
{
  const bootDir=process.env.NANOAPPS_BOOTSTRAP_DIR||path.join(__dirname,'nanoapps-bootstrap');
  const meta=JSON.parse(fs.readFileSync(path.join(bootDir,'meta.json'),'utf8'));
  const blob=fs.readFileSync(path.join(bootDir,'disk_bootstrap.relocated.bin'));
  const off=meta.base-0x08000000;
  if(off<0||off+blob.length>patched.length)throw Error('bootstrap outside os-image');
  blob.copy(patched,off);
  for(const [slot,handler] of [[0x7cbb6c,meta.wait_action],[0x7cbb64,meta.wait_raw],[0x7ab8a4,meta.wait_template]])patched.writeUInt32LE((meta.base+handler)|1,slot);
  console.log('NanoApps bootstrap injected at','0x'+meta.base.toString(16),'entry','0x'+(meta.base+meta.payload_entry).toString(16));
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kit-boot", type=Path, required=True, help="NanoEmu kit boot.cjs")
    ap.add_argument("--out", type=Path, required=True, help="output boot-nanoapps-bootstrap.cjs")
    args = ap.parse_args()
    s = args.kit_boot.read_text()
    if PATCH_OLD not in s:
        raise SystemExit("kit boot.cjs does not contain the expected stock-target block")
    if "homeTripleOffset" not in s:
        raise SystemExit("kit boot.cjs does not contain the expected homeTriple restoration")
    s = s.replace(PATCH_OLD, PATCH_NEW)
    args.out.write_text(s)
    print(f"wrote {args.out}")


if __name__ == "__main__":
    main()
