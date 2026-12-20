#ifndef RA_KEYS_H
#define RA_KEYS_H
#include "hb_shared.h"
#include <stddef.h>
#include <stdint.h>

/* V1 ends after ra_media. A v2 resident advertises the extension in its
 * existing action word. Never read past the old object without the cookie.
 * The prefix remains valid for unmodified NanoApps and old readers. */
#define RA_KEYS_V2      0x52414b32u
#define RA_KEYS_COUNT   16u
#define RA_KEYS_APP_ID  0x1009d54eu /* org.nanoapps.readalong */
enum { RA_KEY_TOGGLE = 1, RA_KEY_NEXT = 2, RA_KEY_BACK = 3 };

#ifdef HB_KEYS_V2
/* New SDKs include the ring as part of hb_shared_t itself. */
typedef hb_key_event_t ra_key_event_t;
typedef hb_shared_t ra_keys_shared_t;
_Static_assert(HB_KEYS_V2 == RA_KEYS_V2 && HB_KEYS_COUNT == RA_KEYS_COUNT, "key ABI");
#else
typedef struct {
    uint32_t seq, code, time_us;
} ra_key_event_t;

typedef struct {
    hb_shared_t base;
    uint32_t version, capacity;
    ra_key_event_t events[RA_KEYS_COUNT];
} ra_keys_shared_t;
#endif

#if defined(__arm__)
_Static_assert(offsetof(hb_shared_t, ra_media) == 0xe0, "ReadAlong v1 mailbox offset");
_Static_assert(offsetof(ra_keys_shared_t, events) == 0xf8, "ReadAlong v2 ring offset");
#endif

static inline int ra_keys_v2(hb_shared_t *shared)
{
    if (shared->ra_media.action != RA_KEYS_V2) return 0;
#ifdef HB_KEYS_V2
    return shared->key_version == 2 && shared->key_capacity == RA_KEYS_COUNT;
#else
    ra_keys_shared_t *s = (ra_keys_shared_t *)shared;
    return s->version == 2 && s->capacity == RA_KEYS_COUNT;
#endif
}

static inline int ra_keys_claim(hb_shared_t *shared, uint32_t *last, int on)
{
    if (!shared || shared->ra_media.magic != HB_RA_MEDIA_MAGIC) return 0;
    /* P2 reserves claim 2 for ReadAlong. Leave SDK claim 3 alone. */
    if (__atomic_load_n(&shared->ra_media.claim, __ATOMIC_ACQUIRE) > 2) return 0;
#ifdef HB_PLATFORM
    if (shared->platform == HB_PLATFORM &&
        (!shared->key_armed || shared->foreground != RA_KEYS_APP_ID)) return 0;
#endif
    if (!on) {
        __atomic_store_n(&shared->ra_media.claim, 0, __ATOMIC_RELEASE);
        return 1;
    }
    uint32_t abi = ra_keys_v2(shared) ? 2u : 1u;
    *last = __atomic_load_n(&shared->ra_media.seq, __ATOMIC_ACQUIRE);
    __atomic_store_n(&shared->ra_media.claim, abi, __ATOMIC_RELEASE);
    return (int)abi;
}

/* Read only through the producer snapshot for this frame. On overflow
 * report exactly how many old actions were lost and keep the newest set.
 * A cell reused while reading is retried next frame. Unsigned deltas wrap. */
static inline int ra_keys_next(hb_shared_t *shared, uint32_t *last, uint32_t through,
                               ra_key_event_t *out, uint32_t *lost)
{
    *lost = 0;
    if (!shared || shared->ra_media.magic != HB_RA_MEDIA_MAGIC ||
        !shared->ra_media.claim || through == *last) return 0;
    uint32_t n = through - *last;
    if (n > INT32_MAX) { *last = through; return 0; }
    if (shared->ra_media.claim == 1) {
        if (shared->ra_media.action != RA_KEY_TOGGLE) { *last = through; return 0; }
        *out = (ra_key_event_t){++*last, RA_KEY_TOGGLE, 0};
        return 1;
    }
    if (shared->ra_media.claim != 2 || !ra_keys_v2(shared)) return 0;
    if (n > RA_KEYS_COUNT) {
        *lost = n - RA_KEYS_COUNT;
        *last += *lost;
    }
    uint32_t want = *last + 1;
    ra_key_event_t *slot = &((ra_keys_shared_t *)shared)->events[want % RA_KEYS_COUNT];
    if (__atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE) != want) return 0;
    uint32_t code = __atomic_load_n(&slot->code, __ATOMIC_RELAXED);
    uint32_t when = __atomic_load_n(&slot->time_us, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&slot->seq, __ATOMIC_RELAXED) != want) return 0;
    *last = want;
    if (code < RA_KEY_TOGGLE || code > RA_KEY_BACK) { ++*lost; return 0; }
    *out = (ra_key_event_t){want, code, when};
    return 1;
}

/* Existing single-click callers use the v1 contract only. */
static inline int ra_keys_take(hb_shared_t *shared, uint32_t *last)
{
    if (!shared || shared->ra_media.magic != HB_RA_MEDIA_MAGIC) return 0;
    uint32_t lost, seq = __atomic_load_n(&shared->ra_media.seq, __ATOMIC_ACQUIRE);
    ra_key_event_t key;
    return ra_keys_next(shared, last, seq, &key, &lost) && key.code == RA_KEY_TOGGLE;
}
#endif
