/* ra_transition.c — interactive edge-swipe transitions, see ra_transition.h. */
#include "ra_transition.h"
#include "lvgl_private.h"

#define TR_STRIDE  (RA_TR_W * 2)
/* A column-offset sub-image is described with data_size = stride * h (LVGL
 * checks it) although its rows start up to one stride later: the slack
 * keeps that description inside the block. Rows only ever read w pixels. */
#define TR_ALLOC   (RA_TR_SNAP_BYTES + TR_STRIDE)

static void *def_alloc(uint32_t bytes) { return lv_malloc(bytes); }
static void def_free(void *p) { lv_free(p); }

static ra_trans_env_t s_env = { .alloc = def_alloc, .free = def_free };
static const lv_area_t full = { 0, 0, RA_TR_W - 1, RA_TR_H - 1 };

static struct {
    int kind, axis, sign, dist;
    uint8_t *cur, *dst, *shadow;
    uint32_t shadow_bytes;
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
    lv_image_dsc_t img_dst, img_cur, img_shadow;
    lv_anim_t anim;
} s;

static ra_trans_stats_t s_last, s_st;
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

int ra_trans_distance(int kind)
{
    return kind == RA_TR_LIBRARY || kind == RA_TR_ZOOM ? RA_TR_W : RA_TR_H;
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

static void free_buffers(void)
{
    if(s.cur) s_env.free(s.cur);
    if(s.dst) s_env.free(s.dst);
    if(s.shadow) s_env.free(s.shadow);
    s.cur = s.dst = s.shadow = NULL;
}

void ra_trans_unload(void)
{
    uint32_t bytes = ra_trans_bytes_held();
    if(bytes) {
        free_buffers();
        trace("RATRFREE", bytes, heap_free());
    }
}

/* Overlay gone (deleted by us or with its screen): free everything once. */
static void teardown(int outcome)
{
    int had = s.ov != NULL || s.cur != NULL;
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
    lv_draw_buf_t db;
    if(lv_draw_buf_init(&db, RA_TR_W, RA_TR_H, LV_COLOR_FORMAT_RGB565, TR_STRIDE, buf,
                        RA_TR_SNAP_BYTES) != LV_RESULT_OK) return 0;
    lv_obj_update_layout(scr);
    lv_area_t area;
    lv_obj_get_coords(scr, &area);
    area.x2 = area.x1 + RA_TR_W - 1;
    area.y2 = area.y1 + RA_TR_H - 1;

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

/* The shadow strip, once per transition: RA_TR_SHADOW_PX across the axis,
 * darkest next to the moving edge, quadratic falloff. */
static void build_shadow(void)
{
    int S = RA_TR_SHADOW_PX;
    int len = s.axis == 0 ? RA_TR_H : RA_TR_W;
    for(int i = 0; i < S; i++) {
        /* distance from the moving edge, 0 = adjacent */
        int d = s.sign > 0 ? S - 1 - i : i;
        int f = S - d;                                   /* S .. 1 */
        uint8_t a = (uint8_t)(RA_TR_SHADOW_MAX_OPA * f * f / (S * S));
        if(s.axis == 0) {
            for(int y = 0; y < len; y++) s.shadow[y * S + i] = a;
        }
        else {
            for(int x = 0; x < len; x++) s.shadow[i * len + x] = a;
        }
    }
    lv_image_dsc_t *d = &s.img_shadow;
    lv_memzero(d, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_A8;
    d->header.w = s.axis == 0 ? S : RA_TR_W;
    d->header.h = s.axis == 0 ? RA_TR_H : S;
    d->header.stride = d->header.w;
    d->data = s.shadow;
    d->data_size = s.shadow_bytes;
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
        d->header.h = RA_TR_H;
    }
    else {
        d->data = buf + start * TR_STRIDE;
        d->header.w = RA_TR_W;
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
    const uint16_t *src = (const uint16_t *)buf + (a.y1 - oy) * RA_TR_W + (a.x1 - ox);
    if(w == 1) { /* Library shadow columns */
        for(int y = 0; y < h; y++) dst[y * stride] = expand565(src[y * RA_TR_W]);
    }
    else for(int y = 0; y < h; y++) blit_line(dst + y * stride, src + y * RA_TR_W, w);
}

static int direct_ok(const lv_layer_t *layer)
{
    if(layer->draw_buf == NULL) return 0;
    /* Tasks still to run would land on top of a direct write: only when
     * everything before the overlay is already in the buffer. */
    for(const lv_draw_task_t *t = layer->draw_task_head; t; t = t->next)
        if(t->state != LV_DRAW_TASK_STATE_FINISHED) return 0;
    return layer->color_format == LV_COLOR_FORMAT_XRGB8888 || layer->color_format == LV_COLOR_FORMAT_ARGB8888;
}

/* The previous reader pixels already have the correct opaque color.
 * Move them before drawing the changing background. Both ranges are
 * in the same XRGB surface and can overlap by as little as one pixel.
 * The SDK's memmove loops one byte at a time. */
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

/* Return the width/height we can reuse. Only a reversal uncovers new
 * reader pixels. A vertical move is one contiguous run of whole rows. */
static int shift_reader(uint32_t *pixels, int prev)
{
    int d = s.offset, D = s.dist;
    int common = D - (prev > d ? prev : d);
    if(common <= 0) return 0;
    int from = s.sign > 0 ? prev : D - prev - common;
    int to = s.sign > 0 ? d : D - d - common;
    if(s.axis == 0) {
        for(int y = 0; y < RA_TR_H; y++) {
            uint32_t *row = pixels + y * RA_TR_W;
            move_pixels(row + to, row + from, common);
        }
    }
    else move_pixels(pixels + to * RA_TR_W, pixels + from * RA_TR_W, common * RA_TR_W);
    return common;
}

static void draw_direct(lv_layer_t *layer, lv_area_t base, int previous)
{
    lv_area_t r;
    const lv_area_t *clip = &layer->_clip_area;
    int D = s.dist, d = s.offset;
    int lag = (D - d) / RA_TR_PARALLAX_DIV;
    uint32_t kd = 256u - (uint32_t)(RA_TR_DIM_MAX_OPA * (D - d) / D) * 256u / 255u;   /* dimmed */
    int ax = s.axis == 0;
    int reused = previous < 0 ? 0 : shift_reader((uint32_t *)layer->draw_buf->data, previous);
    if(d > 0) {
        int a = s.sign > 0 ? 0 : D - d;                  /* destination span on screen */
        int org = s.sign > 0 ? -lag : lag;               /* buffer = screen - org */
        int ox = base.x1 + (ax ? org : 0), oy = base.y1 + (ax ? 0 : org);
        /* the shadow lines: RA_TR_SHADOW_PX next to the edge, inside the span */
        int s0 = s.sign > 0 ? d - RA_TR_SHADOW_PX : D - d;
        int s1 = s0 + RA_TR_SHADOW_PX;
        int lo = a, hi = a + d;                          /* plain dimmed part(s) */
        if(s.sign > 0) hi = s0 > lo ? s0 : lo;
        else lo = s1 < hi ? s1 : hi;
        if(hi > lo) {
            span_area(&r, &base, lo, hi);
            blit_rect(layer, clip, &r, s.dst, ox, oy, kd);
        }
        for(int i = s0; i < s1; i++) {
            if(i < a || i >= a + d) continue;
            uint32_t sa = s.axis == 0 ? s.shadow[i - s0] : s.shadow[(i - s0) * RA_TR_W];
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
    r->x2 = base->x1 + s.zoom.x2 + (RA_TR_W - 1 - s.zoom.x2) * e / D;
    r->y2 = base->y1 + s.zoom.y2 + (RA_TR_H - 1 - s.zoom.y2) * e / D;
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
    static uint16_t xmap[RA_TR_W];
    int rw = lv_area_get_width(&r), rh = lv_area_get_height(&r);
    int w = lv_area_get_width(&a);
    for(int i = 0; i < w; i++) xmap[i] = (uint16_t)((a.x1 + i - r.x1) * RA_TR_W / rw);
    lv_draw_buf_t *db = layer->draw_buf;
    int stride = db->header.stride / 4;
    const uint16_t *src = (const uint16_t *)s.cur;
    for(int y = a.y1; y <= a.y2; y++) {
        uint32_t *out = (uint32_t *)db->data + (y - layer->buf_area.y1) * stride + (a.x1 - layer->buf_area.x1);
        const uint16_t *row = src + ((y - r.y1) * RA_TR_H / rh) * RA_TR_W;
        if(rw == RA_TR_W) blit_line(out, row + xmap[0], w);
        else for(int i = 0; i < w; i++) out[i] = expand565(row[xmap[i]]);
    }
}

static void draw_zoom_lvgl(lv_layer_t *layer, lv_area_t base)
{
    lv_area_t r, area;
    zoom_rect(&r, &base);
    sub_image(&s.img_dst, s.dst, 0, RA_TR_H);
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
    sub_image(&s.img_cur, s.cur, 0, RA_TR_H);
    lv_draw_image_dsc_init(&id);
    id.src = &s.img_cur;
    lv_draw_image(layer, &id, &base);
    layer->_clip_area = old;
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
        if(d < D) {
            int sa = s.sign > 0 ? d - RA_TR_SHADOW_PX : D - d;
            span_area(&area, &base, sa, sa + RA_TR_SHADOW_PX);
            lv_draw_image_dsc_t sd;
            lv_draw_image_dsc_init(&sd);
            sd.src = &s.img_shadow;
            sd.recolor = lv_color_black();
            lv_draw_image(layer, &sd, &area);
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
        else draw_direct(layer, ov, -1);
        s_st.direct_parts++;
    }
    else if(s.kind == RA_TR_ZOOM) draw_zoom_lvgl(layer, ov);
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
    if(!s_env.surface || !lv_display_is_invalidation_enabled(disp) ||
       lv_display_get_render_mode(disp) != LV_DISPLAY_RENDER_MODE_DIRECT ||
       lv_display_is_double_buffered(disp) ||
       lv_display_get_color_format(disp) != LV_COLOR_FORMAT_XRGB8888) return;
    lv_draw_buf_t *buf = lv_display_get_buf_active(disp);
    if(!buf || buf->data != s_env.surface || buf->header.w != RA_TR_W ||
       buf->header.h != RA_TR_H || buf->header.stride != RA_TR_W * 4) return;
    if(lv_inv_area(disp, NULL) != LV_RESULT_OK) return;
    lv_display_enable_invalidation(disp, false);
    s.surface_display = disp;
    s.presented = -1;
}

void ra_trans_present(void)
{
    if(!s.surface_display || !s.cur) return;
    if(!lead_ok()) {
        teardown(RA_TR_OUT_SNAP_LEAD);
        return;
    }
    if(s.presented == s.offset) return;
    lv_layer_t layer = { .draw_buf = lv_display_get_buf_active(s.surface_display),
                         .buf_area = full, ._clip_area = full };
    uint32_t t = now_us();
    if(s.kind == RA_TR_ZOOM) draw_zoom_direct(&layer, full);
    else draw_direct(&layer, full, s.presented);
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

static void refuse(int kind, int outcome)
{
    s_st.kind = kind;
    s_st.outcome = outcome;
    publish();
}

static void init_kind(int kind)
{
    s.kind = kind;
    s.axis = kind == RA_TR_LIBRARY ? 0 : 1;
    s.sign = kind == RA_TR_CONTENTS ? -1 : 1;
    s.dist = ra_trans_distance(kind);
}

/* Both snapshots (and the shadow strip for slides), or refuse. */
static int alloc_snaps(int kind)
{
    s.shadow_bytes = kind == RA_TR_ZOOM ? 0u : (uint32_t)RA_TR_SHADOW_PX * (s.axis == 0 ? RA_TR_H : RA_TR_W);
    s_st.heap_before = heap_free();
    s.cur = s_env.alloc(TR_ALLOC);
    s.dst = s.cur ? s_env.alloc(TR_ALLOC) : NULL;
    s.shadow = s.dst && s.shadow_bytes ? s_env.alloc(s.shadow_bytes) : NULL;
    if(s.dst == NULL || (s.shadow_bytes && s.shadow == NULL)) {
        free_buffers();
        s.kind = RA_TR_NONE;
        refuse(kind, RA_TR_OUT_NO_MEM);
        return 0;
    }
    s_st.bytes = 2u * TR_ALLOC + s.shadow_bytes;
    s_st.heap_during = heap_free();
    return 1;
}

/* The overlay on top of screen; the surface is taken when it can be. */
static int make_overlay(int kind, lv_obj_t *screen)
{
    if(s.shadow) build_shadow();
    s.ov = lv_obj_create(screen);
    if(s.ov == NULL) {
        free_buffers();
        s.kind = RA_TR_NONE;
        refuse(kind, RA_TR_OUT_NO_MEM);
        return 0;
    }
    lv_obj_remove_style_all(s.ov);
    lv_obj_set_pos(s.ov, 0, 0);
    lv_obj_set_size(s.ov, RA_TR_W, RA_TR_H);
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
    if(s.busy) return 0;
    if(s.ov || s.cur) ra_trans_abort();
    lv_memzero(&s_st, sizeof(s_st));
    s_st.kind = kind;
    s_st.min_lead_ms = -1;
    if(kind < RA_TR_LIBRARY || kind > RA_TR_SETTINGS || screen == NULL || dest == NULL) return 0;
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

static void anim_exec(void *var, int32_t v)
{
    (void)var;
    if(!s.settling) return;
    if(!lead_ok()) {
        /* Snap: the end state is already the owner's (switched or not). */
        s.offset = s.target;
        teardown(RA_TR_OUT_SNAP_LEAD);
        return;
    }
    set_offset((int)v);
}

static void anim_ready(lv_anim_t *a)
{
    (void)a;
    if(!s.settling) return;
    s.settling = 0;       /* the anim is ending: do not delete it again */
    teardown(s_st.committed ? RA_TR_OUT_DONE : RA_TR_OUT_SPRING);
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

/* ---- F11b played transitions --------------------------------------------- */

static int play(int kind, int push, const lv_area_t *row, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx)
{
    if(sw == NULL) return 0;
    if(s.busy) {                       /* a switch inside a switch: just do it */
        sw(ctx);
        return 0;
    }
    if(s.ov || s.cur) ra_trans_abort();
    if(!s_enabled || screen == NULL || kind < RA_TR_LIBRARY || kind > RA_TR_ZOOM) {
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

void ra_trans_raise(void)
{
    if(s.ov) lv_obj_move_foreground(s.ov);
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
    if(s.dst) n += TR_ALLOC;
    if(s.shadow) n += s.shadow_bytes;
    return n;
}
