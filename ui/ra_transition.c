/* ra_transition.c — interactive edge-swipe transitions, see ra_transition.h. */
#include "ra_transition.h"
#include "ra_present.h"
#include "ra_depth.h"
#include "lvgl_private.h"

/* F13: the logical screen the slides run on, 240 x 432 or 432 x 240 (the
 * same pixels); the pool is sized for the wider stride, so one reserved
 * pair serves both layouts. */
static int s_w = RA_TR_W, s_h = RA_TR_H;
#define TR_STRIDE  (s_w * 2)
#define TR_MAX_W   RA_TR_MAX_W
/* A column-offset sub-image is described with data_size = stride * h (LVGL
 * checks it) although its rows start up to one stride later: the slack
 * keeps that description inside the block. Rows only ever read w pixels. */
#define TR_ALLOC   RA_TR_SLOT_BYTES

static void *def_alloc(uint32_t bytes) { return lv_malloc(bytes); }
static void def_free(void *p) { lv_free(p); }

static ra_trans_env_t s_env = { .alloc = def_alloc, .free = def_free };
static lv_area_t full = { 0, 0, RA_TR_W - 1, RA_TR_H - 1 };

static struct {
    int kind, axis, sign, dist;
    uint8_t *cur, *dst;
    const uint8_t *prof;     /* the moving edge's L3 profile (const), nearest first */
    int plen;
    lv_obj_t *ov;
    int offset;
    int dragging, settling, target;
    int busy;                /* a played switch runs between the snapshots */
    lv_area_t zoom;          /* RA_TR_ZOOM: the row the viewer grows from */
    /* release speed: the last few (time, travel) samples */
    uint32_t t[8];
    int p[8];
    int n;
    uint32_t first_us, last_us, settle_t0, settle_last_us;
    uint32_t last_drag_us, settle_first_us;
    lv_display_t *surface_display;
    int presented;
    int dst_borrowed;        /* F11c: dst is the owner's Home picture */
    int parked;              /* F11c: committed Home slide holds Home */
    int published;           /* the result was published at unload */
    lv_timer_t *park_timer;
    lv_image_dsc_t img_dst, img_cur;
    lv_anim_t anim;
} s;

static ra_trans_stats_t s_last, s_st;
static const uint8_t *s_home;     /* F11c: the owner's Home picture, borrowed */
/* The reserved pair (ra_trans_reserve): one snapshot each, held until
 * ra_trans_unload, so a slide allocates nothing per gesture. */
static uint8_t *s_pool[2];
static uint32_t pool_generation;
static uint32_t s_counts[8];
static int s_enabled = 1;

void ra_trans_set_enabled(int on) { s_enabled = on ? 1 : 0; }
int ra_trans_enabled(void) { return s_enabled; }

void ra_trans_set_env(const ra_trans_env_t *env)
{
    if(env == NULL) {
        ra_trans_env_t d = { .alloc = def_alloc, .free = def_free };
        s_env = d;
        return;
    }
    s_env = *env;
    if(s_env.alloc == NULL || s_env.free == NULL) {
        s_env.alloc = def_alloc;
        s_env.free = def_free;
    }
}

const ra_trans_env_t *ra_trans_env(void) { return &s_env; }

static uint32_t now_us(void)
{
    return s_env.now_us ? s_env.now_us() : lv_tick_get() * 1000u;
}

static uint32_t heap_free(void)
{
    return s_env.heap_free ? s_env.heap_free() : 0u;
}

/* 1 while the lead is healthy (or no audio plays); records the minimum. */
static int lead_ok(void)
{
    if(s_env.lead_ms == NULL) return 1;
    int32_t l = s_env.lead_ms();
    if(l < 0) return 1;
    if(s_st.min_lead_ms < 0 || l < s_st.min_lead_ms) s_st.min_lead_ms = l;
    return l >= RA_TR_MIN_LEAD_MS;
}

static int s_sheet_top = 110;

void ra_trans_set_sheet_top(int top)
{
    if(top >= 0 && top < s_h - 1) s_sheet_top = top;
}

int ra_trans_sheet_top(void) { return s_sheet_top; }

int ra_trans_set_size(int w, int h)
{
    if(w * h != RA_TR_W * RA_TR_H || w > TR_MAX_W || h > TR_MAX_W) return 0;
    if(w == s_w && h == s_h) return 1;
    if(s.ov || s.cur || s.busy) ra_trans_abort();
    s_w = w;
    s_h = h;
    full.x2 = w - 1;
    full.y2 = h - 1;
    return 1;
}

static int is_sheet(int kind) { return kind == RA_TR_SHEET || kind == RA_TR_SHEET_DOWN; }

int ra_trans_distance(int kind)
{
    if(is_sheet(kind)) return s_h - s_sheet_top;
    return kind == RA_TR_LIBRARY || kind == RA_TR_ZOOM || kind == RA_TR_HOME ? s_w : s_h;
}

static void trace(const char *tag, uint32_t a, uint32_t b)
{
    if(s_env.trace) s_env.trace(tag, a, b);
}

static void publish(void)
{
    s_last = s_st;
    if(s_st.outcome >= 0 && s_st.outcome < 8) s_counts[s_st.outcome]++;
    uint32_t snap_ms = (s_st.snap_us + 500u) / 1000u;
    if(snap_ms > 0xffffu) snap_ms = 0xffffu;
    trace("RATRANS", (uint32_t)s_st.kind | ((uint32_t)s_st.outcome << 4) | ((uint32_t)s_st.play << 8) | (snap_ms << 16),
          s_st.min_lead_ms < 0 ? 0xffffffffu : (uint32_t)s_st.min_lead_ms);
    if(s_st.frames) {
        uint32_t gap = s_st.worst_gap_ms > 0xffffu ? 0xffffu : s_st.worst_gap_ms;
        trace("RAFPS", s_st.frames, s_st.ms);
        trace("RAFPSA", (s_st.settle_frames & 0xffffu) | (gap << 16), s_st.settle_ms);
        trace("RAFPSB", s_st.blit_parts ? s_st.blit_us_sum / s_st.blit_parts : 0, s_st.blit_us_max);
        trace("RAFPSC", s_st.surface_frames, s_st.elapsed_us);
        trace("RAFPSD", s_st.worst_us, s_st.settle_span_us);
        if(s_st.frames > s_st.settle_frames) trace("RATRDRAG", s.first_us, s.last_drag_us);
    }
    if(s_st.bytes) trace("RATRHEAP", s_st.heap_before, s_st.heap_after);
    if(s_st.play && s_st.bytes) trace("RATRSW", (uint32_t)s_st.kind | ((uint32_t)s_st.play << 8), s_st.switch_us);
}

static int pooled(const uint8_t *p) { return p != NULL && (p == s_pool[0] || p == s_pool[1]); }

static void free_buffers(void)
{
    if(s.cur && !pooled(s.cur)) s_env.free(s.cur);
    if(s.dst && !s.dst_borrowed && !pooled(s.dst)) s_env.free(s.dst);
    s.cur = s.dst = NULL;
    s.dst_borrowed = 0;
}

static void free_pool(void)
{
    pool_generation++;
    for(int i = 0; i < 2; i++) {
        if(s_pool[i]) s_env.free(s_pool[i]);
        s_pool[i] = NULL;
    }
}

int ra_trans_reserve(void)
{
    if(s_pool[0] && s_pool[1]) return 1;
    for(int i = 0; i < 2; i++)
        if(!s_pool[i]) s_pool[i] = s_env.alloc(TR_ALLOC);
    int ok = s_pool[0] && s_pool[1];
    if(!ok) free_pool();            /* all or nothing: no stranded half */
    trace("RATRPOOL", ok ? 2u * TR_ALLOC : 0u, heap_free());
    return ok;
}

void *ra_trans_scratch(unsigned slot, uint32_t bytes, uint32_t *generation)
{
    if(slot >= 2 || s.cur || s.busy || s.ov || bytes > TR_ALLOC || !ra_trans_reserved()) return NULL;
    *generation = pool_generation;
    return s_pool[slot];
}

int ra_trans_reserved(void) { return s_pool[0] && s_pool[1]; }
uint32_t ra_trans_reserve_bytes(void) { return ra_trans_reserved() ? 2u * TR_ALLOC : 0u; }

void ra_trans_unload(void)
{
    uint32_t bytes = 0;
    if(s.cur && !pooled(s.cur)) bytes += TR_ALLOC;
    if(s.dst && !s.dst_borrowed && !pooled(s.dst)) bytes += TR_ALLOC;
    bytes += ra_trans_reserve_bytes();
    /* The app can leave mid-settle (F11c: RetailOS takes Home while the
     * Library is still sliding off): publish that result once now, so the
     * trace has the slide's RATRANS, never at a later teardown. */
    if((s.ov != NULL || s.cur != NULL) && !s.parked && !s.published && s_st.kind != RA_TR_NONE) {
        if(s_st.outcome == RA_TR_OUT_NONE) s_st.outcome = s_st.committed ? RA_TR_OUT_DONE : RA_TR_OUT_ABORT;
        s_st.heap_after = heap_free();
        publish();
        s.published = 1;
    }
    free_buffers();
    free_pool();
    if(bytes) trace("RATRFREE", bytes, heap_free());
}

/* Overlay gone (deleted by us or with its screen): free everything once. */
static void teardown(int outcome)
{
    /* A parked Home slide already published its result. */
    int had = (s.ov != NULL || s.cur != NULL) && !s.parked && !s.published;
    s.parked = 0;
    s.published = 0;
    if(s.park_timer) lv_timer_delete(s.park_timer);
    s.park_timer = NULL;
    if(s.settling) lv_anim_delete(&s, NULL);
    lv_obj_t *ov = s.ov;
    s.ov = NULL;
    s.dragging = s.settling = 0;
    if(s.surface_display) {
        lv_display_enable_invalidation(s.surface_display, true);
        lv_inv_area(s.surface_display, &full);
        s.surface_display = NULL;
    }
    if(ov) lv_obj_delete(ov);
    free_buffers();
    if(!had) return;
    if(s_st.outcome == RA_TR_OUT_NONE) s_st.outcome = outcome;
    s_st.heap_after = heap_free();
    publish();
    s.kind = RA_TR_NONE;
}

/* Render obj's screen as it is now into an RGB565 buffer: what
 * lv_snapshot_take_to_draw_buf does (LV_USE_SNAPSHOT is 0 on the device). */
static int render_screen(lv_obj_t *scr, uint8_t *buf)
{
    if(s_env.at_rest) s_env.at_rest();
    lv_draw_buf_t db;
    if(lv_draw_buf_init(&db, s_w, s_h, LV_COLOR_FORMAT_RGB565, TR_STRIDE, buf,
                        RA_TR_SNAP_BYTES) != LV_RESULT_OK) return 0;
    lv_obj_update_layout(scr);
    lv_area_t area;
    lv_obj_get_coords(scr, &area);
    area.x2 = area.x1 + s_w - 1;
    area.y2 = area.y1 + s_h - 1;

    lv_layer_t layer;
    lv_layer_init(&layer);
    layer.draw_buf = &db;
    layer.buf_area = area;
    layer.color_format = LV_COLOR_FORMAT_RGB565;
    layer._clip_area = area;
    layer.phy_clip_area = area;
    lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_CREATED, &layer);

    lv_display_t *disp = lv_obj_get_display(scr);
    lv_display_t *disp_old = lv_refr_get_disp_refreshing();
    lv_layer_t *layer_old = disp->layer_head;
    disp->layer_head = &layer;
    lv_refr_set_disp_refreshing(disp);

    lv_obj_redraw(&layer, scr);
    layer.all_tasks_added = true;
    while(layer.draw_task_head) {
        lv_draw_dispatch_wait_for_request();
        lv_draw_dispatch();
    }

    disp->layer_head = layer_old;
    lv_refr_set_disp_refreshing(disp_old);
    lv_draw_unit_send_event(NULL, LV_EVENT_SCREEN_LOAD_START, &layer);
    lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_DELETED, &layer);
    return 1;
}

/* The moving layer's shadow: the const L3 profile of the edge it shows
 * (depth-system 6.4), nearest the edge first. No buffer, no build: each
 * shadow line reads one byte of .rodata. */
static void pick_profile(void)
{
    int facing = s.kind == RA_TR_LIBRARY || s.kind == RA_TR_HOME ? RA_DEPTH_LEFT : s.kind == RA_TR_CONTENTS ? RA_DEPTH_DOWN : RA_DEPTH_UP;
    s.prof = ra_depth_profile(facing, ra_depth_set(), &s.plen);
    if(s.plen > RA_TR_SHADOW_PX) s.plen = RA_TR_SHADOW_PX;
}

/* d = a view of rows or columns [start, start + len) of a snapshot. */
static void sub_image(lv_image_dsc_t *d, const uint8_t *buf, int start, int len)
{
    lv_memzero(d, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.stride = TR_STRIDE;
    if(s.axis == 0) {
        d->data = buf + start * 2;
        d->header.w = len;
        d->header.h = s_h;
    }
    else {
        d->data = buf + start * TR_STRIDE;
        d->header.w = s_w;
        d->header.h = len;
    }
    d->data_size = TR_STRIDE * d->header.h;
}

/* Screen area [a, b) along the axis, full across it. */
static void span_area(lv_area_t *out, const lv_area_t *base, int a, int b)
{
    *out = *base;
    if(s.axis == 0) {
        out->x1 = base->x1 + a;
        out->x2 = base->x1 + b - 1;
    }
    else {
        out->y1 = base->y1 + a;
        out->y2 = base->y1 + b - 1;
    }
}

/* ---- Direct blit (the usual path) -----------------------------------------
 * The overlay covers the screen, so LVGL starts the refresh at it and
 * nothing else draws into the area: each frame writes the 32-bit layer in
 * one pass per pixel (RGB565 -> XRGB8888 through three small lookup tables
 * that already carry the dim or the shadow), with no blending and no draw
 * tasks. Any other layer (a 16-bit snapshot, pending tasks) takes the LVGL
 * draw path below. */

static uint32_t s_lut[3][64];     /* R (32), G (64), B (32) -> XRGB8888 bits */
static uint32_t s_lut_k = 0xffffffffu;

static void make_lut(uint32_t k)   /* k: 0..256, 256 = as is */
{
    if(k == s_lut_k) return;
    s_lut_k = k;
    for(uint32_t v = 0; v < 32; v++) {
        uint32_t c = (v << 3) | (v >> 2);
        c = (c * k) >> 8;
        s_lut[0][v] = 0xff000000u | (c << 16);
        s_lut[2][v] = c;
    }
    for(uint32_t v = 0; v < 64; v++) {
        uint32_t c = (v << 2) | (v >> 4);
        s_lut[1][v] = ((c * k) >> 8) << 8;
    }
}

static inline __attribute__((always_inline)) uint32_t expand565(uint16_t c)
{
    return s_lut[0][c >> 11] | s_lut[1][(c >> 5) & 63] | s_lut[2][c & 31];
}

/* Most of a page is solid paper. Test aligned pairs before sharing one
 * lookup across eight pixels. Mixed groups retain the exact same colors. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3")))
#endif
static void blit_line(uint32_t *restrict out, const uint16_t *restrict in, int n)
{
    if(n && ((uintptr_t)in & 2u)) {
        *out++ = expand565(*in++);
        n--;
    }
    while(n >= 8) {
        uint32_t pair[4];
        __builtin_memcpy(pair, __builtin_assume_aligned(in, 4), sizeof(pair));
        if(pair[0] == pair[1] && pair[0] == pair[2] && pair[0] == pair[3] &&
           (uint16_t)pair[0] == pair[0] >> 16) {
            uint32_t c = expand565(in[0]);
            for(int i = 0; i < 8; i++) out[i] = c;
        }
        else {
            for(int i = 0; i < 8; i++) out[i] = expand565(in[i]);
        }
        in += 8;
        out += 8;
        n -= 8;
    }
    while(n-- > 0) *out++ = expand565(*in++);
}

/* Screen rect r (clipped to clip) from snapshot buf, where screen (x, y)
 * shows buffer (x - ox, y - oy), scaled by k. */
static void blit_rect(lv_layer_t *layer, const lv_area_t *clip, const lv_area_t *r, const uint8_t *buf,
                      int ox, int oy, uint32_t k)
{
    lv_area_t a;
    if(!lv_area_intersect(&a, r, clip)) return;
    make_lut(k);
    lv_draw_buf_t *db = layer->draw_buf;
    int w = lv_area_get_width(&a);
    int h = lv_area_get_height(&a);
    int stride = db->header.stride / 4;
    uint32_t *dst = (uint32_t *)db->data + (a.y1 - layer->buf_area.y1) * stride + (a.x1 - layer->buf_area.x1);
    const uint16_t *src = (const uint16_t *)buf + (a.y1 - oy) * s_w + (a.x1 - ox);
    if(w == 1) { /* Library shadow columns */
        for(int y = 0; y < h; y++) dst[y * stride] = expand565(src[y * s_w]);
    }
    else for(int y = 0; y < h; y++) blit_line(dst + y * stride, src + y * s_w, w);
}

static int tasks_pending(const lv_layer_t *layer)
{
    for(const lv_draw_task_t *t = layer->draw_task_head; t; t = t->next)
        if(t->state != LV_DRAW_TASK_STATE_FINISHED) return 1;
    return 0;
}

static int direct_ok(lv_layer_t *layer)
{
    if(layer->draw_buf == NULL) return 0;
    if(layer->color_format != LV_COLOR_FORMAT_XRGB8888 && layer->color_format != LV_COLOR_FORMAT_ARGB8888) return 0;
    /* Tasks still to run would land on top of a direct write: only when
     * everything before the overlay is already in the buffer. A task
     * queued from LV_EVENT_DRAW_TASK_ADDED
     * is not dispatched when it is created, and the single SW unit runs
     * one task per dispatch, so one can still be waiting here. Run what is
     * runnable now (synchronous with LV_OS_NONE); anything blocked, such
     * as a child layer, keeps the LVGL path. The bound is the queue length. */
    lv_display_t *disp = lv_refr_get_disp_refreshing();
    for(int guard = 0; guard < 256 && tasks_pending(layer); guard++)
        if(disp == NULL || !lv_draw_dispatch_layer(disp, layer)) break;
    return !tasks_pending(layer);
}

/* Translate only pixels visible at both offsets. On reversal the
 * newly exposed reader strip still comes from the snapshot. */
static int shift_reader(lv_draw_buf_t *buf, int prev)
{
    int d = s.offset;
    int common = s.dist - (prev > d ? prev : d);
    if(common <= 0) return 0;
    int first = prev < d ? prev : d;
    lv_area_t visible = full;
    if(s.axis == 0) {
        if(s.sign > 0) visible.x1 += first;
        else visible.x2 -= first;
    }
    else {
        if(s.sign > 0) visible.y1 += first;
        else visible.y2 -= first;
    }
    int delta = (d - prev) * s.sign;
    return ra_present_shift(buf, visible, s.axis ? 0 : delta, s.axis ? delta : 0) ? common : 0;
}

static void draw_direct(lv_layer_t *layer, lv_area_t base, int previous)
{
    lv_area_t r;
    const lv_area_t *clip = &layer->_clip_area;
    int D = s.dist, d = s.offset;
    int lag = (D - d) / RA_TR_PARALLAX_DIV;
    uint32_t kd = 256u - (uint32_t)(RA_TR_DIM_MAX_OPA * (D - d) / D) * 256u / 255u;   /* dimmed */
    int ax = s.axis == 0;
    int reused = previous < 0 ? 0 : shift_reader(layer->draw_buf, previous);
    if(d > 0) {
        int a = s.sign > 0 ? 0 : D - d;                  /* destination span on screen */
        int org = s.sign > 0 ? -lag : lag;               /* buffer = screen - org */
        int ox = base.x1 + (ax ? org : 0), oy = base.y1 + (ax ? 0 : org);
        /* the shadow lines: the profile next to the edge, inside the span */
        int s0 = s.sign > 0 ? d - s.plen : D - d;
        int s1 = s0 + s.plen;
        int lo = a, hi = a + d;                          /* plain dimmed part(s) */
        if(s.sign > 0) hi = s0 > lo ? s0 : lo;
        else lo = s1 < hi ? s1 : hi;
        if(hi > lo) {
            span_area(&r, &base, lo, hi);
            blit_rect(layer, clip, &r, s.dst, ox, oy, kd);
        }
        for(int i = s0; i < s1; i++) {
            if(i < a || i >= a + d) continue;
            uint32_t sa = s.prof[s.sign > 0 ? s1 - 1 - i : i - s0];
            span_area(&r, &base, i, i + 1);
            blit_rect(layer, clip, &r, s.dst, ox, oy, kd * (255u - sa) / 255u);
        }
    }
    if(d + reused < D) {
        int a = s.sign > 0 ? d + reused : 0;
        int org = s.sign > 0 ? d : -d;
        span_area(&r, &base, a, a + D - d - reused);
        blit_rect(layer, clip, &r, s.cur, base.x1 + (ax ? org : 0), base.y1 + (ax ? 0 : org), 256u);
    }
}

/* ---- F11b zoom: the top screen scaled into a rect between the full
 * screen and the row, the other one under it dimmed while it is covered.
 * As for a slide, offset 0 shows the top screen in full and offset dist
 * has it gone (here: shrunk into the row): PUSH settles dist -> 0 (the
 * viewer grows out of its row), BACK 0 -> dist (it shrinks back in). */
static void zoom_rect(lv_area_t *r, const lv_area_t *base)
{
    int D = s.dist, e = s.dist - s.offset;     /* e: 0 in the row .. D full */
    r->x1 = base->x1 + s.zoom.x1 - s.zoom.x1 * e / D;
    r->y1 = base->y1 + s.zoom.y1 - s.zoom.y1 * e / D;
    r->x2 = base->x1 + s.zoom.x2 + (s_w - 1 - s.zoom.x2) * e / D;
    r->y2 = base->y1 + s.zoom.y2 + (s_h - 1 - s.zoom.y2) * e / D;
}

static int zoom_dim(void)
{
    return RA_TR_DIM_MAX_OPA * (s.dist - s.offset) / s.dist;
}

static void draw_zoom_direct(lv_layer_t *layer, lv_area_t base)
{
    const lv_area_t *clip = &layer->_clip_area;
    uint32_t kd = 256u - (uint32_t)zoom_dim() * 256u / 255u;
    lv_area_t r, b;
    zoom_rect(&r, &base);
    /* Under it: the bands above, below, left and right of the rect. */
    b = base; b.y2 = r.y1 - 1;
    if(b.y2 >= b.y1) blit_rect(layer, clip, &b, s.dst, base.x1, base.y1, kd);
    b = base; b.y1 = r.y2 + 1;
    if(b.y2 >= b.y1) blit_rect(layer, clip, &b, s.dst, base.x1, base.y1, kd);
    b = r; b.x1 = base.x1; b.x2 = r.x1 - 1;
    if(b.x2 >= b.x1) blit_rect(layer, clip, &b, s.dst, base.x1, base.y1, kd);
    b = r; b.x1 = r.x2 + 1; b.x2 = base.x2;
    if(b.x2 >= b.x1) blit_rect(layer, clip, &b, s.dst, base.x1, base.y1, kd);
    /* The rect: nearest-neighbour scaled, one column map per frame. */
    lv_area_t a;
    if(!lv_area_intersect(&a, &r, clip)) return;
    make_lut(256u);
    static uint16_t xmap[TR_MAX_W];
    int rw = lv_area_get_width(&r), rh = lv_area_get_height(&r);
    int w = lv_area_get_width(&a);
    for(int i = 0; i < w; i++) xmap[i] = (uint16_t)((a.x1 + i - r.x1) * s_w / rw);
    lv_draw_buf_t *db = layer->draw_buf;
    int stride = db->header.stride / 4;
    const uint16_t *src = (const uint16_t *)s.cur;
    for(int y = a.y1; y <= a.y2; y++) {
        uint32_t *out = (uint32_t *)db->data + (y - layer->buf_area.y1) * stride + (a.x1 - layer->buf_area.x1);
        const uint16_t *row = src + ((y - r.y1) * s_h / rh) * s_w;
        if(rw == s_w) blit_line(out, row + xmap[0], w);
        else for(int i = 0; i < w; i++) out[i] = expand565(row[xmap[i]]);
    }
}

static void draw_zoom_lvgl(lv_layer_t *layer, lv_area_t base)
{
    lv_area_t r, area;
    zoom_rect(&r, &base);
    sub_image(&s.img_dst, s.dst, 0, s_h);
    lv_draw_image_dsc_t id;
    lv_draw_image_dsc_init(&id);
    id.src = &s.img_dst;
    lv_draw_image(layer, &id, &base);
    int dim = zoom_dim();
    if(dim > 0) {
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.bg_color = lv_color_black();
        rd.bg_opa = (lv_opa_t)dim;
        lv_draw_rect(layer, &rd, &base);
    }
    /* The top screen through the rect, unscaled (a widening window): this
     * path only runs on a display the direct blit cannot write, and an
     * LVGL-scaled copy of a full screen per frame is no fallback. */
    lv_area_t old = layer->_clip_area;
    if(!lv_area_intersect(&area, &old, &r)) return;
    layer->_clip_area = area;
    sub_image(&s.img_cur, s.cur, 0, s_h);
    lv_draw_image_dsc_init(&id);
    id.src = &s.img_cur;
    lv_draw_image(layer, &id, &base);
    layer->_clip_area = old;
}

/* ---- The drawer (RA_TR_SHEET / RA_TR_SHEET_DOWN) ----------------------------
 * page: the screen without the sheet; sheet: with it at rest (top
 * s_sheet_top). At rise o the sheet's top edge is at T = H - o: rows above
 * show the page dimmed by o / dist (to x0.749), the L3 up profile darkening
 * the lines just above T; rows from T show the sheet's rows from its rest
 * top. The moving layer keeps its shadow; the page beneath dims. */
static int sheet_rise(void)
{
    return s.kind == RA_TR_SHEET ? s.offset : s.dist - s.offset;
}

static void draw_sheet_direct(lv_layer_t *layer, lv_area_t base)
{
    const lv_area_t *clip = &layer->_clip_area;
    const uint8_t *page = s.kind == RA_TR_SHEET ? s.cur : s.dst;
    const uint8_t *sheet = s.kind == RA_TR_SHEET ? s.dst : s.cur;
    int o = sheet_rise(), D = s.dist;
    int T = s_h - o;
    uint32_t kd = 256u - (uint32_t)(RA_TR_DIM_MAX_OPA * o / D) * 256u / 255u;
    lv_area_t r;
    int s0 = T - s.plen;
    if(s0 < 0) s0 = 0;
    if(s0 > 0) {
        r = base;
        r.y2 = base.y1 + s0 - 1;
        blit_rect(layer, clip, &r, page, base.x1, base.y1, kd);
    }
    for(int y = s0; y < T; y++) {
        uint32_t sa = s.prof[T - 1 - y];
        r = base;
        r.y1 = r.y2 = base.y1 + y;
        blit_rect(layer, clip, &r, page, base.x1, base.y1, sa ? kd * (255u - sa) / 255u : kd);
    }
    if(o > 0) {
        r = base;
        r.y1 = base.y1 + T;
        blit_rect(layer, clip, &r, sheet, base.x1, base.y1 + T - s_sheet_top, 256u);
    }
}

static void draw_sheet_lvgl(lv_layer_t *layer, lv_area_t base)
{
    const uint8_t *page = s.kind == RA_TR_SHEET ? s.cur : s.dst;
    const uint8_t *sheet = s.kind == RA_TR_SHEET ? s.dst : s.cur;
    int o = sheet_rise(), D = s.dist;
    int T = s_h - o;
    lv_area_t area;
    lv_draw_image_dsc_t id;
    sub_image(&s.img_dst, page, 0, T > 0 ? T : 1);
    span_area(&area, &base, 0, T > 0 ? T : 1);
    lv_draw_image_dsc_init(&id);
    id.src = &s.img_dst;
    lv_draw_image(layer, &id, &area);
    lv_draw_rect_dsc_t rd;
    int dim = RA_TR_DIM_MAX_OPA * o / D;
    if(dim > 0) {
        lv_draw_rect_dsc_init(&rd);
        rd.bg_color = lv_color_black();
        rd.bg_opa = (lv_opa_t)dim;
        lv_draw_rect(layer, &rd, &area);
    }
    for(int i = 0; i < s.plen && T - 1 - i >= 0; i++) {
        if(s.prof[i] == 0) continue;
        span_area(&area, &base, T - 1 - i, T - i);
        lv_draw_rect_dsc_init(&rd);
        rd.bg_color = lv_color_black();
        rd.bg_opa = s.prof[i];
        lv_draw_rect(layer, &rd, &area);
    }
    if(o > 0) {
        sub_image(&s.img_cur, sheet, s_sheet_top, o);
        span_area(&area, &base, T, s_h);
        lv_draw_image_dsc_init(&id);
        id.src = &s.img_cur;
        lv_draw_image(layer, &id, &area);
    }
}

static void draw_frame(lv_layer_t *layer)
{
    lv_area_t base, area;
    lv_obj_get_coords(s.ov, &base);
    int D = s.dist, d = s.offset;
    int lag = (D - d) / RA_TR_PARALLAX_DIV;       /* destination parallax */

    if(d > 0) {
        /* The uncovered destination, its dim, then the shadow on it. */
        int a = s.sign > 0 ? 0 : D - d;
        int start = s.sign > 0 ? lag : (D - d) - lag;
        sub_image(&s.img_dst, s.dst, start, d);
        span_area(&area, &base, a, a + d);
        lv_draw_image_dsc_t id;
        lv_draw_image_dsc_init(&id);
        id.src = &s.img_dst;
        lv_draw_image(layer, &id, &area);

        int dim = RA_TR_DIM_MAX_OPA * (D - d) / D;
        if(dim > 0) {
            lv_draw_rect_dsc_t rd;
            lv_draw_rect_dsc_init(&rd);
            rd.bg_color = lv_color_black();
            rd.bg_opa = (lv_opa_t)dim;
            lv_draw_rect(layer, &rd, &area);
        }
        for(int i = 0; d < D && i < s.plen; i++) {
            int line = s.sign > 0 ? d - 1 - i : D - d + i;
            if(line < a || line >= a + d || s.prof[i] == 0) continue;
            span_area(&area, &base, line, line + 1);
            lv_draw_rect_dsc_t rd;
            lv_draw_rect_dsc_init(&rd);
            rd.bg_color = lv_color_black();
            rd.bg_opa = s.prof[i];
            lv_draw_rect(layer, &rd, &area);
        }
    }
    if(d < D) {
        /* The moving screen: sign > 0 shows [0, D - d) at [d, D); sign < 0
         * shows [d, D) at [0, D - d). */
        int a = s.sign > 0 ? d : 0;
        int start = s.sign > 0 ? 0 : d;
        sub_image(&s.img_cur, s.cur, start, D - d);
        span_area(&area, &base, a, a + D - d);
        lv_draw_image_dsc_t id;
        lv_draw_image_dsc_init(&id);
        id.src = &s.img_cur;
        lv_draw_image(layer, &id, &area);
    }
}

static void count_frame(void)
{
    uint32_t t = now_us();
    if(s_st.frames == 0) s.first_us = t;
    else if(t - s.last_us > s_st.worst_us) s_st.worst_us = t - s.last_us;
    s_st.frames++;
    s.last_us = t;
    s_st.elapsed_us = t - s.first_us;
    s_st.ms = s_st.elapsed_us / 1000u;
    if(!s.settling) s.last_drag_us = t;
    if(s.settling) {
        if(s_st.settle_frames) {
            uint32_t gap = (t - s.settle_last_us + 500u) / 1000u;
            if(gap > s_st.worst_gap_ms) s_st.worst_gap_ms = gap;
        }
        else s.settle_first_us = t;
        s_st.settle_span_us = t - s.settle_first_us;
        s_st.settle_frames++;
        s.settle_last_us = t;
        s_st.settle_ms = (t - s.settle_t0) / 1000u;
    }
}

static void ov_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if(code == LV_EVENT_COVER_CHECK) {
        lv_event_set_cover_res(e, LV_COVER_RES_COVER);
        return;
    }
    if(code == LV_EVENT_DELETE) {
        /* Deleted with its screen: never touch it again. */
        if(s.ov == lv_event_get_target(e)) {
            s.ov = NULL;
            teardown(RA_TR_OUT_ABORT);
        }
        return;
    }
    if(code != LV_EVENT_DRAW_MAIN || s.ov == NULL || s.cur == NULL) return;
    lv_layer_t *layer = lv_event_get_layer(e);
    /* One frame per refresh: count the part that starts at the top. */
    lv_area_t ov;
    lv_obj_get_coords(s.ov, &ov);
    uint32_t t0 = now_us();
    if(direct_ok(layer)) {
        if(s.kind == RA_TR_ZOOM) draw_zoom_direct(layer, ov);
        else if(is_sheet(s.kind)) draw_sheet_direct(layer, ov);
        else draw_direct(layer, ov, -1);
        s_st.direct_parts++;
    }
    else if(s.kind == RA_TR_ZOOM) draw_zoom_lvgl(layer, ov);
    else if(is_sheet(s.kind)) draw_sheet_lvgl(layer, ov);
    else draw_frame(layer);
    uint32_t dt = now_us() - t0;
    s_st.blit_us_sum += dt;
    s_st.blit_parts++;
    if(dt > s_st.blit_us_max) s_st.blit_us_max = dt;
    if(layer->_clip_area.y1 <= ov.y1) count_frame();
}

/* The single-buffer NanoApps pump calls its post hook before the resident
 * copies the surface. A complete opaque slide needs neither LVGL redraw
 * nor the SDK's in-place pass to set each pixel's high byte a second time.
 * Keep input, animation and audio running. Teardown restores the full screen. */
static void take_surface(lv_display_t *disp)
{
    lv_draw_buf_t *buf = ra_present_buffer(disp, s_env.surface);
    if(!buf || buf->header.w != s_w || buf->header.h != s_h ||
       buf->header.stride != s_w * 4) return;
    if(lv_inv_area(disp, NULL) != LV_RESULT_OK) return;
    lv_display_enable_invalidation(disp, false);
    s.surface_display = disp;
    s.presented = -1;
}

void ra_trans_present(void)
{
    if(!s.surface_display || !s.cur) return;
    if(!s.parked && !lead_ok()) {
        teardown(RA_TR_OUT_SNAP_LEAD);
        ra_present_finish();    /* low lead can end a slide inside the post-render hook */
        return;
    }
    if(s.presented == s.offset) return;
    lv_layer_t layer = { .draw_buf = lv_display_get_buf_active(s.surface_display),
                         .buf_area = full, ._clip_area = full };
    uint32_t t = now_us();
    if(s.kind == RA_TR_ZOOM) draw_zoom_direct(&layer, full);
    else if(is_sheet(s.kind)) draw_sheet_direct(&layer, full);
    else draw_direct(&layer, full, s.presented);
    ra_present_publish(s.surface_display, &full);
    uint32_t dt = now_us() - t;
    s_st.blit_us_sum += dt;
    if(dt > s_st.blit_us_max) s_st.blit_us_max = dt;
    s_st.blit_parts++;
    s_st.direct_parts++;
    s_st.surface_frames++;
    s.presented = s.offset;
    count_frame();
#ifdef RA_TR_PROFILE
    trace("RATRSTEP", s.last_us, (uint32_t)s.offset | ((uint32_t)s.settling << 16));
#endif
}

static void set_offset(int v)
{
    if(v < 0) v = 0;
    if(v > s.dist) v = s.dist;
    if(v > s_st.max_offset) s_st.max_offset = v;
    if(v == s.offset) return;
    s.offset = v;
    if(s.ov && !s.surface_display) lv_obj_invalidate(s.ov);
}

static int s_why_last;
static uint32_t s_why_n[RA_TR_WHY_COUNT];

const char *ra_trans_why_name(int why)
{
    static const char *const n[RA_TR_WHY_COUNT] = { "none", "setting", "disabled", "held", "late", "panel", "axis",
                                                     "lead", "no_mem", "abort", "busy", "event" };
    return why >= 0 && why < RA_TR_WHY_COUNT ? n[why] : "?";
}

void ra_trans_why(int kind, int why, uint32_t detail)
{
    if(why <= 0 || why >= RA_TR_WHY_COUNT) return;
    s_why_last = why;
    s_why_n[why]++;
    trace("RATRANS", RA_TR_WHY_MARK | ((uint32_t)why << 8) | ((uint32_t)kind & 0xffu), detail);
}

int ra_trans_last_why(void) { return s_why_last; }
uint32_t ra_trans_why_count(int why) { return why >= 0 && why < RA_TR_WHY_COUNT ? s_why_n[why] : 0; }

static void refuse(int kind, int outcome)
{
    s_st.kind = kind;
    s_st.outcome = outcome;
    publish();
    ra_trans_why(kind, outcome == RA_TR_OUT_NO_MEM ? RA_TR_WHY_NO_MEM : outcome == RA_TR_OUT_LOW_LEAD ? RA_TR_WHY_LEAD
                       : RA_TR_WHY_ABORT, outcome == RA_TR_OUT_NO_MEM ? heap_free() : 0);
}

static void init_kind(int kind)
{
    s.kind = kind;
    s.axis = kind == RA_TR_LIBRARY || kind == RA_TR_HOME ? 0 : 1;
    s.sign = kind == RA_TR_CONTENTS ? -1 : 1;
    s.dist = ra_trans_distance(kind);
}

/* Per gesture (no reserved pair): both blocks or none. */
static int alloc_gesture(int kind)
{
    s.dst_borrowed = kind == RA_TR_HOME && s_home != NULL && s_w == RA_TR_W;   /* Home is a portrait picture */
    s.cur = s_env.alloc(TR_ALLOC);
    s.dst = !s.cur ? NULL : s.dst_borrowed ? (uint8_t *)s_home : s_env.alloc(TR_ALLOC);
    if(s.dst != NULL) return 1;
    free_buffers();
    return 0;
}

/* Both snapshots, or refuse. The reserved pair when there is one;
 * otherwise per gesture, after the owner's reclaim (the Home picture)
 * when the heap alone cannot. */
static int alloc_snaps(int kind)
{
    s_st.heap_before = heap_free();
    if(ra_trans_reserved()) {
        pool_generation++;
        s.dst_borrowed = kind == RA_TR_HOME && s_home != NULL && s_w == RA_TR_W;   /* Home is a portrait picture */
        s.cur = s_pool[0];
        s.dst = s.dst_borrowed ? (uint8_t *)s_home : s_pool[1];
    }
    else if(!alloc_gesture(kind) &&
            !(s_env.reclaim && s_env.reclaim(2u * TR_ALLOC) && alloc_gesture(kind))) {
        s.kind = RA_TR_NONE;
        refuse(kind, RA_TR_OUT_NO_MEM);
        return 0;
    }
    s_st.bytes = (s.dst_borrowed ? 1u : 2u) * TR_ALLOC;
    s_st.heap_during = heap_free();
    return 1;
}

/* The overlay on top of screen; the surface is taken when it can be. */
static int make_overlay(int kind, lv_obj_t *screen)
{
    pick_profile();
    s.ov = lv_obj_create(screen);
    if(s.ov == NULL) {
        free_buffers();
        s.kind = RA_TR_NONE;
        refuse(kind, RA_TR_OUT_NO_MEM);
        return 0;
    }
    lv_obj_remove_style_all(s.ov);
    lv_obj_set_pos(s.ov, 0, 0);
    lv_obj_set_size(s.ov, s_w, s_h);
    lv_obj_remove_flag(s.ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s.ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s.ov, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_flag(s.ov, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_event_cb(s.ov, ov_event_cb, LV_EVENT_ALL, NULL);
    take_surface(lv_obj_get_display(screen));
    if(!s.surface_display) lv_obj_invalidate(s.ov);
    return 1;
}

int ra_trans_begin(int kind, lv_obj_t *screen, ra_trans_dest_fn dest, void *ctx)
{
    if(s.busy) {
        ra_trans_why(kind, RA_TR_WHY_BUSY, 0);
        return 0;
    }
    if(s.ov || s.cur) ra_trans_abort();
    lv_memzero(&s_st, sizeof(s_st));
    s_st.kind = kind;
    s_st.min_lead_ms = -1;
    if(((kind < RA_TR_LIBRARY || kind > RA_TR_SETTINGS) && !is_sheet(kind)) || screen == NULL || dest == NULL) return 0;
    if(!lead_ok()) {
        refuse(kind, RA_TR_OUT_LOW_LEAD);
        return 0;
    }
    lv_memzero(&s, sizeof(s));
    init_kind(kind);
    if(!alloc_snaps(kind)) return 0;

    uint32_t t0 = now_us();
    int ok = render_screen(screen, s.cur);
    if(ok) {
        ok = dest(ctx, kind, 1);
        if(ok) ok = render_screen(screen, s.dst);
        dest(ctx, kind, 0);
        lv_obj_update_layout(screen);
    }
    s_st.snap_us = now_us() - t0;
    if(!ok) {
        free_buffers();
        s_st.heap_after = heap_free();
        s.kind = RA_TR_NONE;
        refuse(kind, RA_TR_OUT_ABORT);
        return 0;
    }
    s.dragging = 1;
    s.offset = 0;
    return make_overlay(kind, screen);
}

void ra_trans_drag(int travel)
{
    if(!s.dragging) return;
    if(!lead_ok()) {
        teardown(RA_TR_OUT_SNAP_LEAD);
        return;
    }
    if(travel < 0) travel = 0;
    if(travel > s.dist) travel = s.dist;
    uint32_t t = lv_tick_get();
    int k = s.n % 8;
    s.t[k] = t;
    s.p[k] = travel;
    s.n++;
    set_offset(travel);
}

/* Forward speed over the last RA_TR_VEL_WINDOW_MS (px/s), 0 when the
 * finger has been still that long. */
static int release_speed(void)
{
    if(s.n < 2) return 0;
    int newest = (s.n - 1) % 8;
    uint32_t tn = lv_tick_get();
    int pn = s.p[newest];
    int old = -1;
    int count = s.n < 8 ? s.n : 8;
    for(int i = 1; i < count; i++) {
        int k = (s.n - 1 - i) % 8;
        if(tn - s.t[k] > RA_TR_VEL_WINDOW_MS) break;
        old = k;
    }
    if(old < 0) return 0;
    uint32_t dt = tn - s.t[old];
    if(dt == 0) return 0;
    return (int)((pn - s.p[old]) * 1000 / (int)dt);
}

int ra_trans_commits(int kind, int travel, int speed_px_s)
{
    int D = ra_trans_distance(kind);
    if(travel * 3 >= D) return 1;
    return speed_px_s >= RA_TR_FLING_PX_S && travel >= RA_TR_FLING_MIN_PX;
}

static void park(int outcome);

static void anim_exec(void *var, int32_t v)
{
    (void)var;
    if(!s.settling) return;
    if(!lead_ok()) {
        /* Snap: the end state is already the owner's (switched or not). */
        s.offset = s.target;
        if(s.kind == RA_TR_HOME && s_st.committed) {
            /* Home is on its way: one last frame of it, never the Library. */
            lv_anim_delete(&s, NULL);
            park(RA_TR_OUT_SNAP_LEAD);
        }
        else teardown(RA_TR_OUT_SNAP_LEAD);
        return;
    }
    set_offset((int)v);
}

static void anim_ready(lv_anim_t *a)
{
    (void)a;
    if(!s.settling) return;
    s.settling = 0;       /* the anim is ending: do not delete it again */
    if(s.kind == RA_TR_HOME && s_st.committed) park(RA_TR_OUT_DONE);
    else teardown(s_st.committed ? RA_TR_OUT_DONE : RA_TR_OUT_SPRING);
}

/* Ease out from the current offset to target over at most
 * RA_TR_SETTLE_MAX_MS (scaled by the distance left). 0: nothing to run. */
static int settle_to(int target)
{
    s.target = target;
    int remaining = s.target - s.offset;
    if(remaining < 0) remaining = -remaining;
    if(remaining == 0) return 0;
    uint32_t ms = (uint32_t)(RA_TR_SETTLE_MAX_MS * remaining / s.dist);
    if(ms < RA_TR_SETTLE_MIN_MS) ms = RA_TR_SETTLE_MIN_MS;
    if(ms > RA_TR_SETTLE_MAX_MS) ms = RA_TR_SETTLE_MAX_MS;
    s.settling = 1;
    s.settle_t0 = now_us();
    lv_anim_init(&s.anim);
    lv_anim_set_var(&s.anim, &s);
    lv_anim_set_exec_cb(&s.anim, anim_exec);
    lv_anim_set_values(&s.anim, s.offset, s.target);
    lv_anim_set_duration(&s.anim, ms);
    lv_anim_set_path_cb(&s.anim, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&s.anim, anim_ready);
    /* A release at the last drawn position would otherwise repeat that
     * frame. Credit time since it was shown, at most one panel interval. */
    if(s.surface_display && s.presented == s.offset && s_st.frames) {
        uint32_t elapsed = (s.settle_t0 - s.last_us) / 1000u;
        s.anim.act_time = (int32_t)(elapsed > 16u ? 16u : elapsed);
    }
    if(lv_anim_start(&s.anim) == NULL) {
        s.settling = 0;
        return 0;
    }
    return 1;
}

int ra_trans_release(void)
{
    if(!s.dragging || s.ov == NULL) return -1;
    int speed = release_speed();
    int commit = ra_trans_commits(s.kind, s.offset, speed);
    s.dragging = 0;
    s_st.committed = commit;
    if(!settle_to(commit ? s.dist : 0)) teardown(commit ? RA_TR_OUT_DONE : RA_TR_OUT_SPRING);
    return commit;
}

/* ---- F11c out to Home ------------------------------------------------------ */

void ra_trans_set_home(const void *rgb565) { s_home = rgb565; }
const void *ra_trans_home(void) { return s_home; }
int ra_trans_parked(void) { return s.ov != NULL && s.parked; }

static void park_timer_cb(lv_timer_t *t)
{
    (void)t;
    s.park_timer = NULL;          /* one shot: LVGL deletes it after this call */
    teardown(RA_TR_OUT_DONE);     /* still in front: the Library returns */
}

/* Hold the Home picture: no animation, no redraw beyond the frame that
 * shows offset dist, presses swallowed, until the app leaves or the park
 * timer gives the Library back. The result is published now. */
static void park(int outcome)
{
    s.settling = 0;
    s.dragging = 0;
    set_offset(s.dist);
    if(s_st.outcome == RA_TR_OUT_NONE) s_st.outcome = outcome;
    s_st.heap_after = heap_free();
    publish();
    s.parked = 1;
    if(s.ov) lv_obj_add_flag(s.ov, LV_OBJ_FLAG_CLICKABLE);
    s.park_timer = lv_timer_create(park_timer_cb, RA_TR_HOME_PARK_MS, NULL);
    if(s.park_timer) lv_timer_set_repeat_count(s.park_timer, 1);
}

int ra_trans_begin_home(lv_obj_t *screen)
{
    if(s.busy) return 0;
    if(s.ov || s.cur) ra_trans_abort();
    lv_memzero(&s_st, sizeof(s_st));
    s_st.kind = RA_TR_HOME;
    s_st.min_lead_ms = -1;
    if(screen == NULL) return 0;
    if(!lead_ok()) {
        refuse(RA_TR_HOME, RA_TR_OUT_LOW_LEAD);
        return 0;
    }
    lv_memzero(&s, sizeof(s));
    init_kind(RA_TR_HOME);
    if(!alloc_snaps(RA_TR_HOME)) return 0;
    uint32_t t0 = now_us();
    int ok = render_screen(screen, s.cur);
    if(ok && !s.dst_borrowed) {
        /* No Home picture: the plain wallpaper colour. */
        uint32_t pair = RA_TR_HOME_FILL | (RA_TR_HOME_FILL << 16);
        uint32_t *p = (uint32_t *)s.dst;
        for(uint32_t i = 0; i < TR_ALLOC / 4u; i++) p[i] = pair;
    }
    s_st.snap_us = now_us() - t0;
    if(!ok) {
        free_buffers();
        s_st.heap_after = heap_free();
        s.kind = RA_TR_NONE;
        refuse(RA_TR_HOME, RA_TR_OUT_ABORT);
        return 0;
    }
    s.dragging = 1;
    s.offset = 0;
    return make_overlay(RA_TR_HOME, screen);
}

int ra_trans_release_home(ra_trans_home_fn request, void *ctx)
{
    if(!s.dragging || s.ov == NULL || s.kind != RA_TR_HOME) return -1;
    int speed = release_speed();
    int commit = ra_trans_commits(s.kind, s.offset, speed);
    s.dragging = 0;
    if(commit && (request == NULL || !request(ctx))) {
        commit = 0;
        s_st.outcome = RA_TR_OUT_HOME_REFUSED;
    }
    s_st.committed = commit;
    if(!settle_to(commit ? s.dist : 0)) {
        if(commit) park(RA_TR_OUT_DONE);
        else teardown(RA_TR_OUT_SPRING);
    }
    return commit;
}

/* ---- F11b played transitions --------------------------------------------- */

static int play(int kind, int push, const lv_area_t *row, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx)
{
    if(sw == NULL) return 0;
    if(s.busy) {                       /* a switch inside a switch: just do it */
        ra_trans_why(kind, RA_TR_WHY_BUSY, 0);
        sw(ctx);
        return 0;
    }
    if(s.ov || s.cur) ra_trans_abort();
    if(!s_enabled || screen == NULL || kind < RA_TR_LIBRARY || kind > RA_TR_SHEET_DOWN) {
        ra_trans_why(kind, s_enabled ? RA_TR_WHY_ABORT : RA_TR_WHY_DISABLED, 0);
        sw(ctx);
        return 0;
    }
    lv_memzero(&s_st, sizeof(s_st));
    s_st.kind = kind;
    s_st.min_lead_ms = -1;
    s_st.play = push ? 2 : 1;
    if(!lead_ok()) {
        refuse(kind, RA_TR_OUT_LOW_LEAD);
        sw(ctx);
        return 0;
    }
    lv_memzero(&s, sizeof(s));
    init_kind(kind);
    if(row) {
        lv_area_t r = *row;
        if(!lv_area_intersect(&s.zoom, &r, &full)) s.zoom = full;
    }
    if(!alloc_snaps(kind)) {
        sw(ctx);
        return 0;
    }
    uint8_t *before = s.cur, *after = s.dst;
    uint32_t t0 = now_us();
    int ok = render_screen(screen, before);
    uint32_t t1 = now_us();
    s.busy = 1;
    int changed = sw(ctx);
    s.busy = 0;
    uint32_t t2 = now_us();
    s_st.switch_us = t2 - t1;
    if(ok && changed) {
        lv_obj_update_layout(screen);
        ok = render_screen(screen, after);
    }
    s_st.snap_us = (t1 - t0) + (now_us() - t2);
    /* The switch may have restarted the audio (a chapter, a book): the
     * guard holds for the first frame as much as for the rest. */
    int lead = ok && changed ? lead_ok() : 1;
    if(!ok || !changed || !lead) {
        /* Nothing to show (or no snapshot, or no lead left): the switch
         * stands as it is. */
        free_buffers();
        s.kind = RA_TR_NONE;
        if(changed) {
            s_st.heap_after = heap_free();
            refuse(kind, !lead ? RA_TR_OUT_LOW_LEAD : RA_TR_OUT_ABORT);
        }
        return 0;
    }
    /* The top layer is the screen that moves: the old one going away
     * (BACK), the new one coming in (PUSH). */
    if(push) {
        s.cur = after;
        s.dst = before;
    }
    if(!make_overlay(kind, screen)) return 0;
    s_st.committed = 1;
    s.offset = push ? s.dist : 0;
    s_st.max_offset = s.offset;
    if(!settle_to(push ? 0 : s.dist)) {
        teardown(RA_TR_OUT_DONE);
        return 0;
    }
    return 1;
}

int ra_trans_play(int kind, int push, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx)
{
    if(kind == RA_TR_ZOOM) kind = RA_TR_LIBRARY;
    return play(kind, push, NULL, screen, sw, ctx);
}

int ra_trans_zoom(int push, const lv_area_t *row, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx)
{
    if(row == NULL || row->x2 < row->x1 || row->y2 < row->y1) return play(RA_TR_LIBRARY, push, NULL, screen, sw, ctx);
    /* BACK runs the same picture in reverse: 0 = in the row. */
    return play(RA_TR_ZOOM, push, row, screen, sw, ctx);
}

int ra_trans_sheet(int open, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx)
{
    /* As a completed drag: before = cur, after = dst, offset 0 -> dist. */
    return play(open ? RA_TR_SHEET : RA_TR_SHEET_DOWN, RA_TR_PLAY_BACK, NULL, screen, sw, ctx);
}

void ra_trans_raise(void)
{
    if(!s.ov) return;
    lv_obj_move_foreground(s.ov);
    /* A drag starts with a preview. Committing it can replace the
     * destination rows (saved progress, playback state or a new layout).
     * Reuse the same buffer for the live result before the first settling
     * frame. Never write to a borrowed Home image. */
    if(!s.settling || !s_st.committed || s_st.play || s.dst_borrowed || !s.dst) return;
    if(!lead_ok()) {
        teardown(RA_TR_OUT_SNAP_LEAD);
        return;
    }
    uint32_t start = now_us();
    lv_obj_add_flag(s.ov, LV_OBJ_FLAG_HIDDEN);
    int ok = render_screen(lv_obj_get_screen(s.ov), s.dst);
    lv_obj_remove_flag(s.ov, LV_OBJ_FLAG_HIDDEN);
    s_st.snap_us += now_us() - start;
    s.presented = -1;
    if(!ok || !lead_ok()) teardown(ok ? RA_TR_OUT_SNAP_LEAD : RA_TR_OUT_ABORT);
}

void ra_trans_abort(void)
{
    if(s.busy || (s.ov == NULL && s.cur == NULL)) return;
    teardown(RA_TR_OUT_ABORT);
}

int ra_trans_active(void) { return s.ov != NULL; }
int ra_trans_dragging(void) { return s.ov != NULL && s.dragging; }
int ra_trans_kind(void) { return s.ov ? s.kind : RA_TR_NONE; }
int ra_trans_switching(void) { return s.busy ? s.kind : RA_TR_NONE; }
int ra_trans_offset(void) { return s.ov ? s.offset : 0; }
lv_obj_t *ra_trans_overlay(void) { return s.ov; }
const ra_trans_stats_t *ra_trans_last(void) { return &s_last; }
uint32_t ra_trans_count(int outcome) { return outcome >= 0 && outcome < 8 ? s_counts[outcome] : 0; }
uint32_t ra_trans_bytes_held(void)
{
    uint32_t n = 0;
    if(s.cur) n += TR_ALLOC;
    if(s.dst && !s.dst_borrowed) n += TR_ALLOC;
    return n;
}
