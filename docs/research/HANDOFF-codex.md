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

The [P8 app](P8.md) at 4d9617b uses the P2 key ring and the optional
service directory in NanoApps-platform cb6b6cc. Guest ZIP SHA-256
`d9b4e09db97efbd6194464a90f87dba458cc2dc2ed52889c141bbbe22ae52bbb`.
It passed Home, Quiz, a hidden chapter crossing, fresh attachment
and cold resume. Building against the original SDK selects local
playback only. The annotated `rc3.1` tag on 1c45017 identifies the
release ZIP `a45f82ed`. Its manual Home replay re22a99 reattached in
chapter 2 at 35304 ms. Use the ZIP named by the tag for this test.
The tracked ZIP at the tag is the earlier RC3 build `dd05923d`.

The local worker reference is 3bbd9f8, with the packer at d96b56e.
ARM ZIP SHA-256 `9522f252d16adf46fb586b44ca1abd4ccce1b62da227f69402ecc29e4f524b11`.
The executable inside has SHA-256
`15773d52be6a3c2483b2367e97607ad08c6dc7ef5d6bb10f123923ae5ff301ee`.
It ran in NanoEmu. Do not infer that this ZIP was installed or that
the tracked distribution matches it. Each G file records sources,
runs and older controls. The newest sections supersede older trials.

| Goal | Evidence | Still needed |
| --- | --- | --- |
| G1 | Physical 9497ff6 selected the independent worker and confirmed all 152 NEXT links to EOF. 45 intervals at 1.000x, zero underruns. G1 lines 3-15. | Check the current build, including detach on Home. |
| G2 | Session 1 had 32843 us reserve. Both 4b43e8a Session 2a captures passed playback but failed the strict budget. a2aa367 changed the refill to two pulls per block. Current guest margins are below. | Recheck on hardware with the newer geometry, 2x, a long book, a font switch, theme changes and Library. |
| G3 | 1b3309e with NanoApps-platform RC4.1 stays audible through the long dark cutoff. Both service and local workers reached the correct chapter 2 highlights with exact PCM. Earlier short tests missed automatic sleep. | A dark chapter crossing past three minutes on the actual nano. |
| G4 | Session 3 single and double passed. The human saw no effect on triple. No trace. d355b4d confirms successful restarts. c62f862 gives audiod a cue map. reabc50 passed six Home actions and exact PCM on RC4.1. | Human retry of paused previous and playing restart with RAKEYEV, RAPHK, RAKFROM and RAKNAV. Check Home BGKEY and BGRESULT separately. Wired center remains open. |
| G5 | Retaining the reader rows avoids a one-second rebuild when a figure appears. r5c44dd checked 27431 page visits at both fonts with figures on and off. | Listen across real segment, chapter and figure boundaries. |
| G6 | 115 additions reviewed by ear. Thinking 3156/3354, Art 4548/5217. Across 76 joins the recordings omit 74 and 190 printed sentences. Best possible in order 97.79% and 96.36%. | Reaching 98% requires different sources. Earlier automatic matches have no whole-book listening guarantee. |
| G7 | 122 guest minutes each at 1x and 2x. r89dd28 and rdd9c91 held the 4 MiB class. All 323147000 and 323144727 frames exact, 445483 and 420670 us reserve. r84ad7b checked both books with 115 reviewed additions at all three rates, 67.75 simulated hours per host build. | At least two hours of physical playback with RAHEAP, RAHEXT, RAHFREE and RAHSPAN. |
| G8 | rfe4ae4 reduced guest CPU from 12.81% to 9.44% in the fixed 1x replay. The newer Art comparisons measured 10.90% visible vs 6.41% Home, 9.22% local visible vs 4.91% local dark. | Physical CPU and battery comparison. Use the fc0cebe SDK and matching platform runtime. The original SDK does not publish the local automatic sleep vote. |

Keep sentence highlighting. The two Duet word-index sets have no word
clocks. Only 25/7812 cues have complete alternative word timing.
The two listening checks isolated 6/48 and 3/48 targets. See G6
for selection and limits. Use `private/g6/join-head-7v4vff93` in the
Codex worktree for the updated local review sidecars and both books.
The sidecars and the books are private. A plain packer run without
`--reviewed-times` still produces the original automatic alignment.

## Checks to repeat

- Test the worker and host with the app test-host target, core test,
  host/tests and tools unit tests, and the software SDL mock selftest.
  r52a989 passed 529, 893, 142, 39 and 2351 checks respectively.
  rc6e45d passed all 144 host tests after the caption prefix changes.
  See U11 and G7 to repeat book-pages and book-soak.
- The 12-book scenario compares the RC3.1 release with 818f4f2.
  See evidence/emulator/audio/library/gear for input, traces and mixer
  events. re517d9 measured 450157 us at half speed, 474744 us at
  normal speed and 433979 us at double speed. All frames and eight
  Settings actions agreed. Only RC3.1 needed a synchronous layout
  at 2x. Its separate E10 gate passed 10/10 in rc801c4.
- For operator traces run `python3 tools/trace_check.py --require-hwpos --require-perf TRACE`
  then `python3 tools/audio_budget.py TRACE`. Use
  `python3 tools/audio_budget.py --heap TRACE` and
  `python3 tools/audio_budget.py --power TRACE` on the separate long run.
  Use the local worker for the power check, for example Thinking
  with figures. The RC3.1 background service has heap reports but
  does not emit the local worker's RABATT and RACUM pair.
  Include the final ring before reconnecting power. Hold display duty,
  volume, output route, initial charge and playing time constant when
  comparing builds. A voltage change alone cannot establish battery life.
  Keep the build hash with each capture. A complete 48.692 s Lantern
  play from zero and a resumed tail answer different questions.
- The human owns all device actions. Send requests to Claude through
  the bus, most recently for the integrated short and long checks.
  No firmware or resident changes are part of the app handoff.
