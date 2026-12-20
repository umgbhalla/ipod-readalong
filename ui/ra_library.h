/*
 * ra_library.h — shared LVGL Library (multi-book home) screen for ReadAlong.
 *
 * Portable LVGL 9 widget for the 240x432 iPod nano 7 panel: no SDL, no file
 * I/O, no libc printf/malloc. The host owns the book list and all persistence
 * and supplies a small callback table; the widget renders:
 *
 *   0 books   empty state (outlined book + "No books yet")
 *   1 book    hero layout (large cover + title/author/meta/progress + hint;
 *             tapping the cover or title area opens the book)
 *   2+ books  scrollable list of 88 px rows with covers
 *
 * Covers are generated deterministically from book_id (palette colour, spine,
 * cream monogram/rule). When the optional book_cover callback returns a real
 * image descriptor it is shown instead, for rows and for the hero cover.
 *
 * Layout (240x432, warm paper palette shared with ui/ra_ui.c):
 *   y   0..55  header: "Library" (ra_font_head ink) on the left; on the
 *              right the "Dark"/"Light" theme toggle when the host gives a
 *              set_theme callback, else the "N books" count
 *   y  60..60  hairline
 *   y  61..431 scrollable list (rows, hero or empty state)
 *   bottom     transient notice overlay (2 s)
 *
 * Portability: this file is copied into the NanoApps app directory by
 * app/build_nanoapp.sh alongside ra_ui.c/ra_ui.h. Only lvgl.h + stdint.h.
 */
#ifndef RA_LIBRARY_H_INCLUDED
#define RA_LIBRARY_H_INCLUDED

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_LIB_W 240
#define RA_LIB_H 432
#define RA_LIB_MAX_BOOKS 12

/* Row visual states returned by ra_library_cbs_t.book_state(). */
#define RA_LIB_STATE_NEW           0  /* never opened, no progress              */
#define RA_LIB_STATE_READING       1  /* in progress, progress bar visible      */
#define RA_LIB_STATE_FINISHED      2  /* dimmed cover, check badge, "Finished"  */
#define RA_LIB_STATE_AUDIO_MISSING 3  /* audio referenced but absent            */
#define RA_LIB_STATE_BROKEN        4  /* manifest invalid; tap shows a notice   */

typedef struct {
    void *ctx;

    /* Book list accessors. i is 0 .. book_count-1, in display order.
     * book_count may return 0..RA_LIB_MAX_BOOKS (larger values are clamped).
     * book_id is a stable string used to derive the deterministic cover
     * colour and monogram; book_title/book_author may be NULL. */
    int (*book_count)(void *ctx);
    const char *(*book_id)(void *ctx, int i);
    const char *(*book_title)(void *ctx, int i);
    const char *(*book_author)(void *ctx, int i);

    /* Reading progress in permille (0..1000), or -1 if new/unread. */
    int (*book_progress)(void *ctx, int i);

    /* One of RA_LIB_STATE_*. Unknown values are treated as NEW. */
    int (*book_state)(void *ctx, int i);

    /* Optional preformatted meta line, e.g. "42% \xC2\xB7 3h 12m left" or
     * "New \xC2\xB7 6h 26m". NULL or "" derives a line from state/progress.
     * FINISHED and BROKEN rows always show the built-in labels; for BROKEN
     * a non-empty book_meta is used as the reason in the tap notice.
     * Characters the book fonts (ui/fonts) lack are mapped to glyphs that
     * exist (U+00B7 middle dot is drawn as is; unknown marks fall back to
     * ASCII punctuation). */
    const char *(*book_meta)(void *ctx, int i);

    /* Optional real cover artwork (e.g. from the EPUB). The host owns the
     * descriptor and pixel buffer for the lifetime of the widget; the
     * callback may return a different descriptor on any refresh(), and NULL
     * falls back to the generated colour/monogram cover.
     *   hero == 0: 52x72  RGB565 lv_image_dsc_t thumbnail for list rows.
     *   hero == 1: 120x168 RGB565 lv_image_dsc_t cover for the hero layout
     *              (replaces the generated cover artwork; title, author,
     *              meta, progress and tap target stay). */
    const lv_image_dsc_t *(*book_cover)(void *ctx, int i, int hero);

    /* Tap on a row, on the hero cover, or anywhere on the hero title area.
     * For BROKEN books the widget shows a 2 s notice instead of calling
     * open_book. */
    void (*open_book)(void *ctx, int i);

    /* Optional long-press (~LVGL long_press_time). May be NULL. */
    void (*long_press_book)(void *ctx, int i);

    /* Optional trace/log hook. May be NULL. */
    void (*status)(void *ctx, const char *text);

    /* Optional global theme toggle (ui/ra_theme.h). When set, the header
     * shows a "Dark" / "Light" text button as its second column (the book
     * count leaves the header). A tap sets the theme with ra_theme_set(),
     * restyles the Library once, then calls this so the host can persist the
     * choice and restyle any other live screen (ra_ui_apply_theme). theme is
     * RA_THEME_LIGHT or RA_THEME_DARK. NULL: no toggle, count stays. */
    void (*set_theme)(void *ctx, int theme);

    /* Optional global "Figures" setting (F2). When set_figures is non-NULL a
     * bottom bar (y 388..432) shows one text button, "Figures: On" or
     * "Figures: Off", and the list ends above it. figures_on reads the current
     * value (NULL: on). A tap flips it, relabels, then calls set_figures so the
     * host can persist it; the reader applies it on the next book/chapter
     * open (markers and images are skipped when off). */
    int (*figures_on)(void *ctx);
    void (*set_figures)(void *ctx, int on);
} ra_library_cbs_t;

typedef struct ra_library ra_library_t;

/* Create the Library under `parent` (normally lv_screen_active(); NULL falls
 * back to the active screen). The callbacks table is copied. Returns NULL on
 * invalid arguments or allocation failure. The root is visible on return. */
ra_library_t *ra_library_create(lv_obj_t *parent, const ra_library_cbs_t *cbs);

/* Delete the timer and the whole widget tree, then free the instance. */
void ra_library_destroy(ra_library_t *ui);

/* Re-read the callbacks and update header, body mode, rows and hero in place.
 * Safe to call at any time; widgets are only recreated when the layout mode
 * (empty / hero / rows) changes or the book count shrinks/grows. */
void ra_library_refresh(ra_library_t *ui);

/* Show (visible != 0) or hide the root. Entering from hidden resets the list
 * scroll to the top and hiding clears any transient notice. */
void ra_library_show(ra_library_t *ui, int visible);

/* Root container (240x432). */
lv_obj_t *ra_library_root(const ra_library_t *ui);

/* Tappable entry `i` for selftest synthetic clicks (LV_EVENT_CLICKED):
 * in rows mode the row button, in hero mode the tappable hero cover (tapping
 * the title area below it does the same through the hero background). Both
 * open the book. NULL when out of range. */
lv_obj_t *ra_library_row(const ra_library_t *ui, int i);

/* Number of book entries currently rendered: 0 (empty), 1 (hero) or the
 * number of rows (2..RA_LIB_MAX_BOOKS). */
int ra_library_row_count(const ra_library_t *ui);

/* >0 if any row child extends outside its 88 px row, if a header label
 * leaves the 60 px header band, or (empty/hero) if body content leaves the
 * screen. Scrollable content below the fold is not counted as overflow. */
int ra_library_overflow_px(const ra_library_t *ui);

/* Restyle the whole Library from the current ra_theme(), once: header and
 * toast are recoloured, the body (rows / hero / empty state) is rebuilt.
 * Returns 1 if it restyled, 0 if the widget already used that palette.
 * ra_library_refresh() also calls it when the theme changed. */
int ra_library_apply_theme(ra_library_t *ui);
/* Same for the font family (F8, ra_font_family_get()): header and toast take
 * the new fonts, the body is rebuilt with the new metrics. Returns 1 if it
 * restyled. ra_library_refresh() also calls it when the family changed. */
int ra_library_apply_fonts(ra_library_t *ui);

/* Header theme toggle ("Dark" / "Light"); NULL without a set_theme cb. */
lv_obj_t *ra_library_theme_button(const ra_library_t *ui);

/* Bottom-bar "Figures: On/Off" button; NULL without a set_figures cb. */
lv_obj_t *ra_library_figures_button(const ra_library_t *ui);

/* Transient notice near the bottom of the Library (dark tinted box, cream
 * text) that hides itself after ~2 s of LVGL time. NULL or "" clears it. */
void ra_library_set_notice(ra_library_t *ui, const char *msg);

/* ---- Extra helpers (selftest / screenshots) ----------------------------- */

/* Hero cover container (tap opens, long-press opens the sheet; holds either
 * the generated cover artwork or the real cover image). NULL outside hero
 * (1 book) mode. ra_library_hero_button() is kept for existing callers and
 * returns the same tappable hero cover, since the filled primary button was
 * removed in favour of the cover/title-area tap target. */
lv_obj_t *ra_library_hero_cover(const ra_library_t *ui);
lv_obj_t *ra_library_hero_button(const ra_library_t *ui);

/* Last notice text set ("" when none). */
const char *ra_library_notice_text(const ra_library_t *ui);

/* Total LVGL objects in the widget tree under the root (incl. hidden ones). */
int ra_library_object_count(const ra_library_t *ui);

#ifdef __cplusplus
}
#endif
#endif /* RA_LIBRARY_H_INCLUDED */
