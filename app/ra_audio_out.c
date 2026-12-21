/*
 * ra_audio_out.c — RetailOS SFX PCM chain output for ReadAlong.
 *
 * Adapted from entrain's platform/audio_device.c, which is proven on the
 * iPod nano 7: three 7056-frame LPCM blocks plus one quiet block, chain
 * descriptors built by hand (type 0 = 16-bit LPCM, mono or stereo),
 * handed to the OS SFX voice engine. Key mechanics copied from entrain:
 *
 *   - descriptor+0x54 is the NEXT pointer the voice's completion handler
 *     follows inside the audio task (sample-exact joins);
 *   - descriptor+0x64 is the OS's "voice holds this buffer" flag;
 *   - descriptor+0x34 stays zero. A positive duration adds a tail after
 *     the PCM runs out (RetailOS 39A10023, see docs/research/G1.md).
 *   - pause/stop fade the not-yet-read tail of the sounding block in place
 *     (wall clock is used ONLY here, to stay ahead of the read cursor) and
 *     pause loops a silent block on itself so the voice chain / DAC stays
 *     up.
 *
 * ReadAlong additions on top of entrain:
 *   - position (ra_out_get_pos) reads voice+0x50 as the authoritative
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
#include "ra_refill.h"
#include <stddef.h>

#ifndef RA_REFILL_WORKER
#define ra_refill_ms hb_time_uptime_ms
#elif !defined(RA_BUSY_WAIT_HOOK)
#define RA_BUSY_WAIT_HOOK() ra_refill_yield()
#endif

/* ---- RetailOS SFX entry points (entrain / research §3) ------------------- */

#ifndef SFX_CTOR_ADDR
#define SFX_CTOR_ADDR        (0x08417efcu | 1u)
#define SFX_DTOR_ADDR        (0x0807565cu | 1u)  /* non-deleting destructor */
#define SFX_PLAYER_INST_ADDR (0x08417eb8u | 1u)
#define SFX_PLAYER_PLAY_ADDR (0x0841828cu | 1u)
#endif

#ifndef RA_VOICE_RD32
#define RA_VOICE_RD32(v, off) (*(volatile const uint32_t *)(uintptr_t)((v) + (off)))
#endif
#ifndef RA_PTR32
#define RA_PTR32(p) ((uint32_t)(uintptr_t)(p))
#endif
#ifndef RA_SFX_DTOR
#define RA_SFX_DTOR(d) ((sfx_ctor_t)SFX_DTOR_ADDR)(d)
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
#define SFX_OFF_DURATION 0x34   /* extra mixer tail in ms */
#define SFX_OFF_TRIM_LO  0x38
#define SFX_OFF_TRIM_HI  0x3C
#define SFX_OFF_TAKEN    0x40   /* initial source frames latched by setSource */
#define SFX_OFF_VOICE    0x48   /* setSource writes the voice pointer here */
#define SFX_OFF_PLAYMODE 0x51
#define SFX_OFF_FLAGS    0x52
#define SFX_OFF_NEXT     0x54   /* NEXT descriptor followed at buffer end */
#define SFX_OFF_PLAYING  0x64   /* OS: 1 while a voice holds this descriptor */

#define SFX_TYPE_LPCM 0

/* voice object field: remaining-sample counter, written by setSource and
 * decremented by each mixer pass. */
#define VOICE_OFF_RATE     0x0C
#define VOICE_OFF_REMAIN   0x50
#define VOICE_OFF_DESC     0x78

/* ---- block geometry ------------------------------------------------------ */

/* 7056 frames @ 22050 Hz = 320 ms exactly; 44100 -> 160 ms, 48000 -> 147 ms. */
#define BLOCK_FRAMES 7056u
#define QUIET_FRAMES 882u    /* 40 ms at 22050 Hz, only while paused */
#define SLOTS        3
/* Complete a 320 ms block in two scheduled pulls, or one catch-up tick. */
#define CHUNK_FRAMES (BLOCK_FRAMES / 2u)

#define FADE_MS   80u
#define FADE_GUARD_MS 12u   /* 528 mixer samples at 44100 Hz */
#define FADE_OUT_MS    8u
#define SAFETY_MS    250u   /* fallback for an unverified read cursor */

/* Grace before an unheld draining slot may be reused (covers a stale voice
 * transition racing the tick). */
#define DRAIN_GRACE_MS 30u
/* A queued head that no voice has picked up for this long is restarted. */
#define ORPHAN_GRACE_MS 100u

#define RESERVE_MARGIN (128u * 1024u)
/* 39A10023 interpolates with a final look-ahead word at 0x08632574.
 * Keep it addressable, outside the advertised length (U3). */
#define PCM_BLOCK_BYTES ((BLOCK_FRAMES + 1u) * 4u)

/* Mixer output rate range accepted from voice+0x0c. */
#define OUT_RATE_MIN 8000u
#define OUT_RATE_MAX 192000u

typedef void *(*sfx_ctor_t)(void *self);
typedef void *(*sfx_player_inst_t)(void);
typedef void  (*sfx_player_play_t)(void *player, void *desc,
                                   void *cb, void *cbdata);

/* Firmware access points. On the device these expand to exactly the direct
 * fixed-address calls / 32-bit pointer stores used since the first build. The
 * host test (app/tests, -DRA_HOST_TEST) pre-defines them to a simulated SFX
 * voice engine so this file runs unchanged on a 64-bit Mac. Voice objects are
 * only ever read (RA_VOICE_RD32): this file never writes a voice field. */
#ifndef RA_SFX_CTOR
#define RA_SFX_CTOR(d)           ((sfx_ctor_t)SFX_CTOR_ADDR)(d)
#endif
#ifndef RA_SFX_PLAYER_INST
#define RA_SFX_PLAYER_INST()     ((sfx_player_inst_t)SFX_PLAYER_INST_ADDR)()
#endif
#ifndef RA_SFX_PLAY
#define RA_SFX_PLAY(p, d)        ((sfx_player_play_t)SFX_PLAYER_PLAY_ADDR)((p), (d), (void *)0, (void *)0)
#endif
#ifndef RA_BUSY_WAIT_HOOK
#define RA_BUSY_WAIT_HOOK()      ((void)0)
#endif

/* Below two blocks, use the rest of this tick to restore the link before
 * lending the worker to storage. Never start an extra slice after 12 ms.
 * The one already in progress can finish later. See G2, recovery trial. */
#define LEAD_LOW_FRAMES   (BLOCK_FRAMES * 2u)
#define CATCHUP_SLICES    1
#define CATCHUP_BUDGET_US 12000u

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
    bool     hw_seen;        /* voice+0x50 was read successfully for this block */
    uint32_t last_progress;  /* completed pairs observed in this use of the slot */
    uint32_t drain_since;
} slot_t;

static slot_t g_slot[SLOTS];
static slot_t g_quiet;

static uint8_t g_q[SLOTS];        /* FIFO of slot indices in chain order */
static uint8_t g_qn;

static uint32_t g_rate = 22050u;  /* stream sample rate (logical frames/s) */
static bool g_mono;               /* 44100 Hz mono, two samples per 22050 Hz frame */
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
static bool           g_free_pending;
static bool           s_initialized;
static uint32_t       g_last_tick_valid;
static uint32_t       g_quiet_dead_since;
static int            g_volume;
static ra_out_hook_fn g_pre_unload;
static ra_out_hook_fn g_app_unload;

/* hw position trace latches (never spam) */
static bool     g_hwpos_logged;
static bool     g_hwmiss_logged;
static uint32_t g_hwpos_miss;
static bool     g_unload_wait_logged;

/* underrun / starve counters (cumulative since init; RAUND in ra_audio.c) */
static uint32_t g_underruns;      /* chain ran dry while playing, source not done */
static uint32_t g_starves;        /* long pump gaps with a nonempty queue */
static uint32_t g_catchup_slices; /* extra slices rendered by catch-up */
static uint32_t g_tick_slices;    /* slices rendered by the last tick */
static uint32_t g_prime_start_us;
static bool g_prime_pending;
static uint32_t g_links, g_unknown_links, g_min_link;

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

/* The voice may be reassigned to the next descriptor between loads. */
static uint32_t voice_of(const slot_t *s)
{
    uint32_t v = *(volatile const uint32_t *)(s->desc + SFX_OFF_VOICE);
    if ((v & 3u) || v < 0x08000000u || v > 0x0c000000u - 0x7cu) return 0;
    return v;
}

static uint32_t descriptor_frames(const slot_t *s)
{
    return s->frames * (s->desc[SFX_OFF_CHANNELS] == 1 ? 2u : 1u);
}

static bool source_taken(const slot_t *s)
{
    return s->frames && *(volatile const uint32_t *)(s->desc + SFX_OFF_TAKEN) == descriptor_frames(s);
}

static void learn_rate(const slot_t *s)
{
    if (g_out_rate) return;
    uint32_t voice = voice_of(s);
    if (!voice) return;
    uint32_t r = RA_VOICE_RD32(voice, VOICE_OFF_RATE);
    if (r >= OUT_RATE_MIN && r <= OUT_RATE_MAX) {
        g_out_rate = r;
        RA_TRACE("RARATE", *(const uint32_t *)(s->desc + SFX_OFF_RATE), r);
    }
}

/* ---- descriptors --------------------------------------------------------- */

static void desc_build(slot_t *s)
{
    uint8_t *d = s->desc;
    /* The constructor allocates an OS helper. Re-running it per handoff
     * leaks that helper. Keep it until all voices have released the slot. */
    if (!s->constructed) {
        RA_SFX_CTOR(d);
        s->constructed = true;
    }
    *(volatile uint32_t *)(d + SFX_OFF_TAKEN) = 0;  /* source frames on take */
    /* The OS clears this pointer on completion. Only +0x40 survives. */
    *(volatile uint32_t *)(d + SFX_OFF_VOICE) = 0;
    s->pcm[2u * s->frames] = s->pcm[2u * s->frames + 1u] = 0;

    *(volatile uint32_t *)(d + SFX_OFF_BUF_A)    = RA_PTR32(s->pcm);
    *(volatile uint32_t *)(d + SFX_OFF_BUF_B)    = RA_PTR32(s->pcm);
    *(volatile uint32_t *)(d + SFX_OFF_BUF_LEN)  = s->frames * 4u;
    d[SFX_OFF_TYPE] = SFX_TYPE_LPCM;
    *(volatile uint32_t *)(d + SFX_OFF_RATE)     = g_mono ? 44100u : g_rate;
    *(volatile uint32_t *)(d + SFX_OFF_CHANNELS) = g_mono ? 1u : 2u;
    *(volatile uint32_t *)(d + SFX_OFF_BITS)     = 16;
    *(volatile uint32_t *)(d + SFX_OFF_TRIM_LO)  = 0;
    *(volatile uint32_t *)(d + SFX_OFF_TRIM_HI)  = 0;
    *(volatile uint32_t *)(d + SFX_OFF_DURATION) = 0;
    *(volatile uint32_t *)(d + SFX_OFF_VOLUME)   = os_volume();
    d[SFX_OFF_PLAYMODE] = 1;
    d[SFX_OFF_FLAGS] = 0;
    *(volatile uint32_t *)(d + SFX_OFF_NEXT) = 0;
    d[SFX_OFF_PLAYING] = 0;
}

static bool desc_playing(const slot_t *s)
{
    return *(volatile const uint8_t *)(s->desc + SFX_OFF_PLAYING) != 0;
}

static void desc_chain(slot_t *s, slot_t *next)
{
    *(volatile uint32_t *)(s->desc + SFX_OFF_NEXT) =
        next ? RA_PTR32(next->desc) : 0u;
}

/* A voice has taken this descriptor at some point: it holds it now (+0x64),
 * or setSource latched its source count into +0x40 (desc_build zeroes it;
 * completion clears only +0x48/+0x64, G1.md). */
static bool desc_taken(const slot_t *s)
{
    return desc_playing(s) || source_taken(s);
}

/* The chain is FIFO: if any block queued behind the head has been taken by a
 * voice, the head was already consumed even if we never saw its flag set (it
 * played out during one UI stall longer than a block). */
static bool later_block_taken(void)
{
    for (uint8_t i = 1; i < g_qn; i++)
        if (desc_taken(&g_slot[g_q[i]])) return true;
    return false;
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
    RA_SFX_DTOR(s->desc);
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

/* Render one slice. Returns true once the slot is READY. */
static bool build_step(slot_t *b)
{
    if (b->state == SLOT_READY) return true;
    if (b->state != SLOT_FREE && b->state != SLOT_BUILD) return false;
    if (!s_pull || s_source_done) return false;

    b->state = SLOT_BUILD;

    uint32_t want = BLOCK_FRAMES - b->fill;
    if (want > CHUNK_FRAMES) want = CHUNK_FRAMES;

    uint32_t got = s_pull(b->pcm + (size_t)b->fill * 2u, want, s_pull_ctx);
    if (got > want) got = want;

    b->fill += got;
    if (got < want) {
        /* The player fills every request until EOF or an error. Publish
         * a partial tail now, without waiting another tick to ask for 0. */
        s_source_done = true;
        if (b->fill == 0) { b->state = SLOT_FREE; return false; }
    } else if (b->fill < BLOCK_FRAMES) return false;

    b->frames = b->fill;
    b->fill = 0;
    b->state = SLOT_READY;
    return true;
}

/* Render a whole block synchronously (only when starting/resuming, where
 * there is no lead time to spread the work over). */
static bool build_now(slot_t *b)
{
    b->fill = 0;
    b->state = SLOT_FREE;
    for (int guard = 0; guard < 64; guard++) {
        if (build_step(b)) return true;
        if (s_source_done) break;
    }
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
    b->last_progress = 0;
    g_q[g_qn++] = (uint8_t)idx;
    if (g_qn == 1) g_head_enq_ms = ra_refill_ms();
    if (g_qn == 2 && g_prime_pending) {
        RA_TRACE("RAPRIME", hb_time_uptime_us() - g_prime_start_us, block_ms() * 1000u);
        g_prime_pending = false;
    }
}

/* Start a fresh voice on a READY slot (first block, or after the chain ran
 * dry). Only this path and the quiet handoff ever call play(). */
static bool play_slot(int idx)
{
    slot_t *b = &g_slot[idx];
    if (b->state != SLOT_READY || !b->pcm || !b->frames) return false;

    if (g_fade_in) { fade_in_head(b); g_fade_in = false; }
    desc_build(b);

    void *player = RA_SFX_PLAYER_INST();
    if (!player) return false;
    RA_SFX_PLAY(player, b->desc);
    learn_rate(b);
    enqueue(idx);
    g_head_start_ms = ra_refill_ms();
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
    /* Measure the old tail just before adding PCM, never after. */
    uint32_t lead = ra_out_confirmed_lead();
    desc_chain(&g_slot[g_q[g_qn - 1]], b);
    ++g_links;
    if (!lead) ++g_unknown_links;
    else if (lead < g_min_link) g_min_link = lead;
    enqueue(idx);
    return true;
}

/* Re-start the voice on an already-queued head that never got picked up
 * (e.g. a quiet handoff raced with the quiet voice tearing down). Never links
 * the new voice into a block another voice has already taken: that would put
 * two voices on one descriptor or replay audio that has played. */
static void restart_head(uint32_t now)
{
    if (!g_qn) return;
    slot_t *b = &g_slot[g_q[0]];
    if (b->state != SLOT_QUEUED || !b->pcm || !b->frames) return;

    if (g_fade_in) { fade_in_head(b); g_fade_in = false; }
    desc_build(b);
    /* desc_build cleared NEXT: keep the blocks already queued behind the
     * head linked, otherwise every following block would end up orphaned
     * and restarted one by one (a gap + fade per block). */
    if (g_qn > 1 && !desc_taken(&g_slot[g_q[1]])) desc_chain(b, &g_slot[g_q[1]]);
    void *player = RA_SFX_PLAYER_INST();
    if (!player) return;
    RA_SFX_PLAY(player, b->desc);
    learn_rate(b);
    b->seen_playing = false;
    b->pending_quiet = false;
    b->hw_seen = false;
    b->last_progress = 0;
    g_head_start_ms = now;
    g_head_enq_ms = now;
}

static int head_hw_progress(slot_t *h, uint32_t *prog);

/* The old voice may drain beside the new one. Unlink it and silence the
 * unread tail just beyond the verified cursor. Use the old conservative
 * time estimate only if the descriptor and counter cannot be matched.
 * After a long suspension that estimate could skip the entire block.
 * In that case the last verified progress is the recovery boundary. */
static void silence_now(bool suspended)
{
    if (!g_qn) return;
    uint32_t now = ra_refill_ms();

    for (uint8_t i = 0; i < g_qn; i++) {
        slot_t *b = &g_slot[g_q[i]];
        desc_chain(b, (slot_t *)0);

        uint32_t progress = b->last_progress;
        uint32_t from, fade;
        if (head_hw_progress(b, &progress) || (suspended && i == 0 && desc_playing(b))) {
            from = progress + ms_to_frames(FADE_GUARD_MS);
            fade = ms_to_frames(FADE_OUT_MS);
        } else if (i > 0 || (b->pending_quiet && !desc_playing(b))) {
            /* Never fade in speech that has not started. */
            for (uint32_t k = 0; k < b->frames * 2u; k++) b->pcm[k] = 0;
            continue;
        } else if (b->seen_playing || desc_playing(b)) {
            from = ms_to_frames(now - g_head_start_ms) + ms_to_frames(SAFETY_MS);
            fade = ms_to_frames(FADE_MS);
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
    void *player = RA_SFX_PLAYER_INST();
    if (!player) return;
    RA_SFX_PLAY(player, g_quiet.desc);
    learn_rate(&g_quiet);
}

/* Loop the silent block on itself so the voice chain and DAC stay alive while
 * paused. Never rebuilds a descriptor a live voice still holds. */
static void arm_quiet(void)
{
    if (!g_quiet.pcm) return;
    uint32_t now = ra_refill_ms();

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

    /* A playing seek can borrow the unheld quiet PCM for its first block.
     * Clear the returned slot before entering the quiet loop. */
    for (uint32_t i = 0; i < QUIET_FRAMES * 2u; ++i) g_quiet.pcm[i] = 0;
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

/* The OS may have followed NEXT since our last tick. Park a live descriptor
 * at any FIFO index until the voice releases it. */
static void drop_queue(void)
{
    g_prime_pending = false;
    uint32_t now = ra_refill_ms();
    for (uint8_t i = 0; i < g_qn; i++) {
        slot_t *b = &g_slot[g_q[i]];
        desc_chain(b, (slot_t *)0);
        if (desc_playing(b) || b->pending_quiet) {
            b->state = SLOT_DRAINING;
            b->drain_since = now;
            b->pending_quiet = false;
        } else {
            b->state = SLOT_FREE;
            b->fill = 0;
            b->frames = 0;
            b->seen_playing = false;
            b->pending_quiet = false;
            b->hw_seen = false;
        }
    }
    g_qn = 0;
    /* A partial pull and a prepared successor belong to this decoder run.
     * Neither is represented in g_q. Never publish them after a rebase. */
    for (int i = 0; i < SLOTS; i++) {
        if (g_slot[i].state == SLOT_READY || g_slot[i].state == SLOT_BUILD) {
            g_slot[i].state = SLOT_FREE;
            g_slot[i].fill = 0;
            g_slot[i].frames = 0;
        }
    }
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
            }
            break;
        }
        if (!h->seen_playing) {
            /* Flag clear and never seen set: either not picked up yet, or
             * the whole block played during one UI stall longer than a block.
             * Completion clears desc+0x48 together with +0x64, so the voice
             * pointer cannot tell these apart. The +0x40 source latch (zeroed
             * by desc_build, kept by completion) or a later block in this FIFO
             * chain being taken can: then the head was consumed, retire it so
             * the orphan check never replays it. */
            if (!source_taken(h) && !later_block_taken()) break;
            /* setSource writes +0x64 at 0x0862fdd8 before +0x40 at
             * 0x086300b4. A new take between the two loads is still live. */
            if (desc_playing(h)) break;
            h->seen_playing = true;
        }

        /* If the voice counter never read back for this block, count a miss
         * for the one-shot RAHWERR breadcrumb. */
        if (!h->hw_seen && !g_hwpos_logged && g_out_rate) {
            if (++g_hwpos_miss >= 2u && !g_hwmiss_logged) {
                g_hwmiss_logged = true;
                RA_TRACE("RAHWERR", g_out_rate, g_hwpos_miss);
            }
        }

        uint32_t played = h->frames;
        h->state = SLOT_FREE;
        h->fill = 0;
        h->frames = 0;
        h->seen_playing = false;
        h->pending_quiet = false;
        h->hw_seen = false;
        g_frames_done += played;      /* this block really has played */
        for (uint8_t i = 1; i < g_qn; i++) g_q[i - 1] = g_q[i];
        g_qn--;
        g_head_start_ms = now;
        g_head_enq_ms = now;
        /* The voice finished its last queued block with nothing chained
         * behind it while the source still has audio: the chain ran dry
         * (audible gap until play_slot() restarts it). */
        if (!g_qn && g_active && !g_paused && !s_source_done) g_underruns++;
    }
}

/* ---- unload hook --------------------------------------------------------- */

static int out_prepare_unload(void)
{
#ifdef RA_REFILL_WORKER
    if (!ra_refill_shutdown()) return 0;
#endif
    if (g_pre_unload) g_pre_unload();

    if (s_initialized) {
        silence_now(false);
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
                RA_TRACE("RAUNLD", 0, 0);
            }
            return 0;
        }
        free_buffers();
        g_free_pending = false;
    }
    /* Only now is the unload certain: on the busy-voice path above (return 0)
     * the app keeps running and its viewer still draws from these blocks. */
    if (g_app_unload) g_app_unload();
    g_unload_wait_logged = false;
    RA_TRACE("RAUNLD", 1, 0);
    return 1;
}

/* ---- interface ----------------------------------------------------------- */

int ra_out_init(void)
{
    if (!s_initialized) {
        s_initialized = true;
        g_rate = 22050u;
        g_volume = 100;
        g_last_tick_ms = ra_refill_ms();
        g_last_tick_valid = 1;
    }
    if (hb_shared) hb_shared->prepare_unload = out_prepare_unload;
    return 1;
}

void ra_out_set_pre_unload(ra_out_hook_fn fn)
{
    g_pre_unload = fn;
}

void ra_out_set_app_unload(ra_out_hook_fn fn)
{
    g_app_unload = fn;
}

int ra_out_acquire(uint32_t sample_rate)
{
    if (!s_initialized) ra_out_init();
    if (sample_rate < 8000u || sample_rate > 48000u) return 0;
    g_rate = sample_rate;
    if (!buffers_ready()) return 0;
    g_free_pending = false;   /* reuse the buffers; draining slots stay parked */
    g_last_tick_ms = ra_refill_ms();
    g_last_tick_valid = 1;
    return 1;
}

static int find_free_slot_wait(void)
{
    /* Normally a FREE slot exists immediately (3 slots, at most 1-2 parked as
     * DRAINING). If rapid seeks parked all of them, wait (bounded) for the
     * faded voices to release their descriptors. */
    uint32_t start = ra_refill_ms();
    for (;;) {
        uint32_t now = ra_refill_ms();
        reclaim_draining(now);
        for (int i = 0; i < SLOTS; i++)
            if (g_slot[i].state == SLOT_FREE && g_slot[i].pcm) return i;
        if (now - start > 450u) return -1;
        RA_BUSY_WAIT_HOOK();
    }
}

static uint32_t sounding_us(void)
{
    for (uint8_t i = 0; i < g_qn; ++i) {
        slot_t *b = &g_slot[g_q[i]];
        uint32_t progress;
        if (head_hw_progress(b, &progress))
            return (uint32_t)((uint64_t)(b->frames - progress) * 1000000u / g_rate);
    }
    return 0;
}

int ra_out_start(uint32_t sample_rate, ra_out_pull_fn pull, void *ctx,
                 unsigned flags)
{
    if (!pull) return 0;
    if ((flags & RA_OUT_MONO_44100) && sample_rate != 22050u) return 0;
    if (!s_initialized) ra_out_init();
    if (!ra_out_acquire(sample_rate)) return 0;

    bool replacing = g_active && g_qn;
    s_pull = pull;
    s_pull_ctx = ctx;
    s_source_done = false;
    /* The mixer can follow NEXT while the target decodes. Borrow only
     * inactive PCM, never the quiet descriptor or a live voice buffer. */
    bool staged = replacing && !g_quiet_armed && !desc_playing(&g_quiet) &&
                  !g_slot[g_q[0]].pending_quiet;
    slot_t first = {0};
    if (staged) {
        first.pcm = g_quiet.pcm;
        build_now(&first);
        retire_finished(ra_refill_ms());
    }
    uint32_t left = replacing ? sounding_us() : 0;
    uint32_t unlink_us = hb_time_uptime_us();
    /* Fade out and detach whatever was playing; its slot drains silently. */
    silence_now(false);
    drop_queue();

    g_frames_done = 0;
    g_fade_in = (flags & RA_OUT_FADE_IN) != 0;
    g_mono = (flags & RA_OUT_MONO_44100) != 0;
    g_paused = false;
    g_active = true;
    g_finished = false;
    g_starved = false;
    g_last_tick_ms = ra_refill_ms();
    g_last_tick_valid = 1;

    int idx = find_free_slot_wait();
    if (idx < 0) {
        s_pull = 0;
        s_pull_ctx = 0;
        g_active = false;
        release_quiet();
        RA_TRACE("RAERR", 6, 0);
        return 0;
    }

    slot_t *next = &g_slot[idx];
    if (staged && first.state == SLOT_READY) {
        g_quiet.pcm = next->pcm;
        next->pcm = first.pcm;
        next->frames = first.frames;
        next->fill = 0;
        next->state = SLOT_READY;
    }
    if (staged ? next->state != SLOT_READY : !build_now(next)) {
        /* Nothing to play: immediate end-of-source or decode failure. */
        s_pull = 0;
        s_pull_ctx = 0;
        s_source_done = true;
        g_active = false;
        g_finished = true;
        release_quiet();
        return 1;
    }

    /* At 2x a pull can use the whole tick budget. Split the next block
     * across the first play call so its second half doesn't delay sound.
     * Never wait for an additional slot or extend a playing seek. */
    int prime = -1;
    if ((flags & RA_OUT_PRIME_NEXT) && !replacing && !g_quiet_armed && !s_source_done) {
        for (int i = 0; i < SLOTS; ++i) {
            if (g_slot[i].state == SLOT_FREE && g_slot[i].pcm) {
                prime = i;
                build_step(&g_slot[i]);
                break;
            }
        }
    }

    /* First play to the first NEXT link. A short final block needs no link. */
    g_prime_start_us = hb_time_uptime_us();
    g_prime_pending = !s_source_done;
    g_links = g_unknown_links = 0;
    g_min_link = UINT32_MAX;
    if (g_quiet_armed) {
        /* Hand over from the looping quiet block instead of starting a second
         * voice on top of it. If the handoff is ever missed, the tick's orphan
         * check restarts the head after ORPHAN_GRACE_MS. */
        slot_t *b = &g_slot[idx];
        if (g_fade_in) { fade_in_head(b); g_fade_in = false; }
        desc_build(b);
        /* Prepare the first two blocks while the silence loop is still
         * self-contained. Neither data descriptor is visible to the voice
         * until the final quiet.NEXT write. No live link or estimated lead
         * is involved here. A draining slot must never delay a resume. */
        int second = -1;
        if (!s_source_done) {
            for (int i = 0; i < SLOTS; ++i) {
                if (g_slot[i].state != SLOT_FREE || !g_slot[i].pcm) continue;
                if (build_now(&g_slot[i])) {
                    second = i;
                    desc_build(&g_slot[i]);
                    desc_chain(b, &g_slot[i]);
                }
                break;
            }
        }
        desc_chain(&g_quiet, b);
        enqueue(idx);
        if (second >= 0) {
            enqueue(second);
            RA_TRACE("RAPAIR", b->frames, g_slot[second].frames);
        }
        b->pending_quiet = true;
        g_quiet_armed = false;
        g_head_start_ms = ra_refill_ms();
        g_head_enq_ms = g_head_start_ms;
    } else {
        release_quiet();   /* clear any stale quiet NEXT */
        if (!play_slot(idx)) {
            s_pull = 0;
            s_pull_ctx = 0;
            g_active = false;
            release_quiet();
            RA_TRACE("RAERR", 6, 1);
            return 0;
        }
    }
    /* A slow first decode or a mixer that hasn't taken the voice yet
     * leaves the successor READY. The worker rechecks the head first. */
    if (prime >= 0 && build_step(&g_slot[prime]) && ra_out_confirmed_lead() >= CHUNK_FRAMES)
        chain_slot(prime);
    if (replacing) RA_TRACE("RAHAND", left, hb_time_uptime_us() - unlink_us);
    return 1;
}

void ra_out_pause(void)
{
    if (!s_initialized) return;
    silence_now(false);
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
    silence_now(false);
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
    silence_now(false);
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
    uint32_t now = ra_refill_ms();
    uint32_t since = g_last_tick_valid ? (now - g_last_tick_ms) : 0u;
    g_last_tick_ms = now;
    g_tick_slices = 0;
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

    /* If both mixer and pump were suspended, the original voice may
     * still own the same samples. Keep its queue and decoder together.
     * Always report the gap, including a successful in-place recovery. */
    if (g_active && g_qn && since > block_ms() * SLOTS * 3u) {
        g_starves++;
        slot_t *head = &g_slot[g_q[0]];
        uint32_t progress;
        if (!head_hw_progress(head, &progress)) {
            silence_now(true);
            g_frames_done += head->last_progress;
            release_quiet();
            drop_queue();
            s_source_done = false;
            g_fade_in = true;
            g_starved = true;
            return;
        }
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
            /* The voice ran out before this block was linked (or a quiet
             * handoff was missed): an audible gap, count it. */
            if (!h->pending_quiet) g_underruns++;
            restart_head(now);
        }
    }

    if (g_paused) {
        arm_quiet();
        return;
    }
    if (!g_active) return;

    /* Build one slice, then hand over anything READY. A part-built slot is
     * always finished first: picking a lower-index FREE slot instead (the old
     * first-match scan) would chain later audio ahead of the partial block
     * whenever a block retired while another was still being rendered (slow
     * frames, or a stall right after start). Extra catch-up slices run only
     * while the queued lead is under LEAD_LOW_FRAMES and the tick is within
     * CATCHUP_BUDGET_US. */
    uint32_t t0_us = hb_time_uptime_us();
    g_tick_slices = 0;
    for (int pass = 0; pass <= CATCHUP_SLICES; pass++) {
        if (pass > 0) {
            if (!g_active || s_source_done) break;
            if (ra_out_lead_frames() >= LEAD_LOW_FRAMES) break;
            if (hb_time_uptime_us() - t0_us >= CATCHUP_BUDGET_US) break;
        }
        int ready = -1, building = -1, freeslot = -1;
        for (int i = 0; i < SLOTS; i++) {
            if (g_slot[i].state == SLOT_READY && ready < 0) ready = i;
            else if (g_slot[i].state == SLOT_BUILD && building < 0) building = i;
            else if (g_slot[i].state == SLOT_FREE && g_slot[i].pcm && freeslot < 0) freeslot = i;
        }
        bool worked = false;
        if (ready < 0) {
            int b = building >= 0 ? building : freeslot;
            if (b >= 0 && s_pull && !s_source_done) {
                worked = true;
                if (pass > 0) g_catchup_slices++;
                g_tick_slices++;
                if (build_step(&g_slot[b])) ready = b;
            }
        }
        if (ready >= 0) {
            if (g_qn) {
                /* Keep the rendered successor READY until retire_finished
                 * observes the voice on speech. The quiet loop may still
                 * own the mixer. Never wait inside this tick. */
                if (g_slot[g_q[0]].pending_quiet) break;
                chain_slot(ready);
            } else {
                release_quiet();
                play_slot(ready);
            }
        } else if (!worked) {
            break;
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

/* +0x50 counts input frames. Check both sides of the descriptor/voice
 * association because a chain handoff can race the counter read. */
static int head_hw_progress(slot_t *h, uint32_t *prog)
{
    if (!desc_playing(h) || !source_taken(h)) return 0;
    uint32_t voice = voice_of(h);
    if (!voice) return 0;
    uint32_t rem = RA_VOICE_RD32(voice, VOICE_OFF_REMAIN);
    uint32_t count = descriptor_frames(h);
    if (rem > count || RA_VOICE_RD32(voice, VOICE_OFF_DESC) != RA_PTR32(h->desc) ||
        !desc_playing(h) || voice_of(h) != voice) return 0;
    *prog = count - rem;
    if (count != h->frames) *prog /= 2u; /* count only complete source frames */
    h->last_progress = *prog;
    return 1;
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

    retire_finished(ra_refill_ms());
    out->completed_frames = g_frames_done;
    if (!g_qn) return;
    out->has_head = 1;

    slot_t *h = &g_slot[g_q[0]];
    uint32_t prog = 0;
    if (!head_hw_progress(h, &prog)) return;

    out->in_block_frames = prog;
    out->hw_pos_valid = 1;
    h->hw_seen = true;
    if (!g_hwpos_logged) {
        g_hwpos_logged = true;
        RA_TRACE("RAHWPOS", prog, h->frames);
        RA_TRACE("RAPULL", BLOCK_FRAMES, CHUNK_FRAMES);
    }
}

uint32_t ra_out_confirmed_lead(void)
{
    /* An entire head might have retired in the middle of a tick. Start
     * from the newest slot so only unconsumed successors contribute. */
    uint32_t later = 0;
    for (int i = g_qn; i > 0; --i) {
        slot_t *slot = &g_slot[g_q[i - 1]];
        uint32_t progress;
        if (head_hw_progress(slot, &progress)) return later + slot->frames - progress;
        if (desc_taken(slot)) return 0;
        later += slot->frames;
    }
    return 0;
}

uint32_t ra_out_lead_frames(void)
{
    if (!s_initialized || !g_qn) return 0;
    uint32_t q = 0;
    for (uint8_t i = 0; i < g_qn; i++) q += g_slot[g_q[i]].frames;
    slot_t *h = &g_slot[g_q[0]];
    uint32_t prog = 0;
    if (h->seen_playing || desc_playing(h)) {
        if (!head_hw_progress(h, &prog)) {
            /* Scheduling estimate only (never position): wall time since the
             * head was handed over, clamped to the block. */
            prog = ms_to_frames(ra_refill_ms() - g_head_start_ms);
            if (prog > h->frames) prog = h->frames;
        }
    }
    return q > prog ? q - prog : 0u;
}

void ra_out_get_stats(ra_out_stats_t *out)
{
    if (!out) return;
    out->underruns = g_underruns;
    out->starves = g_starves;
    out->catchup_slices = g_catchup_slices;
    out->queued = g_qn;
    out->last_tick_slices = g_tick_slices;
    out->source_done = (s_source_done || g_finished) ? 1u : 0u;
    out->links = g_links;
    out->unknown_links = g_unknown_links;
    out->min_link_frames = g_min_link == UINT32_MAX ? 0 : g_min_link;
}
