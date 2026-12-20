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

## Rules

- No firmware flashing and no `resident.hbapp` writes. Device writes only go to `Apps/` and `Data/ReadAlong/`, after a backup.
- No wall-clock playhead.
- Report through the bus: `status` when you start, `verify` with the command and result, `done` with the sha.
