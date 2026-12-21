/* ra_rotate.c — see ra_rotate.h. */
#include "ra_rotate.h"

static struct {
    lv_display_t *d;
    int angle;            /* shown now: 0, 90, 270 */
    uint32_t *panel;
    uint32_t *canvas;     /* aligned, inside raw */
    void *raw;
    ra_rotate_env_t env;
    ra_rotate_stats_t st;
} R;

lv_display_rotation_t ra_rotate_lv(int angle)
{
    /* LVGL's angle is the inverse of the point transform its indev applies. */
    return angle == 270 ? LV_DISPLAY_ROTATION_90 : angle == 90 ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_0;
}

void ra_rotate_copy(uint32_t *panel, const uint32_t *canvas, int x1, int y1, int x2, int y2, int angle)
{
    if(!panel || !canvas) return;
    if(x1 < 0) x1 = 0;
    if(y1 < 0) y1 = 0;
    if(x2 > RA_ROTATE_H_PX - 1) x2 = RA_ROTATE_H_PX - 1;
    if(y2 > RA_ROTATE_W - 1) y2 = RA_ROTATE_W - 1;
    if(x2 < x1 || y2 < y1) return;
    if(angle == 270) {
        /* logical (x, y) -> panel (y, 431 - x): panel row 431 - x, columns y1..y2 */
        for(int x = x2; x >= x1; --x) {
            uint32_t *d = panel + (RA_ROTATE_H_PX - 1 - x) * RA_ROTATE_W + y1;
            const uint32_t *s = canvas + y1 * RA_ROTATE_H_PX + x;
            for(int y = y1; y <= y2; ++y, s += RA_ROTATE_H_PX) *d++ = *s | 0xff000000u;
        }
        return;
    }
    /* 90: logical (x, y) -> panel (239 - y, x): panel row x, columns 239 - y2.. */
    for(int x = x1; x <= x2; ++x) {
        uint32_t *d = panel + x * RA_ROTATE_W + (RA_ROTATE_W - 1 - y2);
        const uint32_t *s = canvas + y2 * RA_ROTATE_H_PX + x;
        for(int y = y2; y >= y1; --y, s -= RA_ROTATE_H_PX) *d++ = *s | 0xff000000u;
    }
}

static uint32_t now_us(void) { return R.env.now_us ? R.env.now_us() : 0; }

/* LVGL owns RGB and can leave any value in X. The compositor needs
 * opaque alpha even on a narrow partial update. Fix whole blocks using
 * integer registers so a long sentence change can finish in one tick. */
static void opaque(uint32_t *p, int n)
{
#if defined(__arm__) && defined(__thumb2__)
    while(n >= 8) {
        __asm__ volatile("ldmia %0, {r2-r6,r8,r10,r12}\n\t"
                         "orr r2, r2, #0xff000000\n\t"
                         "orr r3, r3, #0xff000000\n\t"
                         "orr r4, r4, #0xff000000\n\t"
                         "orr r5, r5, #0xff000000\n\t"
                         "orr r6, r6, #0xff000000\n\t"
                         "orr r8, r8, #0xff000000\n\t"
                         "orr r10, r10, #0xff000000\n\t"
                         "orr r12, r12, #0xff000000\n\t"
                         "stmia %0!, {r2-r6,r8,r10,r12}"
                         : "+&r"(p) : : "r2","r3","r4","r5","r6","r8","r10","r12","memory");
        n -= 8;
    }
#endif
    while(n-- > 0) *p++ |= 0xff000000u;
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)px;
    if(R.angle && R.canvas) {
        uint32_t t0 = now_us();
        ra_rotate_copy(R.panel, R.canvas, a->x1, a->y1, a->x2, a->y2, R.angle);
        uint32_t us = now_us() - t0;
        R.st.flushes++;
        R.st.flush_px += (uint32_t)lv_area_get_size(a);
        R.st.flush_us += us;
        if(us > R.st.flush_us_max) R.st.flush_us_max = us;
    }
    else if(R.panel) {
        /* as hb_lv_surface: LVGL drew into the panel, set opaque alpha */
        int w = lv_area_get_width(a);
        uint32_t *row = R.panel + a->y1 * RA_ROTATE_W + a->x1;
        if(w == RA_ROTATE_W) opaque(row, w * lv_area_get_height(a));
        else for(int32_t y = a->y1; y <= a->y2; y++, row += RA_ROTATE_W) opaque(row, w);
    }
    lv_display_flush_ready(d);
}

int ra_rotate_attach(lv_display_t *d, uint32_t *panel, const ra_rotate_env_t *env)
{
    if(!d || !panel || !env || !env->alloc || !env->release ||
       lv_display_get_original_horizontal_resolution(d) != RA_ROTATE_W ||
       lv_display_get_original_vertical_resolution(d) != RA_ROTATE_H_PX) return 0;
    R.d = d;
    R.panel = panel;
    R.env = *env;
    R.angle = 0;
    R.canvas = NULL;
    R.raw = NULL;
    R.st = (ra_rotate_stats_t){0};
    R.st.attached = 1;
    lv_display_set_flush_cb(d, flush_cb);
    return 1;
}

static int take_canvas(void)
{
    if(R.canvas) return 1;
    uint32_t need = RA_ROTATE_CANVAS + RA_ROTATE_ALIGN;
    for(int tries = 0; tries < 2; tries++) {
        if(!R.env.largest || R.env.largest() >= need + RA_ROTATE_MARGIN) {
            R.raw = R.env.alloc(need);
            if(R.raw) break;
        }
        if(tries || !R.env.reclaim || !R.env.reclaim(need + RA_ROTATE_MARGIN)) return 0;
    }
    if(!R.raw) return 0;
    R.canvas = (uint32_t *)(((uintptr_t)R.raw + RA_ROTATE_ALIGN - 1) & ~(uintptr_t)(RA_ROTATE_ALIGN - 1));
    return 1;
}

static void drop_canvas(void)
{
    if(R.raw) R.env.release(R.raw);
    R.raw = NULL;
    R.canvas = NULL;
}

int ra_rotate_set(int angle)
{
    if(!R.d || (angle != 0 && angle != 90 && angle != 270)) return R.st.last_result = RA_ROTATE_BAD;
    if(angle == R.angle) return R.st.last_result = RA_ROTATE_OK;
    if(angle) {
        if(!take_canvas()) { R.st.refused++; return R.st.last_result = RA_ROTATE_NOMEM; }
        /* The whole screen is invalidated below: the first landscape frame
         * draws every canvas pixel before any flush copies one. */
        lv_display_set_buffers(R.d, R.canvas, NULL, RA_ROTATE_CANVAS, LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_rotation(R.d, ra_rotate_lv(angle));
    }
    else {
        lv_display_set_buffers(R.d, R.panel, NULL, RA_ROTATE_CANVAS, LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_rotation(R.d, LV_DISPLAY_ROTATION_0);
    }
    R.angle = angle;
    if(!angle) drop_canvas();               /* 90 <-> 270 keeps the canvas */
    lv_obj_invalidate(lv_screen_active());
    R.st.turns++;
    R.st.angle = angle;
    return R.st.last_result = RA_ROTATE_OK;
}

int ra_rotate_angle(void) { return R.angle; }

void ra_rotate_release(void)
{
    if(R.d && R.angle) ra_rotate_set(0);
    drop_canvas();
}

void ra_rotate_detach(void)
{
    ra_rotate_release();
    R.d = NULL;
    R.panel = NULL;
}

void ra_rotate_stats(ra_rotate_stats_t *out)
{
    if(!out) return;
    *out = R.st;
    out->angle = R.angle;
    out->attached = R.d != NULL;
}

uint32_t *ra_rotate_canvas(void) { return R.angle ? R.canvas : NULL; }
