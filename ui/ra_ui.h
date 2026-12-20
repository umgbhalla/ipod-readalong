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
 * Layout is a fixed 240x432 (iPod nano 7 panel) with a warm paper palette.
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

/* Geometry shared between pagination and widget layout (240 x 432):
 *   top bar      0..44   "‹ Library" | "Ch N · p/n" (Contents) | gear (Settings)
 *   text        52..376  page text; the outer 24 px left/right are page-turn
 *                        margins (tap = prev/next page), the column sits between
 *                        them with an 8 px dead gap on each side (32..208)
 *   status strip 384..432 one full-width target: play/pause, or Follow
 * Every tappable control is at least 44 x 44 with 8 px between neighbours. */
#define RA_UI_HEADER_H          44
#define RA_UI_TEXT_COL_X        32    /* RA_UI_MARGIN_W + RA_UI_TARGET_GAP */
#define RA_UI_TEXT_COL_Y        52
#define RA_UI_TEXT_COL_W        176   /* 240 - 2 * 32 */
#define RA_UI_TEXT_COL_H        324   /* 52 .. 376 */
#define RA_UI_STRIP_Y           384
#define RA_UI_STRIP_H           48
#define RA_UI_MARGIN_W          24    /* page-turn tap margins left and right */
#define RA_UI_TARGET_GAP        8

/* Swipes. A swipe that starts within RA_UI_EDGE_PX of a screen edge
 * navigates (left edge rightwards: Library; bottom edge upwards: Contents;
 * top edge downwards: Settings); any other horizontal swipe turns the page.
 * Recognised from LVGL gesture events and, as a fallback, from the
 * press/release delta (>= RA_UI_SWIPE_MIN_PX within RA_UI_SWIPE_MAX_MS).
 * Any press that travels >= RA_UI_SWIPE_MIN_PX is never a click. */
#define RA_UI_EDGE_PX           20
#define RA_UI_SWIPE_MIN_PX      30
#define RA_UI_SWIPE_MAX_MS      1000  /* a deliberate 0.5 s swipe is never borderline */
#define RA_UI_COL_PAD_V         2
#define RA_UI_PAGE_BUDGET       (RA_UI_TEXT_COL_H - 2 * RA_UI_COL_PAD_V)
#define RA_UI_SENT_PAD_H        5
#define RA_UI_SENT_PAD_V        4
#define RA_UI_SENT_TEXT_W       (RA_UI_TEXT_COL_W - 2 * RA_UI_SENT_PAD_H)
#define RA_UI_SENT_GAP          2
#define RA_UI_PARA_EXTRA        5
#define RA_UI_SENT_RADIUS       6
#define RA_UI_TEXT_LINE_SPACE   3
#define RA_UI_PAGE_ZONE_W       16

#define RA_UI_MAX_CHAPTER_BUTTONS RA_MAX_CHAPTERS

typedef struct {
    void *ctx;

    /* Ask the host to seek the backend. The UI has already applied the core
     * state request (ra_state_tap_sentence / ra_state_rewind_15). The host must
     * seek, read back a fresh snapshot and feed it through ra_ui_update(). */
    void (*seek)(void *ctx, int32_t target_ms);

    /* Ask the host to pause (0) or resume (1). The host updates the backend
     * and feeds ra_ui_update() with a fresh snapshot. */
    void (*set_playing)(void *ctx, int playing);

    /* Persist the listening position. reason is "pause", "bookmark",
     * "chapter_change" or "quit". */
    void (*save_position)(void *ctx, const char *reason);

    /* Chapter list accessors (static for the lifetime of the UI). */
    int (*chapter_count)(void *ctx);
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
} ra_ui_callbacks_t;

#define RA_UI_SET_THEME   1
#define RA_UI_SET_SPEED   2
#define RA_UI_SET_SLEEP   3
#define RA_UI_SET_FIGURES 4
#define RA_UI_SET_MOTION  5
#define RA_UI_SET_FONT    6   /* F8: Vibes Mono / Inter */

typedef enum {
    RA_UI_BTN_DRAWER_TOGGLE = 0,
    RA_UI_BTN_FOLLOW,
    RA_UI_BTN_PAGE_PREV,
    RA_UI_BTN_PAGE_NEXT,
    RA_UI_BTN_PLAY_PAUSE,
    RA_UI_BTN_REWIND15,
    RA_UI_BTN_BOOKMARK,
    RA_UI_BTN_DRAWER_DONE,
    RA_UI_BTN_LIBRARY,
    RA_UI_BTN_STRIP,            /* bottom status strip (FOLLOW / PLAY_PAUSE alias it) */
    RA_UI_BTN_SETTINGS,         /* gear in the top bar */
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
    RA_UI_BTN_SET_MOTION_FULL,  /* F7: key echo animates */
    RA_UI_BTN_SET_MOTION_REDUCED, /* F7: static tick instead of the dent */
    RA_UI_BTN_SET_FONT_VIBES,   /* F8: Vibes Mono (default) */
    RA_UI_BTN_SET_FONT_INTER,   /* F8: Inter */
    RA_UI_BTN_CHAPTER_BASE,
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
     * marker line of the chapter's figure k. Markers render as a tappable
     * accent row ("[Figure N] caption", 2 px accent rule on the left), are
     * paginated like any line, never highlight and open the viewer on tap. */
    const uint8_t *figure_slot;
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
/* Same page map, one slice per call. Zero scratch at the start and after
 * a font or text change. Returns 1 for more, 0 on success, negative on error. */
int ra_ui_paginate_step(ra_chapter_t *ch, const char *const *texts,
                        const uint8_t *para_start, ra_pagination_t *scratch);

/* Includes continuation pages of a tall sentence. Returns -1 for an invalid page. */
int ra_ui_first_sentence_on_page(const ra_chapter_t *ch, int page);

/* Bind a chapter to the UI, open the session state at media_ms/audio_id, and
 * render it. `texts` and `para_start` are borrowed (must outlive the chapter
 * binding). */
void ra_ui_open_chapter(ra_ui_t *ui, ra_chapter_t *ch,
                        const char *const *texts, const uint8_t *para_start,
                        const ra_ui_open_opts_t *opts);

/* Feed one authoritative snapshot (audio id, media time, playing flag).
 * Calls ra_state_update() and refreshes widgets. Returns RA_CHANGE_* mask. */
uint32_t ra_ui_update(ra_ui_t *ui, const char *audio_id, int32_t media_ms,
                      int playing);

/* Browse pages (does not seek). Returns RA_CHANGE_* mask. */
uint32_t ra_ui_browse(ra_ui_t *ui, int delta);
/* Return to the playhead page and re-enable follow (no-op under wrong audio). */
uint32_t ra_ui_follow(ra_ui_t *ui);

/* Semantic handlers — the same code paths the LVGL widget events call. */
void ra_ui_on_tap_sentence(ra_ui_t *ui, int sentence);
void ra_ui_on_play_pause(ra_ui_t *ui);
void ra_ui_on_rewind15(ra_ui_t *ui);
void ra_ui_on_bookmark(ra_ui_t *ui);
void ra_ui_on_chapter_button(ra_ui_t *ui, int index);

void ra_ui_set_drawer_open(ra_ui_t *ui, int open);
int ra_ui_drawer_open(const ra_ui_t *ui);

/* Settings panel (full screen, no animation). */
void ra_ui_set_settings_open(ra_ui_t *ui, int open);
int ra_ui_settings_open(const ra_ui_t *ui);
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
#define RA_UI_SWIPE_PATH_GESTURE 1   /* LVGL LV_EVENT_GESTURE */
#define RA_UI_SWIPE_PATH_DELTA   2   /* press/release delta fallback */
/* Pure classification of a swipe that starts at (x0, y0) (screen
 * coordinates) and moves by (dx, dy). */
int ra_ui_swipe_classify(int x0, int y0, int dx, int dy);
/* Classify and act (no-op with a panel open). Returns RA_UI_SWIPE_*. */
int ra_ui_on_swipe(ra_ui_t *ui, int x0, int y0, int dx, int dy, int path);
typedef struct {
    uint32_t by_gesture;    /* swipes acted on from LV_EVENT_GESTURE */
    uint32_t by_delta;      /* swipes acted on from the press/release delta */
    uint32_t ignored;       /* recognised moves that mapped to no action */
    int last_action;        /* RA_UI_SWIPE_* */
    int last_path;          /* RA_UI_SWIPE_PATH_* */
} ra_ui_swipe_stats_t;
void ra_ui_swipe_stats(const ra_ui_t *ui, ra_ui_swipe_stats_t *out);

/* F7 hardware-key echo (ui/ra_edge.h, docs/ux/edge-press): a dent on the
 * left screen edge beside the physical key, a ▶ ❚❚ » « tile in it for
 * 600 ms, and a static tab beside Play/Pause while paused. The host calls
 * ra_ui_key_echo() from its existing Play/Pause click event. Actions match
 * the device key path (app/readalong.c key_feedback). */
#define RA_UI_KEY_ECHO 1
#define RA_UI_ECHO_UNAVAILABLE 0
#define RA_UI_ECHO_PLAY        1   /* narration starts: ▶ */
#define RA_UI_ECHO_PAUSE       2   /* narration pauses: ❚❚ */
#define RA_UI_ECHO_NEXT        3   /* next sentence: » */
#define RA_UI_ECHO_PREV        4   /* previous sentence / restart: « */
/* Flags: the host's audio lead is low (< 2 blocks): never animate. */
#define RA_UI_ECHO_LOW_LEAD    1
void ra_ui_key_echo(ra_ui_t *ui, int action);
void ra_ui_key_echo_flags(ra_ui_t *ui, int action, int flags);
/* Raw key edges (platform adapter, RA_EDGE_KEY_*): down 1 / up 0. */
void ra_ui_key_edge(ra_ui_t *ui, int key, int down, int flags);
struct ra_edge;
struct ra_edge *ra_ui_edge(const ra_ui_t *ui);

/* Bottom status strip: its text, and 1 while it offers Follow. */
const char *ra_ui_strip_text(const ra_ui_t *ui);
int ra_ui_strip_follow(const ra_ui_t *ui);
/* Top bar right text ("Ch 1 · 2/3"). */
const char *ra_ui_position_text(const ra_ui_t *ui);

/* Transient status notice (e.g. "Not narrated", "Position saved"). It hides
 * the Follow button and clears itself after ~2 s of LVGL time. */
void ra_ui_set_notice(ra_ui_t *ui, const char *msg);
void ra_ui_clear_notice(ra_ui_t *ui);

/* Re-render everything from the current ra_state_t + backend labels. */
void ra_ui_refresh(ra_ui_t *ui);

/* ---- Introspection (selftest, logging, screenshots) --------------------- */
const ra_state_t *ra_ui_state(const ra_ui_t *ui);
/* Offscreen chapter rows outside the reusable window return NULL. */
lv_obj_t *ra_ui_button(ra_ui_t *ui, int button_id);
/* Widget for sentence `sentence` if it is on the currently built page. */
lv_obj_t *ra_ui_sentence_widget(ra_ui_t *ui, int sentence);
int ra_ui_sentence_widget_count(const ra_ui_t *ui);
int ra_ui_page_sentence_count(const ra_ui_t *ui);
int ra_ui_built_page(const ra_ui_t *ui);
/* Sentence index that is visibly highlighted on the page, or -1. */
int ra_ui_highlighted_sentence(const ra_ui_t *ui);
/* Follow affordance is visible and following is actually enabled. */
int ra_ui_follow_enabled_ui(const ra_ui_t *ui);
int ra_ui_wrong_audio_ui(const ra_ui_t *ui);
/* >0 if any label of the built page extends below the text area budget. */
int ra_ui_layout_overflow_px(const ra_ui_t *ui);
const char *ra_ui_status_text(const ra_ui_t *ui);
const char *ra_ui_notice_text(const ra_ui_t *ui);
int ra_ui_chapter_button_count(const ra_ui_t *ui);
/* F2: figure slot of sentence (-1 when it is not a marker). */
int ra_ui_figure_slot(const ra_ui_t *ui, int sentence);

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

/* Root container (240x432) so the host can snapshot it. */
lv_obj_t *ra_ui_root(const ra_ui_t *ui);

/* On-demand chrome (iOS-style top bar + bottom toolbar). Reading mode starts
 * with chrome hidden; tapping the top/bottom hairline strip reveals it, Done
 * hides it, and it auto-hides after 3 s while playing with the drawer closed.
 * Exposed for tests and hosts that want to reset it on wake/relaunch. */
void ra_ui_set_chrome_open(ra_ui_t *ui, int open);
int ra_ui_chrome_open(const ra_ui_t *ui);
lv_obj_t *ra_ui_chrome_strip(const ra_ui_t *ui);   /* tap target: toggles chrome */
lv_obj_t *ra_ui_chrome_library(const ra_ui_t *ui); /* Library button in top bar */
/* Show/hide the honest MOCK badge (default shown; real audio hides it). */
void ra_ui_set_mock_badge(ra_ui_t *ui, int on);

#ifdef __cplusplus
}
#endif
#endif /* RA_UI_H_INCLUDED */
