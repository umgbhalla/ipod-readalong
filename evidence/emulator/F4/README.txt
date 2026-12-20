F4 dark theme on NanoEmu (retailos-stable, kit retailos-working-v2), app dist/ReadAlong.zip built from this commit.
Command (trochia run claude-f4-emu, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py scenario.json --repo <worktree> --app dist/ReadAlong.zip \
    --qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm --timeout 420   (qemu read-only, NANO7_SFX)
Runner: PASS (all steps + FAT readback).
Scenario: smoke launch prefix (autoopen plays the book) -> assert RATHEME 0 (no settings file: light) -> tap "< Library"
  (RALIBX, audio stopped) -> library_light.png -> tap "Dark" at (200,28) -> assert RATHEME 0x101 (saved; v2 = 46 style
  writes recolouring the hidden reader once) -> library_dark.png -> tap hero cover, tap Play -> assert RAPOS > 0 ->
  reader_dark.png (dark page, marker 93A9C1 with dark text, dimmed Prev) -> Home -> relaunch from the Home icon ->
  assert RATHEME 0x1 (v2 = 11 bytes read from /Data/ReadAlong/state/settings.cfg "theme=dark\n") -> relaunch_dark.png.
trace_check.py --require-perf trace.txt: rc=0 PASS. RATICK rate 1.000 over 21 intervals, 0 stalls, 0 underruns/starves,
  RAPERF worst loop 58 ms, worst tick 37.7 ms, min lead 204 ms.
sfx_check.py out.wav --allow-end: rc=0. The two gaps are the intended stops: "< Library" at guest 23.1 s (audio closed
  until Play at 29.3 s) and Home/relaunch at 45.5-47.3 s. Each play interval is gap-free.
