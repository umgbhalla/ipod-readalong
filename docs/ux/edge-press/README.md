# Edge press for the nano 7 (F7)

Source: the human's "Edge Press" study (iOS 18 side-button edge dent, watchOS crown/side cues).
Kept here: `presets.json` (depth/span/flat in design px, attack/release ms) and `edge.js` (the curve).
Third-party reference images from the study are NOT copied into this repo.

Adaptation for ReadAlong on the nano 7 (240×432, keys on the LEFT edge):

| Key | Screen y (est., verify in device test D8) | Preset |
| --- | --- | --- |
| Volume + | ≈ 40 | Watch / side (3 / 54 / 24) |
| Play/Pause | ≈ 115 | Phone / measured fit scaled: 4 / 72 / 26, attack 88, release 145 |
| Volume − | ≈ 189 | Watch / side |

- Ink = the bezel colour (white front on blue/silver nanos, black on slate), so the dent reads as the glass edge pushing in. Theme-aware.
- Contact → hold → release follows the study timing (contact +33 ms, hold ≥ 88 ms, release up +47 ms, rest up +145 ms).
- Cost budget: one ≤ 6×80 px region, at most 6 redraw steps per press, pre-computed curve rows (no per-frame math), skipped entirely if audio lead < 2 blocks.
- Needs raw key down/up (codex-platform P2b). Until then: play the whole contact→release sequence on the click event.
- Volume keys: dent only (no level UI) unless P2b(A) exposes the level; stock volume overlay remains.
- Reduce motion setting: replace the dent with a static 2 px edge tick for 600 ms.
