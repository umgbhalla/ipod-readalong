# Goals board

Shared between agents through trochia (`trochia hist -k goal`). One owner per goal.
Each goal has a pass check you can run, or a trace you can capture from the device.
Product behaviour is in `docs/expectation-spec.md`.

North star: **the iPod never chokes.** Audio stays smooth while you read, tap, turn
pages, open Contents, sleep or wake the screen, and cross chapters.

## Scaffold (claude, `claude/work`)

| ID | Goal | Done when |
| --- | --- | --- |
| S1 | Change-driven UI refresh | `ra_ui_refresh` only touches a widget when its text or style changed. A mock counter proves zero invalidations per idle poll |
| S2 | No blocking segment loads | The next MP3 segment is read in small chunks ahead of time. No single `hb_fs_read` exceeds the audio buffer budget |
| S3 | Perf trace markers | The device trace shows loop time, audio tick lateness, underruns and segment-read time (`RAPERF`, `RAUND`, `RASEG`) |
| S4 | Trace grader | `tools/trace_check.py TRACE` grades A1 (playhead speed, underruns, stalls) and exits non-zero on failure |
| S5 | Host stall test | A host test feeds the audio engine worst-case UI stalls and asserts that the queue never runs dry |

## Split

- **claude builds** the parts that can be made exactly right once: scaffold, harnesses, features (S*, F1, F2, F4).
- **codex hill-climbs** anything with a number: pick the metric, measure, change one thing, re-measure, keep it only if better, log each step in docs/research/<ID>.md. The harnesses are `tools/trace_check.py`, `tools/emu_audio_check`, the S5 host stall test and the mock refresh counter.

| Metric | Command | Direction |
| --- | --- | --- |
| Worst stall vs. queued audio margin | S5 host test, `tools/trace_check.py` RAPERF | margin ↑ |
| Underruns per 10 min | `tools/emu_audio_check`, device trace | → 0 |
| LVGL sets/invalidated px per poll | mock refresh counter | ↓ |
| Narrated coverage, wrong-match rate | `tools/duet_pack.py` report | coverage ↑, wrong → 0 |
| CPU per second of audio | RAPERF on the device | ↓ |
| Font + figure heap bytes | build size, `hb_os_heap_largest` | ↓ |

## Ambitious goals (codex, `codex/work`). Push until solved or proven impossible

| ID | Goal | Done when |
| --- | --- | --- |
| G1 | Audio off the UI thread | Find a RetailOS mechanism (timer callback, task, SFX completion IRQ, voice-chain NEXT refill) that refills PCM without the LVGL loop. Prove it in a trace, or document why it's impossible, with firmware addresses |
| G2 | Worst-case budget proof | Measure decode cost per MP3 frame, LVGL full-redraw cost and fs read cost on the device. Write the budget: queued audio ms > the worst stall ms, with margin |
| G3 | Screen-off playback | Audio keeps playing with the screen off. The wake re-anchors the page from the real position. Prove it in a trace |
| G4 | Physical controls | Play/Pause (and headphone remote if possible) toggle ReadAlong exactly once, with no stock Now Playing. Find the real key event path instead of polling |
| G5 | Gapless chapter crossing | Crossing a chapter boundary has no audible gap. The next chapter's text and cues load in the background |
| G6 | Alignment coverage | Narrated coverage goes from 3,104/3,354 and 4,485/5,217 to ≥ 98%, with no wrong matches (packer side, `tools/duet_pack.py`) |
| G7 | Memory and heap safety | Long sessions (≥ 2 h) don't fragment the OS heap. `hb_os_heap_largest()` stays flat in the trace |
| G8 | Battery/CPU | Measure CPU load while playing. Cut it by lowering the poll rate, idling the decoder ahead, and skipping LVGL frames |

## Features (queued after the scaffold)

| ID | Goal | Owner | Done when |
| --- | --- | --- | --- |
| F1 | Book fonts | claude | Fonts compiled with lv_font_conv for the book's real glyph set (curly quotes, dashes, accents, ellipsis, math symbols found in the packaged books): Inter Regular at body (16 px) and UI (14 px) sizes and SemiBold at heading size (20 px). The packer reports glyphs with no coverage. No tofu boxes on the device. Italic and bold emphasis are not part of F1: packages carry no style runs (one label per sentence, see docs/fonts.md), so they move to F5 with the packer style sidecar and span rendering |
| F2 | Images in books | claude | The packer extracts EPUB figures to RGB565 (sized for 240 wide) and the reader shows an inline marker or thumbnail. A tap opens the figure full screen. Images are optional (a setting), loaded on demand, and freed after |
| F3 | Zoom and pan | codex → claude | Find out whether the nano 7 touch driver reports multi-touch to NanoApps/LVGL. If it does, pinch zooms and drag pans in the figure viewer. If not, double-tap zoom steps and drag pan. Evidence in docs/research/F3.md |
| F5 | Rich EPUB rendering | claude | Packer keeps inline italic/bold, headings, block quotes, lists, footnote links (tap → full-screen note), tables/math rasterized like figures; reader renders spans with Inter regular/italic/bold; hyphenation + optional justify; text size S/M/L/XL in Settings with instant repagination; softer highlight (tint or margin bar). Goldens per style. Older packages still open |
| F7 | Hardware-key echo | dropped | **Dropped 2026-12-21** after the rc3.1 device test: the edge-press dent, glyph tile, paused tab and the "Play key feedback" setting were removed (code, settings, goldens and tests; the docs/ux/edge-press study and evidence/emulator/F7 deleted). The physical Play/Pause key still acts (1/2/3 clicks), traced as `RAKEYACT` with no on-screen echo; volume uses the stock overlay |
| F6 | Classic (2012) theme | claude | Third theme: glossy 27 px bars, pinstripe grouped lists, wood bookshelf Library, cream paper page with spine shadow, yellow highlighter, Now Playing-style listen screen, slide switches. Own artwork (no copied Apple assets), pre-rendered RGB565 textures, page curl only while paused **Status 2026-12-21:** third Theme segment (Light / Dark / Classic), persisted as theme=classic; silver gloss bars and state bar, glossy raised / blue / sunk segments, silver wells for pressed rows, embossed labels, Settings / drawer / footnote pinstripe, glossy Search keyboard, yellow highlighter, all from 20.9 KB of const RGB565 strips (tools/make_classic_assets.py, docs/ux/classic-theme.md), zero idle cost (selftest step 30). Not built: wood bookshelf, Now Playing screen, slide switches, page curl, paper grain |
| F8 | Vibes Mono font | claude | Human choice: Vibes Mono (OFL 1.1, github.com/petolofsson/vibes-mono) as the default book and UI font via tools/font_prep.py; body 14 px (≈22 columns on 208 px) with a size setting; Inter kept as fallback for text glyphs Vibes lacks and as a selectable font (control icons are A8 images from ui/icons, not font glyphs; controls are set in Inter, Vibes Mono covers book text and titles); OFL.txt shipped in the repo; goldens updated |
| F9 | Resume clarity + bookmarks | claude | Human device report: reopening a book gives no clue where it resumes. Library row shows "Ch 3 · 12:04 · 41%" and the first sentence of the resume point. On open: a one-line strip "Resumed · Ch 3 · 12:04" for 3 s (no animation) and the resume sentence highlighted. Bookmarks: long-press a sentence → "Bookmark added"; Contents panel gets a Bookmarks section (chapter, time, sentence snippet; tap = jump; long-press = delete). Stored per book in state/<id>.bm, written off the audio path. Also "Back to where I was" after any jump (one-level undo). Browsing-away cue (human report: going back a page hides what is playing): when the page shown is not the spoken page, the bottom strip turns accent-filled and reads now_reading icon + "Now reading · p 5" + a chevron icon (icon ids, not glyphs; tap = jump back), plus a mark_bar chevron in the left margin of the text area pointing up/down toward the spoken page (was a 3 px bar nobody could read); static, no animation, one redraw on state change |
| F10 | Fill every page | claude | Human: wasted space where text could render. Paginate by line, not by sentence: a sentence may continue onto the next page and the highlight follows it; pages fill from the top bar to the strip; drop the preview line. Seeks, bookmarks, resume and figures keep working on split sentences |
| F11 | Interactive native transitions | claude | Human: swipe back should track the finger like stock Settings, with depth and texture. Snapshot both screens once at touch-down (lv_snapshot), then each frame only blits: reader slides with the finger, Library underneath with parallax and dimming, soft shadow strip on the reader edge; release past 1/3 completes, else springs back. Same for Contents (up) and Settings (down). Guard: animate only while audio lead is healthy, else snap. Prove fps and lead on NanoEmu, then device; human decides after seeing numbers |
| F12 | Vertical scrolling reader | claude | Human: pages should scroll vertically in the text box, not swipe left/right. One continuous column per chapter with finger-tracked scroll + momentum; only visible lines exist (virtualized rows); auto-follow keeps the spoken sentence in the upper third with a short glide (jump if lead is low); scrolling away pauses follow and the strip shows "Now reading ⌄" (tap glides back); thin scroll position bar; Contents/Settings drags start only on the strip/top bar; remove horizontal page swipes; left-edge back stays |
| F11b | Slides everywhere | claude | Human: slide transitions in other places too: Library→reader open, Contents→chapter/figure, every Back button, figure viewer zoom from its row; reuse ra_transition snapshot+blit and its audio-lead guard |
| F11c | Swipe back out to Home | claude + codex-platform | Human: like stock Settings, continuing the left-edge swipe at the Library exits to Home with the finger. Snapshot the Home screen framebuffer at app launch (before first draw); slide Library off over it; on release past 1/3 call the resident hb_app_request_home() (codex-platform) so narration continues in the background; spring back otherwise |
| F13 | Landscape (one side) | claude + codex-platform | Human: a landscape version for one rotation only, auto-detected (accelerometer, codex-platform A2) with a Settings option Auto / Portrait / Landscape. The whole app re-lays out, not just text: 432x240; bottom strip becomes a side control column; top bar compacts; reader column widths and line lengths change; Library, Contents, Settings, figure viewer, transitions all have landscape layouts; switching keeps the reading position and never interrupts audio. Spec first (docs/ux/landscape-spec.md), build after F12 merges |
| F4 | Dark theme | claude | A Light/Dark toggle in the Library (main menu) is saved globally and applied to the reader, Contents and figure viewer. Highlight contrast is checked in both themes |

## Unknowns backlog (codex digs, condenses to docs/research/U<N>.md, posts -k goal)

| ID | Question |
| --- | --- |
| U1 | Does the app keep running and keep the SFX chain fed with the screen off? Which event fires on sleep and on wake? |
| U2 | Headphone unplug, volume keys, and the stock Music app starting mid-play: what happens to our voice chain? |
| U3 | Which output sample rates does the SFX path take natively? Cost of 22050 → native resampling vs. packing at native rate |
| U4 | Bluetooth audio route (see ../ipod-nano7-repos/danfragoso__n7airpods): can our PCM reach BT headphones? |
| U5 | FAT read throughput and latency on the device, per chunk size. Is there a file-count or path-length limit for 1,400 segments? |
| U6 | OS heap size, largest free block over time, fragmentation pattern from repeated segment buffers |
| U7 | Display: real refresh rate, tearing, cost of a full-screen LVGL redraw vs. a partial one, cost of a theme switch |
| U8 | Clean exit and crash recovery: the exit rendezvous at 0x0802b70c, what the resident does after a crash, no wedge on relaunch |
| U9 | Trace pull without unplugging: can the trace be read while the app runs (USB disk mode vs. a running app)? |
| U10 | Emulator fidelity: does NanoEmu emulate SFX timing and PCM output closely enough to trust its gap check? |
| U11 | Content edge cases: footnotes, tables, math, sidebars, figures inside paragraphs. How should each paginate on 240 px? |
| U12 | Physical button event path: a real hook instead of polling, without stealing keys from the stock UI |

## Rules

- No firmware flashing and no `resident.hbapp` writes. Device writes only go to `Apps/` and `Data/ReadAlong/`, after a backup.
- No wall-clock playhead.
- Report through the bus: `status` when you start, `verify` with the command and result, `done` with the sha.
