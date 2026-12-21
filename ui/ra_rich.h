/*
 * ra_rich.h — F5 styled sentences with the fonts the app already has.
 *
 * No new font data. A styled character is drawn through a wrapper font that
 * derives its glyph from the regular face at draw time:
 *   italic      the glyph sheared about its baseline (1:5, about 11 degrees)
 *   bold        the glyph smeared one pixel right (one pixel wider advance)
 *   small caps  a lowercase letter drawn as its capital at 4/5 size
 *   sup / sub   the glyph at 5/8 size, raised or lowered
 * The row's text is a composed copy of the plain line in which styled
 * characters are moved to private codepoints (U+F0000 + style plane + cp);
 * the wrapper answers for those and falls back to the regular face for every
 * other character. LVGL lays out and draws the label as usual, so one
 * label per sentence, the measured height and the highlight are unchanged.
 * Break characters (space , . ; : - _ ) ] }) stay plain so lines wrap where
 * a plain sentence would.
 */
#ifndef RA_RICH_H_INCLUDED
#define RA_RICH_H_INCLUDED

#include "lvgl.h"
#include "ra_rich_map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RA_RICH_COMPOSE_CAP   4096   /* composed row text (longest real line 897 B, x4 worst case) */
#define RA_RICH_INDENT_QUOTE  12
#define RA_RICH_INDENT_LIST   14     /* per nesting level; also the least hanging indent */
#define RA_RICH_INDENT_CELL   12     /* stacked cells (a table too wide): cells after the first */
#define RA_RICH_CELL_PAD      2      /* side-by-side cell: text after its rule */
#define RA_RICH_RULE_W        2      /* left rule of a quote or table cell */
#define RA_RICH_MAX_COLS      8      /* td columns kept apart */
#define RA_RICH_HANG_GAP      4      /* list marker to its text */

/* How one row is drawn. */
typedef struct {
    const lv_font_t *font;   /* label font (regular, heading or wrapper) */
    int indent;              /* extra left inset, px (a list item's includes its hang) */
    int rule;                /* draw a left rule (quote / table cell) */
    int styled;              /* the text must be composed (ra_rich_compose) */
    int x, w;                /* side-by-side table cell: label left and width in the
                              * text column (w 0: the whole column) */
    int grp;                 /* its table row (cells with one grp share a band), 0 none */
    int hang;                /* list marker: drawn right-aligned in the hang (the
                              * hang px left of the text), 0 none */
    char marker[8];          /* the list marker, "" on continuation lines */
} ra_rich_row_t;

/* Row style of sentence s; plain rows get ra_font_body and no indent. */
void ra_rich_row(const ra_rich_map_t *m, int s, ra_rich_row_t *out);

/* Lay the chapter's tables and lists out for the body font: each table
 * (consecutive cell rows) gets column widths fitted to its words the way a
 * browser's auto table does (each column at least its longest word, the
 * rest shared by content), in col_w px of label space where every cell
 * also spends cell_over px (padding, rule). A table whose longest words do
 * not fit side by side stays stacked (cells inset by column; the packer
 * adds a figure of the whole table for those, docs/package-format.md).
 * Sets the list hanging indent from the widest marker. texts[0..n) are the
 * chapter's plain lines. Writes only m's layout fields; no heap. */
void ra_rich_layout(ra_rich_map_t *m, const char *const *texts, int n, int col_w, int cell_over);

/* Compose sentence s (plain text line) into out. marks (optional) receives
 * the character index of each footnote marker and refs its note row.
 * Returns the bytes written (out is NUL terminated), or -1 when the composed
 * row does not fit cap: then the row is drawn and measured as its plain line. */
int ra_rich_compose(const ra_rich_map_t *m, int s, const char *plain, char *out, int cap,
                    uint32_t *marks, uint16_t *refs, int *mark_count, int mark_cap);

/* Same, and cmap[i] (cmap_cap >= strlen(plain) + 1 entries) receives the
 * byte of out where plain byte i's character is drawn (cmap[len] = the end),
 * mark_at the byte of out where each footnote marker starts (refs_out its
 * note). A marker at plain byte i is drawn before cmap[i]. -1 as above, or
 * when the line is longer than cmap_cap - 1. */
int ra_rich_compose_map(const ra_rich_map_t *m, int s, const char *plain, char *out, int cap,
                        uint16_t *cmap, int cmap_cap, uint16_t *mark_at, uint16_t *refs_out,
                        int *mark_count, int mark_cap);

/* The wrapper font over base (one per base; static, no heap). */
const lv_font_t *ra_rich_font(const lv_font_t *base);
/* Private codepoint of cp in style flags (RA_RICH_*), or cp when kept plain. */
uint32_t ra_rich_encode(uint32_t cp, uint8_t flags);

#ifdef __cplusplus
}
#endif
#endif /* RA_RICH_H_INCLUDED */
