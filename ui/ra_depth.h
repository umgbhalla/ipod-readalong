/*
 * ra_depth.h — the depth system on the device (docs/ux/depth-system.md).
 *
 * One light (top-left), five levels: L0 page, L1 ledge (state bar, scrolled
 * header), L2 raised (segments, figure row, current card, covers), L3 sheet
 * (the drawer, a page while it moves), L4 float (band, hint cards, pill),
 * and L-1 sunk (a pressed control, a selected segment).
 *
 * Every pixel of depth comes from const assets made at build time by
 * tools/make_depth_assets.py (ui/ra_depth_assets.c): A8 shadows recoloured
 * per theme, RGB565 / RGB565A8 body 9-slices with their gradient, border,
 * highlight, inner wall and anti-aliased corners baked in. These helpers only
 * place them with lv_draw_image (tiled middles) and plain fills. Nothing is
 * computed, allocated or animated; a helper runs only when LVGL redraws the
 * area it sits in for another reason (S1: zero invalidations at idle).
 *
 * Forbidden here (8.3): LVGL style shadows, bg_grad, dithering, layer or
 * object opacity on a depth object, transforms on a depth asset.
 */
#ifndef RA_DEPTH_H_INCLUDED
#define RA_DEPTH_H_INCLUDED

#include "lvgl.h"
#include "ra_depth_assets.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 0 Light, 1 Dark: the asset set for the current ra_theme() (ra_theme_set
 * calls ra_depth_set_dark). */
int ra_depth_set(void);
void ra_depth_set_dark(int dark);

/* F6 Classic: a skin that may draw a body (RA_DK_*) or an L1 ledge
 * (RA_DEPTH_SKIN_LEDGE + facing) itself; it returns 1 when it drew, 0 to
 * leave the Light asset. Set by ra_theme_set() (NULL outside Classic), so
 * this module still links without the theme or skin modules. */
#define RA_DEPTH_SKIN_LEDGE 100
typedef int (*ra_depth_skin_fn)(lv_layer_t *layer, const lv_area_t *area, int kind);
void ra_depth_set_skin(ra_depth_skin_fn fn);

/* A body (RA_DK_*) filling area exactly, current theme. */
void ra_depth_body(lv_layer_t *layer, const lv_area_t *area, int kind);
/* The shadow (RA_DS_*) of a body at area (drawn outside it, before it). */
void ra_depth_shadow(lv_layer_t *layer, const lv_area_t *body, int kind);
/* How far shadow kind reaches past its body (for LV_EVENT_REFR_EXT_DRAW_SIZE). */
int ra_depth_shadow_ext(int kind);
/* A straight-edge A8 strip (RA_DE_*) tiled over area, in the shadow colour. */
void ra_depth_edge(lv_layer_t *layer, const lv_area_t *area, int edge);
/* L1 ledge: flat l1, the 1 px l1_hi line on the edge facing the page, and the
 * 6 px contact shadow on the page side (outside area). facing RA_DEPTH_UP
 * (bottom state bar, page above) or RA_DEPTH_DOWN (scrolled header, no
 * highlight: its lit edge is the screen edge). */
void ra_depth_ledge(lv_layer_t *layer, const lv_area_t *area, int facing);
/* Plain fill (565-exact tones from ra_depth_tone or palette roles). */
void ra_depth_fill(lv_layer_t *layer, const lv_area_t *area, uint32_t hex, int radius);
/* A depth tone (RA_DT_*) of the current theme, 0xRRGGBB. */
uint32_t ra_depth_tone(int tone);
/* A press well (L-1), radius 8 (rows) or 12 (44 px icon targets). */
void ra_depth_well(lv_layer_t *layer, const lv_area_t *area, int radius);

/* The L3 edge profile for a sheet whose visible edge faces facing
 * (RA_DEPTH_*), as the transition blit uses it: A8, nearest the edge first,
 * Light already x 0.45. theme 0 Light, 1 Dark. */
const uint8_t *ra_depth_profile(int facing, int theme, int *len);

/* The page under a resting sheet is multiplied by this (x0.749, 6.3): the
 * same value the blit's dim LUT reaches at full cover (RA_TR_DIM_MAX_OPA). */
#define RA_DEPTH_DIM_OPA 64

#ifdef __cplusplus
}
#endif
#endif
