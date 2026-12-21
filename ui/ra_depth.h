/*
 * ra_depth.h — placement of the const component assets (docs/ux/components.md
 * sections 2 and 7) for ui/ra_comp.c and the transition blit.
 *
 * Every pixel of depth comes from const A8 assets made at build time by
 * tools/make_depth_assets.py (ui/ra_depth_assets.c): corner quarters of the
 * 4x rounded-rect masks, hairline rings, lit rims, focus rings, shadow
 * 9-slices at Dark strength, edge profiles and fades. These helpers only
 * place them with lv_draw_image (recoloured) and plain fills. Nothing is
 * computed, allocated or animated; a helper runs only when LVGL redraws the
 * area it sits in for another reason (zero invalidations at idle).
 *
 * Forbidden (components.md rule 5): LVGL style shadows, bg_grad, dithering,
 * radius on a filled object, layer or object opacity, transforms.
 */
#ifndef RA_DEPTH_H_INCLUDED
#define RA_DEPTH_H_INCLUDED

#include "lvgl.h"
#include "ra_depth_assets.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 0 Light, 1 Dark: the shadow strength of the current theme (ra_theme_set
 * calls ra_depth_set_dark). */
int ra_depth_set(void);
void ra_depth_set_dark(int dark);

/* F6 Classic: a skin that may draw a body itself (the kinds below); it
 * returns 1 when it drew, 0 to let the component body draw. */
#define RA_DK_SEG_RAISED      0   /* segmented thumb, text button     */
#define RA_DK_SEG_ACCENT      1   /* filled accent control             */
#define RA_DK_SEG_ACCENT_DOWN 2   /* the same, pressed                 */
#define RA_DK_SEG_PRESS       3   /* a pressed segment / row (F6 sunk silver) */
#define RA_DK_FIG_ROW         4   /* figure row                        */
#define RA_DK_SHEET           9   /* an E3 sheet's ground (F6 pinstripe) */
#define RA_DK_WELL8          10   /* a sunk well, r8                    */
#define RA_DK_WELL12         11   /* a sunk well, r12                   */
#define RA_DEPTH_SKIN_LEDGE 100
typedef int (*ra_depth_skin_fn)(lv_layer_t *layer, const lv_area_t *area, int kind);
void ra_depth_set_skin(ra_depth_skin_fn fn);
/* The skin (NULL outside Classic) asked to draw kind: 1 when it drew. */
int ra_depth_skin(lv_layer_t *layer, const lv_area_t *area, int kind);

/* A shadow 9-slice (RA_DS_*) of a body at area, recoloured hex, at the
 * current theme's strength (Light: RA_DEPTH_LIGHT_SHADOW_OPA). */
void ra_depth_shadow(lv_layer_t *layer, const lv_area_t *body, int kind, uint32_t hex);
/* How far shadow kind reaches past its body (for LV_EVENT_REFR_EXT_DRAW_SIZE). */
int ra_depth_shadow_ext(int kind);
/* One A8 image at (x, y), recoloured hex at opa, clipped to clip (may be NULL). */
void ra_depth_a8(lv_layer_t *layer, const lv_image_dsc_t *img, int32_t x, int32_t y, uint32_t hex, lv_opa_t opa,
                 const lv_area_t *clip);
/* Plain fill, radius 0. */
void ra_depth_fill(lv_layer_t *layer, const lv_area_t *area, uint32_t hex, lv_opa_t opa);
/* The corner set for radius r (nearest at or below), or NULL for r < 2. */
const ra_corner_t *ra_depth_corner(int r);
const ra_focus_t *ra_depth_focus_ring(int r);

/* An edge profile (RA_DEPTH_* facing) for level 1 or 3 as the transition
 * blit and the raised header use it: A8, nearest the edge first, Light
 * already / 2.2. theme 0 Light, 1 Dark. */
const uint8_t *ra_depth_profile_lvl(int lvl, int facing, int theme, int *len);
/* Level 3 (a sheet or a page while it moves). */
const uint8_t *ra_depth_profile(int facing, int theme, int *len);

/* The page under a resting sheet is multiplied by this (x0.749): the same
 * value the blit's dim LUT reaches at full cover (RA_TR_DIM_MAX_OPA). */
#define RA_DEPTH_DIM_OPA 64

#ifdef __cplusplus
}
#endif
#endif
