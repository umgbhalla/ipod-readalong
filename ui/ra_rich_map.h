/*
 * ra_rich_map.h — F5 rich text of one chapter (no LVGL).
 *
 * chapters/chNN.rich (optional, next to chNN.txt) has one row per styled
 * line: "text_id\tblock\truns\tnotes" (docs/package-format.md, "Rich
 * text"). chapters/chNN.notes has "k\tlabel\ttext" per footnote. The chapter
 * text itself stays plain, so text IDs and cues never change and a reader
 * without this file shows the same sentences unstyled.
 *
 * The map keeps both files in fixed buffers (no heap) and answers per
 * sentence; fields are parsed again on each call (a bound row asks once).
 */
#ifndef RA_RICH_MAP_H_INCLUDED
#define RA_RICH_MAP_H_INCLUDED

#include "readalong.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_RICH_BUF_CAP     8192    /* .rich bytes kept (largest real chapter: 4.3 KB) */
#define RA_RICH_NOTES_CAP   4096    /* .notes bytes kept (largest real chapter: 2.6 KB) */
#define RA_RICH_MAX_ROWS    640
#define RA_RICH_MAX_NOTES   96
#define RA_RICH_MAX_RUNS    24      /* runs used per line; more are dropped */
#define RA_RICH_MAX_REFS    4       /* footnote markers per line */

/* Style bits of a run (packer flags i, b, c, p, u). */
#define RA_RICH_ITALIC      0x01
#define RA_RICH_BOLD        0x02
#define RA_RICH_SMALLCAPS   0x04
#define RA_RICH_SUP         0x08
#define RA_RICH_SUB         0x10

typedef struct {
    uint8_t heading;      /* 0, or 1..3 */
    uint8_t quote;        /* block quote / indented block */
    uint8_t list_depth;   /* 0 = not a list item, else 1..3 */
    uint8_t cell;         /* table cell: 1 + column (0 = not a cell) */
    uint8_t cell_row0;    /* the first cell of its table row */
    uint16_t cell_tr;     /* table row (td=row:col), meaningful when cell != 0 */
    char marker[8];       /* list marker on the item's first line ("•", "3."), else "" */
} ra_rich_block_t;

typedef struct {
    uint16_t a, b;        /* byte range [a, b) of the plain line */
    uint8_t flags;
} ra_rich_run_t;

typedef struct {
    uint16_t at;          /* byte offset in the plain line: the marker goes before it */
    uint16_t note;        /* 1-based row of the .notes file */
} ra_rich_ref_t;

typedef struct ra_rich_map {
    int rows, notes;
    uint32_t key[RA_RICH_MAX_ROWS];         /* FNV of the line (text_id suffix) */
    uint16_t at[RA_RICH_MAX_ROWS];          /* offset of the row's block field in buf */
    uint16_t row_of[RA_MAX_SENTENCES];      /* row + 1 for a sentence, 0 = plain */
    uint16_t note_at[RA_RICH_MAX_NOTES];    /* offset of the label field in nbuf */
    /* Layout of the bound chapter at the current body font (ra_rich_layout,
     * ui/ra_rich.c): a table cell placed side by side has its column's left
     * edge and width in the text column (cell_w 0 = stacked, the table is too
     * wide) and the id of its table row (cells sharing one sit side by side);
     * list_hang is the hanging indent of list items (marker + gap), px. */
    uint8_t cell_x[RA_RICH_MAX_ROWS];
    uint8_t cell_w[RA_RICH_MAX_ROWS];
    uint16_t cell_grp[RA_RICH_MAX_ROWS];
    uint8_t list_hang;
    char buf[RA_RICH_BUF_CAP];
    char nbuf[RA_RICH_NOTES_CAP];
} ra_rich_map_t;

void ra_rich_map_reset(ra_rich_map_t *m);
/* Take a whole .rich / .notes file (copied, NUL-terminated or len bytes).
 * Bad rows are skipped. Return the rows kept. */
int ra_rich_map_load(ra_rich_map_t *m, const char *rich, int len);
int ra_rich_map_load_notes(ra_rich_map_t *m, const char *notes, int len);
/* Record that sentence s of chapter chapter_id has the plain text line. */
void ra_rich_map_bind(ra_rich_map_t *m, const char *chapter_id, const char *line, int s);
/* 1 when sentence s has a rich row (m may be NULL). */
int ra_rich_has(const ra_rich_map_t *m, int s);
/* Block kind of sentence s; 0 (and a zeroed block) when it has none. */
int ra_rich_block(const ra_rich_map_t *m, int s, ra_rich_block_t *out);
/* Runs / footnote refs of sentence s, in order; the count written. */
int ra_rich_runs(const ra_rich_map_t *m, int s, ra_rich_run_t *out, int cap);
int ra_rich_refs(const ra_rich_map_t *m, int s, ra_rich_ref_t *out, int cap);
/* Footnote k (1-based): its label and text (pointers into the map), 0 if none. */
int ra_rich_note(const ra_rich_map_t *m, int k, const char **label, const char **text);
/* "chapters/ch01.txt" -> "chapters/ch01.rich" / ".notes". 0 when it does not fit. */
int ra_rich_path_for_text(const char *text_rel, const char *ext, char *out, int cap);

#ifdef __cplusplus
}
#endif
#endif /* RA_RICH_MAP_H_INCLUDED */
