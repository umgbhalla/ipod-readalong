/* ra_comp.c — the component system, see ra_comp.h and docs/ux/components.md. */
#include "ra_comp.h"
#include "ra_layout.h"
#include "ra_depth.h"
#include "ra_present.h"
#include "ra_transition.h"
#include "ra_widgets.h"
#include "lvgl_private.h"   /* layer buffer and clip, event dsc user data, draw tasks */

#define PAL (ra_theme())

/* ---- tokens ------------------------------------------------------------- */

uint32_t ra_comp_hex(ra_color_t role)
{
    const ra_palette_t *p = PAL;
    switch(role) {
        case RA_C_PAPER: return p->paper;
        case RA_C_RAISED: return p->raised;
        case RA_C_SHEET: return p->sheet;
        case RA_C_FLOAT: return p->float_;
        case RA_C_WELL: return p->well;
        case RA_C_LINE: return p->line;
        case RA_C_LINE_STRONG: return p->line_strong;
        case RA_C_INK: return p->ink;
        case RA_C_INK_BODY: return p->ink_body;
        case RA_C_INK_SOFT: return p->ink_soft;
        case RA_C_INK_FAINT: return p->ink_faint;
        case RA_C_ACCENT: return p->accent;
        case RA_C_ACCENT_FILL: return p->accent_fill;
        case RA_C_ACCENT_DOWN: return p->accent_down;
        case RA_C_ON_ACCENT: return p->on_accent;
        case RA_C_MARK_TINT: return p->mark_tint;
        case RA_C_MARK_INK: return p->mark_ink;
        case RA_C_MARK_BAR: return p->mark_bar;
        case RA_C_WARN: return p->warn;
        case RA_C_SHADOW: return p->shadow;
        case RA_C_SCRIM: return p->scrim;
        default: return p->paper;
    }
}

lv_color_t ra_comp_color(ra_color_t role)
{
    return lv_color_hex(ra_comp_hex(role));
}

const lv_font_t *ra_comp_font(ra_type_t t)
{
    switch(t) {
        case RA_T_BOOK: return ra_font_body;
        case RA_T_TITLE: return &ra_font_head20;
        case RA_T_ROW: return &ra_font_body16;
        case RA_T_ROW_SB: return &ra_font_row16sb;
        case RA_T_UI_SB: return &ra_font_ui14sb;
        case RA_T_CAPTION: return &ra_font_cap12;
        case RA_T_OVERLINE: return &ra_font_over11;
        case RA_T_UI:
        default: return &ra_font_ui14;
    }
}

ra_elev_t ra_comp_sink(ra_elev_t e)
{
    return e == RA_E4 || e == RA_E3 ? RA_E1 : RA_E_SUNK;
}

/* Label top for a text baseline (components.md gives baselines). */
static int top_for(int baseline, const lv_font_t *f)
{
    return baseline - ((int)lv_font_get_line_height(f) - (int)f->base_line);
}

/* ---- painters ----------------------------------------------------------- */

static int clamp_r(const lv_area_t *a, int r)
{
    int w = lv_area_get_width(a), h = lv_area_get_height(a);
    if(r > w / 2) r = w / 2;
    if(r > h / 2) r = h / 2;
    return r < 0 ? 0 : r;
}

static void fill(lv_layer_t *l, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t hex, lv_opa_t opa)
{
    lv_area_t a = { x1, y1, x2, y2 };
    ra_depth_fill(l, &a, hex, opa);
}

/* Quarter cells TL, TR, BL, BR of set q (r x r) at the corners of a. */
static void corners4(lv_layer_t *l, const lv_area_t *a, int r, const lv_image_dsc_t *const *q, uint8_t corners,
                     uint32_t hex, lv_opa_t opa)
{
    static const uint8_t bit[4] = { RA_CORNER_TL, RA_CORNER_TR, RA_CORNER_BL, RA_CORNER_BR };
    for(int i = 0; i < 4; i++) {
        if(!(corners & bit[i]) || q[i] == NULL) continue;
        int32_t x = (i & 1) ? a->x2 - r + 1 : a->x1;
        int32_t y = (i & 2) ? a->y2 - r + 1 : a->y1;
        ra_depth_a8(l, q[i], x, y, hex, opa, NULL);
    }
}

void ra_comp_draw_round(lv_layer_t *l, const lv_area_t *a, int radius, uint32_t hex, lv_opa_t opa)
{
    if(l == NULL || a == NULL) return;
    int r = clamp_r(a, radius);
    const ra_corner_t *c = r >= 2 ? ra_depth_corner(r) : NULL;
    if(c == NULL) {
        ra_depth_fill(l, a, hex, opa);
        return;
    }
    r = c->r;
    fill(l, a->x1, a->y1 + r, a->x2, a->y2 - r, hex, opa);
    fill(l, a->x1 + r, a->y1, a->x2 - r, a->y1 + r - 1, hex, opa);
    fill(l, a->x1 + r, a->y2 - r + 1, a->x2 - r, a->y2, hex, opa);
    corners4(l, a, r, c->m, RA_CORNERS_ALL, hex, opa);
}

/* A body fill with only some corners rounded (the others square). */
static void round_some(lv_layer_t *l, const lv_area_t *a, int r, uint8_t corners, uint32_t hex)
{
    const ra_corner_t *c = r >= 2 ? ra_depth_corner(clamp_r(a, r)) : NULL;
    if(c == NULL || corners == 0) {
        ra_depth_fill(l, a, hex, LV_OPA_COVER);
        return;
    }
    r = c->r;
    int top = (corners & (RA_CORNER_TL | RA_CORNER_TR)) != 0;
    int bot = (corners & (RA_CORNER_BL | RA_CORNER_BR)) != 0;
    int32_t ty = top ? a->y1 + r : a->y1, by = bot ? a->y2 - r : a->y2;
    fill(l, a->x1, ty, a->x2, by, hex, LV_OPA_COVER);
    if(top) {
        fill(l, (corners & RA_CORNER_TL) ? a->x1 + r : a->x1, a->y1,
             (corners & RA_CORNER_TR) ? a->x2 - r : a->x2, a->y1 + r - 1, hex, LV_OPA_COVER);
    }
    if(bot) {
        fill(l, (corners & RA_CORNER_BL) ? a->x1 + r : a->x1, a->y2 - r + 1,
             (corners & RA_CORNER_BR) ? a->x2 - r : a->x2, a->y2, hex, LV_OPA_COVER);
    }
    corners4(l, a, r, c->m, corners, hex, LV_OPA_COVER);
}

static void ring_some(lv_layer_t *l, const lv_area_t *a, int r, uint8_t corners, uint32_t hex, lv_opa_t opa)
{
    const ra_corner_t *c = r >= 2 ? ra_depth_corner(clamp_r(a, r)) : NULL;
    int rr = c ? c->r : 0;
    int tl = c && (corners & RA_CORNER_TL), tr = c && (corners & RA_CORNER_TR);
    int bl = c && (corners & RA_CORNER_BL), br = c && (corners & RA_CORNER_BR);
    fill(l, a->x1 + (tl ? rr : 0), a->y1, a->x2 - (tr ? rr : 0), a->y1, hex, opa);
    fill(l, a->x1 + (bl ? rr : 0), a->y2, a->x2 - (br ? rr : 0), a->y2, hex, opa);
    fill(l, a->x1, a->y1 + (tl ? rr : 1), a->x1, a->y2 - (bl ? rr : 1), hex, opa);
    fill(l, a->x2, a->y1 + (tr ? rr : 1), a->x2, a->y2 - (br ? rr : 1), hex, opa);
    if(c) corners4(l, a, rr, c->e, corners, hex, opa);
}

void ra_comp_draw_ring(lv_layer_t *l, const lv_area_t *a, int radius, uint32_t hex, lv_opa_t opa)
{
    if(l && a) ring_some(l, a, radius, RA_CORNERS_ALL, hex, opa);
}

static void rim_top(lv_layer_t *l, const lv_area_t *a, int r, uint8_t corners, uint32_t hex, lv_opa_t opa)
{
    const ra_corner_t *c = r >= 2 ? ra_depth_corner(clamp_r(a, r)) : NULL;
    int rr = c ? c->r : 0;
    int tl = c && (corners & RA_CORNER_TL), tr = c && (corners & RA_CORNER_TR);
    fill(l, a->x1 + (tl ? rr : 0), a->y1, a->x2 - (tr ? rr : 0), a->y1, hex, opa);
    if(c) corners4(l, a, rr, c->h, corners & (RA_CORNER_TL | RA_CORNER_TR), hex, opa);
}

/* The shadow 9-slice of a body: the asset of its elevation whose radius is
 * the body's (clamped to h / 2) or the next larger, never a smaller one. A
 * shadow made for a tighter corner has its dense under-body part reach past
 * a rounder body's curve: a dark wedge outside the shape at each corner (the
 * pressed pill, r 20 on the r 8 shadow). A pill-height asset (fixed h 40)
 * serves only a body of that height. */
static int shadow_kind(ra_elev_t e, int r, uint8_t corners, int h)
{
    if(h > 0 && r > h / 2) r = h / 2;
    switch(e) {
        case RA_E1:
            if(r <= 4) return RA_DS_E1_R4;
            if(r <= 8) return RA_DS_E1_R8;
            if(r <= 12) return RA_DS_E1_R12;
            if(r <= 16 || h != RA_PILL_H) return RA_DS_E1_R16;
            return RA_DS_E1_R20_H40;
        case RA_E2: return RA_DS_E2_R12;
        case RA_E3:
            return ((corners & RA_CORNER_BL) && !(corners & RA_CORNER_TR)) ? RA_DS_E3_R16_LEFT : RA_DS_E3_R16_TOP;
        case RA_E4:
            /* No E4 r16 (the 32 px notice pill): its 21 KB is not worth the
             * sigma-9 blur's sub-pixel corner difference; r12 serves. */
            return (h == RA_PILL_H && r >= RA_R_PILL) ? RA_DS_E4_R20_H40 : RA_DS_E4_R12;
        default: return -1;
    }
}

/* Dark lifts a body's fill with its elevation (components.md 1.2: raised
 * E1 / E2, sheet E3, float E4): a body that sinks a level takes the tone of
 * the level it sinks to, not the one it left. Other roles keep theirs. */
static ra_color_t tone_at(ra_color_t role, ra_elev_t e)
{
    if(role != RA_C_RAISED && role != RA_C_SHEET && role != RA_C_FLOAT) return role;
    return e == RA_E4 ? RA_C_FLOAT : e == RA_E3 ? RA_C_SHEET : RA_C_RAISED;
}

int ra_comp_reach(ra_elev_t e, int radius, uint8_t corners, int h)
{
    int k = shadow_kind(e, radius, corners, h);
    return k < 0 ? 0 : ra_depth_shadow_ext(k);
}

static void body_paint(lv_layer_t *l, const lv_area_t *a, ra_elev_t e, int radius, ra_color_t fill_role,
                       uint8_t corners, int noedge, int thumb)
{
    const ra_palette_t *p = PAL;
    int h = lv_area_get_height(a);
    int k = shadow_kind(e, radius, corners, h);
    if(k >= 0) ra_depth_shadow(l, a, k, p->shadow);
    uint32_t f = e == RA_E_SUNK ? p->well : thumb == 1 && p->dark ? p->float_ : ra_comp_hex(fill_role);
    round_some(l, a, radius, corners, f);
    if(e == RA_E_SUNK) {
        /* the inner top wall of a well: the shadow at 6 % (Dark 16 %) */
        rim_top(l, a, radius, corners, p->shadow, p->dark ? 40 : 15);
        return;
    }
    if(e == RA_E0) return;
    if(!noedge && p->edge_opa) ring_some(l, a, radius, corners, p->edge, p->edge_opa);
    if(p->hi_opa) rim_top(l, a, radius, corners, p->hi, p->hi_opa);
}

void ra_comp_draw_body(lv_layer_t *l, const lv_area_t *a, ra_elev_t e, int radius, ra_color_t fill_role,
                       uint8_t corners)
{
    if(l == NULL || a == NULL) return;
    body_paint(l, a, e, radius, fill_role, corners, 0, 0);
}

void ra_comp_draw_focus(lv_layer_t *l, const lv_area_t *a, int radius)
{
    if(l == NULL || a == NULL) return;
    lv_area_t o = { a->x1 - 4, a->y1 - 4, a->x2 + 4, a->y2 + 4 };
    const ra_focus_t *f = ra_depth_focus_ring(radius + 4);
    int r = f->r;
    uint32_t c = PAL->accent;
    fill(l, o.x1 + r, o.y1, o.x2 - r, o.y1 + 1, c, LV_OPA_COVER);
    fill(l, o.x1 + r, o.y2 - 1, o.x2 - r, o.y2, c, LV_OPA_COVER);
    fill(l, o.x1, o.y1 + r, o.x1 + 1, o.y2 - r, c, LV_OPA_COVER);
    fill(l, o.x2 - 1, o.y1 + r, o.x2, o.y2 - r, c, LV_OPA_COVER);
    corners4(l, &o, r, f->q, RA_CORNERS_ALL, c, LV_OPA_COVER);
}

void ra_comp_draw_progress(lv_layer_t *l, const lv_area_t *a, int permille)
{
    if(l == NULL || a == NULL) return;
    const ra_palette_t *p = PAL;
    ra_comp_draw_round(l, a, RA_R_XS, p->well, LV_OPA_COVER);
    if(permille <= 0) return;
    if(permille > 1000) permille = 1000;
    int w = lv_area_get_width(a);
    int fw = (int)((int64_t)w * permille / 1000);
    int h = lv_area_get_height(a);
    if(fw < h) fw = h;
    lv_area_t f = { a->x1, a->y1, a->x1 + fw - 1, a->y2 };
    ra_comp_draw_round(l, &f, RA_R_XS, p->accent, LV_OPA_COVER);
}

static const ra_depth_prof_t *fade_ramp(int n)
{
    const ra_depth_prof_t *best = &ra_depth_fades[0];
    for(int i = 0; i < RA_FADE_COUNT; i++) {
        if(ra_depth_fades[i].len <= n) best = &ra_depth_fades[i];
    }
    return best;
}

void ra_comp_draw_fade(lv_layer_t *l, const lv_area_t *a, int top)
{
    if(l == NULL || a == NULL) return;
    int n = lv_area_get_height(a);
    const ra_depth_prof_t *f = fade_ramp(n);
    uint32_t c = PAL->paper;
    /* rows outside the ramp's length (n > len) are solid at the edge side */
    int solid = n - f->len;
    for(int i = 0; i < n; i++) {
        int d = i - solid;                    /* index into the ramp, 0 = at the edge */
        lv_opa_t o = d < 0 ? LV_OPA_COVER : f->a[d];
        int32_t y = top ? a->y1 + i : a->y2 - i;
        if(o > LV_OPA_MIN) fill(l, a->x1, y, a->x2, y, c, o);
    }
}

/* ---- object plumbing ----------------------------------------------------- */

/* A body's spec, packed into its draw event's user data (no allocation). */
#define SP_E(s)       ((int)((s) & 7u))
#define SP_R(s)       ((int)(((s) >> 3) & 31u))
#define SP_FILL(s)    ((ra_color_t)(((s) >> 8) & 31u))
#define SP_CORNERS(s) ((uint8_t)(((s) >> 13) & 15u))
#define SP_FLAGS(s)   ((int)(((s) >> 17) & 0xffu))
#define SP_THUMB      0x40     /* flag: segmented thumb (raised Light / float Dark) */
#define SP_PILL       0x80     /* flag: pill (E4 -> E1 when pressed) */
static uintptr_t pack(ra_elev_t e, int r, ra_color_t f, uint8_t corners, int flags)
{
    return (uintptr_t)(((unsigned)e & 7u) | (((unsigned)r & 31u) << 3) | (((unsigned)f & 31u) << 8) |
                       (((unsigned)corners & 15u) << 13) | (((unsigned)flags & 0xffu) << 17));
}

static void plain(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
}

lv_obj_t *ra_comp_box(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    plain(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    return o;
}

/* The pressed look (delayed press, ra_widgets.h): DOWN or the hold-over. */
static int is_sunk(const lv_obj_t *o)
{
    return ra_w_sunk(o);
}

static void body_cb(lv_event_t *e);

static lv_event_dsc_t *body_dsc(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_event_count(o);
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(o, i);
        if(d && lv_event_dsc_get_cb(d) == body_cb) return d;
    }
    return NULL;
}

static void body_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    uintptr_t s = (uintptr_t)lv_event_get_user_data(e);
    ra_elev_t el = (ra_elev_t)SP_E(s);
    int r = SP_R(s), flags = SP_FLAGS(s);
    uint8_t corners = SP_CORNERS(s);
    if(lv_event_get_code(e) == LV_EVENT_STATE_CHANGED) {
        /* Drawn from the state, not from a style: redraw on any change. */
        lv_obj_invalidate(o);
        return;
    }
    if(lv_event_get_code(e) == LV_EVENT_REFR_EXT_DRAW_SIZE) {
        int32_t ext = ra_comp_reach(el, r, corners, lv_obj_get_height(o));
        if(ext < 4) ext = 4;                     /* the focus ring */
        lv_event_set_ext_draw_size(e, ext);
        return;
    }
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int sunk = is_sunk(o);
    int on = lv_obj_has_state(o, LV_STATE_CHECKED);
    if((flags & RA_B_SELECT) && !on) {
        /* an unselected segment: only the pressed patch (well 8 % toward ink) */
        if(sunk) ra_comp_draw_round(l, &a, r, PAL->ink, 20);
    }
    else if((flags & RA_B_ROW) && el == RA_E0) {
        if(sunk) {
            lv_area_t w = { a.x1 + 4, a.y1, a.x2 - 4, a.y2 };
            body_paint(l, &w, RA_E_SUNK, RA_R_M, RA_C_WELL, RA_CORNERS_ALL, 1, 0);
        }
    }
    else {
        ra_elev_t de = el;
        if(sunk && (flags & (RA_B_PRESS | RA_B_SELECT))) de = (flags & RA_B_SELECT) ? RA_E0 : ra_comp_sink(el);
        int thumb = (flags & SP_THUMB) ? 1 : (flags & SP_PILL) ? 2 : 0;
        ra_color_t fr = de != el && de != RA_E_SUNK ? tone_at(SP_FILL(s), de) : SP_FILL(s);
        if(de == RA_E0 && thumb) body_paint(l, &a, RA_E0, r, RA_C_RAISED, corners, 1, 1);
        else body_paint(l, &a, de, r, fr, corners, (flags & RA_B_NOEDGE) != 0, thumb);
    }
    if(lv_obj_has_state(o, LV_STATE_FOCUS_KEY)) ra_comp_draw_focus(l, &a, r);
}

static void sink_style(lv_obj_t *o)
{
    lv_obj_set_style_translate_y(o, 1, RA_W_STATE_DOWN);
    lv_obj_set_style_translate_y(o, 1, RA_W_STATE_HELD);
}

static lv_obj_t *body_obj(lv_obj_t *parent, int x, int y, int w, int h, uintptr_t spec, int clickable)
{
    lv_obj_t *o = clickable ? lv_button_create(parent) : lv_obj_create(parent);
    plain(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_add_event_cb(o, body_cb, LV_EVENT_DRAW_MAIN_BEGIN, (void *)spec);
    lv_obj_add_event_cb(o, body_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, (void *)spec);
    lv_obj_add_event_cb(o, body_cb, LV_EVENT_STATE_CHANGED, (void *)spec);
    lv_obj_refresh_ext_draw_size(o);
    if(clickable) {
        lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
        ra_w_press_events(o);
        ra_w_follow_state(o);
    }
    return o;
}

void ra_comp_paint(lv_obj_t *o, ra_elev_t e, int radius, ra_color_t fill_role, uint8_t corners, int flags)
{
    if(o == NULL) return;
    uintptr_t spec = pack(e, radius, fill_role, corners, flags);
    lv_obj_add_event_cb(o, body_cb, LV_EVENT_DRAW_MAIN_BEGIN, (void *)spec);
    lv_obj_add_event_cb(o, body_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, (void *)spec);
    lv_obj_add_event_cb(o, body_cb, LV_EVENT_STATE_CHANGED, (void *)spec);
    lv_obj_refresh_ext_draw_size(o);
}

lv_obj_t *ra_comp_body(lv_obj_t *parent, int x, int y, int w, int h, ra_elev_t e, int radius, ra_color_t fill_role,
                       uint8_t corners, int flags)
{
    return body_obj(parent, x, y, w, h, pack(e, radius, fill_role, corners, flags),
                    (flags & (RA_B_PRESS | RA_B_ROW | RA_B_SELECT)) != 0);
}

void ra_comp_body_set(lv_obj_t *body, ra_elev_t e, ra_color_t fill_role)
{
    lv_event_dsc_t *d = body ? body_dsc(body) : NULL;
    if(d == NULL) return;
    uintptr_t s = (uintptr_t)lv_event_dsc_get_user_data(d);
    uintptr_t n = pack(e, SP_R(s), fill_role, SP_CORNERS(s), SP_FLAGS(s));
    if(n == s) return;
    uint32_t cnt = lv_obj_get_event_count(body);
    for(uint32_t i = 0; i < cnt; i++) {
        lv_event_dsc_t *x = lv_obj_get_event_dsc(body, i);
        if(x && lv_event_dsc_get_cb(x) == body_cb) x->user_data = (void *)n;
    }
    lv_obj_refresh_ext_draw_size(body);
    lv_obj_invalidate(body);
}

lv_obj_t *ra_comp_label(lv_obj_t *parent, int x, int y, int w, int h, const char *text, ra_type_t t,
                        ra_color_t role, lv_label_long_mode_t mode, lv_text_align_t align)
{
    lv_obj_t *l = ra_w_label(parent, x, y, w, h, text, ra_comp_font(t), ra_comp_hex(role), mode, align);
    sink_style(l);
    return l;
}

lv_obj_t *ra_comp_icon(lv_obj_t *parent, int x, int y, int icon, int px, ra_color_t role)
{
    lv_obj_t *im = ra_w_icon(parent, x, y, icon, px, ra_comp_hex(role));
    sink_style(im);
    return im;
}

lv_obj_t *ra_comp_overline(lv_obj_t *parent, int x, int y, int w, const char *caps)
{
    const lv_font_t *f = ra_comp_font(RA_T_OVERLINE);
    lv_obj_t *l = ra_comp_label(parent, x, y, w, lv_font_get_line_height(f), caps, RA_T_OVERLINE, RA_C_INK_SOFT,
                                LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_letter_space(l, 1, 0);   /* tracking +0.8 px */
    return l;
}

/* ---- components ------------------------------------------------------------- */

lv_obj_t *ra_comp_page(lv_obj_t *parent, int x, int y, int w, int h)
{
    /* E0 paper: a plain square fill (LVGL's), restyled with the tree */
    lv_obj_t *p = ra_comp_box(parent, x, y, w, h);
    lv_obj_set_style_bg_color(p, ra_comp_color(RA_C_PAPER), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    return p;
}

static void header_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    int raised = (int)(intptr_t)lv_event_get_user_data(e);
    int len;
    const uint8_t *prof = ra_depth_profile_lvl(1, RA_DEPTH_DOWN, ra_depth_set(), &len);
    if(lv_event_get_code(e) == LV_EVENT_REFR_EXT_DRAW_SIZE) {
        lv_event_set_ext_draw_size(e, len);
        return;
    }
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const ra_palette_t *p = PAL;
    ra_depth_fill(l, &a, p->paper, LV_OPA_COVER);
    if(!raised) return;
    for(int i = 0; i < len; i++) {
        lv_opa_t op = prof[i];
        if(op > LV_OPA_MIN) fill(l, a.x1, a.y2 + 1 + i, a.x2, a.y2 + 1 + i, p->shadow, op);
    }
}

lv_obj_t *ra_comp_header(lv_obj_t *parent, int w, int margin, const char *title, const char *meta,
                         lv_obj_t **out_title, lv_obj_t **out_meta)
{
    lv_obj_t *h = ra_comp_box(parent, 0, 0, w, RA_COMP_HEADER_H);
    lv_obj_add_event_cb(h, header_cb, LV_EVENT_DRAW_MAIN_BEGIN, (void *)0);
    lv_obj_add_event_cb(h, header_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, (void *)0);
    lv_obj_refresh_ext_draw_size(h);
    const lv_font_t *tf = ra_comp_font(RA_T_TITLE), *mf = ra_comp_font(RA_T_UI);
    int tl = (int)lv_font_get_line_height(tf), ml = (int)lv_font_get_line_height(mf);
    lv_obj_t *t = ra_comp_label(h, margin, top_for(30, tf), w - 2 * margin - 96, tl, title, RA_T_TITLE, RA_C_INK,
                                LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *m = ra_comp_label(h, w - margin - 96, top_for(29, mf), 96, ml, meta ? meta : "", RA_T_UI,
                                RA_C_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    if(out_title) *out_title = t;
    if(out_meta) *out_meta = m;
    return h;
}

lv_obj_t *ra_comp_header_back(lv_obj_t *header)
{
    if(header == NULL) return NULL;
    lv_obj_t *t = lv_obj_get_child(header, 0);       /* the title (child 0) */
    lv_obj_t *b = ra_w_button(header, 0, 0, RA_COMP_HEADER_H, RA_COMP_HEADER_H);
    lv_obj_t *im = ra_w_icon(b, (RA_COMP_HEADER_H - 20) / 2, (RA_COMP_HEADER_H - 20) / 2, RA_ICON_BACK, 20, PAL->accent);
    ra_w_icon_states(im, PAL->accent, PAL->on_accent);
    ra_w_pressable(b, PAL->accent_fill);
    if(t) {
        /* The title moves right of the arrow and keeps its whole word: it
         * may use the meta's room when its text needs it (titles are short;
         * the meta is right-aligned and empty on the list screens). */
        int32_t x = lv_obj_get_style_x(t, LV_PART_MAIN), w = lv_obj_get_style_width(t, LV_PART_MAIN);
        int32_t hw = lv_obj_get_style_width(header, LV_PART_MAIN), room = hw - RA_COMP_HEADER_H - x;
        int32_t want = w - (RA_COMP_HEADER_H - x), tw = ra_w_text_w(lv_label_get_text(t), lv_obj_get_style_text_font(t, 0)) + 2;
        lv_obj_t *m = lv_obj_get_child(header, 1);
        if(m && lv_label_get_text(m)[0] == 0) want = room;      /* a title that can change (Contents, Bookmarks) */
        else if(want < tw) want = tw < room ? tw : room;
        lv_obj_set_x(t, RA_COMP_HEADER_H);
        lv_obj_set_width(t, want);
    }
    return b;
}

void ra_comp_header_raise(lv_obj_t *header, int raised)
{
    if(header == NULL) return;
    raised = raised ? 1 : 0;
    uint32_t n = lv_obj_get_event_count(header);
    int changed = 0;
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(header, i);
        if(d && lv_event_dsc_get_cb(d) == header_cb && (int)(intptr_t)d->user_data != raised) {
            d->user_data = (void *)(intptr_t)raised;
            changed = 1;
        }
    }
    if(changed) lv_obj_invalidate(header);
}

lv_obj_t *ra_comp_section(lv_obj_t *parent, int x, int y, const char *caps)
{
    const lv_font_t *f = ra_comp_font(RA_T_OVERLINE);
    return ra_comp_overline(parent, x, top_for(y + 12, f), 200, caps);
}

lv_obj_t *ra_comp_row(lv_obj_t *parent, int x, int y, int w, int h, const ra_row_t *r, ra_row_parts_t *out)
{
    lv_obj_t *row = ra_comp_body(parent, x, y, w, h, RA_E0, RA_R_M, RA_C_PAPER, RA_CORNERS_ALL, RA_B_ROW);
    const lv_font_t *ui = ra_comp_font(RA_T_UI), *rf = ra_comp_font(RA_T_ROW);
    int uh = (int)lv_font_get_line_height(ui), rh = (int)lv_font_get_line_height(rf);
    int base = h / 2 + 6;                 /* 44 -> 28 / 48 -> 30, the specs' baselines */
    lv_obj_t *lead = NULL, *title, *trail = NULL;
    int tx = 44;
    if(r->icon >= 0) {
        int px = r->icon_px > 0 ? r->icon_px : 20;
        lead = ra_comp_icon(row, 20, (h - px) / 2, r->icon, px, RA_C_INK_SOFT);
        tx = px >= 24 ? 56 : 44;
    }
    else if(r->number > 0) {
        char nb[8];
        lv_snprintf(nb, sizeof nb, "%d", r->number);
        lead = ra_comp_label(row, 20, top_for(base, ui), 22, uh, nb, RA_T_UI, RA_C_INK_FAINT,
                             LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    }
    else tx = 20;
    int right = w - 20;
    if(r->chevron) {
        trail = ra_comp_icon(row, w - 36, (h - 16) / 2, RA_ICON_CHEVRON_RIGHT, 16, RA_C_INK_FAINT);
        right = w - 40;
    }
    else if(r->trail) {
        int tw = ra_w_text_w(r->trail, ui) + 1;
        if(tw > 96) tw = 96;
        trail = ra_comp_label(row, w - 20 - tw, top_for(base, ui), tw, uh, r->trail, RA_T_UI, RA_C_INK_SOFT,
                              LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
        right = w - 20 - tw - 8;
    }
    title = ra_comp_label(row, tx, top_for(base, rf), right - tx, rh, r->title ? r->title : "", RA_T_ROW, RA_C_INK,
                          LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    if(out) {
        out->row = row;
        out->lead = lead;
        out->title = title;
        out->trail = trail;
    }
    return row;
}

/* ---- segmented ------------------------------------------------------------- */

static void swatch_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    int accent = (int)(intptr_t)lv_event_get_user_data(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const ra_palette_t *p = ra_theme_palette_ex(ra_theme_get(), accent);
    ra_comp_draw_round(lv_event_get_layer(e), &a, 6, p->accent_fill, LV_OPA_COVER);
}

lv_obj_t *ra_comp_segmented(lv_obj_t *parent, int x, int y, int w, int heading_x, const char *heading,
                            const char *const *labels, int n, const uint32_t *swatch, lv_obj_t **segs,
                            lv_obj_t **out_heading)
{
    lv_obj_t *g = ra_comp_box(parent, x, y, w, RA_COMP_SEG_TRACK_Y + RA_COMP_SEG_TRACK_H);
    const lv_font_t *sb = ra_comp_font(RA_T_UI_SB), *ui = ra_comp_font(RA_T_UI);
    lv_obj_t *hd = ra_comp_label(g, heading_x - x, top_for(14, sb), w - (heading_x - x), (int)lv_font_get_line_height(sb),
                                 heading, RA_T_UI_SB, RA_C_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    if(out_heading) *out_heading = hd;
    lv_obj_t *track = ra_comp_body(g, 0, RA_COMP_SEG_TRACK_Y, w, RA_COMP_SEG_TRACK_H, RA_E_SUNK, RA_R_TRACK, RA_C_WELL,
                                   RA_CORNERS_ALL, 0);
    lv_obj_add_flag(track, LV_OBJ_FLAG_EVENT_BUBBLE);
    if(n < 1) n = 1;
    if(n > 8) n = 8;
    int inner = w - 4;
    /* Even split, unless a label (SemiBold, as when selected) needs more:
     * then each gets its own width plus an even share of what is left. */
    int nat[8], sum = 0, even = 1, pad = 16;
    for(int i = 0; i < n; i++) {
        nat[i] = ra_w_text_w(labels[i], sb) + (swatch ? 18 : 0);
        sum += nat[i];
        if(nat[i] + 4 > inner / n) even = 0;   /* even split while every label fits its share */
    }
    /* Measured otherwise: the padding shrinks before any label would clip
     * (".andscape"), and no segment is narrower than a 44 px target
     * (32 + its 2 x 6 px of click area). */
    if(sum + n * pad > inner) pad = sum < inner ? (inner - sum) / n : 0;
    sum = 0;
    for(int i = 0; i < n; i++) {
        nat[i] += pad;
        if(nat[i] < 32) nat[i] = 32;
        sum += nat[i];
    }
    int edge[9];
    edge[0] = 0;
    for(int i = 0; i < n; i++) {
        if(even || sum > inner) edge[i + 1] = inner * (i + 1) / n;
        else edge[i + 1] = edge[i] + nat[i] + (inner - sum) * (i + 1) / n - (inner - sum) * i / n;
    }
    for(int i = 0; i < n; i++) {
        int sx = 2 + edge[i], ex = 2 + edge[i + 1];
        lv_obj_t *s = body_obj(track, sx, 2, ex - sx, RA_COMP_SEG_TRACK_H - 4,
                               pack(RA_E1, RA_R_M, RA_C_RAISED, RA_CORNERS_ALL, RA_B_SELECT | SP_THUMB), 1);
        lv_obj_add_flag(s, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(s, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_ext_click_area(s, 6);         /* 32 + 2 x 6 = a 44 px target */
        int lw = ra_w_text_w(labels[i], sb);
        int sw = swatch ? 12 + 6 : 0;
        int cw = lw + sw, cx = (ex - sx - cw) / 2;
        if(cx < 2) cx = 2;
        /* label box full width of the text area: SemiBold when selected */
        /* A label wider than its segment (only when the words cannot all
         * fit) ends in "…" rather than losing its first letters. */
        ra_comp_label(s, swatch ? cx + sw : 1, top_for(21, ui), swatch ? lw + 4 : ex - sx - 2,
                      (int)lv_font_get_line_height(ui), labels[i], RA_T_UI, RA_C_INK_SOFT,
                      lw > ex - sx - 2 ? LV_LABEL_LONG_MODE_DOTS : LV_LABEL_LONG_MODE_CLIP,
                      swatch ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER);
        if(swatch) {
            lv_obj_t *d = ra_comp_box(s, cx, (RA_COMP_SEG_TRACK_H - 4 - 12) / 2, 12, 12);
            lv_obj_add_event_cb(d, swatch_cb, LV_EVENT_DRAW_MAIN_BEGIN, (void *)(intptr_t)i);
            sink_style(d);
            (void)swatch;
        }
        if(segs) segs[i] = s;
    }
    return g;
}

int ra_comp_is_segment(const lv_obj_t *o)
{
    lv_event_dsc_t *d = o ? body_dsc((lv_obj_t *)o) : NULL;
    return d && (SP_FLAGS((uintptr_t)lv_event_dsc_get_user_data(d)) & RA_B_SELECT) != 0;
}

int ra_comp_seg_select(lv_obj_t *seg, int on)
{
    if(seg == NULL) return 0;
    int changed = ra_w_set_checked(seg, on);
    uint32_t n = lv_obj_get_child_count(seg);
    for(uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(seg, (int32_t)i);
        if(!lv_obj_check_type(c, &lv_label_class)) continue;
        const lv_font_t *want = ra_comp_font(on ? RA_T_UI_SB : RA_T_UI);
        uint32_t col = on ? PAL->ink : PAL->ink_soft;
        if(lv_obj_get_style_text_font(c, 0) != want) {
            lv_obj_set_style_text_font(c, want, 0);
            changed = 1;
        }
        if(!lv_color_eq(lv_obj_get_style_text_color(c, 0), lv_color_hex(col))) {
            lv_obj_set_style_text_color(c, lv_color_hex(col), 0);
            changed = 1;
        }
    }
    return changed;
}

/* ---- card, progress, ribbon, sheet ---------------------------------------- */

lv_obj_t *ra_comp_card(lv_obj_t *parent, int x, int y, int w, int h)
{
    return ra_comp_body(parent, x, y, w, h, RA_E2, RA_R_L, RA_C_RAISED, RA_CORNERS_ALL, RA_B_PRESS);
}

static void progress_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    ra_comp_draw_progress(lv_event_get_layer(e), &a, (int)(intptr_t)lv_event_get_user_data(e));
}

lv_obj_t *ra_comp_progress(lv_obj_t *parent, int x, int y, int w)
{
    lv_obj_t *b = ra_comp_box(parent, x, y, w, 4);
    lv_obj_add_event_cb(b, progress_cb, LV_EVENT_DRAW_MAIN_BEGIN, (void *)0);
    sink_style(b);
    return b;
}

void ra_comp_progress_set(lv_obj_t *bar, int permille)
{
    if(bar == NULL) return;
    if(permille < 0) permille = 0;
    if(permille > 1000) permille = 1000;
    uint32_t n = lv_obj_get_event_count(bar);
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(bar, i);
        if(d && lv_event_dsc_get_cb(d) == progress_cb && (int)(intptr_t)d->user_data != permille) {
            int old = (int)(intptr_t)d->user_data;
            d->user_data = (void *)(intptr_t)permille;
            int w = lv_obj_get_width(bar);
            if(old * w / 1000 != permille * w / 1000) lv_obj_invalidate(bar);
        }
    }
}

static void ribbon_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    ra_comp_draw_round(lv_event_get_layer(e), &a, 2, PAL->mark_bar, LV_OPA_COVER);
}

lv_obj_t *ra_comp_ribbon(lv_obj_t *parent, int x, int y, int h)
{
    lv_obj_t *b = ra_comp_box(parent, x, y, 3, h);
    lv_obj_add_event_cb(b, ribbon_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    return b;
}

static void grabber_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    ra_comp_draw_round(lv_event_get_layer(e), &a, RA_R_XS, PAL->line_strong, 140);   /* 55 % */
}

lv_obj_t *ra_comp_sheet(lv_obj_t *parent, int x, int y, int w, int h, int from)
{
    uint8_t corners = from == RA_SHEET_RIGHT ? (RA_CORNER_TL | RA_CORNER_BL) : (RA_CORNER_TL | RA_CORNER_TR);
    lv_obj_t *s = ra_comp_body(parent, x, y, w, h, RA_E3, RA_R_XL, RA_C_SHEET, corners, 0);
    lv_obj_t *g = from == RA_SHEET_RIGHT ? ra_comp_box(s, 8, (h - 36) / 2, 4, 36) : ra_comp_box(s, (w - 36) / 2, 8, 36, 4);
    lv_obj_add_event_cb(g, grabber_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    return s;
}

/* ---- buttons ------------------------------------------------------------------ */

static void icon_btn_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    int kind = (int)(intptr_t)lv_event_get_user_data(e);
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const ra_palette_t *p = PAL;
    int sunk = is_sunk(o), off = lv_obj_has_state(o, LV_STATE_DISABLED);
    if(kind == RA_BTN_PRIMARY) {
        lv_area_t d = { a.x1 + 4, a.y1 + 4, a.x2 - 4, a.y2 - 4 };
        ra_comp_draw_round(l, &d, RA_R_PILL, off ? p->well : sunk ? p->accent_down : p->accent_fill, LV_OPA_COVER);
    }
    else if(sunk) {
        lv_area_t w = { a.x1 + 2, a.y1 + 2, a.x2 - 2, a.y2 - 2 };
        body_paint(l, &w, RA_E_SUNK, RA_R_L, RA_C_WELL, RA_CORNERS_ALL, 1, 0);
    }
    if(lv_obj_has_state(o, LV_STATE_FOCUS_KEY)) ra_comp_draw_focus(l, &a, RA_R_PILL);
}

lv_obj_t *ra_comp_icon_button(lv_obj_t *parent, int x, int y, int icon, int kind, lv_obj_t **out_icon)
{
    int sz = kind == RA_BTN_PRIMARY ? 48 : 44;
    lv_obj_t *b = lv_button_create(parent);
    plain(b);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, sz, sz);
    lv_obj_add_event_cb(b, icon_btn_cb, LV_EVENT_DRAW_MAIN_BEGIN, (void *)(intptr_t)kind);
    ra_w_press_events(b);
    ra_w_follow_state(b);
    int px = kind == RA_BTN_PRIMARY ? 16 : 24;
    lv_obj_t *im = ra_comp_icon(b, (sz - px) / 2, (sz - px) / 2, icon, px,
                                kind == RA_BTN_PRIMARY ? RA_C_ON_ACCENT : RA_C_INK_SOFT);
    if(out_icon) *out_icon = im;
    return b;
}

lv_obj_t *ra_comp_text_button(lv_obj_t *parent, int x, int y, int w, const char *label, lv_obj_t **out_label)
{
    lv_obj_t *b = ra_comp_body(parent, x, y, w, 40, RA_E1, RA_R_M, RA_C_RAISED, RA_CORNERS_ALL, RA_B_PRESS);
    const lv_font_t *f = ra_comp_font(RA_T_UI_SB);
    lv_obj_t *l = ra_comp_label(b, 4, top_for(25, f), w - 8, (int)lv_font_get_line_height(f), label, RA_T_UI_SB,
                                RA_C_ACCENT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    if(out_label) *out_label = l;
    return b;
}

int ra_comp_pressed_shape(lv_obj_t *o, lv_area_t *area, int *radius, ra_elev_t *elev)
{
    if(o == NULL || area == NULL || radius == NULL || elev == NULL) return 0;
    lv_obj_get_coords(o, area);
    lv_event_dsc_t *d = body_dsc(o);
    if(d != NULL) {
        uintptr_t s = (uintptr_t)lv_event_dsc_get_user_data(d);
        int flags = SP_FLAGS(s), r = SP_R(s);
        ra_elev_t el = (ra_elev_t)SP_E(s);
        if((flags & RA_B_SELECT) && !lv_obj_has_state(o, LV_STATE_CHECKED)) {
            *radius = r;
            *elev = RA_E0;                       /* the patch */
            return 1;
        }
        if((flags & RA_B_ROW) && el == RA_E0) {
            area->x1 += 4;
            area->x2 -= 4;
            *radius = RA_R_M;
            *elev = RA_E_SUNK;
            return 1;
        }
        if(!(flags & (RA_B_PRESS | RA_B_SELECT))) return 0;
        *radius = r;
        *elev = (flags & RA_B_SELECT) ? RA_E0 : ra_comp_sink(el);
        return 1;
    }
    uint32_t n = lv_obj_get_event_count(o);
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *x = lv_obj_get_event_dsc(o, i);
        if(x == NULL || lv_event_dsc_get_cb(x) != icon_btn_cb) continue;
        int kind = (int)(intptr_t)lv_event_dsc_get_user_data(x);
        int in = kind == RA_BTN_PRIMARY ? 4 : 2;
        area->x1 += in; area->y1 += in; area->x2 -= in; area->y2 -= in;
        *radius = kind == RA_BTN_PRIMARY ? RA_R_PILL : RA_R_L;
        *elev = kind == RA_BTN_PRIMARY ? RA_E0 : RA_E_SUNK;
        return 1;
    }
    if(ra_w_well_shape(o, area, radius)) {
        *elev = RA_E_SUNK;
        return 1;
    }
    ra_comp_shape_t q;
    lv_memset(&q, 0, sizeof(q));
    q.area = *area;
    lv_obj_send_event(o, (lv_event_code_t)ra_comp_shape_event(), &q);
    if(!q.ok) return 0;
    *area = q.area;
    *radius = q.radius;
    *elev = q.elev;
    return 1;
}

uint32_t ra_comp_shape_event(void)
{
    static uint32_t id;
    if(id == 0) id = lv_event_register_id();
    return id;
}

/* ---- pill ---------------------------------------------------------------------- */

typedef struct {
    int kind;
    int parent_w;
} pill_meta_t;

static lv_obj_t *pill_child(lv_obj_t *pill, int i)
{
    return lv_obj_get_child(pill, i);
}

lv_obj_t *ra_comp_pill(lv_obj_t *parent, int parent_w, int y)
{
    lv_obj_t *p = body_obj(parent, (parent_w - 120) / 2, y, 120, RA_PILL_H,
                           pack(RA_E4, RA_R_PILL, RA_C_FLOAT, RA_CORNERS_ALL, RA_B_PRESS | SP_PILL), 1);
    lv_obj_set_ext_click_area(p, 4);                    /* hit >= 48 tall */
    /* The state glyph is a status, never a button: no disc, no ring, the
     * play triangle while the voice plays, the pause bars while it waits
     * (a physical key or the drawer changes it). */
    lv_obj_t *disc = ra_comp_box(p, 6, 6, 28, 28);       /* child 0: the glyph's box */
    ra_comp_icon(disc, 6, 6, RA_ICON_PAUSE, 16, RA_C_INK_SOFT);             /* child 0 of disc */
    const lv_font_t *sb = ra_comp_font(RA_T_UI_SB), *ui = ra_comp_font(RA_T_UI);
    ra_comp_label(p, 44, top_for(25, sb), 40, (int)lv_font_get_line_height(sb), "", RA_T_UI_SB, RA_C_INK,
                  LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);                     /* child 1: percent */
    ra_comp_label(p, 90, top_for(25, ui), 100, (int)lv_font_get_line_height(ui), "", RA_T_UI, RA_C_INK_SOFT,
                  LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);                     /* child 2: time left */
    lv_obj_set_user_data(p, (void *)(intptr_t)(parent_w | (0x7f << 16)));
    return p;
}

static int32_t float_x(int32_t parent_w, int32_t w)
{
    return ra_layout()->land ? parent_w - w - RA_COMP_FLOAT_RIGHT : (parent_w - w) / 2;
}

void ra_comp_pill_place(lv_obj_t *pill, int parent_w, int y)
{
    if(pill == NULL) return;
    intptr_t ud = (intptr_t)lv_obj_get_user_data(pill);
    lv_obj_set_user_data(pill, (void *)(intptr_t)((ud & ~(intptr_t)0xffff) | (parent_w & 0xffff)));
    lv_obj_set_pos(pill, float_x(parent_w, lv_obj_get_style_width(pill, LV_PART_MAIN)), y);
}

int ra_comp_pill_kind(const lv_obj_t *pill)
{
    if(pill == NULL) return -1;
    int k = (int)(((intptr_t)lv_obj_get_user_data((lv_obj_t *)pill) >> 16) & 0x7f);
    return k == 0x7f ? -1 : k;
}

static int set_x(lv_obj_t *o, int32_t x)
{
    if(lv_obj_get_style_x(o, LV_PART_MAIN) == x) return 0;
    lv_obj_set_x(o, x);
    return 1;
}

static int set_w(lv_obj_t *o, int32_t w)
{
    if(lv_obj_get_style_width(o, LV_PART_MAIN) == w) return 0;
    lv_obj_set_width(o, w);
    return 1;
}

static int set_text(lv_obj_t *l, const char *t)
{
    const char *cur = lv_label_get_text(l);
    if(t == NULL) t = "";
    if(cur && lv_strcmp(cur, t) == 0) return 0;
    lv_label_set_text(l, t);
    return 1;
}

static int set_color(lv_obj_t *o, int img, uint32_t hex)
{
    lv_color_t c = lv_color_hex(hex);
    lv_color_t cur = img ? lv_obj_get_style_image_recolor(o, 0) : lv_obj_get_style_text_color(o, 0);
    if(lv_color_eq(cur, c)) return 0;
    if(img) lv_obj_set_style_image_recolor(o, c, 0);
    else lv_obj_set_style_text_color(o, c, 0);
    return 1;
}

int ra_comp_pill_set(lv_obj_t *pill, const ra_pill_state_t *s)
{
    if(pill == NULL || s == NULL) return 0;
    intptr_t ud = (intptr_t)lv_obj_get_user_data(pill);
    int pw = (int)(ud & 0xffff), old = (int)((ud >> 16) & 0x7f);
    const ra_palette_t *p = PAL;
    lv_obj_t *disc = pill_child(pill, 0), *pct = pill_child(pill, 1), *left = pill_child(pill, 2);
    lv_obj_t *glyph = lv_obj_get_child(disc, 0);
    int w = 0;
    if(s->kind != old) {
        w++;
        lv_obj_set_user_data(pill, (void *)(intptr_t)(pw | (s->kind << 16)));
    }
    int icon = s->kind == RA_PILL_PLAYING ? RA_ICON_PLAY : s->kind == RA_PILL_BROWSING ? RA_ICON_NOW_READING :
               s->kind == RA_PILL_NO_AUDIO ? RA_ICON_AUDIO_OFF : RA_ICON_PAUSE;
    uint32_t gc = s->kind == RA_PILL_PLAYING || s->kind == RA_PILL_BROWSING ? p->accent :
                  s->kind == RA_PILL_NO_AUDIO ? p->ink_faint : p->ink_soft;
    w += ra_w_icon_set(glyph, icon, 16);
    w += set_color(glyph, 1, gc);
    w += set_x(glyph, icon == RA_ICON_PLAY ? 7 : 6);           /* the play triangle's optical centre */
    const lv_font_t *sb = ra_comp_font(RA_T_UI_SB), *ui = ra_comp_font(RA_T_UI);
    int pw_txt, lw = 0, width;
    if(s->kind == RA_PILL_BROWSING) {
        w += set_text(pct, "Back");
        w += set_color(pct, 0, p->accent);
        w += set_text(left, "");
        pw_txt = ra_w_text_w("Back", sb);
        width = 6 + 28 + 8 + pw_txt + 16;
        w += set_x(pct, 6 + 28 + 8);
    }
    else {
        w += set_text(pct, s->pct);
        w += set_color(pct, 0, p->ink);
        const char *lt = s->kind == RA_PILL_NO_AUDIO ? "" : s->left;
        w += set_text(left, lt);
        pw_txt = ra_w_text_w(s->pct ? s->pct : "", sb);
        lw = (lt && lt[0]) ? ra_w_text_w(lt, ui) : 0;
        width = 6 + 28 + 10 + pw_txt + (lw ? 8 + lw : 0) + 16;
        w += set_x(pct, 6 + 28 + 10);
        w += set_x(left, 6 + 28 + 10 + pw_txt + 8);
    }
    w += set_w(pct, pw_txt + 2);
    w += set_w(left, lw + 2);
    w += set_w(pill, width);
    w += set_x(pill, float_x(pw, width));
    return w;
}

/* ---- toast, scrim ----------------------------------------------------------------- */

lv_obj_t *ra_comp_toast(lv_obj_t *parent, int x, int y, int w, int h, ra_toast_parts_t *out)
{
    lv_obj_t *t = ra_comp_body(parent, x, y, w, h, RA_E4, RA_R_L, RA_C_FLOAT, RA_CORNERS_ALL, RA_B_PRESS);
    const lv_font_t *sb = ra_comp_font(RA_T_UI_SB), *ui = ra_comp_font(RA_T_UI);
    int two = h >= 64;
    lv_obj_t *ic = ra_comp_icon(t, 12, (h - 20) / 2, RA_ICON_WARNING, 20, RA_C_WARN);
    lv_obj_t *l1 = ra_comp_label(t, 44, top_for(two ? 27 : 29, sb), w - 56, (int)lv_font_get_line_height(sb), "",
                                 RA_T_UI_SB, RA_C_INK, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *l2 = ra_comp_label(t, 44, top_for(47, ui), w - 56, (int)lv_font_get_line_height(ui), "", RA_T_UI,
                                 RA_C_INK_SOFT, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    if(!two) lv_obj_add_flag(l2, LV_OBJ_FLAG_HIDDEN);
    if(out) {
        out->body = t;
        out->icon = ic;
        out->l1 = l1;
        out->l2 = l2;
    }
    return t;
}

void ra_comp_toast_set(ra_toast_parts_t *t, int kind, const char *l1, const char *l2)
{
    if(t == NULL || t->body == NULL) return;
    const ra_palette_t *p = PAL;
    ra_w_icon_set(t->icon, kind == RA_TOAST_WARN ? RA_ICON_WARNING : RA_ICON_NOW_READING, 20);
    set_color(t->icon, 1, kind == RA_TOAST_WARN ? p->warn : p->accent);
    set_text(t->l1, l1);
    set_text(t->l2, l2);
}

static void scrim_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const ra_palette_t *p = PAL;
    ra_depth_fill(lv_event_get_layer(e), &a, p->scrim, p->scrim_opa);
}

lv_obj_t *ra_comp_scrim(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *s = ra_comp_box(parent, x, y, w, h);
    lv_obj_add_event_cb(s, scrim_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    return s;
}

/* ---- edge fades ---------------------------------------------------------- */

/* Each row has a constant alpha. Rendering a clipped rectangle cannot read
 * pixels outside it, so overlapping invalidations never compound a blur. */
typedef struct {
    lv_obj_t *obj;
    int16_t top, top_solid, bottom, bottom_solid;
} edges_t;

#define EDGES_MAX 8
static edges_t s_edges[EDGES_MAX];

static edges_t *edges_of(lv_obj_t *o)
{
    for(int i = 0; i < EDGES_MAX; i++)
        if(s_edges[i].obj == o && o != NULL) return &s_edges[i];
    return NULL;
}

int ra_comp_edges_strips(lv_obj_t *o, lv_area_t *top, lv_area_t *bottom)
{
    edges_t *g = edges_of(o);
    if(g == NULL || !lv_obj_is_visible(o)) return 0;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    if(top) {
        *top = a;
        top->y2 = a.y1 + g->top - 1;
    }
    if(bottom) {
        *bottom = a;
        bottom->y1 = a.y2 - g->bottom + 1;
    }
    return 1;
}

/* Keep the raw rows behind the two gradients. Only one viewport scrolls
 * at a time. An idle slide buffer is ample even in landscape. A slide,
 * new owner, palette or geometry discards the pair, and only a complete
 * strip drawn on the real display can mark that strip valid again. */
static struct {
    edges_t *owner;
    uint32_t *pixels, *ink;
    int pitch;
    uint32_t generation, paper;
    uint8_t *surface;
    lv_area_t area[2];
    unsigned valid;
} saved;

static bool edge_rows(edges_t *g, lv_draw_buf_t *buf, lv_area_t strips[2])
{
    if(!g || !buf || buf->header.cf != LV_COLOR_FORMAT_XRGB8888 ||
       !ra_comp_edges_fades(g->obj, strips, strips + 1)) return false;
    int w = lv_area_get_width(strips);
    int h = lv_area_get_height(strips) + lv_area_get_height(strips + 1);
    if(w <= 0 || h <= 0 || strips[0].x1 < 0 || strips[0].x2 >= buf->header.w ||
       strips[0].y1 < 0 || strips[1].y2 >= buf->header.h || strips[0].y2 >= strips[1].y1) return false;
    uint32_t gen;
    /* One uint16 count and at most w offsets per row, word aligned.
     * Raw pixels + offsets fit a single slide even at 408 x 80. */
    int pitch = (w + 2) / 2;
    uint32_t *raw = ra_trans_scratch(0, (uint32_t)(w + pitch) * h * sizeof(*raw), &gen);
    if(!raw || (uintptr_t)raw % 4) return false;
    if(saved.owner != g || saved.generation != gen || saved.surface != buf->data || saved.paper != PAL->paper ||
       !lv_area_is_equal(&strips[0], &saved.area[0]) || !lv_area_is_equal(&strips[1], &saved.area[1])) {
        saved.owner = g;
        saved.pixels = raw;
        saved.ink = raw + w * h;
        saved.pitch = pitch;
        saved.generation = gen;
        saved.surface = buf->data;
        saved.paper = PAL->paper;
        saved.area[0] = strips[0];
        saved.area[1] = strips[1];
        saved.valid = (g->top == g->top_solid) | ((g->bottom == g->bottom_solid) << 1);
    }
    return true;
}

static uint32_t *raw_strip(int top)
{
    return saved.pixels + (top ? 0 : lv_area_get_size(&saved.area[0]));
}

/* An edge row is mostly paper. Retain the x offsets of the ink so each
 * frame shades only those pixels. UINT16_MAX requests a scan of the next
 * raw row after LVGL changes any of its glyphs, or a row enters the fade. */
static uint32_t *ink_strip(int top)
{
    return saved.ink + (top ? 0 : lv_area_get_height(&saved.area[0]) * saved.pitch);
}

static void shift_ink(int top, int h, int dy)
{
    uint32_t *p = ink_strip(top);
    int retained = h - LV_ABS(dy), pitch = saved.pitch;
    if(retained > 0) {
        int from = dy < 0 ? -dy : 0;
        ra_present_copy(p + (from + dy) * pitch, p + from * pitch, retained * pitch);
    }
    int first = dy < 0 ? LV_MAX(0, retained) : 0;
    int end = dy < 0 ? h : LV_MIN(h, dy);
    for(int y = first; y < end; y++) ((uint16_t *)(p + y * pitch))[0] = UINT16_MAX;
}

static void edges_delete_cb(lv_event_t *e)
{
    edges_t *g = edges_of(lv_event_get_current_target(e));
    if(g == saved.owner) saved.owner = NULL;
    if(g) lv_memzero(g, sizeof(*g));
}

/* Only paper and ink pixels under the gradient change. Mix red and blue
 * in parallel. The weights sum to 256 so flat backgrounds stay flat. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3")))
#endif
static void fade_rows(lv_draw_buf_t *b, int x0, int y0, const lv_area_t *a, lv_area_t c, int top, uint32_t *raw, ra_panel_map_t panel, uint32_t *ink)
{
    int n = lv_area_get_height(a);
    const ra_depth_prof_t *f = fade_ramp(n);
    int solid = n - f->len;
    const uint32_t paper = PAL->paper, rb = 0xff00ff, green = 0x00ff00;
    uint32_t words = b->header.stride / 4;
    int w = lv_area_get_width(&c);
    for(int32_t y = c.y1; y <= c.y2; y++) {
        int i = top ? y - a->y1 : a->y2 - y;
        int d = i - solid;
        uint32_t o = d < 0 ? LV_OPA_COVER : f->a[d];
        uint32_t *p = (uint32_t *)b->data + (y - y0) * words + (c.x1 - x0);
        if(raw) {
            uint32_t *dst = raw + (y - a->y1) * lv_area_get_width(a) + c.x1 - a->x1;
            ra_present_copy(dst, p, w);
        }
        /* A moved paper pixel is already paper on both surfaces. Only
         * publish pixels whose ink weight depends on their new row. */
        if(o <= LV_OPA_MIN) o = 0;
        if(o >= LV_OPA_MAX) o = 256;
        uint32_t *rot = panel.base ? panel.base + y * panel.dy + c.x1 * panel.dx : NULL;
        uint32_t inv = 256 - o, sr = (paper & rb) * o, sg = (paper & green) * o;
        int count = w;
        uint16_t *offsets = NULL;
        if(ink) {
            offsets = (uint16_t *)(ink + (y - a->y1) * saved.pitch);
            count = offsets[0];
            if(count == UINT16_MAX) {
                count = 0;
                for(int x = 0; x < w; x++)
                    if((p[x] & 0xffffffu) != paper) offsets[++count] = (uint16_t)x;
                offsets[0] = (uint16_t)count;
            }
        }
        for(int j = 0; j < count; j++) {
            int x = offsets ? offsets[j + 1] : j;
            uint32_t v = p[x];
            p[x] = 0xff000000u | (((sr + (v & rb) * inv) >> 8) & rb) |
                   (((sg + (v & green) * inv) >> 8) & green);
            if(rot) rot[x * panel.dx] = p[x];
        }
    }
}

static int fade_direct(edges_t *g, lv_layer_t *l, const lv_area_t *a, int top)
{
    lv_draw_buf_t *b = l->draw_buf;
    lv_area_t c;
    if(b == NULL || b->data == NULL || b->header.cf != LV_COLOR_FORMAT_XRGB8888 || (b->header.stride & 3) ||
       ((uintptr_t)b->data & 3) || !lv_area_intersect(&c, a, &l->_clip_area) || !lv_area_intersect(&c, &c, &l->buf_area))
        return 0;
    if(!ra_present_flush_layer(l)) return 0;
    lv_display_t *d = lv_obj_get_display(g->obj);
    lv_area_t strips[2];
    uint32_t *raw = NULL, *ink = NULL;
    if(lv_display_get_render_mode(d) == LV_DISPLAY_RENDER_MODE_DIRECT && b == lv_display_get_buf_active(d) &&
       edge_rows(g, b, strips)) {
        raw = raw_strip(top);
        ink = ink_strip(top);
        for(int y = c.y1; y <= c.y2; y++)
            ((uint16_t *)(ink + (y - a->y1) * saved.pitch))[0] = UINT16_MAX;
        /* Index whole rows as we draw them. Partial glyph updates leave
         * a marker so the next shift reindexes the complete row. */
        if(c.x1 != a->x1 || c.x2 != a->x2) ink = NULL;
        if(lv_area_is_equal(a, &c)) saved.valid |= top ? 1 : 2;
    }
    fade_rows(b, l->buf_area.x1, l->buf_area.y1, a, c, top, raw, (ra_panel_map_t){0}, ink);
    return 1;
}

bool ra_comp_scroll(lv_obj_t *edges, lv_obj_t *obj, lv_area_t view, int32_t dy, void *surface, bool list)
{
    edges_t *g = edges_of(edges);
    lv_display_t *d = lv_obj_get_display(obj);
    lv_draw_buf_t *buf = ra_present_buffer(d, surface);
    lv_area_t strips[2];
    bool cached = edge_rows(g, buf, strips) && saved.valid == 3;
    if(cached) {
        /* Remove the stationary gradients before moving the text. */
        for(int i = 0; i < 2; i++) {
            lv_area_t a = strips[i];
            uint32_t *raw = raw_strip(i == 0);
            int w = lv_area_get_width(&a);
            for(int y = a.y1; y <= a.y2; y++, raw += w) {
                uint32_t *p = (uint32_t *)(buf->data + y * buf->header.stride) + a.x1;
                ra_present_copy(p, raw, w);
            }
        }
    }
    else if(ra_comp_edges_fades(edges, strips, strips + 1)) {
        /* No reserve or a slide just took it. The clear middle can
         * still move, and painting both ramps seeds the next frame. */
        view.y1 = strips[0].y2 + 1;
        view.y2 = strips[1].y1 - 1;
        for(int i = 0; i < 2; i++)
            if(strips[i].y2 >= strips[i].y1) lv_obj_invalidate_area(edges, &strips[i]);
    }
    bool ok = list ? ra_present_scrolled_area(obj, dy, surface, &view) :
                     ra_present_move(obj, view, lv_obj_get_x(obj), lv_obj_get_y(obj) + dy, surface);
    if(cached) {
        ra_panel_map_t panel = ra_present_panel(d, surface);
        for(int i = 0; i < 2; i++) {
            lv_area_t a = strips[i];
            if(a.y2 < a.y1) continue;
            lv_area_t kept = a;
            if(ok) {
                shift_ink(i == 0, lv_area_get_height(&a), dy);
                /* LVGL draws and shades the exposed band this frame. */
                if(dy > 0) kept.y1 = LV_MAX(a.y1, view.y1 + dy);
                if(dy < 0) kept.y2 = LV_MIN(a.y2, view.y2 + dy);
            }
            if(kept.y1 <= kept.y2) {
                fade_rows(buf, 0, 0, &a, kept, i == 0, raw_strip(i == 0), panel, ink_strip(i == 0));
                if(!panel.base) ra_present_publish(d, &kept);
            }
            /* The rotated surface shifted shaded rows. Publish unshaded
             * pixels where those rows crossed into the clear middle. */
            if(!ok) continue;
            if(dy > 0 && i == 0) {
                a.y1 = a.y2 + 1;
                a.y2 = LV_MIN(view.y2, a.y2 + dy);
            }
            else if(dy < 0 && i == 1) {
                a.y2 = a.y1 - 1;
                a.y1 = LV_MAX(view.y1, a.y1 + dy);
            }
            else continue;
            ra_present_publish(d, &a);
        }
    }
    return ok;
}

static void strip_paint(edges_t *g, lv_layer_t *l, const lv_area_t *st, int top, int solid)
{
    lv_area_t clip;
    if(!lv_area_intersect(&clip, st, &l->_clip_area)) return;
    lv_area_t f = *st;
    if(top) f.y1 += solid;
    else f.y2 -= solid;
    if(!fade_direct(g, l, &f, top)) ra_comp_draw_fade(l, &f, top);
    if(solid > 0) {
        lv_area_t s = *st;
        if(top) s.y2 = st->y1 + solid - 1;
        else s.y1 = st->y2 - solid + 1;
        ra_depth_fill(l, &s, PAL->paper, LV_OPA_COVER);
    }
}

static void edges_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    edges_t *g = edges_of(o);
    if(g == NULL) return;
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t t, b;
    if(!ra_comp_edges_strips(o, &t, &b)) return;
    if(g->top > 0) strip_paint(g, l, &t, 1, g->top_solid);
    if(g->bottom > 0) strip_paint(g, l, &b, 0, g->bottom_solid);
}

lv_obj_t *ra_comp_edges(lv_obj_t *parent, int x, int y, int w, int h, int top, int top_solid, int bottom,
                        int bottom_solid)
{
    edges_t *g = NULL;
    for(int i = 0; i < EDGES_MAX; i++)
        if(s_edges[i].obj == NULL) { g = &s_edges[i]; break; }
    lv_obj_t *o = ra_comp_box(parent, x, y, w, h);
    if(g == NULL) return o;
    g->obj = o;
    g->top = (int16_t)top;
    g->top_solid = (int16_t)top_solid;
    g->bottom = (int16_t)bottom;
    g->bottom_solid = (int16_t)bottom_solid;
    lv_obj_add_event_cb(o, edges_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    lv_obj_add_event_cb(o, edges_delete_cb, LV_EVENT_DELETE, NULL);
    return o;
}

void ra_comp_edges_place(lv_obj_t *o, int x, int y, int w, int h, int top, int top_solid, int bottom,
                         int bottom_solid)
{
    edges_t *g = edges_of(o);
    if(o == NULL) return;
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if(g) {
        g->top = (int16_t)top;
        g->top_solid = (int16_t)top_solid;
        g->bottom = (int16_t)bottom;
        g->bottom_solid = (int16_t)bottom_solid;
    }
    lv_obj_invalidate(o);
}

int ra_comp_edges_fades(lv_obj_t *o, lv_area_t *top, lv_area_t *bottom)
{
    edges_t *g = edges_of(o);
    if(g == NULL || !ra_comp_edges_strips(o, top, bottom)) return 0;
    top->y1 += g->top_solid;
    bottom->y2 -= g->bottom_solid;
    return 1;
}

/* ---- scroll thumb ------------------------------------------------------------------ */

#define THUMB_W       4
#define THUMB_MIN_H   24
#define THUMB_HOLD_MS 1000
#define THUMB_FADE_MS 200
#define THUMB_OPA     160

typedef struct {
    lv_timer_t *timer;
    uint32_t last;
    int view_h;
    uint8_t opa;
} thumb_t;

static void thumb_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    thumb_t *t = lv_event_get_user_data(e);
    if(lv_event_get_code(e) == LV_EVENT_DELETE) {
        if(t->timer) lv_timer_delete(t->timer);
        lv_free(t);
        return;
    }
    if(t->opa == 0) return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    ra_comp_draw_round(lv_event_get_layer(e), &a, RA_R_XS, PAL->ink_soft, t->opa);
}

static thumb_t *thumb_of(const lv_obj_t *o)
{
    uint32_t n = lv_obj_get_event_count((lv_obj_t *)o);
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc((lv_obj_t *)o, i);
        if(d && lv_event_dsc_get_cb(d) == thumb_cb) return lv_event_dsc_get_user_data(d);
    }
    return NULL;
}

static void thumb_timer_cb(lv_timer_t *tm)
{
    lv_obj_t *o = lv_timer_get_user_data(tm);
    thumb_t *t = thumb_of(o);
    if(t == NULL) return;
    uint32_t age = lv_tick_elaps(t->last);
    if(age < THUMB_HOLD_MS) return;
    uint32_t f = age - THUMB_HOLD_MS;
    uint8_t opa = f >= THUMB_FADE_MS ? 0 : (uint8_t)(THUMB_OPA * (THUMB_FADE_MS - f) / THUMB_FADE_MS);
    if(opa != t->opa) {
        t->opa = opa;
        lv_obj_invalidate(o);
    }
    if(opa == 0) {
        lv_timer_pause(tm);
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

lv_obj_t *ra_comp_scroll_thumb(lv_obj_t *parent, int x, int y, int view_h)
{
    lv_obj_t *o = ra_comp_box(parent, x, y, THUMB_W, THUMB_MIN_H);
    thumb_t *t = lv_malloc_zeroed(sizeof(*t));
    if(t == NULL) return o;
    t->view_h = view_h;
    t->timer = lv_timer_create(thumb_timer_cb, 40, o);
    if(t->timer) lv_timer_pause(t->timer);
    lv_obj_add_event_cb(o, thumb_cb, LV_EVENT_DRAW_MAIN_BEGIN, t);
    lv_obj_add_event_cb(o, thumb_cb, LV_EVENT_DELETE, t);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_user_data(o, (void *)(intptr_t)y);
    return o;
}

void ra_comp_scroll_thumb_place(lv_obj_t *o, int x, int y, int view_h)
{
    thumb_t *t = o ? thumb_of(o) : NULL;
    if(o == NULL) return;
    if(t) t->view_h = view_h;
    lv_obj_set_user_data(o, (void *)(intptr_t)y);
    lv_obj_set_pos(o, x, y);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

void ra_comp_scroll_thumb_set(lv_obj_t *o, int32_t pos, int32_t max, int32_t content_h)
{
    thumb_t *t = o ? thumb_of(o) : NULL;
    if(t == NULL || max <= 0 || content_h <= 0) return;
    int y0 = (int)(intptr_t)lv_obj_get_user_data(o);
    int32_t vh = t->view_h - 8;
    int32_t h = vh * t->view_h / content_h;
    if(h < THUMB_MIN_H) h = THUMB_MIN_H;
    if(h > vh) h = vh;
    if(pos < 0) pos = 0;
    if(pos > max) pos = max;
    int32_t y = y0 + 4 + (vh - h) * pos / max;
    t->last = lv_tick_get();
    if(lv_obj_get_style_y(o, LV_PART_MAIN) != y) lv_obj_set_y(o, y);
    if(lv_obj_get_style_height(o, LV_PART_MAIN) != h) lv_obj_set_height(o, h);
    if(t->opa != THUMB_OPA) {
        t->opa = THUMB_OPA;
        lv_obj_invalidate(o);
    }
    if(lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    if(t->timer) {
        lv_timer_reset(t->timer);
        lv_timer_resume(t->timer);
    }
}

int ra_comp_scroll_thumb_opa(const lv_obj_t *o)
{
    thumb_t *t = o ? thumb_of(o) : NULL;
    if(t == NULL || lv_obj_has_flag((lv_obj_t *)o, LV_OBJ_FLAG_HIDDEN)) return 0;
    return t->opa;
}

/* ---- restyle and the rule 1 walk -------------------------------------------------- */

int ra_comp_restyle(lv_obj_t *root, const ra_palette_t *from)
{
    if(root == NULL || from == NULL) return 0;
    int w = from == ra_theme() ? 0 : ra_theme_recolor_tree(root, from, ra_theme());
    lv_obj_invalidate(root);
    return w;
}

static int comp_owned(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_event_count(o);
    for(uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(o, i);
        lv_event_cb_t cb = d ? lv_event_dsc_get_cb(d) : NULL;
        if(cb == body_cb || cb == header_cb || cb == icon_btn_cb) return 1;
    }
    return 0;
}

static int violations(lv_obj_t *o, lv_obj_t **first)
{
    int n = 0;
    if(!comp_owned(o)) {
        int bad = 0;
        if(lv_obj_get_style_radius(o, 0) > 0 && lv_obj_get_style_bg_opa(o, 0) > LV_OPA_MIN) bad = 1;
        if(lv_obj_get_style_border_width(o, 0) > 0) bad = 1;
        if(lv_obj_get_style_shadow_width(o, 0) > 0) bad = 1;
        if(bad) {
            if(first && *first == NULL) *first = o;
            n++;
        }
    }
    uint32_t c = lv_obj_get_child_count(o);
    for(uint32_t i = 0; i < c; i++) n += violations(lv_obj_get_child(o, (int32_t)i), first);
    return n;
}

int ra_comp_style_violations(lv_obj_t *root, lv_obj_t **first)
{
    if(first) *first = NULL;
    return root ? violations(root, first) : 0;
}
