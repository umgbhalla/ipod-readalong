#ifndef RA_KEYS_DISPATCH_H
#define RA_KEYS_DISPATCH_H
#include "ra_keys.h"

/* The resident is the sole producer. A legacy reader claims with 1 and
 * sees the old action=1,seq format. Re-advertise v2 on app teardown. */
static inline void ra_keys_reset(ra_keys_shared_t *s)
{
    __atomic_store_n(&s->base.ra_media.claim, 0, __ATOMIC_RELEASE);
    s->version = 2;
    s->capacity = RA_KEYS_COUNT;
    s->base.ra_media.action = RA_KEYS_V2;
    s->base.ra_media.magic = HB_RA_MEDIA_MAGIC;
}

static inline int ra_key_equal(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static inline uint32_t ra_key_classify(const char *name)
{
    const char *prefix = "HandlePlayPause";
    while (*prefix && *prefix == *name) { ++prefix; ++name; }
    if (*prefix) return 0;
    if (!*name) return RA_KEY_TOGGLE;
    if (ra_key_equal(name, "DoubleClick")) return RA_KEY_NEXT;
    if (ra_key_equal(name, "TripleClick")) return RA_KEY_BACK;
    /* Timing evidence only. Keep all release/hold handlers in the OS. */
    if (ra_key_equal(name, "Released")) return 4;
    if (ra_key_equal(name, "PressAndHold")) return 5;
    if (ra_key_equal(name, "DoubleClickAndHold")) return 6;
    if (ra_key_equal(name, "TripleClickAndHold")) return 7;
    return 0;
}

/* Return 1 only when the original dispatcher must not run. A capability
 * query never advances a sequence or touches a ring entry. */
static inline int ra_key_dispatch(ra_keys_shared_t *s, uint32_t app_id,
                                  const char *name, int query)
{
    if (!name || app_id != RA_KEYS_APP_ID || s->base.ra_media.magic != HB_RA_MEDIA_MAGIC)
        return 0;
    uint32_t claim = __atomic_load_n(&s->base.ra_media.claim, __ATOMIC_ACQUIRE);
    if (claim != 1 && !(claim == 2 && ra_keys_v2(&s->base))) return 0;
    uint32_t code = ra_key_classify(name);
    if (!code) return 0;
    if (query) return code <= RA_KEY_BACK;
    uint32_t when = hb_time_uptime_us();
    hb_trace_log("RAKEYEV", code, when);
    if (code > RA_KEY_BACK) return 0;
    uint32_t next = s->base.ra_media.seq + 1u;
    if (claim == 1) {
        if (code != RA_KEY_TOGGLE) return 1;
        s->base.ra_media.action = RA_KEY_TOGGLE;
    } else {
        ra_key_event_t *slot = &s->events[next % RA_KEYS_COUNT];
        /* Invalidate the previous generation before changing either field. */
        __atomic_store_n(&slot->seq, next - 1u, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __atomic_store_n(&slot->code, code, __ATOMIC_RELAXED);
        __atomic_store_n(&slot->time_us, when, __ATOMIC_RELAXED);
        __atomic_store_n(&slot->seq, next, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&s->base.ra_media.seq, next, __ATOMIC_RELEASE);
    hb_trace_log("RAPHK   ", app_id, next);
    return 1;
}
#endif
