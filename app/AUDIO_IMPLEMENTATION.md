# ReadAlong on-device audio engine

`app/ra_audio.c` + `app/ra_audio_out.c` + `app/minimp3_impl.c` +
`third_party/minimp3.h` play the package's CBR MP3 segment stream on the iPod
nano 7 (RetailOS 1.1.2, 39A10023) through the OS SFX voice engine:

```
<book_root>/audio/seg/sNNNN.mp3   (CBR 22050 Hz mono, 48 kbps, ~200 KB)
        │  hb_fs_read one whole segment into a 256 KB OS-heap buffer
        ▼
minimp3 (in-app decode, MP3-only, no SIMD)  ->  mono int16 PCM
        │  duplicated to interleaved stereo
        ▼
RetailOS SFX voice chain: 3 × 7056-frame LPCM descriptors + 1 quiet block
(descriptor+0x54 NEXT chain, mechanics adapted from entrain's
 hardware-proven platform/audio_device.c)
```

`app/minimp3_impl.c` defines `MINIMP3_IMPLEMENTATION`, `MINIMP3_ONLY_MP3`,
`MINIMP3_NO_SIMD` and includes `minimp3.h`; `ra_audio.c` includes the header in
declaration mode. The header's only local change is the `static` scratch
buffer in `mp3dec_decode_frame`.

## Public API (`app/ra_audio.h`)

`ra_stream_info_t` mirrors the manifest `audio.files[].stream` block.
`ra_audio_state_t` carries `{audio_ok, playing, paused, ended, pos_ms,
duration_ms}`.

| Call | Behaviour |
|---|---|
| `ra_audio_open(book_root, info)` | Validate metadata, allocate the 262144-byte segment buffer from the OS heap (`hb_os_alloc`, guarded by `hb_os_heap_largest() >= bytes + 128 KiB`), check segment 0 exists. Returns 1 / 0 (`audio_ok`). Requires `format=="mp3-cbr-segments"`, `codec=="mp3"`, `sample_rate` 8000–48000, `frame_samples` 1–1152, `frames_per_segment` 16–1e6, `preroll_frames` 4–64, `total_frames>=1`, `segment_count>=1`. |
| `ra_audio_close()` | Silence, detach pull, free segment buffer, ask output layer to free the PCM blocks (deferred until no OS voice holds them). |
| `ra_audio_start_at(ms)` | Clamp `ms` to `[0, duration_ms]`, decode-seek to `floor(ms*rate/1000)` PCM frames and PLAY (also resumes from paused/stopped/ended). At/after the end it goes straight to `ended=1`. Returns 1, or 0 on decode/heap error with audio silent and position held at the target. |
| `ra_audio_pause()` | If playing: capture the real current position, fade/silence, drop queue, hold position in the paused state and arm the quiet loop (voice chain stays alive). Returns 1. |
| `ra_audio_seek(ms)` | If playing: fade, decoder-seek to `ms`, continue playing. If paused/held/ended: only update the held position (`pos_ms == ms`). Returns 1, or 0 if a playing seek failed (audio stopped, position held at target). |
| `ra_audio_stop()` | If playing: capture position, fade/silence, release the voice chain and go idle (`paused=1, ended=0`, position held). |
| `ra_audio_tick()` | Call every UI frame: pumps output chain/decoder, handles end-of-stream and starve recovery. Safe to call when closed (finishes deferred buffer frees). |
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

## Output layer (`app/ra_audio_out.c`)

Adapted from entrain's `platform/audio_device.c`; geometry for ReadAlong:

- Block = **7056 stereo int16 frames** (28224 bytes) = 320 ms @ 22050 Hz
  (160 ms on a 44100 mixer, 147 ms on 48000). 3 slots + 1 quiet block
  (4 × 28224 = 112,896 bytes, each block a separate `hb_os_alloc` with the
  128 KiB largest-block margin; freed only when no descriptor's `+0x64` flag
  is set).
- Descriptor built by hand per handover: `+0x04/+0x08` buffer pointer, `+0x0c`
  length bytes, `+0x10 = 0` LPCM, `+0x14 = sample_rate`, `+0x18 = 2`,
  `+0x1c = 16`, `+0x24 = 0x7fff`, `+0x34` duration ms, `+0x51 = 1`, `+0x54`
  NEXT, `+0x64` OS-held flag. First block is started via
  `SFX_PLAYER_INST (0x08417eb8)` + `SFX_PLAYER_PLAY (0x0841828c)`; later blocks
  are linked through `+0x54` and picked up by the voice completion handler
  (sample-exact join).
- `+0x34` is computed as `frames*1000/mixer_out_rate` only when it inverts
  exactly (`duration_ms()`), because `voice::setSource` computes
  `voice+0x48 = desc+0x34 * out_rate / 1000`; the mixer output rate is learned
  from `voice+0x0c` when the first live voice exists (`learn_rate()`). The
  first block's `voice+0x48` is patched directly to its frame count when its
  descriptor necessarily went out with 0 ms. If stated durations cause the OS
  to pad blocks (overrun >1.5× twice), `g_duration_bad` stops stating them.
- Tick renders at most `CHUNK_FRAMES = 1764` frames (80 ms, four slices/block)
  into one slot per frame; `build_now()` renders a whole block only inside
  `ra_out_start()` (start/resume/seek). A pull returning 0 marks source-done;
  a partial block is still played with its true frame count.
- Wall clock is used only for (a) the entrain `silence_now()` fade write
  cursor (`elapsed since head handover + 250 ms safety`), (b) the 2.88 s
  starve-gap detector, and (c) overrun diagnostics. Position never uses it.

### Pause / seek / stop / slot lifetime

- `ra_out_pause()`: `silence_now()` fades the unread tail of the sounding head
  in place, `drop_queue()` unlinks all blocks, and `arm_quiet()` loops the
  silent 7056-frame block on itself via `play()`. The quiet block is only
  rebuilt/restarted when no voice holds its descriptor (with a 100 ms dead
  check to avoid two voices on one descriptor).
- `ra_out_start()` after pause: builds the first block, then chains it from
  the quiet descriptor (`quiet.NEXT = head`) instead of starting a second
  voice; `g_quiet_armed` is cleared. Handoff latency is the quiet block's
  remaining loop (≤320 ms; ≤~640 ms if the write lands in the completion
  race). If no voice picks the head up (orphan), the tick releases quiet and
  restarts the head after 100 ms with a fade-in.
- **Slot lifetime safety**: a dropped head that a fading voice may still hold
  (`desc+0x64` set, or `pending_quiet` behind the quiet loop) moves to
  `SLOT_DRAINING`; its buffer is never overwritten until the OS clears
  `desc+0x64` and a 30 ms grace has passed (`reclaim_draining()`). This avoids
  entrain's immediate-reuse window where a faded voice could read new audio.
  If rapid seeks park all slots, `find_free_slot_wait()` waits (bounded 450 ms)
  for a descriptor to clear.
- `ra_out_stop()`/`ra_out_close()`: fade, drop queue, clear quiet NEXT so it
  finishes its last loop, go idle. Pause keeps quiet looping; stop/close do
  not.
- **Starve recovery**: if the frame callback does not run for > 9 block times
  (2.88 s on 22050), queued blocks are dropped and `g_starved` is set. The
  player then re-seeks the decoder to `base_frame + completed_frames`, zeroes
  the output's completed counter and re-bases, so content and position stay
  together instead of skipping pulled-ahead audio.
- Sounds that sound while paused: the faded old head voice finishes silently
  alongside the new quiet voice for up to one block; a released quiet voice
  may finish its final loop alongside a freshly started voice for up to one
  quiet block. Both are silence; they briefly use 2 voices.

### Authoritative position

`ra_out_get_pos()` returns `completed_frames` (blocks whose OS `desc+0x64`
flag was seen set and then cleared) and `in_block_frames` read from the head
descriptor's `voice+0x48` remaining-sample counter:

`progress = clamp(head.frames - rem, 0, head.frames)` when the voice pointer
at `desc+0x48` is non-zero, 4-aligned and in SDRAM, the counter round-tripped
(`counter_ok`), the head has been seen playing (or its flag is set), and `rem`
is in `[-frames-2048, frames]`. Otherwise `in_block_frames = 0` and position
falls back to completed-block frames only (320 ms granularity).

`ra_audio.c` reports `pos_ms = (base_frame + completed + in_block) * 1000 /
sample_rate` clamped to `duration_ms`, with 64-bit arithmetic. While paused
the position is frozen at the captured held ms. End position is `duration_ms`
when the full stream drained, otherwise ms of the last consumed frame.
`RAHWPOS` logs the first successful hardware counter read; `RAHWERR` logs once
if two completed blocks never produced a valid counter read.

## Trace tags (`hb_trace_log`, ≤8 chars)

| Tag | v1 | v2 |
|---|---|---|
| `RAOPEN` | segment_count | total_frames (MP3 frames) |
| `RASTART` / `RARESUM` | requested ms | target PCM frame |
| `RASEEK` | requested ms | target PCM frame |
| `RAPAUS` | held ms | `hw_pos_valid` (1/0) |
| `RASTOP` | held ms | held PCM frame |
| `RAEND` | held ms | held PCM frame |
| `RACLOSE` | held ms | held PCM frame |
| `RAERR` | code (1 args, 2 metadata, 3 segment/decode seek, 4 heap, 5 seg0 missing, 6 output start) | detail |
| `RAHWPOS` | first valid in-block frames | block frames |
| `RAHWERR` | learned mixer out rate | missed blocks |
| `RADEC` | segment index | 2/3/4 decode/advance/zero-frame failure |
| `RAUNLD` | 0 busy → 1 freed | 0 |

## Hardware assumptions (from `/tmp/research-claude-audio.md`) and risks to verify

Static analysis only — nothing here has been run on the physical iPod.

1. **SFX entry points and descriptor layout** (`0x08417efc` ctor, `0x08417eb8`
   player inst, `0x0841828c` play, fields `+0x34/+0x48/+0x54/+0x64`) come from
   firmware disassembly and entrain's hardware-proven backend. Verify the
   installed RetailOS/resident matches and that `play()` works with descriptors
   built in this app.
2. **`voice+0x48` counter semantics**: static analysis says it is initialised
   from `desc+0x34 * out_rate/1000` and decremented every mixer pass. Entrain's
   comment disagrees ("touched only by exhaustion path"). Also if the mixer
   output rate differs from the descriptor rate (e.g. 44100 mixer with 22050
   PCM), whether `voice+0x48` stays in descriptor-frame units or scales with
   output rate is unverified; `in_block_frames` assumes the raw difference maps
   1:1 to device frames and clamps to block frames. If the counter is unusable,
   position degrades gracefully to completed-block steps; verify `RAHWPOS` /
   `RAHWERR` and audible/position accuracy on hardware.
3. **`duration_ms()` exactness**: block length 7056 converts exactly for
   22050/44100/48000 mixer rates, not e.g. 32000 (then `counter_ok=false` for
   blocks, falling back to completed-block position and zero-duration
   descriptors). Check the learned `g_out_rate` (logged in `RAHWERR` only on
   failure) and whether joins click.
4. **Pause/resume latency & fade**: resume from paused hands over from the
   quiet loop, so audio starts up to ~320–640 ms after `start_at`; seek while
   playing starts a fresh voice immediately. The 80 ms fade / 250 ms safety
   cursor rely on wall-clock proximity to the real play cursor (as entrain).
   Verify responsiveness, clicks, and that `silence_now()` never cuts audible
   future audio.
5. **CPU cost of decode**: minimp3 soft-float in Thumb mode; 7056 frames ≈ 13
   MP3 frames per 320 ms block, rendered in four 1764-frame slices per tick
   (3–4 MP3 frames/tick). Cold start / seek decodes ~13 + up to 8 frames plus
   200 KB disk read synchronously. Measure UI hitch and whether the tick rate
   keeps 3 slots fed; if not, raise `CHUNK_FRAMES` or lower `PRIME_FRAMES`.
6. **Heap**: 262144 B segment buffer + 4 × 28224 B PCM buffers, each guarded
   by `hb_os_heap_largest() >= bytes + 128 KiB`; `hb_os_alloc` is the nothrow
   allocator. Verify heap headroom alongside LVGL/resident on device and that
   `prepare_unload` frees buffers only after `desc+0x64` clears (resident may
   poll it).
7. **Segment size**: 262144-byte buffer fits current ~201 KB segments
   (1280 MP3 frames @ 48 kbps). Bigger bitrates/segments would truncate reads
   and end playback early (handled gracefully, `RADEC`), not crash.
8. **Sleep/wake, app switching, stock player**: the frame callback can stop
   when another app is foregrounded; starve detection drops queued audio and
   re-bases after a 2.88 s gap. Audio may continue or be cut during screen-off
   depending on OS behavior; the stock Music player mixes on the same DAC and
   cannot be cut by SFX voices. Verify on hardware.
9. **Tiny races**: slot NEXT clearing vs the audio task's completion handler
   is lock-free (single 32-bit stores); the draining-slot grace and orphan
   restart are designed to recover, but verify seek/pause stress on hardware.
