Re-run on the rebased build (main 307a94e + F2 port onto ra_chapter.c staged views, pump-thread refill
RA_REFILL_WORKER, fig_pump holding the refill engine per read), same scenario and command, qemu read-only from
NanoEmu-codex. Runner PASS. RAFIGS 1 (ch01 figure from the staged view), RAFIG 0x01/0x02 base 150 KiB,
RAFIGT pinch 256 -> 0x1cc, RAFIG 0x06 view buffer, RAFIGK 0x03000013 (19 reads, 0 over budget, 1 busy) and
0x03000020 0x0001001a (32 reads, 1 over budget, 26 busy), RAFIG 0x03 detail 256 KiB, RAFIG 0x050001a5 Back freed
421 KiB. No RAFIGK 4: no read had to wait for the pump. trace_check --require-perf: PASS, rate 1.000, 0 stalls,
0 underruns/starves, worst loop 105 ms (the pinch zoom render on the UI thread; the refill runs on its own
thread, min lead 609 ms). sfx_check --allow-end: no issues over 18.6 s. Files below are from this run.

Earlier run (before the rebase), kept for reference:
F2 figures on NanoEmu (retailos-stable kit retailos-working-v2), app dist/ReadAlong.zip built from this commit
(trochia run claude-f2fix-build, F2 fix commit), qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm
(read-only; it has the paired QMP touch contacts the pinch step needs).
Package: fixture/dist/the-lantern-keeper-figures (python3 fixture/make_figures_fixture.py), copied with cp -RL so
the symlinked narration is a real file. ch01 has [Figure 1] (240x320 + 313x418 detail), ch02 [Figure 2].
Command (trochia run claude-f2fix-emu, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py evidence/emulator/F2/scenario.json --repo <worktree> \
    --app dist/ReadAlong.zip --package <copy> --qemu <codex qemu> --timeout 420
Runner: PASS (all steps and asserts).
Scenario: smoke launch prefix (autoopen, Play) -> assert RAFIGS 1 (ch01 loaded one figure) -> Prev, Prev, Next (page 2,
  follow off) -> reader_marker.png ("[Figure 1] The lighthouse on the point, with its..." accent row with left rule)
  -> tap the row -> assert RAFIG 0x01 (open) and 0x02 (base loaded) -> viewer_fit.png -> two-finger pinch
  (80..159 -> 40..199 px over 300 ms, QMP contacts) -> assert RAFIGT 1/2 (touch_snap pinch begin/end), RAFIG 0x06
  (view buffer) and RAFIGK 3 (paced load finished) -> viewer_pinch.png (zoomed, sharper detail copy swapped in) -> one-finger drag -> viewer_pan.png ->
  Fit -> viewer_fit_again.png -> Back -> assert RAFIG 0x05 (all freed) -> reader_back.png (narration went on: highlight
  moved to the next sentence) -> assert RAPOS > 0.
Trace (RAFIG a = kind<<24 | detail, b), run NanoEmu/runs/ra-k8gg7v3x:
  RAFIG 0x01000004 0x00400000  open slot 0 sentence 4, largest block 4 MiB
  RAFIGK 2 0x0001452c          first busy skip (previous frame 83 ms > 25 ms)
  RAFIGK 1 0x00006751          first over-budget skip: the frame had already spent 26.4 ms (audio tick +
                               poll) when fig_pump ran, so no read happened on that frame
  RAFIGK 0x03000013 0x00040002 base load: 19 reads, 4 over-budget skips, 2 busy skips
  RAFIG 0x02000096 0x00000db9  base 150 KiB loaded in 8 KiB reads, slowest read 3.5 ms (emulated)
  RAFIGT 1 0x100 / RAFIGT 2 0x00060203  pinch from touch_snap: zoom 256 -> 515 (q8), 6 view updates
  RAFIG 0x060000a5             165 KiB view buffer for zoomed drawing
  RAFIGK 0x03000020 0x000c0016 detail load: 32 reads, 12 over-budget skips, 22 busy skips (pinch/pan)
  RAFIG 0x03000100             256 KiB detail copy loaded and swapped in (base freed)
  RAFIG 0x050001a5 0x00400000  Back: 421 KiB returned, largest block back to 4 MiB
fig_pump now runs last in on_frame (after ra_audio_tick and the 10 Hz poll) and asks ra_figure_pace()
(shared with the mock): no read when the frame has spent > 4 ms, none while a pinch/pan is redrawing,
soft pause (<= 4 frames) after a slow previous frame or a view redraw. One-finger pan redraws at most
every 66 ms (RA_FIG_PINCH_MS), first move and release at once.
trace_check.py --require-perf trace.txt: rc=0 PASS. RATICK rate 1.000, 0 stalls, 0 underruns/starves, RAERR 0,
  RAPERF worst loop 83 ms (window holding the pinch: the pinch's zoom render + LVGL flush, not the reads;
  before this fix 82 ms), worst tick 35.9 ms, min lead 200 ms.
sfx_check.py out.wav --allow-end: rc=0, no issues.
