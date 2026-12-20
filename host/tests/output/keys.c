#include "ra_keys.h"
#include "hb_sdk.h"
#include "../../../tools/keys/ra_keys_dispatch.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>

static uint32_t now, tags;
uint32_t hb_time_uptime_us(void) { return now; }
void hb_trace_log(const char *name, uint32_t a, uint32_t b)
{
    if (!strcmp(name, "RAKEYEV")) assert(a > 0 && a < 8 && b == now);
    else assert(!strcmp(name, "RAPHK   ") && a == RA_KEYS_APP_ID);
    tags++;
}

static void test_ring(void)
{
    static const char *names[] = {
        "HandlePlayPause", "HandlePlayPauseDoubleClick", "HandlePlayPauseTripleClick"
    };
    ra_keys_shared_t s = {0};
    uint32_t seq = 0, lost = 0;
    hb_shared_t *m = &s.base;
    ra_keys_reset(&s);
    m->ra_media.seq = UINT32_MAX - 1;
    assert(!ra_key_dispatch(&s, RA_KEYS_APP_ID, names[0], 0));
    assert(ra_keys_claim(m, &seq, 1) == 2 && m->ra_media.claim == 2);
    assert(!ra_key_dispatch(&s, 0, names[0], 0));
    for (unsigned i = 0; i < 3; i++) assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[i], 1));
    assert(!tags && m->ra_media.seq == seq);
    for (unsigned i = 0; i < 3; i++) {
        now = UINT32_MAX - 1 + i;
        assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[i], 0));
    }
    assert(tags == 6 && m->ra_media.seq == 1);
    uint32_t through = m->ra_media.seq;
    ra_key_event_t event;
    assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[1], 0)); /* next frame */
    for (unsigned i = 0; i < 3; i++) {
        assert(ra_keys_next(m, &seq, through, &event, &lost));
        assert(!lost && event.seq == seq && event.time_us == UINT32_MAX - 1 + i);
        assert(event.code == i + 1);
    }
    assert(!ra_keys_next(m, &seq, through, &event, &lost) && !lost);
    assert(ra_keys_next(m, &seq, m->ra_media.seq, &event, &lost));
    assert(event.code == RA_KEY_NEXT && seq == 2);
    for (unsigned i = 0; i < RA_KEYS_COUNT + 5u; ++i)
        assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[i % 3], 0));
    /* Stale snapshot while producer has already reused the slot. */
    assert(!ra_keys_next(m, &seq, seq + 1, &event, &lost) && !lost && seq == 2);
    for (unsigned i = 0; i < RA_KEYS_COUNT; ++i) {
        assert(ra_keys_next(m, &seq, m->ra_media.seq, &event, &lost));
        assert(lost == (!i ? 5u : 0u) && event.code == 1 + (i+5)%3);
    }
    assert(seq == m->ra_media.seq);
    assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[0], 0));
    assert(ra_keys_claim(m, &seq, 0) && !ra_key_dispatch(&s, RA_KEYS_APP_ID, names[2], 0));
    assert(ra_keys_claim(m, &seq, 1) == 2);
    assert(!ra_keys_next(m, &seq, m->ra_media.seq, &event, &lost));
    ra_keys_reset(&s);
    assert(!m->ra_media.claim);
    m->ra_media.claim = 1; /* legacy app */
    assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[1], 0));
    assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[2], 0));
    assert(m->ra_media.seq == seq);
    assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[0], 0));
    assert(ra_keys_take(m, &seq) && !ra_keys_take(m, &seq));
    ra_keys_reset(&s);
    assert(ra_keys_claim(m, &seq, 1) == 2);
}

int main(void)
{
    test_ring();
    hb_shared_t m = {0};
    uint32_t seq = 0;
    assert(!ra_keys_claim(NULL, &seq, 1) && !ra_keys_take(NULL, &seq));
    assert(!ra_keys_claim(&m, &seq, 1) && !m.ra_media.claim);
    m.ra_media.magic = HB_RA_MEDIA_MAGIC;
    m.ra_media.action = 1;
    m.ra_media.seq = UINT32_MAX - 1;
    assert(ra_keys_claim(&m, &seq, 1) && m.ra_media.claim);
    assert(!ra_keys_take(&m, &seq)); /* no stale release on open */
    m.ra_media.seq += 2;
    assert(ra_keys_take(&m, &seq) && seq == UINT32_MAX);
    assert(ra_keys_take(&m, &seq) && seq == 0);
    assert(m.ra_media.action == 1 && !ra_keys_take(&m, &seq));
    ++m.ra_media.seq;
    assert(ra_keys_take(&m, &seq) && seq == 1);
    m.ra_media.action = 2;
    ++m.ra_media.seq;
    assert(!ra_keys_take(&m, &seq));
    m.ra_media.action = 1;
    m.ra_media.seq = 0; /* resident reset */
    assert(!ra_keys_take(&m, &seq) && seq == 0);
    assert(ra_keys_claim(&m, &seq, 0) && !m.ra_media.claim);
    ++m.ra_media.seq;
    assert(!ra_keys_take(&m, &seq));
    assert(ra_keys_claim(&m, &seq, 1) && !ra_keys_take(&m, &seq));
}
