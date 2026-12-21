/*
 * ra_inline.c — inline image rows (see ra_inline.h).
 */
#include "lvgl.h"
#include "ra_inline.h"

/* ---- Page rows -------------------------------------------------------------- */

typedef struct {
    int k;             /* image index, -1 = free */
    int used;          /* on the page being built */
    int failed;
    lv_obj_t *img;
    uint8_t *a8;
    uint32_t bytes;
    lv_image_dsc_t dsc;
} inline_row_t;

struct ra_inline_view {
    const ra_inline_map_t *map;
    ra_inline_alloc_t alloc;
    inline_row_t row[RA_INLINE_PAGE_MAX];
    uint32_t ink;
    uint32_t live_bytes, loads;
};

/* LVGL heap, behind a reserve so a page of images can never starve the
 * widgets (the builtin allocator reports its biggest free block). */
static void *def_alloc(void *ctx, uint32_t n)
{
    (void)ctx;
#if LV_USE_STDLIB_MALLOC == LV_STDLIB_BUILTIN
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    if(mon.free_biggest_size < n + RA_INLINE_HEAP_RESERVE) return NULL;
#endif
    return lv_malloc(n);
}

void *ra_inline_alloc(ra_inline_view_t *v, uint32_t bytes)
{
    (void)v;
    return def_alloc(NULL, bytes);
}
static void def_free(void *ctx, void *p) { (void)ctx; lv_free(p); }

ra_inline_view_t *ra_inline_view_create(void)
{
    ra_inline_view_t *v = lv_malloc(sizeof *v);
    if(!v) return NULL;
    lv_memzero(v, sizeof *v);
    v->alloc.alloc = def_alloc;
    v->alloc.free = def_free;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) v->row[i].k = -1;
    return v;
}

static void row_release(ra_inline_view_t *v, inline_row_t *r)
{
    if(r->img) {
        /* The widget may already be gone with its host (lv_obj_clean). */
        if(lv_obj_is_valid(r->img)) lv_obj_delete(r->img);
        r->img = NULL;
    }
    if(r->a8) {
        v->alloc.free(v->alloc.ctx, r->a8);
        v->live_bytes -= r->bytes;
        r->a8 = NULL;
        r->bytes = 0;
    }
    r->k = -1;
    r->used = r->failed = 0;
}

void ra_inline_view_destroy(ra_inline_view_t *v)
{
    if(!v) return;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) row_release(v, &v->row[i]);
    lv_free(v);
}

void ra_inline_view_set_alloc(ra_inline_view_t *v, const ra_inline_alloc_t *a)
{
    if(!v) return;
    if(a && a->alloc && a->free) v->alloc = *a;
    else { v->alloc.alloc = def_alloc; v->alloc.free = def_free; v->alloc.ctx = NULL; }
}

void ra_inline_view_bind(ra_inline_view_t *v, const ra_inline_map_t *m)
{
    if(!v) return;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) row_release(v, &v->row[i]);
    v->map = m;
}

const ra_inline_map_t *ra_inline_view_map(const ra_inline_view_t *v) { return v ? v->map : NULL; }

void ra_inline_page_begin(ra_inline_view_t *v)
{
    if(!v) return;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) {
        inline_row_t *r = &v->row[i];
        r->used = 0;
        /* Rows are rebuilt with the page; pixels survive for images that
         * stay (page_end frees the others). */
        if(r->img) {
            if(lv_obj_is_valid(r->img)) lv_obj_delete(r->img);
            r->img = NULL;
        }
    }
}

static void row_show(ra_inline_view_t *v, inline_row_t *r)
{
    if(!r->img || !r->a8) return;
    lv_image_set_src(r->img, &r->dsc);
    lv_obj_set_style_image_recolor(r->img, lv_color_hex(v->ink), 0);
    lv_obj_set_style_image_recolor_opa(r->img, LV_OPA_COVER, 0);
}

lv_obj_t *ra_inline_page_row(ra_inline_view_t *v, lv_obj_t *host_obj, int k, int col_w, int pad_left,
                             int top, uint32_t ink)
{
    if(!v || !v->map || !host_obj || k < 0 || k >= v->map->count) return NULL;
    const ra_inline_img_t *im = &v->map->img[k];
    inline_row_t *r = NULL;
    for(int i = 0; i < RA_INLINE_PAGE_MAX && !r; i++)
        if(v->row[i].k == k && !v->row[i].used) r = &v->row[i];
    for(int i = 0; i < RA_INLINE_PAGE_MAX && !r; i++)
        if(v->row[i].k < 0) r = &v->row[i];
    if(!r) {   /* more rows than slots: take one not used on this page */
        for(int i = 0; i < RA_INLINE_PAGE_MAX && !r; i++)
            if(!v->row[i].used) { row_release(v, &v->row[i]); r = &v->row[i]; }
    }
    if(!r) return NULL;
    r->k = k;
    r->used = 1;
    v->ink = ink;
    lv_obj_t *img = lv_image_create(host_obj);
    lv_obj_remove_style_all(img);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(img, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_flag(img, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_size(img, im->w, im->h);
    lv_obj_set_pos(img, (col_w - (int)im->w) / 2 - pad_left, top);
    if((int)im->w > col_w - 2 * pad_left) {
        /* Rows are packed for the 208 px column: wider than this row's
         * content, the image may use the row's side padding (and, in a
         * narrower column, the page margins) instead of being clipped. */
        lv_obj_add_flag(host_obj, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        if((int)im->w > col_w && lv_obj_get_parent(host_obj))
            lv_obj_add_flag(lv_obj_get_parent(host_obj), LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    }
    r->img = img;
    row_show(v, r);
    return img;
}

void ra_inline_page_end(ra_inline_view_t *v)
{
    if(!v) return;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++)
        if(v->row[i].k >= 0 && !v->row[i].used) row_release(v, &v->row[i]);
}

void ra_inline_set_ink(ra_inline_view_t *v, uint32_t ink)
{
    if(!v || v->ink == ink) return;
    v->ink = ink;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) {
        inline_row_t *r = &v->row[i];
        if(r->img && lv_obj_is_valid(r->img))
            lv_obj_set_style_image_recolor(r->img, lv_color_hex(ink), 0);
    }
}

int ra_inline_wanted(const ra_inline_view_t *v, const ra_inline_img_t **out)
{
    if(!v || !v->map) return -1;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) {
        const inline_row_t *r = &v->row[i];
        if(r->k >= 0 && r->used && !r->a8 && !r->failed) {
            if(out) *out = &v->map->img[r->k];
            return r->k;
        }
    }
    return -1;
}

static inline_row_t *row_of(ra_inline_view_t *v, int k)
{
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++)
        if(v->row[i].k == k && v->row[i].used) return &v->row[i];
    return NULL;
}

int ra_inline_deliver(ra_inline_view_t *v, int k, const uint8_t *packed, uint32_t n)
{
    if(!v || !v->map || k < 0 || k >= v->map->count) return -1;
    inline_row_t *r = row_of(v, k);
    if(!r || r->a8) return -1;
    const ra_inline_img_t *im = &v->map->img[k];
    if(!packed || n != ra_inline_packed_bytes(im)) { r->failed = 1; return -1; }
    uint32_t bytes = (uint32_t)im->w * im->h;
    uint8_t *a8 = v->alloc.alloc(v->alloc.ctx, bytes);
    if(!a8) { r->failed = 1; return -1; }
    ra_inline_unpack_a8(im, packed, a8);
    r->a8 = a8;
    r->bytes = bytes;
    v->live_bytes += bytes;
    v->loads++;
    lv_memzero(&r->dsc, sizeof r->dsc);
    r->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    r->dsc.header.cf = LV_COLOR_FORMAT_A8;
    r->dsc.header.w = im->w;
    r->dsc.header.h = im->h;
    r->dsc.header.stride = im->w;
    r->dsc.data = a8;
    r->dsc.data_size = bytes;
    row_show(v, r);
    return 0;
}

void ra_inline_fail(ra_inline_view_t *v, int k)
{
    if(!v) return;
    inline_row_t *r = row_of(v, k);
    if(r) r->failed = 1;
}

int ra_inline_page_rows(const ra_inline_view_t *v)
{
    int n = 0;
    if(v) for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) n += v->row[i].k >= 0 && v->row[i].used;
    return n;
}

int ra_inline_page_loaded(const ra_inline_view_t *v)
{
    int n = 0;
    if(v) for(int i = 0; i < RA_INLINE_PAGE_MAX; i++) n += v->row[i].k >= 0 && v->row[i].used && v->row[i].a8;
    return n;
}

uint32_t ra_inline_live_bytes(const ra_inline_view_t *v) { return v ? v->live_bytes : 0; }
uint32_t ra_inline_load_count(const ra_inline_view_t *v) { return v ? v->loads : 0; }

lv_obj_t *ra_inline_row_image(const ra_inline_view_t *v, int k)
{
    if(!v) return NULL;
    for(int i = 0; i < RA_INLINE_PAGE_MAX; i++)
        if(v->row[i].k == k && v->row[i].used) return v->row[i].img;
    return NULL;
}
