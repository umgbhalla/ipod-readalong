/* ra_setpanel.c — the Settings panel, see ra_setpanel.h. */
#include "ra_setpanel.h"
#include "ra_ui.h"
#include "ra_widgets.h"

#define HEX(c) lv_color_hex(c)

struct ra_setpanel {
    ra_setpanel_cbs_t cbs;
    const ra_palette_t *pal;
    lv_obj_t *root;
    lv_obj_t *back;
    lv_obj_t *title;
    lv_obj_t *seg[RA_SETPANEL_SEGS];
    int open;
    int sw_down, sw_done;
    lv_point_t sw0;
    uint32_t sw_t0;
    int long_tap;           /* the ending press was held still RA_UI_LONG_PRESS_MS */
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
    { RA_UI_SET_MOTION, 0 }, { RA_UI_SET_MOTION, 1 },
    { RA_UI_SET_FONT, RA_FONT_VIBES }, { RA_UI_SET_FONT, RA_FONT_INTER },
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

/* Press/release delta on the panel (its controls bubble here). A press that
 * travelled RA_UI_TAP_SLOP or more is never a tap. */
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
        p->long_tap = 0;
        p->sw0 = pt;
        p->sw_t0 = lv_tick_get();
    }
    else if(code == LV_EVENT_RELEASED && p->sw_down) {
        p->sw_down = 0;
        int dx = (int)(pt.x - p->sw0.x), dy = (int)(pt.y - p->sw0.y);
        int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        if(ax < RA_UI_TAP_SLOP && ay < RA_UI_TAP_SLOP) {
            if(lv_tick_elaps(p->sw_t0) >= RA_UI_LONG_PRESS_MS) {
                p->long_tap = 1;
                p->t_up = lv_tick_get();
            }
            return;
        }
        lv_indev_reset(indev, NULL);           /* no tap at the end of a drag */
        if(lv_tick_elaps(p->sw_t0) > RA_UI_SWIPE_MAX_MS) return;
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
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_RELEASED, p);
    lv_obj_add_event_cb(p->root, root_cb, LV_EVENT_PRESS_LOST, p);

    lv_obj_t *bar = ra_w_top_bar(p->root);
    bubble(bar);
    p->back = ra_w_back_button(bar, "Back", NULL);
    bubble(p->back);
    lv_obj_add_event_cb(p->back, back_cb, LV_EVENT_CLICKED, p);
    p->title = ra_w_panel_title(bar, "Settings");

    const lv_font_t *ui = RA_W_FONT_UI;
    int lh = lv_font_get_line_height(ui);
    /* Two row kinds, each used as one block: short choices are one row with
     * the label at x 16 and the segments in one column 84..232 (2 x 70 or
     * 3 x 44); the two settings with four choices or long words put the
     * label on its own line over full-width segments. Every row is 12 px
     * from the next. The Font segments are samples: each word is set in
     * the face it picks. */
    static const struct { const char *label; int y, first, n, x0, w; } rows[] = {
        { "Theme",    RA_SETPANEL_ROW0_Y,       0, 2, RA_SETPANEL_SEG_X, 70 },
        { "Font",     RA_SETPANEL_ROW0_Y + 56,  13, 2, RA_SETPANEL_SEG_X, 70 },
        { "Speed",    RA_SETPANEL_ROW0_Y + 112, 2, 3, RA_SETPANEL_SEG_X, 44 },
        { "Figures",  RA_SETPANEL_ROW0_Y + 168, 9, 2, RA_SETPANEL_SEG_X, 70 },
        { "Sleep timer (minutes)", RA_SETPANEL_ROW0_Y + 248, 5, 4, 16, 48 },
        { RA_SETPANEL_MOTION_LABEL, RA_SETPANEL_ROW0_Y + 328, 11, 2, 16, 104 },
    };
    static const char *const names[RA_SETPANEL_SEGS] = {
        "Light", "Dark", "\xC2\xBD\xC3\x97", "1\xC3\x97", "2\xC3\x97", "Off", "15", "30", "60",
        "On", "Off", "Animated", "Simple", "Mono", "Sans",
    };
    for(unsigned r = 0; r < sizeof(rows) / sizeof(rows[0]); r++) {
        if(rows[r].x0 == 16)   /* label on its own line, 24 px above the segments */
            ra_w_label(p->root, 16, rows[r].y - 24, 216, 20, rows[r].label, ui, c->ink_soft,
                       LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        else
            ra_w_label(p->root, 16, rows[r].y + (44 - lh) / 2, rows[r].x0 - 16 - 8, lh, rows[r].label, ui,
                       c->ink_soft, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        for(int i = 0; i < rows[r].n; i++) {
            int k = rows[r].first + i;
            int x = rows[r].x0 + i * (rows[r].w + 8);
            const lv_font_t *f = ui;
            if(k == RA_SETPANEL_SEG_FONT_VIBES) f = &ra_font_vibes14;   /* a sample of each face */
            int icon = -1;
            p->seg[k] = ra_w_segment(p->root, x, rows[r].y, rows[r].w, names[k], f, icon, NULL, NULL);
            bubble(p->seg[k]);
            lv_obj_add_event_cb(p->seg[k], seg_cb, LV_EVENT_CLICKED, p);
        }
    }
    lv_obj_add_flag(p->root, LV_OBJ_FLAG_HIDDEN);
    return p;
}

void ra_setpanel_destroy(ra_setpanel_t *p)
{
    if(p == NULL) return;
    if(p->root) lv_obj_delete(p->root);
    lv_free(p);
}

void ra_setpanel_show(ra_setpanel_t *p, int open)
{
    if(p == NULL) return;
    open = open ? 1 : 0;
    if(open) ra_setpanel_apply_theme(p);
    if(p->open == open) return;
    p->open = open;
    if(open) {
        lv_obj_remove_flag(p->root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(p->root, -1);
    }
    else {
        lv_obj_add_flag(p->root, LV_OBJ_FLAG_HIDDEN);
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
            case RA_UI_SET_MOTION:  on = (s->reduce_motion != 0) == (v != 0); break;
            case RA_UI_SET_FONT:    on = (s->font == RA_FONT_INTER) == (v == RA_FONT_INTER); break;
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
