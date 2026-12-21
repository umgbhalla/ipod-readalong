/* ra_skin.c — Classic (2012) theme textures, see ra_skin.h. */
#include "ra_skin.h"
#include "ra_theme.h"
#include "ra_classic_assets.h"
#include "ra_depth.h"

static ra_skin_stats_t s_stats;

const ra_skin_stats_t *ra_skin_stats(void) { return &s_stats; }

static int eq(lv_color_t c, uint32_t hex) { return lv_color_eq(c, lv_color_hex(hex)); }

/* Role of a background colour in any palette (the walk runs in any theme). */
enum { R_NONE, R_SURFACE, R_ACCENT, R_DOWN, R_LINE, R_GROUPED, R_SUNK };
#define GROUPED_FLAG LV_OBJ_FLAG_USER_1   /* ra_skin_grouped(): a panel ground */

void ra_skin_grouped(lv_obj_t *obj)
{
    if(obj == NULL) return;
    lv_obj_add_flag(obj, GROUPED_FLAG);
    ra_skin_tree(obj);
}
static int role_any(lv_color_t c)
{
    if(eq(c, RA_SKIN_SUNK)) return R_SUNK;
    for(int t = 0; t < 3; t++) {
        const ra_palette_t *p = ra_theme_palette(t);
        if(eq(c, p->surface)) return R_SURFACE;
        if(eq(c, p->accent_fill)) return R_ACCENT;
        if(eq(c, p->accent_down)) return R_DOWN;
        if(eq(c, p->line)) return R_LINE;
    }
    return R_NONE;
}

static int role_now(lv_color_t c)
{
    if(eq(c, RA_SKIN_SUNK)) return R_SUNK;
    const ra_palette_t *p = ra_theme();
    if(eq(c, p->surface)) return R_SURFACE;
    if(eq(c, p->accent_fill)) return R_ACCENT;
    if(eq(c, p->accent_down)) return R_DOWN;
    if(eq(c, p->line)) return R_LINE;
    return R_NONE;
}

/* The gloss role an opaque body shows right now (R_NONE: plain). */
static int body_role(lv_obj_t *o)
{
    if(lv_obj_get_style_bg_opa(o, LV_PART_MAIN) < LV_OPA_COVER) return R_NONE;
    return role_now(lv_obj_get_style_bg_color(o, LV_PART_MAIN));
}

/* LV_EVENT_DRAW_TASK_ADDED: right after LVGL queues the body's background
 * fill (and before its border, children and text), queue the strip over
 * the fill. The strip takes the fill's own area, colour and radius, so the
 * role is read from what is actually drawn in the current state. */
static void body_cb(lv_event_t *e)
{
    if(ra_theme_get() != RA_THEME_CLASSIC) return;
    lv_draw_task_t *t = lv_event_get_draw_task(e);
    if(t == NULL || lv_draw_task_get_type(t) != LV_DRAW_TASK_TYPE_FILL) return;
    lv_draw_fill_dsc_t *f = lv_draw_task_get_fill_dsc(t);
    if(f == NULL || f->base.part != LV_PART_MAIN || f->opa < LV_OPA_COVER) return;
    lv_obj_t *o = lv_event_get_current_target(e);
    lv_area_t a, oc;
    lv_draw_task_get_area(t, &a);
    lv_obj_get_coords(o, &oc);
    /* The body's own fill: LVGL pulls it in by 1 px on a side with an
     * opaque border wider than 1 px (a key's ledge), so allow that and
     * draw the strip over the whole body (the border lands on top). */
    if(a.y1 - oc.y1 > 1 || oc.y2 - a.y2 > 1 || a.y1 < oc.y1 || a.y2 > oc.y2 || a.x1 < oc.x1 || a.x2 > oc.x2) return;
    if(a.x1 - oc.x1 <= 1 && oc.x2 - a.x2 <= 1) { a.y1 = oc.y1; a.y2 = oc.y2; }
    else if(a.y1 != oc.y1 || a.y2 != oc.y2) return;
    int role = role_now(f->color);
    if(role == R_NONE && lv_obj_has_flag(o, GROUPED_FLAG) && lv_color_eq(f->color, lv_color_hex(ra_theme()->paper)))
        role = R_GROUPED;
    if(role == R_NONE) return;
    int h = lv_area_get_height(&a);
    if(role == R_LINE) {
        /* A 1 px rule inside a gloss bar: the bar's darker edge. */
        lv_obj_t *par = lv_obj_get_parent(o);
        if(h != 1 || par == NULL || body_role(par) != R_SURFACE) return;
        f->color = lv_color_hex(0xA4AAB2);
        s_stats.rules++;
        return;
    }
    int radius = f->radius;
    int kind;
    if(role == R_GROUPED) kind = RA_CK_PIN;
    else if(role == R_SUNK) kind = RA_CK_SEG_DOWN;
    else if(role == R_SURFACE) kind = radius > 0 ? RA_CK_SEG : RA_CK_BAR;
    else if(radius > 0) kind = role == R_ACCENT ? RA_CK_ACC : RA_CK_ACC_DOWN;
    else kind = RA_CK_PRESS;
    const lv_image_dsc_t *tex = ra_classic_tex(kind, h);
    if(tex == NULL) {
        s_stats.missing_h++;
        s_stats.last_missing_h = (unsigned)h;
        return;                                  /* stays the flat role colour */
    }
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = tex;
    d.tile = 1;
    d.image_area = a;                            /* tiles start at the body's origin */
    d.clip_radius = radius;
    lv_draw_image(f->base.layer, &d, &a);
    s_stats.bodies++;
}

/* A tile or strip over area with only its top corners rounded (radius r):
 * the image runs r px past the bottom, cut there by the clip. */
static void top_rounded(lv_layer_t *layer, const lv_area_t *area, const lv_image_dsc_t *tex, int r)
{
    lv_area_t clip_was = layer->_clip_area, clip;
    clip.x1 = LV_MAX(clip_was.x1, area->x1);
    clip.y1 = LV_MAX(clip_was.y1, area->y1);
    clip.x2 = LV_MIN(clip_was.x2, area->x2);
    clip.y2 = LV_MIN(clip_was.y2, area->y2);
    if(clip.x1 > clip.x2 || clip.y1 > clip.y2) return;
    layer->_clip_area = clip;
    lv_area_t img = *area;
    img.y2 += r;
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = tex;
    d.tile = 1;
    d.image_area = img;
    d.clip_radius = r;
    lv_draw_image(layer, &d, &img);
    layer->_clip_area = clip_was;
}

/* The L3 sheet body (drawer, footnote) in Classic: the cream pinstripe
 * ground of a grouped panel, top corners r12 as the Light asset. */
static int sheet_ground(lv_layer_t *layer, const lv_area_t *area)
{
    const lv_image_dsc_t *tex = ra_classic_tex(RA_CK_PIN, 0);
    if(tex == NULL) return 0;
    top_rounded(layer, area, tex, RA_SKIN_SHEET_R);
    s_stats.bodies++;
    s_stats.sheets++;
    return 1;
}

int ra_skin_sheet_head(lv_layer_t *layer, const lv_area_t *sheet, int h)
{
    if(layer == NULL || sheet == NULL || ra_theme_get() != RA_THEME_CLASSIC) return 0;
    const lv_image_dsc_t *tex = ra_classic_tex(RA_CK_BAR, h);
    if(tex == NULL) {
        s_stats.missing_h++;
        s_stats.last_missing_h = (unsigned)h;
        return 0;
    }
    lv_area_t a = { sheet->x1, sheet->y1, sheet->x2, sheet->y1 + h - 1 };
    top_rounded(layer, &a, tex, RA_SKIN_SHEET_R);
    lv_area_t edge = { sheet->x1, a.y2, sheet->x2, a.y2 };     /* the bar's darker edge */
    lv_draw_fill_dsc_t f;
    lv_draw_fill_dsc_init(&f);
    f.color = lv_color_hex(0xA4AAB2);
    f.opa = LV_OPA_COVER;
    lv_draw_fill(layer, &f, &edge);
    s_stats.bodies++;
    s_stats.rules++;
    return 1;
}

/* The depth layer's bodies in Classic: the same strips, placed where
 * ra_depth_body would place its Light 9-slice, plus a 1 px rim (the Light
 * asset bakes its own border; the strips have none). */
int ra_skin_depth(lv_layer_t *layer, const lv_area_t *area, int kind)
{
    if(layer == NULL || area == NULL || ra_theme_get() != RA_THEME_CLASSIC) return 0;
    int ck, radius = 6;
    uint32_t rim;
    if(kind == RA_DK_SHEET) return sheet_ground(layer, area);
    if(kind >= RA_DEPTH_SKIN_LEDGE) { ck = RA_CK_BAR; radius = 0; rim = 0; }
    else if(kind == RA_DK_SEG_RAISED || kind == RA_DK_FIG_ROW) { ck = RA_CK_SEG; rim = 0xA4AAB2; }
    else if(kind == RA_DK_SEG_PRESS) { ck = RA_CK_SEG_DOWN; rim = 0x8E959F; }
    else if(kind == RA_DK_WELL8 || kind == RA_DK_WELL12) { ck = RA_CK_WELL; rim = 0x9AA1AB; radius = kind == RA_DK_WELL12 ? 12 : 8; }
    else if(kind == RA_DK_SEG_ACCENT) { ck = RA_CK_ACC; rim = 0x1E4A8E; }
    else if(kind == RA_DK_SEG_ACCENT_DOWN) { ck = RA_CK_ACC_DOWN; rim = 0x163A72; }
    else return 0;
    int h = lv_area_get_height(area);
    const lv_image_dsc_t *tex = ra_classic_tex(ck, h);
    if(tex == NULL) {
        s_stats.missing_h++;
        s_stats.last_missing_h = (unsigned)h;
        return 0;                                /* the Light body stands in */
    }
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = tex;
    d.tile = 1;
    d.image_area = *area;
    d.clip_radius = radius;
    lv_draw_image(layer, &d, area);
    if(rim) {
        lv_draw_border_dsc_t b;
        lv_draw_border_dsc_init(&b);
        b.color = lv_color_hex(rim);
        b.width = 1;
        b.radius = radius;
        b.opa = LV_OPA_COVER;
        lv_draw_border(layer, &b, area);
    }
    s_stats.bodies++;
    return 1;
}

/* The first opaque body at or above a label, and its gloss role. */
static int label_ground(lv_obj_t *l)
{
    for(lv_obj_t *o = l; o != NULL; o = lv_obj_get_parent(o)) {
        if(lv_obj_get_style_bg_opa(o, LV_PART_MAIN) >= LV_OPA_COVER) {
            int r = role_now(lv_obj_get_style_bg_color(o, LV_PART_MAIN));
            return r == R_LINE ? R_NONE : r;
        }
    }
    return R_NONE;
}

static void emboss_cb(lv_event_t *e)
{
    if(ra_theme_get() != RA_THEME_CLASSIC) return;
    lv_obj_t *l = lv_event_get_current_target(e);
    if(lv_obj_get_style_bg_opa(l, LV_PART_MAIN) >= LV_OPA_COVER) return;   /* its own fill would hide it */
    int g = label_ground(l);
    if(g == R_NONE) return;
    const char *text = lv_label_get_text(l);
    if(text == NULL || text[0] == 0) return;
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    lv_obj_init_draw_label_dsc(l, LV_PART_MAIN, &d);
    lv_area_t a;
    lv_obj_get_content_coords(l, &a);
    if(g == R_SURFACE || g == R_SUNK) {
        /* Engraved into the silver: a light line under the letters. */
        d.color = lv_color_hex(0xFFFFFF);
        d.opa = (lv_opa_t)((d.opa * 210) >> 8);
        lv_area_move(&a, 0, 1);
    }
    else {
        /* White on glossy blue: a dark line above the letters. */
        d.color = lv_color_hex(0x0B2350);
        d.opa = (lv_opa_t)((d.opa * 150) >> 8);
        lv_area_move(&a, 0, -1);
    }
    d.text = text;
    d.text_local = 0;
    lv_draw_label(lv_event_get_layer(e), &d, &a);
    s_stats.embossed++;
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

static int skinnable_body(lv_obj_t *o, int parent_body)
{
    if(lv_obj_has_flag(o, GROUPED_FLAG)) return 1;
    static const lv_style_selector_t sels[4] = {
        LV_PART_MAIN | LV_STATE_DEFAULT, LV_PART_MAIN | LV_STATE_PRESSED,
        LV_PART_MAIN | LV_STATE_CHECKED, LV_PART_MAIN | LV_STATE_CHECKED | LV_STATE_PRESSED,
    };
    for(int s = 0; s < 4; s++) {
        lv_style_value_t v;
        if(lv_obj_get_local_style_prop(o, LV_STYLE_BG_COLOR, &v, sels[s]) != LV_STYLE_RES_FOUND) continue;
        int r = role_any(v.color);
        if(r == R_LINE) {
            if(s == 0 && parent_body && lv_obj_get_style_height(o, LV_PART_MAIN) == 1) return 1;
            continue;
        }
        if(r != R_NONE) return 1;
    }
    return 0;
}

/* mode 0: attach, mode 1: count missing. under: an ancestor is a gloss body. */
static int walk(lv_obj_t *o, int under, int parent_body, int mode)
{
    int n = 0;
    int body = skinnable_body(o, parent_body);
    if(body) {
        if(!has_cb(o, body_cb)) {
            if(mode == 0) {
                lv_obj_add_flag(o, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
                lv_obj_add_event_cb(o, body_cb, LV_EVENT_DRAW_TASK_ADDED, NULL);
            }
            n++;
        }
    }
    if(lv_obj_check_type(o, &lv_label_class) && (under || body)) {
        if(!has_cb(o, emboss_cb)) {
            if(mode == 0) lv_obj_add_event_cb(o, emboss_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
            n++;
        }
    }
    uint32_t c = lv_obj_get_child_count(o);
    for(uint32_t i = 0; i < c; i++) n += walk(lv_obj_get_child(o, (int32_t)i), under || body, body, mode);
    return n;
}

int ra_skin_tree(lv_obj_t *root)
{
    if(root == NULL || ra_theme_get() != RA_THEME_CLASSIC) return 0;
    lv_obj_t *par = lv_obj_get_parent(root);
    return walk(root, 0, par != NULL && skinnable_body(par, 0), 0);
}

int ra_skin_missing(lv_obj_t *root)
{
    if(root == NULL) return 0;
    lv_obj_t *par = lv_obj_get_parent(root);
    return walk(root, 0, par != NULL && skinnable_body(par, 0), 1);
}
