/*
 * ra_skin.h — the Classic (2012) theme's textures on any ReadAlong screen (F6).
 *
 * Classic is a palette (ra_theme.c) plus pre-rendered strips
 * (ui/classic/ra_classic_assets.c, tools/make_classic_assets.py). The strips
 * are not tied to a layout: a body is skinned by the palette role of its
 * current background, read at draw time, so every screen built from the
 * palette gets them in either orientation, and a body whose role changes
 * (a row pressed, a segment selected) picks the matching strip by itself.
 *
 *   surface, square        silver two-tone gloss (bars, strip, headers)
 *   surface, rounded       raised button gloss (segments)
 *   accent_fill, rounded   glossy blue (selected or pressed segment)
 *   accent_down, rounded   sunk blue (pressed while selected)
 *   accent_fill/down, square  top-lit blue (a pressed row or bar button)
 *   RA_SKIN_SUNK, rounded  sunk silver (a pressed raised key; Classic only)
 *   line, 1 px, in a gloss bar  a darker bar edge
 *   paper of a panel marked ra_skin_grouped()  fine cream pinstripes
 * Labels over a gloss body are embossed: a 1 px light shadow under dark
 * text, a 1 px dark shadow over light text on blue.
 *
 * Cost: nothing at idle and nothing per frame. A hook runs only when LVGL
 * redraws its object for another reason; it reads two style values and
 * blits one const strip (tiled across) or draws the label text once more.
 * Hooks are attached once per object by ra_skin_tree() (no allocation after
 * that); in Light and Dark a hook returns at once.
 *
 * Portability: lvgl.h only, no libc, shared by the mock and the device.
 */
#ifndef RA_SKIN_H_INCLUDED
#define RA_SKIN_H_INCLUDED

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Attach the skin hooks to every skinnable body and every label over one
 * under root (idempotent). Does nothing unless the current theme is Classic,
 * so builders call it unconditionally at their end; ra_theme_recolor_tree()
 * calls it after a switch to Classic. Returns the hooks attached. */
/* The depth layer's skin in Classic (ra_depth_set_skin): raised, pressed and
 * selected segments and the figure row take the gloss strips (pressed: the
 * sunk silver), the state bar ledge the silver bar, an L3 sheet (drawer,
 * footnote) the pinstripe ground; cards, band, hint, pill and wells keep the
 * Light assets. 1 when it drew. */
int ra_skin_depth(lv_layer_t *layer, const lv_area_t *area, int kind);

/* The fill a Classic-only builder gives a raised button's pressed state
 * (Search keys): the skin draws the sunk silver strip over it. */
#define RA_SKIN_SUNK 0xCBD0D7
#define RA_SKIN_SHEET_R 12

/* Classic: a silver gloss band h px tall over the top of an L3 sheet (the
 * drawer's Library / Settings row), top corners r12, with its darker 1 px
 * edge as its last row. 0 outside Classic or without a strip of height h. */
int ra_skin_sheet_head(lv_layer_t *layer, const lv_area_t *sheet, int h);

int ra_skin_tree(lv_obj_t *root);

/* Mark a full-screen panel (Settings) as a grouped-list ground: in Classic
 * its paper fill gets the pinstripe tile. Hooks it at once (Classic only). */
void ra_skin_grouped(lv_obj_t *obj);

/* Test support: skinnable objects (bodies and labels over them) under root
 * that have no hook yet. 0 after ra_skin_tree() in Classic. */
int ra_skin_missing(lv_obj_t *root);

/* Draw counters (mock evidence): strips blitted, labels embossed, and bodies
 * that wanted a gloss strip of a height no asset was made for (drawn flat). */
typedef struct { unsigned bodies, embossed, rules, missing_h, last_missing_h, sheets; } ra_skin_stats_t;
const ra_skin_stats_t *ra_skin_stats(void);

#ifdef __cplusplus
}
#endif
#endif /* RA_SKIN_H_INCLUDED */
