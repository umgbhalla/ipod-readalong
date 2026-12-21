/* st_perm.c — the permutation sweep, see st_perm.h.
 *
 * Every state is drawn the way the nano draws it: LVGL in DIRECT mode into
 * one persistent framebuffer (app opts.direct), slides and scroll-by-copy
 * on that surface, a rotating flush in landscape. Two comparisons:
 *
 *   redraw : the framebuffer as the incremental frames left it, against a
 *            full clean redraw of the same object tree. Any difference is a
 *            missing invalidation: stale pixels, half-repainted panels,
 *            seams and stripes after a copy.
 *   rebuild: that clean redraw after a live switch (theme, accent, rotate)
 *            against the same screen built fresh in the switched settings
 *            (Mono only, kept from the first pass). Any difference is a
 *            colour or layout the live switch left behind.
 */
#define _POSIX_C_SOURCE 200809L
#include <time.h>
#include "st_perm.h"

#include "app.h"
#include "lvgl.h"
#include "ra_ui.h"
#include "ra_theme.h"
#include "ra_transition.h"
#include "ra_figure.h"
#include "ra_orient.h"
#include "src/display/lv_display_private.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    SC_LIBRARY, SC_READER, SC_MIDSCROLL, SC_SCROLLED, SC_DRAWER, SC_CONTENTS, SC_CONTENTS_SCROLLED,
    SC_SETTINGS, SC_SEARCH, SC_FIGURE, SC_TOAST, SC_TOAST_GONE, SC_BM_ADD, SC_BM_PROMPT, SC_BM_REMOVE,
    SC_ERROR, SC_ERROR_GONE, SC_COUNT
};
static const char *const sc_name[SC_COUNT] = {
    "library", "reader", "mid-scroll", "after-scroll", "drawer", "contents", "contents-scrolled",
    "settings", "search", "figure", "toast", "toast-gone", "bookmark-add", "bookmark-prompt", "bookmark-remove",
    "error-band", "error-gone"
};
enum { TR_ARRIVE, TR_THEME, TR_THEME_BACK, TR_ACCENT, TR_ACCENT_BACK, TR_ROTATE, TR_ROTATE_BACK, TR_LEAVE, TR_LEAVE_BACK,
       TR_COUNT };
static const char *const tr_name[TR_COUNT] = { "arrive", "theme", "theme-back", "accent", "accent-back", "rotate", "rotate-back",
                                               "theme+leave", "reader-back" };

#define TH_LIGHT 0
#define TH_DARK  1
#define TH_AUTO  2
#define DAY_HOUR   12
#define NIGHT_HOUR 22
static const char *const th_name[3] = { "light", "dark", "auto" };
static const char *const ac_name[RA_ACCENT_COUNT] = { "blue", "teal", "indigo" };

typedef struct { int theme, accent, font, land; } combo_t;

typedef struct {
    long px;          /* differing pixels */
    int rows;         /* rows with any difference */
    int line_rows;    /* rows where most of the width differs (a stripe) */
    int maxd;         /* largest channel difference */
    int x1, y1, x2, y2;
} diff_t;

typedef struct {
    int n, dirty, rb_n, rb_dirty;
    long max_px, rb_max_px;
    char worst[96], rb_worst[96];
} cell_t;

static const perm_opts_t *O;
static perm_result_t *R;
static app_t *g_app;
static lv_indev_t *g_ptr;
static lv_point_t g_pt;
static int g_down;
static uint32_t *g_a, *g_pa, *g_clean;
static cell_t g_cell[SC_COUNT][TR_COUNT];
static int g_shots;
#define SHOT_CAP 48
#define NPIX (RA_UI_W * RA_UI_H)

/* Kept clean redraws of every screen at rest, Light/Dark x accent x
 * orientation, Mono: the "built fresh" reference of the rebuild diff. */
static uint32_t *g_ref[2][RA_ACCENT_COUNT][2][SC_COUNT];
static uint8_t g_ref_land[2][RA_ACCENT_COUNT][2][SC_COUNT];   /* drawn in landscape */
static int g_ref_sc = -1;   /* compare against this screen's reference instead */

static void say(const char *fmt, ...)
{
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if(O->log) O->log(line);
}

/* ---- the device frame loop ------------------------------------------------ */

static void ptr_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = g_pt;
    data->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static ra_ui_t *ui(void) { return app_ui_mut(g_app); }

/* One device frame: the clock, input, LVGL, then after_frame. */
static int g_fn;
static void frame(int ms)
{
    if(ms > 0) {
        lv_tick_inc((uint32_t)ms);
        app_tick(g_app, (uint32_t)ms);
    }
    if(g_ptr) lv_indev_read(g_ptr);
    lv_timer_handler();
    app_frame_done(g_app);
    g_fn++;
}

static void settle(void)
{
    for(int i = 0; i < 600; i++) {
        frame(10);
        lv_display_t *d = lv_display_get_default();
        if(i >= 2 && !ra_trans_active() && !app_figure_loading(g_app) &&
           !(ui() && ra_ui_scroll_moving(ui())) && d && d->inv_p == 0) break;
    }
}

/* The scroll thumb shows for a while after a scroll, then fades: let it
 * go (whole 100 ms frames; nothing else moves at rest). */
static void thumb_wait(void)
{
    for(int t = 0; t < 1600; t += 100) frame(100);
}

/* x, y on the screen as it is drawn now; the touch panel reports physical
 * (portrait) points and LVGL turns them with the display. */
static void touch(int x, int y, int down, int ms)
{
    lv_display_rotation_t r = lv_display_get_rotation(lv_display_get_default());
    if(r == LV_DISPLAY_ROTATION_270) { g_pt.x = RA_UI_W - 1 - y; g_pt.y = x; }
    else if(r == LV_DISPLAY_ROTATION_90) { g_pt.x = y; g_pt.y = RA_UI_H - 1 - x; }
    else { g_pt.x = x; g_pt.y = y; }
    g_down = down;
    frame(ms);
}

/* Press, move in n frames 16 ms apart, optionally stay down. */
static void drag(int x0, int y0, int x1, int y1, int n, int hold_ms, int lift)
{
    touch(x0, y0, 1, 0);
    for(int i = 1; i <= n; i++) touch(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, 1, 16);
    for(int t = 0; t < hold_ms; t += 20) touch(x1, y1, 1, 20);
    if(lift) touch(x1, y1, 0, 16);
}

static void tap_obj(lv_obj_t *o)
{
    if(o == NULL) return;
    lv_obj_update_layout(o);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int x = (a.x1 + a.x2) / 2, y = (a.y1 + a.y2) / 2;
    touch(x, y, 1, 0);
    touch(x, y, 1, 30);
    touch(x, y, 0, 30);
}

/* ---- pixels ---------------------------------------------------------------- */

static void diff_imgs(const uint32_t *a, const uint32_t *b, int w, int h, diff_t *d)
{
    memset(d, 0, sizeof(*d));
    d->x1 = w;
    d->y1 = h;
    d->x2 = d->y2 = -1;
    for(int y = 0; y < h; y++) {
        int n = 0;
        for(int x = 0; x < w; x++) {
            uint32_t p = a[y * w + x] & 0xffffffu, q = b[y * w + x] & 0xffffffu;
            if(p == q) continue;
            n++;
            for(int s = 0; s < 24; s += 8) {
                int c = abs((int)((p >> s) & 0xff) - (int)((q >> s) & 0xff));
                if(c > d->maxd) d->maxd = c;
            }
            if(x < d->x1) d->x1 = x;
            if(x > d->x2) d->x2 = x;
            if(y < d->y1) d->y1 = y;
            if(y > d->y2) d->y2 = y;
        }
        if(n) d->rows++;
        if(n * 2 > w) d->line_rows++;
        d->px += n;
    }
}

static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static void write_bmp(const char *path, const uint32_t *px, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if(f == NULL) return;
    unsigned char hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    put32(hdr + 2, 54u + (uint32_t)(w * h * 4));
    put32(hdr + 10, 54u);
    put32(hdr + 14, 40u);
    put32(hdr + 18, (uint32_t)w);
    put32(hdr + 22, (uint32_t)(-h));
    hdr[26] = 1; hdr[28] = 32;
    put32(hdr + 34, (uint32_t)(w * h * 4));
    fwrite(hdr, 1, 54, f);
    for(int i = 0; i < w * h; i++) {
        uint32_t v = px[i] | 0xff000000u;
        fwrite(&v, 4, 1, f);
    }
    fclose(f);
}

/* device | clean | difference (red on a grey copy of clean), side by side. */
static void shot(const char *tag, const uint32_t *dev, const uint32_t *clean, int w, int h)
{
    if(O->evidence_dir == NULL || g_shots >= SHOT_CAP) return;
    int W3 = w * 3 + 8;
    uint32_t *o = malloc((size_t)W3 * h * 4);
    if(o == NULL) return;
    for(int i = 0; i < W3 * h; i++) o[i] = 0xff00ff;
    for(int y = 0; y < h; y++)
        for(int x = 0; x < w; x++) {
            uint32_t p = dev[y * w + x] & 0xffffffu, q = clean[y * w + x] & 0xffffffu;
            o[y * W3 + x] = p;
            o[y * W3 + w + 4 + x] = q;
            int l = (int)(((q >> 16) & 0xff) * 3 + ((q >> 8) & 0xff) * 6 + (q & 0xff)) / 10;
            l = 96 + l / 3;
            o[y * W3 + 2 * w + 8 + x] = p != q ? 0xff0000u : (uint32_t)(l << 16 | l << 8 | l);
        }
    char path[1600];
    snprintf(path, sizeof(path), "%s/perm_%02d_%s.bmp", O->evidence_dir, g_shots++, tag);
    write_bmp(path, o, W3, h);
    free(o);
    say("    evidence: %s", path);
}

static void combo_str(const combo_t *c, char *buf, size_t cap)
{
    snprintf(buf, cap, "%s/%s/%s/%s", th_name[c->theme], ac_name[c->accent], c->font ? "sans" : "mono",
             c->land ? "land" : "port");
}

/* The redraw diff of the state on screen now; leaves the clean redraw in
 * g_clean (w x h as the display is now). */
static double now_s(void);
static double g_t_measure, g_t_launch;
static int measure_(const combo_t *c, int sc, int tr, int *w_out, int *h_out, int *land_out);
static int measure(const combo_t *c, int sc, int tr, int *w_out, int *h_out, int *land_out)
{
    double t0 = now_s();
    int r = measure_(c, sc, tr, w_out, h_out, land_out);
    g_t_measure += now_s() - t0;
    return r;
}
static int measure_(const combo_t *c, int sc, int tr, int *w_out, int *h_out, int *land_out)
{
    int w = 0, h = 0;
    uint32_t *s = app_surface(g_app, &w, &h);
    if(s == NULL) return -1;
    int rotated = w > h;   /* landscape: the logical framebuffer turned */
    memcpy(g_a, s, (size_t)w * h * 4);
    lv_display_t *d = lv_display_get_default();
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(d);
    diff_t df, dp;
    diff_imgs(g_a, s, w, h, &df);
    memset(&dp, 0, sizeof(dp));
    memcpy(g_clean, s, (size_t)w * h * 4);
    *w_out = w;
    *h_out = h;
    *land_out = rotated;
    long px = df.px > dp.px ? df.px : dp.px;
    cell_t *cl = &g_cell[sc][tr];
    cl->n++;
    R->cases++;
    char cs[64];
    combo_str(c, cs, sizeof(cs));
    if(px > 0) {
        cl->dirty++;
        R->dirty++;
        if(px > R->worst_px) R->worst_px = px;
        if(px > cl->max_px) {
            cl->max_px = px;
            snprintf(cl->worst, sizeof(cl->worst), "%s", cs);
        }
        say("  DIFF redraw %-18s %-12s %-24s px=%ld rows=%d stripes=%d maxd=%d box=%d,%d..%d,%d panel=%ld", sc_name[sc],
            tr_name[tr], cs, px, df.rows, df.line_rows, df.maxd, df.x1, df.y1, df.x2, df.y2, dp.px);
        char tag[160];
        snprintf(tag, sizeof(tag), "redraw_%s_%s_%s%s%s%s", sc_name[sc], tr_name[tr], th_name[c->theme], ac_name[c->accent],
                 c->font ? "S" : "M", c->land ? "L" : "P");
        shot(tag, g_a, s, w, h);
    }
    return (int)(px > 0);
}

/* The rebuild diff: the clean redraw now against the fresh reference. */
static void rebuild(const combo_t *c, int sc, int tr, int th, int ac, int land, int w, int h, int is_land)
{
    if(c->font != 0 || th < 0 || th > 1) return;
    int rs = g_ref_sc >= 0 ? g_ref_sc : sc;
    const uint32_t *ref = g_ref[th][ac][land][rs];
    if(ref == NULL) return;
    if(g_ref_land[th][ac][land][rs] != is_land) return;
    diff_t df;
    diff_imgs(ref, g_clean, w, h, &df);
    cell_t *cl = &g_cell[sc][tr];
    cl->rb_n++;
    if(df.px == 0) return;
    cl->rb_dirty++;
    R->stale_style++;
    char cs[64];
    combo_str(c, cs, sizeof(cs));
    if(df.px > cl->rb_max_px) {
        cl->rb_max_px = df.px;
        snprintf(cl->rb_worst, sizeof(cl->rb_worst), "%s", cs);
    }
    say("  DIFF rebuild %-18s %-12s %-24s px=%ld rows=%d maxd=%d box=%d,%d..%d,%d (vs fresh %s/%s/%s)", sc_name[sc],
        tr_name[tr], cs, df.px, df.rows, df.maxd, df.x1, df.y1, df.x2, df.y2, th_name[th], ac_name[ac], land ? "land" : "port");
    char tag[160];
    snprintf(tag, sizeof(tag), "rebuild_%s_%s_%s%s%s", sc_name[sc], tr_name[tr], th_name[c->theme], ac_name[c->accent],
             c->land ? "L" : "P");
    shot(tag, g_clean, ref, w, h);
}

/* ---- the app --------------------------------------------------------------- */

static char g_books[1400], g_state[1400];

static app_t *launch(const combo_t *c)
{
    char cmd[3000];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", g_state, g_state);
    if(system(cmd) != 0) return NULL;
    ra_settings_t s;
    ra_settings_defaults(&s);
    s.theme = c->theme == TH_DARK ? RA_THEME_DARK : c->theme == TH_AUTO ? RA_THEME_AUTO : RA_THEME_LIGHT;
    s.accent = c->accent;
    s.font = c->font ? RA_FONT_INTER : RA_FONT_VIBES;
    s.orientation = c->land ? RA_ORIENT_LANDSCAPE : RA_ORIENT_PORTRAIT;
    s.hints = 0;
    char buf[256], path[1500];
    int n = ra_settings_write(&s, buf, (int)sizeof(buf));
    snprintf(path, sizeof(path), "%s/settings.cfg", g_state);
    FILE *f = fopen(path, "wb");
    if(f == NULL) return NULL;
    fwrite(buf, 1, (size_t)n, f);
    fclose(f);
    app_set_clock_hour(NULL, DAY_HOUR);
    ra_theme_set(RA_THEME_LIGHT);
    ra_theme_set_accent(RA_ACCENT_BLUE);
    app_opts_t ao;
    memset(&ao, 0, sizeof(ao));
    ao.library_dir = g_books;
    ao.state_dir = g_state;
    ao.fresh = 1;
    ao.headless = 1;
    ao.create_ui = 1;
    ao.quiet = 1;
    ao.theme = APP_THEME_FILE;
    ao.direct = 1;
    char err[512];
    err[0] = 0;
    app_t *a = app_create(&ao, err, sizeof(err));
    if(a == NULL) { say("  launch failed: %s", err); return NULL; }
    g_app = a;
    g_ptr = lv_indev_create();
    lv_indev_set_type(g_ptr, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(g_ptr, ptr_read);
    lv_indev_set_scroll_limit(g_ptr, 10);
    lv_timer_pause(lv_indev_get_read_timer(g_ptr));
    g_down = 0;
    settle();
    tap_obj(app_library_row(a, 0));    /* the book, as a user opens it */
    settle();
    if(ui() == NULL || app_library_in_library(a)) {
        app_open_library_book(a, 0);
        settle();
    }
    return a;
}

static void quit(void)
{
    if(g_ptr) lv_indev_delete(g_ptr);
    g_ptr = NULL;
    if(g_app) app_destroy(g_app);
    g_app = NULL;
    app_set_clock_hour(NULL, -1);
}

static int scr_w(void) { int w = RA_UI_W, h = RA_UI_H; app_surface(g_app, &w, &h); return w; }
static int scr_h(void) { int w = RA_UI_W, h = RA_UI_H; app_surface(g_app, &w, &h); return h; }

static lv_obj_t *chapter_list(void)
{
    lv_obj_t *b = ui() ? ra_ui_button(ui(), RA_UI_BTN_CHAPTER_BASE) : NULL;
    return b ? lv_obj_get_parent(b) : NULL;
}

static void add_bookmark(void)
{
    int s = ra_ui_first_visible(ui());
    for(int k = 0; k < 8 && s >= 0 && ra_ui_bookmark_count(ui()) == 0; k++, s++) ra_ui_on_hold_sentence(ui(), s);
    ra_ui_clear_notice(ui());
    settle();
}

/* From the reader at rest, the screen sc as a user reaches it. */
static int go(int sc)
{
    ra_ui_t *u = ui();
    if(u == NULL) return 0;
    int w = scr_w(), h = scr_h();
    switch(sc) {
        case SC_LIBRARY:
            drag(3, h / 2, w * 3 / 4, h / 2, 8, 0, 1);    /* the left-edge swipe */
            settle();
            if(!app_library_in_library(g_app)) { app_show_library(g_app); settle(); }
            return app_library_in_library(g_app);
        case SC_READER:
            return 1;
        case SC_MIDSCROLL:
            drag(w / 2, h * 2 / 3, w / 2, h * 2 / 3 - 90, 9, 60, 0);
            return 1;
        case SC_SCROLLED:
            drag(w / 2, h * 2 / 3, w / 2, h * 2 / 3 - 90, 9, 200, 1);
            settle();
            thumb_wait();   /* the scroll thumb's hold and fade */
            settle();
            return ra_ui_scroll_y(u) > 0;
        case SC_DRAWER:
            drag(w / 2, h - 3, w / 2, h - 140, 6, 0, 1);
            settle();
            if(!ra_ui_sheet_open(u)) { ra_ui_set_sheet_open(u, 1); settle(); }
            return ra_ui_sheet_open(u);
        case SC_CONTENTS:
        case SC_CONTENTS_SCROLLED:
            ra_ui_command(u, RA_UI_BTN_DRAWER_TOGGLE);
            settle();
            if(!ra_ui_drawer_open(u)) { ra_ui_set_drawer_open(u, 1); settle(); }
            if(sc == SC_CONTENTS_SCROLLED && chapter_list()) {
                drag(120, 380, 120, 300, 8, 200, 1);
                settle();
                thumb_wait();
                settle();
            }
            return ra_ui_drawer_open(u);
        case SC_SETTINGS:
            ra_ui_command(u, RA_UI_BTN_SETTINGS);
            settle();
            if(!ra_ui_settings_open(u)) { ra_ui_set_settings_open(u, 1); settle(); }
            return ra_ui_settings_open(u);
        case SC_SEARCH:
            ra_ui_open_search(u);
            settle();
            return ra_ui_search(u) != NULL;
        case SC_FIGURE: {
            ra_ui_set_drawer_open(u, 1);
            settle();
            lv_obj_t *r0 = ra_ui_button(u, RA_UI_BTN_FIGURE_ROW0);
            if(r0 == NULL) return 0;
            lv_obj_scroll_to_view(r0, LV_ANIM_OFF);
            settle();
            tap_obj(r0);
            settle();
            return app_figure(g_app) != NULL;
        }
        case SC_TOAST:
            ra_ui_set_notice(u, "Position saved");
            settle();
            return ra_ui_toast(u) != NULL;
        case SC_TOAST_GONE:
            ra_ui_set_notice(u, "Position saved");
            settle();
            for(int t = 0; t < 5000 && ra_ui_toast(u) != NULL; t += 20) frame(20);
            settle();
            return ra_ui_toast(u) == NULL;
        case SC_BM_ADD: {
            int s = ra_ui_first_visible(u);
            for(int k = 0; k < 8 && s >= 0 && ra_ui_bookmark_count(u) == 0; k++, s++) ra_ui_on_hold_sentence(u, s);
            settle();
            return ra_ui_bookmark_count(u) == 1;
        }
        case SC_BM_PROMPT: {
            add_bookmark();
            ra_ui_command(u, RA_UI_BTN_BOOKMARK_LIST);
            settle();

            if(!ra_ui_drawer_open(u)) { ra_ui_set_drawer_open(u, 2); settle(); }
            lv_obj_t *br = ra_ui_button(u, RA_UI_BTN_BOOKMARK_ROW0);
            if(br == NULL) return 0;
            lv_obj_scroll_to_view(br, LV_ANIM_OFF);
            settle();
            lv_obj_update_layout(br);
            lv_area_t a;
            lv_obj_get_coords(br, &a);
            int y = (a.y1 + a.y2) / 2;
            touch(120, y, 1, 0);
            for(int t = 0; t < RA_UI_LONG_PRESS_MS + 66; t += 33) touch(120, y, 1, 33);
            touch(120, y, 0, 33);
            settle();
            return ra_ui_bookmark_prompt(u) >= 0;
        }
        case SC_BM_REMOVE:
            add_bookmark();
            ra_ui_set_bookmarks(u, NULL, 0);
            ra_ui_refresh(u);
            settle();
            return ra_ui_bookmark_count(u) == 0;
        case SC_ERROR:
            ra_ui_set_error(u, "Audio file is missing", "Reading without narration");
            settle();
            return ra_ui_band(u) != NULL;
        case SC_ERROR_GONE:
            ra_ui_set_error(u, "Audio file is missing", "Reading without narration");
            settle();
            ra_ui_set_error(u, NULL, NULL);
            settle();
            return ra_ui_band(u) == NULL;
        default:
            return 0;
    }
}

/* Back to the reader at rest, at the top, nothing open: first the way a
 * user leaves (the played slides included), then whatever is left. */
static void leave(int sc)
{
    if(g_down) { g_down = 0; for(int t = 0; t < 200; t += 20) frame(20); g_down = 0; frame(16); }
    settle();
    ra_ui_t *u = ui();
    int w = scr_w(), h = scr_h();
    if(u == NULL) return;
    if(app_figure(g_app) || ra_ui_search(u)) {
        drag(3, h / 2, w * 3 / 4, h / 2, 8, 0, 1);    /* the left-edge swipe */
        settle();
    }
    if(ra_ui_settings_open(u)) { ra_ui_command(u, RA_UI_BTN_SETTINGS_DONE); settle(); }
    if(ra_ui_drawer_open(u)) { ra_ui_command(u, RA_UI_BTN_DRAWER_DONE); settle(); }
    if(ra_ui_sheet_open(u)) { drag(w / 2, RA_UI_SHEET_Y + 8, w / 2, h - 8, 8, 0, 1); settle(); }
    (void)sc;
}

static void back(int sc)
{
    if(g_down) { g_down = 0; for(int t = 0; t < 200; t += 20) frame(20); g_down = 0; frame(16); }
    settle();
    leave(sc);
    if(app_library_in_library(g_app)) {
        tap_obj(app_library_row(g_app, 0));
        settle();
        if(app_library_in_library(g_app)) { app_open_library_book(g_app, 0); settle(); }
    }
    if(app_figure(g_app)) { app_close_figure(g_app); settle(); }
    ra_ui_t *u = ui();
    if(u == NULL) return;
    if(ra_ui_search(u)) ra_ui_close_search(u);
    if(ra_ui_settings_open(u)) ra_ui_set_settings_open(u, 0);
    lv_obj_t *cl = chapter_list();
    if(cl) lv_obj_scroll_to_y(cl, 0, LV_ANIM_OFF);
    if(ra_ui_drawer_open(u)) ra_ui_set_drawer_open(u, 0);
    if(ra_ui_sheet_open(u)) ra_ui_set_sheet_open(u, 0);
    ra_ui_set_error(u, NULL, NULL);
    ra_ui_clear_notice(u);
    if(ra_ui_bookmark_count(u)) { ra_ui_set_bookmarks(u, NULL, 0); ra_ui_refresh(u); }
    settle();
    int32_t was = ra_ui_scroll_y(u);
    ra_ui_scroll_to(u, 0);
    settle();
    if(was != 0 || sc == SC_MIDSCROLL || sc == SC_SCROLLED || sc == SC_CONTENTS_SCROLLED) {
        thumb_wait();
        settle();
    }
}

/* Theme, live: Auto crosses 20:00 (or back) by the clock, the others choose. */
static void switch_theme(const combo_t *c, int flipped)
{
    if(c->theme == TH_AUTO) app_set_clock_hour(g_app, flipped ? NIGHT_HOUR : DAY_HOUR);
    else app_choose_setting(g_app, RA_UI_SET_THEME, (c->theme == TH_DARK) != flipped ? RA_THEME_DARK : RA_THEME_LIGHT);
    settle();
}

/* Auto waits for a screen it can restyle in place (not over Search or a
 * figure, not under a finger). */
static int auto_waits(int sc)
{
    return sc == SC_SEARCH || sc == SC_FIGURE || sc == SC_MIDSCROLL;
}

static int combo_theme_shown(const combo_t *c, int flipped)
{
    int base = c->theme == TH_DARK ? 1 : 0;   /* auto at noon: light */
    return flipped ? !base : base;
}

/* One screen of one combination: arrive, then each live switch and back. */
static void run_screen(const combo_t *c, int sc, int refs_only)
{
    if(!go(sc)) {
        char cs[64];
        combo_str(c, cs, sizeof(cs));
        say("  SETUP %s did not reach %s", cs, sc_name[sc]);
        R->setup_fail++;
        back(sc);
        return;
    }
    int w, h, land;
    int th0 = combo_theme_shown(c, 0);
    int settings_differs = (sc == SC_SETTINGS && c->theme == TH_AUTO);   /* "Auto" is selected there */
    measure(c, sc, TR_ARRIVE, &w, &h, &land);
    if(refs_only) {
        if(c->font == 0 && c->theme != TH_AUTO) {
            uint32_t **slot = &g_ref[th0][c->accent][c->land][sc];
            if(*slot == NULL) *slot = malloc((size_t)NPIX * 4);
            if(*slot) memcpy(*slot, g_clean, (size_t)w * h * 4);
            g_ref_land[th0][c->accent][c->land][sc] = (uint8_t)land;
        }
        back(sc);
        return;
    }
    if(!settings_differs) rebuild(c, sc, TR_ARRIVE, th0, c->accent, c->land, w, h, land);

    /* Over Search and a figure the Theme control is out of reach: only Auto's
     * clock can cross there, and it waits (auto_waits). */
    int reach = c->theme == TH_AUTO || (sc != SC_SEARCH && sc != SC_FIGURE);
    int waits = c->theme == TH_AUTO && auto_waits(sc);
    if(reach) {
        switch_theme(c, 1);
        measure(c, sc, TR_THEME, &w, &h, &land);
        if(!settings_differs) rebuild(c, sc, TR_THEME, waits ? th0 : !th0, c->accent, c->land, w, h, land);
        switch_theme(c, 0);
        measure(c, sc, TR_THEME_BACK, &w, &h, &land);
        if(!settings_differs) rebuild(c, sc, TR_THEME_BACK, th0, c->accent, c->land, w, h, land);
    }

    int ac1 = (c->accent + 1) % RA_ACCENT_COUNT;
    app_choose_setting(g_app, RA_UI_SET_ACCENT, ac1);
    settle();
    measure(c, sc, TR_ACCENT, &w, &h, &land);
    if(!settings_differs) rebuild(c, sc, TR_ACCENT, th0, ac1, c->land, w, h, land);
    app_choose_setting(g_app, RA_UI_SET_ACCENT, c->accent);
    settle();
    measure(c, sc, TR_ACCENT_BACK, &w, &h, &land);
    if(!settings_differs) rebuild(c, sc, TR_ACCENT_BACK, th0, c->accent, c->land, w, h, land);

    if(sc != SC_MIDSCROLL) {   /* the layout waits for the finger to lift */
        app_choose_setting(g_app, RA_UI_SET_ORIENT, c->land ? RA_ORIENT_PORTRAIT : RA_ORIENT_LANDSCAPE);
        settle();
        measure(c, sc, TR_ROTATE, &w, &h, &land);
        /* A turn keeps the first sentence in view, not the pixel offset: a
         * scrolled page (or the page under the drawer) is laid out from a
         * different anchor than one scrolled fresh in the other layout. */
        if(!settings_differs && sc != SC_SCROLLED && sc != SC_DRAWER)
            rebuild(c, sc, TR_ROTATE, th0, c->accent, !c->land, w, h, land);
        app_choose_setting(g_app, RA_UI_SET_ORIENT, c->land ? RA_ORIENT_LANDSCAPE : RA_ORIENT_PORTRAIT);
        settle();
        measure(c, sc, TR_ROTATE_BACK, &w, &h, &land);
        if(!settings_differs) rebuild(c, sc, TR_ROTATE_BACK, th0, c->accent, c->land, w, h, land);
    }

    /* Switch here, then leave the way a user does: whatever restyle waited
     * (the reader under Settings, Auto over Search) lands now. */
    switch_theme(c, 1);
    back(sc);
    g_ref_sc = SC_READER;   /* the reader at rest, built fresh */
    measure(c, sc, TR_LEAVE, &w, &h, &land);
    rebuild(c, sc, TR_LEAVE, !th0, c->accent, c->land, w, h, land);
    switch_theme(c, 0);
    measure(c, sc, TR_LEAVE_BACK, &w, &h, &land);
    rebuild(c, sc, TR_LEAVE_BACK, th0, c->accent, c->land, w, h, land);
    g_ref_sc = -1;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
static double g_sc_time[SC_COUNT];

static void run_combo(const combo_t *c, int refs_only)
{
    double tl = now_s();
    app_t *ok = launch(c);
    g_t_launch += now_s() - tl;
    if(ok == NULL) { R->setup_fail++; return; }
    for(int sc = 0; sc < SC_COUNT; sc++) {
        double t0 = now_s();
        run_screen(c, sc, refs_only);
        g_sc_time[sc] += now_s() - t0;
    }
    quit();
}

int perm_sweep(const perm_opts_t *o, perm_result_t *r)
{
    O = o;
    R = r;
    memset(r, 0, sizeof(*r));
    memset(g_cell, 0, sizeof(g_cell));
    memset(g_ref, 0, sizeof(g_ref));
    g_shots = 0;
    char root[1300], cmd[3200];
    snprintf(root, sizeof(root), "%s/perm", o->sandbox);
    snprintf(g_books, sizeof(g_books), "%s/books", root);
    snprintf(g_state, sizeof(g_state), "%s/state", root);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s' && cp -RL '%s' '%s/'", root, g_books, o->figures_package_dir,
             g_books);
    if(system(cmd) != 0) { r->setup_fail++; return 1; }
    g_a = malloc((size_t)NPIX * 4);
    g_pa = malloc((size_t)NPIX * 4);
    g_clean = malloc((size_t)NPIX * 4);
    if(!g_a || !g_pa || !g_clean) { r->setup_fail++; return 1; }

    /* Pass 1: the fresh references (Light/Dark, every accent, Mono). */
    for(int th = 0; th < 2; th++)
        for(int ac = 0; ac < RA_ACCENT_COUNT; ac++)
            for(int land = 0; land < 2; land++) {
                if(!o->full && ac == RA_ACCENT_TEAL && land) continue;
                combo_t c = { th, ac, 0, land };
                run_combo(&c, 1);
            }
    r->cases = r->dirty = 0;
    memset(g_cell, 0, sizeof(g_cell));
    /* Pass 2: every combination, every screen, every live switch. */
    for(int th = 0; th < 3; th++)
        for(int ac = 0; ac < RA_ACCENT_COUNT; ac++)
            for(int font = 0; font < 2; font++)
                for(int land = 0; land < 2; land++) {
                    if(!o->full && (font != (ac == RA_ACCENT_INDIGO) || (ac == RA_ACCENT_TEAL && land))) continue;
                    combo_t c = { th, ac, font, land };
                    run_combo(&c, 0);
                }

    say("  %-18s %-12s %6s %6s %8s  %-24s %6s %6s %8s  %s", "screen", "transition", "cases", "stale", "max px",
        "worst (redraw)", "fresh", "wrong", "max px", "worst (rebuild)");
    for(int sc = 0; sc < SC_COUNT; sc++)
        for(int tr = 0; tr < TR_COUNT; tr++) {
            cell_t *cl = &g_cell[sc][tr];
            if(cl->n == 0) continue;
            say("  %-18s %-12s %6d %6d %8ld  %-24s %6d %6d %8ld  %s", sc_name[sc], tr_name[tr], cl->n, cl->dirty,
                cl->max_px, cl->dirty ? cl->worst : "-", cl->rb_n, cl->rb_dirty, cl->rb_max_px,
                cl->rb_dirty ? cl->rb_worst : "-");
        }
    if(getenv("RA_PERM_DEBUG"))
        for(int sc = 0; sc < SC_COUNT; sc++) say("  time %-18s %.2f s", sc_name[sc], g_sc_time[sc]);
    if(getenv("RA_PERM_DEBUG")) say("  frames %ld, measure %.2f s, launch %.2f s", (long)g_fn, g_t_measure, g_t_launch);
    for(int th = 0; th < 2; th++)
        for(int ac = 0; ac < RA_ACCENT_COUNT; ac++)
            for(int land = 0; land < 2; land++)
                for(int sc = 0; sc < SC_COUNT; sc++) free(g_ref[th][ac][land][sc]);
    memset(g_ref, 0, sizeof(g_ref));
    free(g_a);
    free(g_pa);
    free(g_clean);
    g_a = g_pa = g_clean = NULL;
    return r->dirty || r->stale_style || r->setup_fail;
}
