F1 book fonts on NanoEmu (retailos-stable, kit retailos-working-v2), app dist/ReadAlong.zip built from this commit.
Package: the Lantern fixture with typographic sentences and titles, staged by
  python3 evidence/emulator/F1/stage_typography.py <dir>
  (em/en dashes, curly quotes, apostrophe, ellipsis, multiply, plus-minus, degree, e-acute, o-umlaut; cue IDs
  recomputed, 9/10 narrated, validate: 11 non-ASCII codepoints, 0 uncovered).
Command (trochia run claude-f1-emu, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py scenario.json --repo <worktree> --app dist/ReadAlong.zip \
    --package <staged dir> --qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm --timeout 420
Runner: PASS (all steps + FAT readback).
Scenario: smoke launch prefix (autoopen plays the book) -> assert RAFONT 0x3f 0x8014 (em dash, right quote, left double
  quote, ellipsis, multiply, e-acute all covered; body line height 20; 128 codepoints) -> assert RAPOS > 0 ->
  reader_p1.png (em dashes, curly quotes, apostrophe, ellipsis; highlight while playing) -> Next -> reader_p2.png
  (en dash, 2 x 3, +-5 deg, Cafe Soder) -> Contents -> contents.png ("Dusk -- "The Point"" chapter title) -> Back ->
  "< Library" -> assert RALIBX -> library.png (title "The Keeper's Lantern" with U+2019, cover and SemiBold hero title).
No placeholder boxes anywhere.
The first run showed '?' for the titles: the runner rewrites manifest.json with ASCII \uXXXX escapes and the device
JSON reader turned every non-ASCII escape into '?'. app/readalong.c j_string now decodes \uXXXX and surrogate pairs to
UTF-8 (packers write raw UTF-8, so real packages were not affected). The shots here are from the second run.
trace_check.py --require-perf trace.txt: rc=0 PASS. RATICK rate 1.000, 0 stalls, 0 underruns/starves, RAPERF worst loop
  47 ms, worst tick 35.5 ms, min lead 202 ms (F4 run on the old fonts: 58 ms / 37.7 ms / 204 ms).
sfx_check.py out.wav --allow-end: rc=1 with one issue, a 'replace' at guest 27.03 s: the intended stop when
  "< Library" (tapped at 26.81 s) closes the book. The play interval before it has no gap.
