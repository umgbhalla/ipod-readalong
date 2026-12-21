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

- Ink = the bezel colour (= accent_fill, the slate of the tile, in both themes): an ink crescent over the paper read as a rendering tear. The tile is accent_fill with an on_accent icon; the paused notch (6 x 40, no icon) is accent (accent_fill is 2.14:1 on the dark paper, under the 3:1 floor for a graphic; accent is 5.9:1 light, 8.2:1 dark): a mark pointing at the physical key, not an on-screen button, since taps there turn the page (polish spec 12).
- Contact → hold → release follows the study timing (contact +33 ms, hold ≥ 88 ms, release up +47 ms, rest up +145 ms).
- Cost budget: one ≤ 14×96 px region, at most 6 redraw steps per press, pre-computed curve rows (no per-frame math), skipped entirely if audio lead < 2 blocks.
- Needs raw key down/up (codex-platform P2b). Until then: play the whole contact→release sequence on the click event.
- Volume keys: dent only (no level UI) unless P2b(A) exposes the level; stock volume overlay remains.
- "Play key feedback: Still" setting: replace the dent with a static 3 px edge tick for 600 ms.

## Implementation (F7)

- `ui/ra_edge.h` / `ui/ra_edge.c`: the presets (all 12 px deep, 96 px tall, 32 px wide curve; Play/Pause 88/145 ms;
  volume 75/130 ms), the key centres (`RA_EDGE_Y_VOLUP/PLAY/VOLDOWN` = 40/115/189, the one place they live) and the
  curve of `edge.js`, precomputed once at create into one shared set of 14x96 A8 frames (50 %, 100 %, 60 %, 25 %
  depth and the static tick, about 6.7 KB), drawn as an image recoloured with `ra_theme()->bezel` (= accent_fill).
- Sequence per click: contact 50 % (t 0) -> full depth + glyph tile (t attack/2) -> tile off, 60 % (+600 ms) -> 25 %
  (+release/2) -> gone (+release). 5 redraw steps of the 14x96 region; the 20x32 tile (16 px icon) adds its show/hide. A
  static press (Reduce motion, or audio lead < 2 blocks = 14112 frames) is 2 steps: tick + tile, then nothing.
  A Play press from pause always finds the queue empty, so it is static by design: playback start is when the
  refill needs the CPU most.
- Paused tab: 6x40 px accent_fill at the Play/Pause key, one hidden-flag write on the play-state change.
- Calibration: `key_y_volup=`, `key_y_play=`, `key_y_voldown=` in `state/settings.cfg` (0..431; kept by every
  later settings write; anything else falls back to the defaults). Reduce motion: `motion=reduce`, Settings row
  "Play key feedback: Animated / Still" (was "Key press at screen edge: Animated / Simple", and before that "Side-button feedback").
- Input: the existing Play/Pause mailbox click (`key_feedback` in `app/readalong.c`). Building with
  `-DRA_EDGE_RAW_KEYS` and the platform `sdk/hb_key_edges.h` on the include path adds the raw down/up adapter
  (dent follows the finger, the click adds the tile); off by default.
- Traces (tags are at most 8 characters): `RAEDGE action|flags<<8|reduce<<9 lead_frames` per echo, `RAEDGEUS cost_us steps|px<<8` for each LVGL
  refresh that drew a new step, `RAEDGRAW code seq` (raw adapter only).
- Evidence: mock goldens `mock/evidence/48_*..58_*` (each frame, light and dark), `evidence/mock/edge-press-sheet.png`
  (4x crops), NanoEmu run `evidence/emulator/F7`.
