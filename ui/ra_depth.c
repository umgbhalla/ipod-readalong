/* ra_depth.c — place the const component assets, see ra_depth.h. */
#include "ra_depth.h"
#include "ra_present.h"
#include "lvgl_private.h"   /* lv_layer_t clip area while one cell is drawn */

/* Set by ra_theme_set() (ui/ra_theme.c), so the transition tests can link
 * this file without the theme module. */
static int s_dark;

void ra_depth_set_dark(int dark) { s_dark = dark ? 1 : 0; }
int ra_depth_set(void) { return s_dark; }

/* Blend our raw A8 cells directly in the single synchronous surface.
 * A shadow edge can repeat a narrow tile dozens of times. Avoid the
 * decode and dispatch for each repeat. Snapshots keep LVGL's renderer. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3")))
#endif
static bool mask_direct(lv_layer_t *l, const lv_image_dsc_t *img, int ox, int oy,
                        lv_area_t clip, uint32_t hex, lv_opa_t opa)
{
    lv_display_t *d = lv_refr_get_disp_refreshing();
    lv_draw_buf_t *b = l->draw_buf;
    int w = img->header.w, h = img->header.h;
    if(!d || !b || !b->data || (uintptr_t)b->data % 4 || b->header.stride % 4 ||
       !w || !h || img->header.cf != LV_COLOR_FORMAT_A8 || img->header.flags ||
       !img->data || img->header.stride < w || img->data_size < (uint32_t)h * img->header.stride ||
       b != lv_display_get_buf_active(d) || b->header.cf != LV_COLOR_FORMAT_XRGB8888 ||
       lv_display_get_render_mode(d) != LV_DISPLAY_RENDER_MODE_DIRECT ||
       !lv_area_intersect(&clip, &clip, &l->buf_area) || ox > clip.x1 || oy > clip.y1 ||
       !ra_present_flush_layer(l)) return false;
    int x0 = (clip.x1 - ox) % w, iy = (clip.y1 - oy) % h;
    for(int y = clip.y1; y <= clip.y2; y++) {
        uint32_t *dst = (uint32_t *)b->data + (y - l->buf_area.y1) * (b->header.stride / 4)
                        + (clip.x1 - l->buf_area.x1);
        const uint8_t *src = img->data + iy * img->header.stride;
        int ix = x0;
        for(int x = 0; x <= clip.x2 - clip.x1; x++) {
            unsigned alpha = opa >= LV_OPA_MAX ? src[ix] : LV_OPA_MIX2(opa, src[ix]);
            if(alpha) dst[x] = 0xff000000u | ra_present_mix(hex, dst[x], alpha);
            if(++ix == w) ix = 0;
        }
        if(++iy == h) iy = 0;
    }
    return true;
}

void ra_depth_a8(lv_layer_t *layer, const lv_image_dsc_t *img, int32_t x, int32_t y, uint32_t hex, lv_opa_t opa,
                 const lv_area_t *clip)
{
    if(layer == NULL || img == NULL || opa <= LV_OPA_MIN) return;
    lv_area_t a = { x, y, x + (int32_t)img->header.w - 1, y + (int32_t)img->header.h - 1 };
    lv_area_t c;
    if(!lv_area_intersect(&c, &a, &layer->_clip_area)) return;
    if(clip && !lv_area_intersect(&c, &c, clip)) return;
    if(mask_direct(layer, img, x, y, c, hex, opa)) return;
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = img;
    d.recolor = lv_color_hex(hex);
    d.recolor_opa = LV_OPA_COVER;
    d.opa = opa;
    d.image_area = a;
    lv_area_t old = layer->_clip_area;
    layer->_clip_area = c;
    lv_draw_image(layer, &d, &a);
    layer->_clip_area = old;
}

/* One tiled cell over [x, x + w) x [y, y + h), the tiles laid from the
 * origin (ox, oy) (the image's top-left corner, at or before the cell). */
static void tile(lv_layer_t *layer, const lv_image_dsc_t *img, int32_t x, int32_t y, int32_t w, int32_t h,
                 int32_t ox, int32_t oy, uint32_t hex, lv_opa_t opa)
{
    if(img == NULL || w <= 0 || h <= 0) return;
    lv_area_t area = { x, y, x + w - 1, y + h - 1 };
    lv_area_t clip;
    if(!lv_area_intersect(&clip, &area, &layer->_clip_area)) return;
    if(mask_direct(layer, img, ox, oy, clip, hex, opa)) return;
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = img;
    d.recolor = lv_color_hex(hex);
    d.recolor_opa = LV_OPA_COVER;
    d.opa = opa;
    d.tile = 1;
    d.image_area.x1 = ox;
    d.image_area.y1 = oy;
    d.image_area.x2 = ox + (int32_t)img->header.w - 1;
    d.image_area.y2 = oy + (int32_t)img->header.h - 1;
    /* LVGL draws the last tile whole up to the layer's clip, past the
     * cell: clip to the cell, else that tile lands on the next cell too
     * and a shadow there is drawn twice (a dark seam by a corner). */
    lv_area_t old = layer->_clip_area;
    layer->_clip_area = clip;
    lv_draw_image(layer, &d, &area);
    layer->_clip_area = old;
}

void ra_depth_shadow(lv_layer_t *layer, const lv_area_t *body, int kind, uint32_t hex)
{
    if(layer == NULL || body == NULL || kind < 0 || kind >= RA_DS_COUNT) return;
    const ra_depth9_t *n = &ra_depth_shadows[kind];
    lv_opa_t opa = s_dark ? LV_OPA_COVER : RA_DEPTH_LIGHT_SHADOW_OPA;
    lv_area_t a = *body;
    a.x1 -= n->el;
    a.y1 -= n->et;
    a.x2 += n->er;
    a.y2 += n->eb;
    int32_t W = lv_area_get_width(&a), H = lv_area_get_height(&a);
    int32_t cl = n->cl, cr = n->cr, ct = n->ct, cb = n->cb;
    if(cl + cr > W) { cl = W / 2; cr = W - cl; }
    if(ct + cb > H) { ct = H / 2; cb = H - ct; }
    int32_t xs[3] = { a.x1, a.x1 + cl, a.x2 + 1 - cr };
    int32_t ws[3] = { cl, W - cl - cr, cr };
    int32_t ys[3] = { a.y1, a.y1 + ct, a.y2 + 1 - cb };
    int32_t hs[3] = { ct, H - ct - cb, cb };
    for(int r = 0; r < 3; r++) {
        for(int c = 0; c < 3; c++) {
            const lv_image_dsc_t *img = n->p[r * 3 + c];
            if(img == NULL || ws[c] <= 0 || hs[r] <= 0) continue;
            if(c != 1 && r != 1) {
                /* corners once, anchored at their outer edges, clipped to the slot */
                int32_t x = c == 0 ? xs[c] : xs[c] + ws[c] - (int32_t)img->header.w;
                int32_t y = r == 0 ? ys[r] : ys[r] + hs[r] - (int32_t)img->header.h;
                lv_area_t slot = { xs[c], ys[r], xs[c] + ws[c] - 1, ys[r] + hs[r] - 1 };
                ra_depth_a8(layer, img, x, y, hex, opa, &slot);
                continue;
            }
            /* An edge cell runs along its edge. Its image is cut for a body
             * as tall (wide) as two corners; a smaller body shrinks the
             * cell, and the cut keeps the image's outer side: the falloff
             * of the bottom (right) edge sits at the slot's bottom (right),
             * never the dark rows meant to lie under the body. Anchored at
             * the slot's top those rows showed below a short pill as a
             * flat grey box (RC6: the empty shadow box under a toast). */
            int32_t ox = c == 2 ? xs[c] + ws[c] - (int32_t)img->header.w : xs[c];
            int32_t oy = r == 2 ? ys[r] + hs[r] - (int32_t)img->header.h : ys[r];
            tile(layer, img, xs[c], ys[r], ws[c], hs[r], ox, oy, hex, opa);
        }
    }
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

void ra_depth_fill(lv_layer_t *layer, const lv_area_t *area, uint32_t hex, lv_opa_t opa)
{
    if(layer == NULL || area == NULL || opa <= LV_OPA_MIN) return;
    if(area->x2 < area->x1 || area->y2 < area->y1) return;
    lv_draw_fill_dsc_t f;
    lv_draw_fill_dsc_init(&f);
    f.color = lv_color_hex(hex);
    f.opa = opa;
    f.radius = 0;
    lv_draw_fill(layer, &f, area);
}

const ra_corner_t *ra_depth_corner(int r)
{
    const ra_corner_t *best = NULL;
    for(int i = 0; i < RA_CORNER_COUNT; i++) {
        if(ra_depth_corners[i].r <= r) best = &ra_depth_corners[i];
    }
    return best;
}

const ra_focus_t *ra_depth_focus_ring(int r)
{
    const ra_focus_t *best = &ra_depth_focus[0];
    for(int i = 0; i < RA_FOCUS_COUNT; i++) {
        if(ra_depth_focus[i].r <= r) best = &ra_depth_focus[i];
    }
    return best;
}

const uint8_t *ra_depth_profile_lvl(int lvl, int facing, int theme, int *len)
{
    if(facing < 0 || facing > 3) facing = RA_DEPTH_UP;
    const ra_depth_prof_t *p = &ra_depth_profiles[theme ? 1 : 0][(lvl >= 3 ? 4 : 0) + facing];
    if(len) *len = p->len;
    return p->a;
}

const uint8_t *ra_depth_profile(int facing, int theme, int *len)
{
    return ra_depth_profile_lvl(3, facing, theme, len);
}
