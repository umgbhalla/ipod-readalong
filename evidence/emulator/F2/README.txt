F2 figures on NanoEmu (retailos-stable kit retailos-working-v2), app dist/ReadAlong.zip built from this commit
(trochia run claude-f2-build), qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm
(read-only; it has the paired QMP touch contacts the pinch step needs).
Package: fixture/dist/the-lantern-keeper-figures (python3 fixture/make_figures_fixture.py), copied with cp -RL so
the symlinked narration is a real file. ch01 has [Figure 1] (240x320 + 313x418 detail), ch02 [Figure 2].
Command (trochia run claude-f2-emu, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py evidence/emulator/F2/scenario.json --repo <worktree> \
    --app dist/ReadAlong.zip --package <copy> --qemu <codex qemu> --timeout 420
Runner: PASS (all steps and asserts).
Scenario: smoke launch prefix (autoopen, Play) -> assert RAFIGS 1 (ch01 loaded one figure) -> Prev, Prev, Next (page 2,
  follow off) -> reader_marker.png ("[Figure 1] The lighthouse on the point, with its..." accent row with left rule)
  -> tap the row -> assert RAFIG 0x01 (open) and 0x02 (base loaded) -> viewer_fit.png -> two-finger pinch
  (80..159 -> 40..199 px over 300 ms, QMP contacts) -> assert RAFIGT 1/2 (touch_snap pinch begin/end) and RAFIG 0x06
  (view buffer) -> viewer_pinch.png (zoomed, sharper detail copy swapped in) -> one-finger drag -> viewer_pan.png ->
  Fit -> viewer_fit_again.png -> Back -> assert RAFIG 0x05 (all freed) -> reader_back.png (narration went on: highlight
  moved to the next sentence) -> assert RAPOS > 0.
Trace (RAFIG a = kind<<24 | detail, b):
  RAFIG 0x01000004 0x00400000  open slot 0 sentence 4, largest block 4 MiB
  RAFIG 0x02000096 0x00000ceb  base 150 KiB loaded in 8 KiB reads, slowest read 3.3 ms (emulated)
  RAFIGT 1 0x100 / RAFIGT 2 0x000501de  pinch from touch_snap: zoom 256 -> 478 (q8), 5 view updates
  RAFIG 0x060000a5             165 KiB view buffer for zoomed drawing
  RAFIG 0x03000100             256 KiB detail copy loaded and swapped in (base freed)
  RAFIG 0x050001a5 0x00400000  Back: 421 KiB returned, largest block back to 4 MiB
trace_check.py --require-perf trace.txt: rc=0 PASS. RATICK rate 1.000, 0 stalls, 0 underruns/starves, RAERR 0,
  RAPERF worst loop 82 ms (in the window holding the pinch + detail load; F1 run: 47 ms), worst tick 35.9 ms,
  min lead 197 ms (F1: 202 ms).
sfx_check.py out.wav --allow-end: rc=0, no issues.
