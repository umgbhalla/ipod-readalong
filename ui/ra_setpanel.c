/* ra_setpanel.c — the Settings panel, see ra_setpanel.h. */
#include "ra_setpanel.h"
#include "ra_ui.h"
#include "ra_widgets.h"
#include "ra_transition.h"
#include "ra_present.h"
#include "ra_skin.h"
#include "ra_comp.h"

#define HEX(c) lv_color_hex(c)

struct ra_setpanel {
    ra_setpanel_cbs_t cbs;
    const ra_palette_t *pal;
    lv_obj_t *root;
    lv_obj_t *back;
    lv_obj_t *title;
    lv_obj_t *speed_label;
    int pause_hint;
    lv_obj_t *seg[RA_SETPANEL_SEGS];
    lv_obj_t *diag[2], *diag_heading;
    lv_obj_t *header, *thumb, *edges;
    /* landscape-spec 7.2: the rows scroll under the fixed bar, by the finger
     * only (no momentum, no elastic). body is the clip, content moves. */
    lv_obj_t *body, *content;
    int32_t scroll, scroll_max, scroll0;
    int scrolling;
    int open;
    int sw_down, sw_done;
    int sw_moved;           /* the finger got RA_UI_TAP_SLOP or more from the press */
    lv_point_t sw0;
    uint32_t sw_t0;
    int long_tap;           /* the ending press was held still RA_UI_LONG_PRESS_MS */
    int still;              /* held still RA_UI_LONG_PRESS_MS: a hold, no swipe after it */
    uint32_t t_up;
};

/* A press held still for RA_UI_LONG_PRESS_MS is a hold, never a tap: the
 * CLICKED LVGL sends after it is dropped (one use). */
static int take_long_tap(ra_setpanel_t *p)
{
    if(!p->long_tap) return 0;
    p->long_tap = 0;
    return lv_tick_elaps(p->t_up) < 50;
}

static const struct { int what, value; } k_choice[RA_SETPANEL_SEGS] = {
    { RA_UI_SET_THEME, RA_THEME_LIGHT }, { RA_UI_SET_THEME, RA_THEME_DARK },
    { RA_UI_SET_SPEED, RA_SPEED_HALF }, { RA_UI_SET_SPEED, RA_SPEED_1X }, { RA_UI_SET_SPEED, RA_SPEED_2X },
    { RA_UI_SET_SLEEP, 0 }, { RA_UI_SET_SLEEP, 15 }, { RA_UI_SET_SLEEP, 30 }, { RA_UI_SET_SLEEP, 60 },
    { RA_UI_SET_FIGURES, 1 }, { RA_UI_SET_FIGURES, 0 },
    { RA_UI_SET_FONT, RA_FONT_VIBES }, { RA_UI_SET_FONT, RA_FONT_INTER },
    { RA_UI_SET_TRANS, RA_TRANS_SLIDE }, { RA_UI_SET_TRANS, RA_TRANS_INSTANT },
    { RA_UI_SET_WORDS, 1 }, { RA_UI_SET_WORDS, 0 },
    { RA_UI_SET_THEME, RA_THEME_CLASSIC },
    { RA_UI_SET_ORIENT, RA_ORIENT_AUTO }, { RA_UI_SET_ORIENT, RA_ORIENT_PORTRAIT },   /* F13 */
    { RA_UI_SET_ORIENT, RA_ORIENT_LANDSCAPE },
    { RA_UI_SET_THEME, RA_THEME_AUTO },
    { RA_UI_SET_ACCENT, RA_ACCENT_BLUE }, { RA_UI_SET_ACCENT, RA_ACCENT_TEAL }, { RA_UI_SET_ACCENT, RA_ACCENT_INDIGO },
};

void ra_setpanel_segment_choice(int k, int *what, int *value)
{
    if(k < 0 || k >= RA_SETPANEL_SEGS) { *what = 0; *value = 0; return; }
    *what = k_choice[k].what;
    *value = k_choice[k].value;
}

static void seg_cb(lv_event_t *e)
{
    ra_setpanel_t *p = lv_event_get_user_data(e);
    lv_obj_t *t = lv_event_get_current_target(e);
    if(take_long_tap(p)) return;
    for(int k = 0; k < RA_SETPANEL_SEGS; k++) {
        if(p->seg[k] != t) continue;
        if(p->cbs.chose) p->cbs.chose(p->cbs.ctx, k_choice[k].what, k_choice[k].value);
        return;
    }
}

static void (*s_diag)(int action);
void ra_setpanel_set_diag(void (*fn)(int action)) { s_diag = fn; }

static void diag_cb(lv_event_t *e)
{
    ra_setpanel_t *p = lv_event_get_user_data(e);
    lv_obj_t *t = lv_event_get_current_target(e);
    if(take_long_tap(p)) return;
    int action = t == p->diag[0] ? RA_SETPANEL_DIAG_SHOT : RA_SETPANEL_DIAG_BURST;
    if(s_diag) s_diag(action);
    if(p->diag_heading)
        lv_label_set_text_static(p->diag_heading, !s_diag ? "Diagnostics \xC2\xB7 unavailable" :
                                 action == RA_SETPANEL_DIAG_SHOT ? "Diagnostics \xC2\xB7 capture in 3 s" :
                                 "Diagnostics \xC2\xB7 capturing 60 s");
}

static void back_cb(lv_event_t *e)
{
    ra_setpanel_t *p = lv_event_get_user_data(e);
    if(take_long_tap(p)) return;
    if(p->cbs.close) p->cbs.close(p->cbs.ctx);
}

int ra_setpanel_closes(int x0, int y0, int dx, int dy)
{
    (void)y0;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if(ax < RA_UI_SWIPE_MIN_PX && ay < RA_UI_SWIPE_MIN_PX) return 0;
    if(ay > ax) return dy < 0;                                   /* swipe up */
    return dx > 0 && x0 < RA_UI_EDGE_PX && ax >= RA_UI_EDGE_TRAVEL;  /* right from the edge */
}

void ra_setpanel_scroll_to(ra_setpanel_t *p, int32_t y)
{
    if(p == NULL || p->content == NULL) return;
    if(y < 0) y = 0;
    if(y > p->scroll_max) y = p->scroll_max;
    if(y == p->scroll) return;
    p->scroll = y;
    /* A finger move: copy the rows in the surface when the voice has lead
     * (F12, ra_present), else one LVGL move of the content. */
    const ra_trans_env_t *env = ra_trans_env();
    int32_t lead = (env && env->lead_ms) ? env->lead_ms() : -1;
    lv_area_t view;
    lv_obj_get_coords(p->body, &view);
    /* The fades over the rows' top and bottom are stationary: shift only
     * the rows between them, then the strips redraw (fade + blur). */
    lv_area_t st_top, st_bot;
    int strips = ra_comp_edges_strips(p->edges, &st_top, &st_bot);
    lv_area_t inner = view;
    if(strips) {
        inner.y1 = st_top.y2 + 1;
        inner.y2 = st_bot.y1 - 1;
    }
    if(env && (lead < 0 || lead >= RA_TR_MIN_LEAD_MS) && ra_present_move(p->content, inner, 0, -y, env->surface)) {
        if(strips) {
            lv_obj_invalidate_area(p->edges, &st_top);
            lv_obj_invalidate_area(p->edges, &st_bot);
        }
    }
    else lv_obj_set_y(p->content, -y);
    ra_comp_header_raise(p->header, y > 0);
    ra_comp_scroll_thumb_set(p->thumb, y, p->scroll_max, p->scroll_max + lv_obj_get_height(p->body));
}

int32_t ra_setpanel_scroll_y(const ra_setpanel_t *p) { return p ? p->scroll : 0; }
int32_t ra_setpanel_scroll_max(const ra_setpanel_t *p) { return p ? p->scroll_max : 0; }

/* Press/release delta on the panel (its controls bubble here). A press that
 * travelled RA_UI_TAP_SLOP or more at any point is never a tap, even when
 * it comes back before the release. */
static void root_cb(lv_event_t *e)
{
    ra_setpanel_t *p = lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if(indev == NULL) return;
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);
    if(code == LV_EVENT_PRESSED) {
        p->sw_down = 1;
        p->sw_done = 0;
        p->sw_moved = 0;
        p->long_tap = 0;
        p->still = 0;
        p->sw0 = pt;
        p->sw_t0 = lv_tick_get();
        p->scrolling = 0;
        p->scroll0 = p->scroll;
    }
    else if(code == LV_EVENT_PRESSING && p->sw_down) {
        int ax = (int)(pt.x - p->sw0.x), ay = (int)(pt.y - p->sw0.y);
        if(ax < 0) ax = -ax;
        if(ay < 0) ay = -ay;
        if(ax >= RA_UI_TAP_SLOP || ay >= RA_UI_TAP_SLOP) p->sw_moved = 1;
        /* Section 13: a drag that follows a hold is not a swipe. */
        if(!p->sw_moved && lv_tick_elaps(p->sw_t0) >= RA_UI_LONG_PRESS_MS) p->still = 1;
        /* A vertical drag that went down on the rows scrolls them, when
         * they overflow; a drag on the bar never scrolls. */
        if(!p->still && p->scroll_max > 0 && p->sw0.y >= RA_COMP_HEADER_H &&
           (p->scrolling || (ay >= RA_UI_TAP_SLOP && ay > ax))) {
            p->scrolling = 1;
            ra_setpanel_scroll_to(p, p->scroll0 - (int32_t)(pt.y - p->sw0.y));
        }
    }
    else if(code == LV_EVENT_RELEASED && p->sw_down) {
        p->sw_down = 0;
        int dx = (int)(pt.x - p->sw0.x), dy = (int)(pt.y - p->sw0.y);
        int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        if(ax < RA_UI_TAP_SLOP && ay < RA_UI_TAP_SLOP && !p->sw_moved) {
            if(lv_tick_elaps(p->sw_t0) >= RA_UI_LONG_PRESS_MS) {
                p->long_tap = 1;
                p->t_up = lv_tick_get();
            }
            return;
        }
        lv_indev_reset(indev, NULL);           /* no tap at the end of a drag */
        if(p->still) return;                   /* a hold, then a drag: no swipe */
        if(lv_tick_elaps(p->sw_t0) > RA_UI_SWIPE_MAX_MS) return;
        /* A scroll that moved the rows is only a scroll. One that found
         * them already at that end closes like before (swipe up). */
        if(p->scrolling && p->scroll != p->scroll0) return;
        if(ra_setpanel_closes((int)p->sw0.x, (int)p->sw0.y, dx, dy) && p->cbs.close)
            p->cbs.close(p->cbs.ctx);
    }
    else if(code == LV_EVENT_PRESS_LOST) {
        p->sw_down = 0;
    }
}

static void bubble(lv_obj_t *o)
{
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

ra_setpanel_t *ra_setpanel_create(lv_obj_t *parent, const ra_setpanel_cbs_t *cbs)
{
    ra_setpanel_t *p = lv_malloc_zeroed(sizeof(*p));
    if(p == NULL) return NULL;
    if(cbs) p->cbs = *cbs;
    p->pal = ra_theme();
    const ra_palette_t *c = p->pal;

    p->root = ra_comp_page(parent, 0, 0, 240, 432);
    ra_theme_own(p->root);          /* ra_setpanel_apply_theme restyles it, never an ancestor's walk */
    /* Opaque to touch: nothing under the panel can be hit (rule 4). */
    lv_obj_add_flag(p->root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(p->root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(p->root, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_PRESSED, p);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_PRESSING, p);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_RELEASED, p);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_PRESS_LOST, p);
    (void)c;

    /* components.md 4: Page (list), Header "Settings", one Segmented
     * control per setting, each a heading on its own line and the track full
     * width under it (feedback 5), 76 px apart; the rows scroll under the
     * header (it rises to E1 once they do) and fade into the paper at the
     * bottom. */
    const int W = 240, H = 432, top = RA_COMP_HEADER_H;
    p->body = ra_comp_box(p->root, 0, top, W, H - top);
    bubble(p->body);
    p->content = ra_comp_box(p->body, 0, 0, W, H - top);
    bubble(p->content);
    p->header = ra_comp_header(p->root, W, 20, "Settings", NULL, &p->title, NULL);
    bubble(p->header);
    /* The legacy hidden Back keeps the host API (a swipe closes the panel). */
    p->back = ra_w_button(p->header, 0, 0, 1, 1);
    lv_obj_add_flag(p->back, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(p->back, back_cb, LV_EVENT_CLICKED, p);

    static const char *const names[RA_SETPANEL_SEGS] = {
        "Light", "Dark", "0.5\xC3\x97", "1\xC3\x97", "2\xC3\x97", "Off", "15 min", "30 min", "60 min",
        "On", "Off", "Mono", "Sans", "Slide", "Instant", "On", "Off", "Classic", "Auto", "Portrait", "Landscape", "Auto", "Blue", "Teal", "Indigo",
    };
    static const struct { const char *heading; int n; int k[4]; } groups[] = {
        { "Theme",          4, { 0, 1, RA_SETPANEL_SEG_AUTO, RA_SETPANEL_SEG_CLASSIC } },
        { "Accent",         3, { RA_SETPANEL_SEG_ACCENT0, RA_SETPANEL_SEG_ACCENT0 + 1, RA_SETPANEL_SEG_ACCENT0 + 2 } },
        { "Font",           2, { 11, 12 } },
        { "Speed",          3, { 2, 3, 4 } },
        { "Sleep",          4, { 5, 6, 7, 8 } },
        { "Figures",        2, { 9, 10 } },
        { "Motion",         2, { 13, 14 } },
        { "Words",          2, { 15, 16 } },
        { "Orientation",    3, { RA_SETPANEL_SEG_ORIENT, RA_SETPANEL_SEG_ORIENT + 1, RA_SETPANEL_SEG_ORIENT + 2 } },
    };
    uint32_t swatch[3];
    for(int i = 0; i < 3; i++) swatch[i] = ra_theme_palette_ex(RA_THEME_LIGHT, i)->accent_fill;
    int y = 12;
    for(unsigned g = 0; g < sizeof(groups) / sizeof(groups[0]); g++) {
        const char *labels[4];
        lv_obj_t *segs[4];
        for(int i = 0; i < groups[g].n; i++) labels[i] = names[groups[g].k[i]];
        lv_obj_t *heading = NULL;
        lv_obj_t *grp = ra_comp_segmented(p->content, 16, y, W - 32, 20, groups[g].heading, labels, groups[g].n,
                                          g == 1 ? swatch : NULL, segs, &heading);
        bubble(grp);
        if(groups[g].k[0] == 2) p->speed_label = heading;
        for(int i = 0; i < groups[g].n; i++) {
            int k = groups[g].k[i];
            p->seg[k] = segs[i];
            /* Book font segments are samples: each word in the face it picks. */
            if(k == RA_SETPANEL_SEG_FONT_VIBES) {
                lv_obj_t *l = lv_obj_get_child(segs[i], 0);      /* the label is child 0 */
                if(l) lv_obj_set_style_text_font(l, &ra_font_vibes14, 0);
            }
            lv_obj_add_event_cb(p->seg[k], seg_cb, LV_EVENT_CLICKED, p);
        }
        y += RA_COMP_SEG_PITCH;
    }
    {
        /* Diagnostics: two actions, never a selection (ra_shot). */
        static const char *const diag_labels[2] = { "After 3 s", "Changes 60 s" };
        lv_obj_t *grp = ra_comp_segmented(p->content, 16, y, W - 32, 20, "Diagnostics \xC2\xB7 Capture screen",
                                          diag_labels, 2, NULL, p->diag, &p->diag_heading);
        bubble(grp);
        for(int i = 0; i < 2; i++) lv_obj_add_event_cb(p->diag[i], diag_cb, LV_EVENT_CLICKED, p);
        y += RA_COMP_SEG_PITCH;
    }
    int content_h = y + 40 - 16;               /* room for the bottom fade */
    if(content_h < H - top) content_h = H - top;
    lv_obj_set_height(p->content, content_h);
    p->scroll_max = content_h - (H - top);
    /* fades over the rows (24 px under the header, 40 px at the bottom) and
     * the scroll thumb, above the rows and below nothing else */
    p->edges = ra_comp_edges(p->root, 0, top, W, H - top, 0, 0, 40, 0);
    p->thumb = ra_comp_scroll_thumb(p->root, W - 6, top, H - top);
    lv_obj_move_to_index(p->header, -1);
    lv_obj_add_flag(p->root, LV_OBJ_FLAG_HIDDEN);
    ra_skin_grouped(p->root);     /* F6: pinstripe ground in Classic */
    ra_skin_tree(p->root);
    return p;
}

void ra_setpanel_destroy(ra_setpanel_t *p)
{
    if(p == NULL) return;
    if(p->root) lv_obj_delete(p->root);
    lv_free(p);
}

void ra_setpanel_pause_hint(ra_setpanel_t *p, int show)
{
    if(!p || !p->speed_label || p->pause_hint == !!show || (show && !p->open)) return;
    p->pause_hint = !!show;
    lv_label_set_text_static(p->speed_label, show ? "Speed \xC2\xB7 pause first" : "Speed");
}

void ra_setpanel_show(ra_setpanel_t *p, int open)
{
    if(p == NULL) return;
    open = open ? 1 : 0;
    if(open) ra_setpanel_apply_theme(p);
    if(p->open == open) return;
    p->open = open;
    if(open) {
        ra_setpanel_scroll_to(p, 0);   /* opens at its top */
        if(p->diag_heading) lv_label_set_text_static(p->diag_heading, "Diagnostics \xC2\xB7 Capture screen");
        lv_obj_remove_flag(p->root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(p->root, -1);
    }
    else {
        lv_obj_add_flag(p->root, LV_OBJ_FLAG_HIDDEN);
        ra_setpanel_pause_hint(p, 0);
    }
}

int ra_setpanel_is_open(const ra_setpanel_t *p)
{
    return p ? p->open : 0;
}

int ra_setpanel_sync(ra_setpanel_t *p, const ra_settings_t *s)
{
    if(p == NULL || s == NULL) return 0;
    int w = 0;
    for(int k = 0; k < RA_SETPANEL_SEGS; k++) {
        int v = k_choice[k].value, on = 0;
        switch(k_choice[k].what) {
            case RA_UI_SET_THEME:   on = s->theme == v; break;
            case RA_UI_SET_ACCENT:  on = s->accent == v; break;
            case RA_UI_SET_SPEED:   on = s->speed == v; break;
            case RA_UI_SET_SLEEP:   on = s->sleep_min == v; break;
            case RA_UI_SET_FIGURES: on = (s->figures_on != 0) == (v != 0); break;
            case RA_UI_SET_FONT:    on = (s->font == RA_FONT_INTER) == (v == RA_FONT_INTER); break;
            case RA_UI_SET_TRANS:   on = (s->transitions == RA_TRANS_INSTANT) == (v == RA_TRANS_INSTANT); break;
            case RA_UI_SET_WORDS:   on = (s->words != 0) == (v != 0); break;
            case RA_UI_SET_ORIENT:  on = s->orientation == v; break;
            default: break;
        }
        w += ra_comp_seg_select(p->seg[k], on);
    }
    return w;
}

int ra_setpanel_apply_theme(ra_setpanel_t *p)
{
    if(p == NULL || p->pal == ra_theme()) return 0;
    int w = ra_comp_restyle(p->root, p->pal);
    ra_skin_tree(p->root);
    p->pal = ra_theme();
    return w;
}

void ra_setpanel_apply_fonts(ra_setpanel_t *p)
{
    (void)p;   /* titles are Inter SemiBold 20 in both families (ra_w_panel_title) */
}

lv_obj_t *ra_setpanel_root(const ra_setpanel_t *p) { return p ? p->root : NULL; }
lv_obj_t *ra_setpanel_back(const ra_setpanel_t *p) { return p ? p->back : NULL; }
lv_obj_t *ra_setpanel_diag(const ra_setpanel_t *p, int i)
{
    return (p && i >= 0 && i < 2) ? p->diag[i] : NULL;
}

lv_obj_t *ra_setpanel_segment(const ra_setpanel_t *p, int k)
{
    return (p && k >= 0 && k < RA_SETPANEL_SEGS) ? p->seg[k] : NULL;
}
