/*
 * ra_inline.h — inline images in the reader's text flow (equations, symbols).
 *
 * The packer (host/readalong_pack.py, docs/package-format.md "Inline images")
 * turns small EPUB images into "[Image K]" lines of the chapter text plus
 * chapters/chNN.imgs rows ("text_id\tfile\tw\th\tbpp") and packed ink-coverage
 * bitmaps (bpp 1 or 4, rows MSB first, byte padded). Such a line is not a
 * sentence: it has no cue, is never highlighted and ignores taps. The reader
 * lays it out as an image row of the image's own height and draws it as an A8
 * image recoloured with the theme's body ink, so Dark mode shows light ink on
 * the dark paper without a second copy.
 *
 * Two parts:
 *  - ra_inline_map_t (no LVGL): the chapter's table, parsed by the host when
 *    it loads a chapter, with a per-sentence slot map for pagination.
 *  - ra_inline_view_t (LVGL): the image rows of the page on screen. Pixels
 *    are loaded lazily: after a page is built the host asks ra_inline_wanted()
 *    for a missing image, reads its small file with its paced reader (the
 *    figure reader on the device, so audio never waits) and hands the bytes to
 *    ra_inline_deliver(). A page change frees every image the new page does
 *    not show.
 */
#ifndef RA_INLINE_H_INCLUDED
#define RA_INLINE_H_INCLUDED

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "ra_inline_map.h"

/* ---- Page rows (LVGL) ---------------------------------------------------- */
typedef struct ra_inline_view ra_inline_view_t;

typedef struct {
    void *ctx;
    /* Pixel memory for one image (w * h bytes); NULL refuses (heap guard).
     * Defaults: lv_malloc behind RA_INLINE_HEAP_RESERVE / lv_free. */
    void *(*alloc)(void *ctx, uint32_t bytes);
    void (*free)(void *ctx, void *p);
} ra_inline_alloc_t;

ra_inline_view_t *ra_inline_view_create(void);
void ra_inline_view_destroy(ra_inline_view_t *v);
void ra_inline_view_set_alloc(ra_inline_view_t *v, const ra_inline_alloc_t *a);
/* A transient block (a file being read) from the LVGL heap behind the same
 * reserve; free it with lv_free. NULL when the heap is tight. */
void *ra_inline_alloc(ra_inline_view_t *v, uint32_t bytes);
/* A new chapter (or none): every row and pixel block is released. */
void ra_inline_view_bind(ra_inline_view_t *v, const ra_inline_map_t *m);
const ra_inline_map_t *ra_inline_view_map(const ra_inline_view_t *v);

/* Page build: begin, one row per image line on the page (host_obj is the
 * row's widget; the image is its child, centred in a col_w wide column whose
 * content starts pad_left px inside host_obj), end. Images that stay on the
 * page keep their pixels; end frees the rest. */
void ra_inline_page_begin(ra_inline_view_t *v);
lv_obj_t *ra_inline_page_row(ra_inline_view_t *v, lv_obj_t *host_obj, int k, int col_w, int pad_left,
                             int top, uint32_t ink);
void ra_inline_page_end(ra_inline_view_t *v);
/* Theme change: recolour every row. */
void ra_inline_set_ink(ra_inline_view_t *v, uint32_t ink);

/* Lazy load. Returns the image index of the first row on the page that has
 * no pixels yet (and did not fail), or -1. */
int ra_inline_wanted(const ra_inline_view_t *v, const ra_inline_img_t **out);
/* The packed file of image k: unpacks it into a block from alloc and shows
 * it. Returns 0, or -1 (size mismatch, no memory, not on the page); a
 * failed row is not asked for again until the page changes. */
int ra_inline_deliver(ra_inline_view_t *v, int k, const uint8_t *packed, uint32_t n);
void ra_inline_fail(ra_inline_view_t *v, int k);

/* Introspection (selftest, traces). */
int ra_inline_page_rows(const ra_inline_view_t *v);
int ra_inline_page_loaded(const ra_inline_view_t *v);
uint32_t ra_inline_live_bytes(const ra_inline_view_t *v);
uint32_t ra_inline_load_count(const ra_inline_view_t *v);
lv_obj_t *ra_inline_row_image(const ra_inline_view_t *v, int k);

#ifdef __cplusplus
}
#endif
#endif /* RA_INLINE_H_INCLUDED */
