/* ra_comp.c — the component system, see ra_comp.h and docs/ux/components.md. */
#include "ra_comp.h"
#include "ra_depth.h"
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

static int shadow_kind(ra_elev_t e, int r, uint8_t corners, int h)
{
    switch(e) {
        case RA_E1: return r <= 4 ? RA_DS_E1_R4 : RA_DS_E1_R8;
        case RA_E2: return RA_DS_E2_R12;
        case RA_E3:
            return ((corners & RA_CORNER_BL) && !(corners & RA_CORNER_TR)) ? RA_DS_E3_R16_LEFT : RA_DS_E3_R16_TOP;
        case RA_E4: return (h == RA_PILL_H && r >= RA_R_PILL) ? RA_DS_E4_R20_H40 : RA_DS_E4_R12;
        default: return -1;
    }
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
    /* F6 Classic: a raised thumb is the silver button gloss. */
    if(thumb && e == RA_E1 && ra_depth_skin(l, a, RA_DK_SEG_RAISED)) return;
    if(thumb == 2 && ra_depth_skin(l, a, RA_DK_SEG_RAISED)) return;          /* the pill */
    /* F6 Classic: the sheet's pinstripe ground and the sunk silver wells */
    if(e == RA_E3 && fill_role == RA_C_SHEET && ra_depth_skin(l, a, RA_DK_SHEET)) return;
    if(e == RA_E_SUNK && ra_depth_skin(l, a, radius >= RA_R_L ? RA_DK_WELL12 : RA_DK_WELL8)) return;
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

static int is_sunk(const lv_obj_t *o)
{
    return lv_obj_has_state(o, LV_STATE_PRESSED) || lv_obj_has_state(o, RA_W_STATE_HELD);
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
    if((flags & RA_B_SELECT) && ra_theme_get() == RA_THEME_CLASSIC &&
       ra_depth_skin(l, &a, on ? (sunk ? RA_DK_SEG_ACCENT_DOWN : RA_DK_SEG_ACCENT) : sunk ? RA_DK_SEG_PRESS : RA_DK_SEG_RAISED)) {
        /* F6 Classic: every segment is a silver button, the chosen one blue */
    }
    else if((flags & RA_B_SELECT) && !on) {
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
        if(de == RA_E0 && thumb) body_paint(l, &a, RA_E0, r, RA_C_RAISED, corners, 1, 1);
        else body_paint(l, &a, de, r, SP_FILL(s), corners, (flags & RA_B_NOEDGE) != 0, thumb);
    }
    if(lv_obj_has_state(o, LV_STATE_FOCUS_KEY)) ra_comp_draw_focus(l, &a, r);
}

static void sink_style(lv_obj_t *o)
{
    lv_obj_set_style_translate_y(o, 1, LV_STATE_PRESSED);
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
    lv_obj_t *t = ra_comp_label(h, margin, top_for(36, tf), w - 2 * margin - 96, tl, title, RA_T_TITLE, RA_C_INK,
                                LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *m = ra_comp_label(h, w - margin - 96, top_for(35, mf), 96, ml, meta ? meta : "", RA_T_UI,
                                RA_C_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    if(out_title) *out_title = t;
    if(out_meta) *out_meta = m;
    return h;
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
    int nat[8], sum = 0, even = 1;
    for(int i = 0; i < n; i++) {
        nat[i] = ra_w_text_w(labels[i], sb) + 16 + (swatch ? 18 : 0);
        sum += nat[i];
        if(nat[i] > inner / n) even = 0;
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
        ra_comp_label(s, swatch ? cx + sw : 2, top_for(21, ui), swatch ? lw + 4 : ex - sx - 4,
                      (int)lv_font_get_line_height(ui), labels[i], RA_T_UI, RA_C_INK_SOFT, LV_LABEL_LONG_MODE_CLIP,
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
        if(!ra_depth_skin(l, &d, sunk ? RA_DK_SEG_ACCENT_DOWN : RA_DK_SEG_ACCENT))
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

/* ---- pill ---------------------------------------------------------------------- */

typedef struct {
    int kind;
    int parent_w;
} pill_meta_t;

static void disc_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    int kind = (int)(intptr_t)lv_event_get_user_data(e);
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const ra_palette_t *p = PAL;
    if(kind == RA_PILL_PLAYING) ra_comp_draw_round(l, &a, 14, p->accent_fill, LV_OPA_COVER);
    else if(kind == RA_PILL_BROWSING) ra_comp_draw_round(l, &a, 14, p->mark_tint, LV_OPA_COVER);
    else ra_comp_draw_ring(l, &a, 14, p->line_strong, LV_OPA_COVER);
}

static lv_obj_t *pill_child(lv_obj_t *pill, int i)
{
    return lv_obj_get_child(pill, i);
}

lv_obj_t *ra_comp_pill(lv_obj_t *parent, int parent_w, int y)
{
    lv_obj_t *p = body_obj(parent, (parent_w - 120) / 2, y, 120, RA_PILL_H,
                           pack(RA_E4, RA_R_PILL, RA_C_FLOAT, RA_CORNERS_ALL, RA_B_PRESS | SP_PILL), 1);
    lv_obj_set_ext_click_area(p, 4);                    /* hit >= 48 tall */
    lv_obj_t *disc = ra_comp_box(p, 6, 6, 28, 28);       /* child 0 */
    lv_obj_add_event_cb(disc, disc_cb, LV_EVENT_DRAW_MAIN_BEGIN, (void *)(intptr_t)RA_PILL_PAUSED);
    sink_style(disc);
    ra_comp_icon(disc, 6, 6, RA_ICON_PLAY, 16, RA_C_INK);                   /* child 0 of disc */
    const lv_font_t *sb = ra_comp_font(RA_T_UI_SB), *ui = ra_comp_font(RA_T_UI);
    ra_comp_label(p, 44, top_for(25, sb), 40, (int)lv_font_get_line_height(sb), "", RA_T_UI_SB, RA_C_INK,
                  LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);                     /* child 1: percent */
    ra_comp_label(p, 90, top_for(25, ui), 100, (int)lv_font_get_line_height(ui), "", RA_T_UI, RA_C_INK_SOFT,
                  LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);                     /* child 2: time left */
    lv_obj_set_user_data(p, (void *)(intptr_t)(parent_w | (0x7f << 16)));
    return p;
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
        uint32_t n = lv_obj_get_event_count(disc);
        for(uint32_t i = 0; i < n; i++) {
            lv_event_dsc_t *d = lv_obj_get_event_dsc(disc, i);
            if(d && lv_event_dsc_get_cb(d) == disc_cb) d->user_data = (void *)(intptr_t)s->kind;
        }
        lv_obj_invalidate(disc);
        w++;
        lv_obj_set_user_data(pill, (void *)(intptr_t)(pw | (s->kind << 16)));
    }
    int icon = s->kind == RA_PILL_PLAYING ? RA_ICON_PAUSE : s->kind == RA_PILL_BROWSING ? RA_ICON_NOW_READING :
               s->kind == RA_PILL_NO_AUDIO ? RA_ICON_AUDIO_OFF : RA_ICON_PLAY;
    uint32_t gc = s->kind == RA_PILL_PLAYING ? p->on_accent : s->kind == RA_PILL_BROWSING ? p->accent :
                  s->kind == RA_PILL_NO_AUDIO ? p->ink_faint : p->ink;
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
    w += set_x(pill, (pw - width) / 2);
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

/* ---- edge overlay: fade + progressive blur ------------------------------------- */

typedef struct {
    lv_obj_t *obj;
    int16_t top, top_solid, bottom, bottom_solid;
    uint8_t blur;
    uint8_t moving;     /* scroll frames: fade only, the blur waits for rest */
} edges_t;

#define EDGES_MAX 8
static edges_t s_edges[EDGES_MAX];
static ra_comp_blur_stats_t s_blur;
static uint32_t (*s_clock_us)(void);
static lv_display_t *s_hooked;

void ra_comp_set_clock_us(uint32_t (*clock_us)(void)) { s_clock_us = clock_us; }
const ra_comp_blur_stats_t *ra_comp_blur_stats(void) { return &s_blur; }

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

static void inv_hook(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_invalidated_area(e);
    lv_display_t *d = lv_event_get_target(e);
    if(a == NULL || d == NULL) return;
    /* lv_inv_area hands this hook the area clipped to the screen: a strip
     * reaching past it (the reader still at its old size right after a
     * rotation) must be compared clipped too, else the re-entry never
     * finds it inside and recurses until the stack ends. */
    lv_area_t scr = { 0, 0, lv_display_get_horizontal_resolution(d) - 1, lv_display_get_vertical_resolution(d) - 1 };
    for(int i = 0; i < EDGES_MAX; i++) {
        edges_t *g = &s_edges[i];
        if(g->obj == NULL || !g->blur || g->moving) continue;
        lv_area_t st[2], x;
        if(!ra_comp_edges_strips(g->obj, &st[0], &st[1])) continue;
        for(int k = 0; k < 2; k++) {
            if(lv_area_get_height(&st[k]) <= 0) continue;
            lv_area_t s;
            if(!lv_area_intersect(&s, &st[k], &scr)) continue;
            if(lv_area_intersect(&x, a, &s) && !lv_area_is_in(&s, a, 0)) {
                /* the whole strip as an area of its own (a join would grow
                 * to the bounding box), so the blur never reads its own
                 * output; re-entry sees the strip inside itself and stops */
                if(!d->rendering_in_progress) lv_inv_area(d, &s);
            }
        }
    }
}

static void edges_delete_cb(lv_event_t *e)
{
    edges_t *g = edges_of(lv_event_get_current_target(e));
    if(g) lv_memzero(g, sizeof(*g));
}

/* Finish every queued draw task of the layer, so its buffer holds what is
 * under the strip. */
static void flush_layer(lv_layer_t *l)
{
    for(int tries = 0; tries < 32; tries++) {
        int pending = 0;
        for(lv_draw_task_t *t = l->draw_task_head; t; t = t->next)
            if(t->state != LV_DRAW_TASK_STATE_FINISHED) { pending = 1; break; }
        if(!pending) return;
        lv_draw_dispatch();
    }
}

/* Separable box blur of rows [y0, y1] x [x0, x1] (screen coords) in place
 * in the layer's buffer, radius rad[y - y0] per row: the horizontal pass of
 * a row averages 2 r + 1 pixels (clamped ends), the vertical pass averages
 * rows y +- r within the band. XRGB8888 or RGB565, integer only; the only
 * memory is one row and one column of sums. */
#define BLUR_MAXW 480
#define BLUR_MAXH 64
static int px_get(const uint8_t *p, int bpp, int c)
{
    if(bpp == 4) return p[2 - c];
    uint16_t v = (uint16_t)(p[0] | (p[1] << 8));
    return c == 0 ? ((v >> 11) & 31) << 3 : c == 1 ? ((v >> 5) & 63) << 2 : (v & 31) << 3;
}

static void px_put(uint8_t *p, int bpp, int c0, int c1, int c2)
{
    if(bpp == 4) { p[2] = (uint8_t)c0; p[1] = (uint8_t)c1; p[0] = (uint8_t)c2; return; }
    uint16_t v = (uint16_t)(((c0 >> 3) << 11) | ((c1 >> 2) << 5) | (c2 >> 3));
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)(v >> 8);
}

static void blur_band(lv_layer_t *l, int32_t x0, int32_t x1, int32_t y0, int32_t y1, const uint8_t *rad)
{
    lv_draw_buf_t *b = l->draw_buf;
    if(b == NULL || b->data == NULL) return;
    lv_color_format_t cf = b->header.cf;
    int bpp = (cf == LV_COLOR_FORMAT_XRGB8888 || cf == LV_COLOR_FORMAT_ARGB8888) ? 4 : cf == LV_COLOR_FORMAT_RGB565 ? 2 : 0;
    if(bpp == 0) return;
    int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if(w <= 0 || h <= 0 || w > BLUR_MAXW || h > BLUR_MAXH) return;
    uint32_t stride = b->header.stride;
    uint8_t *base = b->data + (uint32_t)(y0 - l->buf_area.y1) * stride + (uint32_t)(x0 - l->buf_area.x1) * (uint32_t)bpp;
    static uint8_t row[BLUR_MAXW][3];
    if(bpp == 4 && ((uintptr_t)base & 3) == 0 && (stride & 3) == 0) {
        /* XRGB8888 (the device): the same sums on whole words, the X byte
         * kept; identical output, without a call per channel. */
        for(int j = 0; j < h; j++) {
            int r = rad[j];
            if(r <= 0) continue;
            uint32_t *p = (uint32_t *)(base + (uint32_t)j * stride);
            for(int i = 0; i < w; i++) {
                uint32_t v = p[i];
                row[i][0] = (uint8_t)(v >> 16);
                row[i][1] = (uint8_t)(v >> 8);
                row[i][2] = (uint8_t)v;
            }
            uint32_t s0 = 0, s1 = 0, s2 = 0, n = (uint32_t)(2 * r + 1);
            for(int k = -r; k <= r; k++) {
                int i = k < 0 ? 0 : k >= w ? w - 1 : k;
                s0 += row[i][0];
                s1 += row[i][1];
                s2 += row[i][2];
            }
            for(int i = 0; i < w; i++) {
                p[i] = (p[i] & 0xff000000u) | ((s0 / n) << 16) | ((s1 / n) << 8) | (s2 / n);
                int out = i - r < 0 ? 0 : i - r, in = i + r + 1 >= w ? w - 1 : i + r + 1;
                s0 += (uint32_t)row[in][0] - row[out][0];
                s1 += (uint32_t)row[in][1] - row[out][1];
                s2 += (uint32_t)row[in][2] - row[out][2];
            }
        }
        uint32_t pre[BLUR_MAXH + 1][3];
        uint32_t words = stride / 4;
        for(int i = 0; i < w; i++) {
            uint32_t *p = (uint32_t *)base + i;
            pre[0][0] = pre[0][1] = pre[0][2] = 0;
            for(int j = 0; j < h; j++) {
                uint32_t v = p[(uint32_t)j * words];
                pre[j + 1][0] = pre[j][0] + ((v >> 16) & 255);
                pre[j + 1][1] = pre[j][1] + ((v >> 8) & 255);
                pre[j + 1][2] = pre[j][2] + (v & 255);
            }
            for(int j = 0; j < h; j++) {
                int r = rad[j];
                if(r <= 0) continue;
                int a0 = j - r < 0 ? 0 : j - r, a1 = j + r >= h ? h - 1 : j + r;
                uint32_t n = (uint32_t)(a1 - a0 + 1);
                uint32_t *q = p + (uint32_t)j * words;
                *q = (*q & 0xff000000u) | (((pre[a1 + 1][0] - pre[a0][0]) / n) << 16) |
                     (((pre[a1 + 1][1] - pre[a0][1]) / n) << 8) | ((pre[a1 + 1][2] - pre[a0][2]) / n);
            }
        }
        s_blur.px += (uint32_t)(w * h);
        return;
    }
    /* horizontal: running sums with clamped ends, written back in place */
    for(int j = 0; j < h; j++) {
        int r = rad[j];
        if(r <= 0) continue;
        uint8_t *p = base + (uint32_t)j * stride;
        for(int i = 0; i < w; i++)
            for(int c = 0; c < 3; c++) row[i][c] = (uint8_t)px_get(p + i * bpp, bpp, c);
        uint32_t s[3] = { 0, 0, 0 }, n = (uint32_t)(2 * r + 1);
        for(int k = -r; k <= r; k++) {
            int i = k < 0 ? 0 : k >= w ? w - 1 : k;
            for(int c = 0; c < 3; c++) s[c] += row[i][c];
        }
        for(int i = 0; i < w; i++) {
            px_put(p + i * bpp, bpp, (int)(s[0] / n), (int)(s[1] / n), (int)(s[2] / n));
            int out = i - r < 0 ? 0 : i - r, in = i + r + 1 >= w ? w - 1 : i + r + 1;
            for(int c = 0; c < 3; c++) s[c] += (uint32_t)row[in][c] - row[out][c];
        }
    }
    /* vertical: per column prefix sums, the radius of the output row */
    uint32_t pre[BLUR_MAXH + 1][3];
    for(int i = 0; i < w; i++) {
        uint8_t *p = base + i * bpp;
        pre[0][0] = pre[0][1] = pre[0][2] = 0;
        for(int j = 0; j < h; j++)
            for(int c = 0; c < 3; c++) pre[j + 1][c] = pre[j][c] + (uint32_t)px_get(p + (uint32_t)j * stride, bpp, c);
        for(int j = 0; j < h; j++) {
            int r = rad[j];
            if(r <= 0) continue;
            int a0 = j - r < 0 ? 0 : j - r, a1 = j + r >= h ? h - 1 : j + r;
            uint32_t n = (uint32_t)(a1 - a0 + 1);
            px_put(p + (uint32_t)j * stride, bpp, (int)((pre[a1 + 1][0] - pre[a0][0]) / n),
                   (int)((pre[a1 + 1][1] - pre[a0][1]) / n), (int)((pre[a1 + 1][2] - pre[a0][2]) / n));
        }
    }
    s_blur.px += (uint32_t)(w * h);
}

/* The fade ramp blended straight into an XRGB8888 layer: the same mix as
 * ra_comp_draw_fade's row fills (LVGL's opacity fill into XRGB8888, the X
 * byte kept), one pass over only the clipped rows, no draw task per row. */
static int fade_direct(lv_layer_t *l, const lv_area_t *a, int top)
{
    lv_draw_buf_t *b = l->draw_buf;
    lv_area_t c;
    if(b == NULL || b->data == NULL || b->header.cf != LV_COLOR_FORMAT_XRGB8888 || (b->header.stride & 3) ||
       ((uintptr_t)b->data & 3) || !lv_area_intersect(&c, a, &l->_clip_area) || !lv_area_intersect(&c, &c, &l->buf_area))
        return 0;
    flush_layer(l);
    int n = lv_area_get_height(a);
    const ra_depth_prof_t *f = fade_ramp(n);
    int solid = n - f->len;
    uint32_t pr = (PAL->paper >> 16) & 255, pg = (PAL->paper >> 8) & 255, pb = PAL->paper & 255;
    uint32_t words = b->header.stride / 4;
    for(int32_t y = c.y1; y <= c.y2; y++) {
        int i = top ? y - a->y1 : a->y2 - y;
        int d = i - solid;
        uint32_t o = d < 0 ? LV_OPA_COVER : f->a[d];
        if(o <= LV_OPA_MIN) continue;
        uint32_t *p = (uint32_t *)b->data + (uint32_t)(y - l->buf_area.y1) * words + (c.x1 - l->buf_area.x1);
        uint32_t *e = p + (c.x2 - c.x1 + 1);
        if(o >= LV_OPA_MAX) {
            uint32_t v = (pr << 16) | (pg << 8) | pb;
            for(; p < e; p++) *p = (*p & 0xff000000u) | v;
            continue;
        }
        uint32_t inv = 255 - o, sr = pr * o, sg = pg * o, sb = pb * o;
        for(; p < e; p++) {
            uint32_t v = *p;
            *p = (v & 0xff000000u) | (((sr + ((v >> 16) & 255) * inv) >> 8) << 16) |
                 (((sg + ((v >> 8) & 255) * inv) >> 8) << 8) | ((sb + (v & 255) * inv) >> 8);
        }
    }
    return 1;
}

static void strip_paint(lv_layer_t *l, const edges_t *g, const lv_area_t *st, int top, int solid)
{
    lv_area_t clip;
    if(!lv_area_intersect(&clip, st, &l->_clip_area)) return;
    int n = lv_area_get_height(st);
    int fade_n = n - solid;
    if(fade_n < 0) fade_n = 0;
    if(fade_n > BLUR_MAXH) fade_n = BLUR_MAXH;
    /* the fading rows: blur first (radius 0 at the inner end, growing to
     * RMAX at the solid band), then the paper ramp over them */
    lv_area_t f = *st;
    if(top) { f.y1 = st->y1 + solid; }
    else { f.y2 = st->y2 - solid; }
    if(g->blur && !g->moving && fade_n > 2) {
        /* only what this refresh redraws (the invalidate hook makes that the
         * whole strip whenever any of it changes, so no pixel is blurred
         * twice) */
        lv_area_t bb, fc;
        if(lv_area_intersect(&fc, &f, &l->_clip_area) && lv_area_intersect(&bb, &fc, &l->buf_area)) {
            uint8_t rad[BLUR_MAXH];
            int rmax = top ? 3 : 5;
            for(int j = 0; j < fade_n; j++) {
                int d = top ? fade_n - 1 - j : j;           /* 0 at the inner end */
                rad[j] = (uint8_t)((d * (rmax + 1)) / fade_n);
            }
            int off = bb.y1 - f.y1;
            uint32_t t0 = s_clock_us ? s_clock_us() : 0;
            flush_layer(l);
            blur_band(l, bb.x1, bb.x2, bb.y1, bb.y2, rad + off);
            if(s_clock_us) {
                uint32_t us = s_clock_us() - t0;
                s_blur.last_us = us;
                if(us > s_blur.max_us) s_blur.max_us = us;
            }
            s_blur.passes++;
        }
    }
    if(!fade_direct(l, &f, top)) ra_comp_draw_fade(l, &f, top);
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
    if(g == NULL || ra_theme_get() == RA_THEME_CLASSIC) return;   /* F6 keeps its own grounds */
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t t, b;
    if(!ra_comp_edges_strips(o, &t, &b)) return;
    if(g->top > 0) strip_paint(l, g, &t, 1, g->top_solid);
    if(g->bottom > 0) strip_paint(l, g, &b, 0, g->bottom_solid);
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
    g->blur = 1;
    lv_obj_add_event_cb(o, edges_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    lv_obj_add_event_cb(o, edges_delete_cb, LV_EVENT_DELETE, NULL);
    lv_display_t *d = lv_obj_get_display(o);
    if(d && s_hooked != d) {
        lv_display_add_event_cb(d, inv_hook, LV_EVENT_INVALIDATE_AREA, NULL);
        s_hooked = d;
    }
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

void ra_comp_edges_motion(lv_obj_t *o, int moving)
{
    edges_t *g = edges_of(o);
    if(g == NULL || g->moving == (moving ? 1 : 0)) return;
    g->moving = moving ? 1 : 0;
    lv_area_t t, b;
    /* At rest the fading rows get their blur back (one strip redraw). */
    if(!moving && g->blur && ra_comp_edges_fades(o, &t, &b)) {
        if(lv_area_get_height(&t) > 0) lv_obj_invalidate_area(o, &t);
        if(lv_area_get_height(&b) > 0) lv_obj_invalidate_area(o, &b);
    }
}

void ra_comp_edges_set_blur(lv_obj_t *o, int on)
{
    edges_t *g = edges_of(o);
    if(g == NULL || g->blur == (on ? 1 : 0)) return;
    g->blur = on ? 1 : 0;
    lv_obj_invalidate(o);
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
