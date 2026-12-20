F4 theme toggle while narration plays (NanoEmu retailos-stable, kit retailos-working-v2), app dist/ReadAlong.zip
built from this commit on main 307a94e (RA_REFILL_WORKER), qemu read-only from NanoEmu-codex (NANO7_SFX).
Command (trochia run claude-f4play-emu, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py evidence/emulator/F4-playing/scenario.json --repo <worktree> \
    --app <worktree>/dist/ReadAlong.zip --qemu <codex qemu> --timeout 420
Runner: PASS.
Scenario: smoke launch prefix (autoopen, Play) -> assert RAPOS > 0 -> tap "< Library" while playing -> assert RALIBX b=1
  (narration kept; the Library shows the book as "Now reading") -> library_now_reading.png -> Dark (RATHEME 0x101,
  46 style writes on the hidden reader + settings.cfg write) -> library_dark_playing.png -> Light (0x100) -> Dark
  (0x101) -> tap the "Now reading" hero -> RAOPEN b=0x80000000 (back to the reader, nothing reloaded) ->
  reader_dark_playing.png (still Playing, highlight moved on) -> assert RAPOS > 0.
trace_check.py --require-perf trace.txt: PASS. RATICK every ~1 s through the Library and all three toggles
  (rate 1.000, 0 stalls, 0 jumps), 0 underruns/starves, RAERR 0, worst UI loop 86 ms in the toggle window
  (restyle + flush on the UI thread), min lead 608 ms.
sfx_check.py out.wav --allow-end: no issues over the 17.0 s of narration: no gap across "< Library" or any toggle.
