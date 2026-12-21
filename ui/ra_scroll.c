#include "ra_scroll.h"
#include "ra_ui.h"
#include "ra_comp.h"
#include "ra_present.h"
#include "ra_transition.h"
#include "src/core/lv_obj_scroll_private.h"

#define SPEED_WINDOW_MS 50u

static int32_t clamp(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static bool low_lead(void)
{
    const ra_trans_env_t *env = ra_trans_env();
    int32_t lead = env->lead_ms ? env->lead_ms() : -1;
    return lead >= 0 && lead < RA_TR_MIN_LEAD_MS;
}

static void sample(ra_scroll_t *s, int32_t y)
{
    uint32_t now = lv_tick_get();
    /* Press and pressing can be delivered on the same input read. */
    if(s->count && s->t[(s->count - 1) % RA_SCROLL_SAMPLES] == now) s->count--;
    unsigned k = s->count++ % RA_SCROLL_SAMPLES;
    s->t[k] = now;
    s->y[k] = (int16_t)y;
}

void ra_scroll_press(ra_scroll_t *s, int32_t pos, int32_t y)
{
    s->origin = pos;
    s->finger = y;
    s->count = 0;
    sample(s, y);
}

static int32_t rubber(int32_t distance)
{
    return distance * RA_UI_OVERSCROLL_MAX / (distance + 2 * RA_UI_OVERSCROLL_MAX);
}

int32_t ra_scroll_drag(ra_scroll_t *s, int32_t y, int32_t max, bool elastic)
{
    sample(s, y);
    int32_t pos = s->origin + (s->finger - y);
    if(!elastic) return clamp(pos, 0, max);
    /* Catching a spring must not apply resistance to the same pixels twice. */
    int32_t lo = s->origin < 0 ? s->origin : 0;
    int32_t hi = s->origin > max ? s->origin : max;
    if(pos < lo) pos = lo - rubber(lo - pos);
    if(pos > hi) pos = hi + rubber(pos - hi);
    return clamp(pos, -RA_UI_OVERSCROLL_MAX, max + RA_UI_OVERSCROLL_MAX);
}

/* The lift is already a frame after the last contact. Start coasting in
 * that frame instead of freezing until the first timer tick. Never make
 * up more than one frame of travel on a delayed release. */
uint32_t ra_scroll_lift_age(const ra_scroll_t *s)
{
    if(!s->count) return 0;
    uint32_t age = lv_tick_elaps(s->t[(s->count - 1) % RA_SCROLL_SAMPLES]);
    return age > 17 ? 17 : age;
}

bool ra_scroll_release(ra_scroll_t *s, int32_t pos, int32_t max)
{
    /* An UP packet need not carry a valid position. Use the last actual
     * contact and include stationary reads, so holding before lift stops. */
    if(s->count < 2 || pos < 0 || pos > max) return false;
    unsigned end = (s->count - 1) % RA_SCROLL_SAMPLES, begin = end;
    if(lv_tick_elaps(s->t[end]) > SPEED_WINDOW_MS) return false;
    for(unsigned i = 1; i < RA_SCROLL_SAMPLES && i < s->count; i++) {
        unsigned k = (s->count - 1 - i) % RA_SCROLL_SAMPLES;
        if(s->t[end] - s->t[k] > SPEED_WINDOW_MS) break;
        begin = k;
    }
    uint32_t dt = s->t[end] - s->t[begin];
    if(!dt) return false;
    int32_t v = (s->y[begin] - s->y[end]) * 1000 / (int32_t)dt;
    if((v > -RA_UI_FLING_MIN_PX_S && v < RA_UI_FLING_MIN_PX_S) ||
       (pos == 0 && v < 0) || (pos == max && v > 0)) return false;
    s->speed = clamp(v, -RA_UI_FLING_MAX_PX_S, RA_UI_FLING_MAX_PX_S);
    s->pos_m = (int64_t)pos * 1000;
    return true;
}

bool ra_scroll_coast(ra_scroll_t *s, uint32_t dt, int32_t max, bool elastic, int32_t *pos)
{
    if(dt > 50) dt = 50;
    int32_t v = s->speed;
    bool outside = s->pos_m < 0 || s->pos_m > (int64_t)max * 1000;
    /* exp(-k*dt) via the midpoint rule. Integrate the same curve in
     * milli-pixels, independent of the callback rate. Brake past an end. */
    int32_t k = (outside ? 16 : RA_UI_SCROLL_FRICTION) * (int32_t)dt;
    s->speed = v * (2000 - k) / (2000 + k);
    s->pos_m += (v + s->speed) * (int32_t)dt / 2;
    int32_t y = (int32_t)(s->pos_m / 1000);
    int32_t limit = elastic ? RA_UI_OVERSCROLL_MAX : 0;
    *pos = clamp(y, -limit, max + limit);
    int stop = y < 0 || y > max ? RA_UI_BOUNCE_V : RA_UI_SCROLL_STOP_PX_S;
    return y == *pos && (s->speed >= stop || s->speed <= -stop);
}

int32_t ra_scroll_ease(int32_t from, int32_t to, uint32_t elapsed, uint32_t duration)
{
    /* Reserve a pixel per display tick, then ease the remaining distance
     * out cubically. The last pixel of a short spring must not hang for
     * 200 ms and jump into place after the finger has gone. */
    int32_t distance = LV_ABS(to - from);
    if(duration > (uint32_t)distance * 16) duration = (uint32_t)distance * 16;
    if(elapsed >= duration) return to;
    int32_t steps = (int32_t)(duration + 15) / 16;
    int32_t q = (int32_t)((duration - elapsed) * 1024 / duration);
    int32_t cubic = (q * q * q + 524288) / 1048576;
    int32_t left = (steps * q + (distance - steps) * cubic + 512) / 1024;
    return to + (from > to ? left : -left);
}

/* All lists use LVGL's scroll coordinates (including programmatic moves
 * and row recycling). Only the gesture integrator replaces LVGL's throw. */
static void cancel_motion(ra_list_t *l)
{
    if(l->timer) lv_timer_delete(l->timer);
    l->timer = NULL;
    l->down = l->dragging = l->caught = l->returning = 0;
}

static void list_changed(lv_event_t *e)
{
    ra_list_t *l = lv_event_get_user_data(e);
    int32_t y = lv_obj_get_scroll_y(l->view);
    int32_t dy = l->pos - y;
    l->pos = y;
    if(!dy) return;
    /* A host placement (for example, reveal the playing chapter) cancels
     * the old trajectory. Do not jump back to it on the next tick. */
    if(!l->placing && l->timer) cancel_motion(l);
    const ra_trans_env_t *env = ra_trans_env();
    if(env->surface && !low_lead() && !ra_trans_active() && lv_obj_is_visible(l->view)) {
        lv_area_t view;
        lv_obj_get_coords(l->view, &view);
        ra_present_fixed(l->header, &view);
        ra_present_fixed(l->thumb, &view);
        ra_comp_scroll(l->edges, l->view, view, dy, env->surface, true);
    }
    if(l->header) ra_comp_header_raise(l->header, y > 0);
    if(l->thumb) ra_comp_scroll_thumb_set(l->thumb, y, l->max, l->max + lv_obj_get_height(l->view));
}

static void place(ra_list_t *l, int32_t pos)
{
    if(pos == l->pos) return;
    l->placing = 1;
    lv_obj_scroll_by_raw(l->view, 0, l->pos - pos);
    l->placing = 0;
}

void ra_list_stop(ra_list_t *l)
{
    /* A panel can cover the list mid-spring. It will come back without
     * a timer, so leave its content inside the scrollable range. */
    bool active = ra_list_busy(l);
    cancel_motion(l);
    if(active) place(l, clamp(l->pos, 0, l->max));
}

bool ra_list_busy(const ra_list_t *l) { return l->down || l->timer; }

int ra_list_first(const ra_list_t *l, int top, int row_height, int count, int slots)
{
    if(count <= slots || l->pos <= top) return 0;
    return clamp((l->pos - top) / row_height - 1, 0, count - slots);
}

static void tick(lv_timer_t *tm);

static void release(ra_list_t *l, bool coast)
{
    l->bounce_from = l->pos;
    l->bounce_to = clamp(l->pos, 0, l->max);
    l->returning = l->bounce_from != l->bounce_to;
    if(low_lead() || (!l->returning && (!coast || !ra_scroll_release(&l->track, l->pos, l->max)))) {
        place(l, l->bounce_to);
        ra_list_stop(l);
        return;
    }
    uint32_t age = coast ? ra_scroll_lift_age(&l->track) : 0;
    l->last = l->start = lv_tick_get() - age;
    if(!l->timer) l->timer = lv_timer_create(tick, RA_SCROLL_TICK_MS, l);
    if(!l->timer) place(l, l->bounce_to);
    else if(age) tick(l->timer);
}

static void tick(lv_timer_t *tm)
{
    ra_list_t *l = lv_timer_get_user_data(tm);
    if(!lv_obj_is_visible(l->view) || ra_trans_active() || low_lead()) {
        ra_list_stop(l);
        return;
    }
    uint32_t now = lv_tick_get();
    if(l->returning) {
        place(l, ra_scroll_ease(l->bounce_from, l->bounce_to, now - l->start, RA_UI_BOUNCE_MS));
        if(l->pos == l->bounce_to) ra_list_stop(l);
        return;
    }
    int32_t y;
    bool moving = ra_scroll_coast(&l->track, now - l->last, l->max, true, &y);
    l->last = now;
    place(l, y);
    if(!moving) release(l, false);
}

void ra_list_init(ra_list_t *l, lv_obj_t *obj, int pull)
{
    l->view = obj;
    l->pull = (uint8_t)pull;
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(obj, LV_DIR_NONE); /* gesture ownership, not a second LVGL throw */
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(obj, list_changed, LV_EVENT_SCROLL, l);
}

bool ra_list_input(ra_list_t *l, lv_event_code_t code, lv_point_t p)
{
    if(code == LV_EVENT_PRESSED) {
        bool caught = l->timer != NULL;
        lv_area_t a;
        lv_obj_get_coords(l->view, &a);
        if(p.x < a.x1 || p.x > a.x2 || p.y < a.y1 || p.y > a.y2) return false;
        cancel_motion(l);  /* catch a spring at the displayed position */
        l->max = lv_obj_get_scroll_y(l->view) + lv_obj_get_scroll_bottom(l->view);
        if(l->max <= 0) return false;
        l->caught = caught;
        l->down = 1;
        l->press = p;
        l->start = lv_tick_get();
        ra_scroll_press(&l->track, l->pos, p.y);
    }
    if(!l->down) return false;
    if(code == LV_EVENT_PRESSING) {
        if(!l->dragging) {
            int dx = LV_ABS(p.x - l->press.x), dy = LV_ABS(p.y - l->press.y);
            if(dx < RA_UI_TAP_SLOP && dy < RA_UI_TAP_SLOP) {
                if(!l->caught && lv_tick_elaps(l->start) >= RA_UI_LONG_PRESS_MS) l->down = 0;
                return false;
            }
            if(dx >= dy || (l->pull == RA_PULL_TOP && l->pos == 0 && p.y > l->press.y) ||
               (l->pull == RA_PULL_BOTTOM && l->pos == l->max && p.y < l->press.y)) {
                l->down = 0;
                if(l->caught) release(l, false);
                return false;
            }
            l->dragging = 1;
            lv_obj_t *active = lv_indev_get_active_obj();
            if(active) lv_obj_remove_state(active, LV_STATE_PRESSED);
        }
        place(l, ra_scroll_drag(&l->track, p.y, l->max, !low_lead()));
    }
    if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        bool drag = l->dragging;
        bool consume = drag || l->caught;
        l->down = l->dragging = l->caught = 0;
        if(consume) {
            release(l, drag && code == LV_EVENT_RELEASED);
            if(code == LV_EVENT_RELEASED) lv_indev_reset(lv_indev_active(), NULL);
        }
        return consume;
    }
    return l->dragging;
}
