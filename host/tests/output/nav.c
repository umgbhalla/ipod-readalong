/* Exercise the actual key reader and cue lookup without hardware or LVGL. */
#include "ra_key_nav.h"
#include "hb_sdk.h"
#include "../../../tools/keys/ra_keys_dispatch.h"
#include <assert.h>
#include <string.h>

static ra_chapter_t ch[3];
static uint32_t now;
uint32_t hb_time_uptime_us(void) { return ++now; }
void hb_trace_log(const char *tag, uint32_t a, uint32_t b)
{
    (void)tag; (void)a; (void)b;
}
static void run(int ci, int32_t pos, const char *codes, int dest, int32_t target,
                ra_key_result_t expected)
{
    ra_key_nav_t p = {0};
    for (; *codes; ++codes)
        p.batch.codes[p.batch.count++] = *codes == '>' ? RA_KEY_NEXT : RA_KEY_BACK;
    ra_key_begin(&p, ci, pos);
    ra_key_result_t result;
    unsigned n = 0;
    do {
        assert(++n <= 4 * RA_KEYS_COUNT && p.need >= 0 && p.need < 3);
        result = ra_key_step(&p, &ch[p.need], 3);
    } while (result == RA_NAV_MORE);
    assert(result == expected && p.pos_ms == target && p.chapter == dest && p.need == dest);
}

static void collect(void)
{
    ra_keys_shared_t s = {0};
    ra_key_nav_t p = {0};
    hb_shared_t *m = &s.base;
    uint32_t seq;
    ra_keys_reset(&s);
    m->ra_media.seq = UINT32_MAX - 1;
    assert(ra_keys_claim(m, &seq, 1) == 2);
    const char *names[] = {"HandlePlayPause", "HandlePlayPauseDoubleClick",
                           "HandlePlayPauseTripleClick"};
    unsigned actions[] = {1,1,2,0,0,2};
    for (unsigned i = 0; i < sizeof actions / sizeof actions[0]; ++i)
        assert(ra_key_dispatch(&s, RA_KEYS_APP_ID, names[actions[i]], 0));
    assert(ra_key_collect(m, &seq, &p.batch) == 3);
    assert(!p.batch.lost && p.batch.last_seq == 1 && p.batch.first_us == 1);
    ra_key_begin(&p, 0, 1000);
    assert(ra_key_step(&p, ch, 3) == RA_NAV_PREVIOUS && p.pos_ms == 7488);
    for (unsigned i = 0; i < 2; ++i) {
        assert(ra_key_collect(m, &seq, &p.batch) == 1);
        assert(p.batch.codes[0] == RA_KEY_TOGGLE && p.batch.last_seq == 2+i);
    }
    assert(ra_key_collect(m, &seq, &p.batch) == 1 && p.batch.codes[0] == RA_KEY_BACK);
    assert(!ra_key_collect(m, &seq, &p.batch));
    assert(ra_keys_claim(m, &seq, 0) && !ra_key_collect(m, &seq, &p.batch));
    hb_shared_t legacy = {0};
    legacy.ra_media.magic = HB_RA_MEDIA_MAGIC;
    legacy.ra_media.action = RA_KEY_TOGGLE;
    assert(ra_keys_claim(&legacy, &seq, 1) == 1);
    legacy.ra_media.seq += 2;
    assert(ra_key_collect(&legacy, &seq, &p.batch) == 1 && seq == 1);
    assert(ra_key_collect(&legacy, &seq, &p.batch) == 1 && seq == 2);
    assert(!ra_key_collect(&legacy, &seq, &p.batch));
}

int main(void)
{
    /* Moved passages, a repeat, quiet gaps, an audio-only chapter. */
    ra_cue_t a[] = {{0,6888,0,RA_CUE_TEXT,0}, {7488,11128,2,RA_CUE_TEXT,0},
                   {11728,15396,1,RA_CUE_TEXT,0}, {15996,20777,0,RA_CUE_TEXT,0},
                   {21377,25362,3,RA_CUE_TEXT,0}, {26562,27975,-1,RA_CUE_UNMATCHED,0}};
    ra_cue_t b[] = {{28000,28400,-1,RA_CUE_GAP,0}};
    ra_cue_t c[] = {{28475,32871,0,RA_CUE_TEXT,0}, {33471,38564,1,RA_CUE_TEXT,0}};
    ch[0].sentence_count = 4;
    ch[0].cue_count = 6;
    ch[1].cue_count = 1;
    ch[2].sentence_count = 2;
    ch[2].cue_count = 2;
    memcpy(ch[0].cues, a, sizeof a);
    memcpy(ch[1].cues, b, sizeof b);
    memcpy(ch[2].cues, c, sizeof c);
    run(0,0,"<",0,0,RA_NAV_START);
    run(0,0,">",0,7488,RA_NAV_NEXT);
    run(0,9488,"<",0,0,RA_NAV_PREVIOUS);
    run(0,9489,"<",0,7488,RA_NAV_RESTART);
    run(0,9489,"<<",0,0,RA_NAV_PREVIOUS);
    run(0,6888,"<",0,0,RA_NAV_PREVIOUS);
    run(0,6888,">",0,7488,RA_NAV_NEXT);
    run(0,12000,">",0,15996,RA_NAV_NEXT);
    run(0,18099,"<",0,15996,RA_NAV_RESTART);
    run(0,23300,">",2,28475,RA_NAV_NEXT);
    run(0,26750,"<",0,21377,RA_NAV_PREVIOUS);
    run(0,26750,">",2,28475,RA_NAV_NEXT);
    run(1,28100,"<",0,21377,RA_NAV_PREVIOUS);
    run(1,28100,">",2,28475,RA_NAV_NEXT);
    run(2,28475,"<",0,21377,RA_NAV_PREVIOUS);
    run(2,38564,"<",2,33471,RA_NAV_PREVIOUS);
    run(2,35000,">",2,35000,RA_NAV_END);
    run(0,21000,">>>",2,33471,RA_NAV_NEXT);
    run(0,21000,">>><<",0,21377,RA_NAV_PREVIOUS);
    run(0,21000,">>>>",2,33471,RA_NAV_NEXT);
    run(0,0,"<>",0,7488,RA_NAV_NEXT);
    collect();
    ch[2].cues[0].sentence = 99;
    run(2,0,">",2,0,RA_NAV_INVALID);
    ch[2].cue_count = 0;
    run(0,25000,">",0,25000,RA_NAV_END);
    run(0,25000,"><",0,21377,RA_NAV_RESTART);
    return 0;
}
