/*
 * ra_layout.h — one geometry table for every screen, in both layouts (F13).
 *
 * The app shows every screen upright in the user's frame: portrait 240 x 432
 * and landscape 432 x 240 (the logical canvas ui/ra_rotate.c turns onto the
 * panel). Each panel takes its rects from ra_layout() when it is built and
 * builds or places itself again from it on a rotation (ra_ui_set_layout and
 * the hosts' relayout hooks); no screen forces the other layout.
 *
 * Gestures mean the same in both layouts, in the user's frame:
 *   x < edge_px, then right ............ Back (a panel) / the Library (reader)
 *   y < top_zone, then down ............ Settings
 *   y >= h - bottom_zone, then up ...... the drawer (a tap on the state pill too)
 *
 * Portability: plain C, no LVGL.
 */
#ifndef RA_LAYOUT_H_INCLUDED
#define RA_LAYOUT_H_INCLUDED

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int x, y, w, h; } ra_rect_t;

typedef struct {
    int land;
    int w, h;                 /* the logical screen */
    /* Full-screen lists (Settings, Contents, Bookmarks, Search, Library):
     * the compact header, a 44 x 44 back arrow then the title. */
    int bar_h;
    int edge_px;              /* left edge zone: Back / Library */
    int top_zone;             /* a pull down from y < top_zone: Settings */
    int bottom_zone;          /* a pull up from y >= h - bottom_zone: the drawer */
    /* Reader: the state pill (play state, %, time left), the notice pill
     * above it and the error band. */
    int pill_y;
    /* Playing and following for pill_hide_ms, the pill leaves and the text
     * takes its rows down to h - away_foot, fading over away_fade above
     * that; a touch, a pause, a notice or an error brings it back. 0: the
     * pill always shows (portrait has the height for it). */
    int pill_hide_ms, away_foot, away_fade;
    int toast_y;
    ra_rect_t band;
    /* The drawer (sheet): its top, the info block (chapter, title,
     * progress) and the five rows. Portrait stacks them; landscape puts the
     * info left of the rows. */
    int sheet_y;
    ra_rect_t sheet_info;     /* in sheet coordinates */
    int sheet_tiles;              /* the five actions as tiles in one line, not rows */
    int sheet_title_lines;    /* the chapter title wraps to at most this many */
    ra_rect_t sheet_rows;     /* in sheet coordinates; rows are 44 tall */
    /* First-launch hints: three cards near the edges they explain. */
    ra_rect_t hint[3];
    const char *hint_text[3];
    /* Search keyboard: key pitch and grid. */
    int key_w, key_h, key_cols, key_rows;
    int search_status_h;
    /* Figure viewer body (at most RA_FIG_VIEW_BYTES / 2 pixels). */
    ra_rect_t fig_body;
} ra_layout_t;

/* The table for the layout the screen shows now (portrait until set). */
const ra_layout_t *ra_layout(void);
const ra_layout_t *ra_layout_of(int land);
/* Called by ra_ui_set_layout (and hosts without a reader) on a rotation. */
void ra_layout_set(int land);

#ifdef __cplusplus
}
#endif
#endif
