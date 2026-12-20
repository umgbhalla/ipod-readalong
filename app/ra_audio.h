/*
 * ra_audio.h — ReadAlong on-device audio engine (public API).
 *
 * Decodes the package's CBR MP3 segment stream (tools/stream_prep.py:
 * 22050 Hz mono, 576 samples/frame, 1280 frames/segment, 4 preroll frames)
 * with minimp3 in-app and plays the PCM through the RetailOS SFX voice
 * engine using ra_audio_out.c's chained LPCM descriptors.
 *
 * Position maps completed output blocks and the voice's remaining-sample
 * counter (voice+0x50) through any speed changes in the queued audio.
 * No wall-clock playhead is used anywhere.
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
    int32_t channels;            /* source channels, normally one */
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
    unsigned speed_pct;          /* speed at the audible position, 50 / 100 / 200 */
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

/* A playing change follows queued PCM without discarding any speech.
 * Returns 0 for a closed player, unsupported stream or unsupported speed. */
int  ra_audio_set_speed(unsigned percent);

/* If playing: fade/silence and continue playing from `ms` (re-seeked decoder).
 * If paused/held/ended: just update the held position; returns 1.
 * Returns 0 if a playing seek failed (audio stopped, position held at `ms`). */
int  ra_audio_seek(int32_t ms);

/* Fade/silence audio, release the voice chain and go idle; position held. */
void ra_audio_stop(void);

/* Serialized by ra_refill. Pumps the output chain, decoder and end-of-stream. */
void ra_audio_tick(void);

/* Refill task only. Call under the same gate as tick and state. */
uint32_t ra_audio_refill_delay_us(void);

/* Fill *out with the authoritative snapshot; safe to call every frame. */
void ra_audio_get_state(ra_audio_state_t *out);

/* Diagnostics (S3). Times are microseconds from hb_time_uptime_us(); never
 * used for position. Counters are since ra_audio_open() or the last
 * ra_audio_reset_perf(); underruns/starves are cumulative output-layer
 * counters (subtract underrun_base/starve_base for deltas). */
typedef struct {
    uint32_t underruns, starves;        /* voice chain ran dry / starve recoveries */
    uint32_t underrun_base, starve_base;/* values at the last reset */
    uint32_t catchup_slices;            /* extra render slices while lead was low */
    uint32_t ticks;                     /* playing ticks */
    uint32_t max_tick_us;               /* slowest ra_audio_tick while playing */
    uint32_t max_loop_us;               /* longest gap between playing ticks */
    uint32_t min_lead_ms;               /* lowest queued lead seen (0xffffffff = none) */
    uint32_t seg_sync_reads;            /* synchronous whole-segment reads */
    uint32_t seg_prefetched;            /* crossings/seeks served by a finished prefetch */
    uint32_t seg_prefetch_finished;     /* prefetch still reading at use: finished synchronously */
    uint32_t seg_prefetch_fail;         /* reader/validation failures (fell back) */
    uint32_t max_chunk_us;              /* slowest single prefetch OS call */
    uint32_t max_sync_read_us;          /* slowest synchronous whole-segment read */
    uint32_t perf_traces;               /* RAPERF entries emitted */
    int      prefetch_enabled;          /* 0: heap short, reader failing, or built without */
    int      prefetch_ready;            /* next segment already in memory */
} ra_audio_perf_t;

void ra_audio_get_perf(ra_audio_perf_t *out);
void ra_audio_reset_perf(void);

#ifdef __cplusplus
}
#endif
#endif /* RA_AUDIO_H */
