/*
 * ra_comp.h — the ReadAlong component system (docs/ux/components.md).
 *
 * Every screen is composed only from these components (rule 1): a screen
 * file names a role, an elevation, a radius token and a type token, never a
 * hex, a pixel radius or a font file. Each component is an lv_obj with
 * bg_opa 0, no LVGL radius, border or shadow, and its own
 * LV_EVENT_DRAW_MAIN_BEGIN painter that places the const assets of
 * ui/ra_depth_assets.c (anti-aliased corner masks, rings, rims, shadow
 * 9-slices, fades) recoloured to the current theme and accent, plus plain
 * rectangle fills. Nothing square is ever painted behind a rounded corner
 * (rule 3); nothing is computed per frame and nothing is allocated after a
 * screen is built (rule 5).
 *
 * States come from the object's LVGL state: PRESSED (and the 80 ms
 * hold-over RA_W_STATE_HELD) sinks the body one level and moves its content
 * 1 px down; CHECKED is "selected"; DISABLED draws content ink_faint;
 * LV_STATE_FOCUS_KEY draws the 2 px accent focus ring (hardware keys only).
 *
 * Theme and accent: every painter reads its roles at draw time, so a switch
 * is one restyle pass (ra_theme_recolor_tree for the labels and icons, then
 * one invalidation); nothing is rebuilt or laid out again.
 *
 * Portability: shared by the macOS mock and the freestanding NanoApps build.
 * Only lvgl.h + stdint.h, no libc.
 */
#ifndef RA_COMP_H_INCLUDED
#define RA_COMP_H_INCLUDED

#include "lvgl.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_icons.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- tokens (components.md 1) ------------------------------------------ */
typedef enum {
    RA_C_PAPER, RA_C_RAISED, RA_C_SHEET, RA_C_FLOAT, RA_C_WELL, RA_C_LINE, RA_C_LINE_STRONG,
    RA_C_INK, RA_C_INK_BODY, RA_C_INK_SOFT, RA_C_INK_FAINT, RA_C_ACCENT, RA_C_ACCENT_FILL,
    RA_C_ACCENT_DOWN, RA_C_ON_ACCENT, RA_C_MARK_TINT, RA_C_MARK_INK, RA_C_MARK_BAR, RA_C_WARN,
    RA_C_SHADOW, RA_C_SCRIM, RA_C__N
} ra_color_t;
typedef enum { RA_E0, RA_E1, RA_E2, RA_E3, RA_E4, RA_E_SUNK } ra_elev_t;
typedef enum { RA_R_0 = 0, RA_R_XS = 2, RA_R_S = 4, RA_R_M = 8, RA_R_TRACK = 10, RA_R_L = 12,
               RA_R_XL = 16, RA_R_PILL = 20 } ra_radius_t;
typedef enum { RA_T_BOOK, RA_T_TITLE, RA_T_ROW, RA_T_ROW_SB, RA_T_UI, RA_T_UI_SB,
               RA_T_CAPTION, RA_T_OVERLINE } ra_type_t;
typedef enum { RA_S_REST, RA_S_PRESSED, RA_S_SELECTED, RA_S_DISABLED, RA_S_FOCUS } ra_cstate_t;
#define RA_SP(n) ((n) * 4)          /* spacing: 4 px grid */

/* corners of a body */
#define RA_CORNER_TL  1
#define RA_CORNER_TR  2
#define RA_CORNER_BL  4
#define RA_CORNER_BR  8
#define RA_CORNERS_ALL 15

uint32_t ra_comp_hex(ra_color_t role);          /* current theme + accent, 565-exact */
lv_color_t ra_comp_color(ra_color_t role);
const lv_font_t *ra_comp_font(ra_type_t t);     /* t_book follows the Settings font */
/* Elevation used by a pressed body: E2 -> sunk, E4 -> E1, E1 -> sunk. */
ra_elev_t ra_comp_sink(ra_elev_t e);

/* ---- painters (used by every component, and by screens' own draw events
 *      only through the components below) --------------------------------- */
/* The one body painter: shadow 9-slice, AA corner cells recoloured fill,
 * flat edges and centre, hairline edge ring and (Dark) lit rim. A sunk body
 * (RA_E_SUNK) is a well: fill well, an inner top wall, no shadow. */
void ra_comp_draw_body(lv_layer_t *l, const lv_area_t *a, ra_elev_t e, int radius, ra_color_t fill,
                       uint8_t corners);
/* A filled disc / rounded rect of one role (no shadow, no edge), at opa. */
void ra_comp_draw_round(lv_layer_t *l, const lv_area_t *a, int radius, uint32_t hex, lv_opa_t opa);
/* The 1 px ring of a rounded rect in hex at opa (outlined disc, chips). */
void ra_comp_draw_ring(lv_layer_t *l, const lv_area_t *a, int radius, uint32_t hex, lv_opa_t opa);
void ra_comp_draw_focus(lv_layer_t *l, const lv_area_t *a, int radius);
/* Progress bar h 4: track well, fill accent up to permille, r_xs. */
void ra_comp_draw_progress(lv_layer_t *l, const lv_area_t *a, int permille);
/* Paper fade over [a]: alpha 255 at the top edge (top = 1) or the bottom. */
void ra_comp_draw_fade(lv_layer_t *l, const lv_area_t *a, int top);
/* How far a body of this elevation / radius / corners reaches past itself. */
int ra_comp_reach(ra_elev_t e, int radius, uint8_t corners, int h);

/* ---- objects ------------------------------------------------------------ */
/* Flags of ra_comp_body. */
#define RA_B_PRESS   0x01   /* sinks while pressed (ra_comp_sink), content 1 px down */
#define RA_B_ROW     0x02   /* E0 row: pressed = well inset 4 px horizontally, r_m */
#define RA_B_SELECT  0x04   /* CHECKED draws the body; unchecked draws nothing (segment thumb) */
#define RA_B_NOEDGE  0x08   /* no hairline ring */
/* A body of its own (bg_opa 0, own painter, ext draw size = its reach).
 * Clickable when RA_B_PRESS or RA_B_ROW. */
lv_obj_t *ra_comp_body(lv_obj_t *parent, int x, int y, int w, int h, ra_elev_t e, int radius,
                       ra_color_t fill, uint8_t corners, int flags);
/* Change a body's elevation / fill at run time (one invalidation when it changes). */
/* The body painter on an existing object (states from its own flags). */
void ra_comp_paint(lv_obj_t *o, ra_elev_t e, int radius, ra_color_t fill_role, uint8_t corners, int flags);
void ra_comp_body_set(lv_obj_t *body, ra_elev_t e, ra_color_t fill);

/* Plain transparent container (layout only, never painted). */
lv_obj_t *ra_comp_box(lv_obj_t *parent, int x, int y, int w, int h);
/* Text in a type token and colour role. */
lv_obj_t *ra_comp_label(lv_obj_t *parent, int x, int y, int w, int h, const char *text, ra_type_t t,
                        ra_color_t role, lv_label_long_mode_t mode, lv_text_align_t align);
/* An A8 icon recoloured role. */
lv_obj_t *ra_comp_icon(lv_obj_t *parent, int x, int y, int icon, int px, ra_color_t role);
/* Overline (t_overline caps, tracking +0.8 = 1 px) for section headers and
 * the drawer's "CHAPTER 3 OF 12"; text is shown as given (pass caps). */
lv_obj_t *ra_comp_overline(lv_obj_t *parent, int x, int y, int w, const char *caps);

/* Surface / Page (3.1): a full paper object (E0, never rounded). */
lv_obj_t *ra_comp_page(lv_obj_t *parent, int x, int y, int w, int h);

/* Header (3.10): title t_title at x margin, baseline 36; meta t_ui ink_soft
 * right-aligned, baseline 35. 52 tall. out_title / out_meta may be NULL. */
#define RA_COMP_HEADER_H 52
lv_obj_t *ra_comp_header(lv_obj_t *parent, int w, int margin, const char *title, const char *meta,
                         lv_obj_t **out_title, lv_obj_t **out_meta);
/* E1 down-edge profile under the header while its list is scrolled (one
 * invalidation on a change). */
void ra_comp_header_raise(lv_obj_t *header, int raised);

/* Section header (3.8): overline ink_soft at x, baseline 12 below y. */
lv_obj_t *ra_comp_section(lv_obj_t *parent, int x, int y, const char *caps);

/* List row (3.7): a pressable E0 row. Lead: number (t_ui ink_faint, x 20)
 * when icon < 0 and number > 0, else the icon (20 px on paper, 24 in a sheet)
 * ink_soft. Title t_row ink at x 44 / 56, one line "…". Trail: text t_ui
 * ink_soft right-aligned at w - 20, or a chevron 16 ink_faint at w - 36. */
typedef struct {
    int number;           /* > 0: shown as the lead */
    int icon;             /* RA_ICON_* or -1 */
    int icon_px;          /* 20 or 24 */
    const char *title;
    const char *trail;    /* NULL: none */
    int chevron;          /* 1: chevron as the trail */
} ra_row_t;
typedef struct { lv_obj_t *row, *lead, *title, *trail; } ra_row_parts_t;
lv_obj_t *ra_comp_row(lv_obj_t *parent, int x, int y, int w, int h, const ra_row_t *r, ra_row_parts_t *out);

/* Segmented control (3.6): heading on its own line, the track full width
 * under it, n equal segments; the selected one (CHECKED) is the raised
 * thumb with t_ui_sb ink. Group pitch RA_COMP_SEG_PITCH. segs[] receives
 * each segment's button (CLICKED is the caller's). swatch: n accent hexes
 * shown as 12 px discs before the labels (Settings > Accent), or NULL. */
#define RA_COMP_SEG_PITCH 76
#define RA_COMP_SEG_TRACK_Y 24
#define RA_COMP_SEG_TRACK_H 36
lv_obj_t *ra_comp_segmented(lv_obj_t *parent, int x, int y, int w, int heading_x, const char *heading,
                            const char *const *labels, int n, const uint32_t *swatch, lv_obj_t **segs,
                            lv_obj_t **out_heading);
/* Select segment seg (CHECKED, label SemiBold ink) and unselect the others of
 * its control; 1 when something changed. */
int ra_comp_is_segment(const lv_obj_t *o);
int ra_comp_seg_select(lv_obj_t *seg, int on);

/* Card (3.2): E2 r_l body, pressable (sinks to a well), content children. */
lv_obj_t *ra_comp_card(lv_obj_t *parent, int x, int y, int w, int h);
/* Progress bar object (h 4) at permille; set changes it with one invalidation. */
lv_obj_t *ra_comp_progress(lv_obj_t *parent, int x, int y, int w);
void ra_comp_progress_set(lv_obj_t *bar, int permille);
/* The current-item ribbon (3 px mark_bar, r 1.5) of a chapter card. */
lv_obj_t *ra_comp_ribbon(lv_obj_t *parent, int x, int y, int h);

/* Sheet (3.3): E3 r_xl, top corners round (RA_SHEET_BOTTOM) or the leading
 * corners (RA_SHEET_RIGHT), sheet fill, grabber. */
#define RA_SHEET_BOTTOM 0
#define RA_SHEET_RIGHT  1
lv_obj_t *ra_comp_sheet(lv_obj_t *parent, int x, int y, int w, int h, int from);

/* Button (3.5). Primary icon button: disc 40 accent_fill, glyph 16 on_accent
 * (hit 48). Quiet: 44 x 44, no body, glyph 24 ink_soft, well when pressed. */
#define RA_BTN_PRIMARY 0
#define RA_BTN_QUIET   1
lv_obj_t *ra_comp_icon_button(lv_obj_t *parent, int x, int y, int icon, int kind, lv_obj_t **out_icon);
lv_obj_t *ra_comp_text_button(lv_obj_t *parent, int x, int y, int w, const char *label, lv_obj_t **out_label);

/* Pill (3.4): floating status, E4, h 40, r 20, width hugs the content,
 * bottom-centre of parent_w at y. */
#define RA_PILL_PLAYING  0
#define RA_PILL_PAUSED   1
#define RA_PILL_BROWSING 2
#define RA_PILL_NO_AUDIO 3
#define RA_PILL_H 40
typedef struct {
    int kind;             /* RA_PILL_* */
    const char *pct;      /* "41%" (not for browsing) */
    const char *left;     /* "12 min left" or NULL */
} ra_pill_state_t;
lv_obj_t *ra_comp_pill(lv_obj_t *parent, int parent_w, int y);
/* Returns the number of objects it changed (0: nothing to redraw). */
int ra_comp_pill_set(lv_obj_t *pill, const ra_pill_state_t *s);
int ra_comp_pill_kind(const lv_obj_t *pill);

/* Toast / band (3.9): E4 r_l float, 20 px icon (warn / accent) at x+12,
 * line 1 t_ui_sb ink, line 2 t_ui ink_soft; h 48 (one line) or 64. */
#define RA_TOAST_INFO 0
#define RA_TOAST_WARN 1
typedef struct { lv_obj_t *body, *icon, *l1, *l2; } ra_toast_parts_t;
lv_obj_t *ra_comp_toast(lv_obj_t *parent, int x, int y, int w, int h, ra_toast_parts_t *out);
void ra_comp_toast_set(ra_toast_parts_t *t, int kind, const char *l1, const char *l2);

/* Scrim (3.11): the dim under a sheet over parent (scrim role at scrim_opa). */
lv_obj_t *ra_comp_scrim(lv_obj_t *parent, int x, int y, int w, int h);

/* Edge overlay (feedback 4 and 8, rule 7): over a scrolling viewport, the
 * top 'top' px and the bottom 'bottom' px are a stationary strip in which the
 * content fades into the paper and is progressively blurred towards the
 * edge (radius 0 at the inner end, growing toward the screen edge), below a
 * solid paper band of top_solid / bottom_solid px at the very edge. The
 * fade is a pre-rendered alpha ramp (always); the blur is a separable box
 * blur in integer XRGB math over only the strip, run only when LVGL redraws
 * the strip (scroll frames, highlight changes), never at idle. The strip is
 * always redrawn whole (a display invalidation hook widens any area that
 * touches it). ra_comp_edges_set_blur(o, 0) keeps the gradient only. */
lv_obj_t *ra_comp_edges(lv_obj_t *parent, int x, int y, int w, int h, int top, int top_solid, int bottom,
                        int bottom_solid);
void ra_comp_edges_set_blur(lv_obj_t *edges, int on);
/* Re-place an edges object (a rotation): rect and strip heights. */
void ra_comp_edges_place(lv_obj_t *edges, int x, int y, int w, int h, int top, int top_solid, int bottom,
                         int bottom_solid);
/* Last blur cost (us, 0 if none ran) and the number of blur passes. */
typedef struct { uint32_t last_us, max_us, passes, px; } ra_comp_blur_stats_t;
const ra_comp_blur_stats_t *ra_comp_blur_stats(void);
void ra_comp_set_clock_us(uint32_t (*clock_us)(void));
/* The strip areas (screen coords) of an edges object; 0 when hidden. */
int ra_comp_edges_strips(lv_obj_t *edges, lv_area_t *top, lv_area_t *bottom);

/* Scroll thumb: a thin rounded overlay at the right edge of a viewport that
 * appears while its content scrolls and fades out after 1 s. set() places
 * it for pos of max over a content of content_h in a view of view_h. */
lv_obj_t *ra_comp_scroll_thumb(lv_obj_t *parent, int x, int y, int view_h);
void ra_comp_scroll_thumb_set(lv_obj_t *thumb, int32_t pos, int32_t max, int32_t content_h);
/* Re-place the thumb's lane (a rotation); hidden until the next set(). */
void ra_comp_scroll_thumb_place(lv_obj_t *thumb, int x, int y, int view_h);
int ra_comp_scroll_thumb_opa(const lv_obj_t *thumb);

/* Restyle once after a theme / accent switch: recolour the labels and icons
 * of root (ra_theme_recolor_tree) and invalidate it. Returns the writes. */
int ra_comp_restyle(lv_obj_t *root, const ra_palette_t *from);

/* Tests: the pressed look of a pressable control as it is drawn: the area
 * and radius of its pressed body or well, and its elevation (RA_E_SUNK: a
 * well; RA_E0: a flat patch or disc, no shadow). 0: no pressed body known
 * (the caller checks it only generically). */
int ra_comp_pressed_shape(lv_obj_t *o, lv_area_t *area, int *radius, ra_elev_t *elev);
/* A control that draws its own pressed body (not through ra_comp_body)
 * answers this event (param: ra_comp_shape_t *) with that body, so the
 * shape tests see it too. */
typedef struct { lv_area_t area; int radius; ra_elev_t elev; int ok; } ra_comp_shape_t;
uint32_t ra_comp_shape_event(void);

/* Rule 1 check for the selftest: objects under root (outside ra_comp's own)
 * that set a radius, border, shadow or a non-transparent bg on a rounded
 * body. Returns their count; first receives the first one. */
int ra_comp_style_violations(lv_obj_t *root, lv_obj_t **first);

#ifdef __cplusplus
}
#endif
#endif
