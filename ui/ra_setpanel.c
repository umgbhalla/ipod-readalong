/* ra_setpanel.c — the Settings panel, see ra_setpanel.h. */
#include "ra_setpanel.h"
#include "ra_ui.h"
#include "ra_widgets.h"
#include "ra_transition.h"
#include "ra_present.h"
#include "ra_skin.h"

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
    if(!(env && (lead < 0 || lead >= RA_TR_MIN_LEAD_MS) && ra_present_move(p->content, view, 0, -y, env->surface)))
        lv_obj_set_y(p->content, -y);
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
        if(!p->still && p->scroll_max > 0 && p->sw0.y >= RA_W_BAR_H &&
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

    p->root = ra_w_box(parent, 0, 0, 240, 432, c->paper, LV_OPA_COVER);
    /* Opaque to touch: nothing under the panel can be hit (rule 4). */
    lv_obj_add_flag(p->root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(p->root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(p->root, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_PRESSED, p);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_PRESSING, p);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_RELEASED, p);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_PRESS_LOST, p);

    lv_obj_t *bar = ra_w_top_bar(p->root);
    bubble(bar);
    p->back = ra_w_back_button(bar, "Back", NULL);
    bubble(p->back);
    lv_obj_add_event_cb(p->back, back_cb, LV_EVENT_CLICKED, p);
    /* Rev 3/4: no back arrow (a swipe up or the left-edge swipe closes the
     * panel); the hidden button keeps the host API. Title at the left. */
    lv_obj_add_flag(p->back, LV_OBJ_FLAG_HIDDEN);
    p->title = ra_w_panel_title(bar, "Settings");
    lv_obj_set_x(p->title, 16);
    lv_obj_set_style_text_align(p->title, LV_TEXT_ALIGN_LEFT, 0);
    /* Rows live in content (y relative to the bar's bottom) inside the body
     * clip under the bar. The bar is drawn last so it stays on top. */
    p->body = ra_w_box(p->root, 0, RA_W_BAR_H, 240, 432 - RA_W_BAR_H, c->paper, LV_OPA_TRANSP);
    bubble(p->body);
    p->content = ra_w_box(p->body, 0, 0, 240, 432 - RA_W_BAR_H, c->paper, LV_OPA_TRANSP);
    bubble(p->content);
    lv_obj_move_to_index(bar, -1);

    const lv_font_t *ui = RA_W_FONT_UI;
    int lh = lv_font_get_line_height(ui);
    /* One row design for every setting: the label at x 16 (ink_soft, one
     * line in the 64 px slot, one style for all, centred on its segments), the segments in one column
     * 84..232 (two of 70 or three of 44, 8 px apart). The sleep timer's four
     * choices take two lines of two. Rows are 10 px apart. The Font segments
     * are samples: each word is set in the face it picks. */
    static const struct { const char *label; int y, first, n, w; } rows[] = {
        { "Theme",              RA_SETPANEL_ROW0_Y,       0, 2, 70 },
        { "Font",               RA_SETPANEL_ROW0_Y + 54,  11, 2, 70 },
        { "Speed",              RA_SETPANEL_ROW0_Y + 108, 2, 3, 44 },
        { "Figures",            RA_SETPANEL_ROW0_Y + 162, 9, 2, 70 },
        { "Sleep",              RA_SETPANEL_ROW0_Y + 216, 5, 4, 70 },
        { "Motion",             RA_SETPANEL_ROW0_Y + 322, 13, 2, 70 },
        { "Words",              RA_SETPANEL_ROW0_Y + 376, 15, 2, 70 },
        { "Orientation",        RA_SETPANEL_ROW0_Y + 430, RA_SETPANEL_SEG_ORIENT, 3, 0 },
    };
    static const char *const names[RA_SETPANEL_SEGS] = {
        "Light", "Dark", "0.5\xC3\x97", "1\xC3\x97", "2\xC3\x97", "Off", "15 min", "30 min", "60 min",
        "On", "Off", "Mono", "Sans", "Slide", "Instant", "On", "Off", "Classic", "Auto", "Portrait", "Landscape",
    };
    const int top = RA_W_BAR_H;   /* row y in panel coordinates -> content */
    int bottom = 0;
    for(unsigned r = 0; r < sizeof(rows) / sizeof(rows[0]); r++) {
        int per = rows[r].n == 4 ? 2 : rows[r].n;            /* segments per line */
        int lines = (rows[r].n + per - 1) / per;
        int block = lines * 44 + (lines - 1) * 8;
        int ll = 1;
        for(const char *s = rows[r].label; *s; s++) ll += *s == '\n';
        /* F13 Orientation: "Landscape" needs 80 px, so the label has a line
         * of its own (18 px + 4) and three segments span 16..232. */
        int orient = k_choice[rows[r].first].what == RA_UI_SET_ORIENT;
        if(orient) block += 22;
        if(rows[r].y + block > bottom) bottom = rows[r].y + block;
        lv_obj_t *label = ra_w_label(p->content, 16,
                                     rows[r].y - top + (orient ? 0 : (block - ll * lh) / 2),
                                     orient ? 216 : RA_SETPANEL_SEG_X - 16 - 4, ll * lh, rows[r].label, ui,
                                     c->ink_soft, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        if(k_choice[rows[r].first].what == RA_UI_SET_SPEED) p->speed_label = label;
        int theme_row = k_choice[rows[r].first].what == RA_UI_SET_THEME;
        for(int i = 0; i < rows[r].n + theme_row; i++) {
            /* Theme: Light, Dark, Classic (F6). Three of 44 cannot hold
             * "Classic" in Inter 14 (48 px), so this row alone starts at x 66
             * (after "Theme", which ends at x 59): 46 + 46 + 58 + 2 x 8 = 166
             * to x 232. */
            static const int tw[3] = { 46, 46, 58 }, tx[3] = { 0, 54, 108 };
            int k = (theme_row && i == 2) ? RA_SETPANEL_SEG_CLASSIC : rows[r].first + i;
            int x = theme_row ? RA_SETPANEL_THEME_X + tx[i]
                              : RA_SETPANEL_SEG_X + (i % per) * (rows[r].w + 8);
            int y = rows[r].y - top + (theme_row ? 0 : (i / per) * 52);
            int w = theme_row ? tw[i] : rows[r].w;
            static const int ox[3] = { 16, 72, 152 }, ow[3] = { 48, 72, 80 };
            if(orient) {
                x = ox[i];
                w = ow[i];
                y = rows[r].y - top + 22;
            }
            const lv_font_t *f = ui;
            if(k == RA_SETPANEL_SEG_FONT_VIBES) f = &ra_font_vibes14;   /* a sample of each face */
            p->seg[k] = ra_w_segment(p->content, x, y, w, names[k], f, -1, NULL, NULL);
            bubble(p->seg[k]);
            lv_obj_add_event_cb(p->seg[k], seg_cb, LV_EVENT_CLICKED, p);
        }
    }
    /* Same 14 px of paper under the last row as before it scrolled. */
    int content_h = bottom + 14 - top;
    if(content_h < 432 - top) content_h = 432 - top;
    lv_obj_set_height(p->content, content_h);
    p->scroll_max = content_h - (432 - top);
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
    int h = lv_font_get_line_height(RA_W_FONT_UI) * (show ? 2 : 1);
    lv_obj_set_y(p->speed_label, RA_SETPANEL_ROW0_Y + 108 - RA_W_BAR_H + (44 - h) / 2);
    lv_obj_set_height(p->speed_label, h);
    lv_label_set_text_static(p->speed_label, show ? "Pause\nfirst" : "Speed");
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
            case RA_UI_SET_SPEED:   on = s->speed == v; break;
            case RA_UI_SET_SLEEP:   on = s->sleep_min == v; break;
            case RA_UI_SET_FIGURES: on = (s->figures_on != 0) == (v != 0); break;
            case RA_UI_SET_FONT:    on = (s->font == RA_FONT_INTER) == (v == RA_FONT_INTER); break;
            case RA_UI_SET_TRANS:   on = (s->transitions == RA_TRANS_INSTANT) == (v == RA_TRANS_INSTANT); break;
            case RA_UI_SET_WORDS:   on = (s->words != 0) == (v != 0); break;
            case RA_UI_SET_ORIENT:  on = s->orientation == v; break;
            default: break;
        }
        w += ra_w_set_checked(p->seg[k], on);
    }
    return w;
}

int ra_setpanel_apply_theme(ra_setpanel_t *p)
{
    if(p == NULL || p->pal == ra_theme()) return 0;
    int w = ra_theme_recolor_tree(p->root, p->pal, ra_theme());
    p->pal = ra_theme();
    return w;
}

void ra_setpanel_apply_fonts(ra_setpanel_t *p)
{
    (void)p;   /* titles are Inter SemiBold 20 in both families (ra_w_panel_title) */
}

lv_obj_t *ra_setpanel_root(const ra_setpanel_t *p) { return p ? p->root : NULL; }
lv_obj_t *ra_setpanel_back(const ra_setpanel_t *p) { return p ? p->back : NULL; }
lv_obj_t *ra_setpanel_segment(const ra_setpanel_t *p, int k)
{
    return (p && k >= 0 && k < RA_SETPANEL_SEGS) ? p->seg[k] : NULL;
}
