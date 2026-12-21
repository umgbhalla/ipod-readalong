/* ra_depth.c — place the const depth assets, see ra_depth.h. */
#include "ra_depth.h"
#include "lvgl_private.h"   /* lv_layer_t clip area while one cell is drawn */

/* Light draws every A8 shadow recoloured umber at opa 115 (Dark x 0.45),
 * Dark black at 255 (depth-system 2). */
#define LIGHT_SHADOW_OPA 115

/* Set by ra_theme_set() (ui/ra_theme.c), so the transition tests can link
 * this file without the theme module. */
static int s_dark;

void ra_depth_set_dark(int dark) { s_dark = dark ? 1 : 0; }

static ra_depth_skin_fn s_skin;

void ra_depth_set_skin(ra_depth_skin_fn fn) { s_skin = fn; }

int ra_depth_set(void)
{
    return s_dark;
}

uint32_t ra_depth_tone(int tone)
{
    if(tone < 0 || tone >= RA_DT_COUNT) return 0;
    return ra_depth_tones[ra_depth_set()][tone];
}

static void shadow_style(lv_draw_image_dsc_t *d)
{
    int t = ra_depth_set();
    d->recolor = lv_color_hex(ra_depth_tones[t][RA_DT_SHADOW]);
    d->recolor_opa = LV_OPA_COVER;
    d->opa = t ? LV_OPA_COVER : LIGHT_SHADOW_OPA;
}

/* One cell: img placed at (x, y), tiled over [x, x + w) x [y, y + h) when
 * tile, clipped to the cell and to the layer's clip. */
static void cell(lv_layer_t *layer, const lv_image_dsc_t *img, int32_t x, int32_t y, int32_t w, int32_t h,
                 int tile, int a8)
{
    if(img == NULL || w <= 0 || h <= 0) return;
    lv_area_t area = { x, y, x + w - 1, y + h - 1 };
    lv_area_t clip;
    if(!lv_area_intersect(&clip, &area, &layer->_clip_area)) return;
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = img;
    if(a8) shadow_style(&d);
    d.tile = tile ? 1 : 0;
    d.image_area.x1 = x;
    d.image_area.y1 = y;
    d.image_area.x2 = x + (int32_t)img->header.w - 1;
    d.image_area.y2 = y + (int32_t)img->header.h - 1;
    if(tile) {
        /* LVGL draws the last tile whole up to the layer's clip, past the
         * cell: clip to the cell, else that tile lands on the next cell too
         * and a shadow there is drawn twice (a dark seam by a corner). */
        lv_area_t old = layer->_clip_area;
        layer->_clip_area = clip;
        lv_draw_image(layer, &d, &area);
        layer->_clip_area = old;
        return;
    }
    /* A corner cell larger than its slot (a body smaller than two corners):
     * draw it clipped to the slot. */
    lv_area_t old = layer->_clip_area;
    layer->_clip_area = clip;
    lv_draw_image(layer, &d, &d.image_area);
    layer->_clip_area = old;
}

static void nine(lv_layer_t *layer, const lv_area_t *body, const ra_depth9_t *n, int a8)
{
    lv_area_t a = *body;
    a.x1 -= n->el;
    a.y1 -= n->et;
    a.x2 += n->er;
    a.y2 += n->eb;
    int32_t W = lv_area_get_width(&a), H = lv_area_get_height(&a);
    int32_t cl = n->cl, cr = n->cr, ct = n->ct, cb = n->cb;
    if(cl + cr > W) { cl = W / 2; cr = W - cl; }
    if(ct + cb > H) { ct = H - cb > 0 ? H - cb : H; if(ct + cb > H) cb = H - ct; }
    int32_t xs[3] = { a.x1, a.x1 + cl, a.x2 + 1 - cr };
    int32_t ws[3] = { cl, W - cl - cr, cr };
    int32_t ys[3] = { a.y1, a.y1 + ct, a.y2 + 1 - cb };
    int32_t hs[3] = { ct, H - ct - cb, cb };
    for(int r = 0; r < 3; r++) {
        for(int c = 0; c < 3; c++) {
            const lv_image_dsc_t *img = n->p[r * 3 + c];
            if(img == NULL) continue;
            /* corner cells once, anchored at their outer edges; the rest tiled */
            if(c != 1 && r != 1) {
                /* corners anchor at their outer edge */
                int32_t x = c == 0 ? xs[c] : xs[c] + ws[c] - (int32_t)img->header.w;
                int32_t y = r == 0 ? ys[r] : ys[r] + hs[r] - (int32_t)img->header.h;
                lv_area_t slot = { xs[c], ys[r], xs[c] + ws[c] - 1, ys[r] + hs[r] - 1 };
                lv_area_t clip;
                if(ws[c] <= 0 || hs[r] <= 0 || !lv_area_intersect(&clip, &slot, &layer->_clip_area)) continue;
                lv_area_t old = layer->_clip_area;
                layer->_clip_area = clip;
                cell(layer, img, x, y, (int32_t)img->header.w, (int32_t)img->header.h, 0, a8);
                layer->_clip_area = old;
                continue;
            }
            cell(layer, img, xs[c], ys[r], ws[c], hs[r], 1, a8);
        }
    }
}

void ra_depth_body(lv_layer_t *layer, const lv_area_t *area, int kind)
{
    if(layer == NULL || area == NULL || kind < 0 || kind >= RA_DK_COUNT) return;
    if(s_skin != NULL && s_skin(layer, area, kind)) return;
    nine(layer, area, &ra_depth_bodies[ra_depth_set()][kind], 0);
}

void ra_depth_shadow(lv_layer_t *layer, const lv_area_t *body, int kind)
{
    if(layer == NULL || body == NULL || kind < 0 || kind >= RA_DS_COUNT) return;
    nine(layer, body, &ra_depth_shadows[kind], 1);
}

int ra_depth_shadow_ext(int kind)
{
    if(kind < 0 || kind >= RA_DS_COUNT) return 0;
    const ra_depth9_t *n = &ra_depth_shadows[kind];
    int e = n->el;
    if(n->et > e) e = n->et;
    if(n->er > e) e = n->er;
    if(n->eb > e) e = n->eb;
    return e;
}

void ra_depth_edge(lv_layer_t *layer, const lv_area_t *area, int edge)
{
    if(layer == NULL || area == NULL || edge < 0 || edge >= RA_DE_COUNT) return;
    cell(layer, ra_depth_edges[edge], area->x1, area->y1, lv_area_get_width(area), lv_area_get_height(area), 1, 1);
}

void ra_depth_fill(lv_layer_t *layer, const lv_area_t *area, uint32_t hex, int radius)
{
    if(layer == NULL || area == NULL) return;
    lv_draw_fill_dsc_t f;
    lv_draw_fill_dsc_init(&f);
    f.color = lv_color_hex(hex);
    f.opa = LV_OPA_COVER;
    f.radius = radius;
    lv_draw_fill(layer, &f, area);
}

void ra_depth_ledge(lv_layer_t *layer, const lv_area_t *area, int facing)
{
    if(layer == NULL || area == NULL) return;
    /* skinned: the skin's own face replaces the flat face and its lit line */
    int skinned = s_skin != NULL && s_skin(layer, area, RA_DEPTH_SKIN_LEDGE + facing);
    if(!skinned) ra_depth_fill(layer, area, ra_depth_tone(RA_DT_L1), 0);
    const lv_image_dsc_t *e;
    lv_area_t s = *area;
    if(facing == RA_DEPTH_UP) {
        lv_area_t hi = { area->x1, area->y1, area->x2, area->y1 };
        if(!skinned) ra_depth_fill(layer, &hi, ra_depth_tone(RA_DT_L1_HI), 0);
        e = ra_depth_edges[RA_DE_L1_UP];
        s.y2 = area->y1 - 1;
        s.y1 = area->y1 - (int32_t)e->header.h;
        ra_depth_edge(layer, &s, RA_DE_L1_UP);
    }
    else if(facing == RA_DEPTH_LEFT) {
        lv_area_t hi = { area->x1, area->y1, area->x1, area->y2 };
        if(!skinned) ra_depth_fill(layer, &hi, ra_depth_tone(RA_DT_L1_HI), 0);
        e = ra_depth_edges[RA_DE_L1_LEFT];
        s.x2 = area->x1 - 1;
        s.x1 = area->x1 - (int32_t)e->header.w;
        ra_depth_edge(layer, &s, RA_DE_L1_LEFT);
    }
    else {
        e = ra_depth_edges[RA_DE_L1_DOWN];
        s.y1 = area->y2 + 1;
        s.y2 = area->y2 + (int32_t)e->header.h;
        ra_depth_edge(layer, &s, RA_DE_L1_DOWN);
    }
}

void ra_depth_well(lv_layer_t *layer, const lv_area_t *area, int radius)
{
    ra_depth_body(layer, area, radius >= 12 ? RA_DK_WELL12 : RA_DK_WELL8);
}

const uint8_t *ra_depth_profile(int facing, int theme, int *len)
{
    if(facing < 0 || facing > 3) facing = RA_DEPTH_UP;
    const ra_depth_prof_t *p = &ra_depth_profiles[theme ? 1 : 0][facing];
    if(len) *len = p->len;
    return p->a;
}
