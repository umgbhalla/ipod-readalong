/* ra_widgets.c — shared chrome components, see ra_widgets.h. */
#include "ra_widgets.h"
#include "ra_layout.h"
#include "ra_comp.h"
#include "ra_depth.h"
#include "src/misc/lv_text_private.h"   /* the line breaks lv_label uses */
#include "src/misc/lv_event_private.h"  /* an event dsc's filter (ra_w_well_shape) */

#define HEX(c) lv_color_hex(c)
#define PAL (ra_theme())

static void (*yield_cb)(void);

void ra_w_set_yield(void (*callback)(void))
{
    yield_cb = callback;
}

void ra_w_yield(void)
{
    if(yield_cb) yield_cb();
}

/* Split long input and software drawing passes. No timer or idle work.
 * Many buttons draw in one batch, so limit handoffs by elapsed time. */
static void checkpoint(void)
{
    static uint32_t last;
    uint32_t now = lv_tick_get();
    if(now - last < 8) return;
    last = now;
    ra_w_yield();
}

static void before_draw(lv_event_t *e)
{
    (void)e;
    checkpoint();
}

static void plain(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE);
}

lv_obj_t *ra_w_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg, lv_opa_t opa)
{
    lv_obj_t *o = lv_obj_create(parent);
    plain(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, HEX(bg), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    return o;
}

lv_obj_t *ra_w_label(lv_obj_t *parent, int x, int y, int w, int h, const char *text,
                     const lv_font_t *font, uint32_t color, lv_label_long_mode_t mode,
                     lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, HEX(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, mode);
    lv_label_set_text(l, text ? text : "");
    return l;
}

lv_obj_t *ra_w_icon(lv_obj_t *parent, int x, int y, int icon, int px, uint32_t color)
{
    lv_obj_t *im = lv_image_create(parent);
    plain(im);
    lv_obj_remove_flag(im, LV_OBJ_FLAG_CLICKABLE);
    const lv_image_dsc_t *d = ra_icon(icon, px);
    if(d) lv_image_set_src(im, d);
    lv_obj_set_pos(im, x, y);
    lv_obj_set_size(im, px, px);
    lv_obj_set_style_image_recolor(im, HEX(color), 0);
    lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
    return im;
}

int ra_w_icon_set(lv_obj_t *img, int icon, int px)
{
    if(img == NULL) return 0;
    const lv_image_dsc_t *d = ra_icon(icon, px);
    if(d == NULL || lv_image_get_src(img) == (const void *)d) return 0;
    lv_image_set_src(img, d);
    return 1;
}

lv_obj_t *ra_w_button(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *b = lv_button_create(parent);
    plain(b);
    lv_obj_add_event_cb(b, before_draw, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    return b;
}

#define MIRRORED (LV_STATE_PRESSED | LV_STATE_CHECKED | RA_W_STATE_HELD | RA_W_STATE_DOWN)

static void mirror(lv_obj_t *obj, lv_state_t st)
{
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(obj, (int32_t)i);
        if(lv_obj_has_flag(c, LV_OBJ_FLAG_CLICKABLE)) continue;   /* its own control */
        lv_state_t cur = lv_obj_get_state(c) & MIRRORED;
        if(cur != st) {
            lv_state_t add = st & (lv_state_t)~cur, rem = cur & (lv_state_t)~st;
            if(add) lv_obj_add_state(c, add);
            if(rem) lv_obj_remove_state(c, rem);
        }
        mirror(c, st);
    }
}

static void state_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    if(b != lv_event_get_target(e)) return;
    checkpoint();
    mirror(b, lv_obj_get_state(b) & MIRRORED);
    checkpoint();
}

void ra_w_follow_state(lv_obj_t *btn)
{
    if(btn) lv_obj_add_event_cb(btn, state_cb, LV_EVENT_STATE_CHANGED, NULL);
}

/* ---- Press feedback (depth-system.md section 5) ----------------------------
 * A pressed control sinks: a well (L-1) inset 4 px is drawn under its
 * content and the content moves 1 px down. The look (RA_W_STATE_DOWN) waits
 * RA_W_PRESS_DELAY_MS with the finger still, so a scroll that starts on a
 * control never flashes it (UIScrollView delaysContentTouches); a release
 * still on the control shows it RA_W_HOLD_OVER_MS more (RA_W_STATE_HELD), so
 * a quick tap is seen too. A press that turns into a drag (10 px) or that
 * LVGL hands to a scroll loses it at once. One press at a time (one
 * finger); one hold-over timer for the whole app, one-shot. */
static lv_obj_t *s_held;
static lv_timer_t *s_held_timer;
static lv_obj_t *s_armed;           /* the control the finger is on */
static lv_point_t s_press_pt;
static uint32_t s_press_t0, s_shown_ms;
static int s_shown, s_travel;
static ra_w_press_stats_t s_stats;
static void (*s_trace)(const char *tag, uint32_t a, uint32_t b);

#define LOOK (RA_W_STATE_DOWN | RA_W_STATE_HELD)

int ra_w_sunk(const lv_obj_t *o)
{
    return o != NULL && (lv_obj_get_state(o) & LOOK) != 0;
}

int ra_w_press_settled(uint32_t t0, int moved)
{
    return moved < RA_W_STILL_PX && lv_tick_elaps(t0) >= RA_W_PRESS_DELAY_MS;
}

const ra_w_press_stats_t *ra_w_press_stats(void) { return &s_stats; }
void ra_w_press_stats_reset(void) { lv_memset(&s_stats, 0, sizeof(s_stats)); }
void ra_w_set_trace(void (*trace)(const char *tag, uint32_t a, uint32_t b)) { s_trace = trace; }

enum { END_TAP = 1, END_DRAG = 2, END_LOST = 3 };

/* The press on o is over: count it, trace it once. */
static void press_end(lv_obj_t *o, int how)
{
    if(o == NULL || s_armed != o) return;
    s_armed = NULL;
    s_stats.presses++;
    if(how == END_TAP) {
        s_stats.taps++;
        if(!s_shown) s_stats.taps_quick++;
    }
    else if(how == END_DRAG) {
        s_stats.drags++;
        if(s_shown) s_stats.flashes++;
    }
    else s_stats.lost++;
    if(s_trace) {
        uint32_t ms = lv_tick_elaps(s_press_t0);
        uint32_t travel = s_travel > 0xffff ? 0xffff : (uint32_t)s_travel;
        s_trace("RAPRESS", (uint32_t)how | ((uint32_t)(s_shown ? 1 : 0) << 8) | (travel << 16),
                (s_shown ? (s_shown_ms > 0xffff ? 0xffff : s_shown_ms) : 0xffffu) | ((ms > 0xffff ? 0xffff : ms) << 16));
    }
}

void ra_w_clear_held(void)
{
    lv_obj_t *o = s_held;
    s_held = NULL;
    if(s_held_timer) lv_timer_pause(s_held_timer);
    if(o) lv_obj_remove_state(o, RA_W_STATE_HELD);
}

static void held_timer_cb(lv_timer_t *t)
{
    (void)t;
    ra_w_clear_held();
}

static void hold_over(lv_obj_t *o)
{
    ra_w_clear_held();
    if(s_held_timer == NULL) {
        s_held_timer = lv_timer_create(held_timer_cb, RA_W_HOLD_OVER_MS, NULL);
        if(s_held_timer == NULL) return;
    }
    s_held = o;
    lv_obj_add_state(o, RA_W_STATE_HELD);
    lv_timer_set_period(s_held_timer, RA_W_HOLD_OVER_MS);
    lv_timer_reset(s_held_timer);
    lv_timer_resume(s_held_timer);
}

/* The well of a pressable control: inset 4 px, r_l when small, else r_m. */
static int well_of(lv_obj_t *o, lv_area_t *a, int *r)
{
    lv_obj_get_coords(o, a);
    a->x1 += 4; a->y1 += 4; a->x2 -= 4; a->y2 -= 4;
    int w = lv_area_get_width(a), h = lv_area_get_height(a);
    if(w <= 0 || h <= 0) return 0;
    *r = (w <= 64 && h <= 64) ? RA_R_L : RA_R_M;
    return 1;
}

static void press_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_event_code_t code = lv_event_get_code(e);
    if(code != LV_EVENT_DRAW_MAIN_BEGIN && lv_event_get_target(e) != o) return;   /* a bubbled child's */
    lv_indev_t *indev = lv_indev_active();
    if(code == LV_EVENT_PRESSED) {
        if(s_held && s_held != o) ra_w_clear_held();
        if(s_armed && s_armed != o) {
            lv_obj_t *was = s_armed;
            press_end(was, END_LOST);
            if(lv_obj_has_state(was, RA_W_STATE_DOWN)) lv_obj_remove_state(was, RA_W_STATE_DOWN);
        }
        s_armed = o;
        s_shown = 0;
        s_travel = 0;
        s_press_t0 = lv_tick_get();
        s_press_pt.x = s_press_pt.y = 0;
        if(indev) lv_indev_get_point(indev, &s_press_pt);
    }
    else if(code == LV_EVENT_PRESSING) {
        if(indev == NULL || o != s_armed || !lv_obj_has_state(o, LV_STATE_PRESSED)) return;
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        int dx = p.x - s_press_pt.x, dy = p.y - s_press_pt.y;
        if(dx < 0) dx = -dx;
        if(dy < 0) dy = -dy;
        int d = dx > dy ? dx : dy;
        if(d > s_travel) s_travel = d;
        if(s_travel >= RA_W_DRAG_SLOP) {
            lv_obj_remove_state(o, LV_STATE_PRESSED);   /* STATE_CHANGED ends it as a drag */
            return;
        }
        if(!s_shown && ra_w_press_settled(s_press_t0, s_travel)) {
            s_shown = 1;
            s_shown_ms = lv_tick_elaps(s_press_t0);
            s_stats.shown++;
            lv_obj_add_state(o, RA_W_STATE_DOWN);
        }
    }
    else if(code == LV_EVENT_RELEASED) {
        /* Registered as PREPROCESS: LVGL's own handler has not yet removed
         * PRESSED, so a release still on the control (not dragged, not
         * scrolled) is told apart from one after a drag. */
        if(o != s_armed) return;
        int still = lv_obj_has_state(o, LV_STATE_PRESSED) && !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
        /* A hold (RA_W_HOLD_MS) already acted: no hold-over after it. */
        if(still && lv_tick_elaps(s_press_t0) < RA_W_HOLD_MS) hold_over(o);
        if(lv_obj_has_state(o, RA_W_STATE_DOWN)) lv_obj_remove_state(o, RA_W_STATE_DOWN);
        press_end(o, still ? END_TAP : (s_travel >= RA_W_DRAG_SLOP ? END_DRAG : END_LOST));
    }
    else if(code == LV_EVENT_STATE_CHANGED) {
        lv_state_t st = lv_obj_get_state(o);
        if(!(st & LV_STATE_PRESSED)) {
            /* The finger left it some other way: a drag, a scroll LVGL took
             * over, an indev reset, a snapshot that cleared it. */
            if(o == s_armed) {
                lv_indev_t *in = lv_indev_active();
                int scrolled = in && lv_indev_get_scroll_obj(in) != NULL;
                press_end(o, (s_travel >= RA_W_DRAG_SLOP || scrolled) ? END_DRAG : END_LOST);
            }
            if(st & RA_W_STATE_DOWN) {
                lv_obj_remove_state(o, RA_W_STATE_DOWN);   /* re-enters with the new state */
                return;
            }
        }
        /* The well (or a body's sunk elevation) is drawn by the draw
         * callbacks, not by a style: LVGL invalidates nothing when only
         * DOWN / HELD change (no style differs), and the device's DIRECT
         * framebuffer then kept a half-drawn well (only the children's
         * areas redrawn) or kept it after the hold-over. */
        const lv_state_t *prev = lv_event_get_param(e);
        lv_state_t was = prev ? *prev : 0;
        if(((was & LOOK) != 0) != ((st & LOOK) != 0)) lv_obj_invalidate(o);
    }
    else if(code == LV_EVENT_DELETE) {
        if(s_armed == o) press_end(o, END_LOST);
        if(s_held == o) {
            s_held = NULL;
            if(s_held_timer) lv_timer_pause(s_held_timer);
        }
    }
    else if(code == LV_EVENT_DRAW_MAIN_BEGIN) {
        if(!ra_w_sunk(o)) return;
        lv_area_t a;
        int r;
        if(!well_of(o, &a, &r)) return;
        ra_comp_draw_body(lv_event_get_layer(e), &a, RA_E_SUNK, r, RA_C_WELL, RA_CORNERS_ALL);
    }
}

static int has_cb(lv_obj_t *o, lv_event_cb_t cb)
{
    uint32_t n = lv_obj_get_event_count(o);
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(o, i);
        if(d && lv_event_dsc_get_cb(d) == cb) return 1;
    }
    return 0;
}

int ra_w_press_tracked(lv_obj_t *o)
{
    return o != NULL && has_cb(o, press_cb);
}

int ra_w_well_shape(lv_obj_t *o, lv_area_t *area, int *radius)
{
    if(o == NULL || area == NULL || radius == NULL) return 0;
    uint32_t n = lv_obj_get_event_count(o);
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(o, i);
        if(d && lv_event_dsc_get_cb(d) == press_cb && (d->filter & ~(uint32_t)LV_EVENT_PREPROCESS) == LV_EVENT_DRAW_MAIN_BEGIN)
            return well_of(o, area, radius);
    }
    return 0;
}

static void press_events(lv_obj_t *btn, int well);
void ra_w_press_events(lv_obj_t *btn)
{
    press_events(btn, 0);
}

static void press_events(lv_obj_t *btn, int well)
{
    if(btn == NULL) return;
    if(!has_cb(btn, press_cb)) {
        lv_obj_add_event_cb(btn, press_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(btn, press_cb, LV_EVENT_PRESSING, NULL);
        lv_obj_add_event_cb(btn, press_cb, (lv_event_code_t)(LV_EVENT_RELEASED | LV_EVENT_PREPROCESS), NULL);
        lv_obj_add_event_cb(btn, press_cb, LV_EVENT_DELETE, NULL);
        lv_obj_add_event_cb(btn, press_cb, LV_EVENT_STATE_CHANGED, NULL);
    }
    if(well) lv_obj_add_event_cb(btn, press_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
}

void ra_w_pressable(lv_obj_t *btn, uint32_t pressed_bg)
{
    (void)pressed_bg;   /* rev 2: a well, never an accent flood */
    if(btn == NULL) return;
    press_events(btn, 1);
    ra_w_follow_state(btn);
}

/* ---- Depth bodies: components (ra_comp.c) ------------------------------- */
void ra_w_depth(lv_obj_t *o, const ra_w_depth_t *d)
{
    if(o == NULL || d == NULL) return;
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, LV_STATE_CHECKED | LV_STATE_PRESSED);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_border_width(o, 0, LV_STATE_CHECKED);
    lv_obj_set_style_border_width(o, 0, LV_STATE_PRESSED);
    lv_obj_set_style_radius(o, 0, 0);
    ra_comp_paint(o, (ra_elev_t)d->elev, d->radius, (ra_color_t)d->fill, RA_CORNERS_ALL, d->flags);
    press_events(o, 0);
    ra_w_follow_state(o);
}

/* segment: E1 r8 raised thumb when selected; fig row: E1 r8 raised, sinks;
 * card: L2 E2 r12. */
const ra_w_depth_t ra_w_depth_segment = { RA_E1, RA_R_M, RA_C_RAISED, RA_B_SELECT };
const ra_w_depth_t ra_w_depth_fig_row = { RA_E1, RA_R_M, RA_C_RAISED, RA_B_PRESS };
const ra_w_depth_t ra_w_depth_card = { RA_E2, RA_R_L, RA_C_RAISED, RA_B_PRESS };

/* Pressed content keeps its colour on the well and sits 1 px lower (the
 * 96% scale of the spec is not done: a scaled glyph would need a layer per
 * press and resample the text, see polish-spec section 14). Selected
 * (CHECKED, accent fill) content takes the on-accent colour. */
static void sink_style(lv_obj_t *o)
{
    lv_obj_set_style_translate_y(o, 1, RA_W_STATE_DOWN);
    lv_obj_set_style_translate_y(o, 1, RA_W_STATE_HELD);
}

void ra_w_text_states(lv_obj_t *label, uint32_t normal, uint32_t active)
{
    lv_obj_set_style_text_color(label, HEX(normal), 0);
    lv_obj_set_style_text_color(label, HEX(active), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(label, HEX(active), LV_STATE_CHECKED | LV_STATE_PRESSED);
    sink_style(label);
}

void ra_w_icon_states(lv_obj_t *img, uint32_t normal, uint32_t active)
{
    lv_obj_set_style_image_recolor(img, HEX(normal), 0);
    lv_obj_set_style_image_recolor(img, HEX(active), LV_STATE_CHECKED);
    lv_obj_set_style_image_recolor(img, HEX(active), LV_STATE_CHECKED | LV_STATE_PRESSED);
    sink_style(img);
}

lv_obj_t *ra_w_top_bar(lv_obj_t *parent)
{
    int w = ra_layout()->w;
    lv_obj_t *bar = ra_w_box(parent, 0, 0, w, RA_W_BAR_H, PAL->surface, LV_OPA_COVER);
    /* The rule is a child box, not a border: an LVGL border shifts every
     * child by its width, and the hitboxes must sit at exact pixels. */
    ra_w_rule(bar, 0, RA_W_BAR_H - 1, w);
    return bar;
}

lv_obj_t *ra_w_back_button(lv_obj_t *bar, const char *text, lv_obj_t **out_label)
{
    lv_obj_t *b = ra_w_button(bar, 0, 0, RA_W_BACK_W, RA_W_BAR_H);
    lv_obj_t *im = ra_w_icon(b, 8, 12, RA_ICON_BACK, 20, PAL->accent);
    ra_w_icon_states(im, PAL->accent, PAL->on_accent);
    int lh = lv_font_get_line_height(RA_W_FONT_UI);
    lv_obj_t *l = ra_w_label(b, 30, (RA_W_BAR_H - lh) / 2, RA_W_BACK_W - 30 - 2, lh, text, RA_W_FONT_UI,
                             PAL->accent, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(l, PAL->accent, PAL->on_accent);
    ra_w_pressable(b, PAL->accent_fill);
    if(out_label) *out_label = l;
    return b;
}

lv_obj_t *ra_w_icon_button(lv_obj_t *parent, int x, int y, int w, int h, int icon, int px,
                           uint32_t color, lv_obj_t **out_icon)
{
    lv_obj_t *b = ra_w_button(parent, x, y, w, h);
    lv_obj_t *im = ra_w_icon(b, (w - px) / 2, (h - px) / 2, icon, px, color);
    ra_w_icon_states(im, color, PAL->on_accent);
    ra_w_pressable(b, PAL->accent_fill);
    if(out_icon) *out_icon = im;
    return b;
}

lv_obj_t *ra_w_panel_title(lv_obj_t *bar, const char *text)
{
    /* Every screen names itself the same way: Inter SemiBold 20, centred
     * on the screen (x 120) in 64..176, whatever the book font, with or
     * without a Back button on its left. */
    const lv_font_t *f = RA_W_FONT_TITLE;
    int lh = lv_font_get_line_height(f);
    return ra_w_label(bar, RA_W_TITLE_X, (RA_W_BAR_H - lh) / 2, RA_W_TITLE_W, lh, text, f, PAL->ink,
                      LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
}

lv_obj_t *ra_w_segment(lv_obj_t *parent, int x, int y, int w, const char *text,
                       const lv_font_t *font, int icon, lv_obj_t **out_label, lv_obj_t **out_icon)
{
    const ra_palette_t *p = PAL;
    lv_obj_t *b = ra_w_button(parent, x, y, w, RA_W_SEG_H);
    lv_obj_set_style_radius(b, RA_W_SEG_R, 0);
    /* L2 raised; pressed it sinks to a well, selected it is sunk accent
     * (depth-system.md 5): all pre-rendered 3-slices, no style fill. */
    ra_w_depth(b, &ra_w_depth_segment);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(b, 4, 0);
    lv_obj_t *im = NULL, *l = NULL;
    if(icon >= 0) {
        im = ra_w_icon(b, 0, 0, icon, 16, p->ink);
        ra_w_icon_states(im, p->ink, p->on_accent);
    }
    if(text != NULL) {
        l = lv_label_create(b);
        lv_obj_remove_style_all(l);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(l, font ? font : RA_W_FONT_UI, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text(l, text);
        ra_w_text_states(l, p->ink, p->on_accent);
    }
    ra_w_follow_state(b);
    if(out_label) *out_label = l;
    if(out_icon) *out_icon = im;
    return b;
}

int ra_w_set_checked(lv_obj_t *btn, int on)
{
    if(btn == NULL) return 0;
    int cur = lv_obj_has_state(btn, LV_STATE_CHECKED) ? 1 : 0;
    if(cur == (on ? 1 : 0)) return 0;
    /* Segment states change paint only. LVGL otherwise refreshes every
     * property on every child. Keep the state event and one redraw. */
    lv_display_t *display = lv_obj_get_display(btn);
    lv_display_enable_invalidation(display, false);
    lv_obj_enable_style_refresh(false);
    if(on) lv_obj_add_state(btn, LV_STATE_CHECKED);
    else lv_obj_remove_state(btn, LV_STATE_CHECKED);
    lv_obj_enable_style_refresh(true);
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(btn);
    return 1;
}

lv_obj_t *ra_w_rule(lv_obj_t *parent, int x, int y, int w)
{
    return ra_w_box(parent, x, y, w, 1, PAL->line, LV_OPA_COVER);
}

int ra_w_fit_text(char *out, int cap, const char *text, const lv_font_t *font, int width, int max_lines)
{
    if(out == NULL || cap < 8) return 0;
    if(text == NULL) text = "";
    if(max_lines < 1) max_lines = 1;
    lv_text_attributes_t attrs;
    lv_text_attributes_init(&attrs);
    attrs.max_width = width;
    /* Keep whole lines as LVGL's WRAP would break them... */
    const char *p = text;
    for(int line = 0; line < max_lines - 1 && *p; line++) {
        uint32_t n = lv_text_get_next_line(p, LV_TEXT_LEN_MAX, font, NULL, &attrs);
        if(n == 0) break;
        p += n;
    }
    uint32_t last = *p ? lv_text_get_next_line(p, LV_TEXT_LEN_MAX, font, NULL, &attrs) : 0;
    if(p[last] == '\0' && (int)lv_strlen(text) < cap) {
        lv_strlcpy(out, text, (size_t)cap);
        return 0;
    }
    /* ...then cut the last one at a word that leaves room for "…". */
    static const char ell[] = "\xE2\x80\xA6";
    int head = (int)(p - text);
    if(head > cap - 8) head = cap - 8;
    while(head > 0 && ((unsigned char)text[head] & 0xC0) == 0x80) head--;
    lv_memcpy(out, text, (size_t)head);
    attrs.max_width = width - ra_w_text_w(ell, font);
    uint32_t k = attrs.max_width > 0 ? lv_text_get_next_line(p, LV_TEXT_LEN_MAX, font, NULL, &attrs) : 0;
    int m = (int)k;
    while(m > 0 && (p[m - 1] == ' ' || p[m - 1] == '\n' || p[m - 1] == ',' || p[m - 1] == ';')) m--;
    if(head + m + 4 > cap) m = cap - head - 4;
    while(m > 0 && ((unsigned char)p[m] & 0xC0) == 0x80) m--;
    lv_memcpy(out + head, p, (size_t)m);
    lv_memcpy(out + head + m, ell, sizeof(ell));
    return 1;
}

int ra_w_text_w(const char *text, const lv_font_t *font)
{
    lv_point_t sz;
    lv_text_get_size(&sz, text ? text : "", font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return (int)sz.x;
}

/* ---- Section 13 press guard and scroll clamp ------------------------------ */

static void tap_track_cb(lv_event_t *e)
{
    ra_w_tap_t *t = lv_event_get_user_data(e);
    lv_indev_t *indev = lv_indev_active();
    if(t == NULL || indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if(lv_event_get_code(e) == LV_EVENT_PRESSED) {
        t->p0 = p;
        t->t0 = lv_tick_get();
        t->down = 1;
        t->moved = 0;
        return;
    }
    if(!t->down) return;
    int32_t dx = p.x - t->p0.x, dy = p.y - t->p0.y;
    if(dx < 0) dx = -dx;
    if(dy < 0) dy = -dy;
    if(dx >= RA_W_TAP_SLOP || dy >= RA_W_TAP_SLOP) t->moved = 1;
}

void ra_w_tap_track(lv_obj_t *btn, ra_w_tap_t *t)
{
    if(btn == NULL || t == NULL) return;
    lv_obj_add_event_cb(btn, tap_track_cb, LV_EVENT_PRESSED, t);
    lv_obj_add_event_cb(btn, tap_track_cb, LV_EVENT_PRESSING, t);
    lv_obj_add_event_cb(btn, tap_track_cb, LV_EVENT_RELEASED, t);
}

int ra_w_tap_ok(ra_w_tap_t *t)
{
    if(t == NULL || lv_indev_active() == NULL) return 1;   /* no pointer: a synthetic click */
    int down = t->down;
    t->down = 0;
    if(!down) return 1;
    if(t->moved) return 0;
    return lv_tick_elaps(t->t0) < RA_W_HOLD_MS;
}

static void no_overscroll_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    if(o == NULL) return;
    int32_t st = lv_obj_get_scroll_top(o);
    int32_t sb = lv_obj_get_scroll_bottom(o);
    if(st < 0) {
        lv_obj_scroll_by(o, 0, st, LV_ANIM_OFF);
        return;
    }
    if(sb < 0) {
        int32_t d = -sb;
        if(d > st) d = st;          /* content shorter than the list: stop at the top */
        if(d > 0) lv_obj_scroll_by(o, 0, d, LV_ANIM_OFF);
    }
}

void ra_w_no_overscroll(lv_obj_t *list)
{
    if(list != NULL) lv_obj_add_event_cb(list, no_overscroll_cb, LV_EVENT_SCROLL, NULL);
}

/* ---- F13: the layout table (ra_layout.h) ---------------------------------- */

static const ra_layout_t k_layouts[2] = {
    {   /* portrait 240 x 432: polish-spec 7.1, Rev 4 */
        .land = 0, .w = 240, .h = 432, .bar_h = 44, .edge_px = 16, .top_zone = 20, .bottom_zone = 20,
        .pill_y = 386, .pill_hide_ms = 3000, .away_foot = 20, .away_fade = 12, .toast_y = 342, .band = { 12, 362, 216, 60 },
        .sheet_y = 72, .sheet_info = { 0, 0, 240, 140 }, .sheet_title_lines = 2,
        .sheet_rows = { 0, 140, 240, 220 },
        .hint = { { 16, 28, 208, 48 }, { 16, 184, 208, 48 }, { 16, 344, 208, 48 } },
        .hint_text = { "Pull down from the top: Settings", "Swipe in from the left edge: Library",
                       "Pull up from the bottom, or tap the status: chapter, contents, search" },
        .key_w = 34, .key_h = 40, .key_cols = 7, .key_rows = 4, .search_status_h = 24,
        .fig_body = { 0, 44, 240, 340 },
    },
    {   /* landscape 432 x 240: the same edges in the user's frame */
        .land = 1, .w = 432, .h = 240, .bar_h = 44, .edge_px = 16, .top_zone = 20, .bottom_zone = 20,
        .pill_y = 196, .pill_hide_ms = 3000, .away_foot = 4, .away_fade = 12, .toast_y = 152, .band = { 100, 134, 320, 60 },
        .sheet_y = 84, .sheet_info = { 0, 0, 432, 76 }, .sheet_title_lines = 1, .sheet_tiles = 1,
        .sheet_rows = { 6, 82, 420, 68 },
        .hint = { { 112, 16, 208, 48 }, { 16, 96, 176, 48 }, { 208, 176, 208, 48 } },
        .hint_text = { "Pull down from the top: Settings", "Swipe in from the left: Library",
                       "Pull up from the bottom or tap the status: chapter, contents" },
        .key_w = 43, .key_h = 36, .key_cols = 10, .key_rows = 3, .search_status_h = 20,
        .fig_body = { 8, 44, 416, 188 },
    },
};
static int s_layout_land;

const ra_layout_t *ra_layout(void) { return &k_layouts[s_layout_land]; }
const ra_layout_t *ra_layout_of(int land) { return &k_layouts[land ? 1 : 0]; }
void ra_layout_set(int land) { s_layout_land = land ? 1 : 0; }
