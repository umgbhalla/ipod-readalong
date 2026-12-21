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

/* The sensor vote, in the app so it works on any SDK (the device SDK has
 * hb_accel_read_raw but no hb_orientation). The A2 thresholds: raw words
 * are 1/65536 g; a dominant axis above 0.4 g with 0.15 g separation, held
 * 200 ms of consecutive samples (a gap over 150 ms restarts it), changes
 * the angle; |Y| is 0. Flat, diagonal or out-of-range (over 1.25 g on an
 * axis) samples keep the last angle.
 *
 * The X sign is the opposite of A2's (A2: -X 90). The OS sample is the
 * reaction to gravity in screen axes (x right, y toward Home, z out of the
 * glass): tiltball's device-tested roll is ball += -a (NanoApps ecf8b58
 * fixed y on a nano that way, x was already so), the nano's SDRAM snapshot
 * reads y -0.66 g, z +0.81 g held up, and "screen up reads +1 g z". Home on
 * the left puts the right edge down, so x reads about -1 g: that is 270.
 * Device captures 0010 / 0011 read x > 0 below 0.6 g, so this is only the
 * start value: ra_orient_learn finds the true sign on the device. */
#define RA_ORIENT_NEG_X_ANGLE 270
typedef struct {
    int angle;              /* 0, 90, 270 */
    int candidate;
    int changed;            /* set on a change, cleared by the caller */
    uint32_t since_us, last_us;
    int32_t raw[3];         /* last sample */
    uint32_t samples;
    int home_x;             /* sign of x with Home on the left: -1, 1, or 0 not
                             * learned (then RA_ORIENT_NEG_X_ANGLE's) */
    int learn;              /* sign seen now, since / last for its hold */
    uint32_t learn_since_us, learn_last_us;
} ra_orient_sense_t;
/* The sign, learned. While Settings holds Landscape the picture is upright
 * only with Home on the left, so the person holds it that way: a steady
 * |x| of 0.6 g or more (0.15 g over |y|) for RA_ORIENT_LEARN_MS is the true
 * Home-left sign, whatever the sensor's mounting. The host feeds samples
 * while ra_orient_learning(), saves home_x in settings.cfg (home_x=1|-1)
 * when ra_orient_learn returns 1, and Auto votes with it. A sign already
 * learned turns over only after RA_ORIENT_RELEARN_MS. */
#define RA_ORIENT_LEARN_MS   1000
#define RA_ORIENT_RELEARN_MS 5000
int ra_orient_learning(const ra_orient_t *o, int shown_layout);
int ra_orient_learn(ra_orient_sense_t *s, const int32_t raw[3], uint32_t now_us);
int ra_orient_sense(ra_orient_sense_t *s, const int32_t raw[3], uint32_t now_us);
int ra_orient_mg(int32_t raw);             /* 1/65536 g -> milli-g */

/* RAORIENT trace line (docs/device-debugging.md):
 *   a = event << 24 | setting << 20 | layout << 16 | value
 *   b = x milli-g << 16 | y milli-g (int16 each; 0x80008000 no sample)
 * Events and their value:
 *   1 launch   the sensor's angle at launch (0xffff none: not Auto)
 *   2 setting  the new Settings choice (RA_ORIENT_*)
 *   3 vote     the sensor's angle changed (0, 90, 270)
 *   4 apply    angle | result << 12 (RA_ROTATE_*: 1 ok, 2 no memory, 3 bad)
 *   5 sample   z milli-g; every 2 s while Auto reads the sensor
 *   6 commit   the controller's committed layout (RA_LAYOUT_*)
 *   7 home     the learned Home-left sign of x (1, 0xffff for -1) */
#define RA_ORIENT_EV_LAUNCH  1
#define RA_ORIENT_EV_SETTING 2
#define RA_ORIENT_EV_VOTE    3
#define RA_ORIENT_EV_APPLY   4
#define RA_ORIENT_EV_SAMPLE  5
#define RA_ORIENT_EV_COMMIT  6
#define RA_ORIENT_EV_HOME    7
#define RA_ORIENT_SAMPLE_MS  2000u
uint32_t ra_orient_trace_a(int event, int setting, int layout, int value);
uint32_t ra_orient_trace_b(const int32_t *raw);   /* NULL: no sample */

#ifdef __cplusplus
}
#endif
#endif
