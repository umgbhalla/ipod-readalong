/* Synthetic already-delivered P2 events. The separate integration test
 * compiles the platform producer from its own SDK checkout. */
#pragma once
#include "ra_keys.h"

static void key_init(ra_keys_shared_t *s)
{
    s->base.ra_media.magic = HB_RA_MEDIA_MAGIC;
    s->base.ra_media.action = RA_KEYS_V2;
    s->version = 2;
    s->capacity = RA_KEYS_COUNT;
}

static void key_post(ra_keys_shared_t *s, uint32_t code, uint32_t us)
{
    uint32_t seq = ++s->base.ra_media.seq;
    s->events[seq % RA_KEYS_COUNT] = (ra_key_event_t){seq, code, us};
}
