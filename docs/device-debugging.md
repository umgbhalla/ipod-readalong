# Device debugging: screen captures

The iPod nano 7 only offers USB disk mode, with no live screen over USB. To
see exactly what the panel shows, ReadAlong can save its own framebuffer to
the disk. You copy the files off the iPod with `tools/ipod_shots.py`.
The code is in `ui/ra_shot.c`, with the host glue in `app/readalong.c`
(search for "Screen capture").

## Taking a capture

| Trigger | What it does |
|---|---|
| Hold **Vol+ and Vol-** together for 0.25 s | One capture of the next quiet frame. Each volume change cancels the other, so this works while you read or listen. |
| Hold **two fingers** still anywhere for 1 s | One capture. Once two fingers have been still for 0.2 s, the press belongs to the gesture: no tap, hold or scroll reaches the reader. A pinch moves the fingers, so it never triggers a capture. The gesture is off in the figure viewer, where two fingers zoom. |
| Settings > Diagnostics > **After 3 s** | One capture 3 s later. That gives you time to close Settings and go to the screen you want. |
| Settings > Diagnostics > **Changes 60 s** | Burst: captures every frame that changed for 60 s, up to 40 files. Use it for transitions and artifacts. |

Settings is available from the Reader and the Library. After the
files are written, a dark "Captured" pill (or "Captured N" after a burst)
shows at the bottom for 1 s. The pill is never in an image: it is hidden and
the panel is redrawn before any copy. If the heap is too short, the pill says
"No memory to capture" and nothing is written.

## What is captured, and the rules that protect playback

- **Pixels:** the buffer the resident scans out to the panel (the LVGL display
  user data, `s_fb`). It is copied in the post-render hook, after LVGL,
  `ra_present` blits and slide frames, so the file is the exact frame on
  the glass. The panel is always portrait, 240x432. A landscape reader is
  stored as the panel holds it, and the sidecar records `rotation`.
- **Memory:** one block from the OS heap, taken at the copy and freed when the
  files are written. A burst holds it until the burst ends. It needs XRGB8888
  (414,720 + 6,144 bytes) plus a 128 KB margin in the largest free block.
  Otherwise it falls back to RGB565 (207,360 + 6,144 bytes), and with less
  than that it refuses. Nothing is added to .bss beyond a few hundred bytes,
  so the launch budget check in `app/build_nanoapp.sh` still passes.
- **Audio:** the copy and every file write need either no voice playing or a
  queued lead of at least 400 ms (`RA_SHOT_MIN_LEAD_MS`). Otherwise they wait
  for a later frame.
- **Transitions:** files are never written while a slide is drawing. A
  single capture also waits for a frame without a transition. A burst copies
  transition frames too (one memcpy after the frame is on the panel).
- **Writes:** the .raw file is streamed with `hb_fs_stream_*` in 16 KB
  slices. Each frame writes at least one slice, then more while it has spent
  less than 4 ms (at most 8 slices). The sidecar is one `hb_fs_write` at the
  end. A burst captures the newest changed frame each time the previous one
  is written, so it samples a fast transition rather than storing every
  frame.
- **Trace:** each capture logs `RASHOT` (index, format, mode / lead,
  copy us), `RASHOTW` (index / slices, write ms), `RASHOTQ` (requests),
  `RASHOTG` (gestures), `RASHOTB` (burst end) and `RASHOTX` (failures:
  1 panel, 2 memory, 3 open, 4 write, 5 sidecar, 6 folder full).

## Files: `Data/ReadAlong/shots/`

Captures are numbered `0000`..`9999`. Numbering continues after the
highest number already in the folder.

**`NNNN.raw`**: the pixels with no header, in panel orientation (240 wide,
432 tall), row-major from the top left, little-endian:

- `XRGB8888`: 4 bytes per pixel in the order B, G, R, X (X is 0xFF). The
  stride is 960.
- `RGB565`: one little-endian u16 per pixel (`r5 g6 b5`, red in the high
  bits). The stride is 480.

**`NNNN.txt`**: the sidecar, written last. A `.raw` without its `.txt`
is an incomplete capture (the app closed while writing). It holds
`key=value` lines, then `trace:` and the last 64 lines of the resident's
trace ring, read at the copy:

```
readalong-shot 1
file=0003.raw
index=3
width=240
height=432
format=XRGB8888          # or RGB565
bytes_per_pixel=4
stride=960
byte_order=little
rotation=0               # 270: landscape (Home to the left); 90 the other way
uptime_ms=81234
app_sha=1a2b3c4          # git HEAD at build (+dirty)
mode=single              # or burst, with burst_frame=N
lead_ms=1520             # -1: no voice playing
heap_largest=1638400
copy_us=1830
screen=reader            # library, reader, contents, settings, library-settings, figure
state=playing
book=thinking-in-systems
chapter=3
layout=portrait
theme=auto
theme_shown=light
accent=blue
clock=2026-12-21 18:40:12
heap_free=2412544
write_ms=640
slices=26
trace_lines=64
trace:
12931 RATICK   0001a2b4 00038e1c   # count, tag, value 1, value 2 (hex)
...
```

**Orientation (F13).** Every sidecar also says what the Orientation
setting asked, what the accelerometer reads and what the turn did:

```
orientation=landscape        # settings.cfg: auto | portrait | landscape
orient_vote=0                # the app's sensor vote: 0, 90, 270
accel_mg=-12,-998,40         # x,y,z in milli-g, read at the copy
accel_samples=1834           # votes taken (Auto only, one per frame)
rotate=270 attached=1 result=1 turns=1 refused=0 flush_us_max=5210
```

`attached=0` means the app could not take over the display flush (the SDK
does not draw DIRECT into the panel), `result` is the last turn: 1 shown,
2 no memory for the 414,720-byte canvas (the reader stays portrait and asks
again in 2 s), 3 bad angle. The trace has one `RAORIENT` line per launch,
Settings choice, vote change, commit and turn, and one every 2 s while Auto
reads the sensor: `a = event << 24 | setting << 20 | layout << 16 |
value`, `b = x mg << 16 | y mg` (ui/ra_orient.h lists the events).

The app finds the resident's ring once. It logs a `RASHOTMK` marker, then
looks for the `HBTR` ring whose newest entry is that marker. It searches
outward from `hb_shared` first, because that is a static of the same
resident image, a few KB from the ring. Only then does it scan all of SDRAM,
at word alignment. The search runs once per session.

## Copying them to the Mac: `tools/ipod_shots.py`

Put the iPod in disk mode so that it mounts at `/Volumes/IPOD`, then run:

```sh
tools/ipod_shots.py                              # -> ./ipod-shots/<date-time>/
tools/ipod_shots.py --out ~/Desktop/shots --clear
tools/ipod_shots.py --source some/copied/shots --out /tmp/shots
tools/ipod_shots.py --panel                      # do not turn landscape captures upright
```

Each run writes the following into the output folder:

- `raw/`: verified copies of the device files (SHA-256 compared).
- `NNNN.png`: each capture, decoded and turned upright by its rotation.
- `grid.png`: a numbered contact sheet (24 per sheet; then `grid-2.png`,
  and so on), captioned with the mode, screen, state, theme, accent, format,
  app sha and clock.
- `index.txt`: one line per capture.

`--clear` deletes from the device only the captures whose copies were
verified byte for byte. Incomplete captures stay on the device. The exit
status is 1 when a capture could not be copied or decoded. The tool needs
Pillow.

## Verification

- `make -C mock selftest` runs `mock/build/test-shots`. On a direct
  XRGB8888 surface it checks the following:
  - The Settings Diagnostics row calls the hook.
  - "After 3 s" waits 3 s.
  - The copy waits for lead and for a transition, and no slice is written
    under a transition or a short lead.
  - The .raw file equals the frame byte for byte.
  - The sidecar fields are present.
  - The pill is drawn but is not in the next capture.
  - The heap fallback to RGB565 converts every pixel, and a short heap is
    refused.
  - A burst through transition frames stops at 40, and a short burst stops
    when its time runs out.
  - The Vol+/Vol- and two-finger gestures work, including pinch and
    early-release cases.
  - Numbering continues across sessions, and rotation is recorded.

  It leaves its files in `mock/build/sandbox/shots`, together with
  `ref-0000.ppm`, the frame for capture 0.
- `python3 -m unittest discover -s host/tests` includes
  `test_ipod_shots.py`. It covers decoding of both formats, both
  rotations, incomplete and truncated files, the grid, and the verified
  clear.
- NanoEmu with the device heap (`--heap-largest 2097152`, RC6 runtime): a
  scenario that plays a book, holds two fingers (a `pinch` step that does
  not move), and does it again paused. The files are read out of the guest's
  `retail-disk.raw` and decoded with the tool. Results:
  - The paused capture equals the emulator's own LCD frame (`shot` step)
    pixel for pixel.
  - The capture taken while playing differs from the LCD 0.3 s later only
    in the "time left" text.
  - The sidecars hold a lead of 672 ms while playing, 64 trace lines, and
    no bookmark toast (the hold never reaches the reader).
  - Under emulator timing the copy took about 12 ms and the write about
    0.4 s (26 slices).
  - `tools/trace_check.py --min-lead-ms 400` passes: 0 underruns, 0
    starves, a minimum lead of 640 ms.

  A second scenario covers Settings > Diagnostics (After 3 s, then Changes
  60 s through the panel closing and a scroll). Its burst captures were all
  taken with a lead of 400 ms or more. In the emulator, a burst wrote about
  one capture per second.

The volume pair cannot be scripted in NanoEmu, because its key steps press
one button at a time. On the device it reads the GPIO directly
(`hb_button_pressed`).
