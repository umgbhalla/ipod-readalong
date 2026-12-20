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
| Existing apps | AirPods, Calculator, Notes |
| Free space | 11 GiB free after installing both books |

The device resident is newer than the emulator's published resident
(`0x6b2678bd` vs `0x6b1bb1c1`) in logging format only; app loading/ABI are
compatible (verified by the trace below).

## Backup

Everything touched before the first install (plus existing apps, Data, Library
and iTunes databases) is in:

```
/Users/zeus/hub/ipod-readalong/private/ipod-backup-20261220-190337/
  Apps/  Data/  Library/  iTunesCDB  iTunesDB  iTunes Library.itlp/  resident.sha256
```

The local packages and source media stay under `private/` (git-ignored).

## Installed (additive only)

1. `Apps/ReadAlong.nanoapp/` — current build with multi-book Library,
   real EPUB covers, and the in-app minimp3 → RetailOS SFX PCM audio engine:
   - `manifest.napp` 916 B
   - `icon.bin` 50,208 B
   - `app.hbapp` 300,956 B, SHA-256 `02e65822…14bc99`, HRL1 entry `0xadd0`,
     image 293,980 B, span 1,333,188 B, 1,738 relocations
2. `Data/ReadAlong/books/thinking-in-systems/` — leaf-duet package rebuilt
   with segmented stream + cover:
   - 15 chapters, **3,104 / 3,354 sentences narrated**, 3,147 cue rows
   - `audio/seg/s0000..s0693.mp3` (694 files, ~138.5 MB, 22050 Hz mono
     48 kbps CBR MP3 segments, 1280 frames/segment, 4 preroll frames)
   - `images/cover.bin` (120×168 RGB565LE), `images/cover_thumb.bin` (52×72)
   - no original 354 MB MP3 in the package; the original remains at volume root
3. `Data/ReadAlong/books/art-of-doing-science/` — second local book:
   - 32 chapters, **4,485 / 5,217 sentences narrated**, 4,506 cue rows
   - `audio/seg/s0000..s1390.mp3` (1,391 files, ~279.8 MB)
   - `images/cover.bin`, `images/cover_thumb.bin` (from EPUB `cover.jpeg`)
4. `Data/ReadAlong/state/` — created for per-book listening progress files
   (`<book-id>.pos`). No `.mock_clock` file: real device uses the audio engine.

The old single-book root layout (`Data/ReadAlong/manifest.json`, `chapters/`,
`audio/`) was removed after both book folders were verified; the same content
is preserved under `private/thinking-in-systems/package*`.

## Hardware launch + audio trace (2026-12-20)

To test without touching the screen, a temporary `/Data/ReadAlong/.autoopen`
(index 1 = *Thinking in Systems*) and `/Apps/.autolaunch` were used, then
removed. Trace excerpt: `evidence/device/trace-20261220-launch-audio.txt`.

Verified from the device trace ring:

- `LAUNCH 0x1009d54e` → `RLARENA 0x0a76c6e0 0x001457d4` (1,333,204 B arena)
  → `RLDONE ... 0x6ca` → `APPLAZY 3` (loaded and ran; no HEAVYNO/APPLAZY
  failure, no panic/reboot).
- `RAAUTO 1 2` → found 2 books; opened *Thinking in Systems*:
  `RAOPEN 1 0`, audio `RAOPEN 694 887654` (694 segments, 887,654 frames),
  `RAAUD 0 887654`.
- `RAPLAY 1 1` → `RASTART 0 0` → `RAHWPOS 0 7056` (the voice+0x48 hardware
  position counter read back successfully on the first block) → `RAPOS`
  advancing from `0x280` (640 ms) through `0x49c0` (18,880 ms) while playing.
- No `RAERR`, `RAHWERR`, `RAEND` or fault entries in the captured window; the
  app later exited cleanly when USB reconnection returned to Home.

The trace proves the app launches on the real newer resident, the multi-book
scanner finds both packages, minimp3 decodes the segmented stream, the SFX
voice chain plays, and hardware-derived position advances. Audible quality,
seek/pause responsiveness, chapter transitions, screen-off and headphone
routing still need the user's ears / a second interactive pass.

## What to expect when using ReadAlong on the nano

- Launch shows the **Library** with real covers for both books. Tap a book to
  open the reader (paused at its saved position; a new book opens with the
  on-demand chrome visible so Play is right there). Tap **Play** in the bottom
  toolbar; tap a sentence to seek; tap the top strip to reveal **‹ Library**,
  MOCK badge (hidden on real audio) and **Contents**.
- Each book has its own progress file under `Data/ReadAlong/state/`.
- Physical Play/Pause and volume remain with RetailOS (stock player); the
  in-app audio engine is controlled by the app's Play/Pause and does not
  register a second hardware handler.

## Remaining work

1. Interactive hardware pass: listen for correct playback speed/audio quality,
   test tap-to-seek, pause/resume, chapter switching, Library return/reopen,
   screen-off behavior, headphone/Bluetooth routing and volume.
2. Optional: stock-player backend (Codex research found candidate `TPodMediaPlayer`
   slots for elapsed/seek/identity) if native system transport/screen-off is
   preferred after probing; not used by this build.
3. EPUB figures inside the reader are still text-only (covers are rendered in
   the Library).

## Rollback

Delete `/Volumes/IPOD/Apps/ReadAlong.nanoapp` and `/Volumes/IPOD/Data/ReadAlong`.
The backup folder above can restore anything copied. Eject with `diskutil
eject /Volumes/IPOD` before disconnecting.
