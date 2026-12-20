#ifndef RA_KEYS_H
#define RA_KEYS_H
#include "hb_shared.h"
#include <stdint.h>

/* The resident consumes HandlePlayPause, sets action=1 and increments seq
 * once per release. Never clear action in the consumer. The next producer
 * could already be between those two stores. */
static inline int ra_keys_claim(hb_shared_t *shared, uint32_t *last, int on)
{
    if (!shared || shared->ra_media.magic != HB_RA_MEDIA_MAGIC) return 0;
    if (on) *last = shared->ra_media.seq;
    shared->ra_media.claim = on ? 1u : 0u;
    return 1;
}

/* Service one action per frame. Two releases between frames must each
 * change state. Unsigned subtraction includes UINT32_MAX -> 0. */
static inline int ra_keys_take(hb_shared_t *shared, uint32_t *last)
{
    if (!shared || shared->ra_media.magic != HB_RA_MEDIA_MAGIC ||
        !shared->ra_media.claim) return 0;
    uint32_t seq = shared->ra_media.seq;
    if (seq == *last) return 0;
    if (seq - *last > INT32_MAX || shared->ra_media.action != 1) {
        *last = seq; /* counter was reset or action is unsupported */
        return 0;
    }
    ++*last;
    return 1;
}
#endif
