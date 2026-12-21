/*
 * ra_orient.h — F13 orientation choice (docs/ux/landscape-spec.md 9.1, 9.2).
 *
 * Pure logic, no LVGL and no platform calls: the host feeds the platform's
 * debounced orientation (hb_orientation(): 0 portrait, 90 or 270 landscape,
 * already voted over 200 ms) each UI frame and commits the layout this
 * returns. Rules on top of the platform's debounce:
 *   - Settings Orientation: Auto follows the device; Portrait and Landscape
 *     lock the layout and the sensor is never read (ra_orient_wants_sensor);
 *   - only HB_LANDSCAPE_RIGHT (270, Home on the left) votes landscape; 90
 *     and 180 are "no vote" (the layout stays);
 *   - a change commits only after it has held RA_ORIENT_SETTLE_MS (the
 *     platform's 200 ms plus this settle makes the spec's 500 ms), and not
 *     within RA_ORIENT_LOCKOUT_MS of the previous commit;
 *   - never mid-gesture: while busy the pending layout waits; the device
 *     turning back before it commits cancels it.
 */
#ifndef RA_ORIENT_H_INCLUDED
#define RA_ORIENT_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Settings Orientation (settings.cfg orientation=portrait|landscape; Auto is
 * the default and is not written). */
#define RA_ORIENT_AUTO       0
#define RA_ORIENT_PORTRAIT   1
#define RA_ORIENT_LANDSCAPE  2

/* Layouts. */
#define RA_LAYOUT_PORTRAIT   0
#define RA_LAYOUT_LANDSCAPE  1

#define RA_ORIENT_LAND_ANGLE 270   /* HB_LANDSCAPE_RIGHT: Home to the left (spec 1) */
#define RA_ORIENT_SETTLE_MS  300
#define RA_ORIENT_LOCKOUT_MS 1000

typedef struct {
    int setting;        /* RA_ORIENT_* */
    int layout;         /* committed RA_LAYOUT_* */
    int pending;        /* layout the device asks for, -1 none */
    uint32_t since;     /* when pending was first seen */
    uint32_t last;      /* last commit */
    int committed;      /* at least one commit after init */
    uint32_t commits, deferred, cancelled;
} ra_orient_t;

/* Layout a platform angle votes for, or -1 for no vote. */
int ra_orient_vote(int angle);
/* Start: the saved setting and one launch sample (-1 when none or the
 * sensor is unused). A lock wins; Auto takes a clear vote, else portrait. */
void ra_orient_init(ra_orient_t *o, int setting, int launch_angle);
/* 1 when the host should read the sensor (Auto). */
int ra_orient_wants_sensor(const ra_orient_t *o);
/* Once per UI frame: angle = the platform orientation (ignored unless Auto),
 * busy = a finger is down or something is moving (spec 9.2). Returns the
 * layout to commit now, or -1. The host then relays out and calls
 * ra_orient_committed. */
int ra_orient_poll(ra_orient_t *o, int angle, uint32_t now_ms, int busy);
void ra_orient_committed(ra_orient_t *o, int layout, uint32_t now_ms);
/* The Settings choice changed. Returns the layout to commit at once (a lock
 * that differs from the current layout), or -1. Auto returns -1: the next
 * polls decide. */
int ra_orient_set_setting(ra_orient_t *o, int setting, int angle);
/* Pure parse/format of the settings.cfg value. */
int ra_orient_parse(const char *value, int len);
const char *ra_orient_name(int setting);   /* "auto" | "portrait" | "landscape" */

#ifdef __cplusplus
}
#endif
#endif
