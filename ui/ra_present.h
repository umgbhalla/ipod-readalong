/* Reuse a translated rectangle on a synchronous XRGB8888 surface.
 * All coordinates are logical display pixels, including after rotation.
 * The owner supplies the trusted active buffer, or NULL for normal LVGL.
 * With a synchronous rotated port the trusted pointer can remain the
 * physical display buffer (LVGL display user data) across a rotation. */
#ifndef RA_PRESENT_H
#define RA_PRESENT_H
#include "lvgl.h"

lv_draw_buf_t *ra_present_buffer(lv_display_t *display, void *surface);

/* Copy within the surface. Overlap is allowed in either direction.
 * Only the intersection of the viewport and its translation is written.
 * The caller paints the exposed pixels. Returns false without writing
 * for empty, out-of-range or unsupported moves. */
bool ra_present_shift(lv_draw_buf_t *buf, lv_area_t viewport, int32_t dx, int32_t dy);

/* After drawing directly, send changed logical pixels through the port's
 * synchronous rotation callback. In portrait the surface is already live. */
void ra_present_publish(lv_display_t *display, const lv_area_t *area);

/* Move a top-left aligned, opaque or solid-backed LVGL column or panel.
 * Call only while idle or with at least 400 ms of queued playback.
 * Only use for a viewport free of fixed overlays. Redraw any stationary
 * decorations separately. False leaves the normal LVGL move to the caller.
 * Call ra_present_finish after lv_timer_handler, before composition. */
bool ra_present_move(lv_obj_t *obj, lv_area_t viewport, int32_t x, int32_t y, void *surface);
void ra_present_finish(void);
/* Why the last ra_present_move returned false (0 = it moved): 1 no
 * surface, 2 no trusted buffer or hidden, 3 diagonal, 4 a pending
 * invalidation over the viewport, 5 the shift refused the move. */
int ra_present_why(void);

/* Scroll-by-blit for an LVGL scrolling container (render lab, F12): call
 * from its LV_EVENT_SCROLL with dy, the on-screen move of its content
 * since the last scroll event. Copies the visible rows by dy and narrows
 * LVGL's whole-container invalidation to the exposed band; any other
 * invalidation is drawn as usual on top of the copy. The container must
 * be opaque behind its children, without scrollbar or anything stationary
 * drawn over it. Same lead rule as ra_present_move. False: nothing was
 * copied and LVGL redraws the container. */
bool ra_present_scrolled(lv_obj_t *obj, int32_t dy, void *surface);

/* While on, ra_present_buffer gives NULL: every move falls back to LVGL.
 * For a stationary overlay over everything (the ra_shot "Captured" pill). */
void ra_present_hold(int on);

/* Lifetime counts: moves by pixel copy (ra_present_move), list scrolls by
 * copy (ra_present_scrolled), and moves refused (LVGL redrew instead). */
typedef struct { uint32_t moves, scrolled, refused; } ra_present_stats_t;
const ra_present_stats_t *ra_present_stats(void);

/* Before deleting a display that saw ra_present_scrolled. */
void ra_present_forget(lv_display_t *display);

#endif
