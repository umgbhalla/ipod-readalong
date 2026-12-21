/*
 * ra_search_idx.h — reader for the packer's in-book search index
 * (search.idx, format "rasx1", host/readalong_pack.py build_search_index and
 * docs/package-format.md "Search index").
 *
 * The index is a front-coded sorted word table (16 words a block) with one
 * posting list of book-wide line ids per word. A query is lowercase words
 * separated by spaces; each word of two or more characters matches every
 * index word that starts with it, a one-character word matches nothing.
 * A line is a hit when every query word matches one of its words. Hits come
 * back in book order.
 *
 * Pure C, no libc, no allocation: the caller owns the index bytes and the
 * work bitmaps (2 x ra_sx_bitmap_bytes()).
 */
#ifndef RA_SEARCH_IDX_H_INCLUDED
#define RA_SEARCH_IDX_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_SX_BLOCK      16
#define RA_SX_WORD_MAX   24
#define RA_SX_QUERY_MAX  48     /* query bytes kept (the panel's field) */

typedef struct {
    const uint8_t *buf;
    uint32_t len;
    uint32_t chapters, words, lines, blocks;
    uint32_t off_ch, off_blocks, off_words, off_post;
} ra_sx_t;

typedef struct {
    uint32_t words_scanned;   /* index words compared */
    uint32_t words_matched;   /* index words whose postings were merged */
    uint32_t postings;        /* line ids merged */
    int terms;                /* query words used (>= 2 characters) */
} ra_sx_stats_t;

/* Check the header and section offsets. 0 when usable, negative otherwise. */
int ra_sx_open(ra_sx_t *x, const void *buf, uint32_t len);
/* Bytes of one work bitmap (one bit per line). The query needs two. */
uint32_t ra_sx_bitmap_bytes(const ra_sx_t *x);
/* Run query q. work holds 2 * ra_sx_bitmap_bytes() bytes. Fills up to cap
 * line ids (book order) into hits and returns the total number of hits
 * (may exceed cap), 0 for none or a query with no usable word, negative on
 * a damaged index. stats may be NULL. */
int ra_sx_query(const ra_sx_t *x, const char *q, uint8_t *work, uint32_t work_bytes,
                uint32_t *hits, int cap, ra_sx_stats_t *stats);
/* Chapter (0-based) and line (0-based among its non-empty lines) of a line id.
 * Returns 0, or -1 for an id outside the book. */
int ra_sx_locate(const ra_sx_t *x, uint32_t id, int *chapter, int *line);
/* Normalise typed text into a query: lowercase a-z and 0-9, everything else
 * becomes one space; returns the length. */
int ra_sx_normalize(const char *in, char *out, int cap);
/* Copy line `line` (0-based among the non-empty lines, ends trimmed) of a
 * chapter text into out, cut at a UTF-8 boundary. 0, or -1 when absent. */
int ra_sx_line_of(const char *text, int line, char *out, int cap);
/* Where the first query word starts in text, as a byte offset (ASCII
 * case-insensitive, at a word start), or -1. */
int ra_sx_find(const char *text, const char *q);

#ifdef __cplusplus
}
#endif
#endif
