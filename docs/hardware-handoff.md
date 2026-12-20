# Real iPod nano 7 handoff and Phase 0 plan

> **Status (2026-12-20): the reader app and the leaf-duet book package are
> installed on the connected blue nano 7 (`DCYJLP7PF0GP`). No firmware or
> `Library/resident.hbapp` was modified, and the existing `Apps/` were kept.
> The installation record and pre-install backup path are in
> `docs/device-install.md`. The Phase 0 stock-audio probe below has NOT been
> run, so the device app is still reader-only (follow/seek unsupported).**
>
> The procedure below is kept as the record of what was done and as the plan
> for the Phase 0 probe. It does not authorize any further write by itself.

## What is already known about the target

- The device is expected to be an iPod nano 7th generation on RetailOS
  **1.1.2 (39A10023)** with **NanoApps** installed (firmware + disk resident).
- Our app targets NanoApps runtime ABI **2**, firmware tag `0x00010102`, and
  was built against NanoApps `e81e15083f7df77bf5779026d08d4b351f7cf5f1`.
- No firmware change or reflash is required to *try* the reader app: NanoApps
  apps are a `.nanoapp` folder on the existing disk volume. A custom NanoApps
  firmware already on the device is left untouched.
- If the device is on stock firmware without NanoApps, the app will not load;
  installing NanoApps firmware is a separate, user-approved operation outside
  this project's automatic steps. Nothing here flashes a device.

## Before touching the device: the Phase 0 unknown

The stock player integration is **not yet hardware-verified**. The published
SDK lacks verified track identity, authoritative media position, and arbitrary
seek. See `docs/phase0-audio-backend.md`.

Therefore, on the real nano right now the ReadAlong app can only be installed
as a **reader-only** build:

- it displays the package text, chapters, pages, and bookmarks;
- it does **not** claim to follow the stock player or seek it; the UI reports
  that the stock API lacks the required calls;
- physical Play/Pause, volume, Home, headphone routing, and screen-off playback
  remain entirely with the stock OS (we register no second handler).

Full follow/tap-to-seek on hardware requires the Phase 0 probe (or an
owner-approved controlled test) to prove identity, position readback, and seek
on the exact unit/firmware. If readback works but seek does not, the device
build will ship as one-way follow mode; if readback does not work, it stays a
reader with follow disabled and the Mac mock remains the demonstration path.

## When you say go: safe install procedure for the reader app

1. **Confirm the device.** Connect by USB; in Finder/Disk Utility confirm the
   volume is the external USB iPod (`msdos` FAT volume, expected name `IPOD`).
   Do not proceed if anything does not match.
2. **Back up.** Copy the existing `Apps/`, `Library/resident.hbapp`, and
   `Data/` (at least anything you care about) to a dated local backup folder.
   Record SHA-256 of `Library/resident.hbapp` and note its HBVR version.
3. **Check NanoApps compatibility.** Compare the device's
   `Library/resident.hbapp` with the official NanoApps release installed on
   the device. If it is older than the app needs, update it using the normal
   NanoApps release steps — never by flashing a custom image from this repo.
4. **Install the app folder (additive only).** Unzip `dist/ReadAlong.zip` and
   copy `ReadAlong.nanoapp/` into the device's `Apps/` folder. Do not delete
   or replace other apps. Eject and let Home refresh. If the icon does not
   appear, restart the iPod once.
5. **Copy a ReadAlong package.** Put the package folder contents
   (`manifest.json`, `chapters/*.txt`, `chapters/*.cues` and `audio/`) into
   `Data/ReadAlong/` on the iPod. For DRM-free books, copy the audio into the
   stock Music library with your normal sync tool/NanoSync and make sure the
   stock player can play it. Do **not** create `.mock_clock` on hardware: that
   file enables a silent demo clock that is only for the emulator/mock.
   *Actual install:* package copied from
   `private/thinking-in-systems/package` (15 chapters, installed audio at
   `Data/ReadAlong/audio/Thinking in Systems A Primer.mp3`); the MP3 has
   **not** yet been added to the stock Music library (`iTunesCDB`).
6. **Eject safely and test.** Open ReadAlong. Confirm text renders, chapters
   switch, bookmarks persist across relaunch, and the app says follow is
   unavailable until Phase 0 is verified.

## When you say go: Phase 0 hardware probe

Use the five checks and log schema in `docs/phase0-audio-backend.md` §3:

1. Start two known DRM-free tracks (or known chapters) in the stock player.
2. Open the probe/reader; log whether the playing file is identifiable.
3. Read state/position while playing, after an independent stock seek
   (scrubber), after a 60 s screen-off period, and after wake.
4. Attempt a seek through any candidate integration and read back where it
   landed; log requested vs actual and any audio interruption.
5. Press physical Play/Pause once and confirm exactly one toggle; check
   volume buttons and Home still do their normal jobs.

Only after those results are recorded should the stock backend capabilities be
set to true. Until then `app/readalong.c` reports them unsupported.

## Rollback

Remove `Apps/ReadAlong.nanoapp` and `Data/ReadAlong/` from the iPod. No
firmware or other app files were modified, so nothing else needs restoring.
