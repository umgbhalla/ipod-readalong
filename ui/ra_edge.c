/*
 * ra_edge.c — F7 edge press (see ra_edge.h and docs/ux/edge-press).
 *
 * Portability: shared by the macOS mock and the freestanding NanoApps ARM
 * build. No libc: allocation through lv_malloc_zeroed / lv_free.
 */
#include "ra_edge.h"
#include "ra_theme.h"
#include "ra_icons.h"

/* Frames per key: four depths of the curve and the static tick. */
#define LV_HALF    0     /* contact: 50 % depth */
#define LV_FULL    1     /* hold: full depth */
#define LV_UP      2     /* release up: 60 % */
#define LV_REST    3     /* rest up: 25 % */
#define LV_TICK    4     /* Reduce motion / low lead: static 3 px tick */
#define LEVELS     5
static const uint16_t s_level_q8[4] = { 128, 256, 154, 64 };

#define FRAME_PX   (RA_EDGE_REGION_W * RA_EDGE_REGION_H)
#define TILE_ICON_X 2    /* icon 16 centred at x 2..18 of the visible tile */
#define TILE_HIDE_X 8    /* the tile starts left of the glass: square left edge */

/* One curve for all keys (polish spec 12): 12 px deep at hold over the
 * 96 px region, 32 px flat (the tile height). The timings keep the measured
 * Play/Pause and side-key feel. The frames are built once and shared. */
static const ra_edge_preset_t s_presets[RA_EDGE_KEYS] = {
    { 12, 96, 32, 75, 130 },    /* Vol+  */
    { 12, 96, 32, 88, 145 },    /* Play  */
    { 12, 96, 32, 75, 130 },    /* Vol-  */
};
static const int s_default_y[RA_EDGE_KEYS] = { RA_EDGE_Y_VOLUP, RA_EDGE_Y_PLAY, RA_EDGE_Y_VOLDOWN };

typedef struct {
    uint16_t at_ms;    /* from the start of the sequence */
    int8_t level;      /* frame to show, -1 hide the dent */
    int8_t tile;       /* 1 show, 0 hide, -1 keep */
} step_t;

struct ra_edge {
    lv_obj_t *parent;
    lv_obj_t *dent[RA_EDGE_KEYS];
    lv_image_dsc_t dsc[RA_EDGE_KEYS][LEVELS];
    uint8_t *px;                                   /* RA_EDGE_KEYS * LEVELS frames */
    uint16_t curve[RA_EDGE_KEYS][RA_EDGE_REGION_H]; /* full depth per row, 1/256 px */
    int key_y[RA_EDGE_KEYS];
    lv_obj_t *tile;
    lv_obj_t *tile_label;  /* the tile's 16 px icon */
    lv_obj_t *tab, *tab_icon;
    int tab_want;              /* paused; shown only when no press is running */
    lv_timer_t *timer;
    const ra_palette_t *pal;

    step_t seq[RA_EDGE_MAX_STEPS];
    int nseq;
    int seq_i;
    int key;               /* key of the running sequence, -1 idle */
    int glyph;             /* glyph of the running sequence */
    int shown_level[RA_EDGE_KEYS];
    int tile_shown;
    int raw;               /* raw key edges seen: press() only adds the tile */
    int raw_held;
    ra_edge_stats_t st;
};

const ra_edge_preset_t *ra_edge_preset(int key)
{
    if(key < 0 || key >= RA_EDGE_KEYS) key = RA_EDGE_KEY_PLAY;
    return &s_presets[key];
}

int ra_edge_glyph_icon(int glyph)
{
    switch(glyph) {
        case RA_EDGE_GLYPH_PLAY:  return RA_ICON_PLAY;
        case RA_EDGE_GLYPH_PAUSE: return RA_ICON_PAUSE;
        case RA_EDGE_GLYPH_NEXT:  return RA_ICON_NEXT_SENTENCE;
        case RA_EDGE_GLYPH_PREV:  return RA_ICON_PREV_SENTENCE;
        case RA_EDGE_GLYPH_NA:    return RA_ICON_UNAVAILABLE;
        default:                  return -1;
    }
}

const char *ra_edge_glyph_text(int glyph)
{
    int id = ra_edge_glyph_icon(glyph);
    return id < 0 ? "" : ra_icon_name(id);
}

/* The dent is drawn in the tile's slate (accent_fill), not ink: an ink
 * crescent over the paper read as a rendering tear. */
static uint32_t bezel_of(const ra_palette_t *p) { return p->bezel; }
static uint32_t tile_of(const ra_palette_t *p) { return p->accent_fill; }
/* The paused notch is a graphic on paper, so it takes the accent role
 * (5.9:1 light, 8.2:1 dark): accent_fill is only 2.1:1 on the dark paper. */
static uint32_t notch_of(const ra_palette_t *p) { return p->accent; }

/* The paused tab steps aside while a press shows its dent and tile. */
static int tab_sync(ra_edge_t *e)
{
    int on = e->tab_want && e->key < 0;
    int vis = !lv_obj_has_flag(e->tab, LV_OBJ_FLAG_HIDDEN);
    if(vis == on) return 0;
    if(on) lv_obj_remove_flag(e->tab, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(e->tab, LV_OBJ_FLAG_HIDDEN);
    return 1;
}

/* ---- Curve (docs/ux/edge-press/edge.js), once at create ------------------- */
/* The frames depend on the preset only; a key position just moves them. */

/* Upper half of edge.js: P0 (0,-h) P1 (0,-h+k) P2 (d,-a-k) P3 (d,-a), mirrored
 * below the centre, flat |y| <= a at full depth. Everything in 1/256 px. */
static int curve_at(const ra_edge_preset_t *p, int32_t ady)
{
    int32_t d = (int32_t)p->depth * 256;
    int32_t h = (int32_t)p->span * 128;
    int32_t a = (int32_t)p->flat * 128;
    if(a > h) a = h;
    if(ady <= a) return d;
    if(ady >= h) return 0;
    int32_t k = (h - a) / 3;
    int32_t target = -ady;
    int32_t px = 0, py = -h;
    for(int i = 1; i <= 64; i++) {
        int64_t t = i * 4, u = 256 - t;          /* t in 1/256 */
        int64_t c1 = 3 * u * u * t, c2 = 3 * u * t * t, c3 = t * t * t, c0 = u * u * u;
        int32_t x = (int32_t)((c2 * d + c3 * d) >> 24);
        int32_t y = (int32_t)((c0 * -h + c1 * (-h + k) + c2 * (-a - k) + c3 * -a) >> 24);
        if(y >= target) {
            if(y == py) return x;
            return px + (int32_t)((int64_t)(x - px) * (target - py) / (y - py));
        }
        px = x;
        py = y;
    }
    return d;
}

static void build_frames(ra_edge_t *e, int key)
{
    const ra_edge_preset_t *p = &s_presets[key];
    for(int r = 0; r < RA_EDGE_REGION_H; r++) {
        int32_t dy = r * 256 + 128 - RA_EDGE_REGION_H * 128;
        e->curve[key][r] = (uint16_t)curve_at(p, dy < 0 ? -dy : dy);
    }
    for(int l = 0; l < LEVELS; l++) {
        uint8_t *f = e->px + (key * LEVELS + l) * FRAME_PX;
        for(int r = 0; r < RA_EDGE_REGION_H; r++) {
            int32_t w;
            if(l == LV_TICK) {
                int32_t dy = r * 256 + 128 - RA_EDGE_REGION_H * 128;
                if(dy < 0) dy = -dy;
                (void)dy;
                w = RA_EDGE_TICK_W * 256;          /* the whole 96 px region */
            }
            else {
                w = ((int32_t)e->curve[key][r] * s_level_q8[l]) >> 8;
            }
            for(int c = 0; c < RA_EDGE_REGION_W; c++) {
                int32_t cov = w - c * 256;
                if(cov < 0) cov = 0;
                if(cov > 255) cov = 255;
                f[r * RA_EDGE_REGION_W + c] = (uint8_t)cov;
            }
        }
        lv_image_dsc_t *d = &e->dsc[key][l];
        lv_memzero(d, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_A8;
        d->header.w = RA_EDGE_REGION_W;
        d->header.h = RA_EDGE_REGION_H;
        d->header.stride = RA_EDGE_REGION_W;
        d->data_size = FRAME_PX;
        d->data = f;
    }
}

/* ---- Widgets ------------------------------------------------------------------ */

static void plain(lv_obj_t *o)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void timer_cb(lv_timer_t *t);

static void place_tile(ra_edge_t *e, int key)
{
    const ra_edge_preset_t *p = &s_presets[key];
    lv_obj_set_pos(e->tile, -TILE_HIDE_X, e->key_y[key] - p->flat / 2);
    lv_obj_set_size(e->tile, TILE_HIDE_X + RA_EDGE_TILE_W, p->flat);
    (void)p;
}

ra_edge_t *ra_edge_create(lv_obj_t *parent, const int key_y[RA_EDGE_KEYS])
{
    if(parent == NULL) return NULL;
    ra_edge_t *e = lv_malloc_zeroed(sizeof(*e));
    if(e == NULL) return NULL;
    e->px = lv_malloc_zeroed(LEVELS * FRAME_PX);   /* one shared set, ~6.7 KB */
    if(e->px == NULL) {
        lv_free(e);
        return NULL;
    }
    e->parent = parent;
    e->key = -1;
    e->pal = ra_theme();
    uint32_t ink = bezel_of(e->pal);

    /* The paused tab first: Contents and Settings cover it. */
    e->tab = lv_obj_create(parent);
    lv_obj_remove_style_all(e->tab);
    plain(e->tab);
    lv_obj_set_style_bg_color(e->tab, lv_color_hex(notch_of(e->pal)), 0);
    lv_obj_set_style_bg_opa(e->tab, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(e->tab, 4, 0);
    lv_obj_set_size(e->tab, RA_EDGE_TAB_W + 4, RA_EDGE_TAB_H);   /* 4 px left of the glass */
    e->tab_icon = lv_image_create(e->tab);
    lv_obj_remove_style_all(e->tab_icon);
    lv_obj_remove_flag(e->tab_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(e->tab_icon, ra_icon(RA_ICON_PLAY, 16));
    lv_obj_set_style_image_recolor(e->tab_icon, lv_color_hex(e->pal->on_accent), 0);
    lv_obj_set_style_image_recolor_opa(e->tab_icon, LV_OPA_COVER, 0);
    lv_obj_set_size(e->tab_icon, 16, 16);
    lv_obj_set_pos(e->tab_icon, 0, 0);
    lv_obj_add_flag(e->tab_icon, LV_OBJ_FLAG_HIDDEN);   /* a notch, not a play button */

    for(int k = 0; k < RA_EDGE_KEYS; k++) {
        e->key_y[k] = s_default_y[k];
        e->shown_level[k] = -1;
        lv_obj_t *im = lv_image_create(parent);
        lv_obj_remove_style_all(im);
        plain(im);
        lv_obj_set_style_image_recolor(im, lv_color_hex(ink), 0);
        lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
        e->dent[k] = im;
    }

    e->tile = lv_obj_create(parent);
    lv_obj_remove_style_all(e->tile);
    plain(e->tile);
    lv_obj_set_style_bg_color(e->tile, lv_color_hex(tile_of(e->pal)), 0);
    lv_obj_set_style_bg_opa(e->tile, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(e->tile, 4, 0);   /* left corners sit off the glass */
    e->tile_label = lv_image_create(e->tile);
    lv_obj_remove_style_all(e->tile_label);
    lv_obj_remove_flag(e->tile_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_image_recolor(e->tile_label, lv_color_hex(e->pal->on_accent), 0);
    lv_obj_set_style_image_recolor_opa(e->tile_label, LV_OPA_COVER, 0);
    lv_obj_set_size(e->tile_label, 16, 16);
    lv_obj_set_pos(e->tile_label, TILE_HIDE_X + TILE_ICON_X, (s_presets[RA_EDGE_KEY_PLAY].flat - 16) / 2);

    build_frames(e, 0);
    for(int k = 1; k < RA_EDGE_KEYS; k++) {         /* same preset: share the pixels */
        lv_memcpy(e->curve[k], e->curve[0], sizeof(e->curve[0]));
        for(int l = 0; l < LEVELS; l++) e->dsc[k][l] = e->dsc[0][l];
    }
    for(int k = 0; k < RA_EDGE_KEYS; k++) e->key_y[k] = -1;   /* place everything below */
    ra_edge_set_key_y(e, key_y);

    e->timer = lv_timer_create(timer_cb, 1000, e);
    if(e->timer) lv_timer_pause(e->timer);
    e->st.active_key = -1;
    e->st.level = -1;
    return e;
}

void ra_edge_destroy(ra_edge_t *e)
{
    if(e == NULL) return;
    if(e->timer) lv_timer_delete(e->timer);
    e->timer = NULL;
    /* The widgets belong to the parent tree and go with it. */
    lv_free(e->px);
    lv_free(e);
}

int ra_edge_set_key_y(ra_edge_t *e, const int key_y[RA_EDGE_KEYS])
{
    if(e == NULL) return 0;
    int moved = 0;
    for(int k = 0; k < RA_EDGE_KEYS; k++) {
        int y = key_y ? key_y[k] : s_default_y[k];
        if(y < RA_EDGE_Y_MIN || y > RA_EDGE_Y_MAX) y = s_default_y[k];
        if(y == e->key_y[k]) continue;
        e->key_y[k] = y;
        lv_obj_set_pos(e->dent[k], 0, y - RA_EDGE_REGION_H / 2);
        moved = 1;
    }
    lv_obj_set_pos(e->tab, -4, e->key_y[RA_EDGE_KEY_PLAY] - RA_EDGE_TAB_H / 2);
    if(e->key >= 0) place_tile(e, e->key);
    return moved;
}

int ra_edge_key_y(const ra_edge_t *e, int key)
{
    if(key < 0 || key >= RA_EDGE_KEYS) return -1;
    return e ? e->key_y[key] : s_default_y[key];
}

/* ---- Sequences ---------------------------------------------------------------- */

static void count_px(ra_edge_t *e, uint32_t px)
{
    e->st.px_total += px;
    e->st.px_last += px;
}

static void show_level(ra_edge_t *e, int key, int level)
{
    if(e->shown_level[key] == level) return;
    lv_obj_t *im = e->dent[key];
    if(level < 0) lv_obj_add_flag(im, LV_OBJ_FLAG_HIDDEN);
    else {
        lv_image_set_src(im, &e->dsc[key][level]);
        lv_obj_remove_flag(im, LV_OBJ_FLAG_HIDDEN);
    }
    e->shown_level[key] = level;
    count_px(e, FRAME_PX);
    if(e->st.region_w_max < RA_EDGE_REGION_W) e->st.region_w_max = RA_EDGE_REGION_W;
    if(e->st.region_h_max < RA_EDGE_REGION_H) e->st.region_h_max = RA_EDGE_REGION_H;
}

static void show_tile(ra_edge_t *e, int key, int glyph)
{
    const ra_edge_preset_t *p = &s_presets[key];
    if(glyph == RA_EDGE_GLYPH_NONE) {
        if(!e->tile_shown) return;
        lv_obj_add_flag(e->tile, LV_OBJ_FLAG_HIDDEN);
        e->tile_shown = 0;
    }
    else {
        place_tile(e, key);
        const lv_image_dsc_t *d = ra_icon(ra_edge_glyph_icon(glyph), 16);
        if(lv_image_get_src(e->tile_label) != (const void *)d) lv_image_set_src(e->tile_label, d);
        lv_obj_remove_flag(e->tile, LV_OBJ_FLAG_HIDDEN);
        e->tile_shown = 1;
    }
    count_px(e, (uint32_t)RA_EDGE_TILE_W * p->flat);
}

static void run_step(ra_edge_t *e)
{
    const step_t *s = &e->seq[e->seq_i];
    int key = e->key;
    if(s->level != -2) show_level(e, key, s->level);
    if(s->tile == 1) show_tile(e, key, e->glyph);
    else if(s->tile == 0) show_tile(e, key, RA_EDGE_GLYPH_NONE);
    e->st.steps_total++;
    e->st.steps_last++;
    if(e->st.steps_last > e->st.steps_max) e->st.steps_max = e->st.steps_last;
    e->st.level = e->shown_level[key];
    e->st.glyph = e->tile_shown ? e->glyph : RA_EDGE_GLYPH_NONE;
    e->seq_i++;
    if(e->seq_i < e->nseq) {
        e->st.step = e->seq_i;
        if(e->timer) {
            lv_timer_set_period(e->timer, (uint32_t)(e->seq[e->seq_i].at_ms - s->at_ms));
            lv_timer_reset(e->timer);
            lv_timer_resume(e->timer);
        }
        return;
    }
    if(e->timer) lv_timer_pause(e->timer);
    e->nseq = 0;
    e->st.step = 0;
    if(!e->raw_held) {
        e->key = -1;
        e->st.active_key = -1;
        tab_sync(e);
    }
}

static void timer_cb(lv_timer_t *t)
{
    ra_edge_t *e = lv_timer_get_user_data(t);
    if(e == NULL || e->key < 0 || e->seq_i >= e->nseq) {
        lv_timer_pause(t);
        return;
    }
    run_step(e);
}

/* Reordering invalidates the whole parent: only when something else got on
 * top, and only from a panel opening (already a full-screen change). */
void ra_edge_to_front(ra_edge_t *e)
{
    if(e == NULL) return;
    int32_t n = (int32_t)lv_obj_get_child_count(e->parent);
    int ok = lv_obj_get_index(e->tile) == n - 1;
    for(int k = 0; ok && k < RA_EDGE_KEYS; k++)
        ok = lv_obj_get_index(e->dent[k]) == n - 1 - RA_EDGE_KEYS + k;
    if(ok) return;
    for(int k = 0; k < RA_EDGE_KEYS; k++) lv_obj_move_foreground(e->dent[k]);
    lv_obj_move_foreground(e->tile);
}

static void begin(ra_edge_t *e, int key, int glyph, const step_t *seq, int n, int new_press)
{
    if(e->key >= 0 && e->key != key) {
        show_level(e, e->key, -1);
        show_tile(e, e->key, RA_EDGE_GLYPH_NONE);
    }
    if(new_press) {
        e->st.presses++;
        e->st.steps_last = 0;
        e->st.px_last = 0;
    }
    for(int i = 0; i < n; i++) e->seq[i] = seq[i];
    e->nseq = n;
    e->seq_i = 0;
    e->key = key;
    e->glyph = glyph;
    e->st.active_key = key;
    tab_sync(e);
    run_step(e);
}

void ra_edge_press(ra_edge_t *e, int key, int glyph, int flags)
{
    if(e == NULL || key < 0 || key >= RA_EDGE_KEYS) return;
    const ra_edge_preset_t *p = &s_presets[key];
    if(e->raw) {
        /* The dent already followed the finger: add only the tile. */
        if(glyph == RA_EDGE_GLYPH_NONE) return;
        const step_t s[2] = { { 0, -2, 1 }, { RA_EDGE_TILE_MS, -2, 0 } };
        begin(e, key, glyph, s, 2, 1);
        return;
    }
    if(flags & RA_EDGE_STATIC) {
        const step_t s[2] = { { 0, LV_TICK, (int8_t)(glyph ? 1 : -1) },
                              { RA_EDGE_TILE_MS, -1, (int8_t)(glyph ? 0 : -1) } };
        e->st.statics++;
        begin(e, key, glyph, s, 2, 1);
        return;
    }
    /* contact -> hold (with the tile) -> release up -> rest up: 5 steps. */
    uint16_t hold = glyph ? RA_EDGE_TILE_MS : p->attack_ms;
    uint16_t t1 = p->attack_ms / 2, t2 = t1 + hold;
    const step_t s[5] = {
        { 0, LV_HALF, -1 },
        { t1, LV_FULL, (int8_t)(glyph ? 1 : -1) },
        { t2, LV_UP, (int8_t)(glyph ? 0 : -1) },
        { (uint16_t)(t2 + p->release_ms / 2), LV_REST, -1 },
        { (uint16_t)(t2 + p->release_ms), -1, -1 },
    };
    begin(e, key, glyph, s, 5, 1);
}

void ra_edge_key_down(ra_edge_t *e, int key, int flags)
{
    if(e == NULL || key < 0 || key >= RA_EDGE_KEYS) return;
    const ra_edge_preset_t *p = &s_presets[key];
    e->raw = 1;
    e->raw_held = 1;
    if(flags & RA_EDGE_STATIC) {
        const step_t s[1] = { { 0, LV_TICK, -1 } };
        e->st.statics++;
        begin(e, key, RA_EDGE_GLYPH_NONE, s, 1, 1);
        return;
    }
    const step_t s[2] = { { 0, LV_HALF, -1 }, { (uint16_t)(p->attack_ms / 2), LV_FULL, -1 } };
    begin(e, key, RA_EDGE_GLYPH_NONE, s, 2, 1);
}

void ra_edge_key_up(ra_edge_t *e, int key)
{
    if(e == NULL || key < 0 || key >= RA_EDGE_KEYS) return;
    const ra_edge_preset_t *p = &s_presets[key];
    e->raw_held = 0;
    if(e->shown_level[key] == LV_TICK) {
        const step_t s[1] = { { 0, -1, -1 } };
        begin(e, key, e->glyph, s, 1, 0);
        return;
    }
    const step_t s[3] = { { 0, LV_UP, -1 }, { (uint16_t)(p->release_ms / 2), LV_REST, -1 },
                          { p->release_ms, -1, -1 } };
    begin(e, key, e->glyph, s, 3, 0);
}

int ra_edge_set_tab(ra_edge_t *e, int on)
{
    if(e == NULL) return 0;
    e->tab_want = on ? 1 : 0;
    return tab_sync(e);
}

int ra_edge_tab_visible(const ra_edge_t *e)
{
    return e ? !lv_obj_has_flag(e->tab, LV_OBJ_FLAG_HIDDEN) : 0;
}

int ra_edge_apply_theme(ra_edge_t *e)
{
    if(e == NULL || e->pal == ra_theme()) return 0;
    e->pal = ra_theme();
    lv_color_t ink = lv_color_hex(bezel_of(e->pal));
    for(int k = 0; k < RA_EDGE_KEYS; k++) lv_obj_set_style_image_recolor(e->dent[k], ink, 0);
    lv_obj_set_style_bg_color(e->tab, lv_color_hex(notch_of(e->pal)), 0);
    lv_obj_set_style_image_recolor(e->tab_icon, lv_color_hex(e->pal->on_accent), 0);
    lv_obj_set_style_bg_color(e->tile, lv_color_hex(tile_of(e->pal)), 0);
    lv_obj_set_style_image_recolor(e->tile_label, lv_color_hex(e->pal->on_accent), 0);
    return RA_EDGE_KEYS + 3;
}

void ra_edge_stats(const ra_edge_t *e, ra_edge_stats_t *out)
{
    if(out == NULL) return;
    if(e == NULL) {
        lv_memzero(out, sizeof(*out));
        out->active_key = -1;
        out->level = -1;
        return;
    }
    *out = e->st;
}

int ra_edge_busy(const ra_edge_t *e)
{
    return e != NULL && e->nseq > 0;
}

int ra_edge_curve_q8(const ra_edge_t *e, int key, int dy)
{
    if(e == NULL || key < 0 || key >= RA_EDGE_KEYS) return 0;
    int r = dy + RA_EDGE_REGION_H / 2;
    if(r < 0 || r >= RA_EDGE_REGION_H) return 0;
    return e->curve[key][r];
}

lv_obj_t *ra_edge_tile(const ra_edge_t *e) { return e ? e->tile : NULL; }
lv_obj_t *ra_edge_tab(const ra_edge_t *e) { return e ? e->tab : NULL; }
lv_obj_t *ra_edge_dent(const ra_edge_t *e, int key)
{
    return (e && key >= 0 && key < RA_EDGE_KEYS) ? e->dent[key] : NULL;
}
