/* Compare every direct surface pixel with a scalar reference, then hand
 * the display back to LVGL and verify a normal redraw. No SDL window. */
#include "ra_transition.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

enum { W = RA_TR_W, H = RA_TR_H };
static uint32_t fb[W * H];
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
    flushes++;
    lv_display_flush_ready(disp);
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
    assert(allocations == 3);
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
                int width = RA_TR_SHADOW_PX, f = width - (d - 1 - u);
                if(f > 0) {
                    int a = RA_TR_SHADOW_MAX_OPA * f * f / (width * width);
                    k = k * (255 - a) / 255;
                }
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

int main(void)
{
    lv_init();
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
    assert(ra_trans_release() == 1);
    ra_trans_unload();
    ra_trans_unload();
    assert(!allocations && !ra_trans_bytes_held());
    /* Only remove the LVGL objects here. On the device the resident
     * discards the entire app arena. */
    ra_trans_abort();
    ra_trans_set_env(NULL);
    lv_display_delete(disp);
    lv_deinit();
    puts("Direct slides passed 2229 positions, lead drop, abort, delete and LVGL fallback");
    return 0;
}
