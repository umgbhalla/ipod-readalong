#!/usr/bin/env python3
"""Create the emulator-only NanoApps bring-up launcher from the NanoEmu kit.

The kit's boot.cjs deliberately restores stock hooks and the stock Home
triple-click function because the captured RAM contains a stale NanoApps
resident. This variant keeps the stock restoration for Home triple-click, then
installs our current bring-up bootstrap at 0x09F00000 and points the three UI
slots at its handlers. Nothing here touches a physical iPod.
"""
import argparse
import os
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

# The device heap (default for every ReadAlong NanoEmu run). NanoEmu's
# RetailOS reports a 4 MiB largest free OS heap block when an app launches;
# the user's nano reports 2 MiB (rc1/rc2a traces: HEAPMAX 0x00200000), and
# hb_os_heap_largest() is a power of two at most the real block. Clamping
# only the query (the old way) left every real allocation succeeding, which
# hid F11 slides falling back for memory. Instead, at the loader's HEAPMAX
# query (the trace ring's last record is RLHDR) real ballast blocks are
# taken from the guest heap through the firmware allocator, so the largest
# block becomes RA_DEVICE_HEAP bytes (default 2 MiB) for the app's whole
# life: allocations really fail as on the device. RA_DEVICE_HEAP=0 keeps
# NanoEmu's full heap; RA_DEVICE_HEAP_FREE=N also caps the total free heap
# at launch (stress). boot.log: HEAPBALLAST {F0, L0, L1, F1, got}.
# RA_DEVICE_HEAP_FRAG=1 models a nano after some use: the free heap is cut into
# pinned pieces of 1.5x RA_DEVICE_HEAP (so the query reads RA_DEVICE_HEAP) and
# RA_DEVICE_HEAP_FREE says how much of it stays free in total.
# RA_HEAP_LOG=1 keeps the query trapped after the ballast and logs every
# loader query (ring top RLHDR, then HEAPMAX) as "HEAPQ <tag> <largest>",
# so each launch's real largest block is in boot.log however long the run
# (the trace ring keeps only 256 records). tools/relaunch_guest.py uses it.
HEAP_Z0_OLD = "for(let a of [...pts,...diskBreakpoints,0x8001190,0x080fe3a0])"
HEAP_Z0_NEW = "for(let a of [...pts,...diskBreakpoints,0x8001190,0x080fe3a0,0x0800cbb8])"
HEAP_HOOK = "calls[hex(pc)]=(calls[hex(pc)]||0)+1;"
HEAP_JS = r"""
const HL=0x0800cbb8,HF=0x08417824,HA=0x0842b440,HD=0x0842d86c,TRAP=0x08001190;
if(!globalThis.HB)globalThis.HB={done:false,gen:null,orig:null,hits:0,rebp:false};
const HB=globalThis.HB;
const hbIssue=async(c)=>{let b=Buffer.from(HB.orig);c[1].forEach((v,i)=>b.writeUInt32LE(v>>>0,4*i));b.writeUInt32LE((TRAP|1)>>>0,56);b.writeUInt32LE(c[0]>>>0,60);let ps=b.readUInt32LE(64);b.writeUInt32LE((ps|0x20)>>>0,64);await ok('G'+b.toString('hex'))};
const hbStep=async(v)=>{let r=HB.gen.next(v);if(!r.done){await hbIssue(r.value);return}
 HB.gen=null;let b=Buffer.from(HB.orig);
 if(r.value&&r.value.ret!==undefined){let olr=b.readUInt32LE(56);b.writeUInt32LE(r.value.ret>>>0,0);b.writeUInt32LE((olr&~1)>>>0,60);let ps=b.readUInt32LE(64);b.writeUInt32LE(((olr&1)?(ps|0x20):(ps&~0x20))>>>0,64)}
 await ok('G'+b.toString('hex'));
 if(HB.rebp)await ok('Z0,'+hex(HL)+',2');};
const hbRingTop=async()=>{try{let ring=Buffer.from(await cmd('m'+hex(0x086c9b84+0x150)+',4'),'hex').readUInt32LE(0);if(ring<0x08000000||ring>=0x0c000000)return 0;let h=Buffer.from(await cmd('m'+hex(ring)+',10'),'hex');if(h.readUInt32LE(0)!==0x48425452)return 0;let c=h.readUInt32LE(8);if(!c)return 0;return Buffer.from(await cmd('m'+hex(ring+16+((c-1)%256)*16)+',4'),'hex').readUInt32LE(0)}catch(e){return 0}};
function* hbDevice(){const T=TARGET;let F0=yield [HF,[]];let L0=yield [HL,[]];const got=[];
 if(FRAG){const held=[];for(let i=0;i<64;i++){let L=yield [HL,[]];if(L<=T)break;let p=yield [HA,[T*3/2,2]];if(!p)break;held.push(p);yield [HA,[4096,2]]}
  let kept=held.length;while(held.length){let F=yield [HF,[]];if(FREECAP>0&&F+T*3/2>FREECAP)break;yield [HD,[held.pop()]]}
  let L1=yield [HL,[]];let F1=yield [HF,[]];
  console.log('HEAPBALLAST',JSON.stringify({F0,L0,L1,F1,pieces:kept,kept:held.length}));if(LOGQ)console.log('HEAPQ RLHDR',L1);return LOGQ?{ret:L1}:undefined}
 if(L0>T){let p=yield [HA,[L0-T,2]];got.push([L0-T,p])}
 for(let i=0;i<64;i++){let L=yield [HL,[]];if(L<=T+64)break;let p=yield [HA,[L-T,2]];got.push([L-T,p]);if(!p)break}
 for(let i=0;FREECAP>0&&i<2000;i++){let F=yield [HF,[]];if(F<=FREECAP)break;let n=Math.min(1048512,F-FREECAP);let p=yield [HA,[n,2]];got.push([n,p]);if(!p)break}
 let L1=yield [HL,[]];let F1=yield [HF,[]];
 console.log('HEAPBALLAST',JSON.stringify({F0,L0,L1,F1,got}));if(LOGQ)console.log('HEAPQ RLHDR',L1);return LOGQ?{ret:L1}:undefined}
if(pc===TRAP&&HB.gen&&reg(13)===HB.orig.readUInt32LE(52)){await hbStep(reg(0));continue}
if(pc===HL&&!HB.gen){HB.hits++;HB.orig=Buffer.from(buf);await ok('z0,'+hex(HL)+',2');
 let tag=await hbRingTop();
 if(!HB.done&&tag===0x44484c52){HB.done=true;HB.rebp=LOGQ;HB.gen=hbDevice()}
 else{HB.rebp=LOGQ||!HB.done;HB.gen=(function*(t){const r=yield [HL,[]];
  if(LOGQ&&(t===0x44484c52||t===0x50414548))console.log('HEAPQ',t===0x44484c52?'RLHDR':'HEAPMAX',r);return {ret:r}})(tag)}
 await hbStep(undefined);continue}
"""


def device_heap(s, target, free_cap=0, log_queries=False, frag=False):
    if s.count(HEAP_Z0_OLD) != 1 or s.count(HEAP_HOOK) != 1:
        raise SystemExit("kit boot.cjs: no breakpoint loop for the device heap (RA_DEVICE_HEAP=0 skips it)")
    s = s.replace(HEAP_Z0_OLD, HEAP_Z0_NEW)
    js = HEAP_JS.replace("TARGET", str(target)).replace("FREECAP", str(free_cap))
    js = js.replace("LOGQ", "true" if log_queries else "false")
    js = js.replace("FRAG", "true" if frag else "false")
    return s.replace(HEAP_HOOK, HEAP_HOOK + js)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kit-boot", type=Path, required=True, help="NanoEmu kit boot.cjs")
    ap.add_argument("--out", type=Path, required=True, help="output boot-nanoapps-bootstrap.cjs")
    ap.add_argument("--device-heap", type=int, default=2 * 1024 * 1024,
                    help="largest free OS heap block at app launch, bytes (0: NanoEmu's own; env RA_DEVICE_HEAP wins)")
    args = ap.parse_args()
    s = args.kit_boot.read_text()
    if PATCH_OLD not in s:
        raise SystemExit("kit boot.cjs does not contain the expected stock-target block")
    if "homeTripleOffset" not in s:
        raise SystemExit("kit boot.cjs does not contain the expected homeTriple restoration")
    s = s.replace(PATCH_OLD, PATCH_NEW)
    target = int(os.environ.get("RA_DEVICE_HEAP", args.device_heap))
    if target:
        # Optional stress: also cap the total free heap at launch (ballast
        # pieces of at most 1 MiB, so the 2 MiB block the app loads into stays).
        s = device_heap(s, target, int(os.environ.get("RA_DEVICE_HEAP_FREE", "0")),
                        os.environ.get("RA_HEAP_LOG") == "1", os.environ.get("RA_DEVICE_HEAP_FRAG") == "1")
    args.out.write_text(s)
    print(f"wrote {args.out}" + (f" (device heap: largest block {target} bytes)" if target else " (full NanoEmu heap)"))


if __name__ == "__main__":
    main()
