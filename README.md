# ReadAlong — native read-along audiobooks for iPod nano 7 (NanoApps)

A native C/LVGL read-along reader for the 240 × 432 iPod nano 7 screen, plus a
Mac-side packer for DRM-free EPUB + audiobook pairs.

**Status in one line:** the reader, packer, fixture and macOS mock backend are
built and tested; the NanoApps `.nanoapp` launches and renders in NanoEmu; real
**hardware audio integration is blocked on the Phase 0 probe** (no physical
iPod was connected, written or reflashed).

## What is verified (and where)

| Area | Result | Evidence |
| --- | --- | --- |
| Target revisions | RetailOS 1.1.2 / 39A10023, NanoApps `e81e15083f7d…`, resident HBVR `0x6b1bb1c1`, runtime ABI 2, firmware tag `0x00010102` | `docs/phase0-audio-backend.md` §1 |
| Phase 0 stock audio API | **No** documented/verified track ID, authoritative elapsed position, duration or arbitrary seek. `hb_media_state()` calls a bool helper and cannot truthfully report paused vs stopped. Full 37-opcode task table mapped; candidate internal getters are unverified. | `docs/phase0-audio-backend.md` §2 |
| Phase 0 hardware probe | **NOT RUN** — no nano connected. Five-check probe procedure and blocker decision tree written. | `docs/phase0-audio-backend.md` §3–4 |
| Core engine | **890 checks pass** (cue boundaries, gaps, backwards seeks, wrong audio, end of chapter, resume, browse/Follow, tap, rewind, re-anchor, idempotence, repeated-sentence cues for moved passages) | `make -C core test` |
| Host packer | **54 tests pass**; EPUB extraction, words/whisper/Storyteller/SRT alignment, SMIL overlays, pack, validate (missing files, wrong edition/SHA, bad/overlapping/backwards cues), deterministic repack | `python3 -m unittest discover -s host/tests -v` |
| Redistributable fixture | "The Lantern Keeper" (CC0, two chapters, synthesized narration, valid EPUB3 Media Overlays, word + Storyteller timings, deliberate unmatched narration + unmatched EPUB sentence) | `fixture/src/`, `fixture/dist/the-lantern-keeper/` |
| macOS mock reader | LVGL 9 + SDL2, 240 × 432, **iOS-style reading surface with on-demand chrome**, 16-step scripted selftest **PASS (231 checks, 0 failures)** | `mock/`, `evidence/mock/selftest.log`, `evidence/mock/mock-flow-sheet.png` |
| NanoApps app | Builds to `dist/ReadAlong.zip` (260,008-byte `.hbapp`, HRL1 entry `0x3ce0`); launches and renders in NanoEmu; installed on the connected real iPod on 2026-12-20 | `app/`, `evidence/emulator/readalong-emulator.png`, `docs/device-install.md` |
| Real book (local only) | "Thinking in Systems" packed from **leaf-duet's parity index** under `private/thinking-in-systems/package`: 15 chapters, **3,104 / 3,354 sentences narrated (92.5%)**, 8,261 leaf-duet cues merged into 3,147 rows (27 unmatched), validates; installed at `/Data/ReadAlong` on the iPod. Kept out of Git. | `docs/real-book.md`, `tools/duet_pack.py` |

## Architecture

```
EPUB + DRM-free audio
        │  host/readalong_pack.py (Mac: parse, align, validate, pack)
        ▼
ReadAlong v1 package: manifest.json + chapters/*.txt + chapters/*.cues + audio
        │
        ├── core/readalong.c  (pure C state engine; authoritative media clock only)
        │        ├── ui/ra_ui.c  (shared LVGL 9 UI, 240 × 432, no OS/file I/O)
        │        │       ├── mock/  macOS SDL2 app + MOCK player contract (full follow + seek)
        │        │       └── app/   NanoApps LVGL surface app + stock/demo-clock backends
        │        └── core/tests/  host tests
        └── device: /Data/ReadAlong/ + Apps/ReadAlong.nanoapp
```

- **Package format:** `docs/package-format.md` (v1). Each chapter text line is
  one sentence; stable text IDs are `<chapter>-<fnv1a32(normalized text)>`; cue
  tables are sorted, non-overlapping TSV rows of kind `text`, `unmatched` or
  `gap`; a sentence may have several non-overlapping `text` rows when a moved
  passage is narrated again (first cue = tap-to-seek). Gaps clear the highlight;
  no timing is invented for unmatched text.
- **Audio backend boundary:** `core/readalong_player.h`. The engine never uses a
  wall clock. A backend either returns an authoritative media snapshot
  (`audio_id`, `position_ms`, `playing`) or reports `RA_PLAYER_UNSUPPORTED`.
- **NanoApps app audio policy:** stock backend reports unsupported until a
  hardware probe verifies identity/position/seek, so on a real nano the app is
  currently **reader-only** with follow/tap-to-seek disabled and a visible
  reason. `/Data/ReadAlong/.mock_clock` enables a clearly labelled in-app
  **demo clock** (used only in the emulator; plays no sound).
- **Stock player ownership preserved:** no second Play/Pause handler, no app
  wake-lock; physical Play/Pause, volume, Home, headphone routing and screen-off
  playback stay with RetailOS.

## Run it

### 1. Host tests and packer

```sh
cd /Users/zeus/hub/ipod-readalong
make -C core test
python3 -m unittest discover -s host/tests -v
```

### 2. Build the redistributable fixture package

```sh
mkdir -p fixture/build
python3 host/readalong_pack.py align \
  --epub fixture/src/the-lantern-keeper.epub \
  --transcript fixture/src/words.json --out fixture/build/alignment.json
python3 host/readalong_pack.py pack \
  --epub fixture/src/the-lantern-keeper.epub --audio fixture/src/narration.mp3 \
  --alignment fixture/build/alignment.json \
  --out fixture/dist/the-lantern-keeper --book-id the-lantern-keeper \
  --copy-audio --alignment-source manual
python3 host/readalong_pack.py validate fixture/dist/the-lantern-keeper
```

`pack --smil` also works on the same EPUB (9 text cues, implicit gaps).
Storyteller-style transcripts work via `--format storyteller` or auto-detect.

### 3. macOS mock reader (the interactive demo)

```sh
make -C mock                       # builds mock/build/readalong-mock (LVGL 9 + SDL2)
make -C mock selftest PKG="$PWD/fixture/dist/the-lantern-keeper"
./mock/build/readalong-mock --package "$PWD/fixture/dist/the-lantern-keeper" --fresh
```

The default screen is clean reading mode (chapter heading, paged body, warm
marker highlight, hairline progress, quiet footer, no permanent toolbar). Tap
the top or bottom margin strip to reveal iOS-style on-demand chrome (Chapters,
MOCK badge, Done; bottom `-15s` / `Play|Pause` / `Bookmark`); it auto-hides
after 3 s while playing. Tap a sentence = seek to its narration; faint
left/right edge zones (or drag) = browse pages without seeking; **Follow**
floats above the page only while browsing; **Chapters** opens the sheet with
chapter list, transport and Save position. State persists in
`$TMPDIR/readalong-mock-<bookid>.pos`; `--fresh` ignores it, `--wrong-audio`
shows the wrong-track state. The media clock is explicitly **MOCK** (not device
readback). See `mock/README.md` for build notes and selftest flags.

### 4. Build the NanoApps `.nanoapp`

Requires a NanoApps checkout with its pinned LVGL tree and packaging deps:

```sh
NANOAPPS=/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps app/build_nanoapp.sh
# -> dist/ReadAlong.zip (ReadAlong.nanoapp/manifest.napp, app.hbapp, icon.bin)
```

On a real NanoApps device: unzip `dist/ReadAlong.zip` into `Apps/` and copy a
package (`manifest.json`, `chapters/`) into `Data/ReadAlong/`. Do not copy
`.mock_clock`. **Do not flash anything from this repository.**

### 5. NanoEmu demo (emulator only)

```sh
KIT=/Users/zeus/hub/NanoEmu/runs/retailos-working-v2 \
BASE_DISK=/Users/zeus/hub/NanoEmu/runs/retailos-working-v2/nanoapps-disk/Files \
APP=$PWD/dist/ReadAlong.zip \
emulator-bootstrap/run_demo.sh "$PWD/fixture/dist/the-lantern-keeper"
# -> evidence/emulator/readalong-emulator.png
# SCREEN=cocoa ... for the interactive NanoEmu window
```

The official NanoApps disk is loaded by an **emulator-only** bring-up
bootstrap (`emulator-bootstrap/`), which gets the captured snapshot to run the
current resident (46 registrations), shows NanoApps Home pages and launches
ReadAlong. See `emulator-bootstrap/README.md` and `docs/emulator-notes.md` for
details and quirks:

- `.autolaunch` races the Home transition on this captured snapshot and aborts;
  the demo opens Home page 7 and taps ReadAlong manually.
- Apps in this bring-up render their initial screen, but NanoApps **touch input
  and LVGL timers inside an app do not advance** (stock Books is unresponsive
  too). Therefore the emulator proves launch + rendering, while interaction is
  verified in the macOS mock and host tests, not in NanoEmu.

## Real iPod handoff

No hardware was touched. `docs/hardware-handoff.md` lists the safe, additive
install steps for the reader-only app, the Phase 0 probe that must happen
before enabling follow/seek, and rollback. In short: the reader app is a folder
under `Apps/`; full read-along on hardware waits on verified track identity,
authoritative media clock and seek (or ships one-way follow mode if seek is the
only missing piece).

## Repository layout

```
core/                  portable C engine + host tests (readalong.[ch], readalong_player.h)
ui/                    shared LVGL reader UI (ra_ui.[ch])
app/                   NanoApps LVGL app (readalong.c, Info.plist, Makefile, build script)
mock/                  macOS LVGL+SDL2 mock frontend, mock backend, selftest
host/                  Mac packer + 54 unit tests
tools/                 duet_pack.py (leaf-duet parity -> package), whisper fallback helpers
fixture/               CC0 fixture generator, sources, built package
emulator-bootstrap/    emulator-only NanoApps bring-up + staging scripts
docs/                  Phase 0 report, emulator notes, package format, real book, hardware handoff
evidence/              selected PNG screenshots and selftest/emulator logs (private captures excluded)
dist/                  built ReadAlong.zip (generated)
private/               local real book/transcripts — git-ignored, never committed
```

## Known limits / not done

- **Phase 0 hardware verification is not done.** The real stock backend needs a
  hardware probe; the app's stock backend intentionally says unsupported.
- No hardware test of screen-off playback, physical Play/Pause single-toggle,
  volume/Home, headphone routing or seek accuracy. The 500 ms sentence-start
  target is verified only on the synthetic fixture in the mock, not on hardware
  and not on the real audiobook.
- **Real-book timing quality:** the package is built from leaf-duet's parity
  index (8,261 cues: 7,962 direct, 179 moved, 77 approximate, 43 audio-only),
  which is far stronger than the earlier whisper-only attempt. 250 of 3,354
  sentences still have no text cue, and sentence highlighting uses leaf-duet's
  cue anchor word, so it is coarser than leaf-duet's word-level emphasis.
  Details and exact commands: `docs/real-book.md`.
- NanoEmu in-app input/timers do not advance under the bring-up bootstrap (see
  above); emulator output is launch/rendering evidence only.
- Cover art, word-level highlighting, sleep timers and TTS are intentionally
  out of scope for this phase.

## Licensing

Code and docs are provided for this project; the fixture "The Lantern Keeper",
its EPUB, synthetic narration and timings are released under **CC0 1.0**
(self-authored/public-domain dedication, no copyrighted book text or audio).
ReadAlong uses LVGL (MIT) at the NanoApps pinned revision; NanoApps, NanoEmu and
any third-party components remain under their own licenses. Purchased books and
transcripts in `private/` are not part of the repository.
