Swipes, edge navigation and Settings during playback (NanoEmu retailos-stable, kit retailos-working-v2),
app dist/ReadAlong.zip built from this commit (RA_REFILL_WORKER), qemu read-only from NanoEmu-codex (NANO7_SFX).
Command (trochia run rc50d92, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py evidence/emulator/swipes/scenario.json --repo <worktree> \
    --app <worktree>/dist/ReadAlong.zip --qemu <codex qemu> --timeout 420
Runner: PASS.
Scenario: smoke launch prefix (autoopen, Play) -> RAPOS > 0 -> reader_playing.png
  -> swipe left 190->50 in 250 ms: RASWIPE 1 1 (next page, LVGL gesture path) -> swipe_next_gesture.png
  -> slow swipe right 60->100 in 500 ms (2 px per step, below LVGL's gesture velocity):
     RASWIPE 2 2 (previous page, press/release fallback) -> swipe_prev_fallback.png
  -> swipe up from y=428 (bottom edge, starts on the status strip): RASWIPE 4 (Contents) -> swipe_up_contents.png -> Back
  -> swipe down from y=3 (top edge, starts on "Ch 1 . p/n"): RASWIPE 5 (Settings) -> swipe_down_settings.png -> Back
  -> swipe right from x=4 (left edge): RASWIPE 3 (Library), RALIBX b=1 (narration kept, "Now reading") -> swipe_edge_library.png
  -> tap the Now reading hero: RAOPEN b=0x80000000 (back to the reader, nothing reloaded) -> reader_back_playing.png
  -> RAPOS > 0.
On the emulated touch path the three edge swipes were recognised by the press/release fallback (b=2): LVGL
dropped them as gestures, which is the device failure mode the fallback exists for. No swipe also clicked the
control it started on (the strip did not toggle, Contents did not open from the Ch button, Library stayed shut).
trace_check.py --require-perf trace.txt: PASS. rate 1.000, 0 stalls, 0 jumps, 0 underruns/starves, RAERR 0,
  worst UI loop 134 ms, min lead 606 ms.
sfx_check.py --allow-end out.wav: no issues over 17.5 s of narration (54 completions).
