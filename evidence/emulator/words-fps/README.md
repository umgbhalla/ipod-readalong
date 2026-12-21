# Word underline: frame rate before and after (NanoEmu gate)

Same fixture (the-lantern-keeper), same tools/gate run (6 fault profiles + 48.7 s
audio capture), graded by tools/trace_check.py from this branch.

| build | app fps (RACAD) | mean frame | worst frame | RAWORD | min lead | underruns |
| --- | --- | --- | --- | --- | --- | --- |
| 5da0867 (main before the underline) | 99.69 (96.29..100.92) | 257 us | 50674 us | - | 641 ms | 0 |
| this branch (underline on, by length) | 99.84 (96.89..100.80) | 296 us | 51227 us | 129 moves, worst 334 us, mean 172 us | 641 ms | 0 |

Both gates PASS (10/10 checks, WAV identical to the reference, 0 PCM differences).
The emulator's CPU timing is approximate (QEMU icount); the numbers compare the
two builds on the same emulator, they are not device milliseconds.

## Mock selftest (step 30, 5b), same playback with the underline off and on

A real drag away from the narration, a real tap that glides back, 3 s of play:

| underline | glide | frames rendered | mean / worst host frame | underline moves |
| --- | --- | --- | --- | --- |
| off | 12 frames in 240 ms = 45.8 fps (worst gap 20 ms) | 52 | 0.579 / 1.365 ms | 0 |
| on | 12 frames in 240 ms = 45.8 fps (worst gap 20 ms) | 54 | 0.569 / 1.126 ms | 11 |

The selftest checks the glide is frame-for-frame identical, at most one extra
rendered frame per underline move, and no higher mean cost per rendered frame.
