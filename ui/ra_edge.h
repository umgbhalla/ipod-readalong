/*
 * ra_edge.h — F7 hardware-key echo: the "edge press" dent beside the
 * physical keys on the LEFT edge of the nano 7 (docs/ux/edge-press).
 *
 * A press pushes the glass edge in next to the key (the dent, 14 x 96, up
 * to 12 px deep, in accent_fill, the slate of the tile), a 20 x 32 tile in accent_fill
 * with a 16 px icon in on_accent (play, pause, next_sentence, prev_sentence,
 * unavailable) sits in the dent for RA_EDGE_TILE_MS, then the edge springs
 * back. While narration is paused a static 6 x 40 accent notch marks
 * where the Play/Pause key is (polish spec 12). It has no icon and is
 * narrower than a fingertip so it never reads as an on-screen play button
 * (it sits in the left page margin, whose tap turns the page).
 *
 * Budget (north star: the iPod never chokes):
 *   - the curve is precomputed into A8 frames once at create; a step
 *     only switches the image source (no per-frame math, no allocation);
 *   - at most RA_EDGE_MAX_STEPS redraw steps per press, each of one
 *     RA_EDGE_REGION_W x RA_EDGE_REGION_H region (plus the tile on the two
 *     steps that show / hide it);
 *   - no timer runs and nothing is invalidated while idle;
 *   - Key echo "Less", or a low audio lead, replaces the animation with a
 *     static 3 px tick (accent_fill) and the tile (2 steps).
 *
 * Portability: shared by the macOS mock and the freestanding NanoApps build.
 * Only lvgl.h + stdint.h, no libc.
 */
#ifndef RA_EDGE_H_INCLUDED
#define RA_EDGE_H_INCLUDED

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Physical keys, top to bottom. */
#define RA_EDGE_KEY_VOLUP   0
#define RA_EDGE_KEY_PLAY    1
#define RA_EDGE_KEY_VOLDOWN 2
#define RA_EDGE_KEYS        3

/* Key centres in display y. THE one place these numbers live: equal thirds
 * of the button zone (docs/ux-research.md 1.1), not measured yet. Device
 * calibration (D8) overrides them per iPod through settings.cfg:
 *   key_y_volup=40  key_y_play=115  key_y_voldown=189
 * (ra_settings_parse in ra_theme.c; a line is written only when it differs
 * from these defaults). */
#define RA_EDGE_Y_VOLUP     40
#define RA_EDGE_Y_PLAY      115
#define RA_EDGE_Y_VOLDOWN   189
#define RA_EDGE_Y_MIN       0
#define RA_EDGE_Y_MAX       431

/* Region and budgets. */
#define RA_EDGE_REGION_W    14
#define RA_EDGE_REGION_H    96
#define RA_EDGE_MAX_STEPS   6
#define RA_EDGE_TILE_MS     600
#define RA_EDGE_TICK_W      3
#define RA_EDGE_TILE_W      20     /* visible width from the screen edge; 32 tall */
#define RA_EDGE_TAB_W       6      /* paused notch 6 x 40 in accent (>= 3:1 on paper), no icon */
#define RA_EDGE_TAB_H       40

/* Presets from docs/ux/edge-press/presets.json, scaled for 240 px. */
typedef struct {
    uint8_t depth, span, flat;
    uint16_t attack_ms, release_ms;
} ra_edge_preset_t;
/* Polish spec 12: one curve, 12 px deep at hold over 96 px, 32 px flat
 * (= tile height); timings 88 / 145 ms (Play), 75 / 130 ms (volume). */
const ra_edge_preset_t *ra_edge_preset(int key);

/* Glyph shown in the tile. */
#define RA_EDGE_GLYPH_NONE  0
#define RA_EDGE_GLYPH_PLAY  1   /* play icon: narration starts */
#define RA_EDGE_GLYPH_PAUSE 2   /* pause icon: narration pauses */
#define RA_EDGE_GLYPH_NEXT  3   /* next_sentence icon */
#define RA_EDGE_GLYPH_PREV  4   /* prev_sentence icon: previous sentence / restart */
#define RA_EDGE_GLYPH_NA    5   /* unavailable icon: claimed but unavailable */
/* UTF-8 text of a glyph (ra_font_ui covers all of them, via the Inter fallback for Vibes). */
/* Icon (RA_ICON_*) shown in the tile for a glyph, -1 for NONE; the text form
 * is the icon's name ("play", "next_sentence", ...) for traces and tests. */
int ra_edge_glyph_icon(int glyph);
const char *ra_edge_glyph_text(int glyph);

/* Press flags. */
#define RA_EDGE_STATIC      1   /* no animation: static tick + tile */

typedef struct ra_edge ra_edge_t;

/* Build the hidden widgets under parent (the reader root). key_y may be NULL
 * for the defaults. Colours: dent and tick ra_theme()->bezel (= ink); tile
 * ->accent_fill with a 16 px icon in ->on_accent; paused notch ->accent. */
ra_edge_t *ra_edge_create(lv_obj_t *parent, const int key_y[RA_EDGE_KEYS]);
void ra_edge_destroy(ra_edge_t *e);

/* Move the keys (calibration). Values outside RA_EDGE_Y_MIN..MAX fall back
 * to the defaults. The curve frames depend on the preset only, so this just
 * moves widgets. Returns 1 when something moved. */
int ra_edge_set_key_y(ra_edge_t *e, const int key_y[RA_EDGE_KEYS]);
int ra_edge_key_y(const ra_edge_t *e, int key);

/* One recognised press (the click event): the whole contact -> hold ->
 * release sequence, with the tile when glyph != NONE. A press during a
 * running sequence restarts it. */
void ra_edge_press(ra_edge_t *e, int key, int glyph, int flags);

/* Raw key edges (platform hb_key_edges, behind RA_EDGE_RAW_KEYS): down runs
 * the attack and holds, up runs the release. While raw edges arrive, a later
 * ra_edge_press() only adds the tile. */
void ra_edge_key_down(ra_edge_t *e, int key, int flags);
void ra_edge_key_up(ra_edge_t *e, int key);

/* Static paused tab beside Play/Pause. Returns 1 if it changed (one LVGL
 * write), 0 if already in that state. */
int ra_edge_set_tab(ra_edge_t *e, int on);
int ra_edge_tab_visible(const ra_edge_t *e);

/* Recolour after a theme switch (style writes only when the palette moved).
 * Returns the number of style writes. */
int ra_edge_apply_theme(ra_edge_t *e);

/* Keep the dent and tile above a panel that just moved to the front
 * (Settings/Contents opening). A no-op when already on top; the reorder
 * invalidates the whole parent, so the UI calls it only while a panel
 * opens (a full-screen change anyway), never per press. */
void ra_edge_to_front(ra_edge_t *e);

/* Introspection (selftest, traces). */
typedef struct {
    uint32_t presses;          /* sequences started */
    uint32_t steps_total;      /* redraw steps ever made */
    uint32_t px_total;         /* pixels invalidated by those steps */
    uint8_t  steps_last;       /* steps of the last (or running) sequence */
    uint8_t  steps_max;        /* most steps any sequence took */
    uint16_t region_w_max;     /* widest dent region ever invalidated */
    uint16_t region_h_max;     /* tallest dent region ever invalidated */
    uint32_t px_last;          /* pixels invalidated by the last sequence */
    int      active_key;       /* key of the running sequence, -1 idle */
    int      step;             /* next step index of the running sequence */
    int      level;            /* frame shown: -1 none, 0..3 curve, 4 tick */
    int      glyph;            /* tile glyph shown, NONE when hidden */
    int      statics;          /* static (no-motion) sequences */
} ra_edge_stats_t;
void ra_edge_stats(const ra_edge_t *e, ra_edge_stats_t *out);
/* 1 while a sequence runs (its timer is the only edge work). */
int ra_edge_busy(const ra_edge_t *e);
/* Depth of the precomputed full-depth curve at row offset dy from the key
 * centre, in 1/256 px (tests). */
int ra_edge_curve_q8(const ra_edge_t *e, int key, int dy);
lv_obj_t *ra_edge_tile(const ra_edge_t *e);
lv_obj_t *ra_edge_tab(const ra_edge_t *e);
lv_obj_t *ra_edge_dent(const ra_edge_t *e, int key);

#ifdef __cplusplus
}
#endif
#endif /* RA_EDGE_H_INCLUDED */
