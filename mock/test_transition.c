/* Compare every direct surface pixel with a scalar reference, then hand
 * the display back to LVGL and verify a normal redraw. No SDL window. */
#include "ra_transition.h"
#include "ra_present.h"
#include "ra_depth.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = RA_TR_W, H = RA_TR_H };
static uint32_t fb[W * H];
static uint32_t panel[W * H];
static uint16_t *images[2];
static unsigned allocations, flushes;
static int32_t lead = RA_TR_MIN_LEAD_MS;

static void *allocate(uint32_t size)
{
    void *p = malloc(size);
    assert(p);
    if(allocations < 2) {
        assert(size >= RA_TR_SNAP_BYTES);
        images[allocations] = p;
    }
    allocations++;
    return p;
}

static void release(void *p)
{
    assert(allocations > 0);
    allocations--;
    free(p);
}

static int32_t lead_ms(void) { return lead; }

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *data)
{
    assert(data == (uint8_t *)fb);
    lv_display_rotation_t angle = lv_display_get_rotation(disp);
    if(angle == LV_DISPLAY_ROTATION_90 || angle == LV_DISPLAY_ROTATION_270) {
        for(int y = area->y1; y <= area->y2; y++) for(int x = area->x1; x <= area->x2; x++) {
            int i = angle == LV_DISPLAY_ROTATION_90 ? (H-1-x)*W + y : x*W + W-1-y;
            panel[i] = fb[y*H+x];
        }
    }
    flushes++;
    lv_display_flush_ready(disp);
}

static int home_calls;
static int home_ok(void *ctx)
{
    (void)ctx;
    home_calls++;
    return 1;
}

static int destination(void *ctx, int kind, int on)
{
    return 1;
}

/* Along the drag axis, u=0 is always the side being uncovered. */
static int index_at(int kind, int u, int v)
{
    if(kind == RA_TR_LIBRARY) return W * v + u;
    return (kind == RA_TR_CONTENTS ? H - 1 - u : u) * W + v;
}

static uint32_t color(uint16_t c, unsigned k)
{
    unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    r = ((8 * r + r / 4) * k) / 256;
    g = ((4 * g + g / 16) * k) / 256;
    b = ((8 * b + b / 4) * k) / 256;
    return 0xff000000u | r << 16 | g << 8 | b;
}

static void compare(int kind)
{
    lv_display_t *disp = lv_display_get_default();
    assert(ra_trans_begin(kind, lv_screen_active(), destination, NULL));
    assert(!lv_display_is_invalidation_enabled(disp));
    assert(allocations == 2);   /* the snapshots only: the shadow is .rodata */
    int plen = 0;
    const uint8_t *prof = ra_depth_profile(kind == RA_TR_LIBRARY ? RA_DEPTH_LEFT :
                                           kind == RA_TR_CONTENTS ? RA_DEPTH_DOWN : RA_DEPTH_UP, 0, &plen);
    assert(plen > 0 && plen <= RA_TR_SHADOW_PX);
    /* Every RGB565 value, solid runs, alternating pairs, odd edges. */
    for(unsigned i = 0; i < W * H; i++) {
        images[0][i] = i < 65536 ? i : i / 79;
        images[1][i] = i < 65536 ? 65535 - i : i & 1 ? 0x1234 : 0xabcd;
    }
    unsigned before = flushes;
    int max = ra_trans_distance(kind);
    /* Move one pixel at a time in both directions, then jump between
     * widely separated offsets with different word alignments. */
    int jumps[] = { 41, 9, max - 3, max - 21, 5, max };
    int positions = 2 * max + 1 + (int)(sizeof jumps / sizeof jumps[0]);
    for(int i = 0; i < positions; i++) {
        int d = i <= max ? i : i <= 2 * max ? 2 * max - i : jumps[i - 2 * max - 1];
        ra_trans_drag(d);
        ra_trans_present();
        ra_trans_present(); /* a stationary finger must cost no extra blit */
        for(int u = 0; u < max; ++u) {
            int from = u - d;
            int k = 256;
            if(u < d) {
                from = u + (max - d) / RA_TR_PARALLAX_DIV;
                k -= RA_TR_DIM_MAX_OPA * (max - d) / max * 256 / 255;
                int dist = d - 1 - u;      /* from the moving edge */
                if(dist < plen && prof[dist]) k = k * (255 - prof[dist]) / 255;
            }
            for(int v = 0; v < W * H / max; v++) {
                uint16_t c = images[u < d][index_at(kind, from, v)];
                assert(fb[index_at(kind, u, v)] == color(c, k));
            }
        }
    }
    assert(flushes == before);
    assert(ra_trans_release() == 1);
    assert(ra_trans_last()->surface_frames == (uint32_t)positions);
    assert(!allocations && !ra_trans_active() && lv_display_is_invalidation_enabled(disp));
    lv_refr_now(disp);
    assert(flushes > before);
}

/* The drawer: the page dims under the rising sheet, the L3 up profile
 * darkens the lines above its edge, the sheet shows its rows from its rest
 * top. Every pixel at every rise, opening and closing. */
static void compare_sheet(int kind)
{
    lv_display_t *disp = lv_display_get_default();
    assert(ra_trans_begin(kind, lv_screen_active(), destination, NULL));
    assert(allocations == 2);
    int plen = 0;
    const uint8_t *prof = ra_depth_profile(RA_DEPTH_UP, 0, &plen);
    for(unsigned i = 0; i < W * H; i++) {
        images[0][i] = i < 65536 ? i : i / 79;
        images[1][i] = i < 65536 ? 65535 - i : i & 1 ? 0x1234 : 0xabcd;
    }
    int D = ra_trans_distance(kind), top = ra_trans_sheet_top();
    assert(D == H - top);
    const uint16_t *page = images[kind == RA_TR_SHEET ? 0 : 1], *sheet = images[kind == RA_TR_SHEET ? 1 : 0];
    unsigned before = flushes;
    int positions = 0;
    for(int d = 0; d <= D; d += (d < 20 || d > D - 20) ? 1 : 7) {
        ra_trans_drag(d);
        ra_trans_present();
        ra_trans_present();
        positions++;
        int o = kind == RA_TR_SHEET ? d : D - d, T = H - o;
        int kd = 256 - RA_TR_DIM_MAX_OPA * o / D * 256 / 255;
        for(int y = 0; y < H; y++) {
            int k = kd;
            const uint16_t *src = page + y * W;
            if(y >= T) {
                k = 256;
                src = sheet + (y - T + top) * W;
            }
            else if(T - 1 - y < plen && prof[T - 1 - y]) k = kd * (255 - prof[T - 1 - y]) / 255;
            for(int x = 0; x < W; x++) assert(fb[y * W + x] == color(src[x], (unsigned)k));
        }
    }
    assert(flushes == before);
    assert(ra_trans_release() == 1);
    assert(ra_trans_last()->surface_frames == (uint32_t)positions);
    assert(!allocations && !ra_trans_active() && lv_display_is_invalidation_enabled(disp));
    lv_refr_now(disp);
}

/* An independent source image catches overlapping copies, including
 * a one-pixel left shift and a reversal inside a drawer-sized clip. */
static void test_moves(int w, int h)
{
    static uint32_t original[W * H];
    lv_draw_buf_t buf;
    assert(lv_draw_buf_init(&buf, w, h, LV_COLOR_FORMAT_XRGB8888, w * 4, fb, sizeof fb) == LV_RESULT_OK);
    for(int i = 0; i < w*h; i++) original[i] = 0xff000000u | (unsigned)i;
    lv_area_t views[] = {{0, 0, w-1, h-1}, {13, 9, w-18, h-24}};
    int moves[][2] = {{-1, 0}, {1, 0}, {0, -7}, {0, 13}, {0, 1}, {0, -1}, {43, -31},
                      {-57, 52}, {0, 0}, {w, 0}, {0, -h}, {-w+1, 0}, {0, h-1}};
    for(unsigned v = 0; v < sizeof views / sizeof views[0]; v++) {
        lv_area_t a = views[v];
        for(unsigned i = 0; i < sizeof moves / sizeof moves[0]; i++) {
            int dx = moves[i][0], dy = moves[i][1];
            memcpy(fb, original, sizeof fb);
            bool shifted = ra_present_shift(&buf, a, dx, dy);
            assert(shifted == ((dx || dy) && abs(dx) <= a.x2-a.x1 && abs(dy) <= a.y2-a.y1));
            for(int y = 0; y < h; y++) for(int x = 0; x < w; x++) {
                int src = y*w+x;
                if(x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2 &&
                   x-dx >= a.x1 && x-dx <= a.x2 && y-dy >= a.y1 && y-dy <= a.y2)
                    src = (y-dy)*w + x-dx;
                assert(fb[y*w+x] == original[src]);
            }
        }
    }
    lv_area_t bad = {-1, 0, w-1, h-1};
    assert(!ra_present_shift(&buf, bad, 0, -1));
}

static lv_area_t annotation_damage[2];
static int annotation_count;

static void collect_annotation(lv_event_t *e)
{
    const lv_area_t *a = lv_event_get_param(e);
    assert(a && annotation_count < 2);
    annotation_damage[annotation_count++] = *a;
}

static void test_column(lv_display_rotation_t rotation)
{
    static uint32_t moved[W * H], published[W * H];
    int w = rotation ? H : W, h = rotation ? W : H;
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(disp, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush);
    lv_display_set_user_data(disp, panel);
    lv_display_set_rotation(disp, rotation);
    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_t *column = lv_obj_create(scr);
    lv_obj_remove_style_all(column);
    lv_obj_set_size(column, w, h*2);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    for(int i = 0; i < h*2; i += 27) {
        lv_obj_t *label = lv_label_create(column);
        lv_label_set_text_fmt(label, "Visible row %d", i);
        lv_obj_set_pos(label, 16, i);
    }
    lv_area_t a = {0, 0, w-1, h-1};
    lv_refr_now(disp);
    assert(!ra_present_move(column, a, 0, -1, NULL));
    assert(!ra_present_move(column, a, 0, -1, moved));
    int offsets[] = {-1, -5, -38, -101, -32, -33, 0};
    for(unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        assert(ra_present_move(column, a, 0, offsets[i], rotation ? panel : fb));
        ra_present_finish();
        memcpy(moved, fb, sizeof fb);
        memcpy(published, panel, sizeof panel);
        lv_obj_invalidate(scr);
        lv_refr_now(disp);
        assert(!memcmp(moved, fb, sizeof fb));
        assert(!memcmp(published, panel, sizeof panel));
    }
    /* Two clock updates and a drag can share a pump. Only the previous
     * and final strips are repaired, in their post-copy coordinates. */
    lv_area_t old = {16, 60, 52, 61}, mid = {55, 60, 91, 61}, last = {19, 87, 55, 88};
    lv_obj_t *underline = lv_obj_create(column);
    lv_obj_remove_style_all(underline);
    lv_obj_set_style_bg_opa(underline, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(underline, lv_color_hex(0x3577af), 0);
    lv_obj_set_size(underline, 37, 2);
    lv_obj_set_pos(underline, old.x1, old.y1);
    lv_refr_now(disp);
    ra_present_overlay(column, &old, &mid);
    ra_present_overlay(column, &mid, &last);
    lv_display_enable_invalidation(disp, false);
    lv_obj_set_pos(underline, last.x1, last.y1);
    lv_obj_update_layout(underline);
    lv_display_enable_invalidation(disp, true);
    assert(ra_present_move(column, a, 0, -7, rotation ? panel : fb));
    annotation_count = 0;
    lv_display_add_event_cb(disp, collect_annotation, LV_EVENT_INVALIDATE_AREA, NULL);
    ra_present_finish();
    lv_display_remove_event_cb_with_user_data(disp, collect_annotation, NULL);
    assert(annotation_count == 2);
    assert(annotation_damage[0].x1 == old.x1 && annotation_damage[0].y1 == old.y1 - 7);
    assert(annotation_damage[1].x1 == last.x1 && annotation_damage[1].y1 == last.y1 - 7);
    memcpy(moved, fb, sizeof fb);
    memcpy(published, panel, sizeof panel);
    lv_obj_invalidate(scr);
    lv_refr_now(disp);
    assert(!memcmp(moved, fb, sizeof fb));
    assert(!memcmp(published, panel, sizeof panel));
    lv_obj_invalidate(column);
    assert(!ra_present_move(column, a, 0, -2, fb));
    assert(lv_obj_get_y(column) == -7);
    ra_present_forget(disp);
    lv_display_delete(disp);
}

/* Render lab: an LVGL scroll copies the rows still on screen and draws only
 * the exposed band; every pixel matches a full redraw. */
static int scroll_hits;
static int32_t scroll_prev;
static void *scroll_surface;
static void scrolled_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_event_get_target(e);
    int32_t y = lv_obj_get_scroll_y(list), dy = scroll_prev - y;
    scroll_prev = y;
    if(ra_present_scrolled(list, dy, scroll_surface)) scroll_hits++;
}

static lv_area_t flushed_area;
static void track_flush(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    if(lv_event_get_code(e) == LV_EVENT_FLUSH_START && a) {
        if(flushed_area.x2 < flushed_area.x1) flushed_area = *a;
        else {
            if(a->x1 < flushed_area.x1) flushed_area.x1 = a->x1;
            if(a->y1 < flushed_area.y1) flushed_area.y1 = a->y1;
            if(a->x2 > flushed_area.x2) flushed_area.x2 = a->x2;
            if(a->y2 > flushed_area.y2) flushed_area.y2 = a->y2;
        }
    }
}

static void test_scrolled(lv_display_rotation_t rotation)
{
    static uint32_t moved[W * H], published[W * H];
    int w = rotation ? H : W, h = rotation ? W : H;
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(disp, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush);
    lv_display_set_user_data(disp, panel);
    lv_display_set_rotation(disp, rotation);
    lv_display_add_event_cb(disp, track_flush, LV_EVENT_FLUSH_START, NULL);
    lv_obj_t *scr = lv_display_get_screen_active(disp);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *bar = lv_label_create(scr);
    lv_label_set_text(bar, "Contents");
    lv_obj_set_pos(bar, 16, 12);
    lv_obj_t *list = lv_obj_create(scr);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, 0, 44);
    lv_obj_set_size(list, w, h - 44);
    lv_obj_set_style_bg_color(list, lv_color_hex(0xf4f4f6), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    for(int i = 0; i < 40; i++) {
        lv_obj_t *row = lv_label_create(list);
        lv_label_set_text_fmt(row, "Chapter %d  row text", i + 1);
        lv_obj_set_pos(row, 12 + i % 5, i * 58 + 7);
    }
    lv_obj_add_event_cb(list, scrolled_cb, LV_EVENT_SCROLL, NULL);
    scroll_prev = 0;
    scroll_hits = 0;
    scroll_surface = rotation ? panel : fb;
    lv_refr_now(disp);
    int steps[] = {-1, -7, -31, -58, 13, -200, 3, 90, -(h - 45), -2};
    int hits = 0;
    for(unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        flushed_area = (lv_area_t){0, 0, -1, -1};
        lv_obj_scroll_by(list, 0, steps[i], LV_ANIM_OFF);
        ra_present_finish();
        lv_refr_now(disp);          /* a no-op after a copy: the band is drawn */
        int dy = steps[i] < 0 ? -steps[i] : steps[i];
        if(dy < h - 44) {
            assert(scroll_hits == ++hits);
            /* Only the band was drawn (plus nothing else). */
            if(!rotation) assert(lv_area_get_height(&flushed_area) == dy);
        }
        memcpy(moved, fb, sizeof fb);
        memcpy(published, panel, sizeof panel);
        lv_obj_invalidate(scr);
        lv_refr_now(disp);
        assert(!memcmp(moved, fb, sizeof fb));
        if(rotation) assert(!memcmp(published, panel, sizeof panel));
    }
    /* Dirty pixels travel with the copied rows. Repair them after the shift. */
    int k = (lv_obj_get_scroll_y(list) + 60) / 58;
    lv_obj_t *changed = lv_obj_get_child(list, k);
    assert(changed && lv_obj_is_visible(changed));
    lv_obj_set_style_text_color(changed, lv_color_hex(0xff0077), 0);
    int before = scroll_hits;
    lv_obj_scroll_by(list, 0, -5, LV_ANIM_OFF);
    ra_present_finish();
    assert(scroll_hits == before + 1);
    memcpy(moved, fb, sizeof fb);
    memcpy(published, panel, sizeof panel);
    lv_obj_invalidate(scr);
    lv_refr_now(disp);
    assert(!memcmp(moved, fb, sizeof fb));
    if(rotation) assert(!memcmp(published, panel, sizeof panel));
    before = scroll_hits;
    /* Without the surface: LVGL draws as before. */
    scroll_surface = NULL;
    lv_obj_scroll_by(list, 0, -5, LV_ANIM_OFF);
    ra_present_finish();
    assert(scroll_hits == before);
    ra_present_forget(disp);
    lv_display_delete(disp);
}

int main(void)
{
    lv_init();
    test_moves(W, H);
    test_moves(H, W);
    test_column(LV_DISPLAY_ROTATION_0);
    test_column(LV_DISPLAY_ROTATION_90);
    test_column(LV_DISPLAY_ROTATION_270);
    test_scrolled(LV_DISPLAY_ROTATION_0);
    test_scrolled(LV_DISPLAY_ROTATION_90);
    test_scrolled(LV_DISPLAY_ROTATION_270);
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(disp, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush);
    lv_obj_t *screen = lv_screen_active();
    ra_trans_env_t env = {.alloc = allocate, .free = release, .surface = fb, .lead_ms = lead_ms};
    ra_trans_set_env(&env);
    compare(RA_TR_LIBRARY);
    compare(RA_TR_CONTENTS);
    compare(RA_TR_SETTINGS);
    compare_sheet(RA_TR_SHEET);
    compare_sheet(RA_TR_SHEET_DOWN);
    assert(ra_trans_begin(RA_TR_SETTINGS, screen, destination, NULL));
    ra_trans_drag(90);
    ra_trans_present();
    lead--;
    ra_trans_present();
    assert(ra_trans_last()->outcome == RA_TR_OUT_SNAP_LEAD);
    assert(!allocations && lv_display_is_invalidation_enabled(disp));
    lead++;
    assert(ra_trans_begin(RA_TR_LIBRARY, screen, destination, NULL));
    ra_trans_drag(25);
    assert(ra_trans_release() == 0);
    ra_trans_abort();
    assert(!allocations && lv_display_is_invalidation_enabled(disp));
    assert(ra_trans_begin(RA_TR_CONTENTS, screen, destination, NULL));
    lv_obj_delete(ra_trans_overlay());
    assert(!allocations && lv_display_is_invalidation_enabled(disp));
    env.surface = fb + 1; /* The display must own exactly this draw buffer. */
    ra_trans_set_env(&env);
    assert(ra_trans_begin(RA_TR_SETTINGS, screen, destination, NULL));
    assert(lv_display_is_invalidation_enabled(disp));
    ra_trans_drag(179);
    ra_trans_present();
    lv_refr_now(disp);
    ra_trans_abort();
    assert(!allocations && ra_trans_last()->frames && !ra_trans_last()->surface_frames);
    env.surface = fb;
    ra_trans_set_env(&env);
    assert(ra_trans_begin(RA_TR_LIBRARY, screen, destination, NULL));
    ra_trans_drag(130);
    ra_trans_present();
    uint32_t done0 = ra_trans_count(RA_TR_OUT_DONE);
    assert(ra_trans_release() == 1);
    ra_trans_unload();
    ra_trans_unload();
    assert(!allocations && !ra_trans_bytes_held());
    /* Unload mid-settle publishes the result once (the trace's RATRANS). */
    assert(ra_trans_last()->kind == RA_TR_LIBRARY && ra_trans_last()->outcome == RA_TR_OUT_DONE &&
           ra_trans_count(RA_TR_OUT_DONE) == done0 + 1);
    ra_trans_abort();
    assert(ra_trans_count(RA_TR_OUT_DONE) == done0 + 1);
    /* F11c: RetailOS takes Home while the Library still slides off. */
    assert(ra_trans_begin_home(screen));
    ra_trans_drag(130);
    ra_trans_present();
    assert(ra_trans_release_home(home_ok, NULL) == 1 && home_calls == 1);
    ra_trans_unload();
    assert(!allocations && !ra_trans_bytes_held());
    assert(ra_trans_last()->kind == RA_TR_HOME && ra_trans_last()->outcome == RA_TR_OUT_DONE &&
           ra_trans_last()->committed && ra_trans_count(RA_TR_OUT_DONE) == done0 + 2);
    /* The reserved pair: taken once, used by every slide (a drag, a Home
     * slide), freed only at unload. */
    ra_trans_abort();
    assert(!allocations && ra_trans_reserve() && ra_trans_reserved() && allocations == 2);
    assert(ra_trans_reserve() && allocations == 2);
    for(int k = 0; k < 3; k++) {
        assert(ra_trans_begin(RA_TR_LIBRARY, screen, destination, NULL));
        assert(allocations == 2 && ra_trans_bytes_held() == 2u * (RA_TR_SNAP_BYTES + RA_TR_W * 2));
        ra_trans_drag(130);
        ra_trans_present();
        assert(ra_trans_release() == 1);
        ra_trans_abort();
        assert(allocations == 2 && !ra_trans_bytes_held() && ra_trans_reserved());
    }
    assert(ra_trans_begin_home(screen) && allocations == 2);
    ra_trans_abort();
    ra_trans_unload();
    assert(!allocations && !ra_trans_reserved() && !ra_trans_reserve_bytes());
    /* Only remove the LVGL objects here. On the device the resident
     * discards the entire app arena. */
    ra_trans_abort();
    ra_trans_set_env(NULL);
    lv_display_delete(disp);
    lv_deinit();
    puts("Contents scroll-by-blit matched full redraws at 0/90/270; direct slides passed 2229 positions, drawer open/close every rise, lead drop, abort, delete and LVGL fallback");
    return 0;
}
