/*
 * ra_setpanel.h — the Settings panel (docs/ux/polish-spec.md section 9), one
 * full-screen opaque panel used over the Reader (ra_ui owns one) and over
 * the Library (the host owns one). One labelled row per setting, segments
 * on the right, no scrolling:
 *
 *   Theme    Light 96..160 | Dark 168..232        y  52..96 (icons + words)
 *   Font     Vibes 96..160 | Inter 168..232       y 108..152
 *   Speed    ½× 84..128 | 1× 136..180 | 2× 188..232   y 164..208
 *   Sleep timer (label y 220..240)
 *            Off 16..64 | 15 72..120 | 30 128..176 | 60 184..232   y 244..288
 *   Figures  On 96..160 | Off 168..232            y 300..344
 *   Key echo Full 96..160 | Less 168..232         y 356..400
 *
 * The selected segment is LV_STATE_CHECKED (accent_fill, on_accent); a sync
 * writes only the segments whose selection changed. Closing: Back, a swipe
 * up, or a right swipe from the left edge (x < 16, >= 60 px).
 *
 * Portability: lvgl.h only, no libc.
 */
#ifndef RA_SETPANEL_H_INCLUDED
#define RA_SETPANEL_H_INCLUDED

#include "lvgl.h"
#include "ra_theme.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RA_SETPANEL_SEGS 15   /* RA_UI_BTN_SET_LIGHT .. RA_UI_BTN_SET_FONT_INTER */

typedef struct {
    void *ctx;
    /* A segment was tapped: what = RA_UI_SET_*, value as ra_ui_choose_setting. */
    void (*chose)(void *ctx, int what, int value);
    /* Back or a closing swipe. The owner hides the panel. */
    void (*close)(void *ctx);
} ra_setpanel_cbs_t;

typedef struct ra_setpanel ra_setpanel_t;

ra_setpanel_t *ra_setpanel_create(lv_obj_t *parent, const ra_setpanel_cbs_t *cbs);
void ra_setpanel_destroy(ra_setpanel_t *p);
void ra_setpanel_show(ra_setpanel_t *p, int open);
int ra_setpanel_is_open(const ra_setpanel_t *p);
/* Mark the selected segments for s. Returns the number of state writes. */
int ra_setpanel_sync(ra_setpanel_t *p, const ra_settings_t *s);
/* Recolour after a theme switch (once). Returns style writes. */
int ra_setpanel_apply_theme(ra_setpanel_t *p);
/* Title font follows the font family (F8). */
void ra_setpanel_apply_fonts(ra_setpanel_t *p);
lv_obj_t *ra_setpanel_root(const ra_setpanel_t *p);
lv_obj_t *ra_setpanel_back(const ra_setpanel_t *p);
/* Segment k = button id - RA_UI_BTN_SET_LIGHT. */
lv_obj_t *ra_setpanel_segment(const ra_setpanel_t *p, int k);
/* The (what, value) a segment chooses. */
void ra_setpanel_segment_choice(int k, int *what, int *value);
/* Pure swipe test: 1 when a move from (x0, y0) by (dx, dy) closes the panel. */
int ra_setpanel_closes(int x0, int y0, int dx, int dy);

#ifdef __cplusplus
}
#endif
#endif
