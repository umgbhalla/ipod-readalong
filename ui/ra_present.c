/* Keep moves in the owner's synchronous surface. The SDK's memmove
 * copies a byte at a time, even for a viewport of complete pixel rows. */
#include "ra_present.h"
#include "lvgl_private.h"

#define RA_PRESENT_STALE_MAX 8

static lv_display_t *pending;
static int held;

void ra_present_hold(int on) { held = on ? 1 : 0; }
static int last_why;
static ra_present_stats_t stats;

int ra_present_why(void) { return last_why; }
const ra_present_stats_t *ra_present_stats(void) { return &stats; }

static bool rotated(lv_display_t *d)
{
    lv_display_rotation_t r = lv_display_get_rotation(d);
    return r == LV_DISPLAY_ROTATION_90 || r == LV_DISPLAY_ROTATION_270;
}

lv_draw_buf_t *ra_present_buffer(lv_display_t *d, void *surface)
{
    if(held || !surface || !d || d->rendering_in_progress || !lv_display_is_invalidation_enabled(d) ||
       lv_display_get_render_mode(d) != LV_DISPLAY_RENDER_MODE_DIRECT ||
       lv_display_is_double_buffered(d) ||
       lv_display_get_color_format(d) != LV_COLOR_FORMAT_XRGB8888) return NULL;
    lv_draw_buf_t *b = lv_display_get_buf_active(d);
    if(!b || !b->data || b->header.w != lv_display_get_horizontal_resolution(d) ||
       b->header.h != lv_display_get_vertical_resolution(d)) return NULL;
    if(rotated(d)) {
        if(!lv_display_get_flush_cb(d) ||
           (surface != b->data && surface != lv_display_get_user_data(d))) return NULL;
    }
    else if(surface != b->data) return NULL;
    return b;
}

void ra_present_publish(lv_display_t *d, const lv_area_t *area)
{
    if(!rotated(d)) return;
    /* The synchronous SDK flush maps logical pixels to the panel and
     * sets opaque alpha. It also knows which side the Home key is on. */
    lv_display_get_flush_cb(d)(d, area, lv_display_get_buf_active(d)->data);
}

#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3")))
#endif
static void move_pixels(uint32_t *out, const uint32_t *in, int n)
{
    int backward = out > in;
    while(n >= 8) {
        uint32_t words[8];
        int i = backward ? n - 8 : 0;
        __builtin_memcpy(words, in + i, sizeof(words));
        __builtin_memcpy(out + i, words, sizeof(words));
        if(!backward) { in += 8; out += 8; }
        n -= 8;
    }
    for(int j = 0; j < n; j++) {
        int i = backward ? n - 1 - j : j;
        out[i] = in[i];
    }
}

bool ra_present_shift(lv_draw_buf_t *b, lv_area_t a, int32_t dx, int32_t dy)
{
    if(!b || !b->data || (uintptr_t)b->data % 4 || b->header.cf != LV_COLOR_FORMAT_XRGB8888 ||
       b->header.stride % 4 || b->header.stride < b->header.w * 4 ||
       b->data_size < b->header.stride * b->header.h ||
       a.x1 < 0 || a.y1 < 0 || a.x2 >= b->header.w || a.y2 >= b->header.h ||
       a.x2 < a.x1 || a.y2 < a.y1 || (!dx && !dy)) return false;
    int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    if(dx >= w || dx <= -w || dy >= h || dy <= -h) return false;
    int stride = b->header.stride / 4;
    int cols = w - (dx > 0 ? dx : -dx), rows = h - (dy > 0 ? dy : -dy);
    int x = a.x1 + (dx < 0 ? -dx : 0);
    int y = dy > 0 ? a.y2 - dy : a.y1 - dy;
    uint32_t *p = (uint32_t *)b->data;
    if(cols == stride) {
        int src = a.y1 + (dy < 0 ? -dy : 0);
        move_pixels(p + (src + dy) * stride, p + src * stride, rows * stride);
    }
    else {
        for(int j = 0; j < rows; j++, y += dy > 0 ? -1 : 1)
            move_pixels(p + (y + dy) * stride + x + dx, p + y * stride + x, cols);
    }
    return true;
}

static bool move(lv_obj_t *obj, lv_area_t a, int32_t x, int32_t y, void *surface);

bool ra_present_move(lv_obj_t *obj, lv_area_t a, int32_t x, int32_t y, void *surface)
{
    bool ok = move(obj, a, x, y, surface);
    if(ok) stats.moves++;
    else stats.refused++;
    return ok;
}

static bool move(lv_obj_t *obj, lv_area_t a, int32_t x, int32_t y, void *surface)
{
    last_why = 1;
    if(!surface || !obj) return false;
    lv_display_t *d = lv_obj_get_display(obj);
    lv_draw_buf_t *buf = ra_present_buffer(d, surface);
    last_why = 2;
    if(!buf || !lv_obj_is_visible(obj)) return false;
    int32_t dx = x - lv_obj_get_x(obj), dy = y - lv_obj_get_y(obj);
    last_why = 3;
    if(dx && dy) return false;
    /* Pending invalidations over the viewport (a highlight change, the word
     * underline, a stationary overlay the owner invalidated first) hold
     * stale pixels: they move too, so their moved copies redraw as well
     * as the areas themselves. Too many (or an overflowed list) redraw
     * normally. */
    last_why = 4;
    lv_area_t stale[RA_PRESENT_STALE_MAX];
    int ns = 0;
    if(d->inv_p >= LV_INV_BUF_SIZE) return false;
    for(uint32_t i = 0; i < d->inv_p; i++) {
        lv_area_t dirty;
        if(d->inv_area_joined[i] || !lv_area_intersect(&dirty, &a, &d->inv_areas[i])) continue;
        /* Never move stale content that redraws anyway (the whole viewport). */
        if(ns == RA_PRESENT_STALE_MAX || lv_area_is_in(&a, &d->inv_areas[i], 0)) return false;
        lv_area_move(&dirty, dx, dy);
        if(lv_area_intersect(&dirty, &dirty, &a)) stale[ns++] = dirty;
    }
    last_why = 5;
    if(!ra_present_shift(buf, a, dx, dy)) return false;
    last_why = 0;
    lv_area_t moved = a;
    if(dx > 0) moved.x1 += dx;
    if(dx < 0) moved.x2 += dx;
    if(dy > 0) moved.y1 += dy;
    if(dy < 0) moved.y2 += dy;
    ra_present_publish(d, &moved);
    lv_display_enable_invalidation(d, false);
    lv_obj_set_pos(obj, x, y);
    lv_obj_update_layout(obj);
    lv_display_enable_invalidation(d, true);
    if(dx > 0) a.x2 = a.x1 + dx - 1;
    if(dx < 0) a.x1 = a.x2 + dx + 1;
    if(dy > 0) a.y2 = a.y1 + dy - 1;
    if(dy < 0) a.y1 = a.y2 + dy + 1;
    lv_inv_area(d, &a);
    for(int i = 0; i < ns; i++) lv_inv_area(d, &stale[i]);
    pending = d;
    return true;
}

/* One scroll copy waits for the container's own invalidation (LVGL sends
 * it right after LV_EVENT_SCROLL) and narrows it to the exposed band. */
static struct {
    lv_display_t *d;
    lv_area_t view, band;
    int armed;
} scrolled;

static void scrolled_inv_cb(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    if(!scrolled.armed || !a || lv_event_get_current_target(e) != scrolled.d) return;
    /* Anything but the whole viewport (a row rebinding, a label) redraws
     * as LVGL asked: correct pixels on top of the copy. */
    if(a->x1 != scrolled.view.x1 || a->y1 != scrolled.view.y1 ||
       a->x2 != scrolled.view.x2 || a->y2 != scrolled.view.y2) return;
    *a = scrolled.band;
    scrolled.armed = 0;
}

/* The visible part of obj: its coordinates clipped by every parent. */
static bool visible_area(lv_obj_t *obj, lv_area_t *out)
{
    lv_obj_get_coords(obj, out);
    for(lv_obj_t *p = lv_obj_get_parent(obj); p; p = lv_obj_get_parent(p)) {
        lv_area_t pa;
        lv_obj_get_coords(p, &pa);
        if(!lv_area_intersect(out, out, &pa)) return false;
    }
    return true;
}

static bool scroll_copy(lv_obj_t *obj, int32_t dy, void *surface);

bool ra_present_scrolled(lv_obj_t *obj, int32_t dy, void *surface)
{
    if(!dy) return false;
    bool ok = scroll_copy(obj, dy, surface);
    if(!ok) stats.refused++;
    return ok;
}

static bool scroll_copy(lv_obj_t *obj, int32_t dy, void *surface)
{
    if(!surface || !obj || !dy || scrolled.armed) return false;
    lv_display_t *d = lv_obj_get_display(obj);
    lv_draw_buf_t *buf = ra_present_buffer(d, surface);
    lv_area_t a;
    if(!buf || !lv_obj_is_visible(obj) || !visible_area(obj, &a)) return false;
    lv_area_t scr = {0, 0, lv_display_get_horizontal_resolution(d) - 1,
                     lv_display_get_vertical_resolution(d) - 1};
    if(!lv_area_intersect(&a, &a, &scr)) return false;
    /* Never move stale content, e.g. a pressed row or an earlier band. */
    for(uint32_t i = 0; i < d->inv_p; i++) {
        lv_area_t dirty;
        if(lv_area_intersect(&dirty, &a, &d->inv_areas[i])) return false;
    }
    /* The container must draw nothing of its own past its content (no
     * scrollbar, no shadow): the copy covers exactly its children. */
    if(lv_obj_get_scrollbar_mode(obj) != LV_SCROLLBAR_MODE_OFF ||
       lv_obj_get_ext_draw_size(obj) != 0) return false;
    if(!ra_present_shift(buf, a, 0, dy)) return false;
    lv_area_t moved = a, band = a;
    if(dy > 0) { moved.y1 += dy; band.y2 = a.y1 + dy - 1; }
    else { moved.y2 += dy; band.y1 = a.y2 + dy + 1; }
    ra_present_publish(d, &moved);
    if(scrolled.d != d) {
        if(scrolled.d) lv_display_remove_event_cb_with_user_data(scrolled.d, scrolled_inv_cb, &scrolled);
        lv_display_add_event_cb(d, scrolled_inv_cb, LV_EVENT_INVALIDATE_AREA, &scrolled);
        scrolled.d = d;
    }
    scrolled.view = a;
    scrolled.band = band;
    scrolled.armed = 1;
    pending = d;
    stats.scrolled++;
    return true;
}

void ra_present_forget(lv_display_t *d)
{
    if(!d || scrolled.d != d) return;
    lv_display_remove_event_cb_with_user_data(d, scrolled_inv_cb, &scrolled);
    scrolled.d = NULL;
    scrolled.armed = 0;
}

void ra_present_finish(void)
{
    /* A pointer read may follow this tick's refresh timer. Fill the exposed
     * strip in this frame even in that order. */
    lv_display_t *d = pending;
    pending = NULL;
    if(scrolled.armed) {
        /* The container never asked for its redraw: paint the band now. */
        scrolled.armed = 0;
        lv_inv_area(scrolled.d, &scrolled.band);
    }
    if(d && d->inv_p) lv_refr_now(d);
}
