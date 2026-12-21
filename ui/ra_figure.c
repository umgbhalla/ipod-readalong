/*
 * ra_figure.c — full-screen figure viewer (see ra_figure.h).
 *
 * Portability: shared by the macOS mock and the freestanding NanoApps build.
 * No libc headers: lv_malloc_zeroed / lv_free / lv_strlcpy only.
 */
#include "ra_figure.h"
#include "src/core/lv_obj_event_private.h"   /* lv_hit_test_info_t (body touch area) */
#include "ra_theme.h"
#include "ra_skin.h"
#include "ra_fonts.h"
#include "ra_icons.h"
#include "ra_widgets.h"

/* LVGL 9 exports this from misc/cache/instance/lv_image_cache.h, which lvgl.h
 * does not pull in; declare it here so the build needs no private include. */
void lv_image_cache_drop(const void *src);

#define HEX(c) lv_color_hex(c)

struct ra_figure {
    ra_figure_cbs_t cbs;
    lv_obj_t *root;
    lv_obj_t *back_btn, *back_label;
    lv_obj_t *fit_btn, *fit_label;     /* fit_label: the fit icon */
    lv_obj_t *title, *msg_icon;
    lv_obj_t *bottom;                  /* zoom bar: shown only with a figure */
    lv_obj_t *msg_detail;              /* ink_soft second line under a problem */
    char title_text[24];
    lv_obj_t *body;
    lv_obj_t *img;
    lv_obj_t *msg;
    lv_obj_t *out_btn, *out_label;
    lv_obj_t *in_btn, *in_label;
    lv_obj_t *note, *note_label;      /* bottom-bar notice (RA_FIG_NOTE_MS)    */
    lv_timer_t *note_timer;
    const lv_image_dsc_t *dsc;     /* source pixels (base or detail copy)   */
    char msg_text[64];

    /* Zoomed view: the resident LVGL draws RGB565 1:1 only (scaling RGB565
     * needs LV_DRAW_SW_SUPPORT_RGB565A8, which the NanoApps lv_conf leaves
     * off), so the viewer scales itself: the visible part of the zoomed
     * figure is sampled (nearest neighbour) into one body-sized RGB565
     * buffer that the host allocates on the first zoom. */
    uint16_t *view_px;
    lv_image_dsc_t view_dsc;
    int view_refused;
    uint16_t xmap[RA_FIG_BODY_W];
    int ox, oy;               /* scroll offset into the displayed figure     */

    /* drag (pan) */
    int drag, drag_moved;
    int d_x0, d_y0, d_ox0, d_oy0;
    int pan_applied, pan_pending;   /* throttled like pinch: RA_FIG_PINCH_MS */
    uint32_t pan_last;

    int base_w, base_h;
    int fit, max, zoom;       /* q8 of base size */
    int disp_w, disp_h;       /* current displayed (zoomed) figure size */
    int img_x, img_y;         /* visible part's offset inside the body (centring) */
    int detail_asked;
    uint32_t applies;

    /* pinch */
    int pinch;
    int p_d0;                 /* start distance (px) */
    int p_z0;
    int p_fx, p_fy;           /* figure point under the start midpoint, q16 of disp size */
    uint32_t p_last;
    int p_pending_z, p_pending_mx, p_pending_my, p_pending;
    uint32_t suppress_until;

    /* double tap */
    uint32_t tap_tick;
    int tap_x, tap_y, tap_armed;

    /* Section 13 on the bar buttons: a hold or a drift is no tap. */
    ra_w_tap_t back_tap, fit_tap, in_tap, out_tap;
    /* Edge swipe on the body (right from x < 16, travel >= 60, at Fit: Back). */
    int sw_down, sw_still, sw_moved;
    lv_point_t sw0;
    uint32_t sw_t0;
};

/* ---- helpers --------------------------------------------------------------- */

static void fig_status(ra_figure_t *f, const char *t)
{
    if(f->cbs.status) f->cbs.status(f->cbs.ctx, t);
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t isqrt32(uint32_t v)
{
    uint32_t r = 0, bit = 1u << 30;
    while(bit > v) bit >>= 2;
    while(bit) {
        if(v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

static int dist(int x0, int y0, int x1, int y1)
{
    int dx = x1 - x0, dy = y1 - y0;
    return (int)isqrt32((uint32_t)(dx * dx + dy * dy));
}

static lv_obj_t *mk_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, HEX(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

/* Icon control state: accent and clickable, or ink_faint and not clickable
 * (a disabled control has no pressed state). */
/* Disabled controls are ink_faint at full strength (3.4:1 or more, the
 * spec's disabled-ink floor): visibly a control that cannot act now, never
 * a faded ghost of one. The Fit control is a label. */
static void set_enabled(lv_obj_t *btn, lv_obj_t *icon, int on)
{
    const ra_palette_t *p = ra_theme();
    lv_color_t c = HEX(on ? p->accent : p->ink_faint);
    int is_label = lv_obj_check_type(icon, &lv_label_class);
    lv_style_prop_t prop = is_label ? LV_STYLE_TEXT_COLOR : LV_STYLE_IMAGE_RECOLOR;
    lv_style_value_t v;
    if(!(lv_obj_get_local_style_prop(icon, prop, &v, 0) == LV_STYLE_RES_FOUND && lv_color_eq(v.color, c))) {
        if(is_label) lv_obj_set_style_text_color(icon, c, 0);
        else lv_obj_set_style_image_recolor(icon, c, 0);
    }
    if(lv_obj_get_style_opa(icon, LV_PART_MAIN) != LV_OPA_COVER) lv_obj_set_style_opa(icon, LV_OPA_COVER, 0);
    if(on) lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    else lv_obj_remove_flag(btn, LV_OBJ_FLAG_CLICKABLE);
}

static void set_shown(lv_obj_t *o, int on)
{
    if(on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        if(on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

static void update_controls(ra_figure_t *f)
{
    int have = f->dsc != NULL;
    /* No figure (loading, or it does not fit in memory): nothing to zoom,
     * so the zoom and Fit controls are not shown at all. */
    /* Fit appears only when there is something to fit back (zoomed in):
     * at Fit it would be a disabled word told apart by colour alone. The
     * whole zoom bar goes with the figure: no empty toolbar. */
    set_shown(f->fit_btn, have && f->zoom > f->fit);
    set_shown(f->bottom, have);
    set_enabled(f->fit_btn, f->fit_label, have && f->zoom > f->fit);
    set_enabled(f->out_btn, f->out_label, have && f->zoom > f->fit);
    set_enabled(f->in_btn, f->in_label, have && f->zoom < f->max && !f->view_refused);
}

static int view_w(const ra_figure_t *f) { return f->disp_w < RA_FIG_BODY_W ? f->disp_w : RA_FIG_BODY_W; }
static int view_h(const ra_figure_t *f) { return f->disp_h < RA_FIG_BODY_H ? f->disp_h : RA_FIG_BODY_H; }

/* Sample the visible part of the zoomed figure into the view buffer. One pass
 * over at most 240x352 pixels with a precomputed column map: a few ms on the
 * device, and only on a zoom/pan step, never from the reader's poll. */
static void render_view(ra_figure_t *f)
{
    const lv_image_dsc_t *d = f->dsc;
    int vw = view_w(f), vh = view_h(f);
    int sw = (int)d->header.w, sh = (int)d->header.h;
    int sstride = (int)(d->header.stride ? d->header.stride / 2 : d->header.w);
    const uint16_t *src = (const uint16_t *)d->data;
    for(int x = 0; x < vw; x++) {
        int sx = (int)(((int64_t)(f->ox + x) * sw) / f->disp_w);
        f->xmap[x] = (uint16_t)(sx < sw ? sx : sw - 1);
    }
    uint16_t *out = f->view_px;
    for(int y = 0; y < vh; y++) {
        int sy = (int)(((int64_t)(f->oy + y) * sh) / f->disp_h);
        if(sy >= sh) sy = sh - 1;
        const uint16_t *row = src + (int32_t)sy * sstride;
        for(int x = 0; x < vw; x++) out[x] = row[f->xmap[x]];
        out += vw;
    }
}

/* Show the current zoom/offset: the source itself when it is displayed 1:1,
 * else the sampled view. Returns 0, or -1 when no view buffer is available. */
static int show(ra_figure_t *f)
{
    if(f->img == NULL || f->dsc == NULL) return 0;
    int vw = view_w(f), vh = view_h(f);
    int native = f->disp_w == (int)f->dsc->header.w && f->disp_h == (int)f->dsc->header.h;
    int fits = f->disp_w <= RA_FIG_BODY_W && f->disp_h <= RA_FIG_BODY_H;
    if(f->view_px == NULL && !fits && native) {
        /* A copy a little larger than the body at 1:1: sampled view when the
         * buffer is there, else the source itself, cropped by the body. */
        if(f->cbs.view_alloc != NULL && !f->view_refused) {
            f->view_px = f->cbs.view_alloc(f->cbs.ctx, RA_FIG_VIEW_BYTES);
            if(f->view_px == NULL) f->view_refused = 1;
        }
        if(f->view_px == NULL) fits = 1;
    }
    if(native && fits) {
        if(lv_image_get_src(f->img) != f->dsc) lv_image_set_src(f->img, f->dsc);
    }
    else {
        if(f->view_px == NULL) {
            if(f->cbs.view_alloc == NULL || f->view_refused) return -1;
            f->view_px = f->cbs.view_alloc(f->cbs.ctx, RA_FIG_VIEW_BYTES);
            if(f->view_px == NULL) {
                f->view_refused = 1;
                return -1;
            }
        }
        render_view(f);
        int same = lv_image_get_src(f->img) == &f->view_dsc &&
                   (int)f->view_dsc.header.w == vw && (int)f->view_dsc.header.h == vh;
        if(!same) {
            lv_image_set_src(f->img, NULL);
            lv_memzero(&f->view_dsc, sizeof(f->view_dsc));
            f->view_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
            f->view_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
            f->view_dsc.header.w = (uint32_t)vw;
            f->view_dsc.header.h = (uint32_t)vh;
            f->view_dsc.header.stride = (uint32_t)vw * 2u;
            f->view_dsc.data = (const uint8_t *)f->view_px;
            f->view_dsc.data_size = (uint32_t)vw * (uint32_t)vh * 2u;
            lv_image_set_src(f->img, &f->view_dsc);
        }
        else {
            lv_image_cache_drop(&f->view_dsc);
            lv_obj_invalidate(f->img);
        }
    }
    lv_obj_set_pos(f->img, f->img_x, f->img_y);
    lv_obj_set_size(f->img, vw, vh);
    f->applies++;
    return 0;
}

static void clamp_offsets(ra_figure_t *f)
{
    f->ox = clampi(f->ox, 0, f->disp_w > RA_FIG_BODY_W ? f->disp_w - RA_FIG_BODY_W : 0);
    f->oy = clampi(f->oy, 0, f->disp_h > RA_FIG_BODY_H ? f->disp_h - RA_FIG_BODY_H : 0);
}

/* Lay the figure out at zoom z so that the figure point at fraction (fx, fy)
 * (q16 of the displayed size) sits under body point (bx, by). If the zoomed
 * view cannot be shown (no buffer), stay at the previous zoom and say so. */
static void layout_at(ra_figure_t *f, int z, int fx, int fy, int bx, int by)
{
    z = clampi(z, f->fit, f->max);
    int pz = f->zoom, pw = f->disp_w, ph = f->disp_h, pox = f->ox, poy = f->oy;
    int w = (int)(((int32_t)f->base_w * z + 128) / 256);
    int h = (int)(((int32_t)f->base_h * z + 128) / 256);
    if(w < 1) w = 1;
    if(h < 1) h = 1;
    f->zoom = z;
    f->disp_w = w;
    f->disp_h = h;
    f->img_x = w < RA_FIG_BODY_W ? (RA_FIG_BODY_W - w) / 2 : 0;
    f->img_y = h < RA_FIG_BODY_H ? (RA_FIG_BODY_H - h) / 2 : 0;
    f->ox = (int)(((int64_t)fx * w) >> 16) - (bx - f->img_x);
    f->oy = (int)(((int64_t)fy * h) >> 16) - (by - f->img_y);
    clamp_offsets(f);
    if(show(f) != 0) {
        if(f->view_refused && f->fit != 256) {
            /* No view buffer: only the source itself, 1:1, can be drawn. A
             * small figure (Fit above 1:1) then fits at 1:1 and cannot grow. */
            f->fit = 256;
            f->max = 256;
            if(pw == 0) {                     /* first layout: nobody zoomed */
                fig_status(f, "figure shown 1:1 (no view buffer)");
                layout_at(f, 256, fx, fy, bx, by);
                return;
            }
        }
        f->zoom = pz; f->disp_w = pw; f->disp_h = ph; f->ox = pox; f->oy = poy;
        f->img_x = pw < RA_FIG_BODY_W ? (RA_FIG_BODY_W - pw) / 2 : 0;
        f->img_y = ph < RA_FIG_BODY_H ? (RA_FIG_BODY_H - ph) / 2 : 0;
        fig_status(f, "figure zoom refused (no memory)");
        /* Only a zoom the reader asked for is "refused"; a first layout that
         * cannot be drawn at all says the figure does not fit in memory. */
        ra_figure_set_message(f, pw > 0 ? "Not enough memory to enlarge" : "Not enough memory for this figure");
        update_controls(f);
        return;
    }
    if(f->msg_text[0]) ra_figure_set_message(f, "");
    update_controls(f);
    if(z > f->fit && !f->detail_asked && f->dsc != NULL) {
        f->detail_asked = 1;
        if(f->cbs.want_detail) f->cbs.want_detail(f->cbs.ctx);
    }
}

/* Figure point (q16 of the displayed size) under body point (bx, by). */
static void point_at(const ra_figure_t *f, int bx, int by, int *fx, int *fy)
{
    int px = clampi(f->ox + bx - f->img_x, 0, f->disp_w);
    int py = clampi(f->oy + by - f->img_y, 0, f->disp_h);
    *fx = (int)(((int64_t)px << 16) / (f->disp_w > 0 ? f->disp_w : 1));
    *fy = (int)(((int64_t)py << 16) / (f->disp_h > 0 ? f->disp_h : 1));
}

/* ---- events ---------------------------------------------------------------- */

/* Every bar button: a press held RA_W_HOLD_MS or that travelled
 * RA_W_TAP_SLOP at any point is not a tap (section 13). */
static int fig_tap_ok(ra_figure_t *f, ra_w_tap_t *t)
{
    if(ra_w_tap_ok(t)) return 1;
    fig_status(f, "figure button press ignored: a hold or a drift");
    return 0;
}

static void back_cb(lv_event_t *e)
{
    ra_figure_t *f = lv_event_get_user_data(e);
    if(!fig_tap_ok(f, &f->back_tap)) return;
    fig_status(f, "figure back");
    if(f->cbs.close) f->cbs.close(f->cbs.ctx);
}

static void fit_cb(lv_event_t *e)
{
    ra_figure_t *f = lv_event_get_user_data(e);
    if(!fig_tap_ok(f, &f->fit_tap)) return;
    ra_figure_fit(f);
}

static void zoom_in_cb(lv_event_t *e)
{
    ra_figure_t *f = lv_event_get_user_data(e);
    if(!fig_tap_ok(f, &f->in_tap)) return;
    ra_figure_zoom_step(f, +1);
}

static void zoom_out_cb(lv_event_t *e)
{
    ra_figure_t *f = lv_event_get_user_data(e);
    if(!fig_tap_ok(f, &f->out_tap)) return;
    ra_figure_zoom_step(f, -1);
}

int ra_figure_edge_swipe_closes(int x0, int dx, int dy, int at_fit)
{
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    return at_fit && dx > 0 && ax >= ay && x0 < RA_FIG_EDGE_PX && ax >= RA_FIG_EDGE_TRAVEL;
}

/* The body's own swipe: right from the left edge at Fit goes back (section
 * 13). Zoomed in, the same drag pans; a hold (still RA_W_HOLD_MS) followed
 * by a drag, or a press longer than RA_FIG_SWIPE_MAX_MS, is no swipe. */
static int body_edge_swipe(ra_figure_t *f, lv_event_code_t code, lv_point_t pt)
{
    if(code == LV_EVENT_PRESSED) {
        f->sw_down = 1;
        f->sw_still = 0;
        f->sw_moved = 0;
        f->sw0 = pt;
        f->sw_t0 = lv_tick_get();
        return 0;
    }
    if(!f->sw_down) return 0;
    int dx = (int)(pt.x - f->sw0.x), dy = (int)(pt.y - f->sw0.y);
    if(code == LV_EVENT_PRESSING) {
        if(dx >= RA_W_TAP_SLOP || dx <= -RA_W_TAP_SLOP || dy >= RA_W_TAP_SLOP || dy <= -RA_W_TAP_SLOP)
            f->sw_moved = 1;
        if(!f->sw_moved && lv_tick_elaps(f->sw_t0) >= RA_W_HOLD_MS) f->sw_still = 1;
        return 0;
    }
    f->sw_down = 0;
    if(code != LV_EVENT_RELEASED || f->sw_still || f->pinch) return 0;
    if(lv_tick_elaps(f->sw_t0) > RA_FIG_SWIPE_MAX_MS) return 0;
    return ra_figure_edge_swipe_closes((int)f->sw0.x, dx, dy, f->zoom <= f->fit);
}

static void body_input_cb(lv_event_t *e)
{
    ra_figure_t *f = lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t pt = { RA_FIG_BODY_W / 2, RA_FIG_BODY_Y + RA_FIG_BODY_H / 2 };
    if(indev) lv_indev_get_point(indev, &pt);
    if(code == LV_EVENT_PRESSED) {
        body_edge_swipe(f, code, pt);
        ra_figure_drag(f, RA_FIG_DRAG_BEGIN, (int)pt.x, (int)pt.y);
    }
    else if(code == LV_EVENT_PRESSING) {
        body_edge_swipe(f, code, pt);
        ra_figure_drag(f, RA_FIG_DRAG_MOVE, (int)pt.x, (int)pt.y);
    }
    else if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        int moved = f->drag_moved;
        /* Held still RA_W_HOLD_MS (seen on a PRESSING read, or only now on
         * the release read): a hold, never a tap, so a quick tap after it
         * is no double tap (section 13). */
        int held = f->sw_still || (f->sw_down && !f->sw_moved && lv_tick_elaps(f->sw_t0) >= RA_W_HOLD_MS);
        int back = body_edge_swipe(f, code, pt);
        ra_figure_drag(f, RA_FIG_DRAG_END, (int)pt.x, (int)pt.y);
        if(back) {
            /* The host destroys the viewer after close returns: touch
             * nothing of f after it. */
            fig_status(f, "figure back: swipe from the edge");
            if(f->cbs.close) f->cbs.close(f->cbs.ctx);
            return;
        }
        if(held) f->tap_armed = 0;
        else if(!moved && code == LV_EVENT_RELEASED) ra_figure_tap(f, (int)pt.x, (int)pt.y);
    }
}

/* The body's touch area keeps 8 px from Back/Fit and the zoom buttons
 * (rule 2); a press in those bands lands on the root and does nothing. */
static void body_hit_cb(lv_event_t *e)
{
    lv_hit_test_info_t *info = lv_event_get_param(e);
    if(info == NULL || info->point == NULL) return;
    int y = (int)info->point->y;
    if(y < RA_FIG_BODY_Y + RA_FIG_HIT_GAP || y >= RA_FIG_BOTTOM_Y - RA_FIG_HIT_GAP) info->res = false;
}

static void note_timer_cb(lv_timer_t *t)
{
    ra_figure_t *f = lv_timer_get_user_data(t);
    lv_timer_pause(t);
    if(f == NULL) return;
    if(f->note) lv_obj_add_flag(f->note, LV_OBJ_FLAG_HIDDEN);
    if(f->dsc != NULL) f->msg_text[0] = 0;
}

/* ---- API ------------------------------------------------------------------- */

ra_figure_t *ra_figure_create(lv_obj_t *parent, const ra_figure_cbs_t *cbs, int base_w, int base_h)
{
    if(parent == NULL) parent = lv_screen_active();
    if(parent == NULL || cbs == NULL || base_w <= 0 || base_h <= 0) return NULL;
    ra_figure_t *f = lv_malloc_zeroed(sizeof(*f));
    if(f == NULL) return NULL;
    const ra_palette_t *p = ra_theme();
    f->cbs = *cbs;
    f->base_w = base_w;
    f->base_h = base_h;
    int fw = RA_FIG_BODY_W * 256 / base_w;
    int fh = RA_FIG_BODY_H * 256 / base_h;
    f->fit = fw < fh ? fw : fh;
    /* Packed to fit 240 x 340, so fit >= 256; an older 240 x 352 copy fits
     * just below 1:1 through the sampled view (1:1, cropped, without it). */
    if(f->fit < 192) f->fit = 192;
    if(f->fit > 512) f->fit = 512;          /* tiny figures: at most 2x at Fit */
    f->max = f->fit * RA_FIG_MAX_MUL;
    f->zoom = f->fit;

    f->root = mk_box(parent, 0, 0, RA_FIG_W, RA_FIG_H, p->paper);
    lv_obj_add_flag(f->root, LV_OBJ_FLAG_CLICKABLE);   /* swallow taps meant for the reader */


    f->body = mk_box(f->root, 0, RA_FIG_BODY_Y, RA_FIG_BODY_W, RA_FIG_BODY_H, p->paper);
    lv_obj_add_flag(f->body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(f->body, LV_OBJ_FLAG_GESTURE_BUBBLE);   /* drags pan, never swipe the reader */
    lv_obj_remove_flag(f->root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(f->body, body_input_cb, LV_EVENT_PRESSED, f);
    lv_obj_add_event_cb(f->body, body_input_cb, LV_EVENT_PRESSING, f);
    lv_obj_add_event_cb(f->body, body_input_cb, LV_EVENT_RELEASED, f);
    lv_obj_add_event_cb(f->body, body_input_cb, LV_EVENT_PRESS_LOST, f);
    lv_obj_add_flag(f->body, LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_add_event_cb(f->body, body_hit_cb, LV_EVENT_HIT_TEST, f);

    f->msg_icon = ra_w_icon(f->body, (RA_FIG_BODY_W - 20) / 2, 0, RA_ICON_WARNING, 20, p->warn);
    lv_obj_add_flag(f->msg_icon, LV_OBJ_FLAG_HIDDEN);
    f->msg = lv_label_create(f->body);
    lv_obj_remove_style_all(f->msg);
    /* Height follows the wrapped text (two lines of Inter 14 for the longer
     * notes); ra_figure_set_message() re-aligns it after each change. */
    lv_obj_set_size(f->msg, RA_FIG_BODY_W - 32, LV_SIZE_CONTENT);
    lv_obj_set_style_text_font(f->msg, RA_W_FONT_UI, 0);
    lv_obj_set_style_text_color(f->msg, HEX(p->ink_soft), 0);
    lv_obj_set_style_text_align(f->msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(f->msg, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_bg_color(f->msg, HEX(p->paper), 0);
    lv_obj_set_style_bg_opa(f->msg, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_ver(f->msg, 4, 0);
    lv_obj_add_flag(f->msg, LV_OBJ_FLAG_EVENT_BUBBLE);
    f->msg_detail = lv_label_create(f->body);
    lv_obj_remove_style_all(f->msg_detail);
    lv_obj_set_size(f->msg_detail, RA_FIG_BODY_W - 32, LV_SIZE_CONTENT);
    lv_obj_set_style_text_font(f->msg_detail, RA_W_FONT_UI, 0);
    lv_obj_set_style_text_color(f->msg_detail, HEX(p->ink_soft), 0);
    lv_obj_set_style_text_align(f->msg_detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(f->msg_detail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_add_flag(f->msg_detail, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(f->msg_detail, LV_OBJ_FLAG_HIDDEN);

    /* Bottom bar 384..432 (surface, rule y 384): Zoom out 0..116, Zoom in
     * 124..240, 24 px icons; ink_faint and not clickable at Fit / at 4x. */
    lv_obj_t *bottom = mk_box(f->root, 0, RA_FIG_BOTTOM_Y, RA_FIG_W, RA_FIG_H - RA_FIG_BOTTOM_Y, p->surface);
    f->bottom = bottom;
    ra_w_rule(bottom, 0, 0, RA_FIG_W);
    int bh = RA_FIG_H - RA_FIG_BOTTOM_Y;
    f->out_btn = ra_w_icon_button(bottom, 0, 0, 116, bh, RA_ICON_ZOOM_OUT, 24, p->accent, &f->out_label);
    f->in_btn = ra_w_icon_button(bottom, 124, 0, 116, bh, RA_ICON_ZOOM_IN, 24, p->accent, &f->in_label);
    ra_w_tap_track(f->out_btn, &f->out_tap);
    ra_w_tap_track(f->in_btn, &f->in_tap);
    lv_obj_add_event_cb(f->out_btn, zoom_out_cb, LV_EVENT_CLICKED, f);
    lv_obj_add_event_cb(f->in_btn, zoom_in_cb, LV_EVENT_CLICKED, f);
    /* A strip-style notice over the bottom bar (not a target: taps reach
     * the zoom buttons under it), shown for RA_FIG_NOTE_MS. */
    f->note = mk_box(bottom, 0, 1, RA_FIG_W, bh - 1, p->surface);
    lv_obj_t *ni = ra_w_icon(f->note, 16, (bh - 1 - 20) / 2, RA_ICON_WARNING, 20, p->warn);
    (void)ni;
    int nlh = lv_font_get_line_height(RA_W_FONT_UI);
    f->note_label = ra_w_label(f->note, 44, (bh - 1 - 2 * nlh) / 2, RA_FIG_W - 60, 2 * nlh, "", RA_W_FONT_UI, p->warn,
                               LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(f->note, LV_OBJ_FLAG_HIDDEN);
    f->note_timer = lv_timer_create(note_timer_cb, RA_FIG_NOTE_MS, f);
    if(f->note_timer) lv_timer_pause(f->note_timer);

    /* Top bar 0..44 (surface, rule y 43): Back 0..80 and Fit 196..240, both
     * 44 tall. Title "Figure N" set like every screen title (Inter SemiBold
     * 20, centred on the screen in 64..176); no status icon beside it. */
    lv_obj_t *bar = mk_box(f->root, 0, 0, RA_FIG_W, RA_FIG_BAR_H, p->surface);
    ra_w_rule(bar, 0, RA_FIG_BAR_H - 1, RA_FIG_W);
    int lh = lv_font_get_line_height(RA_W_FONT_UI);
    int th = lv_font_get_line_height(RA_W_FONT_TITLE);
    f->title = ra_w_label(f->root, RA_W_TITLE_X, (RA_FIG_BAR_H - th) / 2, RA_W_TITLE_W, th, "", RA_W_FONT_TITLE, p->ink,
                          LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    f->back_btn = ra_w_back_button(f->root, "Back", &f->back_label);
    lv_obj_set_height(f->back_btn, RA_W_BAR_H);
    lv_obj_t *bi = lv_obj_get_child(f->back_btn, 0);
    lv_obj_set_y(bi, (RA_FIG_BAR_H - 20) / 2);
    lv_obj_set_y(f->back_label, (RA_FIG_BAR_H - lh) / 2);
    /* "Fit" as a word: an icon alone did not say what it does. */
    f->fit_btn = ra_w_button(f->root, 196, 0, 44, RA_W_BAR_H);
    ra_w_pressable(f->fit_btn, p->accent_fill);
    f->fit_label = ra_w_label(f->fit_btn, 0, (RA_FIG_BAR_H - lh) / 2, 44, lh, "Fit", RA_W_FONT_UI, p->accent,
                              LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    ra_w_text_states(f->fit_label, p->accent, p->on_accent);
    ra_w_tap_track(f->back_btn, &f->back_tap);
    ra_w_tap_track(f->fit_btn, &f->fit_tap);
    lv_obj_add_event_cb(f->back_btn, back_cb, LV_EVENT_CLICKED, f);
    lv_obj_add_event_cb(f->fit_btn, fit_cb, LV_EVENT_CLICKED, f);

    ra_figure_set_message(f, "Loading figure\xE2\x80\xA6");
    update_controls(f);
    ra_skin_tree(f->root);
    return f;
}

void ra_figure_destroy(ra_figure_t *f)
{
    if(f == NULL) return;
    if(f->note_timer) lv_timer_delete(f->note_timer);
    f->note_timer = NULL;
    if(f->root) lv_obj_delete(f->root);       /* the image goes before its pixels */
    if(f->view_px != NULL && f->cbs.view_free != NULL) f->cbs.view_free(f->cbs.ctx, f->view_px);
    f->view_px = NULL;
    lv_free(f);
}

/* The words as shown. Over a figure (a refused zoom): "Not enough memory"
 * then what it stops, as a two-line note. With no figure: a head line
 * (warn) and a plain second line in ink_soft saying what happened, under
 * the warning icon; Back in the bar already says the way out. */
static const char k_mem_head[] = "Not enough memory";
static int is_mem_msg(const char *m)
{
    int n = (int)sizeof(k_mem_head) - 1;
    return lv_strncmp(m, k_mem_head, (size_t)n) == 0 && m[n] == ' ';
}

static void display_text(const ra_figure_t *f, char *out, int cap)
{
    const char *m = f->msg_text;
    if(is_mem_msg(m)) {
        const char *rest = m + sizeof(k_mem_head);
        const char *tail = lv_strcmp(rest, "to enlarge") == 0 ? " this figure" : "";
        if(f->dsc != NULL) lv_snprintf(out, (uint32_t)cap, "%s\n%s%s", k_mem_head, rest, tail);
        else lv_strlcpy(out, k_mem_head, (uint32_t)cap);
        return;
    }
    lv_strlcpy(out, m, (uint32_t)cap);
}

void ra_figure_set_message(ra_figure_t *f, const char *msg)
{
    if(f == NULL) return;
    lv_strlcpy(f->msg_text, msg ? msg : "", sizeof(f->msg_text));
    char shown[112];
    display_text(f, shown, (int)sizeof(shown));
    if(f->dsc != NULL && f->msg_text[0]) {
        /* Over a shown figure: a notice in the bottom bar for 2500 ms, never
         * on the figure itself. */
        lv_label_set_text(f->note_label, shown);
        lv_obj_remove_flag(f->note, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(f->msg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(f->msg_icon, LV_OBJ_FLAG_HIDDEN);
        if(f->note_timer) {
            lv_timer_reset(f->note_timer);
            lv_timer_resume(f->note_timer);
        }
        return;
    }
    if(f->note && !lv_obj_has_flag(f->note, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(f->note, LV_OBJ_FLAG_HIDDEN);
    if(f->note_timer) lv_timer_pause(f->note_timer);
    lv_label_set_text(f->msg, shown);
    int detail = f->dsc == NULL && is_mem_msg(f->msg_text);
    if(detail) {
        lv_label_set_text(f->msg_detail, "This figure is too big to show");
        lv_obj_remove_flag(f->msg_detail, LV_OBJ_FLAG_HIDDEN);
    }
    else lv_obj_add_flag(f->msg_detail, LV_OBJ_FLAG_HIDDEN);
    /* Centred in the empty body; over a shown figure the note sits at the
     * foot of the body on paper. The label is LV_SIZE_CONTENT high, so a
     * wrapped second line grows it instead of being clipped. */
    if(f->dsc != NULL) lv_obj_align(f->msg, LV_ALIGN_BOTTOM_MID, 0, -4);
    else lv_obj_align(f->msg, LV_ALIGN_CENTER, 0, detail ? 2 : 12);
    /* Problems carry the warning icon (rule 6); "Loading figure…" does not. */
    int warn = 0;
    for(const char *s = f->msg_text; *s && !warn; s++)
        if((s[0] == 'm' && s[1] == 'e' && s[2] == 'm') || (s[0] == 'C' && s[1] == 'o' && s[2] == 'u')) warn = 1;
    const ra_palette_t *p = ra_theme();
    lv_obj_set_style_text_color(f->msg, HEX(warn ? p->warn : p->ink_soft), 0);
    if(f->msg_text[0]) {
        lv_obj_remove_flag(f->msg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(f->msg, -1);
    }
    else lv_obj_add_flag(f->msg, LV_OBJ_FLAG_HIDDEN);
    if(warn && f->msg_text[0] && f->dsc == NULL) {
        lv_obj_update_layout(f->msg);
        lv_obj_set_y(f->msg_icon, lv_obj_get_y(f->msg) - 24);
        lv_obj_remove_flag(f->msg_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(f->msg_icon, -1);
    }
    else lv_obj_add_flag(f->msg_icon, LV_OBJ_FLAG_HIDDEN);
    if(detail) {
        lv_obj_update_layout(f->msg);
        lv_obj_align_to(f->msg_detail, f->msg, LV_ALIGN_OUT_BOTTOM_MID, 0, 0);
        lv_obj_move_to_index(f->msg_detail, -1);
    }
}

void ra_figure_set_image(ra_figure_t *f, const lv_image_dsc_t *dsc)
{
    if(f == NULL) return;
    const lv_image_dsc_t *old = f->dsc;
    if(dsc == NULL) {
        if(f->img) { lv_obj_delete(f->img); f->img = NULL; }
        f->dsc = NULL;
        if(old) lv_image_cache_drop(old);
        update_controls(f);
        return;
    }
    int keep = (f->img != NULL);
    int fx = 32768, fy = 32768;
    int bx = RA_FIG_BODY_W / 2, by = RA_FIG_BODY_H / 2;
    if(f->img == NULL) {
        f->img = lv_image_create(f->body);
        lv_obj_remove_flag(f->img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(f->img, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(f->img, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_image_set_inner_align(f->img, LV_IMAGE_ALIGN_TOP_LEFT);
    }
    /* Detach the old source before the host frees it. */
    lv_image_set_src(f->img, NULL);
    if(old && old != dsc) lv_image_cache_drop(old);
    f->dsc = dsc;
    ra_figure_set_message(f, "");
    if(!keep) {
        f->disp_w = f->disp_h = 0;      /* first image: lay out at Fit */
        layout_at(f, f->fit, fx, fy, bx, by);
    }
    else if(show(f) != 0) {
        /* No view buffer (cannot happen once zoomed); fall back to Fit. */
        layout_at(f, f->fit, fx, fy, bx, by);
    }
    else update_controls(f);
    fig_status(f, keep ? "figure detail" : "figure shown");
}

const char *ra_figure_title_text(const ra_figure_t *f)
{
    return f ? f->title_text : "";
}

void ra_figure_set_title(ra_figure_t *f, const char *title, int playing)
{
    if(f == NULL) return;
    if(title && lv_strcmp(title, f->title_text) != 0) {
        lv_strlcpy(f->title_text, title, sizeof(f->title_text));
        lv_label_set_text(f->title, f->title_text);
    }
    (void)playing;   /* the header names the figure only: no unexplained status icon */
}

int ra_figure_zoom(const ra_figure_t *f) { return f ? f->zoom : 0; }
int ra_figure_fit_zoom(const ra_figure_t *f) { return f ? f->fit : 0; }
int ra_figure_max_zoom(const ra_figure_t *f) { return f ? f->max : 0; }

void ra_figure_set_zoom(ra_figure_t *f, int zoom_q8, int ax, int ay)
{
    if(f == NULL || f->dsc == NULL) return;
    int bx = ax < 0 ? RA_FIG_BODY_W / 2 : clampi(ax, 0, RA_FIG_BODY_W - 1);
    int by = ax < 0 ? RA_FIG_BODY_H / 2 : clampi(ay - RA_FIG_BODY_Y, 0, RA_FIG_BODY_H - 1);
    int fx, fy;
    point_at(f, bx, by, &fx, &fy);
    int z = clampi(zoom_q8, f->fit, f->max);
    if(z == f->zoom) { update_controls(f); return; }
    layout_at(f, z, fx, fy, bx, by);
}

void ra_figure_pan(ra_figure_t *f, int dx, int dy)
{
    if(f == NULL || f->dsc == NULL) return;
    int ox = f->ox, oy = f->oy;
    f->ox += dx;
    f->oy += dy;
    clamp_offsets(f);
    if(f->ox == ox && f->oy == oy) return;
    show(f);
}

void ra_figure_drag(ra_figure_t *f, int phase, int x, int y)
{
    if(f == NULL) return;
    if(phase == RA_FIG_DRAG_BEGIN) {
        f->drag = (f->pinch == 0);
        f->drag_moved = 0;
        f->d_x0 = x; f->d_y0 = y;
        f->d_ox0 = f->ox; f->d_oy0 = f->oy;
        f->pan_applied = 0;
        f->pan_pending = 0;
        return;
    }
    if(!f->drag || f->pinch) return;
    int dx = x - f->d_x0, dy = y - f->d_y0;
    if(!f->drag_moved && dx < RA_FIG_DRAG_SLOP && dx > -RA_FIG_DRAG_SLOP &&
       dy < RA_FIG_DRAG_SLOP && dy > -RA_FIG_DRAG_SLOP) {
        if(phase == RA_FIG_DRAG_END) f->drag = 0;
        return;
    }
    f->drag_moved = 1;
    /* Each pan step resamples the whole view (up to 240x352 px), so moves are
     * applied at most every RA_FIG_PINCH_MS like a pinch: the first move at
     * once, later ones only after the interval (LVGL keeps sending PRESSING
     * while the finger is down, so a held position still lands), the release
     * always. */
    uint32_t now = lv_tick_get();
    if(phase == RA_FIG_DRAG_MOVE && f->pan_applied && (uint32_t)(now - f->pan_last) < RA_FIG_PINCH_MS) {
        f->pan_pending = 1;
        return;
    }
    f->pan_applied = 1;
    f->pan_last = now;
    f->pan_pending = 0;
    ra_figure_pan(f, (f->d_ox0 - dx) - f->ox, (f->d_oy0 - dy) - f->oy);
    if(phase == RA_FIG_DRAG_END) f->drag = 0;
}

void ra_figure_fit(ra_figure_t *f)
{
    if(f == NULL || f->dsc == NULL) return;
    if(f->zoom != f->fit) fig_status(f, "figure fit");
    ra_figure_set_zoom(f, f->fit, -1, -1);
}

void ra_figure_zoom_step(ra_figure_t *f, int dir)
{
    if(f == NULL || f->dsc == NULL) return;
    int z = dir > 0 ? (int)((int32_t)f->zoom * RA_FIG_STEP_Q8 / 256)
                    : (int)((int32_t)f->zoom * 256 / RA_FIG_STEP_Q8);
    if(dir < 0 && z < f->fit + f->fit / 8) z = f->fit;
    fig_status(f, dir > 0 ? "figure zoom in" : "figure zoom out");
    ra_figure_set_zoom(f, z, -1, -1);
}

void ra_figure_pinch(ra_figure_t *f, int phase, int x0, int y0, int x1, int y1)
{
    if(f == NULL || f->dsc == NULL) return;
    int mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
    int d = dist(x0, y0, x1, y1);
    uint32_t now = lv_tick_get();
    if(phase == RA_FIG_PINCH_BEGIN || (!f->pinch && phase == RA_FIG_PINCH_MOVE)) {
        f->pinch = 1;
        f->p_d0 = d > 8 ? d : 8;
        f->p_z0 = f->zoom;
        f->p_last = now;
        f->p_pending = 0;
        f->drag = 0;                    /* the pair replaces any one-finger drag */
        point_at(f, clampi(mx, 0, RA_FIG_BODY_W - 1), clampi(my - RA_FIG_BODY_Y, 0, RA_FIG_BODY_H - 1),
                 &f->p_fx, &f->p_fy);
        fig_status(f, "figure pinch");
        return;
    }
    if(!f->pinch) return;
    int z = (int)((int64_t)f->p_z0 * (d > 1 ? d : 1) / f->p_d0);
    f->p_pending_z = z;
    f->p_pending_mx = mx;
    f->p_pending_my = my;
    f->p_pending = 1;
    if(phase == RA_FIG_PINCH_MOVE && (uint32_t)(now - f->p_last) < RA_FIG_PINCH_MS) return;
    f->p_last = now;
    layout_at(f, f->p_pending_z, f->p_fx, f->p_fy, clampi(mx, 0, RA_FIG_BODY_W - 1),
              clampi(my - RA_FIG_BODY_Y, 0, RA_FIG_BODY_H - 1));
    f->p_pending = 0;
    if(phase == RA_FIG_PINCH_END) {
        f->pinch = 0;
        f->suppress_until = now + RA_FIG_DTAP_MS;
        f->tap_armed = 0;
    }
}

void ra_figure_tap(ra_figure_t *f, int x, int y)
{
    if(f == NULL || f->dsc == NULL || f->pinch) return;
    uint32_t now = lv_tick_get();
    if(f->suppress_until && (int32_t)(f->suppress_until - now) > 0) return;
    int dx = x - f->tap_x, dy = y - f->tap_y;
    if(f->tap_armed && (uint32_t)(now - f->tap_tick) <= RA_FIG_DTAP_MS &&
       dx < RA_FIG_DTAP_PX && dx > -RA_FIG_DTAP_PX && dy < RA_FIG_DTAP_PX && dy > -RA_FIG_DTAP_PX) {
        f->tap_armed = 0;
        fig_status(f, "figure double tap");
        if(f->zoom > f->fit) ra_figure_set_zoom(f, f->fit, x, y);
        else ra_figure_set_zoom(f, f->fit * 2, x, y);
        return;
    }
    f->tap_armed = 1;
    f->tap_tick = now;
    f->tap_x = x;
    f->tap_y = y;
}

lv_obj_t *ra_figure_root(const ra_figure_t *f) { return f ? f->root : NULL; }
lv_obj_t *ra_figure_body(const ra_figure_t *f) { return f ? f->body : NULL; }
lv_obj_t *ra_figure_image(const ra_figure_t *f) { return f ? f->img : NULL; }
lv_obj_t *ra_figure_back_button(const ra_figure_t *f) { return f ? f->back_btn : NULL; }
lv_obj_t *ra_figure_fit_button(const ra_figure_t *f) { return f ? f->fit_btn : NULL; }
lv_obj_t *ra_figure_zoom_in_button(const ra_figure_t *f) { return f ? f->in_btn : NULL; }
lv_obj_t *ra_figure_zoom_out_button(const ra_figure_t *f) { return f ? f->out_btn : NULL; }
const char *ra_figure_message(const ra_figure_t *f) { return f ? f->msg_text : ""; }
lv_obj_t *ra_figure_message_label(const ra_figure_t *f) { return f ? f->msg : NULL; }
int ra_figure_pan_pending(const ra_figure_t *f) { return f ? f->pan_pending : 0; }

/* ---- load pacing ------------------------------------------------------------ */

void ra_figure_pace_reset(ra_figure_pace_t *p, const ra_figure_t *f)
{
    if(p == NULL) return;
    lv_memzero(p, sizeof(*p));
    p->applies = f ? f->applies : 0;
}

int ra_figure_pace(ra_figure_pace_t *p, const ra_figure_t *f, uint32_t spent_us, int prev_slow)
{
    if(p == NULL) return 1;
    uint32_t ap = f ? f->applies : 0;
    int redrew = ap != p->applies;
    p->applies = ap;
    if(spent_us > RA_FIG_FRAME_US) {           /* hard: never past the budget */
        p->skip_budget++;
        return 0;
    }
    if(f != NULL && (f->pinch || (f->drag && f->drag_moved))) {
        p->skip_busy++;                         /* a gesture is redrawing the view */
        return 0;
    }
    if((redrew || prev_slow) && p->busy_run < RA_FIG_SOFT_SKIP_MAX) {
        p->busy_run++;
        p->skip_busy++;
        return 0;
    }
    p->busy_run = 0;
    p->reads++;
    return 1;
}
const lv_image_dsc_t *ra_figure_dsc(const ra_figure_t *f) { return f ? f->dsc : NULL; }
int ra_figure_scroll_x(const ra_figure_t *f) { return f ? f->ox : 0; }
int ra_figure_scroll_y(const ra_figure_t *f) { return f ? f->oy : 0; }
int ra_figure_display_w(const ra_figure_t *f) { return f ? f->disp_w : 0; }
int ra_figure_display_h(const ra_figure_t *f) { return f ? f->disp_h : 0; }
int ra_figure_view_buffer(const ra_figure_t *f) { return (f && f->view_px) ? 1 : 0; }
int ra_figure_pinch_active(const ra_figure_t *f) { return f ? f->pinch : 0; }
uint32_t ra_figure_apply_count(const ra_figure_t *f) { return f ? f->applies : 0; }
