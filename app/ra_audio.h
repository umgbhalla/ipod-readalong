/*
 * ra_audio.h — ReadAlong on-device audio engine (public API).
 *
 * Decodes the package's CBR MP3 segment stream (tools/stream_prep.py:
 * 22050 Hz mono, 576 samples/frame, 1280 frames/segment, 4 preroll frames)
 * with minimp3 in-app and plays the PCM through the RetailOS SFX voice
 * engine using ra_audio_out.c's chained LPCM descriptors.
 *
 * Position is authoritative: start frame + frames of blocks the OS has
 * finished + in-block progress read from the voice's remaining-sample
 * counter (voice+0x48). No wall-clock playhead is used anywhere.
 *
 * State model:
 *   - "playing": audio output is active.
 *   - "paused": held at pos_ms (after ra_audio_pause() or ra_audio_stop(),
 *               and right after open before the first start). pos_ms is frozen.
 *   - "ended":  the source drained (all produced blocks finished playing).
 *               pos_ms is the last consumed frame in ms (normally duration_ms;
 *               less if a segment was missing/truncated).
 */
#ifndef RA_AUDIO_H
#define RA_AUDIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int present;                 /* 1 if stream block parsed */
    char format[24];             /* "mp3-cbr-segments" */
    char codec[8];               /* "mp3" */
    int32_t sample_rate;         /* 22050 */
    int32_t channels;            /* 1 source; output descriptors stereo duplicated */
    int32_t bitrate_kbps;
    int32_t frame_samples;       /* 576 */
    int32_t frames_per_segment;
    int32_t preroll_frames;
    int32_t total_frames;
    int32_t segment_count;
    char dir[48];                /* "audio/seg" */
    char pattern[24];            /* "s%04d.mp3" */
    int32_t duration_ms;
} ra_stream_info_t;

typedef struct {
    int audio_ok;                /* opened successfully */
    int playing;                 /* audio output is active (not paused/ended) */
    int paused;                  /* paused/held at pos_ms */
    int ended;                   /* reached total_frames */
    int32_t pos_ms;              /* authoritative position from real audio consumption */
    int32_t duration_ms;
} ra_audio_state_t;

/* Open a stream for `book_root` (e.g. "/Data/ReadAlong/books/thinking-in-systems").
 * Validates the stream metadata, allocates the segment buffer from the OS heap
 * and checks that the first segment exists. Returns 1 on success. */
int  ra_audio_open(const char *book_root, const ra_stream_info_t *info);

/* Stop and silence audio, free buffers (deferred until OS voices release the
 * PCM blocks if a faded voice is still draining), close the stream. */
void ra_audio_close(void);

/* Seek the decoder to `ms` and PLAY (also resumes from paused/stopped/ended).
 * Returns 1 if playback started (or was already at the end -> ended), 0 on
 * error (missing segment, heap, ...), in which case audio is silent and the
 * position is held at the requested time. */
int  ra_audio_start_at(int32_t ms);

/* Capture the real current position, fade/silence audio, hold the position in
 * the paused state (the DAC-side voice chain stays alive on a silent block).
 * Returns 1. */
int  ra_audio_pause(void);

/* If playing: fade/silence and continue playing from `ms` (re-seeked decoder).
 * If paused/held/ended: just update the held position; returns 1.
 * Returns 0 if a playing seek failed (audio stopped, position held at `ms`). */
int  ra_audio_seek(int32_t ms);

/* Fade/silence audio, release the voice chain and go idle; position held. */
void ra_audio_stop(void);

/* Call every UI frame. Pumps the output chain, decoder and end-of-stream. */
void ra_audio_tick(void);

/* Fill *out with the authoritative snapshot; safe to call every frame. */
void ra_audio_get_state(ra_audio_state_t *out);

#ifdef __cplusplus
}
#endif
#endif /* RA_AUDIO_H */
