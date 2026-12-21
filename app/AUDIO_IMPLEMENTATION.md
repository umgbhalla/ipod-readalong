# ReadAlong on-device audio engine

`app/ra_audio.c` + `app/ra_tempo.c` + `app/ra_audio_out.c` + `app/minimp3_impl.c` +
`third_party/minimp3.h` play the package's CBR MP3 segment stream on the iPod
nano 7 (RetailOS 1.1.2, 39A10023) through the OS SFX voice engine:

```
<book_root>/audio/seg/sNNNN.mp3   (CBR 22050 Hz mono, 48 kbps, ~200 KB)
        │  start/seek: read the target segment into a 256 KB OS-heap buffer
        │  playing:    prefetch the NEXT segment into a 2nd buffer, ≤8 KB per tick
        ▼
minimp3 (in-app decode, MP3-only, no SIMD)  ->  mono int16 PCM
        │  two consecutive mono samples at 44100 Hz per input frame
        ▼
RetailOS SFX voice chain: 3 × 7056-frame LPCM descriptors + 1 quiet block
(descriptor+0x54 NEXT chain, mechanics adapted from entrain's
 hardware-proven platform/audio_device.c)
```

`app/minimp3_impl.c` defines `MINIMP3_IMPLEMENTATION`, `MINIMP3_ONLY_MP3`,
`MINIMP3_NO_SIMD` and includes `minimp3.h`; `ra_audio.c` includes the header in
declaration mode. The header's only local change is the `static` scratch
buffer in `mp3dec_decode_frame`.

## Background playback and ownership

The foreground application routes audio through `ra_background.c`.
Build with the P8 SDK for background narration. A runtime with the
matching directory can own one 1x MP3 recording without figure tables.
It needs the original recording SHA-256 and a stable book ID. Home
leaves audiod running and releases the reader's key claim. A subsequent
launch opens the chapter at the live mixer time. A cold launch with a
matching checkpoint stays held. The UI writes checkpoints only while
it exists. The sleep timer also needs the foreground UI.

Without the service, or for figure books and other rates, the local
worker described below owns playback. A speed change on a P8 stream
requires pausing first. Selecting a different speed while held moves
the stream to the local worker at that time. Reopen the book at 1x to
use the service again. See [the P8 replay](../docs/research/P8.md)
for the tested versions, compatibility limits and failure controls.

With an SDK that defines `HB_BG_MAX_CUES`, a new service playback
session copies the book's text cue times once before starting audio.
After Home, the platform can navigate these occurrences with the
same next, previous and restart rules. The copy belongs to audiod.
It is kept on live reattachment. See [G4](../docs/research/G4.md).

Starting with 6f4ee5b, ReadAlong can sample the cached battery value
while attached to P8. The first playing position save starts a new
interval. Further saves sample after at least 30 s and on a transition
to a held or ended position. A new attachment or resumed playback
starts over. The app adds no timer and takes no readings after Home.
The RC3.1 release predates these two tags.

Use `python3 tools/audio_budget.py --power TRACE` to read the latest
interval. For P8 this gives the time between foreground readings.
The local worker separately reports active playback time and its own
occupancy. Only the local path supplies cumulative worker counters.
Read [G8](../docs/research/G8.md) before comparing recordings.

## Local thread ownership

When the SDK and runtime advertise `HB_SERVICE_AUDIO_POWER`, local
playback refreshes the automatic-sleep vote under the decoder gate.
Pause, end and unload release it. A platform worker owns an independent
vote when the app is away. This leaves display power under OS control.
Build with the matching RC4.1 platform SDK or newer. An older runtime
can still suspend a playing reader after the screen goes dark.
See [G8](../docs/research/G8.md) for the paired captures.

The local backend uses `ra_refill.h`. It starts one joinable RetailOS
task with a 64 KiB stack after checking the firmware signatures and heap.
That task calls `ra_audio_tick` independently of LVGL. A failed spawn
selects the foreground pump and records RATHREAD 0. The UI can still use
the player, but foreground pumping depends on timely frames.

A single gate serializes the decoder, its file object and the queue.
Controls wait for a tick to finish. A UI poll skips a busy engine and
retries on the next frame. Only a fresh position gets a RATICK timestamp.
The worker uses a separate clock accumulator and defers trace writes.
After each playing tick it sleeps 20 ms. It can sleep 45 ms at 0.5x or 1x
when standard mono playback has 640 ms of confirmed audio and prefetch
has finished or there is no further segment. It sleeps 50 ms when idle. A busy gate
retries after 10 ms. These delays never determine playback position.
On unload the app requests exit and waits for the OS return flag before
detaching the task. A late exit or a held PCM slot returns busy so the
resident can retry. See [G1](../docs/research/G1.md) and
[U8](../docs/research/U8.md).

On 39A10023 the build also includes an ARM-state VFPv3-D16 decoder.
Before each synthesis the caller checks the lazy handler and attaches
the current task through the SDK. A failed check uses the Thumb software
decoder. `RA_ARM_VFP=0` omits the ARM variant. See
[G8](../docs/research/G8.md) for the instruction and PCM comparison.

## Public API (`app/ra_audio.h`)

`ra_stream_info_t` mirrors the manifest `audio.files[].stream` block.
`ra_audio_state_t` carries `{audio_ok, playing, paused, ended, pos_ms,
duration_ms, speed_pct}`.

| Call | Behaviour |
|---|---|
| `ra_audio_open(book_root, info)` | Validate metadata, allocate the 262144-byte segment buffer from the OS heap (`hb_os_alloc`, guarded by `hb_os_heap_largest() >= bytes + 128 KiB`), check segment 0 exists. Returns 1 / 0 (`audio_ok`). Requires `format=="mp3-cbr-segments"`, `codec=="mp3"`, `sample_rate` 8000–48000, `frame_samples` 1–1152, `frames_per_segment` 16–1e6, `preroll_frames` 4–64, `total_frames>=1`, `segment_count>=1`. |
| `ra_audio_close()` | Silence, detach pull, free segment buffer, ask output layer to free the PCM blocks (deferred until no OS voice holds them). |
| `ra_audio_start_at(ms)` | Clamp `ms` to `[0, duration_ms]`. Seek to the first source frame at or after the cue, `ceil(ms*rate/1000)`. A resume at the held position keeps its exact sample. At the end, set `ended=1`. Return 0 on decode or heap error with audio silent and position held at the target. |
| `ra_audio_set_speed(percent)` | Accept 50, 100 or 200 for the standard 22050 Hz mono stream. Other formats support 100 only. Return 0 on failure and keep the previous selection. The UI calls the serialized `ra_refill_set_speed` wrapper. |
| `ra_audio_pause()` | If playing: capture the real current position, fade/silence, drop queue, hold position in the paused state and arm the quiet loop (voice chain stays alive). Returns 1. |
| `ra_audio_seek(ms)` | If playing: fade, decoder-seek to `ms`, continue playing. If paused/held/ended: only update the held position (`pos_ms == ms`). Returns 1, or 0 if a playing seek failed (audio stopped, position held at target). |
| `ra_audio_stop()` | If playing: capture position, fade/silence, release the voice chain and go idle (`paused=1, ended=0`, position held). |
| `ra_audio_tick()` | The worker pumps output chain/decoder, handles end-of-stream and starve recovery. Safe to call when closed (finishes deferred buffer frees). |
| `ra_audio_get_state(out)` | Authoritative snapshot; never extrapolates from wall clock. |

State notes: `paused=1` means "held at `pos_ms`" — it is true after
`ra_audio_pause()`, after `ra_audio_stop()`, after a held `ra_audio_seek()`,
and right after `ra_audio_open()` (held at 0). `ended=1` means the source
drained and every produced block finished playing; `pos_ms` is then the last
consumed frame converted to ms — normally `duration_ms`, or less if a segment
was missing/truncated.

## Stream units and segment / seek mapping (verified on host)

`tools/stream_prep.py` metadata units:

- `frame_samples` = 576 PCM samples per MP3 frame (mono).
- `total_frames`, `frames_per_segment`, `preroll_frames` count **MP3 frames**.
- `duration_ms = round(total_frames * frame_samples * 1000 / sample_rate)`.

The player's seek/position timeline is in **PCM sample frames**
(`total_pcm = total_frames * frame_samples`, 64-bit), converted with
`frame * 1000 / sample_rate` in 64-bit arithmetic. `target_pcm = ms*rate/1000`
splits into `mp3_frame = target_pcm / frame_samples`, segment
`seg = mp3_frame / frames_per_segment`, real local MP3 frame
`local = mp3_frame % frames_per_segment`, and an intra-frame offset
`intra = target_pcm % frame_samples`.

Verified decode facts (host test decoding `stream_prep.py` output with
`third_party/minimp3.h`, compared sample-for-sample with ffmpeg and with a
continuous minimp3 decode of the whole MP3):

- **Segment 0**: a fresh `mp3dec_init` decodes every frame with `samples > 0`;
  output MP3 frame `i` is stream MP3 frame `i`.
- **Segment `k > 0`**: the file begins with `P = preroll_frames` copied frames
  (`P = 4` default), then its own frames. With a fresh `mp3dec_init`, minimp3
  consumes the **first 2 file frames returning `samples == 0`** (bit-reservoir
  priming); the next files frames produce PCM, and the **real content starts at
  file frame `P`**. So to start output at real local frame `L`, all PCM from
  file frames before `P + L` is decoded and discarded — `(P - 2 + L) *
  frame_samples` output samples (plus `intra` inside the target frame) — and
  the target frame is then decoded and positioned at `intra`.
- **Crossing `k → k+1`** during playback: load segment `k+1`, `mp3dec_init`,
  decode/discard every file frame before the real content (file frames
  `0..P-1`: two no-PCM lead frames + `(P - 2)` PCM preroll frames =
  `(P - 2) * frame_samples` discarded samples), then emit real local frame 0.
  Total emitted PCM frames across all segments then equals
  `total_frames * frame_samples` exactly (no 2-frame loss per segment).
- **`preroll_frames >= 4` is required** and validated in `ra_audio_open`. Host
  tests showed `P = 4` is bit-exact against a continuous decode, while `P = 2`
  or `P = 3` leave the first 1–2 real frames of every segment `k > 0`
  unprimed/corrupted (minimp3 needs 2 no-PCM lead frames plus 2 primed PCM
  frames). The packer default is 4.
- **Seek fast path**: decoding up to 1280 preroll+local frames one by one on a
  seek is slow, so `decoder_seek()` steps header-only (`mp3dec_decode_frame`
  with `pcm = NULL`, no synthesis) up to `PRIME_FRAMES = 8` file frames before
  the target, re-inits the decoder, fully decodes/discards the last frames to
  prime the reservoir, then decodes the target frame. Host test: bit-exact
  against full cold decode for every local frame of segment 0 and segment 1
  with intra offsets 0 and 273.
- Truncated/missing segments: `seg_decode_frame()` returns `-1` when
  `frame_bytes <= 0` or the buffer is exhausted (it never loops); the pull
  returns what it has, the output plays the partial last block, and the player
  ends with `ended=1` at the consumed frame. `RADEC` logs the first decode
  error once.

Host verification summary (test harness in `/tmp`, not part of the repo):
segments generated from a 10 s synthetic tone with `stream_prep.py`
(`frames_per_segment=64`, `preroll_frames=4`, 7 segments, 385 MP3 frames =
221760 PCM frames): all 7 segments cold-decoded after discarding file frames
`< P` matched the continuous minimp3 decode of the whole MP3 with 0 differing
samples; against ffmpeg's decode max difference was 1 LSB (minimp3 float vs
ffmpeg rounding, same 1 LSB difference as decoding the whole MP3 directly with
minimp3). Running the real `ra_audio.c` against a fake output layer passed:
play 0→end with position equal to consumed frames every step; 37 seek targets
across segment 0, primed segments, segment boundaries and the last 1-frame
segment; pause/resume at captured position; held seek; stop/seek/restart;
validation, heap guard, missing segment 0/mid-stream/seek-target, and a
truncated segment.

## Segment prefetch, per-tick budget (S2)

The old path did one blocking `hb_fs_read` of a whole ~200.6 KB segment
inside the audio tick at every crossing (every 33.44 s), plus at
start/seek. The tick now does bounded work only:

- **Second buffer**: `nxt_buf` (256 KB) is allocated lazily on the first
  play, after the PCM blocks, under the same `largest >= size + 128 KiB`
  guard. If it does not fit, prefetch is off (`RASEG` kind 5) and the old
  synchronous read is used. Compile with `-DRA_SEG_PREFETCH=0` to get the
  old path.
- **Persistent reader**: its own static file object + 0x1010 cache, the
  same `FOBJ_OPEN/READY/READ/CLOSE` calls as NanoApps `sdk/hb_fs.c`
  (`hb_fs_read_chunked` proves that `FOBJ_READ` continues sequentially on
  one open object). It never shares `hb_fs`'s one-shot object, so the 5 s
  autosave `hb_fs_write` cannot clobber it. Threaded builds also use it for the synchronous fallback.
- **Per tick**: at most one OS call: the open, or one read of the adaptive
  chunk (8 KB, halved while a read takes > 6 ms, down to 1 KB, and grown back
  when reads are fast). None while the queued lead is < 320 ms or the output
  is catching up or has already used 12 ms. At 8 KB that is 26 eligible ticks per segment: ~0.9 s at 30 fps and
  ~2.6 s at 10 fps, against a 33 s segment. One 8 KB read is about 5 ms at
  2 MB/s, under 1% of the 640 ms worst-phase lead.
- **Validation**: when the read finishes, a header-only walk checks that the
  buffer holds the expected number of Layer III frames at the stream rate.
  The decoder sees only the validated payload, excluding trailing padding.
  A read starting exactly at EOF returns status 5 and zero bytes on
  39A10023. This ends the read and still requires full validation (G2).
  If it does not (for example a reader that is not sequential), or open/read
  fails, the result is `RASEG` kind 4 and the synchronous fallback is used.
  Prefetch is disabled after 2 failures in a row.
- **Crossing**: `advance_segment_for_play` swaps buffers (no I/O), then
  decodes the P preroll frames as before. If the prefetch is still reading,
  it finishes the rest synchronously (kind 3), continuing from the bytes
  already read with full 8 KB reads (not the adaptive per-tick chunk, which
  slow storage can shrink to 1 KB), so the finish never costs more than one
  synchronous whole read. Seek/start reuse the current
  or prefetched buffer when the target segment matches, otherwise one
  synchronous read (kind 1). The PCM-sample timeline, preroll and
  `PRIME_FRAMES` seek rules are unchanged.
- **Pause** keeps a finished prefetch and closes a reader that is still open.
  Stop, close and `prepare_unload` close the reader and free `nxt_buf`.
- **Output catch-up** (`ra_out_tick`) normally produces 160 ms per tick.
  When the queued lead is under two blocks (640 ms), one extra slice can
  start if the tick has used less than 12 ms. A part-built slot is always finished before a FREE slot
  is started. The old first-match scan could chain later audio ahead of a
  partial block when a block retired while another was being rendered.

Engine fixes found by the host test:

- **Overrun heuristic**: removed together with the stated duration. The
  320 ms RAPOS steps in `evidence/device/trace-20261220-launch-audio.txt`
  came from `g_duration_bad` disabling the voice counter. Descriptor +0x34
  now stays 0 and position follows source consumption at `voice+0x50`, so
  there is no duration or overrun logic left to misfire.
- **Block played during one long stall**: a UI stall longer than one
  320 ms block (but under the 2.88 s starve limit) lets the voice finish the
  head and move on without the tick ever seeing the head's `+0x64` set.
  Completion (0x08631574..7c) clears `desc+0x48` together with `+0x64`, so
  the voice pointer cannot be used to detect this (an earlier version of this
  branch tried, which only worked against a host double that left `+0x48`
  set). `retire_finished` now treats such a head as consumed when its
  `+0x40` source latch is set (`desc_build` zeroes it, setSource latches it,
  completion leaves it) or any later block in the FIFO chain has been taken
  (`+0x64` or `+0x40`). Otherwise the orphan check replayed the head and
  started a second voice over the one already playing (duplicate audio,
  wrong position). No `+0x48` or duration logic is involved.
- **restart_head** keeps the blocks queued behind the head chained, but only
  when the next block has not been taken by a voice. Before, every following
  block was orphaned and restarted one by one.

### Host test (S5): `make -C app test-host`

`app/tests/test_audio_host.c` compiles the real `ra_audio.c` +
`ra_audio_out.c` + minimp3 against `app/tests/stubs`. The firmware access
points are macros (`RA_SFX_CTOR/DTOR/PLAYER_INST/PLAY`, `RA_PTR32`, `RA_VOICE_RD32`,
`RA_FOBJ_*`) that expand to the original fixed-address code on the device
and are pre-defined by `app/tests/host_hooks.h` on the host.

The simulation has:

- a virtual µs clock;
- voices that follow the `+0x54` chain, set/clear `+0x64`, write the
  voice pointer to `+0x48` (cleared with `+0x64` at completion, as RetailOS
  does), latch the source frame count in `+0x40`, point
  `voice+0x78` at the descriptor and count down `voice+0x50` per consumed
  source frame; a non-zero `+0x34` fails the test, and `RA_SFX_DTOR` on a
  descriptor a voice still holds fails it too. The voice is read-only;
- charged device costs: 1.5 ms per MP3 frame decode, 15 ms per open, 2 MB/s,
  1 ms per read call;
- a 30 fps UI with an 8 ms poll every 100 ms;
- injected stalls at sweeping phases and right after every crossing tick.

The fixture is `fixture/src/narration.mp3` looped to 146 s and cut with
`tools/stream_prep.py` two ways: 5 segments of 1280 frames, and 59
segments of 96 frames. The test asserts:

- zero underruns and exactly one voice per run;
- every played sample bit-exact against a continuous minimp3 decode;
- `pos_ms` equal to the played samples at every poll;
- ticks of 30 ms or less;
- one `RASEG` kind 2 per crossing;
- `RAPERF` every 5 s;
- `RAUND` on a forced 1.2 s stall and on a starve.

It covers stalls of 50/100/150 ms, one 400 ms stall (longer than a block:
the head plays out unseen and must be retired, not replayed), 10 fps frames, slow storage, playing seeks
across segment boundaries (both packages), held seek + quiet-handoff
resume, and reader failure fallbacks. A `-DRA_SEG_PREFETCH=0` build prints
the old path as a baseline:

| scenario (big package) | old: max tick | S2: max tick | S2 underruns |
|---|---|---|---|
| 30 fps, no stall | 127 ms | 25.5 ms | 0 |
| 30 fps, stalls 150 ms + crossing stall | 132 ms | 25.5 ms | 0 |
| 10 fps + stalls 150 ms | 132 ms | 25.5 ms | 0 |
| slow storage 0.4 MB/s + stalls 150 ms | 555 ms (underrun) | 50.5 ms (the 40 ms open) | 0 |

The costs are modelled, not measured. The device numbers come from
`RASEG`/`RAPERF`.

## Output layer (`app/ra_audio_out.c`)

Adapted from entrain's `platform/audio_device.c`; geometry for ReadAlong:

- Block = **7056 logical frames** (28224 bytes) = 320 ms at 22050 Hz.
  The standard mono book becomes 14112 mono int16 samples at 44100 Hz. 3 slots + 1 quiet block
  (4 × 28228 = 112,912 bytes including the mixer lookahead, each block a separate `hb_os_alloc` with the
  128 KiB largest-block margin; freed only when no descriptor's `+0x64` flag
  is set).
- Each slot constructs one descriptor and reuses its OS helper. After all
  voices drain, clear the borrowed PCM pointer at +8 and call the non-deleting
  destructor. See [G7](../docs/research/G7.md).
- The first block goes through SFX play (0x0841828c). At completion the OS
  follows descriptor+0x54 NEXT and releases +0x64. The descriptor specifies
  byte length, channel count, 16-bit LPCM and the descriptor rate. Leave duration +0x34
  zero. The mixer spends voice+0x48 on the exhaustion path. Writing a frame
  count there can insert a silence after each block. See [G1](../docs/research/G1.md).
- Each slice renders at most `CHUNK_FRAMES = 3528` frames (160 ms, two slices/block)
  into one slot. `build_now()` renders a whole block only inside
  `ra_out_start()` (start/resume/seek). A short pull marks source-done.
  A partial block plays immediately with its true frame count.
  RAPULL records block and slice sizes with the first hardware position.
- Wall time supports stall detection, scheduling, diagnostics and a fallback
  fade cursor. The reader position always comes from consumed frames.

### Pause / seek / stop / slot lifetime

- `ra_out_pause()`: `silence_now()` fades the unread tail of the sounding head
  in place, `drop_queue()` unlinks all blocks, and `arm_quiet()` loops the
  silent 882-frame block (40 ms at 22050 Hz) on itself via `play()`. The quiet block is only
  rebuilt/restarted when no voice holds its descriptor (with a 100 ms dead
  check to avoid two voices on one descriptor).
- For a verified counter, preserve 12 ms beyond the current cursor, fade
  for up to 8 ms and zero the remaining samples. A missing or invalid
  counter keeps the prior 250 ms guard measured from the estimated cursor.
  In this case up to a full old block may remain audible. The 80 ms
  fade-in of a new run is independent of this fade-out.
- On a playing seek keep NEXT live while rendering the first new block
  into the unheld quiet buffer. Swap PCM pointers with a free slot. Clear
  this memory before the next pause. See G1 experiment 5.
- To resume, build a pair of speech blocks before writing `quiet.NEXT`.
  Use a single block if ending or if a slot is still draining. Log the
  prepared pair separately. While the quiet block is still playing, a
  further block can be decoded but remains ready off the chain. Admit
  prefetch only after a live counter confirms at least 7056 frames of
  queued speech. If the quiet loop ends and no voice takes the new head,
  the tick can restart it after the 100 ms orphan grace period.
- **Slot lifetime safety**: any dropped slot a fading voice may still hold
  (`desc+0x64` set, or `pending_quiet` behind the quiet loop) moves to
  `SLOT_DRAINING`; its buffer is never overwritten until the OS clears
  `desc+0x64` and a 30 ms grace has passed (`reclaim_draining()`). This avoids
  entrain's immediate-reuse window where a faded voice could read new audio.
  If rapid seeks park all slots, `find_free_slot_wait()` waits (bounded 450 ms)
  for a descriptor to clear.
- `ra_out_stop()`/`ra_out_close()`: fade, drop queue, clear quiet NEXT so it
  finishes its last loop, go idle. Pause keeps quiet looping; stop/close do
  not.
- If the pump misses more than nine block times (2.88 s at 22050 Hz)
  with PCM still queued, record a starvation. Keep a verified mixer voice
  and its queue intact. Otherwise fade the abandoned voice from the last
  verified cursor, drop all queued and partially rendered data and seek
  the decoder to the last confirmed source position. Discard the old
  end-of-source flag so a decoded but unheard ending plays in full.
- The old head can finish beside the silent voice. Keep both descriptors
  allocated through that interval even after their sample data is silent.

### Authoritative position

`ra_out_get_pos()` returns `completed_frames` (blocks whose OS `desc+0x64`
flag was seen set and then cleared) and `in_block_frames` read from the head
descriptor's `voice+0x50` remaining input frame count.

For a 22050 Hz mono book, the app sends a midpoint and the source sample
in each pair. Carry the previous sample across pulls and segments. On seek,
initialize it from the target sample. The descriptor advertises one channel
at 44100 Hz. Other formats, or a build with `RA_STEREO_OUTPUT` defined,
use one stereo pair per stream frame. Neither path changes the book format.
See [G8](../docs/research/G8.md) for the direct mixer measurement.

For mono, subtract the remaining count from the doubled descriptor count,
then divide by two and discard a half-consumed pair. For stereo the counts
already use stream frames. Use either calculation only while the descriptor is held, +0x40
matches the source frame count, the aligned voice pointer at +0x48 is in
SDRAM, voice+0x78 points back to this descriptor and the count is in range.
Otherwise report only completed blocks. A single zero-progress RAHWPOS
cannot establish that the counter advances.

`ra_audio.c` maps `completed + in_block` through the last speed change the
voice has reached. Each change records an output frame, source frame and
speed. Add the number of output frames since the change times the speed
to that source frame. Round down to completed source samples. Convert to
ms with 64-bit arithmetic and clamp to `duration_ms`. While paused
the position is frozen at the captured held ms. End position is `duration_ms`
when the full stream drained, otherwise ms of the last consumed frame.
`RAHWPOS` logs the first successful hardware counter read; `RAHWERR` logs once
if two completed blocks never produced a valid counter read.

### Speech speed

At 1x the decoder passes the original waveform to the interpolator.
At half or double speed, `ra_tempo.c` compares adjacent periods of 55 to
340 samples. The coarse search averages groups of four. The final search
uses individual samples. At 2x, blend two consecutive periods into one.
At half speed, keep the first period and insert a blend from the second
back to the first. The final fragment shorter than 110 samples drains
by skipping or repeating samples. The fixed windows hold 680 input and
680 output samples. No heap allocation occurs in this stage.

The change takes effect after queued PCM and the last overlap already
in progress, typically within one second. Retain unused input lookahead.
No new voice, decoder seek or wall clock is needed. Up to six pulls fit in
the three slots. The eight mapping entries cover those pulls, the audible
speed and a pending change. Repeated requests at one boundary replace
the last one. Seeking or restarting clears the old windows and mappings.
On a cold start with 22050 Hz mono audio, reserve a free slot for a
second block. At 2x prepare its first half before starting the voice.
At 1x and 0.5x start the voice first. Finish the second block before
returning to the UI. If at least one slice of the first block remains
at a verified mixer position, link the successor immediately. Otherwise
leave it ready for the worker's normal queue check. A playing seek still
stages only the first replacement block. A resume uses the quiet handoff.

## Trace tags (`hb_trace_log`, ≤8 chars)

| Tag | v1 | v2 |
|---|---|---|
| `RATHREAD` | worker started (1/0) | handle |
| `RAJOIN` | worker handle returned to OS | attempts before detach |
| `RAWORK` | pump iterations per window | position ms |
| `RABUSY` | elapsed us inside pump including preemption | window us |
| `RALOST` | worker records dropped before UI drain | 0 |
| `RADECUS` | peak synthesis us | mean synthesis us |
| `RAMP3` | synthesis calls including preroll | calls using VFP |
| `RAPRIME` | us to first NEXT link | first block duration us |
| `RAPAIR` | first block frames prepared before releasing the quiet loop | second block frames, excluded from live RAFEED links |
| `RAFEED` | minimum confirmed lead us just before NEXT | unconfirmed links in upper 16 bits, total in lower 16 bits |
| `RAREAD` | minimum confirmed lead us before prefetch | peak whole prefetch step us including validation |
| `RAHEAP` / `RAHFREE` | initial largest / free bytes | latest value |
| `RAHEXT` | minimum largest block | maximum largest block |
| `RAHSPAN` | active ms | last sample at active ms |
| `RABATT` | first cached battery sample | latest sample, each packed as mV in bits 31..16, level 0..15 in 15..8 and raw charger state in 7..0, zero if unavailable |
| `RACUM` | cumulative ms inside playing worker ticks including preemption | cumulative playing worker ticks, absent on UI fallback |
| `P8BTIME` | first playing checkpoint uptime ms | elapsed ms at this foreground reading |
| `P8BATT` | first cached battery sample for this interval | current value using the RABATT packing |
| `P8CUES` | text occurrences accepted by the service, 0 on failure | cold map load and copy time in us |
| `RAKFROM` | last sequence in a foreground seek batch | starting position in ms |
| `RACHWAIT` | chapter index awaiting hidden layout | current media position ms |
| `RAUI` | maximum app frame us | mean app frame us |
| `RACAD` | app frames | elapsed us |
| `RADRAW` / `RAFLUSH` | full draw peak us / count | partial draw peak us / count |
| `RAWORD` | word underline moves since launch | worst move us << 16 \| mean move us (each saturating at 0xffff) |
| `RAOPEN` | segment_count | total_frames (MP3 frames) |
| `RASTART` / `RARESUM` | requested ms | target PCM frame |
| `RASEEK` | requested ms | target PCM frame |
| `RAHAND` | sounding block left us before unlink | unlink to replacement return us |
| `RAJUMP` | requested ms | total playing seek us |
| `RAPAUS` | held ms | `hw_pos_valid` (1/0) |
| `RASTOP` | held ms | held PCM frame |
| `RAEND` | held ms | held PCM frame |
| `RACLOSE` | held ms | held PCM frame |
| `RAERR` | code (1 args, 2 metadata, 3 segment/decode seek, 4 heap, 5 seg0 missing, 6 output start) | detail |
| `RARATE` | descriptor Hz | mixer Hz |
| `RASPEED` | Settings choice in thousandths | engine accepted the choice (1/0) |
| `RATEMPO` | accepted change in percent | effective logical output frame in this run, low 32 bits, zero when held |
| `RAPOS` | media ms | bit 0 playing, upper 16 bits audible percent when playing at a speed other than 1x |
| `RAHWPOS` | first valid in-block frames | block frames |
| `RAHWERR` | learned mixer out rate | missed blocks |
| `RADEC` | segment index | 2/3/4 decode/advance/zero-frame failure |
| `RAUNLD` | 0 busy → 1 freed | 0 |
| `RASEG` | `kind << 24 \| segment`; kind 0 sync read at a crossing (no prefetch), 1 sync read for start/seek/starve, 2 prefetch used, 3 prefetch finished synchronously, 4 reader/validation failure, 5 prefetch off (v2 = heap largest) | `(slowest OS call in 0.1 ms) << 16 \| total OS ms for that segment` |
| `RAPERF` | every 5 s while playing: `max tick-to-tick interval ms << 16 \| average interval ms` (the max interval is the worst tick lateness) | `max ra_audio_tick cost in 0.1 ms << 16 \| min queued lead ms` (while the source still feeds) |
| `RATICK` | app (`readalong.c`), about every 1 s while playing, logged just before each playing `RAPOS`: snapshot uptime ms read after `ra_audio_get_state` | pos ms; `tools/trace_check.py` grades A1 from these timestamps (one emitter only, so the uptime never steps back inside a run) |
| `RAUND` | cumulative underruns when the chain ran dry or a late link was restarted | `starves << 16 \| position s`. Report the first new event per open at once, then at most every 5 s while the count rises |

## Hardware assumptions (from `/tmp/research-claude-audio.md`) and risks to verify

The original build has a [device trace](../docs/device-install.md). The new
source-counter and descriptor-lifetime changes still need a physical run.

1. **SFX entry points and descriptor layout** (`0x08417efc` ctor, `0x08417eb8`
   player inst, `0x0841828c` play, fields `+0x34/+0x48/+0x54/+0x64`) come from
   firmware disassembly and entrain's hardware-proven backend. Verify the
   installed RetailOS/resident matches and that `play()` works with descriptors
   built in this app.
2. Verify `voice+0x50` decreases during PCM consumption and matches the
   source rate on physical hardware. Check RAHWPOS and RAHWERR.
3. Check RARATE (descriptor Hz, mixer Hz) and listen for a click at joins.
4. **Pause and resume**. Resume prepares speech behind a 40 ms quiet
   loop. The measured guest handoff took 78-99 ms in G2. A verified
   mixer cursor leaves a 12 ms guard plus an 8 ms fade on old speech.
   Check the longer fallback tail when the voice cannot be verified.
   Listen for clicks and overlapping speech on playing seeks.
5. **CPU cost of decode**: minimp3 uses guarded ARM VFP or software. 7056 frames ≈ 13
   MP3 frames per 320 ms block, rendered in two 3528-frame slices
   (6–7 MP3 frames per slice at 1x). Cold start / seek decodes ~13 + up to 8 frames plus
   200 KB disk read synchronously. Measure UI hitch and whether the tick rate
   keeps 3 slots fed; if not, raise `CHUNK_FRAMES` or lower `PRIME_FRAMES`.
6. **Heap**: 262144 B segment buffer + 4 × 28228 B PCM buffers, each guarded
   by `hb_os_heap_largest() >= bytes + 128 KiB`; `hb_os_alloc` is the nothrow
   allocator. Verify heap headroom alongside LVGL/resident on device and that
   `prepare_unload` frees buffers only after `desc+0x64` clears (resident may
   poll it).
7. **Segment size**: 262144-byte buffer fits current ~201 KB segments
   (1280 MP3 frames @ 48 kbps). Bigger bitrates/segments would truncate reads
   and end playback early (handled gracefully, `RADEC`), not crash.
8. **Sleep, wake and app switching**. Test a dark chapter crossing and
   Home on the installed build. After a 2.88 s pump gap, verify whether
   the original mixer voice survived. An unverifiable voice needs a
   restart from the last confirmed position. Test for stock Music mixing
   on the same output and check the single-press action separately.
9. **Tiny races**: slot NEXT clearing vs the audio task's completion handler
   is lock-free (single 32-bit stores); the draining-slot grace and orphan
   restart are designed to recover, but verify seek/pause stress on hardware.
10. **Prefetch reader (S2)**: the in-app `FOBJ_*` reader is copied from
   NanoApps `hb_fs.c` and has run in the guest. Verify on the device that two OS file objects can be open at once (prefetch together
   with the autosave write). Failures fall back to the synchronous read and
   show as `RASEG` kind 4. Heap use rises by 256 KB (`RASEG` kind 5 if it
   does not fit).
