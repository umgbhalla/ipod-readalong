/* F11b played transitions on the direct surface: every pixel of every frame
 * of each played slide (BACK and PUSH, three kinds) and of the figure zoom
 * (grow and shrink) against a scalar reference, then the guards: Instant,
 * low lead before and after the switch, no memory, nothing changed, a
 * play inside a switch, a lead drop and an overlay deleted mid-flight, a
 * second tap while one settles. No SDL window. */
#include "ra_transition.h"
#include "ra_depth.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = RA_TR_W, H = RA_TR_H };
static uint32_t fb[W * H];
static void *live[8];
static uint16_t *img[2];          /* the play's two snapshots, in order: before, after */
static unsigned allocs, total_allocs, fail_at = 0, flushes;
static int32_t lead = RA_TR_MIN_LEAD_MS;
static uint32_t clock_us;
static int traced_sw;
static uint32_t traced_sw_a, traced_sw_b;

static void *allocate(uint32_t size)
{
    total_allocs++;
    if(fail_at && total_allocs == fail_at) return NULL;
    void *p = malloc(size);
    assert(p);
    for(int i = 0; i < 8; i++) if(!live[i]) { live[i] = p; break; }
    if(size >= RA_TR_SNAP_BYTES) {
        if(!img[0] || allocs == 0) { img[0] = p; img[1] = NULL; }
        else if(!img[1]) img[1] = p;
    }
    allocs++;
    return p;
}

static void release(void *p)
{
    assert(allocs > 0);
    allocs--;
    for(int i = 0; i < 8; i++) if(live[i] == p) live[i] = NULL;
    free(p);
}

static int32_t lead_ms(void) { return lead; }
static uint32_t now_us(void) { return clock_us; }

static void trace(const char *tag, uint32_t a, uint32_t b)
{
    if(!strcmp(tag, "RATRSW")) {
        traced_sw++;
        traced_sw_a = a;
        traced_sw_b = b;
    }
}

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *data)
{
    (void)area;
    assert(data == (uint8_t *)fb);
    flushes++;
    lv_display_flush_ready(disp);
}

static void flush565(lv_display_t *disp, const lv_area_t *area, uint8_t *data)
{
    (void)area;
    (void)data;
    lv_display_flush_ready(disp);
}

static uint32_t color(uint16_t c, unsigned k)
{
    unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    r = ((8 * r + r / 4) * k) / 256;
    g = ((4 * g + g / 16) * k) / 256;
    b = ((8 * b + b / 4) * k) / 256;
    return 0xff000000u | r << 16 | g << 8 | b;
}

/* Patterns with every RGB565 value, solid runs and alternating pairs. */
static void fill(void)
{
    assert(img[0] && img[1]);
    for(unsigned i = 0; i < W * H; i++) {
        img[0][i] = i < 65536 ? i : i / 79;
        img[1][i] = i < 65536 ? 65535 - i : i & 1 ? 0x1234 : 0xabcd;
    }
}

/* Along the axis, u = 0 is the side the moving screen leaves from. */
static int index_at(int kind, int u, int v)
{
    if(kind == RA_TR_LIBRARY) return W * v + u;
    return (kind == RA_TR_CONTENTS ? H - 1 - u : u) * W + v;
}

static void check_slide(int kind, const uint16_t *mov, const uint16_t *under, int d)
{
    int max = ra_trans_distance(kind);
    for(int u = 0; u < max; ++u) {
        int from = u - d;
        int k = 256;
        const uint16_t *src = mov;
        if(u < d) {
            src = under;
            from = u + (max - d) / RA_TR_PARALLAX_DIV;
            k -= RA_TR_DIM_MAX_OPA * (max - d) / max * 256 / 255;
            int plen = 0;
            const uint8_t *prof = ra_depth_profile(kind == RA_TR_LIBRARY ? RA_DEPTH_LEFT :
                                                   kind == RA_TR_CONTENTS ? RA_DEPTH_DOWN : RA_DEPTH_UP, 0, &plen);
            int dist = d - 1 - u;          /* from the moving edge */
            if(dist < plen && prof[dist]) k = k * (255 - prof[dist]) / 255;
        }
        for(int v = 0; v < W * H / max; v++) {
            uint32_t want = color(src[index_at(kind, from, v)], k);
            if(fb[index_at(kind, u, v)] != want) {
                fprintf(stderr, "slide kind %d d %d: u %d v %d got %08x want %08x\n", kind, d, u, v,
                        (unsigned)fb[index_at(kind, u, v)], (unsigned)want);
                abort();
            }
        }
    }
}

/* e = how far the top screen has grown out of the row (0 .. D = full). */
static void check_zoom(const lv_area_t *row_in, const uint16_t *top, const uint16_t *under, int e)
{
    int D = ra_trans_distance(RA_TR_ZOOM);
    lv_area_t row = *row_in, r;
    if(row.y2 > H - 1) row.y2 = H - 1;
    r.x1 = row.x1 - row.x1 * e / D;
    r.y1 = row.y1 - row.y1 * e / D;
    r.x2 = row.x2 + (W - 1 - row.x2) * e / D;
    r.y2 = row.y2 + (H - 1 - row.y2) * e / D;
    int rw = r.x2 - r.x1 + 1, rh = r.y2 - r.y1 + 1;
    unsigned kd = 256u - (unsigned)(RA_TR_DIM_MAX_OPA * e / D) * 256u / 255u;
    for(int y = 0; y < H; y++) {
        for(int x = 0; x < W; x++) {
            uint32_t want;
            if(x >= r.x1 && x <= r.x2 && y >= r.y1 && y <= r.y2)
                want = color(top[((y - r.y1) * H / rh) * W + (x - r.x1) * W / rw], 256);
            else want = color(under[y * W + x], kd);
            if(fb[y * W + x] != want) {
                fprintf(stderr, "zoom e %d: (%d,%d) got %08x want %08x\n", e, x, y, (unsigned)fb[y * W + x],
                        (unsigned)want);
                abort();
            }
        }
    }
}

static int sw_calls, sw_ret = 1, sw_saw_kind;
static int32_t sw_lead = -2;
static int (*sw_inner)(void);

static int sw(void *ctx)
{
    (void)ctx;
    sw_calls++;
    sw_saw_kind = ra_trans_switching();
    clock_us += 50000;                    /* a switch that takes 50 ms */
    if(sw_lead != -2) lead = sw_lead;
    if(sw_inner) sw_inner();
    return sw_ret;
}

static int inner_calls;
static int inner_sw(void *ctx) { (void)ctx; inner_calls++; return 1; }
static int dest(void *ctx, int kind, int on) { (void)ctx; (void)kind; (void)on; return 1; }
static int inner_nested(void)
{
    /* A played transition, a drag and an abort from inside a switch. */
    assert(ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_BACK, lv_screen_active(), inner_sw, NULL) == 0);
    assert(inner_calls == 1);
    assert(ra_trans_begin(RA_TR_LIBRARY, lv_screen_active(), dest, NULL) == 0);
    ra_trans_abort();
    assert(allocs == 3 || allocs == 2);   /* the outer snapshots are untouched */
    return 1;
}

static void reset_sw(void)
{
    sw_calls = 0;
    sw_ret = 1;
    sw_saw_kind = -1;
    sw_lead = -2;
    sw_inner = NULL;
    img[0] = img[1] = NULL;
}

/* Run one played transition to its end, checking every frame. */
static void run(int kind, int push, const lv_area_t *row)
{
    lv_display_t *disp = lv_display_get_default();
    reset_sw();
    uint32_t done0 = ra_trans_count(RA_TR_OUT_DONE);
    int sw0 = traced_sw;
    int r = row ? ra_trans_zoom(push, row, lv_screen_active(), sw, NULL)
                : ra_trans_play(kind, push, lv_screen_active(), sw, NULL);
    assert(r == 1 && sw_calls == 1);
    assert(sw_saw_kind == (row ? RA_TR_ZOOM : kind));
    assert(ra_trans_switching() == RA_TR_NONE);
    assert(ra_trans_active() && !ra_trans_dragging());
    assert(ra_trans_kind() == (row ? RA_TR_ZOOM : kind));
    assert(allocs == 2u);   /* two snapshots; the shadow profile is .rodata */
    assert(!lv_display_is_invalidation_enabled(disp));
    fill();
    /* BACK: the old screen (the first snapshot) moves; PUSH: the new one. */
    const uint16_t *top = push ? img[1] : img[0], *under = push ? img[0] : img[1];
    int D = ra_trans_distance(row ? RA_TR_ZOOM : kind);
    assert(ra_trans_offset() == (push ? D : 0));
    unsigned before = flushes;
    int frames = 0, last = -1, steps = 0;
    while(ra_trans_active()) {
        assert(++steps < 100);
        clock_us += 8000;
        ra_trans_present();
        int d = ra_trans_offset();
        if(d != last) frames++;
        last = d;
        if(steps == 1) assert(push ? d > D / 2 : d < D / 2);   /* PUSH comes in, BACK leaves */
        if(row) check_zoom(row, top, under, D - d);           /* e: 0 in the row .. D full */
        else check_slide(kind, top, under, d);
        ra_trans_present();                /* the same offset again: no work */
        lv_tick_inc(8);
        lv_timer_handler();
    }
    assert(flushes == before);
    assert(steps * 8 <= RA_TR_SETTLE_MAX_MS + 3 * 8);
    const ra_trans_stats_t *ls = ra_trans_last();
    assert(ls->outcome == RA_TR_OUT_DONE && ra_trans_count(RA_TR_OUT_DONE) == done0 + 1);
    assert(ls->kind == (row ? RA_TR_ZOOM : kind) && ls->play == (push ? 2 : 1) && ls->committed);
    assert(ls->surface_frames == (uint32_t)frames && ls->frames == (uint32_t)frames && ls->settle_frames == ls->frames);
    assert(ls->switch_us == 50000 && ls->snap_us < 50000);
    assert(traced_sw == sw0 + 1 && traced_sw_b == 50000 &&
           traced_sw_a == ((uint32_t)(row ? RA_TR_ZOOM : kind) | (uint32_t)(push ? 2 : 1) << 8));
    assert(!allocs && lv_display_is_invalidation_enabled(disp) && lv_anim_count_running() == 0);
    lv_refr_now(disp);
    assert(flushes > before);
    printf("  %s %-8s %2d frames, every pixel matched\n", push ? "PUSH" : "BACK",
           row ? "Zoom" : kind == RA_TR_LIBRARY ? "Library" : kind == RA_TR_CONTENTS ? "Contents" : "Settings", frames);
}

static void refused(int expect_outcome, int expect_calls_alloc)
{
    lv_display_t *disp = lv_display_get_default();
    uint32_t n0 = expect_outcome >= 0 ? ra_trans_count(expect_outcome) : 0;
    uint32_t all0 = 0;
    for(int o = 0; o < 8; o++) all0 += ra_trans_count(o);
    total_allocs = 0;
    assert(ra_trans_play(RA_TR_CONTENTS, RA_TR_PLAY_PUSH, lv_screen_active(), sw, NULL) == 0);
    assert(sw_calls == 1 && !ra_trans_active() && !allocs && lv_display_is_invalidation_enabled(disp));
    assert(expect_calls_alloc ? total_allocs > 0 : total_allocs == 0);
    uint32_t all1 = 0;
    for(int o = 0; o < 8; o++) all1 += ra_trans_count(o);
    if(expect_outcome >= 0) assert(ra_trans_count(expect_outcome) == n0 + 1 && ra_trans_last()->outcome == expect_outcome);
    else assert(all1 == all0);           /* nothing to record */
}

int main(void)
{
    lv_init();
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(disp, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush);
    ra_trans_env_t env = {.alloc = allocate, .free = release, .surface = fb, .lead_ms = lead_ms,
                          .now_us = now_us, .trace = trace};
    ra_trans_set_env(&env);
    lv_refr_now(disp);

    for(int kind = RA_TR_LIBRARY; kind <= RA_TR_SETTINGS; kind++) {
        run(kind, RA_TR_PLAY_BACK, NULL);
        run(kind, RA_TR_PLAY_PUSH, NULL);
    }
    lv_area_t row = { 12, 201, 227, 243 };
    run(RA_TR_ZOOM, RA_TR_PLAY_PUSH, &row);
    run(RA_TR_ZOOM, RA_TR_PLAY_BACK, &row);
    lv_area_t tall = { 0, 380, W - 1, H + 40 };   /* clipped to the screen */
    run(RA_TR_ZOOM, RA_TR_PLAY_PUSH, &tall);
    /* A Zoom kind passed to ra_trans_play plays a Library slide. */
    reset_sw();
    assert(ra_trans_play(RA_TR_ZOOM, RA_TR_PLAY_PUSH, lv_screen_active(), sw, NULL) == 1);
    assert(ra_trans_kind() == RA_TR_LIBRARY);
    ra_trans_abort();
    assert(!allocs);
    /* No row (or an empty one): the zoom falls back to a Library slide. */
    lv_area_t empty = { 30, 30, 20, 20 };
    reset_sw();
    assert(ra_trans_zoom(RA_TR_PLAY_BACK, &empty, lv_screen_active(), sw, NULL) == 1 && ra_trans_kind() == RA_TR_LIBRARY);
    ra_trans_abort();
    assert(!allocs && lv_display_is_invalidation_enabled(disp));

    /* Instant: the switch runs, nothing is allocated or recorded. */
    reset_sw();
    ra_trans_set_enabled(0);
    refused(-1, 0);
    ra_trans_set_enabled(1);
    /* A low lead before the switch: refused, nothing allocated. */
    reset_sw();
    lead = RA_TR_MIN_LEAD_MS - 1;
    refused(RA_TR_OUT_LOW_LEAD, 0);
    assert(sw_saw_kind == RA_TR_NONE);
    lead = RA_TR_MIN_LEAD_MS;
    /* No audio (lead -1) animates. */
    reset_sw();
    lead = -1;
    assert(ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_BACK, lv_screen_active(), sw, NULL) == 1);
    ra_trans_abort();
    lead = RA_TR_MIN_LEAD_MS;
    /* The switch restarts the audio: refused after it, nothing held. */
    reset_sw();
    sw_lead = 0;
    refused(RA_TR_OUT_LOW_LEAD, 1);
    assert(sw_saw_kind == RA_TR_CONTENTS);
    lead = RA_TR_MIN_LEAD_MS;
    /* No memory for the second snapshot. */
    reset_sw();
    fail_at = 2;
    refused(RA_TR_OUT_NO_MEM, 1);
    fail_at = 0;
    /* The switch changed nothing (a book that failed to open). */
    reset_sw();
    sw_ret = 0;
    refused(-1, 1);

    /* A play, a drag and an abort inside a running switch. */
    reset_sw();
    inner_calls = 0;
    sw_inner = inner_nested;
    assert(ra_trans_play(RA_TR_LIBRARY, RA_TR_PLAY_PUSH, lv_screen_active(), sw, NULL) == 1);
    assert(inner_calls == 1 && ra_trans_kind() == RA_TR_LIBRARY && allocs == 2);
    /* A second tap while it settles: the first gives way, nothing leaks. */
    clock_us += 8000;
    ra_trans_present();
    lv_tick_inc(16);
    lv_timer_handler();
    uint32_t ab0 = ra_trans_count(RA_TR_OUT_ABORT);
    reset_sw();
    assert(ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_BACK, lv_screen_active(), sw, NULL) == 1);
    assert(ra_trans_count(RA_TR_OUT_ABORT) == ab0 + 1 && allocs == 2 && ra_trans_kind() == RA_TR_SETTINGS);
    /* The lead drops mid-flight: it snaps to the end, nothing held. */
    clock_us += 8000;
    ra_trans_present();
    lv_tick_inc(16);
    lv_timer_handler();
    assert(ra_trans_active());
    lead = RA_TR_MIN_LEAD_MS - 1;
    ra_trans_present();
    assert(!ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_SNAP_LEAD);
    assert(!allocs && lv_display_is_invalidation_enabled(disp) && lv_anim_count_running() == 0);
    lead = RA_TR_MIN_LEAD_MS;
    /* ... or in the settle's own step. */
    reset_sw();
    assert(ra_trans_zoom(RA_TR_PLAY_PUSH, &row, lv_screen_active(), sw, NULL) == 1);
    lead = RA_TR_MIN_LEAD_MS - 1;
    lv_tick_inc(16);
    lv_timer_handler();
    assert(!ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_SNAP_LEAD && !allocs);
    lead = RA_TR_MIN_LEAD_MS;
    /* The overlay deleted with its screen mid-flight. */
    reset_sw();
    assert(ra_trans_play(RA_TR_CONTENTS, RA_TR_PLAY_BACK, lv_screen_active(), sw, NULL) == 1);
    lv_obj_delete(ra_trans_overlay());
    assert(!ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_ABORT && !allocs);
    assert(lv_display_is_invalidation_enabled(disp) && lv_anim_count_running() == 0);
    /* Without the surface (an LVGL display path) it still plays and frees. */
    env.surface = NULL;
    ra_trans_set_env(&env);
    reset_sw();
    assert(ra_trans_play(RA_TR_LIBRARY, RA_TR_PLAY_BACK, lv_screen_active(), sw, NULL) == 1);
    assert(lv_display_is_invalidation_enabled(disp));
    for(int i = 0; i < 40 && ra_trans_active(); i++) {
        lv_tick_inc(8);
        lv_timer_handler();
    }
    assert(!ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_DONE && ra_trans_last()->frames >= 3 && !allocs);
    /* An RGB565 display takes the LVGL draw path (draw_frame, and the zoom
     * as a widening window): solid snapshots, sampled inside and outside. */
    {
        static uint16_t fb565[W * H];
        lv_display_t *d2 = lv_display_create(W, H);
        lv_display_set_color_format(d2, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(d2, fb565, NULL, sizeof fb565, LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_flush_cb(d2, flush565);
        lv_display_set_default(d2);
        lv_obj_t *scr = lv_display_get_screen_active(d2);
        {   /* a plain slide through draw_frame */
            reset_sw();
            assert(ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_BACK, scr, sw, NULL) == 1);
            for(unsigned i = 0; i < W * H; i++) { img[0][i] = 0x001f; img[1][i] = 0xf800; }
            lv_tick_inc(40);
            lv_timer_handler();
            lv_refr_now(d2);
            int d = ra_trans_offset();
            assert(d > 40 && d < H - 10);
            assert(fb565[(d + 5) * W + 100] == 0x001f);                     /* the reader moved down by d */
            uint16_t u = fb565[(d - 40) * W + 100];
            assert((u & 0x1f) == 0 && (u >> 11) > 0 && (u >> 11) < 31);      /* Settings under it, dimmed */
            ra_trans_abort();
            assert(!allocs);
        }
        for(int push = 0; push < 2; push++) {
            reset_sw();
            assert(ra_trans_zoom(push, &row, scr, sw, NULL) == 1);
            for(unsigned i = 0; i < W * H; i++) {
                img[0][i] = 0x001f;           /* before: blue */
                img[1][i] = 0xf800;           /* after: red */
            }
            int seen = 0;
            for(int i = 0; i < 40 && ra_trans_active(); i++) {
                lv_refr_now(d2);
                lv_area_t r;
                int e = RA_TR_W - ra_trans_offset();
                r.x1 = row.x1 - row.x1 * e / W;
                r.y1 = row.y1 - row.y1 * e / W;
                r.x2 = row.x2 + (W - 1 - row.x2) * e / W;
                r.y2 = row.y2 + (H - 1 - row.y2) * e / W;
                uint16_t top = push ? 0xf800 : 0x001f, under = push ? 0x001f : 0xf800;
                uint16_t in = fb565[((r.y1 + r.y2) / 2) * W + (r.x1 + r.x2) / 2];
                assert(in == top);
                if(r.y1 > 2) {
                    uint16_t out = fb565[1 * W + 1];
                    /* the under screen's hue, dimmed (never the top's) */
                    assert(push ? (out & 0xf800) == 0 && (out & 0x1f) > 0 : (out & 0x1f) == 0 && (out >> 11) > 0);
                    (void)under;
                    seen++;
                }
                lv_tick_inc(8);
                lv_timer_handler();
            }
            assert(!ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_DONE && !allocs && seen > 3);
            assert(ra_trans_last()->direct_parts == 0 && ra_trans_last()->blit_parts > 0);
        }
        lv_display_set_default(disp);
    }
    printf("Played slides and zoom passed: 6 slides + 3 zooms pixel-exact, Instant, lead before/after the switch, "
           "no memory, no change, nested, second tap, lead drop, delete, LVGL path (XRGB slide, RGB565 slide + zoom window)\n");
    return 0;
}
