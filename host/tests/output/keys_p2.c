/* Build against P2's actual headers. No platform binary or device required. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "ra_key_nav.h"

static uint32_t now, posted;
static uint32_t hb_time_uptime_us(void) { return ++now; }
static void hb_trace_log(const char *tag, uint32_t a, uint32_t b)
{
    if (!strcmp(tag, "RAKEYEV")) assert(a >= 1 && a <= 7 && b == now);
    else {
        assert(!strcmp(tag, "RAPHK   ") && a == RA_KEYS_APP_ID);
        ++posted;
    }
}
#include <hb_keys_dispatch.h>

int main(void)
{
    hb_shared_t m = {0};
    m.platform = HB_PLATFORM;
    hb_keys_reset(&m);
    m.ra_media.seq = UINT32_MAX - 1;
    uint32_t last = 0;
    assert(!ra_keys_claim(&m, &last, 1));
    m.key_armed = 1;
    assert(!ra_keys_claim(&m, &last, 1));
    m.foreground = RA_KEYS_APP_ID;
    assert(ra_keys_claim(&m, &last, 1) == 2);
    const char *names[] = {
        "HandlePlayPause", "HandlePlayPauseDoubleClick", "HandlePlayPauseTripleClick",
        "HandleMikeyCenter", "HandleMikeyCenterDoubleClick", "HandleMikeyCenterTripleClick"
    };
    for (unsigned i = 0; i < 6; ++i) {
        assert(!hb_key_dispatch(&m, RA_KEYS_APP_ID + 1, names[i], 0));
        assert(hb_key_dispatch(&m, RA_KEYS_APP_ID, names[i], 1));
        assert(posted == i);
        assert(hb_key_dispatch(&m, RA_KEYS_APP_ID, names[i], 0));
    }
    assert(!hb_key_dispatch(&m, RA_KEYS_APP_ID, "HandlePlayPauseReleased", 0));
    assert(!hb_key_dispatch(&m, RA_KEYS_APP_ID, "HandleMikeyCenterPressAndHold", 0));
    assert(!hb_key_dispatch(&m, RA_KEYS_APP_ID, "HandleVolumeUp", 0));
    assert(posted == 6 && m.ra_media.seq == 4);
    ra_key_batch_t b = {0};
    for (unsigned i = 0; i < 2; ++i) {
        assert(ra_key_collect(&m, &last, &b) == 1 && b.codes[0] == RA_KEY_TOGGLE);
        assert(ra_key_collect(&m, &last, &b) == 2 && !b.lost);
        assert(b.codes[0] == RA_KEY_NEXT && b.codes[1] == RA_KEY_BACK);
    }
    assert(last == 4 && !ra_key_collect(&m, &last, &b));
    assert(ra_keys_claim(&m, &last, 0));
    assert(!hb_key_dispatch(&m, RA_KEYS_APP_ID, names[0], 0));
    m.ra_media.claim = 3;
    assert(!ra_keys_claim(&m, &last, 1) && !ra_keys_claim(&m, &last, 0));
    assert(m.ra_media.claim == 3);
}
