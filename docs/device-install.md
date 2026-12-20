# Real iPod install — 2026-12-20

The user connected the iPod and authorized installation. No firmware was flashed
and `Library/resident.hbapp` was not modified.

## Device

| Item | Value |
| --- | --- |
| Mount / disk | `/Volumes/IPOD`, `/dev/disk11s1` (external USB, FAT32, 16 GB blue nano) |
| Serial / model | `DCYJLP7PF0GP`, `xD477`, iPod Nano 7th Gen, visibleBuildID `1.1.2` |
| Firmware | RetailOS 1.1.2 / 39A10023 (already running NanoApps) |
| Resident | `Library/resident.hbapp`, 58,420 bytes, SHA-256 `c79da258…fb2091`, HRL1, HBVR ABI 2 / firmware `0x00010102` / version `0x6b2678bd` |
| Existing apps before install | AirPods, Calculator, Notes (foldered `.nanoapp`, no `AllApps.pack`) |
| Free space | 12 GB before install; 11 GB after |

The device resident is **newer** than the emulator's published resident
(`0x6b2678bd` vs `0x6b1bb1c1`) but uses the same ABI 2 / firmware tag.

## Backup

Everything touched (plus existing apps, Data, Library and iTunes databases) was
copied before modification to:

```
/Users/zeus/hub/ipod-readalong/private/ipod-backup-20261220-190337/
  Apps/  Data/  Library/  iTunesCDB  iTunesDB  iTunes Library.itlp/  resident.sha256
```

## Installed (additive only)

1. `Apps/ReadAlong.nanoapp/`
   - `manifest.napp` 916 B
   - `icon.bin` 50,208 B
   - `app.hbapp` 260,008 B, SHA-256 `7fb0cd98…96ac` (current build with the
     iOS-style reading mode and on-demand chrome)
2. `Data/ReadAlong/` — the leaf-duet parity package for **Thinking in Systems**
   - `manifest.json`: 15 chapters, audio `main`, 23,187,631 ms
   - `chapters/ch01..ch15.txt` + `.cues` (all copied files verified byte-identical
     to `private/thinking-in-systems/package`)
   - `audio/Thinking in Systems A Primer.mp3` (354 MB)
   - `alignment-report.json` (leaf-duet lane counts and skipped duplicates)
   - no `.mock_clock` file: the real device must not use the emulator demo clock

The same MP3 also already existed at the volume root before this install.

## What to expect when launching ReadAlong on the nano

- The app is listed through NanoApps; tap its Home icon (if the icon does not
  appear yet, restart the iPod once so the resident re-registers `/Apps`).
- It opens the leaf-duet-backed book, showing chapter 1 (Dedication) / first
  sentence; chapter list exposes all 15 chapters (up to 20 buttons).
- **Audio is not yet linked to the stock backend.** The published NanoApps SDK
  does not expose verified track identity, authoritative position or seek, so
  the stock backend reports unsupported and the reader stays reader-only. The
  quiet footer says `Reader only - audio not linked`; Follow/tap-to-seek are
  disabled. Tap the top/bottom margin to reveal on-demand chrome.
- The MP3 is present on the device and in the package, but it was not added to
  the stock Music library by this install (`iTunesCDB` does not list "Thinking
  in Systems"; the stock library still has the user's existing synced tracks).
  Adding it through the normal iOpenPod sync is a separate media-library step.

## Remaining work for full read-along on this unit

1. Verify the Phase 0 integration points on hardware (identity, position,
   seek, screen-off playback, physical button single-toggle) per
   `docs/phase0-audio-backend.md`.
2. Add the audiobook to the stock Music library so the stock player can play
   it while ReadAlong is open.
3. Update the stock backend with the verified calls; if seek is unavailable,
   ship one-way follow mode. Until then the reader remains text-only on device.

## Rollback

Delete `/Volumes/IPOD/Apps/ReadAlong.nanoapp` and `/Volumes/IPOD/Data/ReadAlong`.
The backup folder above can restore anything copied. Eject with `diskutil eject
/Volumes/IPOD` before disconnecting.
