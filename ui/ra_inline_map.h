/*
 * ra_inline_map.h — a chapter's inline images (no LVGL; see ra_inline.h).
 *
 * chapters/chNN.imgs sits next to chapters/chNN.txt; each row is
 * "text_id\tfile\tw\th\tbpp" for an "[Image K]" line of the chapter text and a
 * packed ink-coverage bitmap (bpp 1 or 4, rows MSB first, byte padded).
 */
#ifndef RA_INLINE_MAP_H_INCLUDED
#define RA_INLINE_MAP_H_INCLUDED

#include "readalong.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_INLINE_MAX        128   /* images per chapter (packer INLINE_MAX_PER_CHAPTER) */
#define RA_INLINE_COL_W      208   /* rows are packed for the 208 px text column */
#define RA_INLINE_MAX_H      160
#define RA_INLINE_PAD_V      2     /* space above and below the image inside its row */
#define RA_INLINE_PAGE_MAX   24    /* image rows on one page */
#define RA_INLINE_FILE_CAP   48
#define RA_INLINE_HEAP_RESERVE (96u * 1024u)   /* LVGL heap kept free for widgets */
#define RA_INLINE_MAX_BYTES  ((uint32_t)RA_INLINE_MAX_H * ((RA_INLINE_COL_W * 4 + 7) / 8))

typedef struct {
    char id[RA_TEXT_ID_CAP];
    char file[RA_INLINE_FILE_CAP];
    uint16_t w, h;
    uint8_t bpp;          /* 1 or 4 */
    int16_t sentence;     /* line index in the loaded chapter, -1 until bound */
} ra_inline_img_t;

typedef struct ra_inline_map {
    int count;
    uint8_t slot[RA_MAX_SENTENCES];   /* image index + 1 for an image line, 0 = text */
    ra_inline_img_t img[RA_INLINE_MAX];
} ra_inline_map_t;

/* ---- Chapter table (no LVGL) ------------------------------------------- */
void ra_inline_map_reset(ra_inline_map_t *m);
/* Parse one .imgs row (split in place) and append it; 1 when kept. */
int ra_inline_map_add_row(ra_inline_map_t *m, char *line);
/* Parse a whole .imgs file held in buf (modified in place). Returns the count. */
int ra_inline_map_parse(ra_inline_map_t *m, char *buf);
/* Image index of an "[Image K]" text line listed in the map, else -1. */
int ra_inline_map_find(const ra_inline_map_t *m, const char *chapter_id, const char *line);
/* Record that sentence s of the loaded chapter is image k. */
void ra_inline_map_bind(ra_inline_map_t *m, int k, int s);
/* Height of the image row for sentence s (image + RA_INLINE_PAD_V above and
 * below), 0 when s is text or m is NULL. */
int ra_inline_row_h(const ra_inline_map_t *m, int s);
/* Image index for sentence s, or -1. */
int ra_inline_slot(const ra_inline_map_t *m, int s);
/* "chapters/ch01.txt" -> "chapters/ch01.imgs". 0 when it does not fit. */
int ra_inline_path_for_text(const char *text_rel, char *out, int cap);
uint32_t ra_inline_packed_bytes(const ra_inline_img_t *im);
/* Expand packed coverage (bpp 1 or 4) to one byte per pixel (0..255). */
void ra_inline_unpack_a8(const ra_inline_img_t *im, const uint8_t *packed, uint8_t *a8);

#ifdef __cplusplus
}
#endif
#endif /* RA_INLINE_MAP_H_INCLUDED */
