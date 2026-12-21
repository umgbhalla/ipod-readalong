/* Reuse a translated rectangle on a synchronous XRGB8888 surface.
 * All coordinates are logical display pixels, including after rotation.
 * The owner supplies the trusted active buffer, or NULL for normal LVGL.
 * With a synchronous rotated port the trusted pointer can remain the
 * physical display buffer (LVGL display user data) across a rotation. */
#ifndef RA_PRESENT_H
#define RA_PRESENT_H
#include "lvgl.h"

lv_draw_buf_t *ra_present_buffer(lv_display_t *display, void *surface);

/* Finish queued LVGL fills before a direct pass reads those pixels. */
bool ra_present_flush_layer(lv_layer_t *layer);

/* Match LVGL's masked XRGB8888 fill (weights sum to 255). */
static inline uint32_t ra_present_mix(uint32_t fg, uint32_t bg, unsigned alpha)
{
    if(!alpha) return bg;
    if(alpha >= LV_OPA_MAX) return fg;
    uint32_t inv = 255 - alpha;
    uint32_t rb = ((fg & 0xff00ff) * alpha + (bg & 0xff00ff) * inv) >> 8;
    uint32_t g = ((fg & 0x00ff00) * alpha + (bg & 0x00ff00) * inv) >> 8;
    return (rb & 0xff00ff) | (g & 0x00ff00);
}

/* Copy n aligned pixels, including overlapping rows. */
void ra_present_copy(uint32_t *out, const uint32_t *in, int n);

/* Copy within the surface. Overlap is allowed in either direction.
 * Only the intersection of the viewport and its translation is written.
 * The caller paints the exposed pixels. Returns false without writing
 * for empty, out-of-range or unsupported moves. */
bool ra_present_shift(lv_draw_buf_t *buf, lv_area_t viewport, int32_t dx, int32_t dy);

/* After drawing directly, send changed logical pixels through the port's
 * synchronous rotation callback. In portrait the surface is already live. */
void ra_present_publish(lv_display_t *display, const lv_area_t *area);

/* Write a sparse overlay to a rotated physical panel at logical (x,y):
 * base[x * dx + y * dy]. A NULL base keeps the normal publish path. */
typedef struct { uint32_t *base; int32_t dx, dy; } ra_panel_map_t;
ra_panel_map_t ra_present_panel(lv_display_t *d, void *surface);

/* Move a top-left aligned, opaque or solid-backed LVGL column or panel.
 * Call only while idle or with at least 400 ms of queued playback.
 * Mark any overlapping stationary decorations with ra_present_fixed.
 * Queued damage is applied after the move. False leaves the normal LVGL move to the caller.
 * Call ra_present_finish after lv_timer_handler, before composition. */
bool ra_present_move(lv_obj_t *obj, lv_area_t viewport, int32_t x, int32_t y, void *surface);
void ra_present_finish(void);
/* Screen bounds of an annotation carried by the column. NULL means
 * invisible. Redraw the old and latest bounds after this frame's copy. */
void ra_present_overlay(lv_obj_t *column, const lv_area_t *old, const lv_area_t *next);
/* Before a shift, mark the part of a fixed overlay (including its shadow)
 * in the moving viewport. The copy and the overlay will both be repaired. */
void ra_present_fixed(lv_obj_t *overlay, const lv_area_t *view);

/* Scroll-by-blit for an LVGL scrolling container (render lab, F12): call
 * from its LV_EVENT_SCROLL with dy, the on-screen move of its content
 * since the last scroll event. Copies the visible rows by dy and narrows
 * LVGL's whole-container invalidation to the exposed band; any other
 * invalidation is drawn as usual on top of the copy. The container must
 * be opaque behind its children, without scrollbar or anything stationary
 * drawn over it. Same lead rule as ra_present_move. False: nothing was
 * copied and LVGL redraws the container. */
bool ra_present_scrolled(lv_obj_t *obj, int32_t dy, void *surface);

/* As above with fixed strips excluded from the movable part of the list. */
bool ra_present_scrolled_area(lv_obj_t *obj, int32_t dy, void *surface, const lv_area_t *inner);

/* While on, ra_present_buffer gives NULL: every move falls back to LVGL.
 * For a stationary overlay over everything (the ra_shot "Captured" pill). */
void ra_present_hold(int on);

/* Lifetime counts: moves by pixel copy (ra_present_move), list scrolls by
 * copy (ra_present_scrolled), and moves refused (LVGL redrew instead). */
typedef struct { uint32_t moves, scrolled, refused; } ra_present_stats_t;
const ra_present_stats_t *ra_present_stats(void);

/* Before deleting a display that used the presenter. */
void ra_present_forget(lv_display_t *display);

#endif
