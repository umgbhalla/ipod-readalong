/* Keep moves in the owner's synchronous surface. The SDK's memmove
 * copies a byte at a time, even for a viewport of complete pixel rows. */
#include "ra_present.h"
#include "lvgl_private.h"

static lv_display_t *pending;
static int held;

void ra_present_hold(int on) { held = on ? 1 : 0; }
static ra_present_stats_t stats;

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
#if defined(__arm__) && defined(__thumb2__)
    /* The SDK builds with -Os and -fno-builtin. GCC materializes the C
     * temporary on the stack twice per block. Load the complete source
     * block before storing it so even a one-pixel overlap is safe. Use
     * only integer registers: the audio worker shares this CPU. */
    if(backward) { out += n; in += n; }
    while(n >= 8) {
        if(backward) {
            __asm__ volatile("ldmdb %0!, {r2-r6,r8,r10,r12}\n\t"
                             "stmdb %1!, {r2-r6,r8,r10,r12}"
                             : "+&r"(in), "+&r"(out) : : "r2","r3","r4","r5","r6","r8","r10","r12","memory");
        }
        else {
            __asm__ volatile("ldmia %0!, {r2-r6,r8,r10,r12}\n\t"
                             "stmia %1!, {r2-r6,r8,r10,r12}"
                             : "+&r"(in), "+&r"(out) : : "r2","r3","r4","r5","r6","r8","r10","r12","memory");
        }
        n -= 8;
    }
    if(backward) { out -= n; in -= n; }
#else
    while(n >= 8) {
        uint32_t words[8];
        int i = backward ? n - 8 : 0;
        __builtin_memcpy(words, in + i, sizeof(words));
        __builtin_memcpy(out + i, words, sizeof(words));
        if(!backward) { in += 8; out += 8; }
        n -= 8;
    }
#endif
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

/* Project the pre-move damage onto the copied pixels. A pressed row,
 * previously exposed band or word can already be dirty when input runs.
 * Keep the original area too: fixed overlays do not move with the rows.
 * No allocation, and LVGL still owns joining and clipping the final set. */
static bool shift(lv_display_t *d, lv_draw_buf_t *buf, lv_area_t a, int32_t dx, int32_t dy, lv_area_t *band)
{
    uint32_t n = d->inv_p;
    for(uint32_t i = 0; i < n; i++)
        if(lv_area_is_in(&a, &d->inv_areas[i], 0)) return false;   /* e.g. a theme change */
    if(!ra_present_shift(buf, a, dx, dy)) return false;
    lv_area_t moved = a;
    *band = a;
    if(dx > 0) { moved.x1 += dx; band->x2 = moved.x1 - 1; }
    if(dx < 0) { moved.x2 += dx; band->x1 = moved.x2 + 1; }
    if(dy > 0) { moved.y1 += dy; band->y2 = moved.y1 - 1; }
    if(dy < 0) { moved.y2 += dy; band->y1 = moved.y2 + 1; }
    ra_present_publish(d, &moved);
    for(uint32_t i = 0; i < n && d->inv_p >= n; i++) {
        lv_area_t dirty = d->inv_areas[i];
        lv_area_move(&dirty, dx, dy);
        if(lv_area_intersect(&dirty, &dirty, &moved)) lv_inv_area(d, &dirty);
    }
    pending = d;
    return true;
}

void ra_present_fixed(lv_obj_t *o, const lv_area_t *view)
{
    if(!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int32_t ext = lv_obj_get_ext_draw_size(o);
    lv_area_increase(&a, ext, ext);
    if(lv_area_intersect(&a, &a, view)) lv_inv_area(lv_obj_get_display(o), &a);
}

bool ra_present_move(lv_obj_t *obj, lv_area_t a, int32_t x, int32_t y, void *surface)
{
    if(!surface || !obj) return false;
    lv_display_t *d = lv_obj_get_display(obj);
    lv_draw_buf_t *buf = ra_present_buffer(d, surface);
    int32_t dx = x - lv_obj_get_x(obj), dy = y - lv_obj_get_y(obj);
    lv_area_t band;
    if(!buf || !lv_obj_is_visible(obj) || (dx && dy) || !shift(d, buf, a, dx, dy, &band)) {
        stats.refused++;
        return false;
    }
    lv_display_enable_invalidation(d, false);
    lv_obj_set_pos(obj, x, y);
    lv_obj_update_layout(obj);
    lv_display_enable_invalidation(d, true);
    lv_inv_area(d, &band);
    stats.moves++;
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

static bool scroll_copy(lv_obj_t *obj, int32_t dy, void *surface, const lv_area_t *inner);

bool ra_present_scrolled(lv_obj_t *obj, int32_t dy, void *surface)
{
    return ra_present_scrolled_area(obj, dy, surface, NULL);
}

bool ra_present_scrolled_area(lv_obj_t *obj, int32_t dy, void *surface, const lv_area_t *inner)
{
    if(!dy) return false;
    bool ok = scroll_copy(obj, dy, surface, inner);
    if(!ok) stats.refused++;
    return ok;
}

static bool scroll_copy(lv_obj_t *obj, int32_t dy, void *surface, const lv_area_t *inner)
{
    if(!surface || !obj || !dy || scrolled.armed) return false;
    lv_display_t *d = lv_obj_get_display(obj);
    lv_draw_buf_t *buf = ra_present_buffer(d, surface);
    lv_area_t a;
    if(!buf || !lv_obj_is_visible(obj) || !visible_area(obj, &a)) return false;
    lv_area_t scr = {0, 0, lv_display_get_horizontal_resolution(d) - 1,
                     lv_display_get_vertical_resolution(d) - 1};
    if(!lv_area_intersect(&a, &a, &scr)) return false;
    lv_area_t view = a, band;
    if(inner && !lv_area_intersect(&a, &a, inner)) return false;
    if(lv_obj_get_scrollbar_mode(obj) != LV_SCROLLBAR_MODE_OFF ||
       lv_obj_get_ext_draw_size(obj) != 0 || !shift(d, buf, a, 0, dy, &band)) return false;
    if(scrolled.d != d) {
        if(scrolled.d) lv_display_remove_event_cb_with_user_data(scrolled.d, scrolled_inv_cb, &scrolled);
        lv_display_add_event_cb(d, scrolled_inv_cb, LV_EVENT_INVALIDATE_AREA, &scrolled);
        scrolled.d = d;
    }
    scrolled.view = view;
    scrolled.band = band;
    scrolled.armed = 1;
    pending = d;
    stats.scrolled++;
    return true;
}

void ra_present_forget(lv_display_t *d)
{
    if(pending == d) pending = NULL;
    if(!d || scrolled.d != d) return;
    lv_display_remove_event_cb_with_user_data(d, scrolled_inv_cb, &scrolled);
    scrolled.d = NULL;
    scrolled.armed = 0;
}

void ra_present_finish(void)
{
    /* An input read or slide teardown may run after the refresh timer.
     * Drain those invalidations before handing the single surface back.
     * In particular, the last RGB565 snapshot is never a Library frame. */
    lv_display_t *d = pending ? pending : lv_display_get_default();
    pending = NULL;
    if(scrolled.armed) {
        /* The container never asked for its redraw: paint the band now. */
        scrolled.armed = 0;
        lv_inv_area(scrolled.d, &scrolled.band);
    }
    if(d && d->inv_p && lv_display_is_invalidation_enabled(d) &&
       lv_display_get_render_mode(d) == LV_DISPLAY_RENDER_MODE_DIRECT) lv_refr_now(d);
}
