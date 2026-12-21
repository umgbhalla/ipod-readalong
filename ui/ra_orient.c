/* ra_orient.c — see ra_orient.h. */
#include "ra_orient.h"

int ra_orient_vote(int angle)
{
    if(angle == 0) return RA_LAYOUT_PORTRAIT;
    if(angle == RA_ORIENT_LAND_ANGLE) return RA_LAYOUT_LANDSCAPE;
    return -1;
}

void ra_orient_init(ra_orient_t *o, int setting, int launch_angle)
{
    if(o == 0) return;
    *o = (ra_orient_t){ .setting = setting, .layout = RA_LAYOUT_PORTRAIT, .pending = -1 };
    if(setting == RA_ORIENT_LANDSCAPE) o->layout = RA_LAYOUT_LANDSCAPE;
    else if(setting == RA_ORIENT_AUTO && ra_orient_vote(launch_angle) == RA_LAYOUT_LANDSCAPE)
        o->layout = RA_LAYOUT_LANDSCAPE;
}

int ra_orient_wants_sensor(const ra_orient_t *o)
{
    return o != 0 && o->setting == RA_ORIENT_AUTO;
}

int ra_orient_poll(ra_orient_t *o, int angle, uint32_t now_ms, int busy)
{
    if(o == 0 || o->setting != RA_ORIENT_AUTO) return -1;
    int want = ra_orient_vote(angle);
    if(want < 0) return -1;                            /* no vote: keep everything */
    if(want == o->layout) {
        if(o->pending >= 0) o->cancelled++;           /* turned back in time */
        o->pending = -1;
        return -1;
    }
    if(o->pending != want) {
        o->pending = want;
        o->since = now_ms;
        return -1;
    }
    if((uint32_t)(now_ms - o->since) < RA_ORIENT_SETTLE_MS) return -1;
    if(o->committed && (uint32_t)(now_ms - o->last) < RA_ORIENT_LOCKOUT_MS) return -1;
    if(busy) { o->deferred++; return -1; }
    return want;
}

void ra_orient_committed(ra_orient_t *o, int layout, uint32_t now_ms)
{
    if(o == 0) return;
    o->layout = layout;
    o->pending = -1;
    o->last = now_ms;
    o->committed = 1;
    o->commits++;
}

int ra_orient_set_setting(ra_orient_t *o, int setting, int angle)
{
    if(o == 0) return -1;
    if(setting != RA_ORIENT_PORTRAIT && setting != RA_ORIENT_LANDSCAPE) setting = RA_ORIENT_AUTO;
    o->setting = setting;
    o->pending = -1;
    int want = setting == RA_ORIENT_LANDSCAPE ? RA_LAYOUT_LANDSCAPE
             : setting == RA_ORIENT_PORTRAIT ? RA_LAYOUT_PORTRAIT : -1;
    (void)angle;
    return want >= 0 && want != o->layout ? want : -1;
}

static int eq(const char *a, int len, const char *b)
{
    int i = 0;
    for(; i < len && b[i]; i++) if(a[i] != b[i]) return 0;
    return i == len && b[i] == 0;
}

int ra_orient_parse(const char *value, int len)
{
    if(value == 0) return RA_ORIENT_AUTO;
    if(eq(value, len, "portrait")) return RA_ORIENT_PORTRAIT;
    if(eq(value, len, "landscape")) return RA_ORIENT_LANDSCAPE;
    return RA_ORIENT_AUTO;
}

const char *ra_orient_name(int setting)
{
    return setting == RA_ORIENT_PORTRAIT ? "portrait" : setting == RA_ORIENT_LANDSCAPE ? "landscape" : "auto";
}
