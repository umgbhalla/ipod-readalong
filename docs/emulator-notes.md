# NanoEmu notes for ReadAlong Phase 0

All emulator results below are **emulator-only**. **No hardware was
connected, flashed, or tested in this environment; every hardware result is
NOT RUN.** The kit directory (`NanoEmu/runs/retailos-working-v2`) and inputs
are private/local and outside Git.

## Kit and stock boot

- Run dir: `/Users/zeus/hub/NanoEmu/runs/retailos-working-v2`.
- Normal launch: `./run-window.sh` (or `Start.command`) -> `reproduce-here.sh`
  -> `node boot.cjs <qemu> <capture> <Firmware.MSE> <bootrom-vrom.bin>`.
  It uses `NanoEmu-fixed.app`, `SCREEN=cocoa`, `HOST_AUDIO=1`,
  `NANO7_RTC=local`, `ICOUNT=off`, and `NANO7_FILES=$PWD/Files` if present.
- Inputs: `NanoInspector-39A10023-SDRAM-32MiB.bin`, `Firmware.MSE`,
  `bootrom-vrom.bin`, `reset.txt`, `fixture.json` (SHA-256 checked).
- Stock assisted boot works: Language screen (English (US), Done) -> Home.
  Kit docs: `README.md`, `FIXES.md`; research:
  `../../docs/research/audio-path.md`, `interfaces-feasibility.md`.

## Captured RAM has stale NanoApps resident hooks

- The capture was taken from a device with the NanoApps resident installed.
  Its Home triple-click entry (`0x08241750`, file offset `0x241750`) branches
  into the resident's private heap code; the stock 10-byte prefix is intact
  (`fixture.json: homeTriple.expected/restore`).
- Leaving the captured hooks in place crashes: two owner sessions aborted with
  the resident hook as a register target (`FIXES.md`). The probe variant
  `boot-nanoapps-probe.cjs` keeps them; its run `nanoapps-probe.out` shows a
  guest reboot (`guest reboot: next-boot mode`).
- Fixed `boot.cjs` / `boot-nanoapps-bootstrap.cjs` restore the stock prefix,
  copy stock UI slot targets (`0x7cba1c`, `0x7cbb64`, `0x7cbb6c`, `0x7ab8a4`)
  and re-zero heap state before boot.

## Emulator-only NanoApps bring-up (current, verified in NanoEmu)

- Sources: `ipod-readalong/emulator-bootstrap/` — `bootstrap.c` (emulator-only
  variant of NanoApps' disk bootstrap, `-DHB_RELOC_BOOT_ONLY`),
  `build_blob.py` (relocates `bringup_bootstrap.hbapp` to `0x09F00000` and
  writes the relocated blob + `meta.json`), `patch_boot.py` (generates the kit's
  `boot-nanoapps-bootstrap.cjs` from kit `boot.cjs`), `stage_demo.py`,
  `run_demo.sh`, `README.md`. Never flash these artifacts.
- Blob metadata (`emulator-bootstrap/build/meta.json`, kit
  `nanoapps-bootstrap/meta.json`): base `0x9F00000` (166,723,584), entry offset
  `0x390` (912), image 2764 B, span 12,092 B, 33 relocs; `wait_action` 0x4c
  (76), `wait_raw` 0x94 (148), `wait_template` 0x3c (60).
- Mechanism: the bootstrap hooks the three Home/template slots AND the
  touch-post entry `0x084a27f6` (trampoline copies its 12-byte stock prologue
  and emits an absolute jump). On the first touch after the filesystem is
  ready it calls `try_load(5)`, **forwards the touch to the original handler**,
  then calls `initialize(0)` after the touch returns. That invokes the
  resident's `action_hook`/`NanoAppsInitialize` once, which registers the
  catalog and schedules the Home refresh.
- Verified emulator result: the trace ring showed `APPCAT 0x2e` — 46 app
  registrations (`0x2e` = 46 apps on the official disk, `APPADD...`). NanoApps
  Home pages appeared (e.g. page 2: Clock, Settings, iOS, Blocks, Books,
  Breakout; page 3: Calculator, Calendar, Chess, Clock, Connect4, Contacts).
  The stock Books app opened its library in the emulator (screenshot
  `kit/nanoapps-bootstrap/evidence/16-books-app.png`).
- Our ReadAlong `.nanoapp` (`ReadAlong.zip` from `ipod-readalong/dist/`,
  287,344-byte `.hbapp`, HRL1 entry `0x3790`, image `0x44ee0`, span `0x1047c4`)
  was staged with the fixture package at `/Data/ReadAlong` and `.mock_clock`,
  then opened manually from Home page 7 (row 2, col 2). Screenshot
  `ipod-readalong/evidence/emulator/readalong-emulator.png` shows "The Lantern
  Keeper", "The Light on the Point", the highlighted sentence, progress `1 / 4`,
  a `MOCK` badge and "Demo clock: no device audio sync" (the emulator has no
  playable stock audio for this demo). Log:
  `ipod-readalong/evidence/emulator/emulator-run.log` (no abort/guest reboot).
- Demo command: `emulator-bootstrap/run_demo.sh [PACKAGE_DIR]` (headless,
  screenshot to `evidence/emulator/`) or `SCREEN=cocoa emulator-bootstrap/run_demo.sh`
  for the NanoEmu window. It stages via `stage_demo.py` on the official disk
  (`kit/nanoapps-disk/Files`), taps Home page 7 manually (via QMP/`nano.cjs`).
- Known emulator-snapshot limitation: `/Apps/.autolaunch` with `hb.readalong`
  was tried and aborts during the Home transition (ABORT fault PC `0x0802d6bc`,
  guest reboot) because the resident's refresh timer fires mid-navigation.
  Manual tap after Home settles works. This is an emulator-snapshot quirk,
  not a ReadAlong bug.

## History of earlier failed attempts (superseded)

- `nanoapps-bootstrap-probe.out` .. `-probe9.out` and evidence
  `01-initial` .. `12-probe9-home`: early variants reached stock Home with 8
  stock icons only (page 2: Clock, Settings); the touch-post hook and
  `try_load` ordering were not yet in place. Superseded by the verified
  results above (`13-probe10-home` .. `16-books-app`, `nanoapps-page-*`).

## Cleanup and known limits

- 129 old `nano7-run-*` directories under the kit were cleaned up, freeing
  about 38 GB (disk free went from ~15 GB to ~53 GB). They are not part of
  the repo; private inputs and `nano7-run-*`/`accept-out/` stay local.
- Fresh data volume per run: each process rebuilds the FAT32 image from
  `Files/`/`NANO7_FILES`; NAND, FTL, persistent snapshots and IPSW-only cold
  boot are outside this model (`FIXES.md`).
- Media DB / music playback: a generated three-track library with scheme-3
  HashAB and all six SQLite artifacts still showed "No Music"; traces showed
  reads of `iPod_Control/iTunes/iTunes Library.itlp` but none of the first
  blocks of `Library.itdb` or `iTunesCDB`, so real RetailOS track playback is
  unverified on this fixture (`FIXES.md`, `interfaces-feasibility.md`). Host
  audio works: CoreAudio activates after the guest primes PCM, and a synthetic
  I2S test matched the QEMU WAV backend byte-for-byte. The ReadAlong demo
  therefore uses a labelled mock clock, not device audio sync.
- Hardware audio integration points (SDK media API, state, seek, screen-off,
  buttons) remain unverified on hardware: see `docs/phase0-audio-backend.md`.
  **HARDWARE RESULTS: NOT RUN.**
