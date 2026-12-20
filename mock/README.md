# ReadAlong macOS mock reader (LVGL 9 + SDL2)

Native 240 × 432 LVGL window that runs the **same** `ui/ra_ui.c` and
`core/readalong.c` as the NanoApps app, with a clearly-labelled **MOCK** audio
backend. It exists to exercise interactive read-along behaviour before the
iPod stock-player integration is verified on hardware (Phase 0).

## Build

Requirements (already present on this Mac): clang, SDL2 (`sdl2-config`), the
pinned NanoApps LVGL tree at
`/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps/lvgl`.

```sh
cd /Users/zeus/hub/ipod-readalong
make -C mock                       # -> mock/build/readalong-mock
# optional:
make -C mock SDLRENDER=software    # software SDL renderer (dummy driver too)
```

`mock/lv_conf.h` is the NanoApps SDK `sdk/lv_conf.h` with host/SDL adjustments
marked `MOCK:`. The Makefile compiles the pinned LVGL sources into
`mock/build/liblvgl.a` and links `core/readalong.c`, `ui/ra_ui.c`,
`mock/app.c`, `mock/mock_backend.c`, `mock/ra_package.c`, `mock/selftest.c`.

## Run interactively

```sh
./mock/build/readalong-mock --package "$PWD/fixture/dist/the-lantern-keeper" --fresh
# or: make -C mock run PKG="$PWD/fixture/dist/the-lantern-keeper"
```

Useful flags: `--state FILE` (position file; default
`$TMPDIR/readalong-mock-<bookid>.pos`), `--fresh` (ignore saved state),
`--paused`, `--wrong-audio` (backend reports audio id `other`), `--afplay`
(best-effort local audio; the mock media clock stays authoritative),
`--headless --screenshot FILE` (render one 240 × 432 BMP without a window).

### Controls

- **Tap a sentence**: seek to that sentence's cue start; the highlight updates
  from the mock backend's readback.
- **Tap left/right edge arrows (or drag)**: browse pages without seeking;
  follow turns off and the **Follow** pill appears.
- **Follow**: return to the playhead page and re-enable following.
- **Menu**: opens the playback drawer — Pause/Play, Rewind 15s, chapter list,
  Save listening position, Done.
- **Close window**: saves position and quits. Relaunch restores it only when
  book id, chapter id and audio id match.

## Selftest

```sh
./mock/build/readalong-mock --selftest \
  --package "$PWD/fixture/dist/the-lantern-keeper" \
  --evidence-dir "$PWD/mock/evidence"
```

Headless by default (no display/SDL video needed). It synthesizes taps/clicks
on real LVGL objects and drives virtual time. Latest run: **PASS (221 checks,
0 failures, 15 steps)**. Steps cover: start narration → follow across a page
boundary → pause → resume → wake/re-anchor (clock jumps without a seek) → tap a
sentence (requested 7488 ms, actual 7488 ms) → browse ahead → Follow → rewind
15 s → bookmark → quit → relaunch/resume → wrong audio (follow disabled,
highlight cleared, taps refuse to seek) → chapter switch, un-narrated sentence
(`Not narrated`, no seek), in-session chapter resume → invalid saved audio/book
state ignored. Selected screenshots are copied to `evidence/mock/`; the full
16-frame BMP sequence is written to `mock/evidence/` (ignored by Git).

## The mock backend is not device readback

`mock/mock_backend.c` implements `core/readalong_player.h` with `RA_CAP_ALL`:
an in-memory clock advanced only by `tick(elapsed_ms)` while playing (not by
the UI), a declared `audio_id`, clamped `seek_ms` that bumps a serial, and
pause/resume. It satisfies the exact player contract the future stock backend
must satisfy, but it is a mock. The UI shows a `MOCK` badge and "MOCK audio";
nothing here is evidence that the iPod stock player exposes track identity,
media position or seek. The NanoApps build reports those calls unsupported.

## Evidence

- `evidence/mock/selftest.log` — complete step-by-step log with requested vs
  actual seeks and state after each step.
- `evidence/mock/mock-flow-sheet.png` — six selected 240 × 432 frames:
  initial paused, follow page turn, tap sentence, browsing/Follow, playback
  drawer, wrong-audio warning.
