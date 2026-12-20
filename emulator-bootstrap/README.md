# NanoEmu bring-up (emulator only — never flash)

This folder proves the ReadAlong `.nanoapp` runs on the real NanoApps LVGL
runtime in NanoEmu, and stages a demo disk for it. **None of this is firmware
and nothing here writes to a physical iPod.**

## Why a bring-up bootstrap is needed

The assisted RetailOS kit starts from a private SDRAM capture. That capture
was taken while an old NanoApps resident was loaded:

- its Home triple-click entry branches into a stale heap address, so the kit's
  `boot.cjs` restores stock hooks and a fresh heap;
- after that, stock Home boots fine, but the captured UI snapshot does not
  call the home action slot again after the filesystem mounts.

So a plain `boot.cjs` + `NANO7_FILES=<NanoApps disk>` boot shows the stock
Home screen and no NanoApps icons.

## What the bootstrap does

`bootstrap.c` is an emulator-only variant of NanoApps'
`system/disk_bootstrap/disk_bootstrap.c`:

1. `build_blob.py` relocates `bringup_bootstrap.hbapp` to `0x09F00000` in the
   emulated RAM (os-image). `patch_boot.py` copies that blob into the kit's
   launcher and points the three Home/template slots at its handlers.
2. On the first user touch after the filesystem is ready, the hooked touch-post
   entry loads the **official** `/Library/resident.hbapp` from the staged
   NanoApps disk using the normal HBA checked loader, forwards the touch to the
   original handler, and then invokes the resident's `NanoAppsInitialize`
   action after the touch returns.
3. The resident registers the apps (trace ring shows `APPCAT 0x2e` = 46 apps on
   the official disk), schedules its Home refresh, and the NanoApps pages
   appear on the stock Home carousel.

`run_demo.sh` deliberately does **not** use `/Apps/.autolaunch`: in this
assisted snapshot the resident's refresh timer fires mid-transition and the
captured UI aborts (`0x0802d6bc`). The driver instead swipes to the ReadAlong
icon on Home page 7 and taps it. This is an emulator-snapshot quirk, not a
ReadAlong bug.

## Prerequisites

- NanoEmu kit: `/Users/zeus/hub/NanoEmu/runs/retailos-working-v2` (override
  with `KIT=...`) with its local private capture, `Firmware.MSE`, boot ROM,
  and `NanoEmu-fixed.app`.
- Official `NanoApps-disk.zip` extracted to `$KIT/nanoapps-disk/Files`
  (`Apps/`, `Data/`, `iOS/`, `Library/resident.hbapp`).
- `arm-none-eabi-gcc` 16.2, Node 22+, Python 3 + Pillow.
- A local NanoApps checkout at
  `/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps` (only needed to build
  `app/build_nanoapp.sh`; `bootstrap.c` compiles against its SDK headers).
- The pinned LVGL checkout linked as `$NANOAPPS/lvgl` and icon dependencies
  under `$NANOAPPS/tools/dependencies/` (used by `package_app.py`).

## Run

```sh
# 1. Build the .nanoapp (needs NanoApps checkout + LVGL)
app/build_nanoapp.sh

# 2. Build a ReadAlong package (see host/README or docs); for the fixture:
python3 host/readalong_pack.py pack ...   # or use fixture/dist once built

# 3. Headless demo: boots, opens ReadAlong, saves a 240x432 screenshot
emulator-bootstrap/run_demo.sh fixture/dist/the-lantern-keeper
# -> evidence/emulator/readalong-emulator.png

# 3b. Watch it in the NanoEmu window instead
SCREEN=cocoa emulator-bootstrap/run_demo.sh fixture/dist/the-lantern-keeper
# Choose English (US) -> Done, swipe left to Home page 7, tap ReadAlong.
```

Already-tested evidence from this environment:

- `evidence/emulator/readalong-emulator.png` — ReadAlong running in NanoEmu:
  "The Lantern Keeper", title "The Light on the Point", highlighted first
  sentence, progress bar with `1 / 4`, `MOCK` badge and "Demo clock: no device
  audio sync", Menu button.
- `emulator-run.log` — NanoApps bootstrap log with `APPCAT 0x2e`, no abort or
  guest reboot.
- **Limitation:** in this bring-up, NanoApps apps render their first screen but
  do not process in-app touch input or LVGL timer callbacks (stock Books is
  likewise unresponsive). Home taps, app launch and first render work; follow
  and tap interactions are verified by the macOS mock selftest and core tests,
  not inside NanoEmu. The screenshot is launch/render evidence only.

## Tested revisions

- NanoEmu kit commit `50a7535` (`retailos-stable`) with fixed QEMU built
  `2026-12-17`; firmware 1.1.2 / 39A10023.
- Official NanoApps disk release: `Library/resident.hbapp` 49,188 bytes, HBVR
  ABI 2, firmware `0x00010102`, version `0x6b1bb1c1` (build
  `e81e15083f7df77bf5779026d08d4b351f7cf5f1`).
- ReadAlong `.hbapp` (current build): 260,008 bytes, HRL1 image 254,996 bytes,
  span 1,129,540 bytes, entry offset `0x3ce0`, 1,247 ABS32 relocations.
- Blob metadata (`build_blob.py`): base `0x09F00000`, entry offset `0x390`,
  image 2,764 bytes, span 12,092 bytes, 33 relocations.

## Limits

- Emulator results only. No physical iPod was connected or flashed.
- The NanoEmu snapshot creates a fresh data volume per run and does not play
  the book audio in this demo; the app shows its clearly labelled in-app demo
  clock because `/Data/ReadAlong/.mock_clock` is staged.
- The bootstrap blob is tied to this exact 39A10023 capture and address layout.
  Do not reuse it on hardware or another firmware.
