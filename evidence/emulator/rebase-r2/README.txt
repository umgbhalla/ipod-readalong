NanoEmu grade of claude/work round 2 (stall retire fix, RATICK, RA_TRACE hook) on main.
App: dist/ReadAlong.zip as committed with this change (device build trochia rb2e72a).
Runner: /Users/zeus/hub/NanoEmu emulator/tools/readalong.py, NANO7_SFX=1, --shift 2, --read-us 250,
--qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm (NanoEmu's own Dec 17 QEMU has no SFX model).
uninterrupted/: smoke prefix to playback, then wait 52000 ms. PASS. sfx_check rc=0: 153 completions, 2147328 frames, no gaps.
  trace_check rc=0: A1 speed now graded from RATICK timestamps (rate 1.000 over 7 x ~5 s intervals), 0 stalls, 0 underruns/starves.
