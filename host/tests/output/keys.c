#include "ra_keys.h"
#include "key_fixture.h"
#include <assert.h>
#include <stddef.h>

static void test_ring(void)
{
    ra_keys_shared_t s = {0};
    uint32_t seq = 0, lost = 0;
    hb_shared_t *m = &s.base;
    key_init(&s);
    m->ra_media.seq = UINT32_MAX - 1;
    assert(ra_keys_claim(m, &seq, 1) == 2 && m->ra_media.claim == 2);
    for (unsigned i = 0; i < 3; i++)
        key_post(&s, i + 1, UINT32_MAX - 1 + i);
    assert(m->ra_media.seq == 1);
    uint32_t through = m->ra_media.seq;
    ra_key_event_t event;
    key_post(&s, RA_KEY_NEXT, 42); /* next frame */
    for (unsigned i = 0; i < 3; i++) {
        assert(ra_keys_next(m, &seq, through, &event, &lost));
        assert(!lost && event.seq == seq && event.time_us == UINT32_MAX - 1 + i);
        assert(event.code == i + 1);
    }
    assert(!ra_keys_next(m, &seq, through, &event, &lost) && !lost);
    assert(ra_keys_next(m, &seq, m->ra_media.seq, &event, &lost));
    assert(event.code == RA_KEY_NEXT && seq == 2);
    for (unsigned i = 0; i < RA_KEYS_COUNT + 5u; ++i)
        key_post(&s, 1 + i % 3, 43 + i);
    /* Stale snapshot while producer has already reused the slot. */
    assert(!ra_keys_next(m, &seq, seq + 1, &event, &lost) && !lost && seq == 2);
    for (unsigned i = 0; i < RA_KEYS_COUNT; ++i) {
        assert(ra_keys_next(m, &seq, m->ra_media.seq, &event, &lost));
        assert(lost == (!i ? 5u : 0u) && event.code == 1 + (i+5)%3);
    }
    assert(seq == m->ra_media.seq);
    key_post(&s, RA_KEY_TOGGLE, 99);
    assert(ra_keys_claim(m, &seq, 0) && !m->ra_media.claim);
    assert(ra_keys_claim(m, &seq, 1) == 2);
    assert(!ra_keys_next(m, &seq, m->ra_media.seq, &event, &lost));
    key_post(&s, 77, 100);
    assert(!ra_keys_next(m, &seq, m->ra_media.seq, &event, &lost) && lost == 1);
    m->ra_media.claim = 3;
    assert(!ra_keys_claim(m, &seq, 0) && m->ra_media.claim == 3);
    assert(!ra_keys_claim(m, &seq, 1) && m->ra_media.claim == 3);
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
