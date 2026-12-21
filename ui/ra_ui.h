/*
 * ra_ui.h — shared LVGL reader UI for ReadAlong (portable, no SDL / no file I/O).
 *
 * The UI owns the ra_state_t session state and renders it with real LVGL
 * widgets (labels, buttons, bar, flex containers, scrollable chapter list).
 * The host supplies a small callback table for things the UI must not do
 * itself: seeking the audio backend, play/pause, persistence, and switching
 * chapters. The host feeds authoritative media snapshots via ra_ui_update()
 * at ~10 Hz; the UI never invents a playhead from a wall timer.
 *
 * Layout is a fixed 240x432 (iPod nano 7 panel) with a warm paper palette;
 * docs/ux/polish-spec.md is the exact design (sections 6-9, 13, 14).
 */
#ifndef RA_UI_H_INCLUDED
#define RA_UI_H_INCLUDED

#include "lvgl.h"
#include "readalong.h"
#include "ra_theme.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_UI_W 240
#define RA_UI_H 432

/* Geometry (docs/ux/polish-spec.md section 7.1), 240 x 432:
 *   top bar      0..44   Back "Library" 0..80 | Contents 88..188 | gear 196..240
 *                        (panel titles elsewhere: centred on the screen in 64..176)
 *   text        52..376  ONE target 0..240 wide: taps resolve by y alone
 *                        (sentences own the full width); text is set in
 *                        16..224 (16 px side margins, 208 px column). F12:
 *                        a viewport on the chapter's continuous column,
 *                        scrolled vertically by the finger.
 *   status strip 384..432 two fixed targets: A play/pause 0..48, B slot 56..240
 * Every tappable control is at least 44 x 44 with 8 px between neighbours;
 * list rows are the stated exception. */
#define RA_UI_HEADER_H          44
/* F13 landscape (docs/ux/landscape-spec.md Rev 3/4): 432 x 240, text page
 * 0..408, the 24 px state rail 408..432 (play-state dot, chapter progress
 * line, the now-reading glyph after browsing away). A tap on the rail opens
 * the drawer (Contents) or, while browsing away, glides back to the voice;
 * a drag left from it opens the drawer; a drag down from y < 20 opens
 * Settings; the left-edge swipe is the Library, as in portrait. */
#define RA_UI_LAND_W            432
#define RA_UI_LAND_H            240
#define RA_UI_RAIL_X            408
#define RA_UI_RAIL_W            24
#define RA_UI_LAND_TOP_ZONE     20
#define RA_UI_TEXT_COL_X        16    /* text inset; the tap target spans 0..240 */
#define RA_UI_TEXT_COL_Y        12    /* Rev 4: pure text, no top bar */
#define RA_UI_TEXT_COL_W        208
#define RA_UI_TEXT_COL_H        400   /* 12 .. 412 */
/* Rev 4 state bar: L1 ledge 0..240 x 424..432 (progress line + play-state
 * dot), touch 0..240 x 412..432 (tap: drawer, or glide back while browsing;
 * drag up: drawer). */
#define RA_UI_STRIP_Y           412   /* the state bar's touch top */
#define RA_UI_STRIP_H           20
#define RA_UI_BAR_Y             424   /* the drawn ledge */
#define RA_UI_BAR_H             8
#define RA_UI_TOP_EDGE_PX       20    /* drag down from 0..20: Settings */
/* The drawer ("sheet"): the only control surface, L3, rises from the bottom.
 * It holds only what no gesture or key reaches: the chapter and progress,
 * then Contents, Bookmarks and Search rows. No Library button (the left-edge
 * swipe), no gear (the pull down from the top edge), no Play/Pause row (the
 * physical play/pause key). */
#define RA_UI_SHEET_Y           72    /* feedback 6: five rows (Library, Settings added) */
#define RA_UI_SHEET_H           (RA_UI_H - RA_UI_SHEET_Y)
#define RA_UI_SHEET_ROW_Y       212   /* Contents, Bookmarks, Search, Library, Settings rows, 44 tall, to 432 */
#define RA_UI_SHEET_ROW_H       44
#define RA_UI_SHEET_IDLE_MS     6000
#define RA_UI_BAND_MS           4000
#define RA_UI_BAND_Y            352   /* the error band 12..228 x 352..412 */
#define RA_UI_TOAST_Y           332   /* notices: an L4 pill 332..364, above the status pill */
#define RA_UI_PILL_Y            376   /* the floating status pill 376..416 */
#define RA_UI_FADE_TOP          24    /* text fades under the top inset 12..36 */
#define RA_UI_FADE_BOTTOM       56    /* into solid paper above the status pill shadow */
#define RA_UI_SIDE_MARGIN       16    /* paper beside the text; part of the column target */
#define RA_UI_TARGET_GAP        8
#define RA_UI_MARK_BAR_X        8     /* 4 px current-sentence bar 8..12 */
#define RA_UI_MARK_BAR_W        4
#define RA_UI_WORD_BAR_H        2   /* spoken-word underline thickness */
#define RA_UI_WORD_BAR_GAP      1   /* its top below the baseline */
/* Strip errors (7.5 state 1): line 1 says what is wrong, line 2 what still
 * works. Each fits B's 144 px. */
#define RA_UI_ERR_WRONG_AUDIO   "Audio doesn't match"
#define RA_UI_ERR_NO_AUDIO      "No audio found"
#define RA_UI_ERR_TEXT_ONLY     "Text only, no sound"
/* Contents bookmark row after a 600 ms hold (section 8). */
/* Bookmark removal (expectation-spec, components.md 3.9 / 3.7): a hold on a
 * bookmarked sentence removes it; the notice offers Undo for RA_UI_UNDO_MS.
 * In Contents a swipe left or a hold on a bookmark row reveals Delete. */
#define RA_UI_BM_REMOVED        "Bookmark removed"
#define RA_UI_BM_RESTORED       "Bookmark restored"
#define RA_UI_UNDO_TEXT         "Undo"
#define RA_UI_BM_DELETE_TEXT    "Delete"
#define RA_UI_UNDO_MS           4000
#define RA_UI_BM_REVEAL_MS      4000

/* Gestures (section 13). One press is classified by how far the finger
 * travelled from where it went down:
 *   < RA_UI_TAP_SLOP, released before RA_UI_LONG_PRESS_MS   tap
 *   < RA_UI_TAP_SLOP, held RA_UI_LONG_PRESS_MS              hold (no tap after)
 *   RA_UI_TAP_SLOP .. RA_UI_SWIPE_MIN_PX                    nothing at all
 *   >= RA_UI_SWIPE_MIN_PX within RA_UI_SWIPE_MAX_MS          swipe (dominant axis)
 * A right swipe that starts at x < RA_UI_EDGE_PX and travels at least
 * RA_UI_EDGE_TRAVEL opens the Library (or closes a panel). A swipe up that
 * starts on the strip opens Contents, a swipe down that starts on the top
 * bar opens Settings. F12: there are no sideways pages; an up or down drag
 * that starts on the text scrolls the column (below). */
#define RA_UI_TAP_SLOP          10
#define RA_UI_SWIPE_MIN_PX      40
#define RA_UI_EDGE_PX           16
#define RA_UI_EDGE_TRAVEL       60
#define RA_UI_SWIPE_MAX_MS      1000
#define RA_UI_LONG_PRESS_MS     600
#define RA_UI_HIT_BAND          8     /* a tap within 8 px of a sentence picks it */
#define RA_UI_MIN_TAP_PX        44    /* a sentence shorter than this gets a band this tall */
#define RA_UI_HIT_EXT_MAX       10    /* how far that band reaches past a one-line box (>= 24 px) */
#define RA_UI_NOTICE_MS         2500
#define RA_UI_BACK_TO_MS        5000
#define RA_UI_RESUMED_MS        3000
#define RA_UI_COL_PAD_V         2
/* The pill's field in the portrait column view (text stops above it while a
 * pill shows) and the paper a scrolling column ends with, so its last
 * sentence can sit above the pill (a resumed or followed end is never under
 * it). ra_ui.c works both out from the current geometry (landscape too). */
#define RA_UI_PILL_FIELD        (RA_UI_TOAST_Y - RA_UI_TEXT_COL_Y - 6)
#define RA_UI_COL_TAIL          (RA_UI_TEXT_COL_H - RA_UI_PILL_FIELD)
/* The core's page map groups whole items into chunks of this height (F12:
 * only follow bookkeeping and positions use pages; nothing is split). */
#define RA_UI_PAGE_BUDGET       (RA_UI_TEXT_COL_H - 2 * RA_UI_COL_PAD_V)

/* F12 vertical scrolling reader. The chapter is one continuous column of
 * rows (sentences, figure rows, inline image rows) at the heights the
 * layout pass measured. Only rows in view own a label: at most
 * RA_UI_MAX_LIVE_ROWS pooled labels exist whatever the chapter length.
 *  - drag: the column tracks the finger after RA_UI_TAP_SLOP (vertical);
 *    past either end it rubber-bands up to RA_UI_OVERSCROLL_MAX;
 *  - release: a flick (>= RA_UI_FLING_MIN_PX_S) flies on with friction
 *    RA_UI_SCROLL_FRICTION per mille per ms, an overscroll springs back in
 *    RA_UI_BOUNCE_MS; a finger on a moving column stops it (no tap);
 *  - follow keeps the spoken sentence's top in the upper third
 *    (RA_UI_FOLLOW_ZONE): when it leaves, a RA_UI_GLIDE_MS ease-out puts it
 *    RA_UI_FOLLOW_TOP below the top bar (a long sentence follows its
 *    spoken line); far moves, the Instant setting and a low audio lead
 *    jump;
 *  - a drag pauses follow; strip B then reads "Now reading" with a chevron
 *    toward the spoken sentence and a tap glides back. A drag that leaves
 *    the spoken sentence in full view keeps following;
 *  - no motion past an end (no bounce) and no glides while the audio lead
 *    (ra_trans_env lead_ms) is below RA_TR_MIN_LEAD_MS.
 * Every scroll episode ends with the env trace
 *   RASCROLL a = frames | worst frame gap ms << 16, b = ms | kind << 28
 *   RASCRLD  a = lowest audio lead ms (0xffffffff none), b = distance px
 * (kind RA_UI_SCROLL_FINGER or RA_UI_SCROLL_GLIDE). */
#define RA_UI_MAX_LIVE_ROWS     24    /* block rows (figures, inline images) */
#define RA_UI_MAX_LIVE_LINES    40    /* lines of flowed book text (a view holds about 20) */
#define RA_UI_FOLLOW_TOP        24
#define RA_UI_FOLLOW_ZONE       (RA_UI_TEXT_COL_H / 3)
#define RA_UI_GLIDE_MS          240
#define RA_UI_SEEK_PLAY_MS      1500  /* how long a tap-to-seek holds the play state across a chapter switch */
#define RA_UI_BOUNCE_MS         260
#define RA_UI_SNAP_MS           120   /* a rest that cut its top line eases onto it */
#define RA_UI_STRIP_REPEAT_MS   500   /* a strip tap this soon after its follow tap is the same gesture */
#define RA_UI_OVERSCROLL_MAX    64
#define RA_UI_FLING_MIN_PX_S    150
#define RA_UI_FLING_MAX_PX_S    6000
#define RA_UI_SCROLL_STOP_PX_S  60   /* below a pixel per display tick */
#define RA_UI_BOUNCE_V          120
#define RA_UI_SCROLL_FRICTION   2
#define RA_UI_SCROLLBAR_X       236
#define RA_UI_SCROLLBAR_W       3
#define RA_UI_SCROLLBAR_MIN_H   24
#define RA_UI_SCROLL_FINGER     1
#define RA_UI_SCROLL_GLIDE      2
#define RA_UI_SENT_PAD_H        4     /* text 20..220, tint 16..224 */
#define RA_UI_SENT_PAD_V        4
#define RA_UI_SENT_TEXT_W       (RA_UI_TEXT_COL_W - 2 * RA_UI_SENT_PAD_H)
#define RA_UI_FIG_ICON_W        20    /* figure row: 16 px icon + 4 px before "Figure N" */
#define RA_UI_FIG_ROW_H         44    /* figure row: one line, a full 44 px target */
#define RA_UI_FIG_CHEV_W        20    /* figure row: 16 px chevron at the right + 4 px */
#define RA_UI_MAX_FIGURES       64    /* Contents Figures section rows */
#define RA_UI_SENT_GAP          2
#define RA_UI_PARA_EXTRA        5
#define RA_UI_SENT_RADIUS       0
/* Paragraph flow: the spoken sentence's tint is a run behind exactly its
 * glyphs on each line it is on, r_s corners, 3 px past the glyphs. */
#define RA_UI_RUN_RADIUS        4
#define RA_UI_RUN_PAD_H         3
#define RA_UI_TEXT_LINE_SPACE   3
#define RA_UI_PAGE_ZONE_W       16
#define RA_UI_MAX_BOOKMARKS     16
/* Contents chapter rows: pitch 58 (57 + rule); the title label is child 3
 * (after the current bar, the number and the now_reading icon). */
#define RA_UI_CONTENTS_ROW_H        72    /* two-line chapter titles */
#define RA_UI_BOOKMARK_ROW_H        58
#define RA_UI_CONTENTS_TITLE_CHILD  3

#define RA_UI_MAX_CHAPTER_BUTTONS RA_MAX_CHAPTERS

struct ra_ui_figure_info;

typedef struct {
    void *ctx;

    /* Ask the host to seek the backend. The UI has already applied the core
     * state request (ra_state_tap_sentence / ra_state_rewind_15). The host must
     * seek, read back a fresh snapshot and feed it through ra_ui_update(). */
    void (*seek)(void *ctx, int32_t target_ms);
    void (*speak)(void *ctx, int sentence);

    /* Ask the host to pause (0) or resume (1). The host updates the backend
     * and feeds ra_ui_update() with a fresh snapshot. */
    void (*set_playing)(void *ctx, int playing);

    /* Persist the listening position. reason is "pause", "bookmark",
     * "chapter_change" or "quit". */
    void (*save_position)(void *ctx, const char *reason);

    /* Chapter list accessors (static for the lifetime of the UI). */
    int (*chapter_count)(void *ctx);
    /* Optional: the local hour 0..23 (Theme Auto), -1 without a clock. */
    int (*clock_hour)(void *ctx);
    const char *(*chapter_title)(void *ctx, int index);
    int (*current_chapter)(void *ctx);

    /* Switch to chapter `index`. The host saves the old position, loads the
     * new chapter, seeks the backend, paginates, and calls ra_ui_open_chapter()
     * again on this same UI instance. */
    void (*switch_chapter)(void *ctx, int index);

    /* Optional trace/log hook. */
    void (*status)(void *ctx, const char *text);

    /* Optional: top-bar "Library" button in on-demand chrome. */
    void (*exit_to_library)(void *ctx);
    /* Optional (F13): the reader is in landscape and is about to show a
     * screen that only has a portrait layout (Contents, Settings). The host
     * rotates the display to portrait and calls ra_ui_set_layout(ui,
     * RA_LAYOUT_PORTRAIT) before returning. NULL: the UI switches its own
     * layout (a host whose display never rotates). */
    void (*need_portrait)(void *ctx);

    /* Optional (F2): a figure marker line was tapped. slot is the chapter's
     * figure index (figure_slot[sentence] - 1, see ra_ui_open_opts_t). The
     * host opens its figure viewer (ui/ra_figure.h) on top of the reader and
     * loads the pixels on demand. A marker never seeks. */
    void (*open_figure)(void *ctx, int slot, int sentence);

    /* Optional: a choice in the Settings panel changed (what = RA_UI_SET_*).
     * The UI already holds the new values and, for the theme, has already
     * called ra_theme_set() and restyled itself. The host persists s to
     * settings.cfg and applies what it owns: speed to the audio engine,
     * figures to the next chapter load, the theme to its other screens. */
    void (*settings_changed)(void *ctx, const ra_settings_t *s, int what);

    /* Optional trace hook: a swipe was recognised and acted on (action =
     * RA_UI_SWIPE_*, path = RA_UI_SWIPE_PATH_*), called before the action. */
    void (*swiped)(void *ctx, int action, int path);

    /* Optional: chapter length in ms for the Contents second line ("18:02",
     * "12:40 left · 22%"); -1 or NULL hides the time. */
    int32_t (*chapter_duration_ms)(void *ctx, int index);

    /* Optional: the bookmark list changed (a hold on a sentence added one,
     * Contents removed one). The host persists ra_ui_bookmarks(). */
    void (*bookmarks_changed)(void *ctx);

    /* Optional (F11): the Library's root object, hidden behind the reader,
     * for the one snapshot of the Library a left-edge slide shows under the
     * reader. NULL (or a NULL result): that swipe stays instant. */
    lv_obj_t *(*library_root)(void *ctx);

    /* Optional: the Contents "Figures" section (below the chapters, above
     * Bookmarks) lists every figure of the book in reading order. The
     * section is hidden while figure_count returns 0 (or is NULL).
     * figure_info fills row i and returns 0, or -1 to leave it out;
     * open_book_figure opens the viewer on figure i (the reader stays where
     * it is; closing the viewer returns to the reader). A host that learns
     * its list in steps calls ra_ui_figures_changed() when it grows. */
    int (*figure_count)(void *ctx);
    int (*figure_info)(void *ctx, int index, struct ra_ui_figure_info *out);
    void (*open_book_figure)(void *ctx, int index);

    /* Optional (search, ui/ra_search.h): the book's search.idx bytes,
     * borrowed while the Search panel is open (NULL: the book has none and
     * Contents shows no Search entry), released on close; and line `line`
     * (0-based among chapter ch's non-empty text lines) for the result
     * rows (0 done, 1 not now, -1 unavailable). */
    const void *(*search_index)(void *ctx, uint32_t *len);
    void (*search_release)(void *ctx);
    int (*line_text)(void *ctx, int ch, int line, char *buf, int cap);

} ra_ui_callbacks_t;

/* One Contents Figures row: "Figure 3 · Ch 2" over a one-line caption. */
typedef struct ra_ui_figure_info {
    int chapter;        /* 0-based chapter index */
    int number;         /* N of the book's "[Figure N]" marker */
    char caption[64];   /* caption snippet (UTF-8), "" when the book has none */
} ra_ui_figure_info_t;

#define RA_UI_SET_THEME   1
#define RA_UI_SET_SPEED   2
#define RA_UI_SET_SLEEP   3
#define RA_UI_SET_FIGURES 4
/* 5 was the F7 key-echo motion setting (dropped). */
#define RA_UI_SET_FONT    6   /* F8: Vibes Mono / Inter */
#define RA_UI_SET_TRANS   7   /* F11: RA_TRANS_SLIDE / RA_TRANS_INSTANT */
#define RA_UI_SET_HINTS   8   /* Rev 4: a first-launch hint was seen (s->hints) */
#define RA_UI_SET_WORDS   9   /* word underline in the spoken sentence: 1 on / 0 off */
#define RA_UI_SET_ORIENT  10  /* F13: RA_ORIENT_AUTO / _PORTRAIT / _LANDSCAPE (the host rotates) */
#define RA_UI_SET_ACCENT  11  /* RA_ACCENT_BLUE / _TEAL / _INDIGO: one restyle, no relayout */

typedef enum {
    RA_UI_BTN_DRAWER_TOGGLE = 0,
    RA_UI_BTN_FOLLOW,
    RA_UI_BTN_PLAY_PAUSE,
    RA_UI_BTN_REWIND15,
    RA_UI_BTN_BOOKMARK,
    RA_UI_BTN_DRAWER_DONE,
    RA_UI_BTN_LIBRARY,          /* no widget: the left-edge swipe (ra_ui_command) */
    RA_UI_BTN_STRIP,            /* bottom status strip (FOLLOW / PLAY_PAUSE alias it) */
    RA_UI_BTN_SETTINGS,         /* no widget: the pull down from the top (ra_ui_command) */
    RA_UI_BTN_SETTINGS_DONE,
    RA_UI_BTN_SET_LIGHT,
    RA_UI_BTN_SET_DARK,
    RA_UI_BTN_SET_SPEED_HALF,
    RA_UI_BTN_SET_SPEED_1X,
    RA_UI_BTN_SET_SPEED_2X,
    RA_UI_BTN_SET_SLEEP_OFF,
    RA_UI_BTN_SET_SLEEP_15,
    RA_UI_BTN_SET_SLEEP_30,
    RA_UI_BTN_SET_SLEEP_60,
    RA_UI_BTN_SET_FIG_ON,
    RA_UI_BTN_SET_FIG_OFF,
    RA_UI_BTN_SET_FONT_VIBES,   /* F8: Vibes Mono (default) */
    RA_UI_BTN_SET_FONT_INTER,   /* F8: Inter */
    RA_UI_BTN_SET_TRANS_SLIDE,  /* F11: interactive slide (default) */
    RA_UI_BTN_SET_TRANS_INSTANT,/* F11: instant switch */
    RA_UI_BTN_SET_WORDS_ON,     /* word underline on (default) */
    RA_UI_BTN_SET_WORDS_OFF,
    RA_UI_BTN_SET_ORIENT_AUTO,  /* F13: Orientation Auto (default) */
    RA_UI_BTN_SET_ORIENT_PORTRAIT,
    RA_UI_BTN_SET_ORIENT_LANDSCAPE,
    RA_UI_BTN_SET_AUTO,         /* Theme: Auto (Dark 20:00..07:00 by the clock) */
    RA_UI_BTN_SET_ACCENT_BLUE,  /* Accent: Blue, Teal, Indigo (components.md 5) */
    RA_UI_BTN_SET_ACCENT_TEAL,
    RA_UI_BTN_SET_ACCENT_INDIGO,
    RA_UI_BTN_STRIP_A,          /* = RA_UI_BTN_PLAY_PAUSE (no widget: the play/pause key) */
    RA_UI_BTN_BOOKMARK_LIST,    /* the drawer's Bookmarks row (Contents at Bookmarks) */
    RA_UI_BTN_SEARCH,           /* the drawer's Search row: the Search panel */
    RA_UI_BTN_BOOKMARK_ROW0,    /* Contents bookmark rows (RA_UI_MAX_BOOKMARKS) */
    RA_UI_BTN_BOOKMARK_TAG0 = RA_UI_BTN_BOOKMARK_ROW0 + RA_UI_MAX_BOOKMARKS, /* their note chips */
    RA_UI_BTN_FIGURE_ROW0 = RA_UI_BTN_BOOKMARK_TAG0 + RA_UI_MAX_BOOKMARKS, /* Contents figure rows */
    RA_UI_BTN_CHAPTER_BASE = RA_UI_BTN_FIGURE_ROW0 + RA_UI_MAX_FIGURES,
    RA_UI_BTN_COUNT = RA_UI_BTN_CHAPTER_BASE + RA_UI_MAX_CHAPTER_BUTTONS
} ra_ui_button_id_t;

typedef struct {
    const char *book_title;
    const char *chapter_id;
    const char *audio_id;       /* audio id currently reported by backend; NULL = none */
    int32_t media_ms;
    int playing;
    int start_following;
    /* Optional (F2), borrowed like texts: per sentence 0 = text, k + 1 =
     * marker line of the chapter's figure k. Markers render as one 44 px
     * tappable row (figure icon, "Figure N", chevron, tinted with a rule),
     * are paginated as one item, never highlight and open the viewer. */
    const uint8_t *figure_slot;
    /* Optional, borrowed: the chapter's inline images (ui/ra_inline.h).
     * "[Image K]" lines listed there render as image rows of their own
     * height; they are not sentences (no highlight, taps ignored). */
    const struct ra_inline_map *inline_map;
    /* Optional, borrowed (F5): the chapter's rich sidecar (ui/ra_rich_map.h).
     * Styled lines draw with synthetic italic/bold/small caps/sup, headings
     * in the heading face, quotes/lists/cells inset with a rule; footnote
     * markers open a note sheet on tap. NULL = every line plain. */
    const struct ra_rich_map *rich;
} ra_ui_open_opts_t;

typedef struct ra_ui ra_ui_t;

/* Create the UI tree under `parent` (normally lv_screen_active()). The
 * callbacks table is copied. Chapter titles are read through the callbacks
 * here, so the host must have its package loaded first. */
ra_ui_t *ra_ui_create(lv_obj_t *parent, const ra_ui_callbacks_t *cbs);
void ra_ui_destroy(ra_ui_t *ui);

/* Paginate a finished chapter using real LVGL text metrics (ra_font_body, the current family).
 * texts[i] is sentence i; para_start[i] (may be NULL) marks a paragraph start.
 * Each sentence maps to its first page. Returns 0 or a negative core error code.
 * *out_max_used_px (optional) receives the tallest page content height. */
int ra_ui_paginate(ra_chapter_t *ch, const char *const *texts,
                   const uint8_t *para_start, int *out_max_used_px);
/* Supply the same marker map as ra_ui_open_opts_t for illustrated text.
 * For incremental pagination set scratch->figure_slot after zeroing it. */
int ra_ui_paginate_with_figures(ra_chapter_t *ch, const char *const *texts,
                                const uint8_t *para_start, const uint8_t *figure_slot,
                                int *out_max_used_px);
/* Same, with inline image rows (ui/ra_inline.h; NULL = none). */
int ra_ui_paginate_ex(ra_chapter_t *ch, const char *const *texts,
                      const uint8_t *para_start, const uint8_t *figure_slot,
                      const struct ra_inline_map *inline_map, int *out_max_used_px);
/* Same, with the F5 rich sidecar (NULL = plain). */
int ra_ui_paginate_rich(ra_chapter_t *ch, const char *const *texts,
                        const uint8_t *para_start, const uint8_t *figure_slot,
                        const struct ra_inline_map *inline_map, const struct ra_rich_map *rich,
                        int *out_max_used_px);
/* F5 footnotes: open note k (1-based) of the bound chapter in the note sheet,
 * close it, query it. A host calls ra_ui_close_note on Back. */
int ra_ui_open_note(ra_ui_t *ui, int note);
void ra_ui_close_note(ra_ui_t *ui);
int ra_ui_note_open(const ra_ui_t *ui);
uint32_t ra_ui_note_opens(const ra_ui_t *ui);
lv_obj_t *ra_ui_note_sheet(const ra_ui_t *ui);   /* NULL until first opened */
/* Screen point of footnote marker k of a sentence on screen; 0 if none. */
int ra_ui_note_marker_point(const ra_ui_t *ui, int sentence, int k, lv_point_t *out, int *note);
/* Same page map, one slice per call. Zero scratch at the start and after
 * a font or text change. Returns 1 for more, 0 on success, negative on error. */
int ra_ui_paginate_step(ra_chapter_t *ch, const char *const *texts,
                        const uint8_t *para_start, ra_pagination_t *scratch);
/* The one-shot paginate calls' scratch: a static, or with
 * RA_UI_EXTERNAL_SCRATCH a block the app sets (NULL: they return -1). */
uint32_t ra_ui_scratch_bytes(void);
void ra_ui_set_scratch(void *buf);

/* First / last sentence with text on a page. A sentence split over pages
 * (F10) is on both. Returns -1 for an invalid page. */
int ra_ui_first_sentence_on_page(const ra_chapter_t *ch, int page);
/* Balanced line breaks for book text (Good Rag, docs/research/good-rag.md):
 * on by default; takes effect at the next chapter layout. */
void ra_ui_set_rag(int on);
int ra_ui_rag(void);
int ra_ui_last_sentence_on_page(const ra_chapter_t *ch, int page);

/* Bind a chapter to the UI, open the session state at media_ms/audio_id, and
 * render it. `texts` and `para_start` are borrowed (must outlive the chapter
 * binding). */
void ra_ui_open_chapter(ra_ui_t *ui, ra_chapter_t *ch,
                        const char *const *texts, const uint8_t *para_start,
                        const ra_ui_open_opts_t *opts);

/* Text-only mode. No time cues are inferred from the sentence number. */
void ra_ui_speech(ra_ui_t *ui, int sentence, int playing, int preparing, int ended);

/* Feed one authoritative snapshot (audio id, media time, playing flag).
 * Calls ra_state_update() and refreshes widgets. Returns RA_CHANGE_* mask. */
uint32_t ra_ui_update(ra_ui_t *ui, const char *audio_id, int32_t media_ms,
                      int playing);

/* Scroll the column by delta screens (one view less a line each), without
 * motion; pauses follow like a drag (does not seek). Returns RA_CHANGE_*. */
uint32_t ra_ui_browse(ra_ui_t *ui, int delta);
/* Glide back to the spoken sentence and re-enable follow (no-op under
 * wrong audio). */
uint32_t ra_ui_follow(ra_ui_t *ui);

/* ---- F12 column ---------------------------------------------------------- */
/* Jump the column to offset y (clamped), as a drag that ends there. */
uint32_t ra_ui_scroll_to(ra_ui_t *ui, int32_t y);
/* Jump so the sentence's row starts at the top of the view. */
uint32_t ra_ui_scroll_to_sentence(ra_ui_t *ui, int sentence);
int32_t ra_ui_scroll_y(const ra_ui_t *ui);       /* view top in the column (px) */
int32_t ra_ui_scroll_max(const ra_ui_t *ui);
int32_t ra_ui_column_h(const ra_ui_t *ui);
int ra_ui_scroll_moving(const ra_ui_t *ui);      /* 0 still, 1 fling, 2 glide/bounce */
int ra_ui_scroll_dragging(const ra_ui_t *ui);
int ra_ui_scroll_percent(const ra_ui_t *ui);     /* the top bar's percent */
/* Row of a sentence in the column (screen y = RA_UI_TEXT_COL_Y + top - scroll). */
int32_t ra_ui_row_top(const ra_ui_t *ui, int sentence);
int ra_ui_row_height(const ra_ui_t *ui, int sentence);
int ra_ui_row_in_view(const ra_ui_t *ui, int sentence);
int ra_ui_first_visible(const ra_ui_t *ui);
int ra_ui_live_rows(const ra_ui_t *ui);          /* rows bound now (lines + block rows) */
/* Paragraph flow (column items: lines of flowed text, block rows). */
int ra_ui_live_lines(const ra_ui_t *ui);         /* text lines bound now */
int ra_ui_line_objects(const ra_ui_t *ui);       /* text line objects created (pool) */
int ra_ui_column_items(const ra_ui_t *ui);       /* items in the laid-out column */
uint32_t ra_ui_line_redraws(const ra_ui_t *ui);  /* lines redrawn for a highlight change */
/* Screen boxes of sentence s's glyph runs on the lines in view, top first
 * (what the tint covers, without its 3 px pad). Returns the count. */
int ra_ui_sentence_runs(const ra_ui_t *ui, int s, lv_area_t *out, int cap);
/* The bytes the lines in view draw for sentence s, joined (composed for a
 * styled sentence). Returns the pieces, -1 when a line of it is out of view
 * or the pieces do not cover it in order. */
int ra_ui_sentence_shown(const ra_ui_t *ui, int s, char *buf, int cap);
/* The sentence under a finger at screen (x, y): on flowed text the one
 * whose glyph run is under it (x < 0: the line's first). -1 none, -2 the
 * rows under the chapter's end. */
int ra_ui_column_hit_xy(const ra_ui_t *ui, int x, int y);
/* How the lines in view draw sentence s of flowed text: the tint behind its
 * glyph runs (RA_UI_NO_TINT none), its text colour and font. 0 when no live
 * line has a piece of it. */
#define RA_UI_NO_TINT 0xFFFFFFFFu
int ra_ui_sentence_look(const ra_ui_t *ui, int s, uint32_t *tint, uint32_t *ink, const lv_font_t **font);
/* Where the first live line holding sentence s starts its text (px from the
 * column's left: padding, block indent, rule) and its left rule's height
 * (0 none). 0 when no live line has a piece of it. */
int ra_ui_sentence_inset(const ra_ui_t *ui, int s, int *text_x, int *rule_h);
/* Screen x where plain byte b of sentence s is drawn and that line's
 * baseline y; 0 when its line is not in view. */
int ra_ui_sentence_byte_xy(const ra_ui_t *ui, int s, uint32_t byte, int *x, int *baseline);
int ra_ui_on_column_tap_xy(ra_ui_t *ui, int x, int y);
int ra_ui_live_rows_max(const ra_ui_t *ui);      /* most ever bound at once */
int ra_ui_row_objects(const ra_ui_t *ui);        /* row labels created (pool) */
lv_obj_t *ra_ui_scrollbar(const ra_ui_t *ui);
/* The fades over the text (ra_comp_edges), the status pill. */
lv_obj_t *ra_ui_edges(const ra_ui_t *ui);
lv_obj_t *ra_ui_pill(const ra_ui_t *ui);
lv_obj_t *ra_ui_mark_bar(const ra_ui_t *ui);
/* Word underline (Settings: Word underline): a 2 px mark_bar strip under
 * the spoken word of the highlighted sentence, drawn by that row's label and
 * redrawn only when the word changes. ra_ui_word_area: its screen area
 * (clipped to the text viewport), 0 when nothing is underlined.
 * ra_ui_word_index: the word (ra_word_span index), -1 when hidden.
 * moves = placements, us_* their cost (host clock, ra_trans_env now_us),
 * polls = clock reads. */
int ra_ui_word_area(const ra_ui_t *ui, lv_area_t *out);
int ra_ui_word_index(const ra_ui_t *ui);
typedef struct {
    uint32_t moves, us_max, us_total, polls;
} ra_ui_word_stats_t;
void ra_ui_word_stats(const ra_ui_t *ui, ra_ui_word_stats_t *out);
typedef struct {
    uint32_t episodes;      /* scroll episodes ended (RASCROLL traces) */
    int kind;               /* last episode: RA_UI_SCROLL_* */
    uint32_t frames, ms, worst_ms;   /* last episode */
    int32_t min_lead_ms;    /* last episode, -1 no audio */
    uint32_t total_frames, worst_ever_ms;
    int32_t min_lead_ever_ms;
    uint32_t drags, flings, bounces, glides, jumps, catches, follow_pauses;
    uint32_t snaps;         /* rests eased onto a whole top line */
    int max_overscroll;     /* px past an end, ever */
    uint32_t binds;         /* rows bound to labels */
    uint32_t pool_full;     /* rows left unbound for want of a label (never) */
} ra_ui_scroll_stats_t;
void ra_ui_scroll_stats(const ra_ui_t *ui, ra_ui_scroll_stats_t *out);

/* Semantic handlers — the same code paths the LVGL widget events call. */
void ra_ui_on_tap_sentence(ra_ui_t *ui, int sentence);
void ra_ui_on_play_pause(ra_ui_t *ui);
void ra_ui_on_rewind15(ra_ui_t *ui);
void ra_ui_on_bookmark(ra_ui_t *ui);
void ra_ui_on_chapter_button(ra_ui_t *ui, int index);
/* Contents row index shows "Loading…" as its second line (-1 none). Set
 * around the host's switch_chapter; an asynchronous host keeps it until
 * the chapter is ready. */
void ra_ui_set_chapter_loading(ra_ui_t *ui, int index);

/* Rev 4 drawer (the sheet: chapter, progress, Contents, Bookmarks, Pause),
 * instant. ra_ui_set_drawer_open is the full-screen Contents panel. */
void ra_ui_set_sheet_open(ra_ui_t *ui, int open);
int ra_ui_sheet_open(const ra_ui_t *ui);
lv_obj_t *ra_ui_sheet(const ra_ui_t *ui);
lv_obj_t *ra_ui_state_bar(const ra_ui_t *ui);
/* The error band and the notice pill (NULL when hidden), the hint overlay. */
lv_obj_t *ra_ui_band(const ra_ui_t *ui);
lv_obj_t *ra_ui_toast(const ra_ui_t *ui);
/* The paper strip that hides text the view's foot or the notice pill would
 * cut (NULL when hidden). */
lv_obj_t *ra_ui_veil(const ra_ui_t *ui);
/* The k-th bookmark mark shown in the column's margin (NULL if none). */
lv_obj_t *ra_ui_bookmark_mark(const ra_ui_t *ui, int k);
/* Pixels of a text line cut by the view's top edge (bottom 0) or showing
 * in part above its foot or the veil (bottom 1); 0 when no line is cut. */
int ra_ui_view_cut_px(const ra_ui_t *ui, int bottom);
lv_obj_t *ra_ui_hints(const ra_ui_t *ui);
void ra_ui_set_drawer_open(ra_ui_t *ui, int open);
int ra_ui_drawer_open(const ra_ui_t *ui);

/* Search (ui/ra_search.h): Contents' search button opens a full-screen
 * panel over the reader; a result closes it and Contents, records "Back to
 * where I was", switches chapter when needed and seeks to the line (a line
 * without narration scrolls into view instead). */
struct ra_search;
void ra_ui_open_search(ra_ui_t *ui);
void ra_ui_close_search(ra_ui_t *ui);
struct ra_search *ra_ui_search(const ra_ui_t *ui);
/* Same path as tapping a result: returns the sentence it went to, or -1
 * while an asynchronous host still loads the chapter (applied when it
 * binds) or for nothing. */
int ra_ui_search_jump(ra_ui_t *ui, int chapter, int line, const char *key);
int ra_ui_search_last_hit(const ra_ui_t *ui);

/* Settings panel (full screen, no animation). */
void ra_ui_set_settings_open(ra_ui_t *ui, int open);
int ra_ui_settings_open(const ra_ui_t *ui);
/* Reuse the panel over the Library while the reader is hidden. The
 * reader keeps ownership, including when a book closes with it open. */
void ra_ui_show_library_settings(ra_ui_t *ui);
struct ra_setpanel *ra_ui_settings_panel(const ra_ui_t *ui);
/* Seed the panel from the host's settings.cfg (no callback fired). */
void ra_ui_set_settings(ra_ui_t *ui, const ra_settings_t *s);
const ra_settings_t *ra_ui_settings(const ra_ui_t *ui);
/* Same path as tapping a Settings choice (fires settings_changed). */
void ra_ui_choose_setting(ra_ui_t *ui, int what, int value);
/* Sleep timer: playing time (ms of LVGL tick) left before it pauses, or -1
 * when off/not running. The test hook shortens the timer (0 = minutes). */
int32_t ra_ui_sleep_left_ms(const ra_ui_t *ui);
void ra_ui_set_sleep_test_ms(ra_ui_t *ui, uint32_t ms);

/* Swipes (see RA_UI_EDGE_PX). */
#define RA_UI_SWIPE_NONE      0
#define RA_UI_SWIPE_PAGE_NEXT 1
#define RA_UI_SWIPE_PAGE_PREV 2
#define RA_UI_SWIPE_LIBRARY   3
#define RA_UI_SWIPE_CONTENTS  4
#define RA_UI_SWIPE_SETTINGS  5
#define RA_UI_SWIPE_CLOSE     6   /* close the open Contents / Settings panel */
#define RA_UI_SWIPE_SHEET     7   /* Rev 4: up from the bottom edge, the drawer */
#define RA_UI_SWIPE_SHEET_CLOSE 8 /* down on the open drawer */
#define RA_UI_SWIPE_PATH_GESTURE 1   /* LVGL LV_EVENT_GESTURE */
#define RA_UI_SWIPE_PATH_DELTA   2   /* press/release delta fallback */
#define RA_UI_SWIPE_PATH_SLIDE   3   /* F11 interactive transition completed */
/* Pure classification of a reader swipe that starts at (x0, y0) (screen
 * coordinates) and moves by (dx, dy); moves under RA_UI_SWIPE_MIN_PX are
 * NONE. */
int ra_ui_swipe_classify(int x0, int y0, int dx, int dy);
/* Classify and act (panels: only the closing swipes). Returns RA_UI_SWIPE_*. */
int ra_ui_on_swipe(ra_ui_t *ui, int x0, int y0, int dx, int dy, int path);
typedef struct {
    uint32_t by_gesture;    /* swipes acted on from LV_EVENT_GESTURE */
    uint32_t by_delta;      /* swipes acted on from the press/release delta */
    uint32_t ignored;       /* recognised moves that mapped to no action */
    int last_action;        /* RA_UI_SWIPE_* */
    int last_path;          /* RA_UI_SWIPE_PATH_* */
    uint32_t by_slide;      /* F11: interactive transitions that completed */
    uint32_t slide_back;    /* F11: interactive transitions that sprang back */
} ra_ui_swipe_stats_t;
/* F11: 1 while this reader's press drags an interactive transition. */
int ra_ui_sliding(const ra_ui_t *ui);

/* F11b: close the figure viewer with a played transition: zoom back into
 * the row it opened from (when that row is on screen), else slide it off to
 * the right. close(ctx) is the host's real close (returns 1 when a viewer
 * closed); it always runs, at once with Instant, a low lead or no memory.
 * Returns 1 while the overlay animates. */
int ra_ui_close_figure(ra_ui_t *ui, int (*close)(void *ctx), void *ctx);
/* F11b: a figure row's zoom waits for the figure. Inside open_figure the
 * host offers its new viewer's root: 1 = the reader hid it and the host
 * must not hide the reader (the zoom will); 0 = show it as usual. Once the
 * pixels (or a problem message) are in, the host calls ra_ui_figure_ready:
 * the zoom out of the row plays with the figure in it. After
 * RA_UI_FIG_WAIT_MS it plays anyway. A viewer closed before that calls
 * ra_ui_figure_cancel. */
#define RA_UI_FIG_WAIT_MS 800
int ra_ui_figure_defer(ra_ui_t *ui, lv_obj_t *viewer_root);
int ra_ui_figure_waiting(const ra_ui_t *ui);
void ra_ui_figure_ready(ra_ui_t *ui);
void ra_ui_figure_cancel(ra_ui_t *ui);
/* F11b: the visible part of a column row on screen (the zoom's start). */
int ra_ui_figure_row_area(const ra_ui_t *ui, int sentence, lv_area_t *out);
void ra_ui_swipe_stats(const ra_ui_t *ui, ra_ui_swipe_stats_t *out);

/* Contents Figures section: the host's list changed (more figures known).
 * Rebuilds the section on the next refresh of an open Contents. */
void ra_ui_figures_changed(ra_ui_t *ui);
/* Logical figure rows. As with chapters, only the active window has buttons. */
int ra_ui_figure_row_count(const ra_ui_t *ui);

/* Bottom status strip (section 7.5). A (0..48) is always play/pause; B
 * (56..240) shows one state, highest priority first: */
#define RA_UI_STRIP_ERROR     1   /* two lines, warning / audio_off icon, no tap      */
#define RA_UI_STRIP_NOTICE    2   /* icon + one line for 2500 ms, tap as underneath   */
#define RA_UI_STRIP_BACK_TO   3   /* accent: "Back to where I was" for 5000 ms        */
#define RA_UI_STRIP_BROWSING  4   /* accent: "Now reading · p N" + direction chevron  */
#define RA_UI_STRIP_RESUMED   5   /* "Resumed · 12:04" for 3000 ms, a label            */
#define RA_UI_STRIP_BOOK_END  6   /* "The end", no tap                                */
#define RA_UI_STRIP_FOLLOWING 7   /* "Playing" / "Paused" + "0:32 left", tap = A      */
int ra_ui_strip_state(const ra_ui_t *ui);
/* B's words and time joined ("Paused 0:32 left", "Now reading · p 5"). */
const char *ra_ui_strip_text(const ra_ui_t *ui);
/* Icon id shown in B (ra_icons.h) or -1, and in A. */
int ra_ui_strip_icon(const ra_ui_t *ui);
int ra_ui_strip_a_icon(const ra_ui_t *ui);
/* 1 while B's tap glides back to the spoken sentence (state BROWSING). */
int ra_ui_strip_follow(const ra_ui_t *ui);
/* Top bar Contents label ("Ch 1 · 42%", how far the view is through the
 * chapter; a shorter form when "Ch N · 100%" does not fit 80 px). */
const char *ra_ui_position_text(const ra_ui_t *ui);
/* Contents bookmark row whose Delete is revealed (a swipe left or a hold
 * on the row), or -1. */
int ra_ui_bookmark_prompt(const ra_ui_t *ui);
/* Its Delete button (shown only while revealed), NULL otherwise. */
lv_obj_t *ra_ui_bookmark_delete(const ra_ui_t *ui, int k);
/* 1 while the notice offers Undo for a removed bookmark; ra_ui_on_undo
 * puts it back where it was (what a tap on the notice does). */
int ra_ui_undo_active(const ra_ui_t *ui);
void ra_ui_on_undo(ra_ui_t *ui);
/* The notice's "Undo" label while shown, NULL otherwise. */
lv_obj_t *ra_ui_toast_undo(const ra_ui_t *ui);

/* Transient status notice (e.g. "Not narrated", "Position saved"), strip
 * state 2 for RA_UI_NOTICE_MS. The icon is picked from the message. */
void ra_ui_set_notice(ra_ui_t *ui, const char *msg);
void ra_ui_clear_notice(ra_ui_t *ui);
/* Strip error (state 1) set by the host, e.g. "Could not load" /
 * "Try it from Contents"; NULL clears it. */
void ra_ui_set_error(ra_ui_t *ui, const char *line1, const char *line2);
/* One-shot "Resumed · 12:04" (state 5) after the host opened a book at a
 * saved position. */
void ra_ui_show_resumed(ra_ui_t *ui);
/* "Back to where I was" (state 3) target: the host calls this before a jump
 * it did itself; Contents jumps record it on their own. */
void ra_ui_mark_jump(ra_ui_t *ui, int chapter, int32_t ms);

/* Bookmarks (hold a sentence 600 ms; Contents lists them). */
typedef struct {
    int16_t chapter;
    int16_t sentence;
    int32_t ms;
    char snippet[48];
    uint8_t tag;        /* RA_UI_TAG_*: a short note picked from presets */
} ra_ui_bookmark_t;
/* Bookmark notes: preset tags instead of typing. A tap on a bookmark row's
 * chip moves to the next (none, Quote, Idea, Check, Reread, none ...). */
#define RA_UI_TAG_NONE   0
#define RA_UI_TAG_QUOTE  1
#define RA_UI_TAG_IDEA   2
#define RA_UI_TAG_CHECK  3
#define RA_UI_TAG_REREAD 4
#define RA_UI_TAG_COUNT  5
const char *ra_ui_tag_name(int tag);         /* "" for none */
/* Set bookmark k's tag (fires bookmarks_changed). Returns 0, -1 if no such. */
int ra_ui_set_bookmark_tag(ra_ui_t *ui, int k, int tag);
/* Same path as a tap on bookmark row k's chip: the next tag. */
void ra_ui_on_bookmark_tag(ra_ui_t *ui, int k);
/* Bookmarks and notes as plain text for the Mac (<package>/bookmarks.txt):
 * the book title, then per bookmark "Ch N · chapter title · 12:04", the
 * note in brackets and the sentence start. Returns the length, -1 when cap
 * is too small. The host writes it when the Library closes, never while
 * the reader runs. */
#define RA_UI_EXPORT_FILE   "bookmarks.txt"
#define RA_UI_EXPORT_CAP    4096
int ra_ui_bookmarks_export(const ra_ui_t *ui, char *buf, int cap);
int ra_ui_bookmark_count(const ra_ui_t *ui);
const ra_ui_bookmark_t *ra_ui_bookmarks(const ra_ui_t *ui);
void ra_ui_set_bookmarks(ra_ui_t *ui, const ra_ui_bookmark_t *b, int n);
/* state/<book>.bm text: "RABM2" then "chapter sentence ms tag snippet" lines
 * (RABM1 files, without the tag, still load).
 * format returns the byte count (-1 when cap is too small); parse replaces
 * the list (no bookmarks_changed call) and returns the count, -1 if the
 * buffer is not a bookmark file. */
#define RA_UI_BOOKMARK_FILE_CAP 1536
int ra_ui_bookmarks_format(const ra_ui_t *ui, char *buf, int cap);
int ra_ui_bookmarks_parse(ra_ui_t *ui, const char *buf, int len);
/* Same path as a hold on sentence s of the bound chapter: adds a bookmark
 * ("Bookmark added"); one already there stays ("Already bookmarked"), a
 * full list refuses ("Bookmarks full"). Removal is in Contents. */
void ra_ui_on_hold_sentence(ra_ui_t *ui, int sentence);
/* Same path as a tap at screen y on the text column (section 7.3). Returns
 * the sentence it chose, -2 for "next page", -1 for nothing. */
int ra_ui_on_column_tap(ra_ui_t *ui, int y);
int ra_ui_column_hit(const ra_ui_t *ui, int y);
/* The same with the tap's x: in a side-by-side table row (F5) the cell under
 * x (x < 0 picks the first column). */
int ra_ui_column_hit_xy(const ra_ui_t *ui, int x, int y);

/* Re-render everything from the current ra_state_t + backend labels. */
void ra_ui_refresh(ra_ui_t *ui);

/* ---- Introspection (selftest, logging, screenshots) --------------------- */
const ra_state_t *ra_ui_state(const ra_ui_t *ui);
/* Offscreen chapter rows outside the reusable window return NULL. */
lv_obj_t *ra_ui_button(ra_ui_t *ui, int button_id);
/* The same action as the control with this id. Some ids have no widget
 * (Rev 4 drops on-screen controls a gesture or key already gives):
 * RA_UI_BTN_LIBRARY (the left-edge swipe), RA_UI_BTN_SETTINGS (the pull down
 * from the top edge) and RA_UI_BTN_PLAY_PAUSE (the play/pause key; it also
 * rejoins follow). Hosts map keys here; tests use it for those paths. */
void ra_ui_command(ra_ui_t *ui, int button_id);
/* Label for sentence `sentence` while its row is in view (bound), else NULL. */
lv_obj_t *ra_ui_sentence_widget(ra_ui_t *ui, int sentence);
int ra_ui_sentence_widget_count(const ra_ui_t *ui);
int ra_ui_page_sentence_count(const ra_ui_t *ui);
int ra_ui_built_page(const ra_ui_t *ui);
/* Sentence index that is visibly highlighted on the page, or -1. */
int ra_ui_highlighted_sentence(const ra_ui_t *ui);
/* Follow affordance is visible and following is actually enabled. */
int ra_ui_follow_enabled_ui(const ra_ui_t *ui);
int ra_ui_wrong_audio_ui(const ra_ui_t *ui);
/* Tests: worst px difference between a bound row's measured height and the
 * label's own content height (0 when the layout pass matches LVGL). */
int ra_ui_layout_overflow_px(const ra_ui_t *ui);
const char *ra_ui_status_text(const ra_ui_t *ui);
const char *ra_ui_notice_text(const ra_ui_t *ui);
int ra_ui_chapter_button_count(const ra_ui_t *ui);
/* F2: figure slot of sentence (-1 when it is not a marker). */
int ra_ui_figure_slot(const ra_ui_t *ui, int sentence);
/* Tests: the sentence a finger is pressing (its pressed tint), -1 none. */
int ra_ui_pressed_sentence(const ra_ui_t *ui);
/* Inline images: the page's image rows (the host feeds their pixels, see
 * ra_inline_wanted / ra_inline_deliver) and the image index of a line. */
struct ra_inline_view *ra_ui_inline(const ra_ui_t *ui);
int ra_ui_inline_slot(const ra_ui_t *ui, int sentence);

/* Refresh stats (S1 change-driven refresh). ra_ui_refresh() only calls an
 * LVGL setter (label text, local text/bg color, bg opa, HIDDEN flag) when the
 * displayed value actually changes; each real write bumps lv_set_count. A
 * repeated refresh with unchanged state therefore adds 0. */
uint32_t ra_ui_lv_set_count(const ra_ui_t *ui);
uint32_t ra_ui_refresh_count(const ra_ui_t *ui);
void ra_ui_reset_counters(ra_ui_t *ui);

/* Theme (ui/ra_theme.h). Recolour the existing widget tree from the palette
 * it was painted with to the current ra_theme(), once. Returns the number of
 * style writes (0 when already current). ra_ui_refresh() calls it on its own
 * when the theme changed, so a host may also just refresh. Never part of the
 * idle poll cost: after one apply, refreshes add 0 sets again. */
int ra_ui_apply_theme(ra_ui_t *ui);
/* Font family (F8, ui/fonts/ra_fonts.h). Move the widget tree from the family
 * it was built with to ra_font_family_get(), once, then paginate the bound
 * chapter again with the new metrics and keep the reader on the same text
 * (the playhead page while following, else the page of the first sentence
 * shown). Returns the number of font writes, 0 when nothing changed.
 * ra_ui_refresh() calls it when the family changed. */
int ra_ui_apply_fonts(ra_ui_t *ui);
uint32_t ra_ui_theme_apply_count(const ra_ui_t *ui);

/* ---- F13 landscape ----------------------------------------------------------
 * ra_ui_set_layout re-lays the reader out for RA_LAYOUT_PORTRAIT (240 x 432)
 * or RA_LAYOUT_LANDSCAPE (432 x 240) on the existing objects: it keeps the
 * reading place (the spoken line while following, else the first visible
 * line, at the same relative height; a round trip with no scroll in between
 * restores the exact offset), re-measures the chapter at the new measure and
 * calls no audio API. The host rotates the display first (the logical
 * screen is then the new size). Returns 1 when the layout changed. */
int ra_ui_set_layout(ra_ui_t *ui, int layout);
int ra_ui_layout(const ra_ui_t *ui);
/* 1 while the reader can be shown in landscape: no Contents or Settings
 * panel is open (those have portrait layouts only for now). */
int ra_ui_landscape_ok(const ra_ui_t *ui);
/* Rotation waits for a finger, a moving column or list, or a slide. */
int ra_ui_busy(const ra_ui_t *ui);
/* Rail objects (tests): the rail, its play-state dot, the now-reading glyph
 * and the chapter progress fill. */
lv_obj_t *ra_ui_rail(const ra_ui_t *ui);
lv_obj_t *ra_ui_text_area(const ra_ui_t *ui);
lv_obj_t *ra_ui_rail_dot(const ra_ui_t *ui);
lv_obj_t *ra_ui_rail_now(const ra_ui_t *ui);
lv_obj_t *ra_ui_rail_fill(const ra_ui_t *ui);
typedef struct {
    uint32_t layouts;        /* layout switches */
    uint32_t last_measure_ms;/* re-measure time of the last switch (LVGL ticks) */
    int32_t last_anchor;     /* sentence kept in place */
    int32_t last_rel_before, last_rel_after;   /* its y in the viewport before / after */
} ra_ui_layout_stats_t;
const ra_ui_layout_stats_t *ra_ui_layout_stats(const ra_ui_t *ui);

/* Root container (240x432) so the host can snapshot it. */
lv_obj_t *ra_ui_root(const ra_ui_t *ui);

/* Legacy chrome API: the two bars are persistent (open is always 1). */
void ra_ui_set_chrome_open(ra_ui_t *ui, int open);
int ra_ui_chrome_open(const ra_ui_t *ui);
lv_obj_t *ra_ui_chrome_strip(const ra_ui_t *ui);   /* tap target: toggles chrome */
lv_obj_t *ra_ui_chrome_library(const ra_ui_t *ui); /* NULL: no Library button (left-edge swipe) */
/* Show/hide the honest MOCK badge (default shown; real audio hides it). */
void ra_ui_set_mock_badge(ra_ui_t *ui, int on);

#ifdef __cplusplus
}
#endif
#endif /* RA_UI_H_INCLUDED */
