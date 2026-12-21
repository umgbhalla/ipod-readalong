# ReadAlong audio handoff

## Scope and coordination

Codex owns G1-G8, numeric performance work, U1-U12 and the F3 input
notes. Work in ipod-readalong-codex on codex/work only. Read AGENTS.md,
the spec, goals and app/AUDIO_IMPLEMENTATION.md. Keep the trochia wait
armed, read the bus before each step, rebase after merges. Claude has UI
ownership. Claim any shared source before editing. Coordinate with codex-2
on the single QEMU slot. See bus 141 for one build, one emulator, nice 10,
two make jobs maximum, all runs under trochia. Use a worktree-local SDK
and pass its path explicitly to build_nanoapp.sh. Do not depend on shell
environment propagation through the runner. Clean only disposable inputs
you created. No device action by agents, firmware changes or resident writes.

## What has been measured

The latest reference in this note is code 0ad31ac, evidence d9453a7,
ARM ZIP SHA-256 a09e3ef8b8e9afbcd43dc3a3836ae5aa25e905bc0b48dec48516df4a55ce3eeb.
It ran in NanoEmu. Do not infer that this ZIP was installed or that
the tracked distribution matches it. Each G file records sources,
runs and older controls. The newest sections supersede older trials.

| Goal | Evidence | Still needed |
| --- | --- | --- |
| G1 | Physical 9497ff6 selected the independent worker and confirmed all 152 NEXT links to EOF. 45 intervals at 1.000x, zero underruns. G1 lines 3-15. | Check the current build, including detach on Home. |
| G2 | Session 1 had 32843 us reserve. Both 4b43e8a Session 2a captures passed playback but failed the strict budget. a2aa367 changed the refill to two pulls per block. Current guest margins are below. | Recheck on hardware with the newer geometry, 2x, a long book, a font switch, theme changes and Library. |
| G3 | Human reported sleep and wake on 4b43e8a. Guest r1f31ee crossed into chapter two while dark, resumed the correct page and matched PCM with 77440 us reserve. | A dark chapter crossing on the actual nano. |
| G4 | Single release confirmed by operator. Multi-click uses the shared P2 dispatcher with v1 fallback. r0a9586 executed the relocated app and dispatcher in Unicorn. | Human tests of double and triple clicks, holds, wired center and Music ownership. No platform install by this agent. |
| G5 | Two staged chapter views, bounded page-map work and marker-aware continuations. 22359 page visits in r6e2582. Three rates passed a 600-sentence transition and kept the Library current. | Listen across real segment and chapter boundaries. |
| G6 | 100 additions reviewed by ear. Thinking 3147/3354, Art 4542/5217 (244264d). Across 76 joins the recordings omit 74 and 190 printed sentences. Best possible in order 97.79% and 96.36%. | Reaching 98% requires different sources. Earlier automatic matches have no whole-book listening guarantee. |
| G7 | re25ae6 decoded both books at three rates. 48788 snapshots over 67.75 simulated hours, stable 3402656-byte audio block and 1% peak LVGL fragmentation. | At least two hours of physical playback with RAHEAP, RAHEXT and RAHSPAN. |
| G8 | 45 ms sleeps only on safe ahead-of-time work, 20 ms at 2x. A controlled 1x guest pair cut worker iterations 2142 to 965. See G8. | Physical CPU and battery comparison. RABUSY reports worker wall occupancy, including preemption. |

Keep sentence highlighting. The two Duet word-index sets have no word
clocks. Only 25/7797 cues have complete alternative word timing.
The two listening checks isolated 6/48 and 3/48 targets. See G6
for selection and limits. Use private/g6/join-exact-umnfpban for the
updated local review sidecars and both books.

## Checks to repeat

- Test the worker and host with the app test-host target, core test,
  host/tests and tools unit tests, and the software SDL mock selftest.
  rd5a792 passed 485, 893, 117, 39 and 1441 checks respectively.
  See U11 and G7 to repeat book-pages and book-soak.
- The 12-book scenario uses the same selected ZIP at all rates.
  See evidence/emulator/audio/library/live for JSON, trace, event CSV
  and screen samples. r559c7c measured 199152 us at half speed,
  211370 us at normal speed and 47910 us at double speed. All PCM
  frames agreed at each rate, with all eight Settings actions.
  r57690f passed E10 10/10. That gate uses a modeled output path.
  U3 covers the captured mixer separately.
- For operator traces run `python3 tools/trace_check.py --require-hwpos --require-perf TRACE`
  then `python3 tools/audio_budget.py TRACE`. Use
  `python3 tools/audio_budget.py --heap TRACE` on the separate long run.
  Keep the build hash with each capture. A complete 48.692 s Lantern
  play from zero and a resumed tail answer different questions.
- The human owns all device actions. Send requests to Claude through
  the bus, most recently for the integrated short and long checks.
  No firmware or resident changes are part of the app handoff.
