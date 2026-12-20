NanoEmu grade of claude/work rebased on main (e3ac07d on 7024032), round 1.
App: dist/ReadAlong.zip as committed in e3ac07d (a fresh device build produced identical zip contents).
Runner: /Users/zeus/hub/NanoEmu emulator/tools/readalong.py (retailos-stable 585303d), NANO7_SFX=1, shift 2, read-us 250.
QEMU: NanoEmu's own build (Dec 17) predates the SFX model: its first smoke run wrote a header-only WAV and RAPOS stayed 0,
so the assert-trace RAPOS step failed. Both graded runs use --qemu from /Users/zeus/hub/NanoEmu-codex (built with NANO7_SFX, read-only use).
smoke/: readalong-smoke.json. PASS. sfx_check rc=1: one 1613-frame (36.6 ms) empty-chain gap at frame 211680, which follows the
  RASEEK to 7488 ms during the pinch/volume steps (interactive run, so not one uninterrupted play interval). trace_check rc=0, 0 underruns/starves.
uninterrupted/: smoke prefix to playback, then wait 52000 ms. PASS. sfx_check --allow-end --min-ms 48000 rc=0: 153 completions,
  2147328 frames = 48692.245 ms, no gaps, 0 dropped bytes. trace_check rc=1 only on the cadence-inferred A1 speed (1.054, median
  RAPOS step 1060 ms; RAPOS has no timestamp, the slow bound is 0.958). 0 stalls, 0 errors, 0 underruns, 0 starves, worst loop 87 ms, min lead 197 ms.
