/*
 * ra_rotate.h — F13 landscape owned by the app, on any SDK.
 *
 * Why: the device build links the NanoApps SDK that has no
 * hb_display_set_rotation (build_nanoapp.sh, nfzerox), so the reader never
 * turned on the nano; the A2 SDK that has it reserves a 414,720-byte .bss
 * canvas, which puts the app span over the device launch gate (2 MiB
 * largest block - 256 KiB). This module turns the LVGL display itself:
 *
 *   portrait   LVGL draws DIRECT into the panel (the resident's 240 x 432
 *              XRGB8888 framebuffer, the display's user data); the flush
 *              only sets opaque alpha, as hb_lv_surface does.
 *   landscape  one 432 x 240 logical canvas from the host allocator (the OS
 *              heap on the device), taken at the turn and released on the
 *              way back; LVGL draws DIRECT into it, the flush copies each
 *              dirty rectangle onto the panel rotated, and LVGL maps touches
 *              (lv_display_rotate_point) with the same transform.
 *
 * Angles follow hb_sdk.h: 0 portrait, 270 (HB_LANDSCAPE_RIGHT) Home on the
 * left, 90 (HB_LANDSCAPE_LEFT) top of the device on the left. Logical
 * (x, y) at 270 is panel (y, 431 - x); at 90 it is panel (239 - y, x).
 * No panel register, OS rotation setting or stock screen is touched, so
 * nothing outside the app can refuse it; the only failure is memory, and
 * then the display stays as it was and the result says so.
 *
 * Portability: lvgl.h only; the host gives the allocator.
 */
#ifndef RA_ROTATE_H
#define RA_ROTATE_H
#include "lvgl.h"
#include <stdint.h>

#define RA_ROTATE_W          240
#define RA_ROTATE_H_PX       432
#define RA_ROTATE_CANVAS     ((uint32_t)RA_ROTATE_W * RA_ROTATE_H_PX * 4u)   /* 414,720 */
#define RA_ROTATE_ALIGN      64u
#define RA_ROTATE_MARGIN     (128u * 1024u)  /* left in the largest block after the canvas */

/* ra_rotate_set results (RAORIENT apply codes) */
#define RA_ROTATE_OK         1   /* the display shows the angle            */
#define RA_ROTATE_NOMEM      2   /* no canvas: the heap is short           */
#define RA_ROTATE_BAD        3   /* not attached, or not 0 / 90 / 270      */

typedef struct {
    void *(*alloc)(uint32_t bytes);
    void (*release)(void *p);
    uint32_t (*largest)(void);    /* optional: largest free block          */
    int (*reclaim)(uint32_t bytes); /* optional: free caches, 1 if it did  */
    uint32_t (*now_us)(void);     /* optional: flush timing                */
} ra_rotate_env_t;

typedef struct {
    int angle;                /* shown now                                  */
    int attached;
    uint32_t turns;           /* successful changes                         */
    uint32_t refused;         /* NOMEM results                              */
    uint32_t flushes, flush_px, flush_us, flush_us_max;   /* landscape copies */
    int last_result;          /* RA_ROTATE_*, 0 none yet                    */
} ra_rotate_stats_t;

/* Take over the display's flush: panel is its framebuffer (w x h must be
 * 240 x 432, XRGB8888, rows of 240), already the DIRECT buffer. */
int ra_rotate_attach(lv_display_t *display, uint32_t *panel, const ra_rotate_env_t *env);
/* 0, 90 or 270. Returns RA_ROTATE_*; on anything but OK nothing changed. */
int ra_rotate_set(int angle);
int ra_rotate_angle(void);
/* Back to portrait and the canvas released (unload, Home). */
void ra_rotate_release(void);
/* Release and forget the display (before deleting it). */
void ra_rotate_detach(void);
void ra_rotate_stats(ra_rotate_stats_t *out);
/* The logical 432 x 240 canvas LVGL draws into while turned, else NULL. */
uint32_t *ra_rotate_canvas(void);
/* The LVGL rotation that maps touches for an angle (270 -> ROTATION_90). */
lv_display_rotation_t ra_rotate_lv(int angle);
/* Copy logical canvas rect (x1..x2, y1..y2 inclusive, 432 x 240 rows of 432)
 * onto the 240 x 432 panel turned by angle (90 or 270), alpha set opaque.
 * Walks panel rows in order so the slow framebuffer writes stream. */
void ra_rotate_copy(uint32_t *panel, const uint32_t *canvas, int x1, int y1, int x2, int y2, int angle);

#endif
