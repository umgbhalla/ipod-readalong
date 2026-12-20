/*
 * ra_audio_out.h — minimal RetailOS SFX PCM chain output for ReadAlong.
 *
 * Adapted from entrain's platform/audio_device.c (proven on hardware): three
 * 7056-frame LPCM blocks + a 7056-frame quiet block, chained by descriptor
 * NEXT pointers, paused by fading in place and looping the quiet block.
 *
 * Internal to the audio engine. The refill task and UI controls take the
 * same gate, including during a handoff to the unload hook.
 */
#ifndef RA_AUDIO_OUT_H
#define RA_AUDIO_OUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Each logical frame is a pair of int16 samples. By default the pair is
 * stereo. RA_OUT_MONO_44100 uses two consecutive mono samples per frame.
 * Fill the entire request unless playback has ended or failed. A short
 * result is terminal. The output plays any final samples before stopping. */
typedef uint32_t (*ra_out_pull_fn)(int16_t *dst, uint32_t frames, void *ctx);

typedef struct {
    uint32_t rate;              /* logical stream frames per second */
    uint64_t completed_frames;  /* frames of blocks the OS finished playing */
    uint32_t in_block_frames;   /* progress in the sounding block (0..frames) */
    int      hw_pos_valid;      /* 1 if in_block_frames came from voice+0x50 */
    int      has_head;          /* 1 if a block is queued/sounding */
} ra_out_pos_t;

typedef void (*ra_out_hook_fn)(void);

/* Install the hb_shared->prepare_unload hook. Safe to call repeatedly. */
int  ra_out_init(void);

/* Allocate the four PCM blocks (OS heap, with largest-block guard) for
 * `sample_rate` and reuse them if already allocated. Returns 1 on success. */
int  ra_out_acquire(uint32_t sample_rate);

/* Fade out whatever is playing, reset completion counters, pull the first
 * full block from `pull` and start playback (handing over from the looping
 * quiet block if the output was paused). Returns 1 on success. */
#define RA_OUT_FADE_IN    1u
#define RA_OUT_MONO_44100 2u
#define RA_OUT_PRIME_NEXT 4u  /* prepare the first slice of the second block before play */
int  ra_out_start(uint32_t sample_rate, ra_out_pull_fn pull, void *ctx,
                  unsigned flags);

/* Fade the sounding block to silence, drop the queue, hold position and arm
 * the quiet loop so the voice chain / DAC stays alive. */
void ra_out_pause(void);

/* Fade out, drop the queue and let the quiet voice finish (idle, DAC free). */
void ra_out_stop(void);

/* Like ra_out_stop, then free the PCM buffers once no voice holds them. */
void ra_out_close(void);

/* Pump the chain: reclaim slots, retire finished blocks, render one slice and
 * hand it to the OS. Keep ticking while idle to finish deferred frees. */
void ra_out_tick(void);

/* Authoritative output position: completed block frames + in-block progress
 * from voice+0x50. Never uses wall-clock time for position. */
void ra_out_get_pos(ra_out_pos_t *out);

/* 1 once the pull returned end-of-source and every queued block has played. */
int  ra_out_finished(void);

/* After a long UI stall dropped queued blocks (starve recovery), returns 1
 * once, with the number of completed frames since the last start/reset, and
 * resets the output's completed-frame counter to zero so the player can
 * re-base its decoder on base + completed. */
int  ra_out_take_starved(uint64_t *completed_frames);

/* Optional hook called first from prepare_unload so the player can drop its
 * own buffers/state before the output layer frees the PCM blocks. */
void ra_out_set_pre_unload(ra_out_hook_fn fn);
/* Second hook for the app's own OS-heap blocks (F2 figure pixels), called
 * only on the prepare_unload path that returns 1 (unload certain), never
 * while voices are still busy and the app keeps running. The app calls
 * ra_out_init() first so the prepare_unload hook is installed even before
 * any audio has played. */
void ra_out_set_app_unload(ra_out_hook_fn fn);

/* 1 while any OS voice still holds one of our descriptors. */
int  ra_out_voices_busy(void);

/* Frames queued ahead of the play cursor (queued block frames minus the
 * head's progress). Scheduling/diagnostics only, never position. */
uint32_t ra_out_lead_frames(void);

/* Conservative prefetch and telemetry bound. Return zero if no queued
 * descriptor has a verified live counter. Never infer it from elapsed time. */
uint32_t ra_out_confirmed_lead(void);

typedef struct {
    uint32_t underruns;       /* chain ran dry while playing and source not done */
    uint32_t starves;         /* starve recovery dropped the queue (> 9 blocks without a tick) */
    uint32_t catchup_slices;  /* extra 160 ms slices rendered while lead was low */
    uint32_t queued;          /* blocks currently in the chain */
    uint32_t last_tick_slices;/* slices the last ra_out_tick rendered (>1 = catching up) */
    uint32_t source_done;     /* pull returned end-of-source (queue drains to the end) */
    uint32_t links, unknown_links, min_link_frames; /* current start through next seek */
} ra_out_stats_t;

/* Cumulative counters since app start (never reset by start/stop). */
void ra_out_get_stats(ra_out_stats_t *out);

#ifdef __cplusplus
}
#endif
#endif /* RA_AUDIO_OUT_H */
