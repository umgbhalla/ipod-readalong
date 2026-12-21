/*
 * ra_widgets.h — shared chrome components for every ReadAlong screen
 * (docs/ux/polish-spec.md sections 4-6 and 14).
 *
 *   top bar      0..240 x 0..44, surface, 1 px line rule at y 43
 *   back button  hitbox 0..80 x 0..44: back icon (accent) at 8..28, label from x 30
 *   icon button  hitbox 44 x 44 (or any size), one icon centred
 *   screen title Inter SemiBold 20, ink, centred on the screen in 64..176 (every screen)
 *   segment      44 tall, surface + 1 px line_strong border, radius 6;
 *                selected (LV_STATE_CHECKED) = accent_fill, on_accent content
 *
 * Pressed and selected looks are LVGL state styles (RA_W_STATE_DOWN /
 * RA_W_STATE_HELD, the delayed press look, and LV_STATE_CHECKED): one
 * invalidation of the control on press and release, no animation.
 * ra_w_follow_state() mirrors the control's PRESSED/DOWN/HELD/CHECKED
 * state onto its icon and label children (style props such as
 * image_recolor are not inherited), from LV_EVENT_STATE_CHANGED, so every
 * path that changes the state (press, release, press lost, lv_indev_reset)
 * keeps the content in step.
 *
 * Fonts: every control, bar, strip, list second line and time is Inter 14
 * (RA_W_FONT_UI); list row first lines are Inter 16 (RA_W_FONT_ROW). Only the
 * book text and the three screen titles follow the Settings Font choice.
 *
 * Portability: shared by the macOS mock and the freestanding NanoApps build.
 * Only lvgl.h + stdint.h, no libc.
 */
#ifndef RA_WIDGETS_H_INCLUDED
#define RA_WIDGETS_H_INCLUDED

#include "lvgl.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_icons.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_W_FONT_UI   (&ra_font_ui14)
#define RA_W_FONT_ROW  (ra_font_row())   /* Inter 16, never restyled by the Font setting */

#define RA_W_BAR_H     44
#define RA_W_BACK_W    80
#define RA_W_TITLE_R   224     /* legacy: panel titles used to end here */
#define RA_W_TITLE_X   64      /* screen titles: centred on the screen in 64..176 */
#define RA_W_TITLE_W   112     /* (clears "Back" ink, ends x 63, and the gear / Fit at 196) */
#define RA_W_FONT_TITLE (&ra_font_head20)
#define RA_W_SEG_H     44
#define RA_W_SEG_R     6

/* UI thread only. The optional host callback may yield to the audio
 * task but must not enter LVGL or change reader state. */
void ra_w_set_yield(void (*callback)(void));
void ra_w_yield(void);

/* Section 13 for a control that has no press tracker of its own (the
 * Library gear, the figure viewer's buttons): a press that travelled
 * RA_W_TAP_SLOP px or more at any point (out and back too) or was held
 * RA_W_HOLD_MS is not a tap. ra_w_tap_track() follows the control's own
 * PRESSED/PRESSING; its CLICKED handler asks ra_w_tap_ok() first (a click
 * sent without a pointer, as the tests do, is a tap). Same values as
 * RA_UI_TAP_SLOP and RA_UI_LONG_PRESS_MS. */
#define RA_W_TAP_SLOP  10
#define RA_W_HOLD_MS   600
typedef struct {
    lv_point_t p0;
    uint32_t t0;
    uint8_t down, moved;
} ra_w_tap_t;
void ra_w_tap_track(lv_obj_t *btn, ra_w_tap_t *t);
int ra_w_tap_ok(ra_w_tap_t *t);

/* A scrolling list that never goes past its ends: LVGL 9's non-elastic
 * drag clamps only one direction, and the scroll back from an overshoot is
 * an lv_anim (rule 1). Each LV_EVENT_SCROLL that lands outside the content
 * is put back at the end at once, without animation. */
void ra_w_no_overscroll(lv_obj_t *list);

/* Plain coloured container (not clickable, not scrollable). */
lv_obj_t *ra_w_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg, lv_opa_t opa);
/* Plain label with explicit geometry. */
lv_obj_t *ra_w_label(lv_obj_t *parent, int x, int y, int w, int h, const char *text,
                     const lv_font_t *font, uint32_t color, lv_label_long_mode_t mode,
                     lv_text_align_t align);
/* An A8 icon (ra_icons.h) drawn as an lv_image recoloured to color. Not
 * clickable. pressed_color is used while the parent control is pressed or
 * selected (pass the same colour for "no change"). */
lv_obj_t *ra_w_icon(lv_obj_t *parent, int x, int y, int icon, int px, uint32_t color);
/* Change the icon source only when it differs (returns 1 on a real write). */
int ra_w_icon_set(lv_obj_t *img, int icon, int px);

/* A transparent full-hitbox control (lv_button without theme styles). */
lv_obj_t *ra_w_button(lv_obj_t *parent, int x, int y, int w, int h);
/* Press feedback (depth-system.md 5): a well inset 4 px, content 1 px down,
 * cleared when the press becomes a drag. pressed_bg is ignored (kept for
 * callers).
 *
 * Delayed press (UIScrollView delaysContentTouches): LVGL's PRESSED is the
 * finger being down, not the look. The look is RA_W_STATE_DOWN, set only
 * once the finger has stayed within RA_W_STILL_PX of where it went down
 * for RA_W_PRESS_DELAY_MS (checked on each PRESSING read, no timer); a press
 * that becomes a drag (RA_W_DRAG_SLOP) before then never draws it, so a
 * scroll that starts on a row or button shows no pressed flash. A quick tap
 * (released before the delay, still) shows the look at the release, in
 * RA_W_STATE_HELD for RA_W_HOLD_OVER_MS (also after a longer press). Every
 * pressed visual (well, sink, content 1 px down) keys on DOWN | HELD. */
#define RA_W_STATE_HELD     LV_STATE_USER_1
#define RA_W_STATE_DOWN     LV_STATE_USER_2
#define RA_W_HOLD_OVER_MS   80
#define RA_W_DRAG_SLOP      10
#define RA_W_PRESS_DELAY_MS 120
#define RA_W_STILL_PX       6
/* Drop a hold-over now (before a snapshot). */
void ra_w_clear_held(void);
/* 1 while o shows its pressed look (DOWN or HELD). */
int ra_w_sunk(const lv_obj_t *o);
/* The delay rule for a press tracked elsewhere (the reader's sentence
 * tint): 1 once a press that went down at t0 and travelled at most moved
 * px may show its pressed look. */
int ra_w_press_settled(uint32_t t0, int moved);
/* Per-press outcomes (tests and the RAPRESS trace). A "flash" is a press
 * whose look was drawn and that then became a drag: what a scroll start
 * must never show. */
typedef struct {
    uint32_t presses;      /* tracked presses that ended */
    uint32_t taps;         /* released still */
    uint32_t taps_quick;   /* of those, released before the look showed (look shown by HELD) */
    uint32_t drags;        /* became a drag / scroll */
    uint32_t flashes;      /* drags whose look had been drawn */
    uint32_t lost;         /* ended otherwise (indev reset, hidden, deleted) */
    uint32_t shown;        /* looks drawn while the finger was down */
} ra_w_press_stats_t;
const ra_w_press_stats_t *ra_w_press_stats(void);
void ra_w_press_stats_reset(void);
/* Optional trace sink: one "RAPRESS" per tracked press,
 * a = outcome (1 tap, 2 drag, 3 lost) | shown << 8 | travel px << 16,
 * b = ms to the look (0xffff never) | press ms << 16. */
void ra_w_set_trace(void (*trace)(const char *tag, uint32_t a, uint32_t b));
/* Tests: o has this press tracking (any pressable control); its pressed
 * well (ra_w_pressable) as drawn: area and radius, 0 when it has none. */
int ra_w_press_tracked(lv_obj_t *o);
int ra_w_well_shape(lv_obj_t *o, lv_area_t *area, int *radius);

/* A depth body drawn by the object itself (RA_DS_*, 0xff none):
 * at rest body + shadow, pressed down, selected checked / checked_down. */
typedef struct { uint8_t elev, radius, fill, flags; } ra_w_depth_t;   /* ra_comp_paint's arguments */
void ra_w_depth(lv_obj_t *o, const ra_w_depth_t *d);
extern const ra_w_depth_t ra_w_depth_segment, ra_w_depth_fig_row, ra_w_depth_card;

void ra_w_pressable(lv_obj_t *btn, uint32_t pressed_bg);
/* Press tracking only (sink state, 80 ms hold-over, drag cancel): the
 * component draws its own pressed look (ra_comp.c). */
void ra_w_press_events(lv_obj_t *btn);
void ra_w_follow_state(lv_obj_t *btn);
/* Child colours: normal, and while the control is pressed or checked. */
void ra_w_text_states(lv_obj_t *label, uint32_t normal, uint32_t active);
void ra_w_icon_states(lv_obj_t *img, uint32_t normal, uint32_t active);

/* Top bar 0..240 x 0..44 (surface, rule at y 43). */
lv_obj_t *ra_w_top_bar(lv_obj_t *parent);
/* Back button on a top bar: back icon + label ("Library", "Back"). */
lv_obj_t *ra_w_back_button(lv_obj_t *bar, const char *text, lv_obj_t **out_label);
/* Icon button (hitbox x, y, w, h; icon centred). */
lv_obj_t *ra_w_icon_button(lv_obj_t *parent, int x, int y, int w, int h, int icon, int px,
                           uint32_t color, lv_obj_t **out_icon);
/* Panel title, right-aligned to x 224 on a top bar (title font, ink). */
lv_obj_t *ra_w_panel_title(lv_obj_t *bar, const char *text);
/* Fit text into max_lines lines of width px (broken where an LVGL WRAP
 * label would break them); when it does not fit, the last line is cut at a
 * word and ends in a real ellipsis "…" (never ASCII "..."). Returns 1 when
 * it cut. Use with a CLIP or WRAP label. */
int ra_w_fit_text(char *out, int cap, const char *text, const lv_font_t *font, int width, int max_lines);

/* Segment (Settings): text and/or icon, see header. */
lv_obj_t *ra_w_segment(lv_obj_t *parent, int x, int y, int w, const char *text,
                       const lv_font_t *font, int icon, lv_obj_t **out_label, lv_obj_t **out_icon);
/* Set the CHECKED state of a control and its children when it changes.
 * Returns 1 on a real change. */
int ra_w_set_checked(lv_obj_t *btn, int on);

/* A 1 px decorative rule. */
lv_obj_t *ra_w_rule(lv_obj_t *parent, int x, int y, int w);

/* Text width in px of one line in font (for slot checks). */
int ra_w_text_w(const char *text, const lv_font_t *font);

#ifdef __cplusplus
}
#endif
#endif
