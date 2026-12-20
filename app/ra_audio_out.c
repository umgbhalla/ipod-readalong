/*
 * ra_audio_out.c — RetailOS SFX PCM chain output for ReadAlong.
 *
 * Adapted from entrain's platform/audio_device.c, which is proven on the
 * iPod nano 7: three 7056-frame LPCM blocks plus one quiet block, chain
 * descriptors built by hand (type 0 = LPCM, 16-bit stereo at `rate`),
 * handed to the OS SFX voice engine. Key mechanics copied from entrain:
 *
 *   - descriptor+0x54 is the NEXT pointer the voice's completion handler
 *     follows inside the audio task (sample-exact joins);
 *   - descriptor+0x64 is the OS's "voice holds this buffer" flag;
 *   - descriptor+0x34 is stated in ms computed against the mixer's OUTPUT
 *     rate (voice+0x0c) so that voice+0x48 ends up holding exactly the
 *     block's frame count;
 *   - pause/stop fade the not-yet-read tail of the sounding block in place
 *     (wall clock is used ONLY here, to stay ahead of the read cursor) and
 *     pause loops a silent block on itself so the voice chain / DAC stays
 *     up;
 *   - the first block after play() has its voice+0x48 patched directly
 *     because the mixer rate is only known once a live voice exists.
 *
 * ReadAlong additions on top of entrain:
 *   - position (ra_out_get_pos) reads voice+0x48 as the authoritative
 *     in-block progress; no wall clock is used for position;
 *   - buffers still held by a fading voice are parked in SLOT_DRAINING and
 *     never overwritten until the OS clears desc+0x64, so a seek/pause can
 *     restart audio immediately without mixing stale samples;
 *   - buffers are OS heap blocks guarded with hb_os_heap_largest(), freed
 *     only when no voice holds a descriptor, and freed from the
 *     hb_shared->prepare_unload hook when the resident unloads the app.
 */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_shared.h"
#include "ra_audio_out.h"
#include <stddef.h>

/* ---- RetailOS SFX entry points (entrain / research §3) ------------------- */

#ifndef SFX_CTOR_ADDR
#define SFX_CTOR_ADDR        (0x08417efcu | 1u)
#define SFX_DTOR_ADDR        (0x0807565cu | 1u)  /* non-deleting destructor */
#define SFX_PLAYER_INST_ADDR (0x08417eb8u | 1u)
#define SFX_PLAYER_PLAY_ADDR (0x0841828cu | 1u)
#endif

/* SoundEffectDescriptor layout (ctor 0x08417efc, setSource 0x0862fd24). */
#define SFX_OFF_BUF_A    0x04
#define SFX_OFF_BUF_B    0x08
#define SFX_OFF_BUF_LEN  0x0C
#define SFX_OFF_TYPE     0x10   /* 0 = linear PCM */
#define SFX_OFF_RATE     0x14
#define SFX_OFF_CHANNELS 0x18
#define SFX_OFF_BITS     0x1C
#define SFX_OFF_VOLUME   0x24
#define SFX_OFF_DURATION 0x34   /* ms -> voice+0x48 = ms * out_rate / 1000 */
#define SFX_OFF_TRIM_LO  0x38
#define SFX_OFF_TRIM_HI  0x3C
#define SFX_OFF_VOICE    0x48   /* setSource writes the voice pointer here */
#define SFX_OFF_PLAYMODE 0x51
#define SFX_OFF_FLAGS    0x52
#define SFX_OFF_NEXT     0x54   /* NEXT descriptor followed at buffer end */
#define SFX_OFF_PLAYING  0x64   /* OS: 1 while a voice holds this descriptor */

#define SFX_TYPE_LPCM 0

/* voice object field: remaining-sample counter, written by setSource and
 * decremented by each mixer pass. */
#define VOICE_OFF_RATE     0x0C
#define VOICE_OFF_REMAIN   0x48

/* ---- block geometry ------------------------------------------------------ */

/* 7056 frames @ 22050 Hz = 320 ms exactly; 44100 -> 160 ms, 48000 -> 147 ms. */
#define BLOCK_FRAMES 7056u
#define QUIET_FRAMES 7056u
#define SLOTS        3
/* One tick renders at most 1764 frames (80 ms @ 22050): four slices per block
 * so decoding never hitches the UI. */
#define CHUNK_FRAMES 1764u

#define FADE_MS   80u
#define SAFETY_MS 250u

/* Grace before an unheld draining slot may be reused (covers a stale voice
 * transition racing the tick). */
#define DRAIN_GRACE_MS 30u
/* A queued head that no voice has picked up for this long is restarted. */
#define ORPHAN_GRACE_MS 100u

#define RESERVE_MARGIN (128u * 1024u)
#define PCM_BLOCK_BYTES (BLOCK_FRAMES * 4u)  /* stereo int16 */

/* Mixer output rate range accepted from voice+0x0c. */
#define OUT_RATE_MIN 8000u
#define OUT_RATE_MAX 192000u

typedef void *(*sfx_ctor_t)(void *self);
typedef void *(*sfx_player_inst_t)(void);
typedef void  (*sfx_player_play_t)(void *player, void *desc,
                                   void *cb, void *cbdata);

/* ---- state --------------------------------------------------------------- */

#define SLOT_FREE     0   /* unused, may be rendered into */
#define SLOT_BUILD    1   /* part-rendered */
#define SLOT_READY    2   /* rendered, not yet handed over */
#define SLOT_QUEUED   3   /* in the chain: sounding or waiting its turn */
#define SLOT_DRAINING 4   /* dropped but a fading voice may still read it */

typedef struct {
    uint8_t  desc[0x80];
    int16_t *pcm;
    uint32_t frames;
    uint32_t fill;
    uint8_t  state;
    bool     constructed;    /* owns the OS helper at desc+0x74 */
    bool     seen_playing;   /* OS had it: desc+0x64 was seen set */
    bool     pending_quiet;  /* enqueued behind the quiet loop; may start late */
    bool     counter_ok;     /* desc+0x34 / voice+0x48 hold the frame count */
    bool     hw_seen;        /* voice+0x48 was read successfully for this block */
    uint32_t drain_since;
} slot_t;

static slot_t g_slot[SLOTS];
static slot_t g_quiet;

static uint8_t g_q[SLOTS];        /* FIFO of slot indices in chain order */
static uint8_t g_qn;

static uint32_t g_rate = 22050u;  /* descriptor sample rate (device frames/s) */
static uint32_t g_out_rate;       /* mixer output rate learned from voice+0x0c */

static uint64_t g_frames_done;    /* frames of blocks the OS has FINISHED */
static uint32_t g_head_start_ms;  /* wall clock when head first handed over */
static uint32_t g_head_enq_ms;    /* wall clock when head became head */
static uint32_t g_last_tick_ms;

static ra_out_pull_fn s_pull;
static void          *s_pull_ctx;
static bool           s_source_done;
static bool           g_active;      /* pull attached, playing */
static bool           g_paused;
static bool           g_finished;    /* source drained and queue empty */
static bool           g_starved;     /* queued blocks were dropped after stall */
static bool           g_quiet_armed; /* quiet block is chained to itself */
static bool           g_fade_in;     /* next block handed over ramps up */
static bool           g_duration_bad;/* OS padded blocks: stop stating ms */
static uint8_t        g_overrun;
static bool           g_free_pending;
static bool           s_initialized;
static uint32_t       g_last_tick_valid;
static uint32_t       g_quiet_dead_since;
static int            g_volume;
static ra_out_hook_fn g_pre_unload;

/* hw position trace latches (never spam) */
static bool     g_hwpos_logged;
static bool     g_hwmiss_logged;
static uint32_t g_hwpos_miss;
static bool     g_unload_wait_logged;

/* ---- small helpers ------------------------------------------------------- */

static uint32_t ms_to_frames(uint32_t ms)
{
    return (uint32_t)(((uint64_t)g_rate * (uint64_t)ms) / 1000u);
}

static uint32_t block_ms(void)
{
    return (uint32_t)(((uint64_t)BLOCK_FRAMES * 1000u) / g_rate);
}

static uint32_t os_volume(void)
{
    int v = g_volume;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return (0x7fffu * (uint32_t)v) / 100u;
}

/* What descriptor+0x34 must hold so voice+0x48 ends up equal to `frames`:
 * setSource computes ms * out_rate / 1000 against the MIXER's output rate.
 * Only a value that inverts exactly is used; 0 is the safe fallback. */
static uint32_t duration_ms(uint32_t frames)
{
    if (g_duration_bad || !g_out_rate || !frames) return 0;
    uint32_t num = frames * 1000u;
    if (num % g_out_rate) return 0;
    uint32_t ms = num / g_out_rate;
    if ((ms * g_out_rate) / 1000u != frames) return 0;
    return ms;
}

static void learn_rate(const slot_t *s)
{
    if (g_out_rate) return;
    uint32_t v = *(volatile const uint32_t *)(s->desc + SFX_OFF_VOICE);
    if (!v || (v & 3u) || v < 0x08000000u || v >= 0x10000000u) return;
    uint32_t r = *(volatile const uint32_t *)(uintptr_t)(v + VOICE_OFF_RATE);
    if (r >= OUT_RATE_MIN && r <= OUT_RATE_MAX) g_out_rate = r;
}

/* ---- descriptors --------------------------------------------------------- */

static void desc_build(slot_t *s)
{
    uint8_t *d = s->desc;
    /* The constructor allocates an OS helper. Re-running it per handoff
     * leaks that helper. Keep it until all voices have released the slot. */
    if (!s->constructed) {
        ((sfx_ctor_t)SFX_CTOR_ADDR)(d);
        s->constructed = true;
    }
    *(volatile uint32_t *)(d + 0x40) = 0;  /* source frames on take */
    *(volatile uint32_t *)(d + SFX_OFF_VOICE) = 0;

    *(volatile uint32_t *)(d + SFX_OFF_BUF_A)    = (uint32_t)(uintptr_t)s->pcm;
    *(volatile uint32_t *)(d + SFX_OFF_BUF_B)    = (uint32_t)(uintptr_t)s->pcm;
    *(volatile uint32_t *)(d + SFX_OFF_BUF_LEN)  = s->frames * 4u;
    d[SFX_OFF_TYPE] = SFX_TYPE_LPCM;
    *(volatile uint32_t *)(d + SFX_OFF_RATE)     = g_rate;
    *(volatile uint32_t *)(d + SFX_OFF_CHANNELS) = 2;
    *(volatile uint32_t *)(d + SFX_OFF_BITS)     = 16;
    *(volatile uint32_t *)(d + SFX_OFF_TRIM_LO)  = 0;
    *(volatile uint32_t *)(d + SFX_OFF_TRIM_HI)  = 0;
    uint32_t dms = duration_ms(s->frames);
    *(volatile uint32_t *)(d + SFX_OFF_DURATION) = dms;
    s->counter_ok = (dms != 0);
    *(volatile uint32_t *)(d + SFX_OFF_VOLUME)   = os_volume();
    d[SFX_OFF_PLAYMODE] = 1;
    d[SFX_OFF_FLAGS] = 0;
    *(volatile uint32_t *)(d + SFX_OFF_NEXT) = 0;
    d[SFX_OFF_PLAYING] = 0;
}

/* Write the block's frame count straight into voice+0x48 for the first block
 * whose descriptor had to go out before the mixer rate was known. Only done
 * when the OS counter is not already initialised by setSource. */
static void patch_counter(slot_t *b)
{
    if (b->counter_ok || !g_out_rate || !b->frames) return;
    uint32_t v = *(volatile uint32_t *)(b->desc + SFX_OFF_VOICE);
    if (!v || (v & 3u) || v < 0x08000000u || v >= 0x10000000u) return;
    if (!duration_ms(b->frames)) return;
    *(volatile uint32_t *)(uintptr_t)(v + VOICE_OFF_REMAIN) = b->frames;
    b->counter_ok = true;
}

static bool desc_playing(const slot_t *s)
{
    return *(volatile const uint8_t *)(s->desc + SFX_OFF_PLAYING) != 0;
}

static void desc_chain(slot_t *s, slot_t *next)
{
    *(volatile uint32_t *)(s->desc + SFX_OFF_NEXT) =
        next ? (uint32_t)(uintptr_t)next->desc : 0u;
}

/* ---- buffers (OS heap, guarded) ------------------------------------------ */

static bool reserve(int16_t **pcm, uint32_t bytes)
{
    if (*pcm) return true;
    /* hb_os_alloc is the nothrow allocator, but keep entrain's margin: the OS
     * allocator panics if it fails, and starting playback must never reboot. */
    if (hb_os_heap_largest() < bytes + RESERVE_MARGIN) return false;
    *pcm = (int16_t *)hb_os_alloc(bytes);
    return *pcm != (int16_t *)0;
}

static bool buffers_ready(void)
{
    for (int i = 0; i < SLOTS; i++)
        if (!reserve(&g_slot[i].pcm, PCM_BLOCK_BYTES)) return false;
    if (!reserve(&g_quiet.pcm, PCM_BLOCK_BYTES)) return false;
    for (uint32_t i = 0; i < QUIET_FRAMES * 2u; i++) g_quiet.pcm[i] = 0;
    g_quiet.frames = QUIET_FRAMES;
    return true;
}

static bool any_voice_busy(void)
{
    for (int i = 0; i < SLOTS; i++)
        if (g_slot[i].pcm && desc_playing(&g_slot[i])) return true;
    if (g_quiet.pcm && desc_playing(&g_quiet)) return true;
    return false;
}

static void desc_destroy(slot_t *s)
{
    if (!s->constructed) return;
    /* 0x08075664 frees +8 for file-backed effects. Our PCM is borrowed
     * from the slot and must only be released by hb_os_free below. */
    *(volatile uint32_t *)(s->desc + SFX_OFF_BUF_B) = 0;
    ((sfx_ctor_t)SFX_DTOR_ADDR)(s->desc);
    s->constructed = false;
}

static void free_buffers(void)
{
    desc_destroy(&g_quiet);
    for (int i = 0; i < SLOTS; i++) {
        desc_destroy(&g_slot[i]);
        if (g_slot[i].pcm) {
            hb_os_free(g_slot[i].pcm);
            g_slot[i].pcm = 0;
        }
        g_slot[i].state = SLOT_FREE;
        g_slot[i].fill = 0;
        g_slot[i].frames = 0;
        g_slot[i].seen_playing = false;
        g_slot[i].pending_quiet = false;
        g_slot[i].counter_ok = false;
        g_slot[i].hw_seen = false;
    }
    if (g_quiet.pcm) {
        hb_os_free(g_quiet.pcm);
        g_quiet.pcm = 0;
    }
    g_quiet.frames = 0;
    g_qn = 0;
    g_quiet_armed = false;
    g_quiet_dead_since = 0;
}

static void try_free_buffers(void)
{
    if (!g_free_pending) return;
    if (any_voice_busy()) return;
    free_buffers();
    g_free_pending = false;
}

/* ---- rendering ----------------------------------------------------------- */

/* Render one slice into slot idx. Returns true once the slot is READY. */
static bool build_step(int idx)
{
    slot_t *b = &g_slot[idx];
    if (b->state == SLOT_READY) return true;
    if (b->state != SLOT_FREE && b->state != SLOT_BUILD) return false;
    if (!s_pull || s_source_done) return false;

    b->state = SLOT_BUILD;

    uint32_t want = BLOCK_FRAMES - b->fill;
    if (want > CHUNK_FRAMES) want = CHUNK_FRAMES;

    uint32_t got = s_pull(b->pcm + (size_t)b->fill * 2u, want, s_pull_ctx);
    if (got > want) got = want;

    if (got == 0) {
        /* Source ended (or failed) part-way: play the real audio we have. */
        s_source_done = true;
        if (b->fill == 0) { b->state = SLOT_FREE; return false; }
        b->frames = b->fill;
        b->fill = 0;
        b->state = SLOT_READY;
        return true;
    }

    b->fill += got;
    if (b->fill < BLOCK_FRAMES) return false;

    b->frames = BLOCK_FRAMES;
    b->fill = 0;
    b->state = SLOT_READY;
    return true;
}

/* Render a whole block synchronously (only when starting/resuming, where
 * there is no lead time to spread the work over). */
static bool build_now(int idx)
{
    g_slot[idx].fill = 0;
    g_slot[idx].state = SLOT_FREE;
    for (int guard = 0; guard < 64; guard++)
        if (build_step(idx)) return true;
    return false;
}

static void fade_in_head(slot_t *b)
{
    uint32_t fade = ms_to_frames(FADE_MS);
    uint32_t n = fade < b->frames ? fade : b->frames;
    if (!n) return;
    for (uint32_t i = 0; i < n; i++) {
        int32_t g = (int32_t)((i * 4096u) / n);
        b->pcm[2 * i + 0] = (int16_t)((b->pcm[2 * i + 0] * g) >> 12);
        b->pcm[2 * i + 1] = (int16_t)((b->pcm[2 * i + 1] * g) >> 12);
    }
}

/* ---- handing blocks to the OS -------------------------------------------- */

static void enqueue(int idx)
{
    slot_t *b = &g_slot[idx];
    b->state = SLOT_QUEUED;
    b->seen_playing = false;
    b->pending_quiet = false;
    b->hw_seen = false;
    g_q[g_qn++] = (uint8_t)idx;
    if (g_qn == 1) g_head_enq_ms = hb_time_uptime_ms();
}

/* Start a fresh voice on a READY slot (first block, or after the chain ran
 * dry). Only this path and the quiet handoff ever call play(). */
static bool play_slot(int idx)
{
    slot_t *b = &g_slot[idx];
    if (b->state != SLOT_READY || !b->pcm || !b->frames) return false;

    if (g_fade_in) { fade_in_head(b); g_fade_in = false; }
    desc_build(b);

    void *player = ((sfx_player_inst_t)SFX_PLAYER_INST_ADDR)();
    if (!player) return false;
    ((sfx_player_play_t)SFX_PLAYER_PLAY_ADDR)(player, b->desc,
                                              (void *)0, (void *)0);
    learn_rate(b);
    patch_counter(b);
    enqueue(idx);
    g_head_start_ms = hb_time_uptime_ms();
    g_head_enq_ms = g_head_start_ms;
    return true;
}

/* Link a READY slot onto the tail of the chain. The voice picks it up in its
 * completion handler with no gap. */
static bool chain_slot(int idx)
{
    slot_t *b = &g_slot[idx];
    if (b->state != SLOT_READY || !g_qn) return false;

    if (g_fade_in) { fade_in_head(b); g_fade_in = false; }
    desc_build(b);
    desc_chain(&g_slot[g_q[g_qn - 1]], b);
    enqueue(idx);
    return true;
}

/* Re-start the voice on an already-queued head that never got picked up
 * (e.g. a quiet handoff raced with the quiet voice tearing down). */
static void restart_head(uint32_t now)
{
    if (!g_qn) return;
    slot_t *b = &g_slot[g_q[0]];
    if (b->state != SLOT_QUEUED || !b->pcm || !b->frames) return;

    if (g_fade_in) { fade_in_head(b); g_fade_in = false; }
    desc_build(b);
    void *player = ((sfx_player_inst_t)SFX_PLAYER_INST_ADDR)();
    if (!player) return;
    ((sfx_player_play_t)SFX_PLAYER_PLAY_ADDR)(player, b->desc, (void *)0, (void *)0);
    learn_rate(b);
    patch_counter(b);
    b->seen_playing = false;
    b->pending_quiet = false;
    b->hw_seen = false;
    g_head_start_ms = now;
    g_head_enq_ms = now;
}

/* Fade the sounding block to zero in place ahead of the play cursor and break
 * every chain link. The voice reads our buffer live, so rewriting the part it
 * has not reached yet takes effect within a fade. Wall clock is used ONLY to
 * find that write cursor, never for position. */
static void silence_now(void)
{
    if (!g_qn) return;
    uint32_t now = hb_time_uptime_ms();
    uint32_t safety = ms_to_frames(SAFETY_MS);
    uint32_t fade = ms_to_frames(FADE_MS);

    for (uint8_t i = 0; i < g_qn; i++) {
        slot_t *b = &g_slot[g_q[i]];
        desc_chain(b, (slot_t *)0);

        if (i > 0) {
            /* Queued but not reached yet: zero outright. */
            for (uint32_t k = 0; k < b->frames * 2u; k++) b->pcm[k] = 0;
            continue;
        }

        bool sounding = b->seen_playing || desc_playing(b);
        uint32_t from;
        if (sounding) {
            from = ms_to_frames(now - g_head_start_ms) + safety;
        } else if (b->pending_quiet) {
            /* Still behind the quiet loop, not sounding yet: if the voice is
             * about to pick it up it must hear silence. */
            from = 0;
        } else {
            continue;
        }
        if (from >= b->frames) continue;

        uint32_t n = fade;
        if (from + n > b->frames) n = b->frames - from;
        if (n > 0) {
            for (uint32_t k = 0; k < n; k++) {
                uint32_t j = from + k;
                int32_t g = 4096 - (int32_t)((k * 4096u) / n);
                b->pcm[2 * j + 0] = (int16_t)((b->pcm[2 * j + 0] * g) >> 12);
                b->pcm[2 * j + 1] = (int16_t)((b->pcm[2 * j + 1] * g) >> 12);
            }
        }
        for (uint32_t j = from + n; j < b->frames; j++) {
            b->pcm[2 * j + 0] = 0;
            b->pcm[2 * j + 1] = 0;
        }
    }
}

static void play_quiet_direct(void)
{
    void *player = ((sfx_player_inst_t)SFX_PLAYER_INST_ADDR)();
    if (!player) return;
    ((sfx_player_play_t)SFX_PLAYER_PLAY_ADDR)(player, g_quiet.desc,
                                              (void *)0, (void *)0);
    learn_rate(&g_quiet);
}

/* Loop the silent block on itself so the voice chain and DAC stay alive while
 * paused. Never rebuilds a descriptor a live voice still holds. */
static void arm_quiet(void)
{
    if (!g_quiet.pcm) return;
    uint32_t now = hb_time_uptime_ms();

    if (g_quiet_armed) {
        if (desc_playing(&g_quiet)) { g_quiet_dead_since = 0; return; }
        /* Either the completion handler is between self-rearms (microseconds)
         * or the quiet voice died. Wait a little before starting a replacement
         * so we never put two voices on the same descriptor. */
        if (g_quiet_dead_since == 0) { g_quiet_dead_since = now ? now : 1u; return; }
        if (now - g_quiet_dead_since < 100u) return;
        g_quiet_dead_since = 0;
        desc_build(&g_quiet);
        desc_chain(&g_quiet, &g_quiet);
        play_quiet_direct();
        return;
    }

    if (desc_playing(&g_quiet)) {
        /* A released quiet voice is finishing its final loop (or a handoff
         * missed): make sure it cannot loop forever, retry when it clears. */
        desc_chain(&g_quiet, (slot_t *)0);
        return;
    }

    desc_build(&g_quiet);
    desc_chain(&g_quiet, &g_quiet);
    play_quiet_direct();
    g_quiet_armed = true;
    g_quiet_dead_since = 0;
}

static void release_quiet(void)
{
    g_quiet_dead_since = 0;
    if (!g_quiet.pcm) { g_quiet_armed = false; return; }
    /* Always clear NEXT: if the quiet voice is still alive it will finish its
     * current loop and stop instead of handing off to a recycled slot. */
    desc_chain(&g_quiet, (slot_t *)0);
    g_quiet_armed = false;
}

/* Drop every queued block. A head that a voice may still be reading (faded
 * silent) is parked in SLOT_DRAINING until the OS clears its flag; the other
 * queued blocks were never picked up and become FREE immediately. */
static void drop_queue(void)
{
    uint32_t now = hb_time_uptime_ms();
    for (uint8_t i = 0; i < g_qn; i++) {
        slot_t *b = &g_slot[g_q[i]];
        desc_chain(b, (slot_t *)0);
        if (i == 0 && (desc_playing(b) || b->pending_quiet)) {
            b->state = SLOT_DRAINING;
            b->drain_since = now;
            b->pending_quiet = false;
        } else {
            b->state = SLOT_FREE;
            b->fill = 0;
            b->frames = 0;
            b->seen_playing = false;
            b->pending_quiet = false;
            b->counter_ok = false;
            b->hw_seen = false;
        }
    }
    g_qn = 0;
}

static void reclaim_draining(uint32_t now)
{
    for (int i = 0; i < SLOTS; i++) {
        slot_t *b = &g_slot[i];
        if (b->state != SLOT_DRAINING) continue;
        if (desc_playing(b)) continue;
        if (now - b->drain_since < DRAIN_GRACE_MS) continue;
        b->state = SLOT_FREE;
        b->fill = 0;
        b->frames = 0;
        b->seen_playing = false;
        b->pending_quiet = false;
        b->counter_ok = false;
        b->hw_seen = false;
    }
}

/* Retire blocks the OS has finished, oldest first. The OS's own flag is the
 * truth: set by setSource when a voice takes a descriptor, cleared by the
 * completion handler when the buffer has played out. */
static void retire_finished(uint32_t now)
{
    while (g_qn) {
        slot_t *h = &g_slot[g_q[0]];
        if (desc_playing(h)) {
            if (!h->seen_playing) {
                h->seen_playing = true;
                h->pending_quiet = false;
                learn_rate(h);
                patch_counter(h);
            }
            break;
        }
        if (!h->seen_playing) break;

        /* Overrun check copied from entrain: if stated durations cause the OS
         * to pad blocks with silence, stop stating them. */
        if (!g_duration_bad && duration_ms(h->frames)) {
            uint32_t expect = (uint32_t)(((uint64_t)h->frames * 1000u) / g_rate);
            uint32_t took = now - g_head_start_ms;
            if (took > expect + expect / 2u) {
                if (++g_overrun >= 2) g_duration_bad = true;
            } else {
                g_overrun = 0;
            }
        }

        /* If the voice counter never read back for this block, count a miss
         * for the one-shot RAHWERR breadcrumb. */
        if (!h->hw_seen && !g_hwpos_logged && g_out_rate && h->counter_ok) {
            if (++g_hwpos_miss >= 2u && !g_hwmiss_logged) {
                g_hwmiss_logged = true;
                hb_trace_log("RAHWERR", g_out_rate, g_hwpos_miss);
            }
        }

        uint32_t played = h->frames;
        h->state = SLOT_FREE;
        h->fill = 0;
        h->frames = 0;
        h->seen_playing = false;
        h->pending_quiet = false;
        h->counter_ok = false;
        h->hw_seen = false;
        g_frames_done += played;      /* this block really has played */
        for (uint8_t i = 1; i < g_qn; i++) g_q[i - 1] = g_q[i];
        g_qn--;
        g_head_start_ms = now;
        g_head_enq_ms = now;
    }
}

/* ---- unload hook --------------------------------------------------------- */

static int out_prepare_unload(void)
{
    if (g_pre_unload) g_pre_unload();

    if (s_initialized) {
        silence_now();
        drop_queue();
        release_quiet();
        s_pull = 0;
        s_pull_ctx = 0;
        s_source_done = false;
        g_active = false;
        g_paused = false;
        g_finished = false;
        g_starved = false;
        if (any_voice_busy()) {
            g_free_pending = true;
            if (!g_unload_wait_logged) {
                g_unload_wait_logged = true;
                hb_trace_log("RAUNLD", 0, 0);
            }
            return 0;
        }
        free_buffers();
        g_free_pending = false;
    }
    g_unload_wait_logged = false;
    hb_trace_log("RAUNLD", 1, 0);
    return 1;
}

/* ---- interface ----------------------------------------------------------- */

int ra_out_init(void)
{
    if (!s_initialized) {
        s_initialized = true;
        g_rate = 22050u;
        g_volume = 100;
        g_last_tick_ms = hb_time_uptime_ms();
        g_last_tick_valid = 1;
    }
    if (hb_shared) hb_shared->prepare_unload = out_prepare_unload;
    return 1;
}

void ra_out_set_pre_unload(ra_out_hook_fn fn)
{
    g_pre_unload = fn;
}

int ra_out_acquire(uint32_t sample_rate)
{
    if (!s_initialized) ra_out_init();
    if (sample_rate < 8000u || sample_rate > 48000u) return 0;
    g_rate = sample_rate;
    if (!buffers_ready()) return 0;
    g_free_pending = false;   /* reuse the buffers; draining slots stay parked */
    g_last_tick_ms = hb_time_uptime_ms();
    g_last_tick_valid = 1;
    return 1;
}

static int find_free_slot_wait(void)
{
    /* Normally a FREE slot exists immediately (3 slots, at most 1-2 parked as
     * DRAINING). If rapid seeks parked all of them, wait (bounded) for the
     * faded voices to release their descriptors. */
    uint32_t start = hb_time_uptime_ms();
    for (;;) {
        uint32_t now = hb_time_uptime_ms();
        reclaim_draining(now);
        for (int i = 0; i < SLOTS; i++)
            if (g_slot[i].state == SLOT_FREE && g_slot[i].pcm) return i;
        if (now - start > 450u) return -1;
    }
}

int ra_out_start(uint32_t sample_rate, ra_out_pull_fn pull, void *ctx,
                 int fade_in)
{
    if (!pull) return 0;
    if (!s_initialized) ra_out_init();
    if (!ra_out_acquire(sample_rate)) return 0;

    /* Fade out and detach whatever was playing; its slot drains silently. */
    silence_now();
    drop_queue();

    s_pull = pull;
    s_pull_ctx = ctx;
    s_source_done = false;
    g_frames_done = 0;
    g_overrun = 0;
    g_fade_in = fade_in ? true : false;
    g_paused = false;
    g_active = true;
    g_finished = false;
    g_starved = false;
    g_last_tick_ms = hb_time_uptime_ms();
    g_last_tick_valid = 1;

    for (int i = 0; i < SLOTS; i++) {
        if (g_slot[i].state == SLOT_READY || g_slot[i].state == SLOT_BUILD) {
            g_slot[i].state = SLOT_FREE;
            g_slot[i].fill = 0;
            g_slot[i].frames = 0;
        }
    }

    int idx = find_free_slot_wait();
    if (idx < 0) {
        s_pull = 0;
        s_pull_ctx = 0;
        g_active = false;
        release_quiet();
        hb_trace_log("RAERR", 6, 0);
        return 0;
    }

    if (!build_now(idx)) {
        /* Nothing to play: immediate end-of-source or decode failure. */
        s_pull = 0;
        s_pull_ctx = 0;
        s_source_done = true;
        g_active = false;
        g_finished = true;
        release_quiet();
        return 1;
    }

    if (g_quiet_armed) {
        /* Hand over from the looping quiet block instead of starting a second
         * voice on top of it. If the handoff is ever missed, the tick's orphan
         * check restarts the head after ORPHAN_GRACE_MS. */
        slot_t *b = &g_slot[idx];
        if (g_fade_in) { fade_in_head(b); g_fade_in = false; }
        desc_build(b);
        desc_chain(&g_quiet, b);
        enqueue(idx);
        b->pending_quiet = true;
        g_quiet_armed = false;
        g_head_start_ms = hb_time_uptime_ms();
        g_head_enq_ms = g_head_start_ms;
    } else {
        release_quiet();   /* clear any stale quiet NEXT */
        if (!play_slot(idx)) {
            s_pull = 0;
            s_pull_ctx = 0;
            g_active = false;
            release_quiet();
            hb_trace_log("RAERR", 6, 1);
            return 0;
        }
    }
    return 1;
}

void ra_out_pause(void)
{
    if (!s_initialized) return;
    silence_now();
    drop_queue();
    s_pull = 0;
    s_pull_ctx = 0;
    s_source_done = false;
    g_active = false;
    g_paused = true;
    g_finished = false;
    g_starved = false;
    arm_quiet();
}

void ra_out_stop(void)
{
    if (!s_initialized) return;
    silence_now();
    drop_queue();
    release_quiet();
    s_pull = 0;
    s_pull_ctx = 0;
    s_source_done = false;
    g_active = false;
    g_paused = false;
    g_finished = false;
    g_starved = false;
}

void ra_out_close(void)
{
    if (!s_initialized) return;
    silence_now();
    drop_queue();
    release_quiet();
    s_pull = 0;
    s_pull_ctx = 0;
    s_source_done = false;
    g_active = false;
    g_paused = false;
    g_finished = false;
    g_starved = false;
    g_free_pending = true;
    try_free_buffers();
}

int ra_out_voices_busy(void)
{
    return any_voice_busy() ? 1 : 0;
}

int ra_out_finished(void)
{
    return g_finished ? 1 : 0;
}

int ra_out_take_starved(uint64_t *completed_frames)
{
    if (!g_starved) return 0;
    g_starved = false;
    if (completed_frames) *completed_frames = g_frames_done;
    g_frames_done = 0;
    return 1;
}

void ra_out_tick(void)
{
    if (!s_initialized) return;
    uint32_t now = hb_time_uptime_ms();
    uint32_t since = g_last_tick_valid ? (now - g_last_tick_ms) : 0u;
    g_last_tick_ms = now;
    g_last_tick_valid = 1;

    reclaim_draining(now);

    if (g_free_pending && !g_active && !g_paused) {
        try_free_buffers();
        return;
    }
    if (!g_active && !g_paused) {
        if (g_qn) retire_finished(now);
        return;
    }

    /* Retire blocks that really completed before deciding anything else. */
    retire_finished(now);

    /* Starved: the frame callback stopped (e.g. another app to the front).
     * Queued blocks are stale; drop them and let the player re-seek the
     * decoder to the last completed position. */
    if (g_active && g_qn && since > block_ms() * SLOTS * 3u) {
        release_quiet();
        drop_queue();
        g_fade_in = true;
        g_starved = true;
        return;
    }

    /* A queued head no voice has picked up: restart it (covers a missed
     * chain/handoff race). */
    if (g_active && g_qn) {
        slot_t *h = &g_slot[g_q[0]];
        if (!h->seen_playing && !desc_playing(h) &&
            !(g_quiet.pcm && desc_playing(&g_quiet)) &&
            (now - g_head_enq_ms) >= ORPHAN_GRACE_MS) {
            release_quiet();
            g_fade_in = true;
            restart_head(now);
        }
    }

    if (g_paused) {
        arm_quiet();
        return;
    }
    if (!g_active) return;

    /* Build one slice into whichever slot is free/building, then hand over
     * anything READY. */
    int ready = -1;
    for (int i = 0; i < SLOTS; i++) {
        if (g_slot[i].state == SLOT_READY) { ready = i; break; }
        if (g_slot[i].state == SLOT_FREE || g_slot[i].state == SLOT_BUILD) {
            if (build_step(i)) ready = i;
            break;
        }
    }

    if (ready >= 0) {
        if (g_qn) {
            chain_slot(ready);
        } else {
            release_quiet();
            play_slot(ready);
        }
    }

    if (s_pull && s_source_done && !g_qn) {
        release_quiet();
        s_pull = 0;
        s_pull_ctx = 0;
        g_active = false;
        g_finished = true;
    }
}

void ra_out_get_pos(ra_out_pos_t *out)
{
    if (!out) return;
    out->rate = g_rate;
    out->completed_frames = 0;
    out->in_block_frames = 0;
    out->hw_pos_valid = 0;
    out->has_head = 0;
    if (!s_initialized) return;

    retire_finished(hb_time_uptime_ms());
    out->completed_frames = g_frames_done;
    if (!g_qn) return;
    out->has_head = 1;

    slot_t *h = &g_slot[g_q[0]];
    if (!h->frames || !h->counter_ok) return;
    if (!(h->seen_playing || desc_playing(h))) return;

    uint32_t v = *(volatile const uint32_t *)(h->desc + SFX_OFF_VOICE);
    if (!v || (v & 3u) || v < 0x08000000u || v >= 0x10000000u) return;

    int32_t rem = *(volatile const int32_t *)(uintptr_t)(v + VOICE_OFF_REMAIN);
    int32_t frm = (int32_t)h->frames;
    if (rem > frm || rem < -(frm + 2048)) return;

    int32_t prog = frm - rem;
    if (prog < 0) prog = 0;
    if (prog > frm) prog = frm;

    out->in_block_frames = (uint32_t)prog;
    out->hw_pos_valid = 1;
    h->hw_seen = true;
    if (!g_hwpos_logged) {
        g_hwpos_logged = true;
        hb_trace_log("RAHWPOS", (uint32_t)prog, h->frames);
    }
}
