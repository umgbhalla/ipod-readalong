NanoEmu grade of claude/work round 2 (stall retire fix, RATICK, RA_TRACE hook) on main.
App: dist/ReadAlong.zip as committed with this change (device build trochia rb2e72a).
Runner: /Users/zeus/hub/NanoEmu emulator/tools/readalong.py, NANO7_SFX=1, --shift 2, --read-us 250,
--qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm (NanoEmu's own Dec 17 QEMU has no SFX model).
uninterrupted/: smoke prefix to playback, then wait 52000 ms. PASS. sfx_check rc=0: 153 completions, 2147328 frames, no gaps.
  trace_check rc=0: A1 speed now graded from RATICK timestamps (rate 1.000 over 7 x ~5 s intervals), 0 stalls, 0 underruns/starves.
smoke/: readalong-smoke.json on b1fece4, verify round 2. Runner PASS (trochia re40e25). sfx_check rc=1: one 1449-frame (32.9 ms)
  empty-chain gap at frame 211680 after the RASEEK to 7488 ms during pinch/volume steps (interactive, as in round 1).
  trace_check --require-perf rc=0: 0 stalls, 0 errors, 0 underruns/starves, worst loop 348 ms, min lead 217 ms.
  Host suites on the same commit: core 890/0, host/tests 64 OK, tools 35 OK, app test-host 246/0 (64 ctor/64 dtor), mock selftest 257/0.
  Note: main has since advanced to cb2c7f0 (16c8dcd, cb2c7f0), which this branch does not contain.
