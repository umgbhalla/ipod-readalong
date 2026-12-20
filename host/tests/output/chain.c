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
static void play(void *inst, void *desc, void *cb, void *data)
{
    assert(inst == &plays && !cb && !data);
    plays++;
    live = desc;
    live[0x64] = 1;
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
    live[SFX_OFF_PLAYING] = 0;
    live = NULL;
    if (!addr) return;
    for (int i = 0; i < SLOTS; ++i)
        if (addr == (uint32_t)(uintptr_t)g_slot[i].desc)
            live = g_slot[i].desc;
    assert(live && !live[SFX_OFF_PLAYING]);
    live[SFX_OFF_PLAYING] = 1;
}
int main(void)
{
    assert(ra_out_start(22050, fill, NULL, 0));
    for (unsigned t = 0; t < 7200000; t += 20) {
        now = t;
        if (t && t % 320 == 0) advance();
        ra_out_tick();
        assert(live && buffers == 4);
    }
    ra_out_pos_t pos;
    ra_out_get_pos(&pos);
    assert(pos.completed_frames == (22500u - 1) * BLOCK_FRAMES);
    assert(plays == 1);
    fprintf(stderr, "2h simulated, blocks=22500 queued=%d constructors=%u ", g_qn, ctors);
    ra_out_pause();
    assert(!shared.prepare_unload());
    advance();
    /* The paused head and the quiet voice can drain independently. */
    for (int i = 0; i < SLOTS; ++i) g_slot[i].desc[SFX_OFF_PLAYING] = 0;
    now += 320;
    assert(shared.prepare_unload());
    fprintf(stderr, "including quiet=%u destructors=%u buffers=%u\n", ctors, dtors, buffers);
    assert(ctors == SLOTS + 1 && ctors == dtors && !buffers);
    assert(shared.prepare_unload() && ctors == dtors);
    return 0;
}
