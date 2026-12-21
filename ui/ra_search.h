/*
 * ra_search.h — full-screen in-book search (goals: search + notes).
 *
 *   header   0..44    the query field (a sunk well, search icon, the typed
 *                     text or "Search this book"); no back arrow (Rev 4):
 *                     the left-edge swipe closes, as on every panel
 *   status  44..68    "Type 2 letters", "No matches", "23 matches"
 *   results 68..272   one row per matching line: "Ch 3 · title" over two
 *                     lines of the sentence around the first match; a tap
 *                     calls chose() (the reader jumps and glides there).
 *                     Dragging the list hides the keyboard (results then
 *                     run to 432); a tap on the field brings it back.
 *   keyboard 272..432 a b c d e f g / h i j k l m n / o p q r s t u /
 *                     v w x y z space delete: 7 x 4 keys, 34 x 40 hit
 *                     each, alphabetical (fewer misses than a 10-column
 *                     QWERTY at 24 px). Holding delete clears the query.
 *
 * The index (search.idx, ra_search_idx.h) is borrowed from the host only
 * while the panel is open; the two work bitmaps, the rows and the keyboard
 * are created on open and freed on close, so nothing is held while
 * reading. A query runs RA_SEARCH_DEBOUNCE_MS after the last key, never per
 * key. Row text comes from line_text(), asked only for rows in view, a few
 * per tick from a timer that runs only while a row in view is unfilled.
 *
 * Portability: lvgl.h only (shared by the mock and the device build).
 */
#ifndef RA_SEARCH_H_INCLUDED
#define RA_SEARCH_H_INCLUDED

#include "lvgl.h"
#include "ra_search_idx.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_SEARCH_W            240
#define RA_SEARCH_H            432
#define RA_SEARCH_HEADER_H     44
#define RA_SEARCH_STATUS_H     24
#define RA_SEARCH_LIST_Y       (RA_SEARCH_HEADER_H + RA_SEARCH_STATUS_H)
#define RA_SEARCH_KEY_W        34
#define RA_SEARCH_KEY_H        40
#define RA_SEARCH_KEY_COLS     7
#define RA_SEARCH_KEY_ROWS     4
#define RA_SEARCH_KBD_H        (RA_SEARCH_KEY_ROWS * RA_SEARCH_KEY_H)
#define RA_SEARCH_KBD_Y        (RA_SEARCH_H - RA_SEARCH_KBD_H)
#define RA_SEARCH_MAX_ROWS     40
#define RA_SEARCH_DEBOUNCE_MS  250
#define RA_SEARCH_FILL_MS      20
#define RA_SEARCH_FILL_PER_TICK 2
#define RA_SEARCH_KEY_BS       '\b'   /* delete */
#define RA_SEARCH_KEY_SPACE    ' '

typedef struct {
    void *ctx;
    /* The book's search.idx bytes, borrowed until index_release (NULL: the
     * book has no index; the panel says so). */
    const void *(*index_acquire)(void *ctx, uint32_t *len);
    void (*index_release)(void *ctx);
    /* Line `line` (0-based among the chapter's non-empty text lines) of
     * chapter ch into buf. 0 = done, 1 = not now (ask again next tick, e.g.
     * the host already read a file this frame or the audio lead is low),
     * -1 = unavailable. */
    int (*line_text)(void *ctx, int ch, int line, char *buf, int cap);
    const char *(*chapter_title)(void *ctx, int ch);
    /* A result was tapped. key is the start of the line's text ("" when it
     * was never read) so the host can find it if its view drops lines. The
     * panel stays open: the host closes it (ra_search_close) and jumps. */
    void (*chose)(void *ctx, int ch, int line, const char *key);
    /* Back or the left-edge swipe; the host closes the panel. */
    void (*close)(void *ctx);
} ra_search_cbs_t;

typedef struct {
    uint32_t index_bytes;     /* borrowed search.idx */
    uint32_t work_bytes;      /* the two bitmaps */
    uint32_t queries;         /* queries run */
    uint32_t keys;            /* key taps */
    int total;                /* hits of the last query */
    int rows;                 /* rows built */
    uint32_t fills, fill_defers, fill_fail;
    ra_sx_stats_t last;       /* last query's work */
} ra_search_stats_t;

typedef struct ra_search ra_search_t;

/* Build the panel over parent (normally the reader's root), full screen. */
ra_search_t *ra_search_open(lv_obj_t *parent, const ra_search_cbs_t *cbs);
/* Delete every object, timer and buffer; releases the index. */
void ra_search_close(ra_search_t *s);
lv_obj_t *ra_search_root(const ra_search_t *s);

/* Same path as tapping the key (c = 'a'..'z', ' ', RA_SEARCH_KEY_BS). */
void ra_search_key_press(ra_search_t *s, char c);
/* Run a pending query now (tests; the debounce timer does it otherwise). */
void ra_search_flush(ra_search_t *s);
const char *ra_search_query(const ra_search_t *s);
const char *ra_search_status(const ra_search_t *s);
int ra_search_keyboard_shown(const ra_search_t *s);
void ra_search_show_keyboard(ra_search_t *s, int on);
/* Widgets for pointer tests (NULL when absent). */
lv_obj_t *ra_search_key(const ra_search_t *s, char c);
lv_obj_t *ra_search_back(const ra_search_t *s);
lv_obj_t *ra_search_field(const ra_search_t *s);
lv_obj_t *ra_search_list(const ra_search_t *s);
lv_obj_t *ra_search_row(const ra_search_t *s, int i);
/* Row i's chapter/line, and its shown snippet ("" until filled). */
int ra_search_row_at(const ra_search_t *s, int i, int *ch, int *line);
const char *ra_search_row_text(const ra_search_t *s, int i);
void ra_search_stats(const ra_search_t *s, ra_search_stats_t *out);

#ifdef __cplusplus
}
#endif
#endif
