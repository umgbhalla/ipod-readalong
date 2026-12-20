#ifndef RA_KEY_NAV_H
#define RA_KEY_NAV_H

#include "ra_keys.h"
#include "readalong.h"

/* One press toggles independently. Consecutive seek gestures in the same
 * snapshot update one target. Never run a seek for every intermediate cue. */
typedef struct {
    uint32_t last_seq, lost, first_us;
    uint8_t codes[RA_KEYS_COUNT];
    unsigned count;
} ra_key_batch_t;

static inline unsigned ra_key_collect(hb_shared_t *shared, uint32_t *last, ra_key_batch_t *batch)
{
    batch->count = batch->lost = 0;
    if (!shared || shared->ra_media.magic != HB_RA_MEDIA_MAGIC || !shared->ra_media.claim)
        return 0;
    uint32_t through = __atomic_load_n(&shared->ra_media.seq, __ATOMIC_ACQUIRE);
    while (batch->count < RA_KEYS_COUNT && through != *last) {
        uint32_t trial = *last, lost;
        ra_key_event_t key;
        int ok = ra_keys_next(shared, &trial, through, &key, &lost);
        batch->lost += lost;
        if (!ok) { *last = trial; break; }
        if (batch->count && key.code == RA_KEY_TOGGLE) break;
        *last = trial;
        if (!batch->count) batch->first_us = key.time_us;
        batch->codes[batch->count++] = (uint8_t)key.code;
        if (key.code == RA_KEY_TOGGLE) break;
    }
    batch->last_seq = *last;
    return batch->count;
}

typedef enum {
    RA_NAV_MORE, RA_NAV_NEXT, RA_NAV_PREVIOUS, RA_NAV_RESTART,
    RA_NAV_START, RA_NAV_END, RA_NAV_INVALID
} ra_key_result_t;

/* The caller owns the chapter views. No pointers to a discarded view
 * survive across frame callbacks, including a reverse step within a burst. */
typedef struct {
    ra_key_batch_t batch;
    unsigned cursor;
    int chapter, need;
    int32_t pos_ms;
    ra_key_result_t result;
} ra_key_nav_t;

static inline void ra_key_begin(ra_key_nav_t *p, int chapter, int32_t pos_ms)
{
    p->chapter = p->need = chapter;
    p->pos_ms = pos_ms;
    p->cursor = 0;
    p->result = RA_NAV_MORE;
}

/* Return MORE to load p->need into the non-visible view. At most one
 * chapter per call. Keep the last valid target if the burst hits an edge.
 * Scan chronological cue occurrences, including moved narration. */
static inline ra_key_result_t ra_key_step(ra_key_nav_t *p, const ra_chapter_t *ch, int count)
{
    if (!ch || p->need < 0 || p->need >= count || ch->cue_count < 0 ||
        ch->cue_count > RA_MAX_CUES || p->pos_ms < 0 || !p->batch.count ||
        p->batch.count > RA_KEYS_COUNT) return RA_NAV_INVALID;
    int loaded = p->need;
    while (p->cursor < p->batch.count) {
        unsigned code = p->batch.codes[p->cursor];
        if (code != RA_KEY_NEXT && code != RA_KEY_BACK) return RA_NAV_INVALID;
        int dir = code == RA_KEY_NEXT ? 1 : -1;
        int active = p->chapter == loaded ? ra_cue_at(ch, p->pos_ms) : -1;
        if (active >= 0 && ch->cues[active].kind != RA_CUE_TEXT) active = -1;
        int i = dir > 0 ? 0 : ch->cue_count - 1;
        ra_key_result_t action = dir > 0 ? RA_NAV_NEXT : RA_NAV_PREVIOUS;
        if (active >= 0) {
            i = active + dir;
            if (dir < 0 && (uint32_t)p->pos_ms - ch->cues[active].start_ms > 2000u) {
                action = RA_NAV_RESTART;
                i = active;
            }
        }
        for (; i >= 0 && i < ch->cue_count; i += dir) {
            const ra_cue_t *q = ch->cues + i;
            if (q->kind != RA_CUE_TEXT) continue;
            if (p->chapter == loaded && active < 0 &&
                (dir > 0 ? q->start_ms <= (uint32_t)p->pos_ms
                         : q->start_ms >= (uint32_t)p->pos_ms)) continue;
            if (q->start_ms > INT32_MAX || q->end_ms <= q->start_ms || q->sentence < 0 ||
                q->sentence >= ch->sentence_count) return RA_NAV_INVALID;
            p->chapter = loaded;
            p->pos_ms = (int32_t)q->start_ms;
            p->result = action;
            break;
        }
        if (i < 0 || i >= ch->cue_count) {
            int next = loaded + dir;
            if (next >= 0 && next < count) {
                p->need = next;
                return RA_NAV_MORE;
            }
            if (p->result == RA_NAV_MORE)
                p->result = dir > 0 ? RA_NAV_END : RA_NAV_START;
        }
        ++p->cursor;
        if (p->chapter != loaded) {
            p->need = p->chapter;
            return RA_NAV_MORE;
        }
    }
    return p->result;
}
#endif
