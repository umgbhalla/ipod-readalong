F7 edge press on NanoEmu during playback (retailos-working-v2 kit, qemu read-only from NanoEmu-codex, NANO7_SFX).

Input: NanoEmu's stock resident has no ReadAlong key mailbox (a first run with ["key","play-pause"] logged
RAKEY 0x2 = claim refused, so no click reached the app). The evidence build therefore adds
-DRA_EDGE_EMU_STRIP (EXTRA_CFLAGS=-DRA_EDGE_EMU_STRIP app/build_nanoapp.sh): the status-strip play/pause
tap runs the same key_feedback() echo the physical click runs on the device (KEY_PLAY/KEY_PAUSE through
ra_ui_key_echo_flags, the same audio-lead rule). That flag is never set in dist/ReadAlong.zip.

Command (trochia run r6414b4, nice -n 10):
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py evidence/emulator/F7/scenario.json --repo <worktree> \
    --app <ReadAlong.zip built with -DRA_EDGE_EMU_STRIP> --qemu <codex qemu> --timeout 420
Runner: PASS (/Users/zeus/hub/NanoEmu/runs/ra-dvtqg9dq).

Scenario: smoke launch prefix (autoopen, Play) -> RAPOS > 0 -> reader_playing.png
  -> pause tap while playing (guest 22.1 s): RAEDGE 0x2 lead 0x4f24 (20260 frames queued, >= 2 blocks: animated)
     pause_a..d.png: contact, hold with the ❚❚ tile in the dent, release; paused_tab.png: the static tab
  -> play tap (24.6 s): RAEDGE 0x101 lead 0 (queue empty at playback start: static tick + ▶ tile, 2 steps) play_a..c.png
  -> pause (30.1 s, lead 0x3d70 = 15728 frames, animated) and play (31.7 s, static) again, 8 s more playback -> RAPOS > 0.

Redraw cost (RAEDGEUS a = LVGL refresh us that drew a new edge step, b = step | px << 8), emulated time:
  pause #1: 10.4 ms (contact + strip/tab change), 22.2 ms (full dent + tile, first tile glyph), 4.4, 2.7, 1.4 ms
  pause #2: 10.8, 7.8, 4.4, 2.7, 1.4 ms   play (static): 13.8 / 15.4 ms (tick + tile + strip), 2.3 ms (hide)
  5 steps per animated press (480 px dent + 468 px tile on show/hide: 3336 px total), 2 per static press.
  Worst partial refresh of the run RADRAW b = 22.2 ms (the swipes run: 20.1 ms).
trace_check.py --require-perf trace.txt: PASS. rate 1.000, 0 stalls, 0 jumps, 0 underruns/starves, RAERR 0,
  worst UI loop 110 ms, min lead 640 ms.
sfx_check.py --allow-end out.wav: rc 0; the only two issues are the "replace" events at guest 22.32 s and
  30.25 s, the two pause fades (same event as the Library stop in evidence/emulator/F4); no gap, no empty.
edge_crops.png: 3x crops of x 0..40, y 55..175 of every shot.
