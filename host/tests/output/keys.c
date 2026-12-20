#include "ra_keys.h"
#include <assert.h>
#include <stddef.h>

int main(void)
{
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
