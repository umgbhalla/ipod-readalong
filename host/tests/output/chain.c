/* Exercise the real queue. Only the hardware, clock and SDK are doubles. */
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "hb_shared.h"
static unsigned ctors, dtors, buffers, plays;
static uint32_t now;
static uint8_t *live;
static uint32_t samples_per_frame;
static unsigned word(const uint8_t *d, int off)
{
    uint32_t n;
    memcpy(&n, d + off, 4);
    return n;
}
static void *construct(void *p)
{
    ctors++;
    memset(p, 0, 0x78);
    return p;
}
static void *destroy(void *p)
{
    assert(!word(p, 8) && !((uint8_t *)p)[0x64]);
    dtors++;
    return p;
}
static void *fake_player(void) { return &plays; }
static uint32_t fake_voice[32];
#define RA_VOICE_RD32(v, off) (assert((v) == 0x09000000), fake_voice[(off) / 4])
static void take(uint8_t *d)
{
    assert(word(d, 0x18) == 2 / samples_per_frame);
    assert(word(d, 0x14) == 22050 * samples_per_frame);
    uint32_t n = word(d, 0x0c) / (2 * word(d, 0x18)), ptr = 0x09000000;
    assert(!word(d, 0x34));
    memcpy(d + 0x40, &n, 4);
    memcpy(d + 0x48, &ptr, 4);
    fake_voice[0x0c / 4] = 44100;
    fake_voice[0x50 / 4] = n;
    fake_voice[0x78 / 4] = (uint32_t)(uintptr_t)d;
    d[0x64] = 1;
}
static void play(void *inst, void *desc, void *cb, void *data)
{
    assert(inst == &plays && !cb && !data);
    plays++;
    live = desc;
    take(live);
}
#define SFX_CTOR_ADDR construct
#define SFX_DTOR_ADDR destroy
#define SFX_PLAYER_INST_ADDR fake_player
#define SFX_PLAYER_PLAY_ADDR play
#include "ra_audio_out.c"

static hb_shared_t shared;
hb_shared_t *hb_shared = &shared;
uint32_t hb_time_uptime_ms(void) { return now; }
uint32_t hb_time_uptime_us(void) { return now * 1000; }
void hb_trace_log(const char *tag, uint32_t a, uint32_t b)
{
    (void)a; (void)b;
    assert(strcmp(tag, "RAERR"));
}
uint32_t hb_os_heap_largest(void) { return 4 * 1024 * 1024; }
void *hb_os_alloc(uint32_t size) { buffers++; return calloc(1, size); }
void hb_os_free(void *p) { assert(buffers && p); buffers--; free(p); }

static uint32_t fill(int16_t *dst, uint32_t n, void *p)
{
    (void)dst; (void)p;
    return n;
}
static void advance(void)
{
    assert(live);
    uint32_t addr = word(live, SFX_OFF_NEXT);
    assert(!fake_voice[0x48 / 4]);
    memset(live + 0x48, 0, 4);
    live[SFX_OFF_PLAYING] = 0;
    live = NULL;
    if (!addr) return;
    for (int i = 0; i < SLOTS; ++i)
        if (addr == (uint32_t)(uintptr_t)g_slot[i].desc)
            live = g_slot[i].desc;
    assert(live && !live[SFX_OFF_PLAYING]);
    take(live);
}

/* Seek halfway through an old block. Make that voice follow NEXT during
 * the new decode. Neither its PCM nor the chain can be reused yet. */
static uint32_t on_seek(int16_t *dst, uint32_t n, void *ctx)
{
    int *calls = ctx;
    if (!(*calls)++) {
        assert(live && word(live, SFX_OFF_NEXT));
        advance();
        assert(live && desc_playing(&g_slot[g_q[1]]));
        now += 10;
    }
    for (uint32_t i = 0; i < n * 2u; ++i) dst[i] = 4321;
    return n;
}

static void test_seek(unsigned flags)
{
    assert(ra_out_start(22050, fill, NULL, flags));
    for (int i = 0; i < 8; ++i) ra_out_tick();
    assert(g_qn == SLOTS);
    slot_t *old = &g_slot[g_q[1]];
    int16_t *scratch = g_quiet.pcm;
    int calls = 0;
    assert(ra_out_start(22050, on_seek, &calls, flags));
    assert(calls == 2 && buffers == 4 && g_qn == 1);
    assert(g_slot[g_q[0]].pcm == scratch && g_quiet.pcm != scratch);
    assert(old->state == SLOT_DRAINING && desc_playing(old));
    assert(scratch[0] == 4321 && scratch[2 * BLOCK_FRAMES - 1] == 4321);
    ra_out_pause();
    for (uint32_t i = 0; i < QUIET_FRAMES * 2u; ++i) assert(!g_quiet.pcm[i]);
    assert(!shared.prepare_unload());
    advance();
    for (int i = 0; i < SLOTS; ++i) g_slot[i].desc[SFX_OFF_PLAYING] = 0;
    now += 320;
    assert(shared.prepare_unload() && ctors == dtors && !buffers);
}

int main(int argc, char **argv)
{
    (void)argv;
    samples_per_frame = argc > 1 ? 2 : 1;
    assert(!ra_out_start(44100, fill, NULL, RA_OUT_MONO_44100));
    assert(ra_out_start(22050, fill, NULL, argc > 1 ? RA_OUT_MONO_44100 : 0));
    assert(word(live, SFX_OFF_TAKEN) == BLOCK_FRAMES * samples_per_frame);
    for (unsigned t = 0; t < 7200000; t += 20) {
        now = t;
        if (t && t % 320 == 0) advance();
        uint32_t progress = (t % 320) * 22050 / 1000;
        /* For mono, stop halfway through a logical sample pair on odd ticks. */
        uint32_t sub = samples_per_frame == 2 && (t / 20u) % 2u;
        fake_voice[0x50 / 4] = (BLOCK_FRAMES - progress) * samples_per_frame - sub;
        ra_out_tick();
        ra_out_pos_t p;
        ra_out_get_pos(&p);
        assert(p.hw_pos_valid && p.in_block_frames == progress);
        assert(p.completed_frames == t / 320 * BLOCK_FRAMES);
        assert(live && buffers == 4);
    }
    ra_out_pos_t pos;
    ra_out_get_pos(&pos);
    assert(pos.completed_frames == (22500u - 1) * BLOCK_FRAMES);
    ra_out_stats_t st;
    ra_out_get_stats(&st);
    assert(st.links == 22501 && !st.unknown_links && st.min_link_frames >= BLOCK_FRAMES / 2);
    assert(plays == 1);
    fake_voice[0x78 / 4] = 0; /* voice was reassigned */
    ra_out_get_pos(&pos);
    assert(!pos.hw_pos_valid && !pos.in_block_frames);
    assert(!ra_out_confirmed_lead());
    fprintf(stderr, "2h simulated, blocks=22500 queued=%d constructors=%u ", g_qn, ctors);
    /* Advance without giving the producer a tick. A pause now races NEXT. */
    assert(g_qn > 1);
    slot_t *held = &g_slot[g_q[1]];
    advance();
    assert(live == held->desc);
    assert(word(live, SFX_OFF_BUF_LEN) == BLOCK_FRAMES * 4u);
    assert(!held->pcm[2 * BLOCK_FRAMES] && !held->pcm[2 * BLOCK_FRAMES + 1]);
    ra_out_pause();
    assert(held->state == SLOT_DRAINING && held->frames == BLOCK_FRAMES);
    assert(!g_quiet.pcm[2 * QUIET_FRAMES] && !g_quiet.pcm[2 * QUIET_FRAMES + 1]);
    assert(!shared.prepare_unload());
    advance();
    /* The paused head and the quiet voice can drain independently. */
    for (int i = 0; i < SLOTS; ++i) g_slot[i].desc[SFX_OFF_PLAYING] = 0;
    now += 320;
    assert(shared.prepare_unload());
    fprintf(stderr, "including quiet=%u destructors=%u buffers=%u\n", ctors, dtors, buffers);
    assert(ctors == SLOTS + 1 && ctors == dtors && !buffers);
    assert(shared.prepare_unload() && ctors == dtors);
    test_seek(argc > 1 ? RA_OUT_MONO_44100 : 0);
    return 0;
}
