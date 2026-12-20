# ReadAlong on-device audio engine

`app/ra_audio.c` + `app/ra_audio_out.c` + `third_party/minimp3.h` replace the
old reader-only stock-player path. ReadAlong now owns playback on the iPod:

```
/Data/ReadAlong/books/<id>/audio/seg/sNNNN.mp3   (CBR 22050 Hz mono, 48 kbps)
        │  hb_fs_read one segment (~200 KB) at a time
        ▼
minimp3 (in-app MP3 decode)  ->  PCM 16-bit stereo interleaved @ 22050 Hz
        ▼
RetailOS SFX voice chain: 3 × 7056-frame LPCM descriptors + self-looping
quiet block (chained via descriptor+0x54; mechanics adapted from entrain's
hardware-proven platform/audio_device.c)
        ▼
headphone / speaker / Bluetooth audio path
```

## Public API (`app/ra_audio.h`)

`ra_stream_info_t` mirrors the manifest `audio.files[].stream` block.
`ra_audio_open(book_root, info)` validates the stream and allocates one 256 KB
segment buffer from the OS heap (`hb_os_alloc`, guarded by
`hb_os_heap_largest()`). `ra_audio_start_at(ms)`, `ra_audio_pause()`,
`ra_audio_seek(ms)`, `ra_audio_stop()`, `ra_audio_tick()`,
`ra_audio_get_state()`, `ra_audio_close()` drive the player. The app calls
`ra_audio_tick()` from the LVGL frame callback and reads snapshots at 10 Hz.

## Segment / seek mapping (verified on host against ffmpeg)

Segment 0 contains stream frames `[0, frames_per_segment)`; a fresh
`mp3dec_init` decodes every frame with `samples > 0`, so seeking to local frame
`L` discards `L * frame_samples` samples.

Segment `k > 0` begins with `P = preroll_frames` copied frames (packer default
4), then frames `[k*fps, (k+1)*fps)`. With a fresh `mp3dec_init`, minimp3
consumes the first 2 file frames with `samples == 0` (bit-reservoir priming)
and then outputs PCM for file frames `2..end`. The first output frame is file
frame 2, so seeking to real local frame `L` must discard
`(P - 2 + L) * frame_samples` samples (for P=4: 2 frames of priming output).
Crossing from segment `k` to `k+1` loads the next segment, re-inits the
decoder, and discards `(P - 2) * frame_samples` priming samples. Total emitted
frames across all segments then equals `total_frames` exactly.
`preroll_frames >= 2` is required and validated in `ra_audio_open`.

The host test decoded `stream_prep.py` segments with `third_party/minimp3.h`
and compared sample-for-sample with ffmpeg: segment 1 with P=4, skipping
`2*576` samples matched ffmpeg at frame 4 with mean absolute error 0.0.
`tools/stream_prep.py` keeps all segment files on MP3 frame boundaries; the
`AUDIO_IMPLEMENTATION` correction (P-2) prevents losing 52 ms at every segment
boundary.

## Authoritative position

Position = `base_frame` (stream frame at start of the current playback run) +
`completed_frames` (frames of blocks whose OS `desc+0x64` finishing flag
cleared) + `in_block_frames` read from the sounding voice's remaining-sample
counter at `voice+0x48` (clamped to the block frames). No wall clock is used
for a playhead; wall clock is used only for muting the unplayed tail of a
block during fade/pause (as entrain does). If the voice counter is unavailable
the position falls back to completed-block frames (block granularity ~320 ms).
`hb_trace_log` breadcrumbs: `RAOPEN`, `RASTART`, `RARESUM`, `RASEEK`,
`RAPAUS`, `RASTOP`, `RAEND`, `RACLOSE`, `RAERR`, `RAUNLD`, `RAHWPOS`,
`RAHWERR`.

## Pause / seek / end

- Pause captures the hardware-derived position, fades/silences the sounding
  block in place, drops queued blocks and loops a silent block on the voice
  chain so the DAC/voice stay alive. Resume re-seeks the decoder to the held
  frame and chains new blocks after the quiet block.
- Seek while playing re-seeks the decoder and continues; while paused it moves
  the held position. `ra_out_*` waits for faded voices to release slots before
  reusing buffers (`DRAINING` slots), preventing overwrite of live buffers.
- End of source (`total_frames` emitted) stops the chain and reports
  `ended=1`; the app auto-advances chapters while following media time and
  auto-saves every 5 s while playing.
- `hb_shared->prepare_unload` is set so the resident can safely stop/drain the
  voice before switching apps.

## Still requires hardware verification

The audio engine is built and its host-side MP3 segment math is verified; the
first real-connection run must confirm audible output, actual `voice+0x48`
decrement/scale, seek/pause accuracy, screen-off behavior, Bluetooth/headphone
routing, and that the resident's newer version (`0x6b2678bd` on the test unit)
accepts the new app arena (image 294 KB, span 1.33 MB).
