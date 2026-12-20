F8 Vibes Mono on NanoEmu (retailos-working-v2 kit, qemu read-only from NanoEmu-codex, NANO7_SFX), app
dist/ReadAlong.zip built from this commit (rebased on main e687e5b; the run used sha256 7ec01089...).
Command (trochia run r292f7f, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py evidence/emulator/F8/scenario.json --repo <worktree> \
    --app dist/ReadAlong.zip --qemu /Users/zeus/hub/NanoEmu-codex/emulator/vendor/qemu-9.1.2/build/qemu-system-arm --timeout 420
Runner: PASS (/Users/zeus/hub/NanoEmu/runs/ra-oru9er3i).

Scenario: smoke launch prefix (autoopen plays the book, no settings.cfg)
  -> assert RAFAM 0x0 0x11 (family Vibes Mono, body line height 17) -> reader_light.png (Vibes Mono 14, "Ch1·1/3")
  -> Contents -> contents_light.png -> Back -> "< Library" (RALIBX) -> library_light.png (Vibes Bold 20 header and hero)
  -> "Dark" (RATHEME 0x101) -> library_dark.png -> hero cover -> reader_dark.png -> Contents -> contents_dark.png -> Back
  -> gear -> settings_dark.png (Theme | Font share the first line) -> Font "Inter" at (201,90)
  -> assert RAFAM 0x101 (live switch from Settings) -> settings_inter_dark.png -> Back -> reader_inter_dark.png
     (Inter 16, repaginated, "Ch 1 · p/n") -> gear -> Font "Vibes" (RAFAM 0x100) -> Light -> Back -> reader_vibes_light.png.
RAFAM a = family | 0x100 on a Settings switch, b = launch: body line height / switch: settings.cfg bytes written
  (0x16 = "theme=dark\nfont=inter\n"). The hidden Library takes the family on its next show.
The ▶ ❚❚ ‹ and gear glyphs come from Inter through the LVGL fallback chain (no boxes in any shot).

trace_check.py --require-perf trace.txt: rc=0 PASS. 0 stalls, 0 underruns/starves, RAPERF worst tick 10.5 ms,
  min lead 602 ms; worst loop 319 ms (and 278 ms for the switch back) is the font switch tap (one tree walk + one pagination + page rebuild while
  narrating; the audio lead covered it, no underrun).
Emulator gate (tools/gate, trochia run r0f7c26) on the same zip: PASS (slow-jittery-fat, sleep-mid-load, low-heap,
  tap-storm, pinch-storm, home-mid-play, wav, trace_check, pcm_order, eof).
