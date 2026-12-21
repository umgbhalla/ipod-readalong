/*
 * ra_setpanel.h — the Settings panel (docs/ux/polish-spec.md section 9), one
 * full-screen opaque panel used over the Reader (ra_ui owns one) and over
 * the Library (the host owns one). One row design: a one-word
 * label at x 16 (one line, one style for every row, centred on its
 * segments), the segments in one column 84..232:
 *
 *   Theme      Light 84..154 | Dark 162..232                 y  52..96
 *   Font       Mono 84..154 | Sans 162..232 (each in its face) y 106..150
 *   Speed      0.5x 84..128 | 1x 136..180 | 2x 188..232      y 160..204
 *   Figures    On 84..154 | Off 162..232                      y 214..258
 *   Sleep      Off 84..154 | 15 min 162..232                  y 268..312
 *              30 min 84..154 | 60 min 162..232               y 320..364
 *   Motion     Slide 84..154 | Instant 162..232               y 374..418
 *   Words      On 84..154 | Off 162..232                      y 428..472
 *   Orientation (label 482..500, F13)
 *              Auto 16..64 | Portrait 72..144 | Landscape 152..232  y 504..548
 *   Diagnostics · Capture screen: After 3 s | Changes 60 s (ra_shot; two
 *              actions, never selected; the host's ra_setpanel_set_diag hook)
 *
 * Rows are 10 px apart, segments 8 px apart, 14 px of paper under the last.
 * The rows overflow the panel, so they scroll under the fixed top bar
 * (landscape-spec 7.2): a vertical drag that goes down on the rows moves
 * them with the shared fling and elastic return. A swipe up that finds
 * them already at the end closes the panel as before.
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

#define RA_SETPANEL_SEGS 24   /* RA_UI_BTN_SET_LIGHT .. RA_UI_BTN_SET_ACCENT_INDIGO */
#define RA_SETPANEL_SEG_ORIENT  17   /* F13: Auto, Portrait, Landscape (17..19) */
#define RA_SETPANEL_SEG_AUTO    20   /* Theme: Auto (by the clock) */
#define RA_SETPANEL_SEG_ACCENT0 21   /* Accent: Blue, Teal, Indigo (21..23) */
#define RA_SETPANEL_ROW0_Y 52
#define RA_SETPANEL_SEG_X  84
#define RA_SETPANEL_THEME_X 66   /* the Theme row's three segments (F6) */
#define RA_SETPANEL_SEG_FONT_VIBES 11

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
/* F13: build the panel again at the layout's size (ra_layout.h) after a
 * rotation; the owner syncs the selection after. 1 when it rebuilt. */
int ra_setpanel_layout(ra_setpanel_t *p);
void ra_setpanel_show(ra_setpanel_t *p, int open);
/* A playing background voice must pause before changing speed. */
void ra_setpanel_pause_hint(ra_setpanel_t *p, int show);
int ra_setpanel_is_open(const ra_setpanel_t *p);
int ra_setpanel_busy(const ra_setpanel_t *p);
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
/* Rows scroll (px from the top, 0..scroll_max). */
void ra_setpanel_scroll_to(ra_setpanel_t *p, int32_t y);
int32_t ra_setpanel_scroll_y(const ra_setpanel_t *p);
int32_t ra_setpanel_scroll_max(const ra_setpanel_t *p);
/* Diagnostics row (docs/device-debugging.md). One hook for every panel. */
#define RA_SETPANEL_DIAG_SHOT  1   /* capture the screen after 3 s           */
#define RA_SETPANEL_DIAG_BURST 2   /* capture every change for 60 s (burst)  */
void ra_setpanel_set_diag(void (*fn)(int action));
lv_obj_t *ra_setpanel_diag(const ra_setpanel_t *p, int i);   /* i 0, 1 */
/* Pure swipe test: 1 when a move from (x0, y0) by (dx, dy) closes the panel. */
int ra_setpanel_closes(int x0, int y0, int dx, int dy);

#ifdef __cplusplus
}
#endif
#endif
