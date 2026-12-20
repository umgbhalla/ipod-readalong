NanoEmu grade of claude/work round 3: rebased onto main cb2c7f0 (16c8dcd RAPOS/RATICK snapshot timestamps and LVGL refresh cost,
cb2c7f0 rolling heap extrema). The branch's own 5 s RATICK emitter is dropped; main's single 1 s RATICK (snapshot_ms) is kept,
so tools/trace_check.py never sees two clocks in one run.
App: dist/ReadAlong.zip rebuilt from this commit. Runner: /Users/zeus/hub/NanoEmu emulator/tools/readalong.py, NANO7_SFX=1,
--qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm (read-only).
uninterrupted/: --shift 2 --read-us 250, smoke prefix then wait 52000 ms. PASS. sfx_check rc=0 (153 completions, 2147328 frames, no gaps);
  trace_check rc=0: A1 timestamped from RATICK, rate 1.000 over 44 x ~1 s intervals, 0 stalls, 0 underruns/starves.
smoke/: readalong-smoke.json. Runner PASS. trace_check rc=0 (A1 RATICK rate 1.000, 0 underruns). sfx_check rc=1 on one
  seek-induced 59 ms empty chain after the pinch-triggered RASEEK; accepted (see smoke/report.txt). Continuity is graded on uninterrupted/.
Host suites on this tree: app test-host 246/0 (64 ctor/64 dtor), core 890/0, host/tests 64 OK, tools 35 OK, mock selftest 257/0.
