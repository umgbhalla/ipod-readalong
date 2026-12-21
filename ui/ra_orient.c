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

int ra_orient_sense(ra_orient_sense_t *s, const int32_t raw[3], uint32_t now_us)
{
    if(s == 0 || raw == 0) return 0;
    int32_t a0 = raw[0], a1 = raw[1], a2 = raw[2];
    s->raw[0] = a0; s->raw[1] = a1; s->raw[2] = a2;
    s->samples++;
    int vote = s->angle;
    if(a0 >= -81920 && a0 <= 81920 && a1 >= -81920 && a1 <= 81920 && a2 >= -81920 && a2 <= 81920) {
        int32_t x = a0, y = a1 < 0 ? -a1 : a1, ax = x < 0 ? -x : x;
        int neg = s->home_x > 0 ? 360 - RA_ORIENT_NEG_X_ANGLE : RA_ORIENT_NEG_X_ANGLE;
        if(x <= -26214 && ax > y + 9830) vote = neg;
        if(x >= 26214 && ax > y + 9830) vote = 360 - neg;
        if(y >= 26214 && y > ax + 9830) vote = 0;
    }
    if(vote != s->candidate || now_us - s->last_us > 150000u) {
        s->candidate = vote;
        s->since_us = now_us;
    }
    else if(vote != s->angle && now_us - s->since_us >= 200000u) {
        s->angle = vote;
        s->changed = 1;
    }
    s->last_us = now_us;
    return s->angle;
}

int ra_orient_learning(const ra_orient_t *o, int shown_layout)
{
    return o != 0 && o->setting == RA_ORIENT_LANDSCAPE && shown_layout == RA_LAYOUT_LANDSCAPE;
}

int ra_orient_learn(ra_orient_sense_t *s, const int32_t raw[3], uint32_t now_us)
{
    if(s == 0 || raw == 0) return 0;
    int32_t x = raw[0], y = raw[1] < 0 ? -raw[1] : raw[1], ax = x < 0 ? -x : x;
    s->raw[0] = raw[0]; s->raw[1] = raw[1]; s->raw[2] = raw[2];
    s->samples++;
    int sign = ax >= 39322 && ax <= 81920 && ax > y + 9830 ? (x < 0 ? -1 : 1) : 0;
    if(sign == 0 || sign != s->learn || now_us - s->learn_last_us > 150000u) {
        s->learn = sign;
        s->learn_since_us = now_us;
    }
    s->learn_last_us = now_us;
    if(sign == 0 || sign == s->home_x) return 0;
    if(now_us - s->learn_since_us < (s->home_x ? RA_ORIENT_RELEARN_MS : RA_ORIENT_LEARN_MS) * 1000u) return 0;
    s->home_x = sign;
    s->angle = s->candidate = RA_ORIENT_LAND_ANGLE;     /* the pose it was learned in */
    return 1;
}

int ra_orient_mg(int32_t raw)
{
    int64_t v = (int64_t)raw * 1000;
    return (int)(v >= 0 ? v >> 16 : -((-v) >> 16));
}

uint32_t ra_orient_trace_a(int event, int setting, int layout, int value)
{
    return ((uint32_t)event & 0xffu) << 24 | ((uint32_t)setting & 0xfu) << 20 |
           ((uint32_t)layout & 0xfu) << 16 | ((uint32_t)value & 0xffffu);
}

static uint32_t clamp16(int v) { return (uint32_t)(v < -32767 ? -32767 : v > 32767 ? 32767 : v) & 0xffffu; }

uint32_t ra_orient_trace_b(const int32_t *raw)
{
    if(raw == 0) return 0x80008000u;
    return clamp16(ra_orient_mg(raw[0])) << 16 | clamp16(ra_orient_mg(raw[1]));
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
