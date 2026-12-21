/*
 * ra_figure.h — full-screen figure viewer for ReadAlong (F2 images, F3 zoom).
 *
 * Portable LVGL 9 widget for the 240x432 panel (mock + NanoApps): no file I/O,
 * no libc. The host owns the pixels (an RGB565 lv_image_dsc_t it loaded on
 * demand) and frees them after ra_figure_destroy(). Layout (Rev 4: no
 * on-screen controls, every action is a gesture):
 *
 *   y   0..44   "Figure N" centred over the paper (a label, no bar)
 *   y  44..384  body        the figure; drag pans, double tap toggles
 *                           Fit / 2x, pinch zooms (host feeds ra_figure_pinch
 *                           from its multi-touch source)
 *   y 384..432  a notice strip shown only for RA_FIG_NOTE_MS
 *   anywhere    a swipe right from the left edge at Fit goes back
 *
 * Colours come from ra_theme() when the viewer is created (the theme can only
 * change in the Library, so a viewer never lives across a switch).
 *
 * Zoom is q8 relative to the base (1x) figure size: 256 = base pixels. The
 * base copy is packed to fit the body (240 x 340), so fit >= 256; a copy
 * packed for the older 240 x 352 body fits slightly below 1:1 (sampled). The host may swap in a
 * sharper "detail" copy (the packer's -2x file) with ra_figure_set_image(); the
 * displayed size does not change, only the source the view samples from.
 *
 * Zoomed drawing: the NanoApps resident LVGL is built without
 * LV_DRAW_SW_SUPPORT_RGB565A8, so lv_image scale/zoom of an RGB565 source draws
 * nothing on the device. The viewer therefore samples the visible part of the
 * zoomed figure itself (nearest neighbour) into one body-sized RGB565 buffer
 * (RA_FIG_VIEW_BYTES) that the host allocates through view_alloc on the first
 * zoom (heap-checked) and gets back through view_free on destroy. Without it
 * the figure stays at Fit (a small figure whose Fit is above 1:1 is shown 1:1,
 * which needs no buffer) and a zoom the reader asks for says
 * "Not enough memory to enlarge".
 */
#ifndef RA_FIGURE_H_INCLUDED
#define RA_FIGURE_H_INCLUDED

#include "lvgl.h"
#include "ra_widgets.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_FIG_W          240
#define RA_FIG_H          432
#define RA_FIG_BAR_H      44
#define RA_FIG_BODY_Y     44
#define RA_FIG_BODY_W     240
#define RA_FIG_BODY_H     340
#define RA_FIG_BOTTOM_Y   384
#define RA_FIG_NOTE_MS    2500     /* "Not enough memory to enlarge" below the body */
#define RA_FIG_MAX_MUL    4        /* max zoom = 4 x fit                      */
#define RA_FIG_STEP_Q8    384      /* one Zoom in/out step = x1.5             */
#define RA_FIG_PINCH_MS   66       /* apply pinch zoom at most ~15 Hz          */
#define RA_FIG_DTAP_MS    300
#define RA_FIG_DTAP_PX    24
#define RA_FIG_DRAG_SLOP  RA_W_TAP_SLOP  /* px before a press becomes a pan: the shared tap slop */
#define RA_FIG_EDGE_PX    16       /* swipe right from x < 16 ...             */
#define RA_FIG_EDGE_TRAVEL 60      /* ... travelling 60 px, at Fit: Back      */
#define RA_FIG_SWIPE_MAX_MS 1000   /* a swipe ends within 1 s of the press    */
#define RA_FIG_VIEW_BYTES (RA_FIG_BODY_W * RA_FIG_BODY_H * 2)
#define RA_FIG_BODY_MAX_W 432      /* F13: the landscape body is 416 x 196 (<= VIEW_BYTES) */

#define RA_FIG_DRAG_BEGIN 0
#define RA_FIG_DRAG_MOVE  1
#define RA_FIG_DRAG_END   2

#define RA_FIG_PINCH_BEGIN 0
#define RA_FIG_PINCH_MOVE  1
#define RA_FIG_PINCH_END   2

typedef struct {
    void *ctx;
    /* Back (the left-edge swipe, ra_figure_back): the host destroys the
     * viewer (from its own context, after this returns) and frees the
     * pixels. */
    void (*close)(void *ctx);
    /* First zoom past Fit: the host may load the sharper detail copy and hand
     * it over with ra_figure_set_image(). Optional. */
    void (*want_detail)(void *ctx);
    void (*status)(void *ctx, const char *text);
    /* Zoomed-view buffer (RA_FIG_VIEW_BYTES, 2-byte aligned). view_alloc may
     * return NULL (heap guard); view_free gets it back on destroy. */
    void *(*view_alloc)(void *ctx, uint32_t bytes);
    void (*view_free)(void *ctx, void *p);
} ra_figure_cbs_t;

typedef struct ra_figure ra_figure_t;

/* base_w x base_h: size of the 1x figure (<= 240x352). Shows the message
 * "Loading figure…" until ra_figure_set_image(). */
ra_figure_t *ra_figure_create(lv_obj_t *parent, const ra_figure_cbs_t *cbs, int base_w, int base_h);
void ra_figure_destroy(ra_figure_t *f);
/* F13: lay the viewer out again at the layout's size (ui/ra_layout.h) after
 * a rotation, back at Fit. 1 when it changed. */
int ra_figure_set_layout(ra_figure_t *f);

/* Show a centred message instead of the image ("Loading figure…",
 * "Not enough memory for this figure", ...). NULL/"" clears it. */
/* Title "Figure N" centred in the top bar; playing shows the now_reading
 * icon beside it (one flag write when the play state changes). */
void ra_figure_set_title(ra_figure_t *f, const char *title, int playing);
/* The bar title as last set ("" before any). */
const char *ra_figure_title_text(const ra_figure_t *f);
void ra_figure_set_message(ra_figure_t *f, const char *msg);
/* Show (or swap to) pixels. dsc may be the base or the detail copy; the
 * viewer keeps the current zoom and scroll. The descriptor must stay valid
 * until it is replaced or the viewer is destroyed. */
void ra_figure_set_image(ra_figure_t *f, const lv_image_dsc_t *dsc);

int ra_figure_zoom(const ra_figure_t *f);
int ra_figure_fit_zoom(const ra_figure_t *f);
int ra_figure_max_zoom(const ra_figure_t *f);
/* Zoom keeping the figure point under screen point (ax, ay) in place; pass
 * ax < 0 for the body centre. Clamped to [fit, max]. */
void ra_figure_set_zoom(ra_figure_t *f, int zoom_q8, int ax, int ay);
void ra_figure_fit(ra_figure_t *f);
void ra_figure_zoom_step(ra_figure_t *f, int dir);   /* +1 in, -1 out */
/* Pan the zoomed figure by (dx, dy) display pixels (clamped). */
void ra_figure_pan(ra_figure_t *f, int dx, int dy);
/* One-finger drag in screen pixels (the body's press events call it): after
 * RA_FIG_DRAG_SLOP px it pans and the release is not a tap. Pan steps are
 * applied at most every RA_FIG_PINCH_MS (first move and release at once).
 * Ignored while a pinch is active. */
void ra_figure_drag(ra_figure_t *f, int phase, int x, int y);
/* Section 13: a body swipe that starts at x0 < RA_FIG_EDGE_PX and moves
 * right (dominant axis) by RA_FIG_EDGE_TRAVEL or more goes back, at Fit only
 * (zoomed in, the same drag pans). */
int ra_figure_edge_swipe_closes(int x0, int dx, int dy, int at_fit);
/* Two-finger input in screen pixels. BEGIN locks the pair, stops any drag
 * and records the start distance; MOVE scales by the distance
 * ratio around the moving midpoint (rate-limited to RA_FIG_PINCH_MS); END
 * applies the last step and swallows taps for RA_FIG_DTAP_MS. */
void ra_figure_pinch(ra_figure_t *f, int phase, int x0, int y0, int x1, int y1);
/* Single tap at a screen point (the body click handler calls it; exposed so
 * tests can drive double taps): two taps within RA_FIG_DTAP_MS / _PX toggle
 * Fit <-> 2 x fit around the tap. */
void ra_figure_tap(ra_figure_t *f, int x, int y);
/* The same as the swipe from the left edge: the close callback. */
void ra_figure_back(ra_figure_t *f);

/* ---- Load pacing (device and mock share it) --------------------------------
 * The host streams figure pixels in chunks from its per-frame hook, after its
 * audio and poll work. Before each chunk it asks ra_figure_pace():
 *  - spent_us (time this frame has already used) > RA_FIG_FRAME_US: skip, always;
 *  - a pinch or a one-finger pan is in progress: skip (the view is redrawing);
 *  - the view was redrawn since the last call, or the host says the previous
 *    frame was slow (prev_slow): skip, but at most RA_FIG_SOFT_SKIP_MAX frames
 *    in a row so a busy screen cannot starve the load.
 * Returns 1 when one chunk may be read now. Counters are for traces/tests. */
#define RA_FIG_FRAME_US      4000u
#define RA_FIG_SOFT_SKIP_MAX 4
typedef struct {
    uint32_t applies;          /* view updates seen at the last call */
    int busy_run;              /* consecutive soft skips */
    uint32_t reads, skip_budget, skip_busy;
} ra_figure_pace_t;
void ra_figure_pace_reset(ra_figure_pace_t *p, const ra_figure_t *f);
int ra_figure_pace(ra_figure_pace_t *p, const ra_figure_t *f, uint32_t spent_us, int prev_slow);

/* ---- Introspection (selftest) -------------------------------------------- */
lv_obj_t *ra_figure_root(const ra_figure_t *f);
lv_obj_t *ra_figure_body(const ra_figure_t *f);
lv_obj_t *ra_figure_image(const ra_figure_t *f);
/* Rev 4: always NULL (no Back, Fit or zoom buttons). */
/* Restyle an open viewer for the current palette, once. */
int ra_figure_apply_theme(ra_figure_t *f);
lv_obj_t *ra_figure_back_button(const ra_figure_t *f);
lv_obj_t *ra_figure_fit_button(const ra_figure_t *f);
lv_obj_t *ra_figure_zoom_in_button(const ra_figure_t *f);
lv_obj_t *ra_figure_zoom_out_button(const ra_figure_t *f);
const char *ra_figure_message(const ra_figure_t *f);
lv_obj_t *ra_figure_message_label(const ra_figure_t *f);
int ra_figure_pan_pending(const ra_figure_t *f);       /* a drag move waits for the pan throttle */
const lv_image_dsc_t *ra_figure_dsc(const ra_figure_t *f);
int ra_figure_scroll_x(const ra_figure_t *f);
int ra_figure_scroll_y(const ra_figure_t *f);
int ra_figure_pinch_active(const ra_figure_t *f);
uint32_t ra_figure_apply_count(const ra_figure_t *f);   /* view updates (zoom/pan/swap) */
int ra_figure_display_w(const ra_figure_t *f);          /* zoomed figure size */
int ra_figure_display_h(const ra_figure_t *f);
int ra_figure_view_buffer(const ra_figure_t *f);        /* 1 once the view buffer is held */

#ifdef __cplusplus
}
#endif
#endif /* RA_FIGURE_H_INCLUDED */
