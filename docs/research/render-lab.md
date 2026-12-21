# Render lab (F12 follow-up): scroll-by-blit and native RGB565

Branch `claude/lab`. Emulator only (NanoEmu, Session 1 replay, LCD audit,
8 ms finger samples); nothing was installed on a device. Every number below
comes from `tools/fps_lab.sh` (RA_TR_PROFILE=1 build), run through
`trochia run`, one QEMU at a time.

Columns: **Visible fps / worst gap** are panel frames whose pixels changed
(NanoEmu LCD audit, TE-timed). **Draw** is each LVGL refresh that flushed
(render + flush), **Flush** the flush callback alone, **CPU** UI callback
time over the burst span, **Min lead** the queued audio during the burst.

NanoEmu is deterministic for a given build: run A of the blit build is
identical to the baseline to the last digit (same code path), so the
differences below are the change, not noise. Earlier baseline builds of the
same tree (4b3e106, ca330bf, c009f39) give reader drag 45 to 53 fps and fling
30 to 41 fps, from small timing changes elsewhere in the app.

## 1. Baseline (eea25a0, main before the lab)

| Gesture | Visible fps | Worst gap ms | Draw avg/max ms | Flush avg/max ms | CPU % | CPU ms/frame (max) | Min lead ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| reader slow drag | 45.75 | 100.00 | 2.47/17.88 | 0.30/4.39 | 34 | 6.44 (54.36) | 604 |
| reader fling | 41.05 | 133.33 | 1.54/5.28 | 0.19/1.04 | 24 | 5.13 (30.25) | 642 |
| drawer open | 53.82 | 100.00 | 4.68/5.07 | 0.00/0.20 | 33 | 6.01 (66.30) | 608 |
| left-edge slide | 54.84 | 100.00 | 3.57/25.39 | 0.06/4.57 | 22 | 4.02 (33.06) | 640 |
| Contents scroll | 30.00 | 33.33 | 11.65/23.99 | 3.48/4.13 | 40 | 12.44 (27.91) | 640 |
run A: audio pass underruns=0 starves=0 min_lead=642 trace_lost=0 lcd_changes=561
run B: audio pass underruns=0 starves=0 min_lead=643 trace_lost=0 lcd_changes=347

The Contents list was the one gesture held at 30 fps: every scroll step
redrew the whole 388 px list (11.7 ms draw, 3.5 ms of it the full-area flush
alpha pass), so only every other TE got a new frame. The reader column and
the Settings panel already move by copying rows (`ra_present_move`, F12), and
slides already blit snapshots (F11), which is why they sit at 45 to 55 fps
with 2 to 5 ms draws.

## 2. Experiment A: scroll-by-blit for the Contents list (KEPT)

`ra_present_scrolled` (ui/ra_present.c), called from the list's
`LV_EVENT_SCROLL` (`chapter_blit_cb` in ui/ra_ui.c):

- memmove the list's visible rows by the scroll delta inside the direct
  XRGB8888 surface (`ra_present_shift`, word copies; rotated ports publish
  the moved rectangle through the SDK flush);
- LVGL invalidates the whole list right after the event; a one-shot
  `LV_EVENT_INVALIDATE_AREA` hook narrows exactly that area to the exposed
  band. Any other invalidation (a rebound row, the playing row's clock, a
  press state) is drawn as LVGL asked, on top of the copy;
- `ra_present_finish` (after `lv_timer_handler`) fills the band in the
  same frame.

Guards, as for the reader column: only on the synchronous direct surface,
only with lead >= 400 ms (or no narration), never while a toast, band or
hint sits over the panel, never when a dirty area already overlaps the list
(no stale pixels are moved), no scrollbar and no extra draw size on the
container. Otherwise LVGL redraws the list as before.

Result (build 2f90abd):

| Gesture | Visible fps | Worst gap ms | Draw avg/max ms | Flush avg/max ms | CPU % | CPU ms/frame (max) | Min lead ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| reader slow drag | 45.75 | 100.00 | 2.47/17.88 | 0.30/4.39 | 34 | 6.44 (54.36) | 604 |
| reader fling | 41.05 | 133.33 | 1.54/5.28 | 0.19/1.04 | 24 | 5.14 (30.25) | 642 |
| drawer open | 53.82 | 100.00 | 4.68/5.07 | 0.00/0.20 | 33 | 6.01 (66.30) | 608 |
| left-edge slide | 54.84 | 100.00 | 3.57/25.39 | 0.06/4.57 | 22 | 4.02 (33.06) | 640 |
| Contents scroll | 56.54 | 33.33 | 2.08/23.99 | 0.21/3.87 | 25 | 4.43 (27.91) | 640 |
run A: audio pass underruns=0 starves=0 min_lead=642 trace_lost=0 lcd_changes=561
run B: audio pass underruns=0 starves=0 min_lead=641 trace_lost=0 lcd_changes=370

| Contents scroll | Baseline | Blit | Change |
| --- | ---: | ---: | ---: |
| Visible fps | 30.00 | 56.54 | +88% |
| Worst gap ms | 33.33 | 33.33 | = |
| Draw avg ms | 11.65 | 2.08 | -82% |
| Flush avg ms | 3.48 | 0.21 | -94% |
| CPU % of burst | 40 | 25 | -15 pts |
| CPU ms/frame | 12.44 | 4.43 | -64% |
| Min lead ms | 640 | 640 | = |
| Underruns / starves | 0 / 0 | 0 / 0 | = |

The draw max (24 ms) is unchanged: it is the first frame of the gesture
(pressed row and panel state), not a scroll step.

Correctness:

- mock/test_transition.c `test_scrolled`: ten scroll steps (1 to 200 px,
  both directions, including one larger than the list) at rotation 0, 90 and
  270; after every step the surface and the published panel equal a full
  LVGL redraw byte for byte, only |dy| rows are flushed in portrait, and a
  dirty area under the list or a missing surface falls back to LVGL.
- NanoEmu frames (run B with `--keep-frames`, baseline vs blit): every
  scrolled frame shows whole rows with no seam or repeated band. The end
  position differs by 5 px because LVGL drops the part of the finger travel
  that crosses its 10 px scroll limit, and the baseline read the finger
  less often (30 vs 57 fps). The sheet frame at 27.18 s differs for the same
  reason (timing), not pixels.

## 3. Experiment B: native RGB565 rendering (REJECTED)

Lab build `RA_LAB_RGB565=1` (commit 9d116fc, reverted afterwards): LVGL draws
into its own 207 KB RGB565 buffer (430 KB of the LVGL pool still free) and the
flush widens each dirty area to the XRGB8888 panel buffer. The panel and the
SDK surface are XRGB8888 (sdk/lv_conf.h: LV_COLOR_DEPTH 16 with NEON blend
panicked the device), so 565 can only be an intermediate buffer.

| Gesture | Visible fps | Worst gap ms | Draw avg/max ms | Flush avg/max ms | CPU % | CPU ms/frame (max) | Min lead ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| reader slow drag | 21.75 | 100.00 | 20.61/27.05 | 10.01/13.03 | 62 | 22.69 (55.14) | 611 |
| reader fling | 18.18 | 100.00 | 16.99/25.28 | 8.50/12.57 | 49 | 18.98 (29.64) | 640 |
| drawer open | 18.90 | 150.00 | 23.67/32.55 | 10.21/13.43 | 67 | 26.99 (88.03) | 631 |
| left-edge slide | 19.15 | 100.00 | 23.82/41.37 | 9.84/13.46 | 62 | 25.06 (47.88) | 582 |
| Contents scroll | 26.54 | 50.00 | 19.37/22.34 | 11.15/11.90 | 55 | 20.26 (26.67) | 598 |
run A: audio pass underruns=0 starves=0 min_lead=640 trace_lost=0 lcd_changes=392
run B: audio pass underruns=0 starves=0 min_lead=641 trace_lost=0 lcd_changes=296

| Contents scroll (full redraws) | Baseline XRGB8888 | RGB565 |
| --- | ---: | ---: |
| Render only (draw - flush) ms | 8.17 | 8.22 |
| Flush ms | 3.48 | 11.15 |
| Draw ms | 11.65 | 19.37 |
| Visible fps | 30.00 | 26.54 |

LVGL's software renderer is no faster into 565 for this UI (text over flat
fills: the A8 glyph blend dominates, not memory bandwidth), and the 565 to
8888 widening costs three times the alpha pass it replaces. It also disables
every direct-surface path (reader row copy, Settings copy, F11 snapshot
slides), which is why the other gestures fall to 18 to 22 fps. Lead stayed
above 580 ms with no underruns, but fps and CPU are worse everywhere, so it
is not kept. Revisit only if the SDK gains a 565 panel path (no widening).

## Reproduce

    trochia run -- tools/fps_lab.sh                         # HEAD, both runs
    trochia run -- env RA_LAB_RGB565=1 tools/fps_lab.sh --out build/fps-lab/rgb565   # at 9d116fc
    python3 tools/fps_lab.py --app ZIP --out DIR --runs B --keep-frames            # frames for pixel review
