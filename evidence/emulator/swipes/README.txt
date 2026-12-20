Swipes, edge navigation, slow drags and Settings during playback (NanoEmu retailos-stable, kit retailos-working-v2),
app dist/ReadAlong.zip built from the commit that adds this README (parent 81ccec0; RA_REFILL_WORKER),
qemu read-only from NanoEmu-codex (NANO7_SFX). Supersedes the 35cf8b3 recording.
Command (trochia run r1f3d7d, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py evidence/emulator/swipes/scenario.json --repo <worktree> \
    --app <worktree>/dist/ReadAlong.zip --qemu <codex qemu> --timeout 420
Runner: PASS.
Scenario: smoke launch prefix (autoopen, Play) -> RAPOS > 0 -> reader_playing.png
  -> swipe left 190->50 in 250 ms: RASWIPE 1 (next page) -> swipe_next_gesture.png
  -> slow swipe right 60->100 in 500 ms: RASWIPE 2 2 (previous page, press/release fallback) -> swipe_prev_fallback.png
     (strip reads "❚❚ Playing · 0:42 left" on the narrated page, the 19ffeff strip fix, now proven on NanoEmu)
  -> swipe up from y=428 (bottom edge, starts on the status strip): RASWIPE 4 (Contents) -> swipe_up_contents.png -> Back
  -> swipe down from y=3 (top edge, starts on "Ch 1 . p/n"): RASWIPE 5 (Settings) -> swipe_down_settings.png -> Back
  -> swipe right from x=4 (left edge): RASWIPE 3 (Library), RALIBX b=1 (narration kept) -> swipe_edge_library.png
  -> tap the Now reading hero: RAOPEN b=0x80000000 -> reader_back_playing.png
  -> slow drag 150->100 on a sentence over 1.6 s -> slow_drag_sentence.png
  -> slow drag 60->160 along the status strip over 1.6 s -> slow_drag_strip.png
  -> RAPOS > 0.
On this run all six swipes were recognised by the press/release fallback (b=2), including the 250 ms one,
so the scenario asserts the action, not the path. After the two slow drags trace.txt has no RASWIPE,
RASEEK, RAPLAY or RAOPEN: a drag longer than RA_UI_SWIPE_MAX_MS (1 s) neither swipes nor clicks what it
started on (no seek, the strip neither toggled nor followed; it still reads "Playing m:ss · Follow p N").
trace_check.py --require-perf trace.txt: PASS. rate 1.000, 0 stalls, 0 jumps, 0 underruns/starves, RAERR 0,
  worst UI loop 112 ms, min lead 606 ms.
sfx_check.py --allow-end out.wav: no issues over 25.2 s of narration (78 completions).
