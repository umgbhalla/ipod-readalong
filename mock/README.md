# ReadAlong — shared LVGL reader UI + macOS mock frontend

This directory is the **macOS mock frontend** for the ReadAlong reader. It runs
the same shared LVGL UI that the NanoApps device app compiles (`../ui/ra_ui.c`)
inside a real LVGL 9 display, driven by a clearly-labelled **MOCK** audio backend
that implements `core/readalong_player.h` with `RA_CAP_ALL`.

```
ui/                     shared LVGL UI (portable C99, no stdio / libc / SDL / file I/O)
  ra_ui.h, ra_ui.c      reader widgets, pagination, handlers, notice timer, introspection
mock/                   macOS host (this directory)
  main.c                CLI, interactive SDL2 window loop, --screenshot
  app.h, app.c          controller: manifest/chapter, poll timer, persistence, screenshots
  mock_backend.h/.c     MOCK ra_player_t (in-memory clock, wrong-audio hook, optional afplay)
  ra_package.h/.c       manifest.json JSON reader, chapter text/cues loader, state file
  selftest.h/.c         scripted 16-step synthetic-click driver
  lv_conf.h             LVGL config derived from NanoApps sdk/lv_conf.h (changes marked MOCK:)
  Makefile              builds mock/build/readalong-mock (clang + LVGL + SDL2)
  tools/make_test_package.py  optional original test package generator
  evidence/             selftest.log + 16 real LVGL framebuffer screenshots (PNG)
```

Nothing outside `ui/` and `mock/` is modified by this work. The pinned LVGL
tree and SDK config are read from
`/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps/lvgl` and
`.../NanoApps/sdk/lv_conf.h`; no files are written into the NanoApps checkout.

---

## Build

Requirements (already present on this machine; nothing is installed):

* Apple `clang` (tested with Apple clang 21, arm64 macOS)
* Homebrew SDL2 (`sdl2-config` / `pkg-config sdl2`, tested 2.32.76)
* pinned LVGL 9.6.0-dev tree at `/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps/lvgl`

Exact command:

```sh
make -C /Users/zeus/hub/ipod-readalong/mock clean
make -C /Users/zeus/hub/ipod-readalong/mock -j10
# -> mock/build/readalong-mock   (about 4 s on 10 cores; 467 LVGL objects + 7 host objects)
```

Renderer selection (a renderer change automatically rebuilds the LVGL objects):

```sh
make -C /Users/zeus/hub/ipod-readalong/mock SDLRENDER=software -j10   # -DLV_SDL_ACCELERATED=0
SDL_VIDEODRIVER=dummy ./mock/build/readalong-mock \
    --package fixture/dist/the-lantern-keeper --fresh --paused \
    --screenshot /tmp/shot.bmp        # real LVGL/SDL window path, dummy video, software renderer
```

`SDLRENDER=auto` (default) uses `LV_SDL_ACCELERATED=1`. `SDLRENDER=software` or
`SDLRENDER=dummy` defines `LV_SDL_ACCELERATED=0`; combine with
`SDL_VIDEODRIVER=dummy` at runtime for a display-less SDL run. Headless
`--selftest` and `--headless --screenshot FILE` do not use SDL video at all
(plain LVGL display with a small partial draw buffer).

### Compile notes

* `LVGL_DIR` defaults to the pinned NanoApps LVGL tree; override with
  `make LVGL_DIR=/path/to/lvgl` if the checkout moves.
* LVGL is built from the whole `src/` tree with `-std=gnu99 -O2 -g
  -DLV_CONF_INCLUDE_SIMPLE -DLV_CONF_PATH='"…/mock/lv_conf.h"'`, then archived
  into `mock/build/liblvgl.a`. Config gates compile unused drivers/widgets away.
  Compiling the needed subset instead (core, display, draw, font, indev,
  layouts/flex, misc, osal, stdlib, themes, tick, widgets/{label,button,bar,image},
  drivers/sdl, others, debugging) is listed as a comment in the `Makefile`.
* SDL flags come from `sdl2-config --cflags/--libs`; the include prefix is also
  added so `lv_conf.h`'s `<SDL2/SDL.h>` resolves. Link line:
  `… liblvgl.a $(sdl2-config --libs) -lm`.
* Host sources are compiled with `-std=gnu99 -O2 -g -Wall -Wextra`. `core/readalong.c`
  is compiled from `../core/` (not copied/edited).
* `mock/lv_conf.h` is a copy of the NanoApps SDK `sdk/lv_conf.h`; every change is
  marked `MOCK:` in the header. Differences from the SDK config:
  * `LV_USE_SDL 1` with SDL2 window driver, `LV_SDL_RENDER_MODE DIRECT`,
    `LV_SDL_DIRECT_EXIT 0` (the host saves state on close instead of `exit(0)`).
  * `LV_USE_SNAPSHOT 1` (framebuffer dumps) and `LV_USE_OBJ_NAME 1`.
  * `LV_MEM_SIZE` 4 MB instead of 640 KB (a 240×432 XRGB8888 snapshot is ~405 KB
    from the LVGL heap while the UI is alive); `LV_MEM_ADR 0`.
  * `<inttypes.h>` / `<limits.h>` instead of the freestanding `hb_lvgl_*` shims.
  * Light default theme (`LV_THEME_DEFAULT_DARK 0`); the UI styles every widget
    explicitly. Demos and unused 26–48 px fonts disabled. Same 32 bpp XRGB8888
    depth, 8 ms refresh period, DPI 150, fonts 14/16/20/24, flex, label, button,
    bar, default theme as the device config.
* `ui/ra_ui.c` is shared with the freestanding NanoApps ARM target: no libc
  headers, formatting via `lv_snprintf` / `lv_strlcpy`, allocation via
  `lv_malloc_zeroed` / `lv_free`. Compile-only check performed with
  `arm-none-eabi-gcc` and the NanoApps SDK flags/config (`-ffreestanding
  -nostdlib -Os -Wall -Wextra`, `sdk/lv_conf.h`): clean, only LVGL/core/libgcc
  symbols referenced.

---

## Run

```sh
# interactive SDL window (240x432) against the fixture package, fresh state
./mock/build/readalong-mock --package fixture/dist/the-lantern-keeper --fresh

# resume from the default state file $TMPDIR/readalong-mock-<bookid>.pos
./mock/build/readalong-mock --package fixture/dist/the-lantern-keeper

# wrong-track scenario, custom state file, start paused
./mock/build/readalong-mock --package fixture/dist/the-lantern-keeper \
    --wrong-audio --state /tmp/ra.state --paused

# one-shot framebuffer dump (no window needed), then exit
./mock/build/readalong-mock --package fixture/dist/the-lantern-keeper \
    --fresh --paused --headless --screenshot /tmp/readalong.bmp
```

### Options

| option | meaning |
|---|---|
| `--package DIR` (or first positional arg) | ReadAlong v1 package folder (`manifest.json`, `chapters/`, optional `audio/`) |
| `--library DIR` | multi-book Library mode: DIR contains one package folder per book |
| `--state-dir DIR` | per-book state folder used with `--library` (default `$TMPDIR`) |
| `--state FILE` | position state file (default `$TMPDIR/readalong-mock-<bookid>.pos`, `/tmp` if `TMPDIR` unset) |
| `--fresh` | ignore any saved position on launch (file is not deleted) |
| `--paused` / `--autoplay` | launch paused / playing (default: playing) |
| `--wrong-audio` | MOCK backend reports `audio_id="other"` instead of the chapter's `audio_id` |
| `--afplay` | also play the manifest's declared audio file via `afplay` (best effort, see caveats) |
| `--headless` | no SDL window; plain LVGL display (use with `--screenshot` / `--selftest`) |
| `--screenshot FILE` | render, dump the 240×432 LVGL framebuffer to a 32-bit BMP, save position on quit, exit |
| `--quiet` | suppress `[readalong-mock]` log lines |
| `--selftest` | run the scripted driver, exit 0/1 (options below) |
| `--window` | with `--selftest`: real SDL window + real clock instead of headless virtual clock |
| `--evidence-dir DIR` | with `--selftest`: write step screenshots (BMP) |
| `--sandbox DIR` | with `--selftest`: where the scripted phase state files live |
| `--help` | usage |

### Library, reading mode and on-demand chrome

With `--library DIR` the app opens on a scrollable **Library**: real EPUB covers
(RGB565 `book.cover` images when present; generated colour/monogram cover as
fallback), title/author, progress (`New`, `7% read`, `Finished`, etc.), empty
state (0 books) and a 1-book hero (cover + title + author + meta, no big CTA
button; tap the cover/title to open). Each book keeps its own state file.

The reader is a clean iOS-style reading page: compact one/two-line chapter
heading (Montserrat 16), body text in anti-aliased **Montserrat 16** using the
full column y46..382, the active sentence marked by a soft warm tint (`#EBDABA`,
ink text), a 2 px hairline progress rule, tiny centered `page x / y`, a quiet
disclosure/notice/warning line, and bottom-left/right page arrows that are only
shown when there is a page in that direction. Text is paged at the real
Montserrat 16 metrics; labels are checked to never overflow the text budget.

Tap the **top page margin** (transparent strip) to reveal the on-demand chrome:

- top bar: **‹ Library** (left) and **Contents** (right) — exactly two text actions, no center badge
- bottom toolbar: **-15s** (left) and **Play/Pause** (right) — two plain accent-text actions, no filled pill; Bookmark/Save is inside Contents
- tapping the strip again or a sentence tap dismisses chrome; it auto-hides
  after 3 s while playing and the sheet is closed (it stays visible while
  paused or while the sheet is open)
- the chapter heading is hidden while the top bar overlays it

The **Follow** pill floats above the page only while browsing with valid
audio; it is not permanent. A reader-only book (no linked audio) shows
`Reader only - audio not linked` and disables Follow/seek rather than calling it
wrong audio.

### Controls (pointer/touch only — no physical buttons)

The mock is driven entirely with the mouse (LVGL maps the SDL pointer to touch).
There are **no keyboard shortcuts** bound in the app; the only keyboard action is
the system window close (red button, Cmd+W/Cmd+Q) which closes the SDL window.

| action | result |
|---|---|
| click a sentence | `ra_state_tap_sentence`: if narrated, seeks to cue start and follows the readback; if not narrated, shows **Not narrated** for ~2 s and does not seek |
| click left / right edge arrow zone | browse one page back / forward (`follow=0`, Follow button appears, no seek) |
| drag horizontally across the text (swipe) | same as page zones (LVGL gesture; implemented, not exercised by the scripted selftest) |
| **Follow** button (bottom, visible only while browsing) | jump to the playhead page, `follow=1`, highlight restored, no seek |
| **Menu** button (bottom right) | open the playback drawer; **Done** or **Menu** closes it |
| drawer **Play / Pause** | MOCK transport play/pause (pause saves position) |
| drawer **Rewind 15s** | `ra_state_rewind_15` -> seek to `max(0, media_ms-15000)`, clamped by the backend |
| drawer **Chapters** rows | switch chapter: saves old position, loads only the new chapter, seeks to its chapter-start or in-session resume position, saves again |
| drawer **Save listening position** | writes the state file, shows **Position saved** |
| close window / Cmd+Q | SDL quit event watch saves position (`quit`) before LVGL shuts down |

The words **MOCK** (header badge) and **MOCK audio • m:ss / m:ss** (drawer) are
always visible so the backend is never mistaken for real audio readback.

### What the reader UI does

* 240×432 layout: compact chapter heading (Montserrat 16), paged text
  (one clickable `lv_label` per sentence in a flex column; Montserrat 16),
  bottom hairline progress rule, centered `page x / y`, bottom-left/right page
  arrows shown only when needed, quiet footer line, floating Follow pill, and
  the on-demand chrome/drawer.
* Warm paper palette (`#F6F0E4` background, `#2A2520` ink, warm marker
  `#EBDABA`, muted slate accent `#4A5E73`, cream text on accent). Fonts are
  Montserrat 14/16/20 from LVGL's built-in anti-aliased set. Typographic
  Unicode punctuation in titles/text is folded to ASCII for display only; the
  core still hashes the original UTF-8 sentence for text IDs.
* **Pagination** (`ra_ui_paginate`): measured with `lv_text_get_size` at the
  real label metrics (Montserrat 16, text width 198 px, line space 3, 4 px
  vertical padding, 5 px extra for paragraph starts, 2 px row gap, 2 px column
  padding). Budget is 332 px of the 336 px text area (y 46..382). After LVGL
  lays a page out, `ra_ui_layout_overflow_px()` asserts no label extends past
  the budget; the selftest checks it is 0 at every inspected state.
* **Page turns**: `ra_state_update` drives `st.page` only in follow mode when
  the active sentence is on another page; gaps/unmatched cues clear the
  highlight and leave the page unchanged. The UI rebuilds labels only when
  `chapter_serial` or `st.page` changes.
* **Tap/seek order**: `ra_state_tap_sentence()` updates state and returns the
  target; the host callback calls `mock.seek_ms()` and then re-reads
  `snapshot()` -> `ra_ui_update()` before the highlight moves. The mock clock is
  never used as a wall timer by the UI: an `lv_timer` polls `snapshot()` every
  100 ms (10 Hz) and feeds `ra_state_update`.
* **Wrong audio** (`--wrong-audio` or when the snapshot id differs from the
  chapter's): engine sets `audio_ok=0`, follow is off and the highlight is
  cleared; the UI shows `Wrong audio` in the header line/status, turns the
  MOCK badge terracotta, hides Follow and refuses sentence taps, Follow, Play
  and Rewind. The wrong track's clock is never adopted as the playhead.
* **Chapter list** is capped at `RA_UI_MAX_CHAPTER_BUTTONS` = 32 rows (scrolls
  when more than two); packages with more than 32 chapters show the first 32.

### Persistence

* Default file: `$TMPDIR/readalong-mock-<sanitized book id>.pos`; `--state FILE`
  overrides. Written atomically (`FILE.tmp` + rename) on pause, chapter change,
  bookmark and quit. Text format:

  ```
  book=the-lantern-keeper
  chapter=ch01
  text=ch01-64053380
  audio=main
  media_ms=7500
  ```

  (`text=` is empty when the playhead is in a gap/unmatched range; `audio` is
  the id the MOCK backend actually reported.)
* On launch (unless `--fresh`) the state is restored only after confirming
  **book id**, **chapter id** and **saved audio id == chapter's manifest audio
  id**. Otherwise it is ignored and the reader starts at the first chapter's
  `start_ms`. `media_ms` is clamped with `ra_chapter_resume_ms()`; restore opens
  paused in follow mode at the restored position (no `seek_ms` call; the mock
  backend starts with that clock position).

---

## Selftest

Runs headless (plain LVGL display, no SDL window) with a virtual clock and
drives the real widgets by sending `LV_EVENT_CLICKED` to them, so the same C
handlers a user triggers are exercised. Exit code 0 = all checks passed.

```sh
cd /Users/zeus/hub/ipod-readalong
./mock/build/readalong-mock --selftest \
    --package fixture/dist/the-lantern-keeper \
    --evidence-dir mock/evidence/raw \
    --sandbox mock/build/sandbox
# -> mock/evidence/selftest.log, 22 BMPs in mock/evidence/raw/
# (make -C mock selftest does the same with the fixture package)
```

Result on the repository fixture (full log in `evidence/selftest.log`):

```
[selftest] RESULT: PASS (250 checks, 0 failures, 17 steps)
```

Steps and the checks performed (each step logs requested vs actual seek, media
position, active/highlighted sentence, page, follow state, status):

| # | step | highlights |
|---|---|---|
| 01 | start narration | Menu -> drawer -> Play -> Done; MOCK clock 0 -> 300 ms in 300 ms; status `Narrating` |
| 02 | follow across page boundary | 1/4 -> 2/4 at media_ms=7500, no seek; gap/unmatched clears highlight without turning the page; labels fit |
| 03 | pause 1 s | drawer Pause; state file saved on pause; clock 7500 -> 7500 after 1000 ms; page/highlight unchanged |
| 04 | resume | Play; 7500 -> 8000 ms in 500 ms |
| 05 | wake / re-anchor | `app_simulate_wake` jumps MOCK clock 8000 -> 11778 ms without `seek_ms` (seek_serial 0 -> 1); highlight/page re-anchor to sentence 2 |
| 06 | tap another sentence | synthetic click on sentence 1 label -> seek requested 7488 ms, actual 7488 ms, readback highlight=1 |
| 07 | browse ahead | right page zone: page 2 -> 3, follow=0, Follow button visible, no seek, clock unchanged, highlight -1 on that page |
| 08 | Follow | page 3 -> page 2 of playhead, follow=1, highlight=1, no seek |
| 09 | rewind 15 s | drawer Rewind 15s: requested 0 ms, actual 0 ms (from 7488 ms), highlight/page re-anchored to sentence 0, page 1/4 |
| 10 | bookmark | state file verified (book/chapter/text/audio/media_ms), notice `Position saved` |
| 11 | quit | position saved on quit (`quit`), app destroyed |
| 12 | relaunch / resume | new app with same state file, no `--fresh`: restored=1, chapter/audio verified, position and highlight restored, paused; Play -> clock 0 -> 600 ms |
| 13 | wrong audio | `--wrong-audio`: `audio_id="other"`, audio_ok=0, follow=0, highlight=-1, status `Wrong audio`; 500 ms of wrong-track play does not move the engine clock; tap/Follow issue no seek |
| 14 | chapter switch + un-narrated sentence | chapters drawer: ch01 -> ch02 seeks requested 28475 / actual 28475 ms (chapter start); tapping the un-narrated sentence shows `Not narrated` with seek delta 0; switching back to ch01 seeks 500 ms (in-session resume) |
| 15 | state validation | state files with a mismatched audio id or book id are rejected and the reader starts fresh at the chapter start |
| 16 | on-demand chrome | reading mode starts with chrome hidden; tapping the top strip reveals it; tapping the strip again dismisses it; highlight untouched; no seek |
| 17 | multi-book library | two-book library discovers both packages, row tap opens the book, Library button returns, per-book progress and resume are isolated |

Options: `--package PATH` (required), `--evidence-dir DIR`, `--sandbox DIR`
(default `$TMPDIR/readalong-mock-selftest`, removed/recreated state files per
run), `--window` (real SDL window + real time; same checks). The selftest needs
a chapter with at least two pages and the fixture does (ch01: 5 sentences,
4 pages; ch02: 5 sentences, 3 pages). Steps that depend on package features
degrade with a note: no un-narrated sentence -> `Not narrated` tap is skipped
with a note; one-chapter packages skip step 14's chapter-switch portion.

Also passed against a second, generated package with different pagination
(16/14/5 sentences, 10 pages in ch01, multi-sentence pages, curly quotes and
em dash in a title, un-narrated sentence in ch02):

```sh
python3 mock/tools/make_test_package.py --out "$TMPDIR/readalong-mock-pkg"
./mock/build/readalong-mock --selftest --package "$TMPDIR/readalong-mock-pkg" \
    --evidence-dir /tmp/ra-evidence --sandbox /tmp/ra-sandbox
# RESULT: PASS (250 checks, 0 failures, 17 steps)
```

---

## Screenshots / evidence

All PNGs under `mock/evidence/` are real 240×432 LVGL framebuffers from
`lv_snapshot_take(..., LV_COLOR_FORMAT_XRGB8888)` written by the app as BMP
(`--screenshot FILE` or `--evidence-dir`) and converted with
`sips -s format png` (macOS built-in; the app itself writes BMP). They are not
hand-drawn canvases; the widgets, text metrics, highlight and layout come from
LVGL 9.6. `screencapture` of the live SDL window was attempted but is not
available in this session, so the built-in framebuffer dump is the evidence.

| file | state |
|---|---|
| `00_initial_paused.png` | fresh launch, paused, page 1/4, first sentence highlighted, Follow hidden |
| `01_drawer_playback_paused.png` | playback drawer: Play, Rewind 15s, chapters, save button, `MOCK audio • 0:00 / 0:48` |
| `02_follow_page_turn.png` | after automatic follow across the page boundary (page 2/4, `Narrating`) |
| `03_drawer_paused.png` | paused in drawer: clock frozen, Play label, progress at 0:07 |
| `04_after_wake_reanchor.png` | after wake/re-anchor jump to sentence 2 |
| `05_after_tap_sentence.png` | after tapping sentence 1 (seek to 7488 ms) |
| `06_browsing_follow_affordance.png` | browsing page 3/4: Follow button + Menu, no highlight, status `Browsing` |
| `07_after_follow.png` | back on the playhead page with highlight restored |
| `08_after_rewind15_drawer.png` | after Rewind 15s (from 7488 ms -> 0 ms), drawer open, page 1/4 |
| `09_drawer_bookmark_saved.png` | `Position saved` notice in the drawer info line |
| `10_relaunched_restored_paused.png` | relaunched from the state file, paused at the restored position |
| `11_wrong_audio_warning.png` | `--wrong-audio`: `Wrong audio` header/status, terracotta MOCK badge, no highlight, no Follow |
| `12_chapter_switched.png` | chapter list switch to ch02 at its chapter start (drawer open, row highlighted) |
| `13_not_narrated_status.png` | tapping the un-narrated sentence: status `Not narrated`, no seek |
| `14_chapter_resume.png` | switched back to ch01 at the in-session resume position (500 ms) |
| `15_state_mismatch_fresh_start.png` | mismatched saved state rejected: fresh start at chapter start |

---

## MOCK audio backend (caveats)

`mock_backend.c` implements `ra_player_t` with `RA_CAP_ALL`:

* **Authoritative clock is an in-memory integer**: `position_ms` advances only
  inside `tick(ctx, elapsed_ms)` while `playing`, clamped at `duration_ms`
  (reaching the end stops playback). `snapshot()` never extrapolates from a
  timer. In the interactive loop the host measures real elapsed time with
  `CLOCK_MONOTONIC` (clamped to 250 ms per iteration so a sleep/wake gap is not
  played as audio) and passes it to `tick`; the UI's 10 Hz `lv_timer` calls
  `snapshot()` and passes the result to `ra_state_update()`.
* **Seek**: clamps to `[0, duration_ms]`, stores the landed position, bumps
  `seek_serial`, records requested vs actual, and the host immediately reads a
  fresh snapshot (never assumes the seek landed). Positions before a chapter's
  `start_ms` are allowed (engine then shows no highlight for cues outside the
  chapter, consistent with core semantics).
* **Payload/id**: `audio_id` is `"main"` normally, or `"other"` with
  `--wrong-audio` / `mock_backend_set_wrong_audio()`. Pause/resume change only
  the playing flag.
* **This is not device readback**: the mock is labelled `MOCK` everywhere and
  is meant for UI/logic testing. The clock is advanced by the host loop; a
  blocked UI thread freezes it (as a real media clock would not).
* **Optional `--afplay`**: when enabled and the manifest declares a readable
  audio file, play/pause/seek also fork/exec `afplay -t <duration> <file>` so
  sound is audible. Best effort only: `afplay` has no offset flag, so after a
  seek it restarts from the file start, and pausing/ending sends SIGTERM. The
  MOCK clock remains the playhead either way. This path was compiled and
  reasoned about but not audited for sync or tested by ear.

## Limitations / not verified

* Interactive SDL window: default accelerated build launched, created its
  240×432 window and stayed alive (3 s smoke check, then killed); drawing and
  input were not visually captured because `screencapture` is not available in
  this session. All pixel evidence comes from the built-in `lv_snapshot_take`
  framebuffer dump (same LVGL render path, 240×432 XRGB8888).
* Swipe gesture browsing (`LV_EVENT_GESTURE` on the text column with
  `LV_OBJ_FLAG_GESTURE_BUBBLE` labels) is implemented but the scripted selftest
  uses the left/right page-zone buttons; the drag path was not exercised
  automatically.
* `--window --selftest` (real-time selftest) code path exists but the recorded
  evidence and PASS result are from the headless virtual-clock mode.
* `--afplay` as above. `make SDLRENDER=auto` vs `SDLRENDER=software` and
  `SDL_VIDEODRIVER=dummy` + software were both built and run; the real-window
  interactive path was smoke-tested only with the default renderer.
* Package features: at most 64 chapters and 16 audio files in the manifest; the
  drawer lists at most 12 chapters; `book.title`/`author`/chapter titles are
  truncated to the core caps and non-ASCII display characters other than
  `•`/`°` are shown as `?` (font coverage is ASCII). Manifest parsing is a
  small hand-written JSON reader for the documented schema (objects, arrays,
  strings with escapes, numbers, bool, null); it does not enforce every
  validation rule of `readalong_pack.py validate` (for example SHA-256 checks)
  and warns rather than fails on `sentences`/`narrated_sentences` count
  mismatches.
* `ui/ra_ui.c` freestanding check was compile-only with `arm-none-eabi-gcc` and
  the SDK `lv_conf.h`; linking/launching the NanoApps app is handled by the
  device app's own build (`app/build_nanoapp.sh`).
