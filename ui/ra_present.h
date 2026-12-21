/* Reuse a translated rectangle on a synchronous XRGB8888 surface.
 * All coordinates are logical display pixels, including after rotation.
 * The owner supplies the trusted active buffer, or NULL for normal LVGL. */
#ifndef RA_PRESENT_H
#define RA_PRESENT_H
#include "lvgl.h"

lv_draw_buf_t *ra_present_buffer(lv_display_t *display, void *surface);

/* Copy within the surface. Overlap is allowed in either direction.
 * Only the intersection of the viewport and its translation is written.
 * The caller paints the exposed pixels. Returns false without writing
 * for empty, out-of-range or unsupported moves. */
bool ra_present_shift(lv_draw_buf_t *buf, lv_area_t viewport, int32_t dx, int32_t dy);

/* Move a top-left aligned, opaque or solid-backed LVGL column or panel.
 * Only use for a viewport free of fixed overlays. Redraw any stationary
 * decorations separately. False leaves the normal LVGL move to the caller.
 * Call ra_present_finish after lv_timer_handler, before composition. */
bool ra_present_move(lv_obj_t *obj, lv_area_t viewport, int32_t x, int32_t y, void *surface);
void ra_present_finish(void);

#endif
