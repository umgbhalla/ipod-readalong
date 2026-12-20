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

## Reproducible checkpoints

| Area | Evidence and next check |
| --- | --- |
| G1 | ad72a95 worker and VFP. RATHREAD 1 selects the task. UI pumps on fallback only. Worker return, detach and voice release are distinct. G1, U8. |
| G2 | 9acad19 budget grader. 7f5be00 restores two blocks under the 12 ms extra-slice limit. Read G2 before changing the threshold. Rejected read-only delay trial had 737 empty frames. |
| G3 | E2 black panel and moving highlight after wake. UI callbacks still ran. Test again across a chapter change, then ask for physical proof. |
| G4 | 7024032 consumes one mailbox sequence per release. The guest reports RAKEY 2, no hook. Hardware dispatch and wired remote need human tests. U2, U12. |
| G5 | e0358ca stages text, cues and pagination. G5 shows chapter and MP3 boundaries. E14 r2c2e9c and rf1f376 used a 694-segment book and eight seek targets. |
| G6 | See G6. Raw offsets failed listening. Finish the reviewed timing path. Do not count borrowed neighbouring cues, silence, or a smaller denominator. |
| G7 | 7064137 stops descriptor helper leaks. rdc6934 exercised 7200025 ms on a host first-fit heap. The physical heap gate remains open. |
| G8 | d755448 uses the direct 44100 Hz mono path. U3 and G8 have real ARM instruction counts. NanoEmu needs at least 2cdf4c5 and the stricter storage check 758a680. |

Read evidence/emulator/audio/mono.txt and mono.csv for the clean guest
capture. The ARM package SHA-256 starts c3c5e1189dba. E10 r2e4687 passed
10/10. All 2147328 stereo frames matched, 152 NEXT links verified. The
minimum post-tick lead was 612 ms. A four-peak reserve left 174408 us.
Uninterrupted speed was 1.000. Test script inputs for this checkout are
the segmented Lantern fixture, 250 us assisted reads and shift 2.

## Open work

1. Investigate scheduler peaks. The integrated worker lowered the old
   348 ms foreground peak to 100 ms in the clean mono run. An injected
   413269 us FAT fault plus screen-off still stretched the interval to
   468 ms. The link minimum fell to 66031 us without a gap. Repeated
   peak intervals exceed a three-block queue. Measure occupancy, link
   headroom, complete PCM and fault reactions for each change.
2. Investigate the reported 46 ms gap on seek separately from uninterrupted
   playback. Time target acquisition, synthesis, voice handoff and release.
   Check the real CSV, including replace events. Do not infer the cause
   from RASEG alone. Keep old data alive until a successful handoff.
3. Regrade against Claude's UI changes after merging. Keep the frame
   callback free of decode. Compare wake counts and CPU before lowering
   poll frequency. A raw RABUSY percentage excludes the mixer.
4. G6 draft in the codex worktree stash named "codex G6 reviewed timing
   workflow". Local evidence under private/g6. Check the stash name before
   restoring just its own paths. Original books are read-only.
5. Human device session requested on the bus, most recently 574. Collect
   current trace before ring wrap, then a separate long-run heap snapshot.
   Grade the short run with trace_check --require-hwpos --require-perf and
   audio_budget.py. Grade the long one with audio_budget.py --heap.
   Playback, buttons, panel and battery on the real nano are unverified.

Host checks include core test, app test-host, host Python and tools Python,
and the software SDL mock selftest. For the ARM candidate require the
Thumb-FP gate, the event CSV, trace grade and pcm_check --mono from zero
to EOF. E1 consumes descriptors in a model. The U3 probe separately runs
the captured mixer. Neither is a hardware listening test.
