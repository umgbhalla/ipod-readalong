/* F13 on any SDK: the app's accelerometer vote (ra_orient_sense, the A2
 * rule) and the app-owned rotation (ra_rotate) on a DIRECT XRGB8888
 * display shaped like the device's: the panel is the display's buffer in
 * portrait, a heap canvas in landscape, copied turned onto the panel; LVGL
 * maps a panel touch back to the logical point; a short heap refuses the
 * turn and changes nothing; the way back frees the canvas. */
#include "ra_orient.h"
#include "ra_rotate.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 240, H = 432 };
static uint32_t panel[W * H];
static uint32_t largest = 4u << 20, live;
static int allocs, frees;
static void *alloc_(uint32_t n) { allocs++; live = n; return malloc(n); }
static void free_(void *p) { frees++; live = 0; free(p); }
static uint32_t largest_(void) { return largest; }

#define G(v) ((int32_t)((v) * 65536.0))

static uint32_t feed(ra_orient_sense_t *s, double x, double y, double z, uint32_t *t, uint32_t ms, uint32_t step)
{
    int32_t a[3] = { G(x), G(y), G(z) };
    uint32_t angle = 0;
    for(uint32_t e = 0; e < ms; e += step) { *t += step * 1000u; angle = (uint32_t)ra_orient_sense(s, a, *t); }
    return angle;
}

static void test_sense(void)
{
    ra_orient_sense_t s;
    memset(&s, 0, sizeof s);
    uint32_t t = 5000000u;
    assert(feed(&s, 0, -1.0, 0, &t, 300, 10) == 0);            /* upright */
    assert(feed(&s, -0.9, 0.1, 0.3, &t, 150, 10) == 0);        /* -X, not yet 200 ms */
    assert(feed(&s, -0.9, 0.1, 0.3, &t, 80, 10) == 270 && s.changed);  /* Home on the left */
    s.changed = 0;
    assert(feed(&s, 0.05, 0.05, 1.0, &t, 1000, 10) == 270 && !s.changed);   /* flat keeps it */
    assert(feed(&s, 0.5, 0.45, 0.6, &t, 1000, 10) == 270);    /* diagonal keeps it */
    assert(feed(&s, 2.0, 0, 0, &t, 1000, 10) == 270);         /* over 1.25 g: no vote */
    assert(feed(&s, 0.8, 0.2, 0.5, &t, 250, 10) == 90);       /* +X: Home on the right */
    /* a gap over 150 ms restarts the 200 ms */
    feed(&s, 0, 0.9, 0, &t, 120, 10);
    t += 200000u;
    assert(feed(&s, 0, 0.9, 0, &t, 150, 10) == 90);
    assert(feed(&s, 0, 0.9, 0, &t, 60, 10) == 0);
    assert(ra_orient_mg(G(0.5)) == 500 && ra_orient_mg(G(-1.0)) == -1000);
    int32_t r[3] = { G(0.5), G(-0.25), G(1) };
    assert(ra_orient_trace_b(r) == ((uint32_t)500 << 16 | (uint32_t)(uint16_t)-250));
    assert(ra_orient_trace_b(NULL) == 0x80008000u);
    assert(ra_orient_trace_a(RA_ORIENT_EV_APPLY, RA_ORIENT_LANDSCAPE, RA_LAYOUT_PORTRAIT, 270 | RA_ROTATE_NOMEM << 12) ==
           0x04202000u + 270u);
}

/* The Home-left sign of x, learned while Landscape is locked: both signs,
 * and unlearned (the default: x < 0 is Home on the left). */
static uint32_t learn(ra_orient_sense_t *s, double x, double y, double z, uint32_t *t, uint32_t ms)
{
    int32_t a[3] = { G(x), G(y), G(z) };
    uint32_t n = 0;
    for(uint32_t e = 0; e < ms; e += 10) { *t += 10000u; n += (uint32_t)ra_orient_learn(s, a, *t); }
    return n;
}

static void test_learn(void)
{
    ra_orient_t o;
    ra_orient_init(&o, RA_ORIENT_AUTO, -1);
    assert(!ra_orient_learning(&o, RA_LAYOUT_LANDSCAPE));
    ra_orient_init(&o, RA_ORIENT_LANDSCAPE, -1);
    assert(ra_orient_learning(&o, RA_LAYOUT_LANDSCAPE) && !ra_orient_learning(&o, RA_LAYOUT_PORTRAIT));
    for(int sign = -1; sign <= 1; sign += 2) {
        ra_orient_sense_t s;
        memset(&s, 0, sizeof s);
        uint32_t t = 0xffff0000u;                                    /* across the clock's wrap */
        assert(learn(&s, sign * 0.55, 0, 0.8, &t, 3000) == 0);       /* tilted: under 0.6 g */
        assert(learn(&s, sign * 0.7, 0.6, 0.2, &t, 3000) == 0);      /* diagonal */
        assert(learn(&s, sign * 0.9, 0.1, 0.3, &t, 900) == 0);       /* not steady for 1 s yet */
        assert(learn(&s, 0, 1, 0, &t, 50) == 0);
        assert(learn(&s, sign * 0.9, 0.1, 0.3, &t, 1100) == 1 && s.home_x == sign);
        assert(learn(&s, sign * 0.9, 0.1, 0.3, &t, 3000) == 0);      /* once */
        assert(feed(&s, 0, 1, 0, &t, 300, 10) == 0);
        assert(feed(&s, sign * 0.9, 0.1, 0.3, &t, 300, 10) == 270);  /* Auto: Home on the left */
        assert(feed(&s, sign * -0.9, 0.1, 0.3, &t, 300, 10) == 90);
        assert(learn(&s, sign * -0.9, 0, 0.3, &t, 4000) == 0 && s.home_x == sign);   /* a passing pose */
        assert(learn(&s, sign * -0.9, 0, 0.3, &t, 1200) == 1 && s.home_x == -sign);
    }
}

static void test_copy(void)
{
    static uint32_t canvas[H * W];
    for(int i = 0; i < H * W; i++) canvas[i] = (uint32_t)i * 2654435761u & 0xffffffu;
    for(int angle = 90; angle <= 270; angle += 180) {
        memset(panel, 0, sizeof panel);
        ra_rotate_copy(panel, canvas, 0, 0, H - 1, W - 1, angle);
        for(int y = 0; y < W; y++)
            for(int x = 0; x < H; x++) {
                int px = angle == 270 ? y : W - 1 - y, py = angle == 270 ? H - 1 - x : x;
                assert(panel[py * W + px] == (canvas[y * H + x] | 0xff000000u));
            }
        /* one pixel touches one pixel */
        memset(panel, 0, sizeof panel);
        ra_rotate_copy(panel, canvas, 17, 33, 17, 33, angle);
        int n = 0;
        for(int i = 0; i < W * H; i++) n += panel[i] != 0;
        assert(n == 1);
    }
}

static lv_point_t pressed_at;
static void tap_cb(lv_event_t *e) { lv_indev_get_point(lv_indev_active(), &pressed_at); (void)e; }
static lv_point_t touch;
static int touch_down;
static void read_cb(lv_indev_t *i, lv_indev_data_t *d)
{
    (void)i;
    d->point = touch;
    d->state = touch_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
static uint32_t tick;
static uint32_t tick_cb(void) { return tick; }

static void test_display(void)
{
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(d, panel, NULL, sizeof panel, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_user_data(d, panel);
    ra_rotate_env_t env = { alloc_, free_, largest_, NULL, NULL };
    assert(ra_rotate_attach(d, panel, &env));
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, read_cb);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x102030), 0);
    lv_obj_t *box = lv_obj_create(scr);
    lv_obj_remove_style_all(box);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(0xff0000), 0);
    lv_obj_set_pos(box, 10, 20);                 /* logical, the corner the user reads first */
    lv_obj_set_size(box, 40, 30);
    lv_obj_add_event_cb(box, tap_cb, LV_EVENT_PRESSED, NULL);
    lv_refr_now(d);
    assert((panel[25 * W + 15] & 0xffffff) == 0xff0000);

    /* a short heap: refused, nothing changed, nothing allocated */
    largest = RA_ROTATE_CANVAS;
    assert(ra_rotate_set(270) == RA_ROTATE_NOMEM && ra_rotate_angle() == 0 && allocs == 0);
    assert(lv_display_get_horizontal_resolution(d) == W);
    largest = 4u << 20;

    assert(ra_rotate_set(270) == RA_ROTATE_OK && allocs == 1);
    assert(lv_display_get_horizontal_resolution(d) == H && lv_display_get_vertical_resolution(d) == W);
    lv_obj_set_size(box, 40, 30);
    lv_refr_now(d);
    /* logical (x, y) at 270 is panel (y, 431 - x): Home on the left */
    for(int y = 0; y < W; y++)
        for(int x = 0; x < H; x++) {
            int in_box = x >= 10 && x < 50 && y >= 20 && y < 50;
            uint32_t c = panel[(H - 1 - x) * W + y] & 0xffffff;
            assert(in_box ? c == 0xff0000 : c == 0x102030);
        }
    /* a touch on the panel reaches the logical point */
    touch.x = 25; touch.y = H - 1 - 30;          /* logical (30, 25) */
    touch_down = 1;
    tick += 50; lv_timer_handler();
    tick += 50; lv_indev_read(in);
    touch_down = 0;
    tick += 50; lv_indev_read(in);
    assert(pressed_at.x == 30 && pressed_at.y == 25);

    /* only a changed area is copied: move the box, the rest of the panel stays */
    static uint32_t before[W * H];
    memcpy(before, panel, sizeof panel);
    lv_obj_set_pos(box, 200, 100);
    lv_refr_now(d);
    ra_rotate_stats_t st;
    ra_rotate_stats(&st);
    assert(st.flushes >= 2 && st.angle == 270);
    assert((panel[(H - 1 - 210) * W + 110] & 0xffffff) == 0xff0000);
    assert(panel[(H - 1 - 400) * W + 200] == before[(H - 1 - 400) * W + 200]);

    /* back: the canvas is freed and the panel is LVGL's buffer again */
    assert(ra_rotate_set(0) == RA_ROTATE_OK && frees == 1 && live == 0);
    lv_obj_set_pos(box, 10, 20);
    lv_refr_now(d);
    assert(lv_display_get_horizontal_resolution(d) == W);
    assert((panel[25 * W + 15] & 0xffffff) == 0xff0000);
    assert(ra_rotate_set(45) == RA_ROTATE_BAD);
    /* release at unload from landscape frees it too */
    assert(ra_rotate_set(270) == RA_ROTATE_OK && allocs == 2);
    ra_rotate_release();
    assert(frees == 2 && ra_rotate_angle() == 0);
    ra_rotate_detach();
    lv_display_delete(d);
}

int main(void)
{
    test_sense();
    test_learn();
    test_copy();
    test_display();
    printf("test-rotate: sensor vote, turned copy, touch, refusal and release OK\n");
    return 0;
}
