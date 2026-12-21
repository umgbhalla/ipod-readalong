/*
 * ra_library.h — shared LVGL Library (multi-book home) screen for ReadAlong.
 *
 * Portable LVGL 9 widget for the 240x432 iPod nano 7 panel: no SDL, no file
 * I/O, no libc printf/malloc. The host owns the book list and all persistence
 * and supplies a small callback table; the widget renders:
 *
 *   0 books   empty state (a book drawing, "No books yet", where to copy them)
 *   1+ books  always rows (pitch 126), one design: beside the cover 44 x 62
 *             the title on up to two lines and the meta line; under it,
 *             full width 16..224, the author and the resume snippet when the
 *             book has one, then the 2 px progress line; chevron on the cover
 *             line. Cut text ends in a real "…".
 *
 * Layout (docs/ux/polish-spec.md section 10):
 *   y   0..44  top bar: "Library" centred on the screen in 64..176 (Inter SemiBold 20);
 *              gear 196..240 when the host gives open_settings
 *   y  52..    the list (8 px below the bar), finger scroll only. While a
 *              book is loaded mid-book its own row is the top row, marked
 *              (tint, 4 px bar, now_reading + "Ch 3 · Playing"); its tap
 *              returns to the Reader without reloading
 *   376..424   transient toast (2 s), not a target; the list ends at 368
 *              while it shows, so a tap on it never opens a row
 *
 * Covers are generated deterministically from book_id (palette colour, spine,
 * cream monogram/rule) unless book_cover returns a real 44 x 62 RGB565 image.
 * Marquee: one-shot, on a 600 ms still hold of a row (the one hold time on
 * every screen), never while narration plays.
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

    /* Optional: 1 when book i has no recording and the iPod voice reads it
     * (a "narration": "vocalizer" package). Its meta line then carries the
     * voice badge (RA_ICON_VOICE) and says "iPod voice" instead of "New". */
    int (*book_voice)(void *ctx, int i);

    /* Optional real cover (44 x 62 RGB565 lv_image_dsc_t; hero is always 0
     * now). The host owns the descriptor; NULL falls back to the generated
     * cover. */
    const lv_image_dsc_t *(*book_cover)(void *ctx, int i, int hero);

    /* Optional resume snippet of book i (the start of the sentence it was
     * left at, saved with the position): shown in curly quotes as the row's
     * third line on the last-read book (book_last_read). NULL / "" shows the
     * author. */
    const char *(*book_snippet)(void *ctx, int i);
    /* Optional index of the last-read book (-1 none). */
    int (*book_last_read)(void *ctx);

    /* Optional "Now reading" row: returns the loaded book's index while a
     * book is loaded and narration is playing or paused mid-book, else -1.
     * *chapter is its 0-based chapter, *playing its play state. */
    int (*now_reading)(void *ctx, int *chapter, int *playing);
    /* Tap on the Now reading row: back to the Reader without reloading. */
    void (*resume_reader)(void *ctx);

    /* Tap on a row. For BROKEN books the widget shows a 2 s notice instead of
     * calling open_book. A press that travelled 10 px or more at any point
     * (even if it came back) never opens. */
    void (*open_book)(void *ctx, int i);

    /* Optional long-press (600 ms still): the row also runs its one-shot marquee. */
    void (*long_press_book)(void *ctx, int i);

    /* Optional trace/log hook. May be NULL. */
    void (*status)(void *ctx, const char *text);

    /* Optional gear in the top bar: open the Settings panel (ra_setpanel.h)
     * over the Library. NULL: no gear. */
    void (*open_settings)(void *ctx);

    /* Optional F11c swipe out to Home: a right drag from the left edge
     * (x < RA_LIB_EDGE_PX) slides the Library off with the finger over the
     * Home picture (ra_trans_set_home); past 1/3 or a fling calls go_home
     * once (hb_app_request_home: 1 when queued; 0 springs back). Portrait
     * only: never offered on a display that is not 240 wide. With
     * Transitions set to Instant a release past 1/3 just calls it. NULL: no
     * gesture (the Home key still exits). */
    int (*go_home)(void *ctx);
} ra_library_cbs_t;

#define RA_LIB_EDGE_PX 16

typedef struct ra_library ra_library_t;

/* Create the Library under `parent` (normally lv_screen_active(); NULL falls
 * back to the active screen). The callbacks table is copied. Returns NULL on
 * invalid arguments or allocation failure. The root is visible on return. */
ra_library_t *ra_library_create(lv_obj_t *parent, const ra_library_cbs_t *cbs);

/* Delete the timer and the whole widget tree, then free the instance. */
void ra_library_destroy(ra_library_t *ui);

/* Re-read the callbacks and update the Now reading row and the book rows in
 * place. Safe to call at any time; widgets are only created or deleted when
 * the body mode (empty / rows) or the book count changes. */
void ra_library_refresh(ra_library_t *ui);

/* Poll the loaded book while its reader is hidden. Return 1 only when
 * the visible Now reading row changed. */
int ra_library_update_playback(ra_library_t *ui);

/* Under the host's full-screen Settings panel (rule 4): 1 hides the bar
 * and the list (no hits, no redraws beneath the panel), 0 shows them.
 * ra_library_show(ui, 1) uncovers too. */
void ra_library_set_covered(ra_library_t *ui, int covered);
int ra_library_covered(const ra_library_t *ui);

/* What happened, then what to do: the toast for a book that cannot open. */
#define RA_LIB_BROKEN_NOTICE "Book files are missing\nCopy its folder again"

/* Show (visible != 0) or hide the root. Entering from hidden resets the list
 * scroll to the top and hiding clears any transient notice. */
void ra_library_show(ra_library_t *ui, int visible);
int ra_library_busy(const ra_library_t *ui);
/* Show over the narrating reader when there has been no catalog scan
 * and only the playing book's saved position can have changed. */
void ra_library_show_playback(ra_library_t *ui);

/* Root container (240x432). */
lv_obj_t *ra_library_root(const ra_library_t *ui);
/* The header's back arrow (Home), NULL without go_home. */
lv_obj_t *ra_library_back_button(const ra_library_t *ui);
/* F13: build the screen again at the layout's size (ui/ra_layout.h) after a
 * rotation. 1 when it changed. */
int ra_library_set_layout(ra_library_t *ui);

/* Row of book i (selftest synthetic clicks). NULL when out of range. */
lv_obj_t *ra_library_row(const ra_library_t *ui, int i);
/* The Now reading row: the loaded book's own row while it is marked at
 * the top (NULL otherwise). */
lv_obj_t *ra_library_now_row(const ra_library_t *ui);

/* Number of book rows rendered (0 for the empty state). */
int ra_library_row_count(const ra_library_t *ui);

/* >0 if any row child extends outside its row, if a top bar child leaves
 * the 44 px bar, or the empty state leaves the screen. */
int ra_library_overflow_px(const ra_library_t *ui);

/* Apply changed colors and fonts in place. Each call returns 1 if it
 * made a change. ra_library_refresh() also applies both on entry. */
int ra_library_apply_theme(ra_library_t *ui);
int ra_library_apply_fonts(ra_library_t *ui);

/* Top bar gear (opens Settings); NULL without an open_settings cb. */
lv_obj_t *ra_library_settings_button(const ra_library_t *ui);
/* 1 while a row title runs its one-shot marquee. */
int ra_library_marquee_running(const ra_library_t *ui);

/* F11c: Home requests made from the left-edge swipe (accepted or not). */
uint32_t ra_library_home_requests(const ra_library_t *ui);

/* Transient toast 16..224 x 376..424 (toast_bg, toast_ink) that hides
 * itself after ~2 s of LVGL time. NULL or "" clears it. */
void ra_library_set_notice(ra_library_t *ui, const char *msg);

/* ---- Extra helpers (selftest / screenshots) ----------------------------- */

/* Last notice text set ("" when none). */
const char *ra_library_notice_text(const ra_library_t *ui);

/* Total LVGL objects in the widget tree under the root (incl. hidden ones). */
int ra_library_object_count(const ra_library_t *ui);

/* Cover monogram: first letters of the first two significant words of the
 * title ("The Keeper’s Lantern" -> "KL"; an apostrophe stays in its word). */
void ra_library_monogram(const char *title, const char *id, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* RA_LIBRARY_H_INCLUDED */
