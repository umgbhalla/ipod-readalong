/*
 * ra_ui.c — shared LVGL reader UI for ReadAlong.
 *
 * Real LVGL widgets for the 240x432 panel, laid out exactly as
 * docs/ux/polish-spec.md (sections 5, 9, 14) and landscape-spec Rev 4 in
 * portrait: the reader is pure text (12..412) over an L1 state bar
 * (424..432: progress line + play-state dot). Every control lives in the
 * drawer (the "sheet", L3, rising from the bottom: Library, gear, chapter,
 * progress, Contents, Bookmarks, Play/Pause); Settings is a pull down from
 * the top edge, Library a swipe from the left edge. Errors show as an L4
 * band over the last text rows, notices as an L4 pill. Depth comes from
 * pre-rendered assets (ra_depth.c, docs/ux/depth-system.md).
 * Icons are A8 images (ui/icons), never font glyphs. There is no SDL or
 * filesystem access in this file; see ui/ra_ui.h for the host contract.
 *
 * Portability: shared by the macOS mock and the freestanding NanoApps ARM
 * build. No libc headers (no stdio.h, string.h, printf, malloc): formatting
 * goes through lv_snprintf / lv_strlcpy and allocation through
 * lv_malloc_zeroed / lv_free.
 *
 * North star, the iPod never chokes: every state change is one style / flag
 * / src / text write on fixed-size objects, made only when the value really
 * changes (S1: zero LVGL writes per idle poll). No lv_anim, no periodic UI
 * timer: the notice, "Back to where I was" and "Resumed" timers are one-shot.
 * The one exception is an edge-swipe transition (F11, ra_transition.c): a
 * snapshot overlay and its settle animation exist only during a gesture.
 */
#include "ra_ui.h"
#include "ra_layout.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "src/misc/lv_text_private.h"   /* same line breaks as lv_text_get_size */
#include "lvgl_private.h"   /* direct layer clip and glyph coverage */
#include "ra_icons.h"
#include "ra_widgets.h"
#include "ra_setpanel.h"
#include "ra_search.h"
#include "ra_inline.h"
#include "ra_rich.h"
#include "ra_transition.h"
#include "ra_present.h"
#include "ra_scroll.h"
#include "ra_depth.h"
#include "ra_comp.h"

/* ---- Palette (current global theme, read at call time) ------------------- */
#define PAL               (ra_theme())
#define COL_PAPER         (PAL->paper)
#define COL_SURFACE       (PAL->surface)
#define COL_LINE          (PAL->line)
#define COL_INK           (PAL->ink)
#define COL_INK_BODY      (PAL->ink_body)
#define COL_INK_SOFT      (PAL->ink_soft)
#define COL_INK_FAINT     (PAL->ink_faint)
#define COL_ACCENT        (PAL->accent)
#define COL_ACCENT_FILL   (PAL->accent_fill)
#define COL_ACCENT_DOWN   (PAL->accent_down)
#define COL_ON_ACCENT     (PAL->on_accent)
#define COL_MARK_TINT     (PAL->mark_tint)
#define COL_MARK_INK      (PAL->mark_ink)
#define COL_MARK_BAR      (PAL->mark_bar)
#define COL_WARN          (PAL->warn)
#define COL_TRACK_        (PAL->track)
#define HEX(c)            lv_color_hex(c)
#define FONT_UI           RA_W_FONT_UI
#define FONT_ROW          RA_W_FONT_ROW

/* ---- Internal types ------------------------------------------------------ */
typedef struct {
    ra_ui_t *ui;
    int id;
} btn_ctx_t;

/* One pooled row label of the scrolling column (F12). */
typedef struct {
    int sentence;    /* the row it shows, -1 free (hidden) */
    lv_obj_t *obj;
    lv_obj_t *icon;  /* figure rows: the figure icon */
    lv_obj_t *chev;  /* figure rows: the chevron at the right */
    int figure;      /* F2 marker row: never highlighted, opens the viewer */
    int h;           /* height set on the label (the row's measured height) */
    int img;         /* inline image row (an empty label holds the image) */
    int y;           /* column top it was placed at */
    /* F5 rich rows: the label's font, inset and rule as bound, and the
     * character index of each footnote marker in its composed text. */
    const lv_font_t *font;
    int indent, rule;
    int x, w;        /* left in the text column and width (a side-by-side table cell) */
    int hang;        /* list marker column (marker drawn by marker_draw_cb) */
    char marker[8];
    int nmarks;
    uint32_t mark[RA_RICH_MAX_REFS];
    uint16_t mark_note[RA_RICH_MAX_REFS];
} page_label_t;

/* One pooled line of flowed book text (paragraph flow): the item it shows,
 * its own copy of the line's (composed) bytes as pieces, one per sentence
 * on the line, and where each piece's glyph run starts and ends. The line
 * draws itself (line_draw_cb): the tint behind the spoken (or pressed)
 * sentence's run, the text in runs, the word underline. */
#define LINE_TEXT_CAP   232
#define LINE_PIECES     16
#define LINE_MARKS      4
typedef struct {
    int16_t s;              /* sentence */
    uint8_t at, len;        /* bytes in text[] (NUL terminated) */
    int16_t x0, x1;         /* glyph run in px from the text origin (x1: no trailing space) */
    uint16_t p0, p1;        /* plain-text bytes of the sentence it shows */
} line_piece_t;
typedef struct {
    int item;               /* column item shown, -1 free (hidden) */
    lv_obj_t *obj;
    const lv_font_t *font;
    int16_t tx, ty;         /* text origin in the object */
    int16_t h, y;           /* as placed */
    int16_t rule_h;         /* left rule (quotes, cells): its height, 0 none */
    int16_t hang;           /* F5 list item's first line: marker column, 0 none */
    char marker[8];
    int16_t drawn_hi, drawn_press;   /* highlight state last drawn (change-driven) */
    uint8_t np, nm, slot;
    int16_t ink_count;      /* -1 new binding, -2 draw with LVGL */
    uint32_t ink_generation;
    line_piece_t pc[LINE_PIECES];
    struct { int16_t s, x; uint16_t note; } mk[LINE_MARKS];
    char text[LINE_TEXT_CAP];
} flow_line_t;

/* Motion modes of the column (one timer, only while something moves). */
#define MO_NONE  0
#define MO_FLING 1   /* momentum after a flick */
#define MO_ANIM  2   /* ease-out glide (follow) or bounce back (overscroll) */

#define MENU_TEXT_W    80      /* the position text's widest form (host API) */
#define BAR_DOT_PLAY   1
#define BAR_DOT_PAUSE  2
#define BAR_DOT_WARN   3
#define BAR_DOT_BROWSE 4
#define BAR_X0         16      /* track 16..224 */
#define BAR_W          208
/* Each scrolling section retains a viewport of rows plus overscan. */
#define CHAPTER_ROW_H  RA_UI_CONTENTS_ROW_H
#define BM_ROW_H       RA_UI_BOOKMARK_ROW_H
#define CONTENTS_SLOTS 11
#define CROW_SUB_Y     50
#define BM_HEADER_H    36
#define BM_CHIP_W      88     /* bookmark row: note chip target at the right */
#define BM_TEXT_W      (geo.w - 16 - BM_CHIP_W)
#define FIG_ROW_TEXT_W (geo.w - 52)   /* Contents figure row: up to its chevron */
#define BM_MARKS       RA_UI_MAX_BOOKMARKS
/* Bookmark marks in the right margin, clear of the scroll bar: the 16 px
 * icon box 220..236 (its ink 224..233), the bar 236..239. */
#define BM_MARK_X      (RA_UI_SCROLLBAR_X - 16)
#define LIST_Y         (RA_UI_HEADER_H + RA_UI_TARGET_GAP)   /* 8 px from Back (rule 2) */

/* ---- F13: reader geometry per layout ---------------------------------------
 * The reader's text viewport, its measure and everything placed relative to
 * it come from one table, so a rotation is a set of pos/size writes on the
 * existing objects plus one re-measure of the chapter (docs/ux/
 * landscape-spec.md Rev 3/4 and 9.4). Portrait is polish-spec 7.1 exactly.
 * Landscape (432 x 240): the text page is the full width (text 12..416),
 * the state pill and the notices float at the bottom right. Every panel
 * (drawer, Contents, Settings, Search, hints, band, notices) takes its
 * rects from the layout table (ui/ra_layout.h) and is placed or built
 * again on a turn: no screen forces the other layout. */
typedef struct {
    int land;
    int w, h;            /* root */
    int text_w;          /* text viewport width (the one tap target) */
    int view_y, view_h;  /* text viewport */
    int col_x, col_w;    /* sentence labels (text inset by RA_UI_SENT_PAD_H) */
    int sbar_x;          /* F12 position bar */
    int bar_x;           /* spoken-sentence bar */
    int top_zone;        /* a drag down from y < this opens Settings */
} ui_geo_t;
#define GEO_PORTRAIT_INIT { 0, RA_UI_W, RA_UI_H, RA_UI_W, RA_UI_TEXT_COL_Y, RA_UI_TEXT_COL_H, RA_UI_TEXT_COL_X, \
                            RA_UI_TEXT_COL_W, RA_UI_SCROLLBAR_X, RA_UI_MARK_BAR_X, RA_UI_TOP_EDGE_PX }
static const ui_geo_t GEO_PORTRAIT = GEO_PORTRAIT_INIT;
static const ui_geo_t GEO_LANDSCAPE = { 1, RA_UI_LAND_W, RA_UI_LAND_H, RA_UI_LAND_W, 0, RA_UI_LAND_H, RA_UI_LAND_COL_X, RA_UI_LAND_COL_W,
                                        RA_UI_LAND_W - 4, 3, RA_UI_LAND_TOP_ZONE };
#define LAY (ra_layout())
static ui_geo_t geo = GEO_PORTRAIT_INIT;
#undef RA_UI_TEXT_COL_Y
#undef RA_UI_TEXT_COL_H
#undef RA_UI_TEXT_COL_X
#undef RA_UI_TEXT_COL_W
#undef RA_UI_SENT_TEXT_W
#undef RA_UI_PAGE_BUDGET
#undef RA_UI_FOLLOW_ZONE
#undef RA_UI_SCROLLBAR_X
#undef RA_UI_MARK_BAR_X
#define RA_UI_TEXT_COL_Y   (geo.view_y)
#define RA_UI_TEXT_COL_H   (geo.view_h)
#define RA_UI_TEXT_COL_X   (geo.col_x)
#define RA_UI_TEXT_COL_W   (geo.col_w)
#define RA_UI_SENT_TEXT_W  (geo.col_w - 2 * RA_UI_SENT_PAD_H)
#define RA_UI_PAGE_BUDGET  (geo.view_h - 2 * RA_UI_COL_PAD_V)
#define RA_UI_FOLLOW_ZONE  (geo.view_h / 3)
#define RA_UI_SCROLLBAR_X  (geo.sbar_x)
#define RA_UI_MARK_BAR_X   (geo.bar_x)

/* Which layout each recently measured chapter was measured for, so a
 * chapter a host paginated before a rotation (a preloaded next chapter) is
 * measured again when it opens. Width and family key the measure. */
#define MEASURED_SLOTS 4
static struct { const ra_chapter_t *ch; int key; } measured[MEASURED_SLOTS];
static int measured_next;
static int measure_key(void) { return geo.col_w * 4 + ra_font_family_get(); }
static void measured_set(const ra_chapter_t *ch)
{
    for(int i = 0; i < MEASURED_SLOTS; i++)
        if(measured[i].ch == ch) { measured[i].key = measure_key(); return; }
    measured[measured_next].ch = ch;
    measured[measured_next].key = measure_key();
    measured_next = (measured_next + 1) % MEASURED_SLOTS;
}
static int measured_stale(const ra_chapter_t *ch)
{
    for(int i = 0; i < MEASURED_SLOTS; i++)
        if(measured[i].ch == ch) return measured[i].key != measure_key();
    return 0;   /* unknown: measured by an older path at the build's layout */
}

struct ra_ui {
    ra_ui_callbacks_t cbs;
    const ra_palette_t *pal;    /* palette the widgets were painted with */
    ra_state_t st;
    int preparing_speech;
    lv_obj_t *root;

    /* top bar */
    lv_obj_t *chrome_top;
    lv_obj_t *chrome_library_btn;
    lv_obj_t *chrome_library_label;
    lv_obj_t *menu_btn;
    lv_obj_t *menu_icon;
    lv_obj_t *menu_label;
    char menu_full[32];
    char menu_text[32];
    lv_obj_t *gear_btn;

    /* reader */
    lv_obj_t *text_area;        /* fixed tap target, including the margins */
    lv_obj_t *text_clip;        /* the paintable part above stationary chrome */
    lv_obj_t *col;              /* F12: the chapter column, moved by the scroll */
    lv_obj_t *sbar;             /* the scroll thumb (ra_comp): shown while scrolling, 1 s fade */
    lv_obj_t *pill;             /* the floating status pill (components.md 3.11) */
    int pill_away;              /* hidden while playing (ra_layout.h pill_hide_ms): the text has its rows */
    int pill_wait;              /* pill_timer is counting down to that */
    int pill_hold;              /* follow_hold was set by the pill's return */
    int pill_play;              /* the play state it last showed: a change brings it back */
    lv_timer_t *pill_timer;
    lv_obj_t *edges;            /* fixed paper gradients over the moving text */
    lv_obj_t *sheet_grab;       /* the drawer's grabber: a different field per theme */
    lv_obj_t *veil;             /* paper over a cut last line at rest, or the text under the pill */
    /* F11b figure zoom waits for the figure: the viewer is built hidden,
     * the zoom plays once its pixels are in (ra_ui_figure_ready). */
    int fig_wait_s;             /* the row it zooms from, -1 none */
    lv_obj_t *fig_wait_root;    /* the hidden viewer */
    lv_timer_t *fig_wait_timer;
    lv_obj_t *mark_bar;         /* 4 px current-sentence bar 20..24 */
    struct {
        int s, w;               /* sentence and word underlined, -1 none */
        lv_obj_t *label;        /* the row label that draws it */
        lv_area_t rel;          /* the underline in that label's content box */
        int layout;             /* layout_serial it was placed for */
        uint32_t moves, us_max, us_total, polls;
    } word;
    lv_obj_t *bm_mark[BM_MARKS];
    int marks_page, marks_serial;
    int pressed_sentence;       /* tinted under the finger, -1 none */
    int press_cand;             /* under the finger, tinted once the press settles (ra_w_press_settled) */

    /* status strip */
    lv_obj_t *chrome_bottom;
    lv_obj_t *a_btn, *a_icon;
    lv_obj_t *b_btn, *b_icon, *b_text, *b_text2, *b_time, *b_chev;
    int strip_state, strip_under, strip_follow, b_accent;
    int follow_tap;             /* the strip tap that glided back, at follow_tap_t */
    uint32_t follow_tap_t;
    int b_icon_id, a_icon_id;
    int pill_kind;              /* RA_PILL_* the state pill shows */
    char strip_buf[96];

    /* Rev 4: state bar drawing, the drawer (sheet), band, pill, hints */
    int bar_head, bar_dot;      /* head x (px) and BAR_DOT_* last drawn */
    lv_obj_t *bar_glyph;        /* now_reading at the head while browsing */
    lv_obj_t *scrim;            /* the page dim under the resting sheet */
    lv_obj_t *sheet;
    lv_obj_t *sh_over, *sh_title, *sh_track, *sh_fill, *sh_pct, *sh_left;
    lv_obj_t *sh_bm_count, *sh_play_label, *sh_play_time;
    lv_obj_t *sh_bm_btn;
    int sheet_open;
    int sh_title_ch;            /* chapter the title was fitted for */
    lv_timer_t *sheet_timer;    /* 6 s idle: the sheet closes */
    lv_obj_t *band, *band_icon, *band_l1, *band_l2;
    char band_for[64];          /* the error the band was shown for */
    int band_on;
    lv_timer_t *band_timer;
    lv_obj_t *toast, *toast_label;
    lv_obj_t *toast_undo;       /* "Undo" (accent) on the pill after a bookmark removal */
    int toast_act;              /* the pill is a target (Back to / Resumed / Undo) */
    lv_obj_t *hints;            /* first-launch overlay, NULL once seen */

    /* legacy hidden labels and hooks (host introspection) */
    char status_text[32];       /* host/selftest status word (no widget) */
    lv_obj_t *rewind_btn;
    lv_obj_t *save_btn;

    /* notice (strip state 2) / error (state 1) */
    char notice[48];
    lv_timer_t *notice_timer;
    char err1[32], err2[32];
    /* The last sentence narration was in (and its chapter): a gap or an
     * unmatched cue keeps the spoken page, so the browsing cue never flickers. */
    int last_spoken;
    const void *last_spoken_ch;

    /* "Back to where I was" (state 3) and "Resumed" (state 5) */
    int back_active, back_ch;
    int32_t back_ms;
    lv_timer_t *back_timer;
    int resumed;
    lv_timer_t *resumed_timer;

    /* bookmarks */
    ra_ui_bookmark_t bm[RA_UI_MAX_BOOKMARKS];
    int bm_count;
    int bm_serial;
    int bm_prompt;              /* Contents row with Delete revealed, -1 */
    int32_t keep_list_y;        /* Contents scroll kept across a relayout, -1 */
    int keep_bm_prompt;         /* Delete revealed kept across a relayout, -1 */
    int keep_at_bm;             /* the list stood at Bookmarks */
    int want_bm, contents_bm;   /* the next open / this one is the drawer's Bookmarks row */
    int bm_y;                   /* list y of the Bookmarks header */
    lv_obj_t *bm_tail;          /* room so that header can stand at the top */
    lv_timer_t *bm_prompt_timer;
    /* the last removal, while the notice offers Undo */
    ra_ui_bookmark_t undo_bm;
    int undo_at, undo_on;

    /* Contents panel */
    lv_obj_t *drawer;
    lv_obj_t *drawer_title;
    lv_obj_t *done_btn;
    lv_obj_t *chapter_list;
    struct {
        lv_obj_t *num, *now, *title, *sub, *check, *chev, *bar;
        int sub_y;          /* second line: right under a one-line title */
    } crow[CONTENTS_SLOTS];
    int chapter_first;
    ra_list_t contents;
    int chapter_btn_count;
    int loading_ch;             /* chapter row whose second line reads "Loading…", -1 */
    int drawer_open;
    int scrolled_cur;
    lv_obj_t *bm_header;
    struct {
        lv_obj_t *title, *sub, *chev, *chip, *chip_label, *del;
    } brow[RA_UI_MAX_BOOKMARKS];
    /* Search panel (open only while searching) and a jump waiting for its
     * chapter to bind */
    struct ra_search *search;
    int sj_pending, sj_ch, sj_line, sj_hit;
    char sj_key[32];
    /* A chosen result, held for the played jump's switch */
    int sx_ch, sx_line;
    char sx_key[32];
    int bm_built_serial, bm_built_count;
    /* Figures section between the chapters and Bookmarks */
    lv_obj_t *fig_header, *fig_tail;
    int fig_count, fig_first;
    uint8_t fig_index[RA_UI_MAX_FIGURES];  /* visible row to host index, skipping invalid entries */
    int fig_known;              /* host figure_count when the section was built, -1 dirty */
    int fig_section_h;          /* header + rows, 0 when hidden */

    /* Settings panel */
    ra_setpanel_t *setp;
    int settings_open;
    ra_settings_t set;
    int fam;
    int tr_arg;                 /* F11b: the argument of the switch a played slide runs */
    int fig_from;               /* F11b: the viewer opened from this row (zoom back), -2 Contents, -1 none */

    /* sleep timer */
    int sleep_running;
    uint32_t sleep_t0;
    uint32_t sleep_test_ms;

    /* one-finger press tracker (swipes, taps, holds) */
    struct {
        int down;
        int done;
        int held;           /* a hold fired: swallow the click */
        int still;          /* held still RA_UI_LONG_PRESS_MS: a hold, so a drag after it is no swipe */
        int long_tap;       /* released still after RA_UI_LONG_PRESS_MS: not a tap */
        int32_t x0, y0, x, y;
        int32_t moved;
        uint32_t t0, t_up;
        int page0, serial0; /* the page under the finger when it went down */
        int list_top0;      /* Contents list at its top when the finger went down */
        int tr;             /* F11: 0 undecided, 1 this press drags a transition, 2 none */
        int tr_kind;        /* RA_TR_* while tr == 1 */
        int tr_lib_hidden;  /* the Library root was hidden before its snapshot */
        int in_col;         /* F12: the press went down on the text column */
        int scroll;         /* F12: this press drags the column */
        int axis;           /* F12: past the slop, the press chose its axis (once) */
        int stopped;        /* F12: this press stopped a fling: never a tap */
        int eaten;          /* this press dismissed the first-launch hints: never a tap */
        ra_scroll_t track;
        int32_t at_press;   /* column offset when the finger went down */
    } sw;
    ra_ui_swipe_stats_t swipe_stats;

    /* chapter binding */
    ra_chapter_t *chapter;
    const char *const *texts;
    const uint8_t *para_start;
    const uint8_t *figure_slot;
    const ra_inline_map_t *inline_map;   /* "[Image K]" rows (ui/ra_inline.h) */
    const ra_rich_map_t *rich;           /* F5 styles, blocks and footnotes (ui/ra_rich.h) */
    lv_obj_t *note_scrim, *note_sheet, *note_title, *note_body;   /* F5 footnote sheet, made on first use */
    int note_open;                       /* 1-based note shown, 0 = closed */
    int note_top, note_from_y;           /* sheet at the top; y of the marker tapped */
    uint32_t stat_note_opens;
    ra_inline_view_t *inl;
    int chapter_serial;
    int built_serial;
    int label_count;            /* rows bound now */
    int label_capacity;         /* labels created (the pool) */
    page_label_t page_labels[RA_UI_MAX_LIVE_ROWS];
    /* Paragraph flow: pooled text lines, the items' column tops */
    flow_line_t *lines[RA_UI_MAX_LIVE_LINES];
    int line_capacity;          /* lines created (the pool) */
    int line_live;              /* lines bound now */
    int32_t *item_y;            /* item k's top (gaps included), item_y[count] the end */
    int item_y_cap;
    int hi_now;                 /* the sentence the lines tint (-1 none) */
    uint32_t stat_line_redraws; /* lines invalidated for a highlight change */
    int highlighted;
    /* F12 column */
    int32_t col_h, scroll, scroll_max;
    int col_serial, layout_serial;
    int first_row;
    int img_dirty;
    int seek_target;            /* a tapped sentence the backend has not reported yet, -1 */
    int8_t seek_play;           /* feedback 7: the play state a tap-to-seek keeps, -1 none */
    uint32_t seek_play_t0;
    int paused_by_scroll;       /* follow was paused by a drag (rejoins if still in view) */
    int menu_key, menu_form;
    struct {
        lv_timer_t *timer;
        int mode;               /* MO_* */
        uint32_t t_last;
        int32_t an_from, an_to;
        uint32_t an_t0, an_ms;
        int an_kind;            /* RA_UI_SCROLL_GLIDE or RA_UI_SCROLL_FINGER (bounce) */
    } mo;
    struct {
        int on, kind;
        uint32_t frames, first, last, worst;
        int32_t min_lead, y0, dist;
        uint16_t moved, full;   /* frames by pixel shift / by full redraw */
    } ep;
    ra_ui_scroll_stats_t scroll_stats;
    uint32_t stat_binds, stat_pool_full;
    int stat_live_max;
    char book_title[RA_TITLE_CAP];
    int chrome_open;
    uint32_t chrome_tick;

    /* F13: the rotation memo */
    int follow_hold;                /* spoken sentence a rotation placed: no glide until it changes, -1 */
    struct {
        int valid, to_land, serial;
        int32_t before, after;      /* scroll before and after the switch */
    } rot;
    ra_ui_layout_stats_t layout_stats;

    uint32_t stat_lv_sets;
    uint32_t stat_refreshes;
    uint32_t stat_theme_applies;
    uint32_t stat_theme_writes;

    btn_ctx_t btn_ctx[RA_UI_BTN_CHAPTER_BASE + CONTENTS_SLOTS];
    lv_obj_t *buttons[RA_UI_BTN_CHAPTER_BASE + CONTENTS_SLOTS];
};

/* ---- Small helpers ------------------------------------------------------- */

static void ui_status(ra_ui_t *ui, const char *text)
{
    if(ui->cbs.status) ui->cbs.status(ui->cbs.ctx, text);
}

static __attribute__((unused)) uint32_t page_count_of(const ra_ui_t *ui)
{
    if(!ui->chapter || ui->chapter->page_count <= 0) return 0;
    return (uint32_t)ui->chapter->page_count;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if(v < lo) return lo;
    if(v > hi) return hi;
    return v;
}

static void fmt_clock(char *out, size_t cap, int32_t ms)
{
    if(ms < 0) ms = 0;
    int s = (int)(ms / 1000);
    if(s >= 3600) lv_snprintf(out, cap, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else lv_snprintf(out, cap, "%d:%02d", s / 60, s % 60);
}

static int str_has(const char *s, const char *needle)
{
    if(s == NULL || needle == NULL) return 0;
    for(; *s; s++) {
        const char *a = s, *b = needle;
        while(*a && *b && *a == *b) { a++; b++; }
        if(*b == 0) return 1;
    }
    return 0;
}

/* "[Figure 12] caption" -> "caption" (the figure icon replaces the prefix).
 * The number may be dotted or lettered ("[Figure 9.II]", "[Figure 3a]"). */
static const char *figure_caption(const char *t)
{
    if(t == NULL) return "";
    const char *p = t;
    const char *pre = "[Figure ";
    while(*pre && *p == *pre) { p++; pre++; }
    if(*pre || *p < '0' || *p > '9') return t;
    int n = 0;
    while(n < 15 && p[n] && p[n] != ']' && p[n] != ' ') n++;
    if(p[n] != ']') return t;
    p += n + 1;
    while(*p == ' ') p++;
    return p;
}

/* N of a "[Figure N]" marker line as text ("12", "9.II", "3a"), "" when it
 * is not one. */
static void figure_number(const char *t, char *num, int cap)
{
    int n = 0;
    if(t != NULL && lv_strncmp(t, "[Figure ", 8) == 0)
        for(const char *p = t + 8; *p && *p != ']' && *p != ' ' && n < cap - 1; p++) num[n++] = *p;
    num[n] = 0;
}

/* The words of figure marker row i, before fitting to one line: always
 * "Figure N". When the book's next line is not that figure's own caption
 * ("Figure 1. The lighthouse ...", "Figure 9. II"), the marker's caption
 * follows after a middle dot, so a bare image keeps its alt text. */
static const char *marker_text(const char *const *texts, int count, int i, char *buf, int cap)
{
    const char *t = texts[i] ? texts[i] : "";
    const char *caption = figure_caption(t);
    if(caption == t) return t;
    char num[16];
    figure_number(t, num, (int)sizeof(num));
    int nn = (int)lv_strlen(num);
    const char *nx = i + 1 < count ? texts[i + 1] : NULL;
    while(nx && (*nx == ' ' || *nx == '\n')) nx++;
    int captioned = 0;
    if(nx && nn && lv_strncmp(nx, "Figure ", 7) == 0) {
        const char *p = nx + 7;
        int k = 0;
        while(k < nn && *p) {
            if(*p == ' ' && k > 0 && num[k - 1] == '.') { p++; continue; }   /* "9. II" */
            if(*p != num[k]) break;
            p++; k++;
        }
        captioned = k == nn && (*p == '.' || *p == ':' || *p == ' ' || *p == 0);
    }
    if(captioned || !*caption) lv_snprintf(buf, (uint32_t)cap, "Figure %s", num);
    else lv_snprintf(buf, (uint32_t)cap, "Figure %s \xC2\xB7 %s", num, caption);
    return buf;
}

/* Text width of a figure row: the column less the icon and the chevron. */
#define FIG_TEXT_W (RA_UI_SENT_TEXT_W - RA_UI_FIG_ICON_W - RA_UI_FIG_CHEV_W)

/* Copy at most cap-1 bytes of a UTF-8 string, never cutting a character,
 * adding "…" when it was cut. */
static void snippet_copy(char *dst, int cap, const char *src)
{
    int n = 0;
    if(src == NULL) src = "";
    int limit = cap - 4;   /* room for the 3-byte "…" and the terminator */
    while(src[n] && n < cap - 1) n++;
    if(src[n] == 0) { lv_strlcpy(dst, src, (size_t)cap); return; }
    n = limit;
    while(n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    for(int i = 0; i < n; i++) dst[i] = src[i];
    dst[n] = (char)0xE2; dst[n + 1] = (char)0x80; dst[n + 2] = (char)0xA6; dst[n + 3] = 0;
}

static void bubble(lv_obj_t *o)
{
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

static lv_obj_t *find_button(ra_ui_t *ui, int id)
{
    if(id < 0 || id >= RA_UI_BTN_COUNT) return NULL;
    if(id >= RA_UI_BTN_CHAPTER_BASE) {
        int slot = RA_UI_BTN_CHAPTER_BASE + (id - RA_UI_BTN_CHAPTER_BASE) % CONTENTS_SLOTS;
        return ui->btn_ctx[slot].id == id ? ui->buttons[slot] : NULL;
    }
    if(id >= RA_UI_BTN_FIGURE_ROW0) {
        int i = id - RA_UI_BTN_FIGURE_ROW0;
        int slot = RA_UI_BTN_FIGURE_ROW0 + i % CONTENTS_SLOTS;
        if(i >= ui->fig_count || ui->btn_ctx[slot].id != RA_UI_BTN_FIGURE_ROW0 + ui->fig_index[i]) return NULL;
        return ui->buttons[slot];
    }
    if(id >= RA_UI_BTN_SET_LIGHT && id <= RA_UI_BTN_SET_ACCENT_INDIGO)
        return ra_setpanel_segment(ui->setp, id - RA_UI_BTN_SET_LIGHT);
    if(id == RA_UI_BTN_SETTINGS_DONE) return ra_setpanel_back(ui->setp);
    return ui->buttons[id];
}

static void btn_event_cb(lv_event_t *e);
static void text_area_event_cb(lv_event_t *e);
static void sentence_event_cb(lv_event_t *e);
static void root_event_cb(lv_event_t *e);
static void notice_timer_cb(lv_timer_t *t);
static void back_timer_cb(lv_timer_t *t);
static void resumed_timer_cb(lv_timer_t *t);
static void bm_prompt_timer_cb(lv_timer_t *t);
static int ui_play(ra_ui_t *ui, int kind, int push, ra_trans_switch_fn sw, int arg);
static int sw_search_open(void *ctx);
static void set_pressed_sentence(ra_ui_t *ui, int s);
static int ui_open_figure_row(ra_ui_t *ui, int slot, int sentence);
static void on_bookmark_row(ra_ui_t *ui, int k);
static void chapter_scroll_cb(lv_event_t *e);
static void motion_stop(ra_ui_t *ui);
static int32_t follow_target(const ra_ui_t *ui, int s, int force);
static void refresh_bookmark_rows(ra_ui_t *ui);
static void refresh_figure_rows(ra_ui_t *ui);
static int bookmark_index(const ra_ui_t *ui, int chapter, int sentence);
static int current_chapter(const ra_ui_t *ui);
static int scroll_percent(const ra_ui_t *ui);
static int sheet_play(ra_ui_t *ui, int open);
static void sheet_show(ra_ui_t *ui, int open);
static void strip_action(ra_ui_t *ui);
static int search_apply(ra_ui_t *ui);
/* A full-screen panel covers the reader: Contents, Settings or Search. */
#define ui_panel(ui) ((ui)->drawer_open || (ui)->settings_open || (ui)->search != NULL)

#define SLEEP_NOTICE "Sleep timer \xC2\xB7 Paused"
#define HINT_TOAST   "Tap a sentence to hear it"

static void wire_button(ra_ui_t *ui, lv_obj_t *btn, int id)
{
    ui->btn_ctx[id].ui = ui;
    ui->btn_ctx[id].id = id;
    ui->buttons[id] = btn;
    lv_obj_add_event_cb(btn, btn_event_cb, LV_EVENT_CLICKED, &ui->btn_ctx[id]);
}

/* ---- Change-only LVGL setters (S1) ---------------------------------------
 * LVGL never compares on set: lv_label_set_text frees/mallocs/relayouts and
 * every lv_obj_set_style_* invalidates the object, even for identical values.
 * The refresh path goes through these helpers, which compare first and only
 * call LVGL on a real change. Each real write counts in ui->stat_lv_sets. */

static void ui_set_text(ra_ui_t *ui, lv_obj_t *o, const char *text)
{
    if(o == NULL) return;
    if(text == NULL) text = "";
    const char *cur = lv_label_get_text(o);
    if(cur != NULL && lv_strcmp(cur, text) == 0) return;
    lv_label_set_text(o, text);
    ui->stat_lv_sets++;
}

static int local_prop(lv_obj_t *o, lv_style_prop_t prop, lv_style_value_t *v)
{
    return lv_obj_get_local_style_prop(o, prop, v, LV_PART_MAIN | LV_STATE_DEFAULT) == LV_STYLE_RES_FOUND;
}

static void ui_set_text_color(ra_ui_t *ui, lv_obj_t *o, uint32_t hex)
{
    if(o == NULL) return;
    lv_color_t c = HEX(hex);
    lv_style_value_t v;
    if(local_prop(o, LV_STYLE_TEXT_COLOR, &v) && lv_color_eq(v.color, c)) return;
    lv_obj_set_style_text_color(o, c, 0);
    ui->stat_lv_sets++;
}

static void ui_set_img_color(ra_ui_t *ui, lv_obj_t *o, uint32_t hex)
{
    if(o == NULL) return;
    lv_color_t c = HEX(hex);
    lv_style_value_t v;
    if(local_prop(o, LV_STYLE_IMAGE_RECOLOR, &v) && lv_color_eq(v.color, c)) return;
    lv_obj_set_style_image_recolor(o, c, 0);
    ui->stat_lv_sets++;
}

static void ui_set_bg_color(ra_ui_t *ui, lv_obj_t *o, uint32_t hex)
{
    if(o == NULL) return;
    lv_color_t c = HEX(hex);
    lv_style_value_t v;
    if(local_prop(o, LV_STYLE_BG_COLOR, &v) && lv_color_eq(v.color, c)) return;
    lv_obj_set_style_bg_color(o, c, 0);
    ui->stat_lv_sets++;
}

static void ui_set_bg_opa(ra_ui_t *ui, lv_obj_t *o, lv_opa_t opa)
{
    if(o == NULL) return;
    lv_style_value_t v;
    if(local_prop(o, LV_STYLE_BG_OPA, &v) && v.num == (int32_t)opa) return;
    lv_obj_set_style_bg_opa(o, opa, 0);
    ui->stat_lv_sets++;
}

static void ui_set_hidden(ra_ui_t *ui, lv_obj_t *o, int hidden)
{
    if(o == NULL) return;
    if((lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) ? 1 : 0) == (hidden ? 1 : 0)) return;
    if(hidden) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    ui->stat_lv_sets++;
}

static void ui_set_clickable(ra_ui_t *ui, lv_obj_t *o, int on)
{
    if(o == NULL) return;
    if((lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) ? 1 : 0) == (on ? 1 : 0)) return;
    if(on) lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    else lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    ui->stat_lv_sets++;
}

static void ui_set_icon(ra_ui_t *ui, lv_obj_t *img, int icon, int px)
{
    if(img == NULL || icon < 0) return;
    if(ra_w_icon_set(img, icon, px)) ui->stat_lv_sets++;
}

static void ui_set_pos(ra_ui_t *ui, lv_obj_t *o, int x, int y)
{
    if(o == NULL) return;
    if(lv_obj_get_style_x(o, LV_PART_MAIN) == x && lv_obj_get_style_y(o, LV_PART_MAIN) == y) return;
    lv_obj_set_pos(o, x, y);
    ui->stat_lv_sets++;
}

static void ui_set_rect(ra_ui_t *ui, lv_obj_t *o, int x, int y, int w, int h)
{
    if(o == NULL) return;
    ui_set_pos(ui, o, x, y);
    if(lv_obj_get_style_width(o, LV_PART_MAIN) == w && lv_obj_get_style_height(o, LV_PART_MAIN) == h) return;
    lv_obj_set_size(o, w, h);
    ui->stat_lv_sets++;
}

/* ---- Widget tree construction ------------------------------------------- */

/* ---- Rev 4 chrome: state bar, sheet, band, pill, hints -------------------- */

static void build_state_bar(ra_ui_t *ui)
{
    /* Touch 0..240 x 412..432; the ledge is drawn at 424..432 (its contact
     * shadow 418..424 stays inside this object). No press look: the
     * drawer's motion is the feedback (depth-system.md 5). */
    ui->chrome_bottom = ra_w_box(ui->root, 0, geo.h - RA_UI_STRIP_H, geo.w, RA_UI_STRIP_H, COL_PAPER, LV_OPA_TRANSP);
    lv_obj_add_flag(ui->chrome_bottom, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->chrome_bottom);
    wire_button(ui, ui->chrome_bottom, RA_UI_BTN_STRIP);
    /* Feedback 4: the floating status pill (L4 r20, 40 tall, centred, 376..
     * 416): state disc, chapter % and time left; browsing: now_reading and
     * "Back". A tap opens the drawer (browsing: glides back). The paper
     * under 412 stays a pull-up/tap target as the old bar was. */
    ui->pill = ra_comp_pill(ui->root, geo.w, LAY->pill_y);
    bubble(ui->pill);
    ui->b_btn = ui->pill;
    wire_button(ui, ui->b_btn, RA_UI_BTN_STRIP);
    ui->buttons[RA_UI_BTN_FOLLOW] = ui->b_btn;
    ui->bar_glyph = ra_w_icon(ui->chrome_bottom, 0, 0, RA_ICON_NOW_READING, 16, COL_ACCENT);
    lv_obj_add_flag(ui->bar_glyph, LV_OBJ_FLAG_HIDDEN);
    ui->bar_head = BAR_X0;
    ui->bar_dot = BAR_DOT_PAUSE;
    ui->b_icon_id = -1;
    ui->strip_state = 0;

    /* Legacy hidden hooks (never drawn, never clickable). */
    ui->rewind_btn = ra_w_button(ui->root, 0, 0, 1, 1);
    lv_obj_add_flag(ui->rewind_btn, LV_OBJ_FLAG_HIDDEN);
    wire_button(ui, ui->rewind_btn, RA_UI_BTN_REWIND15);
    ui->save_btn = ra_w_button(ui->root, 0, 0, 1, 1);
    lv_obj_add_flag(ui->save_btn, LV_OBJ_FLAG_HIDDEN);
    wire_button(ui, ui->save_btn, RA_UI_BTN_BOOKMARK);
    ui->chrome_open = 1;
}

static void sheet_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    if(lv_event_get_code(e) == LV_EVENT_REFR_EXT_DRAW_SIZE) {
        lv_event_set_ext_draw_size(e, ra_comp_reach(RA_E3, RA_R_XL, RA_CORNER_TL | RA_CORNER_TR, 0));
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    ra_comp_draw_body(layer, &a, RA_E3, RA_R_XL, RA_C_SHEET, RA_CORNER_TL | RA_CORNER_TR);
}

static lv_obj_t *sheet_row(ra_ui_t *ui, int y, int icon, int icon_px, const char *text, lv_obj_t **out_label)
{
    /* components.md 3.3 / 3.7: a List row on the Sheet, no rules between
     * rows; a 24 px icon at x 20, the label at x 56, the chevron at W-36. */
    const ra_rect_t *R = &LAY->sheet_rows;
    if(LAY->sheet_tiles) {
        /* Landscape: five tiles in one line, the icon over its label. */
        int w = R->w / 5, th = lv_font_get_line_height(FONT_UI);
        lv_obj_t *tile = ra_w_button(ui->sheet, R->x + y / RA_UI_SHEET_ROW_H * w, R->y, w, R->h);
        ra_w_pressable(tile, COL_ACCENT_FILL);
        bubble(tile);
        lv_obj_t *ti = ra_w_icon(tile, (w - icon_px) / 2, 10, icon, icon_px, COL_ACCENT);
        ra_w_icon_states(ti, COL_ACCENT, COL_ACCENT);
        lv_obj_t *tl = ra_w_label(tile, 0, 40, w, th, text, FONT_UI, COL_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
        ra_w_text_states(tl, COL_INK, COL_INK);
        if(out_label) *out_label = tl;
        return tile;
    }
    lv_obj_t *row = ra_w_button(ui->sheet, R->x, R->y + y, R->w, RA_UI_SHEET_ROW_H);
    ra_w_pressable(row, COL_ACCENT_FILL);
    bubble(row);
    int lh = lv_font_get_line_height(FONT_ROW);
    lv_obj_t *im = ra_w_icon(row, 20 + (24 - icon_px) / 2, (RA_UI_SHEET_ROW_H - icon_px) / 2, icon, icon_px,
                             COL_ACCENT);
    ra_w_icon_states(im, COL_ACCENT, COL_ACCENT);
    lv_obj_t *l = ra_w_label(row, 56, (RA_UI_SHEET_ROW_H - lh) / 2, 120, lh, text, FONT_ROW, COL_INK,
                             LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(l, COL_INK, COL_INK);
    if(out_label) *out_label = l;
    return row;
}

/* A row's chevron; a tile has none. */
static lv_obj_t *sheet_chevron(lv_obj_t *row)
{
    lv_obj_t *im = ra_w_icon(row, LAY->sheet_tiles ? 0 : 204, 14, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
    ra_w_icon_states(im, COL_INK_SOFT, COL_INK_SOFT);
    if(LAY->sheet_tiles) lv_obj_add_flag(im, LV_OBJ_FLAG_HIDDEN);
    return im;
}

static void scrim_cb(lv_event_t *e);
static void sheet_timer_cb(lv_timer_t *t);

/* The drawer's grabber: ink_faint on Dark, line_strong on Light (two
 * fields, so the recolour walk cannot map it; ra_ui_apply_theme sets it). */
static uint32_t sheet_grab_color(void)
{
    return ra_theme_get() == RA_THEME_DARK ? PAL->ink_faint : PAL->line_strong;
}

static void build_sheet(ra_ui_t *ui)
{
    /* The page dim at rest: 0..124 (the sheet's corners round over it). */
    const ra_layout_t *L = LAY;
    const ra_rect_t *I = &L->sheet_info;
    ui->scrim = ra_w_box(ui->root, 0, 0, L->w, L->sheet_y + 14, 0x000000, RA_DEPTH_DIM_OPA);
    lv_obj_add_flag(ui->scrim, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->scrim);
    lv_obj_add_event_cb(ui->scrim, scrim_cb, LV_EVENT_CLICKED, ui);
    lv_obj_add_flag(ui->scrim, LV_OBJ_FLAG_HIDDEN);

    ui->sheet = ra_w_box(ui->root, 0, L->sheet_y, L->w, L->h - L->sheet_y, COL_PAPER, LV_OPA_TRANSP);
    lv_obj_add_flag(ui->sheet, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->sheet);
    lv_obj_add_event_cb(ui->sheet, sheet_draw_cb, LV_EVENT_DRAW_MAIN_BEGIN, ui);
    lv_obj_add_event_cb(ui->sheet, sheet_draw_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, ui);
    lv_obj_refresh_ext_draw_size(ui->sheet);
    int lh = lv_font_get_line_height(FONT_UI);

    lv_obj_t *grab = ra_w_box(ui->sheet, I->x + (I->w - 36) / 2, 8, 36, 4, sheet_grab_color(), LV_OPA_COVER);
    lv_obj_set_style_radius(grab, 2, 0);
    ui->sheet_grab = grab;

    ra_trans_set_sheet_top(L->sheet_y);
    /* Feedback 6: Library and Settings are rows like the others (24 px
     * icons), below Contents, Bookmarks and Search; each opens its screen
     * with the slide (ui_play), never a cut. */
    ui->chrome_library_btn = ui->chrome_library_label = ui->gear_btn = NULL;

    /* "Chapter N of M" (sheet y 24), the title on two lines (45 / 69). */
    /* The info block: stacked over the rows in portrait, left of them in
     * landscape (the layout table's sheet_info). */
    const int ix = I->x + 20, iy = I->y, iw = I->w - 40;
    ui->sh_over = ra_w_label(ui->sheet, ix, iy + 24, iw, lh, "", FONT_UI, COL_INK_SOFT, LV_LABEL_LONG_MODE_CLIP,
                             LV_TEXT_ALIGN_LEFT);
    /* The title follows the font family (ra_font_head), as screen titles do. */
    ui->sh_title = ra_w_label(ui->sheet, ix, iy + 45, iw, 24 * L->sheet_title_lines, "", ra_font_head, COL_INK, LV_LABEL_LONG_MODE_WRAP,
                              LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_line_space(ui->sh_title, 24 - lv_font_get_line_height(ra_font_head), 0);
    ui->sh_title_ch = -2;
    /* Progress 20..220 x 106..108 (sheet y), labels at 114; under a title of
     * more than two lines all three move down (render_sheet). */
    ui->sh_track = ra_w_box(ui->sheet, ix, iy + 106, iw, 2, COL_TRACK_, LV_OPA_COVER);
    ui->sh_fill = ra_w_box(ui->sh_track, 0, 0, 0, 2, COL_ACCENT, LV_OPA_COVER);
    /* "35% of book" and "0:30 left" side by side when the column has the
     * room (portrait, 200 px), else one under the other (landscape). */
    int two = iw < 180;
    ui->sh_pct = ra_w_label(ui->sheet, ix, iy + 114, two ? iw : iw / 2, lh, "", FONT_UI, COL_INK_SOFT,
                            LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ui->sh_left = ra_w_label(ui->sheet, two ? ix : ix + iw / 2, iy + 114 + (two ? lh + 2 : 0), two ? iw : iw - iw / 2, lh, "",
                             FONT_UI, COL_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, two ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_RIGHT);

    if(L->sheet_tiles) {
        /* One line each: the title, then chapter / book / time left, the
         * progress line, and the tiles under it. */
        lv_obj_set_pos(ui->sh_title, ix, 20);
        lv_obj_set_pos(ui->sh_over, ix, 48);
        lv_obj_set_width(ui->sh_over, iw / 3);
        lv_obj_set_pos(ui->sh_pct, ix + iw / 3, 48);
        lv_obj_set_width(ui->sh_pct, iw / 3);
        lv_obj_set_style_text_align(ui->sh_pct, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(ui->sh_left, ix + iw - iw / 3, 48);
        lv_obj_set_width(ui->sh_left, iw / 3);
        lv_obj_set_pos(ui->sh_track, ix, 72);
    }

    int ry = 0;                          /* rows from the table's sheet_rows (sheet_row) */
    ui->menu_btn = sheet_row(ui, ry, RA_ICON_CONTENTS, 24, "Contents", &ui->menu_label);
    ui->menu_icon = NULL;
    ui->b_chev = sheet_chevron(ui->menu_btn);
    wire_button(ui, ui->menu_btn, RA_UI_BTN_DRAWER_TOGGLE);
    ui->menu_label = NULL;      /* the row says "Contents"; the position is host text only */

    ui->sh_bm_btn = sheet_row(ui, ry + RA_UI_SHEET_ROW_H, RA_ICON_BOOKMARK, 24, "Bookmarks", NULL);
    if(L->sheet_tiles)
        ui->sh_bm_count = ra_w_label(ui->sh_bm_btn, L->sheet_rows.w / 10 + 14, 8, 26, lh, "", FONT_UI, COL_INK_SOFT,
                                     LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    else
        ui->sh_bm_count = ra_w_label(ui->sh_bm_btn, 150, (RA_UI_SHEET_ROW_H - lh) / 2, 46, lh, "", FONT_UI, COL_INK_SOFT,
                                     LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    ra_w_text_states(ui->sh_bm_count, COL_INK_SOFT, COL_INK_SOFT);
    sheet_chevron(ui->sh_bm_btn);
    wire_button(ui, ui->sh_bm_btn, RA_UI_BTN_BOOKMARK_LIST);

    /* Search: no gesture reaches it, so the drawer lists it. */
    lv_obj_t *srow = sheet_row(ui, ry + 2 * RA_UI_SHEET_ROW_H, RA_ICON_SEARCH, 24, "Search", NULL);
    sheet_chevron(srow);
    wire_button(ui, srow, RA_UI_BTN_SEARCH);

    ui->chrome_library_btn = sheet_row(ui, ry + 3 * RA_UI_SHEET_ROW_H, RA_ICON_LIBRARY, 24, "Library",
                                       &ui->chrome_library_label);
    sheet_chevron(ui->chrome_library_btn);
    wire_button(ui, ui->chrome_library_btn, RA_UI_BTN_LIBRARY);

    ui->gear_btn = sheet_row(ui, ry + 4 * RA_UI_SHEET_ROW_H, RA_ICON_SETTINGS, 24, "Settings", NULL);
    sheet_chevron(ui->gear_btn);
    wire_button(ui, ui->gear_btn, RA_UI_BTN_SETTINGS);
    ui->a_btn = ui->a_icon = ui->sh_play_label = ui->sh_play_time = NULL;
    ui->a_icon_id = RA_ICON_PAUSE;

    lv_obj_add_flag(ui->sheet, LV_OBJ_FLAG_HIDDEN);
    ui->sheet_open = 0;
    ui->sheet_timer = lv_timer_create(sheet_timer_cb, RA_UI_SHEET_IDLE_MS, ui);
    if(ui->sheet_timer) lv_timer_pause(ui->sheet_timer);
}

/* Toast / band (components.md 3.12): E4 r12 float; the notice pill E4 r16;
 * hint cards E4 r12. */
static const ra_w_depth_t k_band_depth = { RA_E4, RA_R_L, RA_C_FLOAT, RA_B_PRESS };
static const ra_w_depth_t k_pill_depth = { RA_E4, 16, RA_C_FLOAT, RA_B_PRESS };   /* 3.9: sinks to E1 */
static const ra_w_depth_t k_hint_depth = { RA_E4, RA_R_L, RA_C_FLOAT, 0 };

static void band_cb(lv_event_t *e);
static void band_timer_cb(lv_timer_t *t);
static void toast_cb(lv_event_t *e);

static void build_layers(ra_ui_t *ui)
{
    int lh = lv_font_get_line_height(FONT_UI);
    /* Band 12..228 x 352..412: the last three grid rows (L4). */
    const ra_rect_t *B = &LAY->band;
    ui->band = ra_w_box(ui->root, B->x, B->y, B->w, B->h, COL_PAPER, LV_OPA_TRANSP);
    lv_obj_add_flag(ui->band, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->band);
    ra_w_depth(ui->band, &k_band_depth);
    lv_obj_add_event_cb(ui->band, band_cb, LV_EVENT_CLICKED, ui);
    ui->band_icon = ra_w_icon(ui->band, 12, 20, RA_ICON_WARNING, 20, COL_WARN);
    ui->band_l1 = ra_w_label(ui->band, 44, 21 - lh / 2, B->w - 52, lh, "", FONT_UI, COL_WARN, LV_LABEL_LONG_MODE_DOTS,
                             LV_TEXT_ALIGN_LEFT);
    ui->band_l2 = ra_w_label(ui->band, 44, 41 - lh / 2, B->w - 52, lh, "", FONT_UI, COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS,
                             LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(ui->band, LV_OBJ_FLAG_HIDDEN);
    ui->band_timer = lv_timer_create(band_timer_cb, RA_UI_BAND_MS, ui);
    if(ui->band_timer) lv_timer_pause(ui->band_timer);

    /* Notices: an L4 pill r16, 32 tall, text + 32 wide, centred, 380..412. */
    ui->toast = ra_w_box(ui->root, 20, LAY->toast_y, 200, 32, COL_PAPER, LV_OPA_TRANSP);
    bubble(ui->toast);
    ra_w_depth(ui->toast, &k_pill_depth);
    lv_obj_add_event_cb(ui->toast, toast_cb, LV_EVENT_CLICKED, ui);
    ui->toast_label = ra_w_label(ui->toast, 16, (32 - lh) / 2, 168, lh, "", FONT_UI, COL_INK,
                                 LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    /* Undo after a bookmark removal: SemiBold accent, right of the message. */
    int slh = lv_font_get_line_height(&ra_font_ui14sb);
    ui->toast_undo = ra_w_label(ui->toast, 16, (32 - slh) / 2, ra_w_text_w(RA_UI_UNDO_TEXT, &ra_font_ui14sb), slh,
                                RA_UI_UNDO_TEXT, &ra_font_ui14sb, COL_ACCENT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(ui->toast_undo, LV_OBJ_FLAG_HIDDEN);
    /* a 32 px pill, a 44 px target while it is one (Back to, Resumed, Undo) */
    lv_obj_set_ext_click_area(ui->toast, 6);
    lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
}

/* First launch (hints & RA_HINT_OVERLAY): the page dims and three L4 cards
 * point at the edges. Not a target: the first touch anywhere dismisses all
 * three and still does what it does (root_event_cb). */
static void build_hints(ra_ui_t *ui)
{
    if(ui->hints || !(ui->set.hints & RA_HINT_OVERLAY)) return;
    /* F13: written per layout, each card beside the edge it explains. */
    const ra_layout_t *L = LAY;
    ui->hints = ra_w_box(ui->root, 0, 0, L->w, L->h, 0x000000, RA_DEPTH_DIM_OPA);
    for(int i = 0; i < 3; i++) {
        const ra_rect_t *r = &L->hint[i];
        /* Measured: the card grows to its words (never clipped), upward
         * when it would leave the screen at the bottom. */
        lv_point_t sz;
        lv_text_get_size(&sz, L->hint_text[i], FONT_UI, 0, 0, r->w - 24, LV_TEXT_FLAG_NONE);
        int h = sz.y + 12 > r->h ? sz.y + 12 : r->h, y = r->y;
        if(y + h > L->h - 4) y = L->h - 4 - h;
        lv_obj_t *c = ra_w_box(ui->hints, r->x, y, r->w, h, COL_PAPER, LV_OPA_TRANSP);
        ra_w_depth(c, &k_hint_depth);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
        ra_w_label(c, 12, (h - sz.y) / 2, r->w - 24, sz.y, L->hint_text[i], FONT_UI, COL_INK, LV_LABEL_LONG_MODE_WRAP,
                   LV_TEXT_ALIGN_LEFT);
    }
}

static void hints_seen(ra_ui_t *ui, int bits)
{
    if(!(ui->set.hints & bits)) return;
    ui->set.hints &= ~bits;
    if((bits & RA_HINT_OVERLAY) && ui->hints) {
        lv_obj_delete(ui->hints);
        ui->hints = NULL;
    }
    if(ui->cbs.settings_changed) ui->cbs.settings_changed(ui->cbs.ctx, &ui->set, RA_UI_SET_HINTS);
}

/* The text runs to the foot of the screen in every state: the status pill,
 * the notices and the band float over it and reserve nothing (the scroll
 * shift keeps them still, ra_present_fixed). */
static int32_t text_bottom(const ra_ui_t *ui)
{
    (void)ui;
    return LAY->h - LAY->away_foot;
}

static int fade_bottom(const ra_ui_t *ui)
{
    (void)ui;
    return LAY->away_fade;
}

/* The fades over the text and the scroll thumb's lane follow the layout
 * (portrait and the F13 landscape page): built once, re-placed on a turn. */
static void overlays_place(ra_ui_t *ui)
{
    int foot = geo.h - text_bottom(ui);
    if(ui->edges)
        ra_comp_edges_place(ui->edges, 0, 0, geo.text_w, geo.h, RA_UI_TEXT_COL_Y + RA_UI_FADE_TOP, RA_UI_TEXT_COL_Y,
                            fade_bottom(ui) + foot, foot);
    if(ui->sbar)
        ra_comp_scroll_thumb_place(ui->sbar, RA_UI_SCROLLBAR_X, RA_UI_TEXT_COL_Y + RA_UI_FADE_TOP,
                                   text_bottom(ui) - RA_UI_TEXT_COL_Y - RA_UI_FADE_TOP - fade_bottom(ui));
}

static void build_reader(ra_ui_t *ui)
{
    /* The text area is ONE clickable viewport the full screen width
     * (0..240, 52..376): taps resolve by the finger's y (section 7.3), so
     * sentence labels are not targets and the 16 px of paper beside the
     * text belong to the sentence at that height. Inside it the chapter
     * column (F12) scrolls vertically under the finger; text is set in
     * 16..224. */
    ui->text_area = ra_w_box(ui->root, 0, RA_UI_TEXT_COL_Y, geo.text_w,
                             RA_UI_TEXT_COL_H, COL_PAPER, LV_OPA_TRANSP);
    lv_obj_add_flag(ui->text_area, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->text_area);
    lv_obj_add_event_cb(ui->text_area, text_area_event_cb, LV_EVENT_ALL, ui);

    /* Bind the full window ahead of the moving edge. Clipping at the
     * solid inset also clips every invalidation from a recycled line. */
    ui->text_clip = ra_w_box(ui->text_area, 0, 0, geo.text_w, text_bottom(ui) - RA_UI_TEXT_COL_Y,
                             COL_PAPER, LV_OPA_TRANSP);
    lv_obj_remove_flag(ui->text_clip, LV_OBJ_FLAG_CLICKABLE);
    ui->col = ra_w_box(ui->text_clip, 0, 0, geo.text_w, RA_UI_TEXT_COL_H, COL_PAPER, LV_OPA_TRANSP);
    lv_obj_add_flag(ui->col, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(ui->col, LV_OBJ_FLAG_GESTURE_BUBBLE);

    /* Highlight bar (12..16) and bookmark marks (220..236) live in the side
     * margins of the column, never targets themselves. */
    ui->mark_bar = ra_w_box(ui->col, RA_UI_MARK_BAR_X, 0, RA_UI_MARK_BAR_W, 20, COL_MARK_BAR, LV_OPA_COVER);
    lv_obj_add_flag(ui->mark_bar, LV_OBJ_FLAG_HIDDEN);
    ui->word.s = ui->word.w = -1;
    for(int i = 0; i < BM_MARKS; i++) {
        ui->bm_mark[i] = ra_w_icon(ui->col, BM_MARK_X, 0, RA_ICON_BOOKMARK, 16, COL_ACCENT);
        lv_obj_add_flag(ui->bm_mark[i], LV_OBJ_FLAG_HIDDEN);
    }
    /* Paper over the text from a line's top down to the band (at rest: the
     * line the band would cut; with the notice pill: every line that
     * reaches the pill), so no line ever shows in part. Not a target. */
    ui->veil = ra_w_box(ui->root, 0, RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H, RA_UI_SCROLLBAR_X, 1, COL_PAPER, LV_OPA_COVER);
    lv_obj_remove_flag(ui->veil, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ui->veil, LV_OBJ_FLAG_HIDDEN);
    /* Over the text, under the chrome: the fades (top 24 under the inset,
     * bottom 56 above a solid foot behind the pill) with fixed alpha ramps,
     * then the scroll thumb. Neither is a target. */
    ui->edges = ra_comp_edges(ui->root, 0, 0, geo.w, geo.h, RA_UI_TEXT_COL_Y + RA_UI_FADE_TOP, RA_UI_TEXT_COL_Y,
                              RA_UI_FADE_BOTTOM + (geo.h - RA_UI_TEXT_COL_Y - RA_UI_TEXT_COL_H),
                              geo.h - RA_UI_TEXT_COL_Y - RA_UI_TEXT_COL_H);
    ui->sbar = ra_comp_scroll_thumb(ui->root, RA_UI_SCROLLBAR_X, RA_UI_TEXT_COL_Y + RA_UI_FADE_TOP,
                                    text_bottom(ui) - RA_UI_TEXT_COL_Y - RA_UI_FADE_TOP - RA_UI_FADE_BOTTOM);
    overlays_place(ui);
    ui->marks_page = -1;
    ui->marks_serial = -1;
    ui->pressed_sentence = -1;
    ui->press_cand = -1;
}

/* One Contents chapter row slot (pitch 58). */
static lv_obj_t *build_chapter_row(ra_ui_t *ui, int slot)
{
    lv_obj_t *row = ra_w_button(ui->chapter_list, 0, 0, geo.w, CHAPTER_ROW_H);
    lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_style_bg_color(row, HEX(COL_MARK_TINT), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    ra_w_pressable(row, COL_ACCENT_FILL);
    bubble(row);
    int lh = lv_font_get_line_height(FONT_UI);
    ui->crow[slot].bar = ra_w_box(row, 0, 0, 4, CHAPTER_ROW_H - 1, COL_MARK_BAR, LV_OPA_COVER);
    lv_obj_add_flag(ui->crow[slot].bar, LV_OBJ_FLAG_HIDDEN);
    /* Number on every row (the current one too); title on up to two lines
     * (dots after the second); second line with now_reading (current) or
     * check (finished) in front of it. */
    ui->crow[slot].num = ra_w_label(row, 8, 9 + 1, 28, lh, "", FONT_UI, COL_INK_SOFT,
                                    LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    ra_w_text_states(ui->crow[slot].num, COL_INK_SOFT, COL_ON_ACCENT);
    ui->crow[slot].now = ra_w_icon(row, 44, CROW_SUB_Y + 1, RA_ICON_NOW_READING, 16, COL_ACCENT);
    ra_w_icon_states(ui->crow[slot].now, COL_ACCENT, COL_ON_ACCENT);
    lv_obj_add_flag(ui->crow[slot].now, LV_OBJ_FLAG_HIDDEN);
    ui->crow[slot].title = ra_w_label(row, 44, 8, geo.w - 80, 2 * lv_font_get_line_height(FONT_ROW), "", FONT_ROW, COL_INK,
                                      LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->crow[slot].title, COL_INK, COL_ON_ACCENT);
    ui->crow[slot].check = ra_w_icon(row, 44, CROW_SUB_Y + 1, RA_ICON_CHECK, 16, COL_INK_SOFT);
    ra_w_icon_states(ui->crow[slot].check, COL_INK_SOFT, COL_ON_ACCENT);
    lv_obj_add_flag(ui->crow[slot].check, LV_OBJ_FLAG_HIDDEN);
    ui->crow[slot].sub = ra_w_label(row, 44, CROW_SUB_Y, geo.w - 80, lh, "", FONT_UI, COL_INK_SOFT,
                                    LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->crow[slot].sub, COL_INK_SOFT, COL_ON_ACCENT);
    ui->crow[slot].chev = ra_w_icon(row, geo.w - 24, (CHAPTER_ROW_H - 16) / 2, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
    ra_w_icon_states(ui->crow[slot].chev, COL_INK_SOFT, COL_ON_ACCENT);
    ra_w_rule(row, 16, CHAPTER_ROW_H - 1, geo.w - 16);
    return row;
}

static void build_drawer(ra_ui_t *ui)
{
    /* Full-screen Contents panel, opaque to touch (rule 4). */
    ui->drawer = ra_w_box(ui->root, 0, 0, geo.w, geo.h, COL_PAPER, LV_OPA_COVER);
    lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->drawer);
    /* The compact header of every list (F13, both layouts): a back arrow,
     * then the title. The left-edge swipe or a pull down at the top of the
     * list closes Contents too. */
    lv_obj_t *bar = ra_comp_header(ui->drawer, geo.w, 16, "Contents", NULL, &ui->drawer_title, NULL);
    bubble(bar);
    ui->done_btn = ra_comp_header_back(bar);
    bubble(ui->done_btn);
    wire_button(ui, ui->done_btn, RA_UI_BTN_DRAWER_DONE);

    ui->chapter_list = ra_w_box(ui->drawer, 0, LIST_Y, geo.w, geo.h - LIST_Y, COL_PAPER, LV_OPA_TRANSP);
    ra_list_init(&ui->contents, ui->chapter_list, RA_PULL_TOP);
    bubble(ui->chapter_list);

    int n = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : 0;
    if(n < 0) n = 0;
    if(n > RA_UI_MAX_CHAPTER_BUTTONS) n = RA_UI_MAX_CHAPTER_BUTTONS;
    ui->chapter_btn_count = n;
    /* Keep the scroll extent constant as the visible rows move. */
    if(n > CONTENTS_SLOTS) ra_w_box(ui->chapter_list, 0, n * CHAPTER_ROW_H - 1, 1, 1, COL_PAPER, LV_OPA_TRANSP);
    for(int i = 0; i < n && i < CONTENTS_SLOTS; i++) {
        lv_obj_t *row = build_chapter_row(ui, i);
        wire_button(ui, row, RA_UI_BTN_CHAPTER_BASE + i);
        ui->btn_ctx[RA_UI_BTN_CHAPTER_BASE + i].id = -1;   /* bound on first display */
    }
    lv_obj_add_event_cb(ui->chapter_list, chapter_scroll_cb, LV_EVENT_SCROLL, ui);

    /* Figures section (built on open when the book has figures). */
    ui->fig_header = NULL;
    ui->fig_count = 0;
    ui->fig_known = -1;
    ui->fig_section_h = 0;
    /* Bookmarks section (built when the list has bookmarks). */
    ui->bm_header = ui->bm_tail = NULL;
    ui->bm_built_serial = -1;
    ui->bm_built_count = 0;
    ui->bm_prompt = -1;

    lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
    ui->drawer_open = 0;
}

static void setp_chose(void *ctx, int what, int value)
{
    ra_ui_t *ui = ctx;
    ra_ui_choose_setting(ui, what, value);
}

static int sw_settings(void *ctx);
static void pill_timer_cb(lv_timer_t *t);

static void setp_close(void *ctx)
{
    ra_ui_t *ui = ctx;
    if(ui->settings_open) ui_play(ui, RA_TR_SETTINGS, RA_TR_PLAY_PUSH, sw_settings, 0);
}

ra_ui_t *ra_ui_create(lv_obj_t *parent, const ra_ui_callbacks_t *cbs)
{
    if(parent == NULL) parent = lv_screen_active();
    if(parent == NULL || cbs == NULL) return NULL;

    ra_ui_t *ui = lv_malloc_zeroed(sizeof(*ui));
    if(ui == NULL) return NULL;
    geo = ra_layout()->land ? GEO_LANDSCAPE : GEO_PORTRAIT;   /* F13: built at the host's current layout */
    ra_trans_set_size(geo.w, geo.h);
    ui->cbs = *cbs;
    ui->built_serial = -1;
    ui->col_serial = -1;
    ui->seek_target = -1;
    ui->seek_play = -1;
    ui->menu_key = -1;
    ui->scroll_stats.min_lead_ever_ms = -1;
    ui->scroll_stats.min_lead_ms = -1;
    ui->highlighted = -1;
    ui->hi_now = -1;
    ui->scrolled_cur = -1;
    ui->chapter_btn_count = 0;
    ui->loading_ch = -1;
    ui->fig_from = -1;
    ui->fig_wait_s = -1;
    ui->follow_hold = -1;
    ui->layout_stats.last_anchor = -1;
    ui->pal = ra_theme();
    ra_settings_defaults(&ui->set);
    ui->set.hints = 0;          /* the host's settings (ra_ui_set_settings) turn hints on */
    ui->set.theme = ra_theme_get();
    ui->set.font = ra_font_family_get();
    ui->fam = ra_font_family_get();

    lv_obj_set_style_bg_color(parent, HEX(COL_PAPER), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    /* A label made without an explicit font never falls back to Montserrat. */
    lv_obj_set_style_text_font(parent, FONT_UI, 0);

    ui->root = ra_w_box(parent, 0, 0, geo.w, geo.h, COL_PAPER, LV_OPA_COVER);
    lv_obj_set_style_text_font(ui->root, FONT_UI, 0);
    lv_obj_add_flag(ui->root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ui->root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(ui->root, root_event_cb, LV_EVENT_ALL, ui);

    build_reader(ui);
    build_state_bar(ui);
    build_layers(ui);
    build_sheet(ui);
    build_drawer(ui);
    ra_setpanel_cbs_t sc;
    lv_memzero(&sc, sizeof(sc));
    sc.ctx = ui;
    sc.chose = setp_chose;
    sc.close = setp_close;
    ui->setp = ra_setpanel_create(ui->root, &sc);

    ui->notice_timer = lv_timer_create(notice_timer_cb, RA_UI_NOTICE_MS, ui);
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    ui->back_timer = lv_timer_create(back_timer_cb, RA_UI_BACK_TO_MS, ui);
    if(ui->back_timer) lv_timer_pause(ui->back_timer);
    ui->resumed_timer = lv_timer_create(resumed_timer_cb, RA_UI_RESUMED_MS, ui);
    if(ui->resumed_timer) lv_timer_pause(ui->resumed_timer);
    ui->pill_timer = lv_timer_create(pill_timer_cb, RA_UI_NOTICE_MS, ui);
    if(ui->pill_timer) lv_timer_pause(ui->pill_timer);
    ui->keep_list_y = -1;
    ui->keep_bm_prompt = -1;
    ui->bm_prompt_timer = lv_timer_create(bm_prompt_timer_cb, RA_UI_BM_REVEAL_MS, ui);
    if(ui->bm_prompt_timer) lv_timer_pause(ui->bm_prompt_timer);

    ra_state_init(&ui->st);
    ui->inl = ra_inline_view_create();
    return ui;
}

void ra_ui_destroy(ra_ui_t *ui)
{
    if(ui == NULL) return;
    /* A drag still bound to this reader ends; a completed slide settles on. */
    if(ui->sw.tr == 1 && ra_trans_dragging()) ra_trans_abort();
    motion_stop(ui);
    ra_list_stop(&ui->contents);
    lv_timer_t **timers[8] = { &ui->notice_timer, &ui->back_timer, &ui->resumed_timer, &ui->bm_prompt_timer,
                               &ui->sheet_timer, &ui->band_timer, &ui->fig_wait_timer, &ui->pill_timer };
    ra_w_clear_held();
    for(int i = 0; i < 8; i++) {
        if(*timers[i]) lv_timer_delete(*timers[i]);
        *timers[i] = NULL;
    }
    ra_inline_view_destroy(ui->inl);
    ui->inl = NULL;
    for(int i = 0; i < ui->line_capacity; i++) lv_free(ui->lines[i]);
    ui->line_capacity = 0;
    lv_free(ui->item_y);
    ui->item_y = NULL;
    if(ui->search) {
        ra_search_close(ui->search);
        ui->search = NULL;
    }
    if(ui->setp) {
        ra_setpanel_destroy(ui->setp);
        ui->setp = NULL;
    }
    if(ui->root) {
        lv_obj_delete(ui->root);
        ui->root = NULL;
    }
    lv_free(ui);
}

/* ---- Column layout using real LVGL text metrics --------------------------- */

static int item_padding(int para)
{
    return 2 * RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
}

/* Label space a side-by-side table cell spends besides its text: the
 * label's side padding, the left rule and the gap after it. */
#define RICH_CELL_OVER (2 * RA_UI_SENT_PAD_H + RA_RICH_RULE_W + RA_RICH_CELL_PAD)
/* Balanced line breaks (ra_rag_breaks, docs/research/good-rag.md): on by
 * default; a change takes effect at the next layout. */
static int s_rag = 1;

void ra_ui_set_rag(int on) { s_rag = on ? 1 : 0; }
int ra_ui_rag(void) { return s_rag; }

static int32_t rag_width(const char *s, uint32_t len, void *ctx)
{
    lv_text_attributes_t a;
    lv_text_attributes_init(&a);
    return lv_text_get_width(s, len, (const lv_font_t *)ctx, &a);
}

/* Use LVGL's line breaks without measuring every glyph a second time
 * for a maximum width we never use. Stop between blocks once a slice has
 * laid out this many lines. */
#define LINES_PER_SLICE 64

/* ---- Paragraph flow -------------------------------------------------------
 * Book text reads like a book: the sentences of one paragraph run together
 * line after line (paragraph spacing between paragraphs, from the package's
 * blank lines), and the spoken sentence is a tint behind exactly its glyph
 * runs, which may start and end mid-line. A "block" is the unit that is laid
 * out at once: the sentences of a paragraph that share one style (font,
 * inset, left rule). Headings, list items, table cells, a style change and
 * figure or image rows start blocks of their own.
 *
 * The layout pass joins a block's sentences with single spaces (the F5
 * styled ones composed, so italic, bold and footnote markers measure as
 * drawn), finds LVGL's own line count for it and then asks Good Rag for the
 * same count of balanced breaks over the whole paragraph (never more lines
 * than the greedy wrap). Each line becomes one column item: the sentence
 * and plain-text byte it starts at, its height. A bound line copies only
 * its own bytes; nothing is measured per frame. */
#define FLOW_CAP     8192              /* one block's composed text */
#define FLOW_SENTS   128               /* sentences in one block */
#define FLOW_LINES   512               /* lines in one block */
#define LONG_CHUNK   1024              /* bytes of an over-long sentence laid out per step */
#define FLOW_TOO_LONG (-100)            /* flow_block: the first sentence alone overfills a block */
#define CMAP_CAP     2048              /* plain bytes of a styled sentence mapped */

typedef struct {
    const lv_font_t *base;             /* the face before the F5 wrapper */
    int16_t indent, rule, heading;
    uint8_t styled, marker, cell;
} flow_style_t;

static void flow_style(const ra_rich_map_t *rich, int s, flow_style_t *fs)
{
    ra_rich_row_t rr;
    lv_memzero(fs, sizeof *fs);
    ra_rich_row(rich, s, &rr);
    fs->base = rr.font == ra_rich_font(ra_font_body) ? ra_font_body :
               rr.font == ra_rich_font(ra_font_head) ? ra_font_head : rr.font;
    fs->indent = (int16_t)rr.indent;
    fs->rule = (int16_t)rr.rule;
    fs->styled = (uint8_t)rr.styled;
    if(ra_rich_has(rich, s)) {
        ra_rich_block_t b;
        ra_rich_block(rich, s, &b);
        fs->heading = b.heading;
        fs->marker = b.marker[0] != 0;
        fs->cell = b.cell != 0;
    }
}

/* Row-of-its-own items (a figure marker or an inline image). */
static int block_row_h(const ra_pagination_t *p, const uint8_t *para_start, int s)
{
    int para = para_start && para_start[s];
    int img_h = ra_inline_row_h(p->inline_map, s);
    if(img_h) return img_h + item_padding(para);
    if(p->figure_slot && p->figure_slot[s]) return RA_UI_FIG_ROW_H;
    return 0;
}

/* Sentence b continues sentence a's block. */
static int flow_joins(const ra_pagination_t *p, const uint8_t *para_start, int a, int b)
{
    if(para_start && para_start[b]) return 0;
    if(block_row_h(p, para_start, a) || block_row_h(p, para_start, b)) return 0;
    flow_style_t fa, fb;
    flow_style(p->rich, a, &fa);
    flow_style(p->rich, b, &fb);
    if(fb.marker || fa.cell || fb.cell) return 0;
    return fa.base == fb.base && fa.indent == fb.indent && fa.rule == fb.rule && fa.heading == fb.heading;
}

static int new_page(ra_pagination_t *p)
{
    if(p->used_px > p->max_px) p->max_px = p->used_px;
    p->page++;
    p->used_px = 0;
    if(p->page >= RA_MAX_PAGES) return RA_ERR_FULL;
    p->offsets[p->page] = 0;
    p->fracs[p->page] = 0;
    return 0;
}

/* Append a column item; its page is the core's page map (screen-sized
 * chunks of whole items, for follow bookkeeping and positions). */
static int put_item(ra_pagination_t *p, int s, uint32_t off, uint32_t slen, int h, uint8_t flags, uint16_t *page)
{
    if(p->line_count >= RA_MAX_LINES) return RA_ERR_FULL;
    if(h <= 0 || h > 255 || off > 0xFFFF) return RA_ERR_ARG;
    if(p->used_px && p->used_px + h > RA_UI_PAGE_BUDGET + RA_UI_SENT_GAP) {
        int rc = new_page(p);
        if(rc < 0) return rc;
        /* F10: a page that begins inside a sentence turns once that share
         * of its narration is spoken. */
        if(off > 0 && slen > 0) {
            p->offsets[p->page] = off;
            uint32_t f = (uint32_t)(((uint64_t)off << 16) / slen);
            p->fracs[p->page] = (uint16_t)(f > 0xFFFF ? 0xFFFF : f ? f : 1);
        }
    }
    if(p->page >= INT16_MAX) return RA_ERR_FULL;
    int k = p->line_count++;
    p->line_s[k] = (uint16_t)s;
    p->line_off[k] = (uint16_t)off;
    p->line_h[k] = (uint8_t)h;
    p->line_flags[k] = flags;
    p->used_px += h;
    if(p->used_px > p->max_px) p->max_px = p->used_px;
    p->col_y += h;
    if(page) *page = (uint16_t)p->page;
    return 0;
}

/* Lay out one block of sentences [i, j): its lines become column items.
 * Returns the lines laid out (charged to the slice) or a negative error. */
static int flow_block(ra_pagination_t *p, const char *const *texts, const uint8_t *para_start, int i, int *pj)
{
    int j = *pj;
    static char pb[FLOW_CAP];
    static char comp[RA_RICH_COMPOSE_CAP];
    static uint16_t cmap[CMAP_CAP];
    static uint16_t cst[FLOW_SENTS + 1], clen[FLOW_SENTS];
    static uint8_t styled[FLOW_SENTS];
    static uint32_t starts[FLOW_LINES];
    static int32_t ly[FLOW_LINES + 1];
    static uint16_t lpage[FLOW_LINES];
    flow_style_t fs;
    flow_style(p->rich, i, &fs);
    int para = para_start && para_start[i];
    /* The block's text: composed sentences joined by single spaces. */
    uint32_t n = 0;
    int any_styled = 0, k;
    for(k = 0; k < j - i; k++) {
        int s = i + k;
        const char *t = texts[s] ? texts[s] : "";
        const char *src = t;
        uint32_t len = (uint32_t)lv_strlen(t);
        styled[k] = 0;
        if(ra_rich_has(p->rich, s)) {
            ra_rich_row_t rr;
            ra_rich_row(p->rich, s, &rr);
            if(rr.styled) {
                int c = ra_rich_compose(p->rich, s, t, comp, (int)sizeof comp, NULL, NULL, NULL, 0);
                if(c >= 0 && len + 1 <= CMAP_CAP) { src = comp; len = (uint32_t)c; styled[k] = 1; }
            }
        }
        if(n + (k ? 1 : 0) + len + 1 > FLOW_CAP) {
            if(k == 0) return FLOW_TOO_LONG;   /* a sentence longer than a block: flow_long */
            break;                           /* the rest starts a block of its own */
        }
        if(k) pb[n++] = ' ';
        cst[k] = (uint16_t)n;
        clen[k] = (uint16_t)len;
        lv_memcpy(pb + n, src, len);
        n += len;
        any_styled |= styled[k];
    }
    pb[n] = 0;
    j = i + k;
    *pj = j;
    cst[k] = (uint16_t)(n + 1);
    const lv_font_t *font = any_styled ? ra_rich_font(fs.base) : fs.base;
    int32_t max_w = RA_UI_SENT_TEXT_W - fs.indent - (fs.rule ? RA_RICH_RULE_W : 0);
    /* LVGL's own (greedy) lines. */
    lv_text_attributes_t at;
    lv_text_attributes_init(&at);
    at.max_width = max_w;
    int nl = 0;
    uint32_t pos = 0;
    if(n == 0) starts[nl++] = 0;
    while(pos < n) {
        if(nl >= FLOW_LINES) return RA_ERR_FULL;
        starts[nl++] = pos;
        uint32_t m = lv_text_get_next_line(pb + pos, n - pos, font, NULL, &at);
        if(m == 0) return RA_ERR_ARG;
        pos += m;
    }
    int charged = nl;
    /* Good Rag: the same count of balanced breaks over the whole block. */
    if(s_rag && nl >= 2 && nl <= RA_RAG_MAX_LINES) {
        uint16_t br[RA_RAG_MAX_LINES];
        if(ra_rag_breaks(pb, max_w, nl, rag_width, (void *)font, br) == nl - 1) {
            for(int t = 0; t + 1 < nl; t++) starts[t + 1] = (uint32_t)br[t] + 1;
        }
        charged += nl;                      /* it measured the block's words once more */
    }
    /* Items: each line starts in a sentence at a plain-text byte. */
    int lh = lv_font_get_line_height(font), pitch = lh + RA_UI_TEXT_LINE_SPACE;
    int pad_top = RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
    int ks = 0, mapped = -1;
    ly[0] = p->col_y;
    for(int t = 0; t < nl; t++) {
        uint32_t c = starts[t];
        while(ks + 1 < j - i && cst[ks + 1] <= c) ks++;
        uint32_t off;
        if(c >= (uint32_t)cst[ks] + clen[ks] && ks + 1 < j - i) { ks++; off = 0; }   /* the joining space */
        else if(!styled[ks]) off = c - cst[ks];
        else {
            int s = i + ks;
            if(mapped != s) {
                if(ra_rich_compose_map(p->rich, s, texts[s], comp, (int)sizeof comp, cmap, CMAP_CAP,
                                       NULL, NULL, NULL, 0) < 0) return RA_ERR_ARG;
                mapped = s;
            }
            uint32_t rel = c - cst[ks], len = (uint32_t)lv_strlen(texts[s]);
            off = 0;
            while(off < len && cmap[off + 1] <= rel) off++;
            while(off > 0 && off < len && (texts[s][off] & 0xC0) == 0x80) off--;   /* a character start */
        }
        int last = t == nl - 1;
        int h = (t == 0 ? pad_top : 0) + (last ? lh + RA_UI_SENT_PAD_V + RA_UI_SENT_GAP : pitch);
        uint8_t fl = (uint8_t)((t == 0 ? RA_LINE_FIRST : 0) | (last ? RA_LINE_LAST : 0) | (t == 0 && para ? RA_LINE_PARA : 0));
        int rc = put_item(p, i + ks, off, (uint32_t)lv_strlen(texts[i + ks] ? texts[i + ks] : ""), h, fl, &lpage[t]);
        if(rc < 0) return rc;
        ly[t + 1] = p->col_y;
    }
    /* Each sentence: the page of the line it starts on and the height of the
     * box from its first line's top to its last line's bottom. Its first
     * line is the last one starting at or before its byte 0, its last line
     * the last one starting in it or before it. */
    const uint16_t *ls = p->line_s + (p->line_count - nl), *lo = p->line_off + (p->line_count - nl);
    int tf = 0, tl = 0;
    for(int s = i; s < j; s++) {
        while(tf + 1 < nl && (ls[tf + 1] < s || (ls[tf + 1] == s && lo[tf + 1] == 0))) tf++;
        if(tl < tf) tl = tf;
        while(tl + 1 < nl && ls[tl + 1] <= s) tl++;
        p->starts[s] = lpage[tf];
        p->heights[s] = (uint32_t)(ly[tl + 1] - ly[tf] - (tl == nl - 1 ? RA_UI_SENT_GAP : 0));
    }
    return charged;
}

/* A sentence longer than a block's buffer (FLOW_CAP) is a block of its own
 * laid out a chunk at a time from p->byte_offset (0 when it is done): greedy
 * lines over its plain bytes (no balanced rag at this length), each chunk
 * ending on a line start so the lines tile the sentence. A styled sentence
 * this long measures with its plain widths (book sentences never come
 * close). Returns the lines laid out or a negative error. */
static int flow_long(ra_pagination_t *p, const char *const *texts, const uint8_t *para_start, int i)
{
    static uint32_t starts[FLOW_LINES];
    const char *t = texts[i] ? texts[i] : "";
    uint32_t len = (uint32_t)lv_strlen(t), o0 = p->byte_offset;
    if(o0 >= len) return RA_ERR_ARG;
    flow_style_t fs;
    flow_style(p->rich, i, &fs);
    int para = para_start && para_start[i];
    const lv_font_t *font = fs.base;
    int32_t max_w = RA_UI_SENT_TEXT_W - fs.indent - (fs.rule ? RA_RICH_RULE_W : 0);
    uint32_t chunk = len - o0;
    int more = 0;
    if(chunk > LONG_CHUNK) {
        chunk = LONG_CHUNK;
        while(chunk > 1 && (t[o0 + chunk] & 0xC0) == 0x80) chunk--;   /* a character start */
        more = 1;
    }
    lv_text_attributes_t at;
    lv_text_attributes_init(&at);
    at.max_width = max_w;
    int nl = 0;
    uint32_t pos = 0;
    while(pos < chunk && nl < FLOW_LINES) {
        starts[nl++] = pos;
        uint32_t m = lv_text_get_next_line(t + o0 + pos, chunk - pos, font, NULL, &at);
        if(m == 0) return RA_ERR_ARG;
        pos += m;
    }
    uint32_t next = o0 + chunk;
    if(pos < chunk) more = 1, next = o0 + pos;                 /* FLOW_LINES full */
    else if(more && nl > 1) next = o0 + starts[--nl];          /* the chunk may cut its last line: it starts the next */
    int lh = lv_font_get_line_height(font), pitch = lh + RA_UI_TEXT_LINE_SPACE;
    int pad_top = RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
    int32_t y0 = p->col_y;
    for(int k = 0; k < nl; k++) {
        int first = o0 == 0 && k == 0, last = !more && k == nl - 1;
        int h = (first ? pad_top : 0) + (last ? lh + RA_UI_SENT_PAD_V + RA_UI_SENT_GAP : pitch);
        uint8_t fl = (uint8_t)((first ? RA_LINE_FIRST : 0) | (last ? RA_LINE_LAST : 0) | (first && para ? RA_LINE_PARA : 0));
        uint16_t pg = 0;
        int rc = put_item(p, i, o0 + starts[k], len, h, fl, &pg);
        if(rc < 0) return rc;
        if(first) {
            p->starts[i] = pg;
            p->heights[i] = 0;
        }
    }
    p->heights[i] += (uint32_t)(p->col_y - y0) - (more ? 0 : RA_UI_SENT_GAP);
    p->byte_offset = more ? next : 0;
    return nl;
}

/* F5: the table row of a side-by-side cell during layout (0: none). */
static int pag_grp(const ra_pagination_t *p, int s)
{
    if(p->rich == NULL || !ra_rich_has(p->rich, s)) return 0;
    return p->rich->cell_grp[p->rich->row_of[s] - 1];
}

/* F5: one side-by-side table row [i, *pe) as block items under its first
 * cell: each cell measured as its label draws it (composed text, its
 * column's width, wrapped by LVGL), each column's cells stacked, the row as
 * tall as its tallest column (split into items of at most 255 px). Returns
 * the lines measured or a negative error. */
static int table_row(ra_pagination_t *p, const char *const *texts, const uint8_t *para_start, int i, int n, int *pe)
{
    static char comp[RA_RICH_COMPOSE_CAP];
    int g = pag_grp(p, i), e = i, ncol = 0, lines = 0;
    int32_t col_y[RA_RICH_MAX_COLS + 1] = { 0 };
    int32_t col_x[RA_RICH_MAX_COLS + 1];
    for(; e < n && pag_grp(p, e) == g; e++) {
        ra_rich_row_t rr;
        ra_rich_row(p->rich, e, &rr);
        const char *t = texts[e] ? texts[e] : "";
        if(rr.styled && ra_rich_compose(p->rich, e, t, comp, (int)sizeof comp, NULL, NULL, NULL, 0) >= 0) t = comp;
        lv_text_attributes_t at;
        lv_text_attributes_init(&at);
        at.max_width = (rr.w ? rr.w - 2 * RA_UI_SENT_PAD_H : RA_UI_SENT_TEXT_W) - rr.indent - (rr.rule ? RA_RICH_RULE_W : 0);
        int rows = *t ? 0 : 1;
        while(*t) {
            uint32_t m = lv_text_get_next_line(t, LV_TEXT_LEN_MAX, rr.font, NULL, &at);
            if(m == 0) return RA_ERR_ARG;
            rows++;
            if(!t[m] && (t[m - 1] == '\n' || t[m - 1] == '\r')) rows++;
            t += m;
        }
        int para = para_start && para_start[e];
        int h = rows * (lv_font_get_line_height(rr.font) + RA_UI_TEXT_LINE_SPACE) - RA_UI_TEXT_LINE_SPACE + item_padding(para);
        p->heights[e] = (uint32_t)h;
        lines += rows;
        int k = 0;
        while(k < ncol && col_x[k] != rr.x) k++;
        if(k == ncol && ncol < RA_RICH_MAX_COLS) col_x[ncol++] = rr.x;
        if(k >= RA_RICH_MAX_COLS) k = RA_RICH_MAX_COLS;
        col_y[k] += h + RA_UI_SENT_GAP;
    }
    int32_t band = 0;
    for(int k = 0; k <= RA_RICH_MAX_COLS; k++) if(col_y[k] > band) band = col_y[k];
    int para = para_start && para_start[i];
    uint16_t pg = 0, pg0 = 0;
    for(uint32_t part = 0; band > 0; part++) {
        int h = band > 255 ? 255 : (int)band;
        band -= h;
        uint8_t fl = (uint8_t)(RA_LINE_BLOCK | (part == 0 ? RA_LINE_FIRST : 0) | (band == 0 ? RA_LINE_LAST : 0) |
                               (part == 0 && para ? RA_LINE_PARA : 0));
        int rc = put_item(p, i, part, 0, h, fl, &pg);
        if(rc < 0) return rc;
        if(part == 0) pg0 = pg;
    }
    for(int s = i; s < e; s++) p->starts[s] = pg0;
    *pe = e;
    return lines;
}

/* F12 + paragraph flow: one continuous column per chapter, laid out as
 * column items (ra_chapter_t.line_*): the lines of flowed text blocks and
 * the rows of figures and inline images. Item heights come from the same
 * LVGL metrics the reader draws with, so a bound line never relays out. */
int ra_ui_paginate_step(ra_chapter_t *ch, const char *const *texts,
                        const uint8_t *para_start, ra_pagination_t *p)
{
    if(!ch || !texts || !p || ch->sentence_count <= 0 || ch->sentence_count > RA_MAX_SENTENCES)
        return RA_ERR_ARG;
    /* F5: tables and list hangs for this font, before the first row. */
    if(p->sentence == 0 && p->byte_offset == 0 && p->line_count == 0 && p->rich != NULL)
        ra_rich_layout((ra_rich_map_t *)p->rich, texts, ch->sentence_count, RA_UI_TEXT_COL_W, RICH_CELL_OVER);
    for(int lines = 0; lines < LINES_PER_SLICE && p->sentence < ch->sentence_count;) {
        int i = p->sentence;
        if(p->byte_offset > 0) {                 /* an over-long sentence goes on */
            int rc = flow_long(p, texts, para_start, i);
            if(rc < 0) return rc;
            if(p->byte_offset == 0) p->sentence++;
            lines += rc;
            continue;
        }
        int bh = block_row_h(p, para_start, i);
        if(bh) {
            int para = para_start && para_start[i];
            uint16_t pg = 0;
            int rc = put_item(p, i, 0, 0, bh + RA_UI_SENT_GAP,
                              (uint8_t)(RA_LINE_BLOCK | RA_LINE_FIRST | RA_LINE_LAST | (para ? RA_LINE_PARA : 0)), &pg);
            if(rc < 0) return rc;
            p->heights[i] = (uint32_t)bh;
            p->starts[i] = pg;
            p->sentence++;
            lines++;
            continue;
        }
        if(pag_grp(p, i)) {                       /* F5: a side-by-side table row */
            int e = i + 1;
            int rc = table_row(p, texts, para_start, i, ch->sentence_count, &e);
            if(rc < 0) return rc;
            p->sentence = e;
            lines += rc + 1;
            continue;
        }
        int j = i + 1;
        while(j < ch->sentence_count && j - i < FLOW_SENTS && flow_joins(p, para_start, j - 1, j)) j++;
        int rc = flow_block(p, texts, para_start, i, &j);   /* j may come back smaller */
        if(rc == FLOW_TOO_LONG) {
            rc = flow_long(p, texts, para_start, i);
            if(rc < 0) return rc;
            if(p->byte_offset == 0) p->sentence++;
            lines += rc;
            continue;
        }
        if(rc < 0) return rc;
        p->sentence = j;
        lines += rc;
    }
    if(p->sentence < ch->sentence_count) return 1;
    int count = p->page + (p->used_px != 0 || p->page == 0);
    if(count > RA_MAX_PAGES) return RA_ERR_FULL;
    lv_memcpy(ch->sentence_page, p->starts, ch->sentence_count * sizeof p->starts[0]);
    lv_memcpy(ch->sentence_h, p->heights, ch->sentence_count * sizeof p->heights[0]);
    measured_set(ch);
    ch->line_count = p->line_count;
    lv_memcpy(ch->line_s, p->line_s, p->line_count * sizeof p->line_s[0]);
    lv_memcpy(ch->line_off, p->line_off, p->line_count * sizeof p->line_off[0]);
    lv_memcpy(ch->line_h, p->line_h, p->line_count);
    lv_memcpy(ch->line_flags, p->line_flags, p->line_count);
    lv_memzero(ch->page_offset, sizeof ch->page_offset);
    lv_memzero(ch->page_frac, sizeof ch->page_frac);
    lv_memcpy(ch->page_offset, p->offsets, count * sizeof p->offsets[0]);
    lv_memcpy(ch->page_frac, p->fracs, count * sizeof p->fracs[0]);
    ch->page_count = count;
    return 0;
}

int ra_ui_paginate_with_figures(ra_chapter_t *ch, const char *const *texts,
                                const uint8_t *para_start, const uint8_t *figure_slot,
                                int *out_max_used_px)
{
    return ra_ui_paginate_ex(ch, texts, para_start, figure_slot, NULL, out_max_used_px);
}

int ra_ui_paginate_ex(ra_chapter_t *ch, const char *const *texts,
                      const uint8_t *para_start, const uint8_t *figure_slot,
                      const struct ra_inline_map *inline_map, int *out_max_used_px)
{
    return ra_ui_paginate_rich(ch, texts, para_start, figure_slot, inline_map, NULL, out_max_used_px);
}

/* About 33 KB: off the caller's stack and the LVGL heap. One layout at a
 * time (chapter open or font change on the UI thread). The device app keeps
 * it in an OS heap block (RA_UI_EXTERNAL_SCRATCH, ra_ui_set_scratch) so its
 * image stays under the launch gate; elsewhere it is a static. */
#ifdef RA_UI_EXTERNAL_SCRATCH
static ra_pagination_t *s_pag_scratch;
#else
static ra_pagination_t s_pag_static;
static ra_pagination_t *s_pag_scratch = &s_pag_static;
#endif

uint32_t ra_ui_scratch_bytes(void)
{
    return (uint32_t)sizeof(ra_pagination_t);
}

void ra_ui_set_scratch(void *buf)
{
#ifdef RA_UI_EXTERNAL_SCRATCH
    s_pag_scratch = buf;
#else
    (void)buf;
#endif
}

int ra_ui_paginate_rich(ra_chapter_t *ch, const char *const *texts,
                        const uint8_t *para_start, const uint8_t *figure_slot,
                        const struct ra_inline_map *inline_map, const struct ra_rich_map *rich,
                        int *out_max_used_px)
{
    ra_pagination_t *p = s_pag_scratch;
    if(!p) return -1;
    lv_memzero(p, sizeof *p);
    p->figure_slot = figure_slot;
    p->inline_map = inline_map;
    p->rich = rich;
    int rc;
    while((rc = ra_ui_paginate_step(ch, texts, para_start, p)) > 0) ra_w_yield();
    if(out_max_used_px) *out_max_used_px = rc == 0 ? p->max_px : 0;
    return rc;
}

int ra_ui_paginate(ra_chapter_t *ch, const char *const *texts,
                   const uint8_t *para_start, int *out_max_used_px)
{
    return ra_ui_paginate_with_figures(ch, texts, para_start, NULL, out_max_used_px);
}

int ra_ui_first_sentence_on_page(const ra_chapter_t *ch, int page)
{
    return ra_chapter_first_sentence_on_page(ch, page);
}

int ra_ui_last_sentence_on_page(const ra_chapter_t *ch, int page)
{
    return ra_chapter_last_sentence_on_page(ch, page);
}

/* ---- The scrolling column (F12) -------------------------------------------
 * The text area is a fixed 240 x 324 viewport. Inside it one column object
 * (ui->col) holds the chapter's rows at their measured tops (row_y) and
 * moves by the scroll offset: a scroll frame is one lv_obj_set_y, never a
 * relayout. Only rows that intersect the viewport own a label (a pool of
 * at most RA_UI_MAX_LIVE_ROWS, reused as rows enter and leave), so a
 * chapter of 700 sentences costs the same widgets as one screen. The
 * current-sentence bar and the bookmark marks are column children too and
 * ride along for free. */

#define VIEW_H RA_UI_TEXT_COL_H
/* The pill's field in the view: text stops above it while a pill shows. The
 * column ends with that much paper so its last sentence can sit above it. */
#define PILL_Y     (LAY->toast_y)   /* where the notice pill shows (the layout table) */
#define PILL_FIELD (PILL_Y - RA_UI_TEXT_COL_Y - 6)
/* Where a followed sentence must end (view y): above that field, or with the
 * status pill away the whole text, since a notice brings the pill back. */
#define TEXT_FIELD(ui) ((ui)->pill_away ? text_bottom(ui) - RA_UI_TEXT_COL_Y : PILL_FIELD)
#define COL_TAIL   (VIEW_H - PILL_FIELD)

/* Column items (paragraph flow): item k's top, height and kind. */
static int item_count(const ra_ui_t *ui) { return ui->chapter->line_count; }
static int32_t item_top(const ra_ui_t *ui, int k) { return RA_UI_COL_PAD_V + ui->item_y[k]; }
static int item_h(const ra_ui_t *ui, int k) { return ui->chapter->line_h[k]; }
static int item_block(const ra_ui_t *ui, int k) { return (ui->chapter->line_flags[k] & RA_LINE_BLOCK) != 0; }
/* Height drawn (the gap under a block's last line is paper). */
static int item_box_h(const ra_ui_t *ui, int k)
{
    return item_h(ui, k) - ((ui->chapter->line_flags[k] & RA_LINE_LAST) ? RA_UI_SENT_GAP : 0);
}

/* The item holding byte off of sentence s: the last one starting at or
 * before it (binary search on the item starts, which only grow). */
static int item_of(const ra_ui_t *ui, int s, uint32_t off)
{
    const ra_chapter_t *ch = ui->chapter;
    int lo = 0, hi = ch->line_count - 1;
    while(lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if(ch->line_s[mid] < s || (ch->line_s[mid] == s && ch->line_off[mid] <= off)) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

/* First and last item a sentence's text is on. */
static int sent_first_item(const ra_ui_t *ui, int s) { return item_of(ui, s, 0); }
static int sent_last_item(const ra_ui_t *ui, int s)
{
    const ra_chapter_t *ch = ui->chapter;
    if(s + 1 >= ch->sentence_count) return ch->line_count - 1;
    int k = item_of(ui, s + 1, 0);
    return (ch->line_s[k] == s + 1 && ch->line_off[k] == 0 && k > 0) ? k - 1 : k;
}

/* A sentence's box in the column: from the top of its first line's item to
 * the bottom of its last line's (sentences sharing a line overlap). */
/* F5: the table row of a side-by-side cell (0: an ordinary row). */
static int row_grp(const ra_ui_t *ui, int s)
{
    if(ui->rich == NULL || !ra_rich_has(ui->rich, s)) return 0;
    return ui->rich->cell_grp[ui->rich->row_of[s] - 1];
}

/* F5 + paragraph flow: a side-by-side table row is laid out as block items
 * (one, or more when it is taller than an item can be) under its first
 * cell, as tall as its tallest column. The first cell of sentence s's
 * table row and the items [*a, *b] the row spans. */
static int grp_head(const ra_ui_t *ui, int s)
{
    int g = row_grp(ui, s);
    while(g && s > 0 && row_grp(ui, s - 1) == g) s--;
    return s;
}
static void grp_items(const ra_ui_t *ui, int head, int *a, int *b)
{
    const ra_chapter_t *ch = ui->chapter;
    int k = item_of(ui, head, 0);
    *a = k;
    while(k + 1 < ch->line_count && ch->line_s[k + 1] == head && ch->line_off[k + 1] > 0) k++;
    *b = k;
}

/* A cell's top within its table row: under the cells above it in its column. */
static int32_t cell_dy(const ra_ui_t *ui, int s)
{
    ra_rich_row_t me, rr;
    ra_rich_row(ui->rich, s, &me);
    int32_t dy = 0;
    for(int k = grp_head(ui, s); k < s; k++) {
        ra_rich_row(ui->rich, k, &rr);
        if(rr.x == me.x) dy += (int32_t)ui->chapter->sentence_h[k] + RA_UI_SENT_GAP;
    }
    return dy;
}

static int32_t row_top(const ra_ui_t *ui, int s)
{
    if(row_grp(ui, s)) return item_top(ui, item_of(ui, grp_head(ui, s), 0)) + cell_dy(ui, s);
    return item_top(ui, sent_first_item(ui, s));
}
static int row_h(const ra_ui_t *ui, int s)
{
    if(row_grp(ui, s)) return (int)ui->chapter->sentence_h[s];
    int a = sent_first_item(ui, s), b = sent_last_item(ui, s);
    return (int)(item_top(ui, b) + item_box_h(ui, b) - item_top(ui, a));
}

static int row_count(const ra_ui_t *ui)
{
    return (ui->chapter && ui->texts && ui->col_serial == ui->chapter_serial && ui->item_y &&
            ui->chapter->line_count > 0) ? ui->chapter->sentence_count : 0;
}

static int32_t lead_now(void)
{
    const ra_trans_env_t *e = ra_trans_env();
    return (e && e->lead_ms) ? e->lead_ms() : -1;
}

/* North star: motion only while the audio lead is healthy. */
static int lead_low(void)
{
    int32_t l = lead_now();
    return l >= 0 && l < RA_TR_MIN_LEAD_MS;
}

static int label_index_of(const ra_ui_t *ui, int sentence)
{
    for(int i = 0; i < ui->label_capacity; i++)
        if(ui->page_labels[i].sentence == sentence) return i;
    return -1;
}

/* The live line showing item k, or NULL. */
static flow_line_t *line_of_item(const ra_ui_t *ui, int k)
{
    for(int i = 0; i < ui->line_capacity; i++)
        if(ui->lines[i]->item == k) return ui->lines[i];
    return NULL;
}

/* Piece of sentence s on a live line, or NULL. */
static const line_piece_t *line_piece(const flow_line_t *L, int s)
{
    for(int i = 0; i < L->np; i++)
        if(L->pc[i].s == s) return &L->pc[i];
    return NULL;
}

/* A styled (F5) sentence's composed copy and its plain -> composed byte map
 * (one sentence at a time, cached; NULL map: drawn as its plain bytes). */
static char s_lcomp[RA_RICH_COMPOSE_CAP];
static uint16_t s_lmap[CMAP_CAP], s_lmark[RA_RICH_MAX_REFS], s_lnote[RA_RICH_MAX_REFS];
static int s_lnm;
static const void *s_lkey_ch;
static const void *s_lkey_rich;
static int s_lkey_s = -1, s_lkey_ok;
static int s_lkey_fam = -1;
static int sent_composed(const ra_ui_t *ui, int s, const char **text, int *len)
{
    const char *t = ui->texts[s] ? ui->texts[s] : "";
    *text = t;
    *len = (int)lv_strlen(t);
    if(!ra_rich_has(ui->rich, s)) return 0;
    ra_rich_row_t rr;
    ra_rich_row(ui->rich, s, &rr);
    if(!rr.styled) return 0;
    if(s_lkey_s != s || s_lkey_ch != (const void *)ui->chapter || s_lkey_rich != (const void *)ui->rich ||
       s_lkey_fam != ui->chapter_serial) {
        int c = ra_rich_compose_map(ui->rich, s, t, s_lcomp, (int)sizeof s_lcomp, s_lmap, CMAP_CAP,
                                    s_lmark, s_lnote, &s_lnm, RA_RICH_MAX_REFS);
        s_lkey_s = s;
        s_lkey_ch = ui->chapter;
        s_lkey_rich = ui->rich;
        s_lkey_fam = ui->chapter_serial;
        s_lkey_ok = c >= 0;
        if(c >= 0) s_lmap[*len] = (uint16_t)c;
    }
    if(!s_lkey_ok) return 0;
    *text = s_lcomp;
    *len = s_lmap[*len];
    return 1;
}

/* Byte of sentence s's drawn (composed) text where plain byte p is. */
static uint32_t drawn_at(const ra_ui_t *ui, int s, uint32_t p)
{
    const char *t;
    int len;
    if(!sent_composed(ui, s, &t, &len)) return p;
    uint32_t plen = (uint32_t)lv_strlen(ui->texts[s]);
    return p == 0 ? 0 : s_lmap[p > plen ? plen : p];
}

/* A live line's box on screen, from the column map (the object's own
 * coordinates lag until LVGL's next layout pass). */
static void line_screen_box(const ra_ui_t *ui, const flow_line_t *L, lv_area_t *out)
{
    lv_area_t v;
    lv_obj_get_coords(ui->text_area, &v);
    out->x1 = v.x1 + RA_UI_TEXT_COL_X;
    out->y1 = v.y1 + item_top(ui, L->item) - ui->scroll;
    out->x2 = out->x1 + RA_UI_TEXT_COL_W - 1;
    out->y2 = out->y1 + item_h(ui, L->item) - 1;
}

static flow_line_t *line_of_obj(const ra_ui_t *ui, const lv_obj_t *o)
{
    for(int i = 0; o && i < ui->line_capacity; i++)
        if(ui->lines[i]->obj == o) return ui->lines[i]->item >= 0 ? ui->lines[i] : NULL;
    return NULL;
}

static int32_t text_w(const char *s, uint32_t len, const lv_font_t *f)
{
    lv_text_attributes_t a;
    lv_text_attributes_init(&a);
    return len ? lv_text_get_width(s, len, f, &a) : 0;
}

/* The underline on screen: its line's box + the stored offsets (the line
 * carries it when the column moves), clipped to the viewport. 0 when
 * nothing is underlined. */
static int word_screen_area(const ra_ui_t *ui, lv_area_t *out)
{
    if(ui->word.s < 0 || ui->word.label == NULL || lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) return 0;
    const flow_line_t *L = line_of_obj(ui, ui->word.label);
    if(L == NULL) return 0;
    lv_area_t c, v;
    line_screen_box(ui, L, &c);
    *out = ui->word.rel;
    lv_area_move(out, c.x1, c.y1);
    lv_obj_get_coords(ui->text_clip, &v);
    return lv_area_intersect(out, out, &v);
}

static void word_hide(ra_ui_t *ui)
{
    lv_area_t a;
    if(word_screen_area(ui, &a)) ra_present_overlay(ui->col, &a, NULL);
    ui->word.s = ui->word.w = -1;
    ui->word.label = NULL;
}

/* Word underline: the word of the spoken sentence at the last authoritative
 * clock (ra_word_at: the package's word times, else the cue shared by word
 * length). Change-driven: every poll reads the clock (arithmetic on the
 * sentence's bytes, no LVGL call); only a new word, sentence or layout
 * measures the word on its line and invalidates the old and the new 2 px
 * strips, which the line draws (line_draw_cb). Off in Settings, in panels,
 * for a line out of view. */
static void word_sync(ra_ui_t *ui)
{
    ui->word.polls++;
    int s = ui->highlighted, cue = ui->st.active_cue, w = -1;
    if(ui->set.words && ui->chapter && ui->texts && ui->st.audio_ok && s >= 0 && cue >= 0 &&
       cue < ui->chapter->cue_count && ui->chapter->cues[cue].sentence == s && !ui_panel(ui) && !lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN) &&
       row_count(ui) > 0)
        w = ra_word_at(ui->chapter, cue, ui->texts[s], ui->st.media_ms);
    if(w < 0) {
        if(ui->word.s >= 0) word_hide(ui);
        return;
    }
    const char *txt = ui->texts[s];
    uint32_t b0 = 0, b1 = 0;
    if(!ra_word_span(txt, w, &b0, &b1)) { word_hide(ui); return; }
    /* Underline the letters: leave out opening and closing ASCII punctuation
     * ("(Dana)," underlines Dana), unless that is all the word has. */
    {
        uint32_t a = b0, z = b1;
        while(a < z && lv_strchr("\"'([", txt[a])) a++;
        while(z > a && lv_strchr("\"'()].,;:!?", txt[z - 1])) z--;
        if(z > a) { b0 = a; b1 = z; }
    }
    int k = item_of(ui, s, b0);
    flow_line_t *L = line_of_item(ui, k);
    const line_piece_t *pc = L ? line_piece(L, s) : NULL;
    if(pc == NULL) {
        if(ui->word.s >= 0) word_hide(ui);
        return;
    }
    if(w == ui->word.w && s == ui->word.s && L->obj == ui->word.label && ui->layout_serial == ui->word.layout) return;
    const ra_trans_env_t *env = ra_trans_env();
    uint32_t t0 = (env && env->now_us) ? env->now_us() : 0;
    /* Where the word's glyphs are in the line's copy of the piece. */
    uint32_t c0 = drawn_at(ui, s, pc->p0), cw0 = drawn_at(ui, s, b0), cw1 = drawn_at(ui, s, b1 > pc->p1 ? pc->p1 : b1);
    const char *ptxt = L->text + pc->at;
    uint32_t a = cw0 > c0 ? cw0 - c0 : 0, z = cw1 > c0 ? cw1 - c0 : 0;
    if(a > pc->len) a = pc->len;
    if(z > pc->len) z = pc->len;
    const lv_font_t *f = L->font;
    int32_t x = pc->x0 + text_w(ptxt, a, f);
    int32_t ww = text_w(ptxt + a, z > a ? z - a : 0, f);
    if(x + ww > pc->x1) ww = pc->x1 - x;              /* a word wider than the line */
    if(ww < 1) ww = 1;
    /* Just under the baseline: descenders cross it, like a pen underline. */
    int32_t uy = lv_font_get_line_height(f) - f->base_line + RA_UI_WORD_BAR_GAP;
    lv_area_t old, next;
    bool had = word_screen_area(ui, &old);
    ui->word.s = s;
    ui->word.w = w;
    ui->word.label = L->obj;
    ui->word.rel = (lv_area_t){ L->tx + x, L->ty + uy, L->tx + x + ww - 1, L->ty + uy + RA_UI_WORD_BAR_H - 1 };
    ui->word.layout = ui->layout_serial;
    ra_present_overlay(ui->col, had ? &old : NULL, word_screen_area(ui, &next) ? &next : NULL);
    ui->word.moves++;
    if(env && env->now_us) {
        uint32_t us = env->now_us() - t0;
        ui->word.us_total += us;
        if(us > ui->word.us_max) ui->word.us_max = us;
    }
}

/* The other idle slide holds the glyph coverage of the live lines. Keep
 * LVGL's exact shaping, kerning, mask values and glyph order, independent
 * of the current highlight or palette. Only the exposed part of a line
 * needs to be painted. A snapshot, an unsupported font, an unusually
 * dense line or a missing reserve takes the ordinary label path. */
typedef struct {
    uint16_t xy;           /* 9 bits of x, 7 bits of y inside the line */
    uint8_t alpha, piece;
} ink_pixel_t;

typedef struct {
    lv_draw_label_dsc_t desc;
    ink_pixel_t *pixels;
    int count, capacity;
    uint8_t piece;
} ink_run_t;

static void remember_glyph(lv_draw_task_t *task, lv_draw_glyph_dsc_t *glyph,
                           lv_draw_fill_dsc_t *fill, const lv_area_t *area)
{
    ink_run_t *run = task->draw_dsc;
    if(run->count < 0) return;
    if(!glyph || fill || !glyph->_draw_buf || glyph->format == LV_FONT_GLYPH_FORMAT_NONE ||
       glyph->format >= LV_FONT_GLYPH_FORMAT_IMAGE) {
        run->count = -1;
        return;
    }
    const lv_draw_buf_t *mask = lv_font_get_glyph_bitmap(glyph->g, glyph->_draw_buf);
    if(!mask || mask->header.cf != LV_COLOR_FORMAT_A8) {
        run->count = -1;
        return;
    }
    lv_area_t box;
    const lv_area_t *a = glyph->letter_coords;
    if(!lv_area_intersect(&box, a, &task->clip_area)) return;
    for(int y = box.y1; y <= box.y2; y++) {
        const uint8_t *p = mask->data + (y - a->y1) * mask->header.stride;
        for(int x = box.x1; x <= box.x2; x++) {
            uint8_t alpha = p[x - a->x1];
            if(!alpha) continue;
            if(run->count == run->capacity) {
                run->count = -1;
                return;
            }
            run->pixels[run->count++] = (ink_pixel_t){(uint16_t)((y << 9) | x), alpha, run->piece};
        }
    }
}

typedef struct {
    uint32_t fg, bg, mix[256];
} ink_ramp_t;

/* Most ink lands on paper or the flat sentence tint. Only overlapping
 * glyphs, pressed runs and the tint's rounded corners need a custom mix. */
static const ink_ramp_t *ink_ramp(const ra_palette_t *pal, bool marked)
{
    static ink_ramp_t ramps[2];
    ink_ramp_t *r = &ramps[marked];
    uint32_t fg = marked ? pal->mark_ink : pal->ink_body;
    uint32_t bg = marked ? pal->mark_tint : pal->paper;
    if(r->fg != fg || r->bg != bg) {
        r->fg = fg;
        r->bg = bg;
        for(unsigned a = 0; a < 256; a++) r->mix[a] = ra_present_mix(fg, bg, a);
    }
    return r;
}

/* Direct writes must follow the tint's draw task and precede the word
 * underline, which crosses the descenders. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3")))
#endif
static bool line_pixels(ra_ui_t *ui, flow_line_t *line, lv_layer_t *layer, const lv_area_t *box)
{
    lv_draw_buf_t *buf = layer->draw_buf;
    lv_area_t clip;
    lv_display_t *display = lv_obj_get_display(line->obj);
    if(!buf || buf != lv_display_get_buf_active(display) || buf->header.cf != LV_COLOR_FORMAT_XRGB8888 ||
       lv_display_get_render_mode(display) != LV_DISPLAY_RENDER_MODE_DIRECT || layer->buf_area.x1 ||
       layer->buf_area.y1 || !lv_area_intersect(&clip, &layer->_clip_area, box)) return false;
    int width = lv_area_get_width(box), height = lv_area_get_height(box);
    if(width != RA_UI_TEXT_COL_W || width > 512 || height > 128) return false;
    int capacity = 8 * width;
    uint32_t generation;
    ink_pixel_t *base = ra_trans_scratch(1, (line->slot + 1) * capacity * sizeof(*base), &generation);
    if(!base) return false;
    ink_pixel_t *pixels = base + line->slot * capacity;
    if(line->ink_count == -1 || line->ink_generation != generation) {
        ink_run_t run = { .pixels = pixels, .capacity = capacity };
        lv_draw_task_t task = { .draw_dsc = &run, .clip_area = {0, 0, width - 1, height - 1} };
        lv_draw_label_dsc_init(&run.desc);
        run.desc.font = line->font;
        int lh = lv_font_get_line_height(line->font);
        for(int i = 0; i < line->np && run.count >= 0; i++) {
            const line_piece_t *pc = &line->pc[i];
            if(!pc->len) continue;
            run.desc.text = line->text + pc->at;
            run.desc.text_length = pc->len;
            run.piece = i;
            int x = line->tx + pc->x0;
            lv_area_t a = {x, line->ty, x + 2 * RA_UI_LAND_W, line->ty + lh - 1};
            lv_draw_label_iterate_characters(&task, &run.desc, &a, remember_glyph);
        }
        line->ink_generation = generation;
        line->ink_count = run.count < 0 ? -2 : run.count;
    }
    if(line->ink_count < 0) return false;
    const ink_ramp_t *colors[LINE_PIECES];
    const ra_palette_t *pal = PAL;
    for(int i = 0; i < line->np; i++) {
        int s = line->pc[i].s;
        colors[i] = ink_ramp(pal, s == ui->hi_now && s != ui->pressed_sentence);
    }
    if(!ra_present_flush_layer(layer)) return false;
    bool whole = lv_area_is_equal(&clip, box);
    lv_area_move(&clip, -box->x1, -box->y1);
    int stride = buf->header.stride / 4;
    for(int i = 0; i < line->ink_count; i++) {
        const ink_pixel_t *px = &pixels[i];
        int x = px->xy & 511, y = px->xy >> 9;
        if(!whole && (y < clip.y1 || y > clip.y2 || x < clip.x1 || x > clip.x2)) continue;
        uint32_t *dst = (uint32_t *)buf->data + (box->y1 + y) * stride + box->x1 + x;
        const ink_ramp_t *r = colors[px->piece];
        uint32_t bg = *dst & 0xffffffu;
        uint32_t fg = bg == r->bg ? r->mix[px->alpha] : ra_present_mix(r->fg, bg, px->alpha);
        *dst = 0xff000000u | fg;
    }
    return true;
}

/* One line of flowed text draws itself: a left rule (quotes, cells), the
 * tint behind the spoken sentence's glyph run (mark_tint, r_s corners, 3 px
 * past the glyphs; the pressed sentence's in line), the text run by run
 * (mark_ink on the tint) and the spoken word's underline. */
static void line_draw_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    lv_obj_t *o = lv_event_get_current_target(e);
    flow_line_t *L = lv_obj_get_user_data(o);
    if(ui == NULL || L == NULL || L->item < 0) return;
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(o, &c);
    int lh = lv_font_get_line_height(L->font);
    lv_draw_rect_dsc_t r;
    if(L->rule_h) {
        lv_draw_rect_dsc_init(&r);
        r.bg_color = HEX(COL_LINE);
        r.bg_opa = LV_OPA_COVER;
        lv_area_t a = { c.x1, c.y1, c.x1 + RA_RICH_RULE_W - 1, c.y1 + L->rule_h - 1 };
        lv_draw_rect(layer, &r, &a);
    }
    int32_t ox = c.x1 + L->tx, oy = c.y1 + L->ty;
    lv_draw_label_dsc_t d;
    if(L->hang > 0) {                                  /* F5 list marker, right-aligned in its hang */
        lv_draw_label_dsc_init(&d);
        d.font = L->font;
        d.color = HEX(COL_INK_BODY);
        d.text = L->marker;
        d.align = LV_TEXT_ALIGN_RIGHT;
        lv_area_t a = { ox - L->hang, oy, ox - RA_RICH_HANG_GAP - 1, oy + lh - 1 };
        lv_draw_label(layer, &d, &a);
    }
    for(int i = 0; i < L->np; i++) {
        const line_piece_t *pc = &L->pc[i];
        int pressed = pc->s == ui->pressed_sentence, hi = pc->s == ui->hi_now;
        if(!pressed && !hi) continue;
        lv_draw_rect_dsc_init(&r);
        r.bg_color = HEX(pressed ? COL_LINE : COL_MARK_TINT);
        r.bg_opa = LV_OPA_COVER;
        r.radius = RA_UI_RUN_RADIUS;
        lv_area_t a = { ox + pc->x0 - RA_UI_RUN_PAD_H, oy - 1, ox + pc->x1 + RA_UI_RUN_PAD_H - 1, oy + lh };
        lv_draw_rect(layer, &r, &a);
    }
    if(!line_pixels(ui, L, layer, &c)) {
        for(int i = 0; i < L->np; i++) {
            const line_piece_t *pc = &L->pc[i];
            if(pc->len == 0) continue;
            lv_draw_label_dsc_init(&d);
            d.font = L->font;
            d.color = HEX(pc->s == ui->hi_now && pc->s != ui->pressed_sentence ? COL_MARK_INK : COL_INK_BODY);
            d.text = L->text + pc->at;
            d.text_length = pc->len;
            d.text_local = 0;
            lv_area_t a = { ox + pc->x0, oy, ox + pc->x0 + 2 * RA_UI_LAND_W, oy + lh - 1 };
            lv_draw_label(layer, &d, &a);
        }
    }
    if(o == ui->word.label && ui->word.s >= 0) {
        lv_draw_rect_dsc_init(&r);
        r.bg_color = HEX(COL_MARK_BAR);
        r.bg_opa = LV_OPA_COVER;
        lv_area_t a = ui->word.rel;
        lv_area_move(&a, c.x1, c.y1);
        lv_draw_rect(layer, &r, &a);
    }
}

/* The highlight state a line shows: the spoken and the pressed sentence
 * when it has a piece of them, else -1. */
static void line_state(const ra_ui_t *ui, const flow_line_t *L, int *hi, int *pr)
{
    *hi = ui->hi_now >= 0 && line_piece(L, ui->hi_now) ? ui->hi_now : -1;
    *pr = ui->pressed_sentence >= 0 && line_piece(L, ui->pressed_sentence) ? ui->pressed_sentence : -1;
}

/* Current sentence: mark_tint behind exactly its glyph runs on the lines it
 * is on, mark_ink text, and the 4 px mark_bar at 8..12 over the lines. Only
 * a line whose tint changes redraws (no style writes, nothing reflows).
 * Figure rows keep their own fill (line while pressed). */
static void apply_highlight(ra_ui_t *ui)
{
    int hi = -1;
    if(ui->st.chapter != NULL && ui->st.audio_ok && ui->st.active_sentence >= 0)
        hi = (int)ui->st.active_sentence;
    if(hi >= 0 && (ra_inline_slot(ui->inline_map, hi) >= 0 || (ui->figure_slot && ui->figure_slot[hi]))) hi = -1;
    ui->hi_now = hi;

    int shown = -1;
    for(int i = 0; i < ui->label_capacity; i++) {
        page_label_t *pl = &ui->page_labels[i];
        if(pl->sentence < 0 || pl->img) continue;
        if(pl->figure) {
            ui_set_bg_color(ui, pl->obj, pl->sentence == ui->pressed_sentence ? COL_LINE : COL_SURFACE);
            ui_set_bg_opa(ui, pl->obj, LV_OPA_COVER);
            continue;
        }
        /* F5 table cell (a label): the tint behind the whole cell. */
        int pr = pl->sentence == ui->pressed_sentence, on = pl->sentence == hi;
        if(on) shown = hi;
        ui_set_bg_color(ui, pl->obj, pr ? COL_LINE : COL_MARK_TINT);
        ui_set_bg_opa(ui, pl->obj, pr || on ? LV_OPA_COVER : LV_OPA_TRANSP);
        ui_set_text_color(ui, pl->obj, on && !pr ? COL_MARK_INK : COL_INK_BODY);
    }
    for(int i = 0; i < ui->line_capacity; i++) {
        flow_line_t *L = ui->lines[i];
        if(L->item < 0) continue;
        int h, p;
        line_state(ui, L, &h, &p);
        if(h >= 0) shown = hi;
        if(h != L->drawn_hi || p != L->drawn_press) {
            L->drawn_hi = (int16_t)h;
            L->drawn_press = (int16_t)p;
            lv_obj_invalidate(L->obj);
            ui->stat_line_redraws++;
        }
    }
    ui->highlighted = shown;
    /* The bar lives in the column over the sentence's lines, so it scrolls
     * with the text and needs no update per frame. */
    int bar = hi >= 0 && hi < row_count(ui);
    if(bar) ui_set_rect(ui, ui->mark_bar, RA_UI_MARK_BAR_X, row_top(ui, hi), RA_UI_MARK_BAR_W, row_h(ui, hi));
    ui_set_hidden(ui, ui->mark_bar, !bar || ui_panel(ui));
    word_sync(ui);
}

static int label_index_of(const ra_ui_t *ui, int sentence);

/* F5: a list item's marker, right-aligned in its hanging indent on the
 * first line (the text wraps under the text, not under the marker). The
 * text is the bound label's copy: nothing is allocated per draw. */
static void marker_draw_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    lv_obj_t *l = lv_event_get_current_target(e);
    if(ui == NULL) return;
    int i = label_index_of(ui, (int)(intptr_t)lv_obj_get_user_data(l));
    if(i < 0) return;
    const page_label_t *pl = &ui->page_labels[i];
    if(pl->obj != l || !pl->marker[0] || pl->hang <= 0) return;
    lv_area_t c, a;
    lv_obj_get_content_coords(l, &c);
    const lv_font_t *f = pl->font ? pl->font : ra_font_body;
    a.x1 = c.x1 - pl->hang;
    a.x2 = c.x1 - RA_RICH_HANG_GAP - 1;
    a.y1 = c.y1;
    a.y2 = c.y1 + lv_font_get_line_height(f) - 1;
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = pl->marker;
    d.font = f;
    d.color = lv_obj_get_style_text_color(l, LV_PART_MAIN);
    d.opa = LV_OPA_COVER;
    d.align = LV_TEXT_ALIGN_RIGHT;
    lv_draw_label(lv_event_get_layer(e), &d, &a);
}

static lv_obj_t *mk_sentence_label(ra_ui_t *ui)
{
    lv_obj_t *l = lv_label_create(ui->col);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);   /* the column is the target */
    lv_obj_add_flag(l, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_pos(l, RA_UI_TEXT_COL_X, 0);
    lv_obj_set_width(l, RA_UI_TEXT_COL_W);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(l, ra_font_body, 0);
    lv_obj_set_style_text_color(l, HEX(COL_INK_BODY), 0);
    lv_obj_set_style_text_line_space(l, RA_UI_TEXT_LINE_SPACE, 0);
    lv_obj_set_style_pad_left(l, RA_UI_SENT_PAD_H, 0);
    lv_obj_set_style_pad_right(l, RA_UI_SENT_PAD_H, 0);
    lv_obj_set_style_pad_bottom(l, RA_UI_SENT_PAD_V, 0);
    lv_obj_set_style_radius(l, RA_UI_SENT_RADIUS, 0);
    lv_obj_set_style_bg_color(l, HEX(COL_MARK_TINT), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    /* Synthetic CLICKED on a label (hosts, tests) taps that sentence. */
    lv_obj_add_event_cb(l, sentence_event_cb, LV_EVENT_CLICKED, ui);
    lv_obj_add_event_cb(l, marker_draw_cb, LV_EVENT_DRAW_MAIN_END, ui); /* F5 list marker */
    return l;
}

/* A label turns into a figure row or back. Only the marker needs a child
 * and a different inset. The column owns taps. */
static void set_marker(ra_ui_t *ui, page_label_t *pl, int fig)
{
    if(pl->figure == fig) return;
    pl->figure = fig;
    /* A figure row is a button-like 44 px row: surface fill, a 1 px line
     * border, the figure icon, "Figure N" in accent on one line and a
     * chevron, so it reads as something to open, never as body text. */
    lv_obj_t *l = pl->obj;
    int lh = lv_font_get_line_height(ra_font_body);
    lv_obj_set_style_pad_left(l, RA_UI_SENT_PAD_H + (fig ? RA_UI_FIG_ICON_W : 0), 0);
    lv_obj_set_style_pad_right(l, RA_UI_SENT_PAD_H + (fig ? RA_UI_FIG_CHEV_W : 0), 0);
    lv_obj_set_style_pad_bottom(l, fig ? 0 : RA_UI_SENT_PAD_V, 0);
    lv_obj_set_style_border_width(l, fig ? 1 : 0, 0);
    lv_obj_set_style_border_color(l, HEX(COL_LINE), 0);
    lv_label_set_long_mode(l, fig ? LV_LABEL_LONG_MODE_CLIP : LV_LABEL_LONG_MODE_WRAP);
    ui_set_text_color(ui, l, fig ? COL_ACCENT : COL_INK_BODY);
    if(fig) {
        ui_set_bg_color(ui, l, COL_SURFACE);
        int iy = (lh - 16) / 2;
        pl->icon = ra_w_icon(l, -RA_UI_FIG_ICON_W, iy, RA_ICON_FIGURE, 16, COL_ACCENT);
        lv_obj_add_flag(pl->icon, LV_OBJ_FLAG_IGNORE_LAYOUT);
        pl->chev = ra_w_icon(l, FIG_TEXT_W + 4, iy, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
        lv_obj_add_flag(pl->chev, LV_OBJ_FLAG_IGNORE_LAYOUT);
    }
    else {
        lv_obj_delete(pl->icon);
        pl->icon = NULL;
        lv_obj_delete(pl->chev);
        pl->chev = NULL;
    }
}

/* F5: font, inset and left rule of a text row (s < 0: a figure or image
 * row, which keeps the body font and its own border). Writes only on a
 * change, so rebinding a plain row costs nothing. */
static void row_style(ra_ui_t *ui, page_label_t *pl, int s)
{
    ra_rich_row_t rr;
    ra_rich_row(s >= 0 ? ui->rich : NULL, s, &rr);
    lv_obj_t *l = pl->obj;
    pl->nmarks = 0;
    if(pl->font != rr.font) {
        lv_obj_set_style_text_font(l, rr.font, 0);
        pl->font = rr.font;
        ui->stat_lv_sets++;
    }
    int x = s < 0 ? 0 : rr.x, w = (s < 0 || rr.w == 0) ? RA_UI_TEXT_COL_W : rr.w;
    if(pl->x != x || pl->w != w) {
        lv_obj_set_x(l, RA_UI_TEXT_COL_X + x);
        lv_obj_set_width(l, w);
        pl->x = x;
        pl->w = w;
    }
    pl->hang = s < 0 ? 0 : rr.hang;
    lv_memcpy(pl->marker, rr.marker, sizeof pl->marker);
    if(s < 0) {
        if(pl->rule) lv_obj_set_style_border_side(l, LV_BORDER_SIDE_FULL, 0);
        pl->rule = 0;
        pl->indent = 0;
        return;
    }
    if(pl->indent != rr.indent) {
        lv_obj_set_style_pad_left(l, RA_UI_SENT_PAD_H + rr.indent, 0);
        pl->indent = rr.indent;
    }
    if(pl->rule != rr.rule) {
        lv_obj_set_style_border_side(l, rr.rule ? LV_BORDER_SIDE_LEFT : LV_BORDER_SIDE_FULL, 0);
        lv_obj_set_style_border_width(l, rr.rule ? RA_RICH_RULE_W : 0, 0);
        lv_obj_set_style_border_color(l, HEX(COL_LINE), 0);
        lv_obj_set_style_border_post(l, false, 0);
        pl->rule = rr.rule;
    }
}

/* Top padding of an item: a figure row centres its one line in 44 px. */
static int item_pad_top(int para, int fig)
{
    if(fig) return (RA_UI_FIG_ROW_H - lv_font_get_line_height(ra_font_body)) / 2;
    return RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
}

static int item_at(const ra_ui_t *ui, int32_t y);

/* The line box [*t, *b) (column y) of the text line that holds column y;
 * 0 when y is in a line item's padding, past the column or on a block item
 * (figure, image or table rows are never cut into lines). Paragraph flow:
 * every text item is one line at its pad top. One binary search over the
 * item tops: no layout. */
static int line_box_at(const ra_ui_t *ui, int32_t y, int32_t *t, int32_t *b)
{
    if(row_count(ui) <= 0) return 0;
    int n = item_count(ui), k = item_at(ui, y);
    if(k >= n || y < item_top(ui, k) || item_block(ui, k)) return 0;
    uint8_t fl = ui->chapter->line_flags[k];
    flow_style_t fs;
    flow_style(ui->rich, ui->chapter->line_s[k], &fs);
    int lh = lv_font_get_line_height(fs.base);
    int32_t lt = item_top(ui, k) + ((fl & RA_LINE_FIRST) ? item_pad_top((fl & RA_LINE_PARA) != 0, 0) : 0);
    if(y < lt || y >= lt + lh) return 0;
    *t = lt;
    *b = lt + lh;
    return 1;
}

/* A view top that cuts no line in half: one that falls inside a line moves
 * to just above it (the line shows whole) or, past its middle, to just
 * below it (the line is left out). */
static int32_t line_snap(const ra_ui_t *ui, int32_t y)
{
    int32_t t, b;
    if(!line_box_at(ui, y, &t, &b)) return y;
    return (y - t) * 2 <= (b - t) ? t - RA_UI_COL_PAD_V : b;
}

/* Where text must stop (view y) so no line shows only in part above view
 * y lim: the top of the line that lim cuts, else lim itself. */
static int32_t line_cut(const ra_ui_t *ui, int32_t lim)
{
    int32_t t, b, y = ui->scroll + lim - 1;     /* the last row left showing */
    int k = item_at(ui, y);
    if(k < item_count(ui) && item_block(ui, k) && item_h(ui, k) <= 72) {        /* a figure row, not a picture */
        t = item_top(ui, k);
        if(t < y && t + item_h(ui, k) > y + 1 + 8 && t - ui->scroll > 0) return t - ui->scroll;
    }
    if(!line_box_at(ui, y, &t, &b) || b <= y + 1) return lim;
    return t - ui->scroll > 0 ? t - ui->scroll : lim;
}

/* The veil: at rest it hides the line (or the short figure row) the foot of
 * the screen would cut. Moving it is hidden. One binary search per change,
 * nothing laid out. */
static void veil_sync(ra_ui_t *ui)
{
    if(ui->veil == NULL) return;
    int32_t bottom = text_bottom(ui) - RA_UI_TEXT_COL_Y;
    int32_t top = bottom;
    if(row_count(ui) > 0 && !ui_panel(ui)) {
        int moving = ui->ep.on || ui->sw.scroll || ui->mo.mode != MO_NONE;
        if(!moving) top = line_cut(ui, bottom);
    }
    if(top >= bottom) {
        ui_set_hidden(ui, ui->veil, 1);
        return;
    }
    ui_set_rect(ui, ui->veil, 0, RA_UI_TEXT_COL_Y + top, RA_UI_SCROLLBAR_X, bottom - top);
    ui_set_hidden(ui, ui->veil, 0);
}

/* Give a pooled label block row s (a figure marker, an inline image or an
 * F5 side-by-side table cell): its text, its inset and its measured height
 * at its column top. */
static void bind_row(ra_ui_t *ui, page_label_t *pl, int s, int32_t top)
{
    int fig = (ui->figure_slot != NULL && ui->figure_slot[s] != 0) ? 1 : 0;
    int para = (ui->para_start != NULL && ui->para_start[s]) ? 1 : 0;
    set_marker(ui, pl, fig);
    lv_obj_t *l = pl->obj;
    pl->sentence = s;
    lv_obj_set_user_data(l, (void *)(intptr_t)s);
    int pt = item_pad_top(para, fig);
    if(lv_obj_get_style_pad_top(l, LV_PART_MAIN) != pt) lv_obj_set_style_pad_top(l, pt, 0);
    int h = (int)ui->chapter->sentence_h[s];
    if(pl->h != h) {
        lv_obj_set_height(l, h);
        pl->h = h;
    }
    lv_obj_set_y(l, top);
    pl->y = (int)top;
    int img = !fig && ra_inline_row_h(ui->inline_map, s) > 0;
    row_style(ui, pl, fig || img ? -1 : s);
    if(img || pl->img) ui->img_dirty = 1;
    pl->img = img;
    if(fig) {
        char mb[96], fit[128];
        ra_w_fit_text(fit, (int)sizeof(fit),
                      marker_text((const char *const *)ui->texts, ui->chapter->sentence_count, s, mb, (int)sizeof(mb)),
                      ra_font_body, FIG_TEXT_W, 1);
        lv_label_set_text(l, fit);
    }
    else if(!img && ra_rich_has(ui->rich, s)) {
        /* F5 table cell: one composed copy per bind (the label owns it). */
        static char comp[RA_RICH_COMPOSE_CAP];
        int nm = 0;
        if(ra_rich_compose(ui->rich, s, ui->texts[s], comp, (int)sizeof comp, pl->mark, pl->mark_note, &nm, RA_RICH_MAX_REFS) >= 0)
            lv_label_set_text(l, comp);
        else lv_label_set_text_static(l, ui->texts[s] ? ui->texts[s] : "");
        pl->nmarks = nm;
    }
    else lv_label_set_text_static(l, img ? "" : (ui->texts[s] ? ui->texts[s] : ""));
    ui->stat_lv_sets++;
    lv_obj_remove_flag(l, LV_OBJ_FLAG_HIDDEN);
    ui->stat_binds++;
}

static void unbind_row(ra_ui_t *ui, page_label_t *pl)
{
    if(pl->sentence < 0) return;
    if(pl->img) ui->img_dirty = 1;
    pl->img = 0;
    pl->sentence = -1;
    lv_obj_add_flag(pl->obj, LV_OBJ_FLAG_HIDDEN);
}

static void line_click_cb(lv_event_t *e);

static flow_line_t *mk_line(ra_ui_t *ui)
{
    flow_line_t *L = lv_malloc_zeroed(sizeof *L);
    if(L == NULL) return NULL;
    L->item = -1;
    L->slot = ui->line_capacity;
    lv_obj_t *o = lv_obj_create(ui->col);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);   /* the column is the target */
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_user_data(o, L);
    lv_obj_add_event_cb(o, line_draw_cb, LV_EVENT_DRAW_MAIN, ui);
    /* Synthetic CLICKED on a line (hosts, tests) taps its first sentence. */
    lv_obj_add_event_cb(o, line_click_cb, LV_EVENT_CLICKED, ui);
    L->obj = o;
    L->drawn_hi = L->drawn_press = -1;
    return L;
}

/* Give a pooled line column item k: copy its pieces (each sentence's bytes
 * on this line, composed when styled) and measure where their glyph runs
 * start and end. Once per line entering the view; drawing only reads it. */
static void bind_line(ra_ui_t *ui, flow_line_t *L, int k)
{
    const ra_chapter_t *ch = ui->chapter;
    int s0 = ch->line_s[k], s1 = ch->sentence_count;
    uint32_t o0 = ch->line_off[k], o1 = 0;
    if(k + 1 < ch->line_count) { s1 = ch->line_s[k + 1]; o1 = ch->line_off[k + 1]; }
    flow_style_t fs;
    flow_style(ui->rich, s0, &fs);
    int any = 0;
    for(int s = s0; s <= s1 && s < ch->sentence_count; s++) {
        if(s == s1 && o1 == 0) break;
        ra_rich_row_t rr;
        ra_rich_row(ui->rich, s, &rr);
        any |= rr.styled;
    }
    L->font = any ? ra_rich_font(fs.base) : fs.base;
    uint8_t fl = ch->line_flags[k];
    int para = (fl & RA_LINE_PARA) != 0;
    L->tx = (int16_t)(RA_UI_SENT_PAD_H + fs.indent + (fs.rule ? RA_RICH_RULE_W : 0));
    L->ty = (int16_t)((fl & RA_LINE_FIRST) ? RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0) : 0);
    L->rule_h = (int16_t)(fs.rule ? item_box_h(ui, k) : 0);
    L->hang = 0;
    L->marker[0] = 0;
    if((fl & RA_LINE_FIRST) && fs.marker && o0 == 0) {          /* F5: the list marker in the hang */
        ra_rich_row_t mr;
        ra_rich_row(ui->rich, s0, &mr);
        if(mr.hang > 0 && mr.marker[0]) {
            L->hang = (int16_t)mr.hang;
            lv_memcpy(L->marker, mr.marker, sizeof L->marker);
        }
    }
    L->np = L->nm = 0;
    int32_t sp = text_w(" ", 1, L->font), x = 0;
    uint32_t at = 0;
    for(int s = s0; s <= s1 && s < ch->sentence_count && L->np < LINE_PIECES; s++) {
        if(s == s1 && o1 == 0) break;
        const char *t;
        int len;
        int styled = sent_composed(ui, s, &t, &len);
        uint32_t plen = (uint32_t)lv_strlen(ui->texts[s] ? ui->texts[s] : "");
        uint32_t p0 = s == s0 ? o0 : 0, p1 = s == s1 ? o1 : plen;
        if(p1 > plen) p1 = plen;
        uint32_t c0 = styled ? (p0 == 0 ? 0 : s_lmap[p0]) : p0;
        uint32_t c1 = styled ? (p1 >= plen ? (uint32_t)len : s_lmap[p1]) : p1;
        if(c1 < c0) c1 = c0;
        uint32_t n = c1 - c0;
        if(at + n + 1 > LINE_TEXT_CAP) n = at + 1 < LINE_TEXT_CAP ? LINE_TEXT_CAP - 1 - at : 0;
        while(n > 0 && (t[c0 + n] & 0xC0) == 0x80) n--;       /* never cut a character */
        line_piece_t *pc = &L->pc[L->np++];
        pc->s = (int16_t)s;
        pc->at = (uint8_t)at;
        pc->len = (uint8_t)n;
        pc->p0 = (uint16_t)p0;
        pc->p1 = (uint16_t)p1;
        lv_memcpy(L->text + at, t + c0, n);
        L->text[at + n] = 0;
        uint32_t trim = n;
        while(trim > 0 && L->text[at + trim - 1] == ' ') trim--;
        pc->x0 = (int16_t)x;
        int32_t wt = text_w(L->text + at, trim, L->font);
        pc->x1 = (int16_t)(x + wt);
        /* footnote markers in this piece */
        for(int m = 0; styled && m < s_lnm && L->nm < LINE_MARKS; m++) {
            if(s_lmark[m] < c0 || s_lmark[m] >= c0 + n) continue;
            L->mk[L->nm].s = (int16_t)s;
            L->mk[L->nm].note = s_lnote[m];
            L->mk[L->nm].x = (int16_t)(x + text_w(L->text + at, s_lmark[m] - c0, L->font));
            L->nm++;
        }
        x += wt + (int32_t)(n - trim) * sp;
        if(p1 >= plen) x += sp;                               /* the joining space */
        at += n + 1;
    }
    L->item = k;
    L->ink_count = -1;
    L->drawn_hi = L->drawn_press = -2;                        /* apply_highlight decides */
    int32_t y = item_top(ui, k);
    int h = item_h(ui, k);
    if(L->y != y || L->h != h || lv_obj_has_flag(L->obj, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_pos(L->obj, RA_UI_TEXT_COL_X, y);
        lv_obj_set_size(L->obj, RA_UI_TEXT_COL_W, h);
        L->y = (int16_t)(y > INT16_MAX ? INT16_MAX : y);
        L->h = (int16_t)h;
    }
    lv_obj_remove_flag(L->obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(L->obj);
    ui->stat_binds++;
}

static void unbind_line(ra_ui_t *ui, flow_line_t *L)
{
    if(L->item < 0) return;
    if(ui->word.label == L->obj) word_hide(ui);
    L->item = -1;
    L->y = -1;
    lv_obj_add_flag(L->obj, LV_OBJ_FLAG_HIDDEN);
}

static void unbind_all(ra_ui_t *ui)
{
    for(int i = 0; i < ui->label_capacity; i++) unbind_row(ui, &ui->page_labels[i]);
    for(int i = 0; i < ui->line_capacity; i++) unbind_line(ui, ui->lines[i]);
}

/* First item whose bottom is below column y (binary search on the tops). */
static int item_at(const ra_ui_t *ui, int32_t y)
{
    int n = item_count(ui), lo = 0, hi = n;
    while(lo < hi) {
        int mid = (lo + hi) / 2;
        if(item_top(ui, mid) + item_h(ui, mid) <= y) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* Bind exactly the items the viewport shows (lines and block rows);
 * release the rest. */
static void col_sync(ra_ui_t *ui)
{
    if(row_count(ui) <= 0) return;
    int n = item_count(ui);
    int32_t top = ui->scroll, bot = top + VIEW_H;
    int first = item_at(ui, top);
    int last = first;
    while(last < n && item_top(ui, last) < bot) last++;          /* [first, last) */
    int changed = 0;
    for(int i = 0; i < ui->label_capacity; i++) {
        page_label_t *pl = &ui->page_labels[i];
        if(pl->sentence < 0) continue;
        int k = sent_first_item(ui, pl->sentence), kb = k;
        if(row_grp(ui, pl->sentence)) grp_items(ui, grp_head(ui, pl->sentence), &k, &kb);   /* F5 table row */
        if(kb < first || k >= last) {
            unbind_row(ui, pl);
            changed = 1;
        }
    }
    for(int i = 0; i < ui->line_capacity; i++) {
        flow_line_t *L = ui->lines[i];
        if(L->item >= 0 && (L->item < first || L->item >= last)) {
            unbind_line(ui, L);
            changed = 1;
        }
    }
    for(int k = first; k < last; k++) {
        if(item_block(ui, k)) {
            int s = ui->chapter->line_s[k], e = s + 1;
            int g = row_grp(ui, s);
            if(g) while(e < row_count(ui) && row_grp(ui, e) == g) e++;   /* F5: every cell of the table row */
            for(; s < e; s++) {
                if(label_index_of(ui, s) >= 0) continue;
                page_label_t *pl = NULL;
                for(int i = 0; i < ui->label_capacity && !pl; i++)
                    if(ui->page_labels[i].sentence < 0) pl = &ui->page_labels[i];
                if(pl == NULL) {
                    if(ui->label_capacity >= RA_UI_MAX_LIVE_ROWS) { ui->stat_pool_full++; break; }
                    pl = &ui->page_labels[ui->label_capacity++];
                    *pl = (page_label_t){ .sentence = -1, .obj = mk_sentence_label(ui), .w = RA_UI_TEXT_COL_W };
                }
                bind_row(ui, pl, s, g ? row_top(ui, s) : item_top(ui, k));
                changed = 1;
            }
            continue;
        }
        if(line_of_item(ui, k)) continue;
        flow_line_t *L = NULL;
        for(int i = 0; i < ui->line_capacity && !L; i++)
            if(ui->lines[i]->item < 0) L = ui->lines[i];
        if(L == NULL) {
            if(ui->line_capacity >= RA_UI_MAX_LIVE_LINES || (L = mk_line(ui)) == NULL) { ui->stat_pool_full++; continue; }
            ui->lines[ui->line_capacity++] = L;
        }
        bind_line(ui, L, k);
        changed = 1;
    }
    ui->first_row = first < n ? ui->chapter->line_s[first] : 0;
    ui->label_count = 0;
    for(int i = 0; i < ui->label_capacity; i++) ui->label_count += ui->page_labels[i].sentence >= 0;
    ui->line_live = 0;
    for(int i = 0; i < ui->line_capacity; i++) ui->line_live += ui->lines[i]->item >= 0;
    if(ui->label_count + ui->line_live > ui->stat_live_max) ui->stat_live_max = ui->label_count + ui->line_live;
    if(ui->img_dirty) {
        /* Image rows entered or left: the inline view keeps the pixels of
         * rows that stay and frees the others (lazy load, ra_inline.h). */
        ui->img_dirty = 0;
        ra_inline_page_begin(ui->inl);
        for(int i = 0; i < ui->label_capacity; i++) {
            page_label_t *pl = &ui->page_labels[i];
            if(pl->sentence < 0 || !pl->img) continue;
            ra_inline_page_row(ui->inl, pl->obj, ra_inline_slot(ui->inline_map, pl->sentence), RA_UI_TEXT_COL_W,
                               RA_UI_SENT_PAD_H, RA_INLINE_PAD_V, COL_INK_BODY);
        }
        ra_inline_page_end(ui->inl);
    }
    if(changed) apply_highlight(ui);
}

/* Thin position bar at the right edge: static between scrolls. */
/* The scroll thumb: shown (and kept for 1 s, then a 200 ms fade) only when
 * the column moves under a finger or a fling, never for a follow glide. */
static void sbar_sync(ra_ui_t *ui)
{
    if(ui->sbar == NULL) return;
    if(ui->scroll_max <= 0 || ui_panel(ui)) {
        ui_set_hidden(ui, ui->sbar, 1);
        return;
    }
    if(!ui->ep.on) return;
    ra_comp_scroll_thumb_set(ui->sbar, clamp_i32(ui->scroll, 0, ui->scroll_max), ui->scroll_max, ui->col_h);
}

static void refresh_menu(ra_ui_t *ui);

/* ---- Scroll episodes: frames, worst frame, lead (RASCROLL) ---------------- */

static void ep_begin(ra_ui_t *ui, int kind)
{
    if(ui->ep.on) {
        if(kind == RA_UI_SCROLL_FINGER) ui->ep.kind = kind;
        return;
    }
    lv_memzero(&ui->ep, sizeof ui->ep);
    ui->ep.on = 1;
    ui->ep.kind = kind;
    ui->ep.y0 = ui->scroll;
    ui->ep.min_lead = -1;
    veil_sync(ui);                  /* moving: off (unless the pill shows) */
}

static void ep_frame(ra_ui_t *ui)
{
    if(!ui->ep.on) return;
    uint32_t now = lv_tick_get();
    if(ui->ep.frames) {
        uint32_t gap = now - ui->ep.last;
        /* A finger held still between moves is no late frame. */
        /* Under the finger a frame is a moving read (one held still is no
         * late frame); in motion the timer's ticks are the frames. */
        if(ui->mo.mode == MO_NONE && gap > ui->ep.worst && gap <= 100) ui->ep.worst = gap;
    }
    else ui->ep.first = now;
    ui->ep.last = now;
    ui->ep.frames++;
    int32_t l = lead_now();
    if(l >= 0 && (ui->ep.min_lead < 0 || l < ui->ep.min_lead)) ui->ep.min_lead = l;
    int32_t d = ui->scroll - ui->ep.y0;
    if(d < 0) d = -d;
    if(d > ui->ep.dist) ui->ep.dist = d;
    int32_t over = ui->scroll < 0 ? -ui->scroll : ui->scroll > ui->scroll_max ? ui->scroll - ui->scroll_max : 0;
    if(over > ui->scroll_stats.max_overscroll) ui->scroll_stats.max_overscroll = over;
}

static void ep_end(ra_ui_t *ui)
{
    if(!ui->ep.on) return;
    ui->ep.on = 0;
    veil_sync(ui);                  /* at rest again: the cut line goes */
    if(ui->ep.frames == 0) return;
    uint32_t ms = ui->ep.last - ui->ep.first;
    ra_ui_scroll_stats_t *s = &ui->scroll_stats;
    s->episodes++;
    s->kind = ui->ep.kind;
    s->frames = ui->ep.frames;
    s->ms = ms;
    s->worst_ms = ui->ep.worst;
    s->min_lead_ms = ui->ep.min_lead;
    s->total_frames += ui->ep.frames;
    if(ui->ep.worst > s->worst_ever_ms) s->worst_ever_ms = ui->ep.worst;
    if(ui->ep.min_lead >= 0 && (s->min_lead_ever_ms < 0 || ui->ep.min_lead < s->min_lead_ever_ms))
        s->min_lead_ever_ms = ui->ep.min_lead;
    const ra_trans_env_t *e = ra_trans_env();
    if(e && e->trace) {
        uint32_t wf = ui->ep.worst > 0xffff ? 0xffff : ui->ep.worst;
        e->trace("RASCROLL", (ui->ep.frames & 0xffffu) | (wf << 16), (ms & 0xffffffu) | ((uint32_t)ui->ep.kind << 28));
        e->trace("RASCRLD", ui->ep.min_lead < 0 ? 0xffffffffu : (uint32_t)ui->ep.min_lead, (uint32_t)ui->ep.dist);
#ifdef RA_TR_PROFILE
        e->trace("RASCRP", ui->ep.moved, ui->ep.full);
#endif
    }
    char b[64];
    uint32_t fps10 = ms ? (ui->ep.frames - 1) * 10000u / ms : 0;
    lv_snprintf(b, sizeof b, "scroll %s: %u frames %u.%u fps worst %u ms", ui->ep.kind == RA_UI_SCROLL_GLIDE ? "glide" : "finger",
                (unsigned)ui->ep.frames, (unsigned)(fps10 / 10), (unsigned)(fps10 % 10), (unsigned)ui->ep.worst);
    ui_status(ui, b);
}

/* One scroll frame: move the column, bind rows that came into view, move
 * the position bar, update the percent. Returns 1 when it moved. */
static int scroll_set(ra_ui_t *ui, int32_t y)
{
    if(ui->col == NULL || y == ui->scroll) return 0;
    ui->scroll = y;
    veil_sync(ui);
    const ra_trans_env_t *env = ra_trans_env();
    lv_area_t view;
    lv_obj_get_coords(ui->text_clip, &view);
    /* The gradients and the thumb stay fixed over the moving column. */
    int over = ui->sheet_open || ui->hints;
    int ok = ui->ep.on && !ui_panel(ui) && !over && !lead_low() && env;
    if(ok) {
        ra_present_fixed(ui->sbar, &view);
        ra_present_fixed(ui->pill, &view);
        ra_present_fixed(ui->toast, &view);
        ra_present_fixed(ui->band, &view);
        ra_present_fixed(ui->veil, &view);
    }
    int32_t dy = -y - lv_obj_get_y(ui->col);
    if(ok && ra_comp_scroll(ui->edges, ui->col, view, dy, env->surface, false)) ui->ep.moved++;
    else {
        if(ui->ep.on) ui->ep.full++;
        lv_obj_set_y(ui->col, -y);
    }
    col_sync(ui);
    sbar_sync(ui);
    refresh_menu(ui);
    ep_frame(ui);
    return 1;
}

static int32_t clamp_scroll(const ra_ui_t *ui, int32_t y)
{
    return clamp_i32(y, 0, ui->scroll_max);
}

/* ---- Motion: momentum, glides, bounce (one tick timer, only while moving) */

static void mo_timer_cb(lv_timer_t *t);

static void motion_stop(ra_ui_t *ui)
{
    if(ui->mo.timer) lv_timer_delete(ui->mo.timer);
    ui->mo.timer = NULL;
    ui->mo.mode = MO_NONE;
}

static void motion_start(ra_ui_t *ui, int mode)
{
    ui->mo.mode = mode;
    ui->mo.t_last = lv_tick_get();
    if(ui->ep.on && ui->ep.frames) ui->ep.last = ui->mo.t_last;   /* motion frames count from here */
    if(ui->mo.timer == NULL) ui->mo.timer = lv_timer_create(mo_timer_cb, RA_SCROLL_TICK_MS, ui);
}

static int spoken_sentence(const ra_ui_t *cui);
static int row_in_view(const ra_ui_t *ui, int s);

/* Follow paused by a scroll comes back on its own where following would
 * leave the column as it is (or within a nudge of it): the spoken sentence
 * is in full view where follow would keep it, or the column cannot move.
 * A rejoin never moves the text the reader placed by more than a nudge.
 * Checked when a scroll settles and whenever the spoken sentence changes
 * with nothing moving (a drag in the lead-in, before the first cue, has no
 * spoken sentence to judge by when it settles). Returns 1 when it rejoined. */
static int follow_rejoin(ra_ui_t *ui)
{
    if(ui->st.follow || !ui->st.audio_ok || !ui->paused_by_scroll) return 0;
    if(ui->sw.scroll || ui->mo.mode != MO_NONE) return 0;
    int sp = spoken_sentence(ui);
    if(sp < 0 || sp >= row_count(ui)) return 0;
    int32_t to = follow_target(ui, sp, 0);
    int32_t off = to >= 0 ? to - ui->scroll : 0;
    if(off < 0) off = -off;
    int in_place = row_in_view(ui, sp) && (to < 0 || off == 0);
    int nudge = to >= 0 && off < RA_UI_TAP_SLOP;
    if(!in_place && !nudge && ui->scroll_max > 0) return 0;
    ui->st.follow = 1;
    ui->paused_by_scroll = 0;
    ui_status(ui, "follow: spoken sentence still in view");
    return 1;
}

/* The finger is gone and nothing moves: close the episode. Scrolling that
 * leaves the spoken sentence in full view did not scroll away from it:
 * follow carries on. */
static void glide_to(ra_ui_t *ui, int32_t y, uint32_t ms, int kind);

static void settle(ra_ui_t *ui)
{
    int was_on = ui->ep.on;
    ep_end(ui);
    follow_rejoin(ui);
    if(was_on) ra_ui_refresh(ui);
}

/* Whole lines at rest (depth-system rule 7): a column that comes to rest on
 * its own (a drag let go, a fling run out) with its top line cut by the
 * screen edge eases onto a whole line first, then settles when that lands.
 * A catch (a press on the moving column, the bars, an edge drag) or a host
 * placement stays exactly where it is: those call settle() directly. */
static void settle_rest(ra_ui_t *ui)
{
    if(row_count(ui) > 0 && ui->mo.mode == MO_NONE && !ui->sw.scroll &&
       !ui_panel(ui) && !lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) {
        int32_t to = clamp_scroll(ui, line_snap(ui, ui->scroll));
        if(to != ui->scroll && ui->scroll >= 0 && ui->scroll <= ui->scroll_max) {
            ui->scroll_stats.snaps++;
            glide_to(ui, to, RA_UI_SNAP_MS, RA_UI_SCROLL_FINGER);
            return;
        }
    }
    settle(ui);
}

/* Ease-out (cubic) from where the column is to y over ms. A low audio
 * lead, a hidden reader or the Instant setting jump instead. */
static void glide_to(ra_ui_t *ui, int32_t y, uint32_t ms, int kind)
{
    /* During a slide the displayed layers are immutable snapshots.
     * Advance the hidden model once. No animation may compete for that
     * surface while the gesture owns it. */
    int hidden = ui_panel(ui) || ui->sheet_open || ui->hints || ra_trans_active() ||
                 lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
    if(y == ui->scroll) {
        if(ui->mo.mode == MO_ANIM) motion_stop(ui);
        return;
    }
    int32_t far = y - ui->scroll;
    if(far < 0) far = -far;
    if(lead_low() || hidden || ui->set.transitions != RA_TRANS_SLIDE ||
       (kind == RA_UI_SCROLL_GLIDE && far > 3 * VIEW_H)) {
        motion_stop(ui);
        scroll_set(ui, y);
        ui->scroll_stats.jumps++;
        if(kind == RA_UI_SCROLL_FINGER) settle(ui);
        /* A jump that replaces a running glide (a follow retarget while the
         * lead is low) ends its episode too: none stays open at rest. */
        else if(ui->ep.on && !ui->sw.scroll) ep_end(ui);
        return;
    }
    if(ui->mo.mode == MO_ANIM && ui->mo.an_to == y) return;   /* already on its way */
    ep_begin(ui, kind);
    if(ui->ep.frames == 0) ep_frame(ui);                        /* the clock starts at the first frame */
    ui->mo.an_from = ui->scroll;
    ui->mo.an_to = y;
    ui->mo.an_t0 = lv_tick_get();
    /* A one-pixel correction should take one frame, not a full bounce. */
    ui->mo.an_ms = (uint32_t)far < ms / 16 ? (uint32_t)far * 16 : ms;
    ui->mo.an_kind = kind;
    if(kind == RA_UI_SCROLL_GLIDE) ui->scroll_stats.glides++;
    else ui->scroll_stats.bounces++;
    motion_start(ui, MO_ANIM);
}

/* A press that lands outside the column (the bars, the edges) or a slide
 * about to snapshot the reader: whatever the column is doing ends now, so
 * no frame pays for scrolling under an overlay and the snapshot is the
 * reader as it stays. A fling or bounce stops in place (inside the ends);
 * a follow glide (finish: a snapshot is next) lands where it was going. */
static void motion_catch(ra_ui_t *ui, int finish)
{
    if(ui->mo.mode == MO_NONE) return;
    if(ui->mo.mode == MO_ANIM && ui->mo.an_kind == RA_UI_SCROLL_GLIDE) {
        if(!finish) return;
        int32_t to = ui->mo.an_to;
        motion_stop(ui);
        scroll_set(ui, to);
        ep_end(ui);
        return;
    }
    motion_stop(ui);
    ui->scroll_stats.catches++;
    if(ui->scroll < 0 || ui->scroll > ui->scroll_max) scroll_set(ui, clamp_scroll(ui, ui->scroll));
    settle(ui);
}

static void bounce_back(ra_ui_t *ui)
{
    int32_t to = clamp_scroll(ui, ui->scroll);
    if(to == ui->scroll) { motion_stop(ui); settle(ui); return; }
    glide_to(ui, to, RA_UI_BOUNCE_MS, RA_UI_SCROLL_FINGER);
}

static void mo_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    uint32_t now = lv_tick_get();
    uint32_t dt = now - ui->mo.t_last;
    if(dt == 0) return;
    if(dt > 50) dt = 50;                       /* a stalled frame never teleports */
    ui->mo.t_last = now;
    if(ui->ep.on && ui->ep.frames) {           /* frame cadence while in motion */
        uint32_t gap = now - ui->ep.last;
        if(gap > ui->ep.worst) ui->ep.worst = gap;
        ui->ep.last = now;
    }
    if(ui->mo.mode == MO_FLING) {
        int32_t y;
        bool moving = ra_scroll_coast(&ui->sw.track, dt, ui->scroll_max, !lead_low(), &y);
        scroll_set(ui, y);
        if(!moving) {
            motion_stop(ui);
            if(y < 0 || y > ui->scroll_max) bounce_back(ui);
            else settle_rest(ui);
        }
        return;
    }
    if(ui->mo.mode == MO_ANIM) {
        uint32_t el = now - ui->mo.an_t0;
        int kind = ui->mo.an_kind;
        if(el >= ui->mo.an_ms) {
            motion_stop(ui);
            scroll_set(ui, ui->mo.an_to);
            if(kind == RA_UI_SCROLL_FINGER || !ui->sw.down) settle(ui);
            else ep_end(ui);
            return;
        }
        scroll_set(ui, ra_scroll_ease(ui->mo.an_from, ui->mo.an_to, el, ui->mo.an_ms));
        return;
    }
    motion_stop(ui);
}

/* ---- Follow (F12): the spoken sentence stays in the upper third ----------- */

static int row_in_view(const ra_ui_t *ui, int s)
{
    if(s < 0 || s >= row_count(ui)) return 0;
    int32_t y = row_top(ui, s) - ui->scroll;
    int h = row_h(ui, s);
    if(h > VIEW_H) return y < VIEW_H && y + h > 0;
    return y >= 0 && y + h <= TEXT_FIELD(ui);     /* above the notice field, including the last line */
}

/* Where a follow puts the column for spoken sentence s (force: always
 * place it; else -1 while it is fine where it is). It anchors on the line
 * the sentence starts on. A sentence taller than the third below the top
 * follows its spoken line: the line holding its spoken word (else its
 * cue's elapsed share of its height, narration interpolated over the
 * lines), snapped to that line's top. */
static int32_t follow_target(const ra_ui_t *ui, int s, int force)
{
    if(s < 0 || s >= row_count(ui)) return -1;
    int32_t y = row_top(ui, s), rel = y - ui->scroll;
    int h = row_h(ui, s);
    int32_t want;
    if(h <= VIEW_H - RA_UI_FOLLOW_ZONE) {
        if(!force && rel >= 0 && rel <= RA_UI_FOLLOW_ZONE && rel + h <= TEXT_FIELD(ui)) return -1;
        want = y - RA_UI_FOLLOW_TOP;
    }
    else {
        int32_t line = y;
        const ra_chapter_t *ch = ui->chapter;
        int c = ch->sentence_cue[s];
        if(c >= 0 && ui->st.active_sentence == s) {
            /* The line holding the spoken word now (read from the clock, not
             * from the underline, which moves after this); inside a word
             * longer than a line, its time share of the word's bytes. */
            const ra_cue_t *cue = &ch->cues[c];
            const char *txt = ui->texts[s] ? ui->texts[s] : "";
            int32_t now = ui->st.media_ms;
            int w = ra_word_at(ch, c, txt, now);
            uint32_t b0 = 0, b1 = 0;
            if(w >= 0 && ra_word_span(txt, w, &b0, &b1)) {
                int32_t t0 = ra_word_start_ms(ch, c, txt, w), t1 = ra_word_start_ms(ch, c, txt, w + 1);
                if(t1 <= t0) t1 = (int32_t)cue->end_ms;
                uint32_t b = b0;
                if(t0 >= 0 && t1 > t0 && now > t0)
                    b = b0 + (uint32_t)((uint64_t)(b1 - b0) * (uint32_t)(now - t0 > t1 - t0 ? t1 - t0 : now - t0) / (uint32_t)(t1 - t0));
                line = item_top(ui, item_of(ui, s, b));
            }
            else {
                int32_t len = (int32_t)cue->end_ms - (int32_t)cue->start_ms;
                int32_t el = now - (int32_t)cue->start_ms;
                if(len > 0 && el > 0) line = y + (int32_t)((int64_t)h * (el > len ? len : el) / len);
                int k = item_at(ui, line);
                if(k < item_count(ui)) line = item_top(ui, k);
            }
        }
        int32_t lrel = line - ui->scroll;
        if(!force && rel <= RA_UI_FOLLOW_ZONE && lrel >= 0 && lrel <= 2 * VIEW_H / 3) return -1;
        want = line - VIEW_H / 3;
        if(want > y - RA_UI_FOLLOW_TOP && line - y < VIEW_H / 3) want = y - RA_UI_FOLLOW_TOP;
    }
    /* The view's top line shows whole (never cut in half by the top edge):
     * snapped up to show the cut line, unless that would put the spoken
     * sentence (or line) past the follow zone; then down past it. */
    int32_t to = line_snap(ui, want), t, b;
    if(to < want && y - to > RA_UI_FOLLOW_ZONE && line_box_at(ui, want, &t, &b)) to = b;
    return clamp_scroll(ui, to);
}

/* While following: glide (or jump) the spoken sentence into place. Never
 * under a finger on the text, during a fling or a bounce. */
static void follow_check(ra_ui_t *ui, int force)
{
    if(!ui->st.follow || !ui->st.audio_ok || row_count(ui) <= 0) return;
    if(ui->sw.scroll || (ui->sw.down && ui->sw.in_col)) return;
    if(ui->mo.mode == MO_FLING || (ui->mo.mode == MO_ANIM && ui->mo.an_kind == RA_UI_SCROLL_FINGER)) return;
    int s = spoken_sentence(ui);
    /* F13: a rotation put this sentence in place; the next follow move
     * happens at the next sentence (spec 9.3). */
    if(ui->follow_hold >= 0) {
        if(s == ui->follow_hold && !force) return;
        ui->follow_hold = -1;
    }
    int32_t to = follow_target(ui, s, force);
    if(to < 0) return;
    glide_to(ui, to, RA_UI_GLIDE_MS, RA_UI_SCROLL_GLIDE);
}

/* Measure the bound chapter once (the host's layout pass normally did,
 * see ra_ui_paginate_step) and lay the column out: item tops, height,
 * limits. */
static void col_layout(ra_ui_t *ui)
{
    ra_chapter_t *ch = ui->chapter;
    unbind_all(ui);
    ui->col_serial = -1;
    ui->label_count = 0;
    ui->line_live = 0;
    ra_inline_page_begin(ui->inl);
    ra_inline_page_end(ui->inl);
    ui->img_dirty = 0;
    ui->layout_serial++;
    if(ch == NULL || ui->texts == NULL || ch->sentence_count <= 0) {
        ui->col_h = 0;
        ui->scroll_max = 0;
        return;
    }
    if(ch->line_count == 0 || ch->sentence_h[0] == 0 || measured_stale(ch)) {   /* F13: or measured for the other layout */
        int16_t page = ui->st.page;
        ra_ui_paginate_rich(ch, ui->texts, ui->para_start, ui->figure_slot, ui->inline_map, ui->rich, NULL);
        ui->st.page = page;
    }
    int n = ch->line_count;
    if(n <= 0) {
        ui->col_h = 0;
        ui->scroll_max = 0;
        return;
    }
    if(ui->item_y_cap < n + 1) {
        lv_free(ui->item_y);
        ui->item_y = lv_malloc((size_t)(n + 1) * sizeof ui->item_y[0]);
        ui->item_y_cap = ui->item_y ? n + 1 : 0;
        if(ui->item_y == NULL) {
            ui->col_h = 0;
            ui->scroll_max = 0;
            return;
        }
    }
    int32_t y = 0;
    for(int k = 0; k < n; k++) {
        ui->item_y[k] = y;
        y += ch->line_h[k];
    }
    ui->item_y[n] = y;
    ui->col_h = y - RA_UI_SENT_GAP + 2 * RA_UI_COL_PAD_V;
    /* A column that scrolls ends with the pill's field of paper, so its last
     * sentence can rest above the pill. One that fits the view stays as it
     * is: it never scrolls, and the veil keeps text out of the pill. */
    if(ui->col_h > PILL_FIELD) ui->col_h += COL_TAIL;
    ui->scroll_max = ui->col_h > VIEW_H ? ui->col_h - VIEW_H : 0;
    ui->col_serial = ui->chapter_serial;
    /* The end of the chapter shows its top line whole too: an end that
     * would cut a line moves past it (a few px of paper below the last). */
    int32_t lt, lb;
    if(ui->scroll_max > 0 && line_box_at(ui, ui->scroll_max, &lt, &lb)) ui->scroll_max = lb;
    lv_obj_set_height(ui->col, ui->scroll_max + VIEW_H);
    ui->marks_page = -1;
}

/* Bookmark marks in the right margin: column children at their sentence's
 * first line, placed once per layout or bookmark change. */
static void refresh_marks(ra_ui_t *ui)
{
    int key = ui->bm_serial + ui->layout_serial * 4096;
    if(ui->marks_page == 0 && ui->marks_serial == key) return;
    ui->marks_page = 0;
    ui->marks_serial = key;
    int cur = current_chapter(ui);
    int n = row_count(ui), k = 0;
    for(int i = 0; i < ui->bm_count && k < BM_MARKS; i++) {
        int s = ui->bm[i].sentence;
        if(ui->bm[i].chapter != cur || s < 0 || s >= n) continue;
        if(ui->figure_slot && ui->figure_slot[s]) continue;
        int it = sent_first_item(ui, s);
        uint8_t fl = ui->chapter->line_flags[it];
        int pad = (fl & RA_LINE_FIRST) ? item_pad_top((fl & RA_LINE_PARA) != 0, 0) : 0;
        ui_set_pos(ui, ui->bm_mark[k], BM_MARK_X, item_top(ui, it) + pad);
        ui_set_hidden(ui, ui->bm_mark[k], 0);
        k++;
    }
    for(; k < BM_MARKS; k++) ui_set_hidden(ui, ui->bm_mark[k], 1);
}

/* ---- Column hit test (7.3, paragraph flow) ---------------------------------
 * The column is tiled by its items (each line's box runs to the next line's,
 * so a finger between two lines picks the nearer one's box). On a block row
 * the row's sentence; on a line of flowed text the sentence whose glyph run
 * is under the finger: the boundary between two runs is the middle of the
 * space between them, the line's first run reaches to its left edge and
 * its last to the right edge. A finger above the first item picks it; the
 * rows under the chapter's last item (rule 3) do nothing (-2). */
static int hit_piece(const flow_line_t *L, int x)
{
    if(L->np <= 0) return -1;
    if(x < 0) return L->pc[0].s;
    int xr = x - (RA_UI_TEXT_COL_X + L->tx);
    for(int i = 0; i + 1 < L->np; i++)
        if(xr < (L->pc[i].x1 + L->pc[i + 1].x0 + 1) / 2) return L->pc[i].s;
    return L->pc[L->np - 1].s;
}

static int cell_at(const ra_ui_t *ui, int head, int x, int y);

int ra_ui_column_hit_xy(const ra_ui_t *ui, int x, int y)
{
    if(ui == NULL || row_count(ui) <= 0) return -1;
    if(ui->label_count + ui->line_live <= 0) return -1;
    lv_area_t c;
    lv_obj_get_coords(ui->text_area, &c);
    if(y < c.y1 || y > c.y2) return -1;
    int32_t cy = y - c.y1 + ui->scroll;
    int n = item_count(ui);
    if(cy >= item_top(ui, n - 1) + item_box_h(ui, n - 1) + RA_UI_HIT_BAND) return -2;
    int k = item_at(ui, cy);
    if(k >= n) k = n - 1;
    if(item_block(ui, k)) return cell_at(ui, ui->chapter->line_s[k], x, y);
    const flow_line_t *L = line_of_item(ui, k);
    if(L == NULL) return ui->chapter->line_s[k];
    return hit_piece(L, x);
}

/* F5: in a side-by-side table row the band is the row's; the cell is the
 * one whose column holds x (x < 0: the first column), and within that
 * column the line nearest y. */
static int cell_at(const ra_ui_t *ui, int head, int x, int y)
{
    int g = row_grp(ui, head), n = row_count(ui);
    if(g == 0) return head;
    lv_area_t c;
    lv_obj_get_coords(ui->text_area, &c);
    int rx = x < 0 ? 0 : x - c.x1 - RA_UI_TEXT_COL_X;
    int ry = y - c.y1 + ui->scroll;
    int colx = 0, best = head;
    int32_t bestd = INT32_MAX;
    for(int s = head; s < n && row_grp(ui, s) == g; s++) {
        ra_rich_row_t rr;
        ra_rich_row(ui->rich, s, &rr);
        if(rx >= rr.x && rx < rr.x + rr.w) { colx = rr.x; break; }
        if(rx >= rr.x + rr.w) colx = rr.x;          /* right of every column: the last */
    }
    for(int s = head; s < n && row_grp(ui, s) == g; s++) {
        ra_rich_row_t rr;
        ra_rich_row(ui->rich, s, &rr);
        if(rr.x != colx) continue;
        int32_t t = row_top(ui, s), b = t + row_h(ui, s);
        int32_t d = ry < t ? t - ry : ry >= b ? ry - b + 1 : 0;
        if(d < bestd) { bestd = d; best = s; }
    }
    return best;
}

int ra_ui_column_hit(const ra_ui_t *ui, int y)
{
    return ra_ui_column_hit_xy(ui, -1, y);
}

/* ---- Theme / fonts -------------------------------------------------------- */

int ra_ui_apply_theme(ra_ui_t *ui)
{
    if(ui == NULL || ui->root == NULL) return 0;
    const ra_palette_t *to = ra_theme();
    /* The panel keeps its own palette pointer: bring it in step on every
     * call. While it is open the reader's restyle waits (ui->pal stays), so
     * a second switch back (Light, Dark, Light) found ui->pal already equal
     * and returned before the panel: its ground stayed dark under a light
     * header, the title in the header's own colour. */
    int writes = ra_setpanel_apply_theme(ui->setp);
    if(ui->pal == to) return writes;
    /* While the Settings panel is open the reader under it is hidden
     * (rule 4): restyle only the panel now and walk the reader tree when the
     * panel closes (ra_ui_refresh), so a theme tap during narration costs one
     * panel redraw, not a full-tree restyle on top of it. */
    if(ui->settings_open) return writes;
    writes += ra_theme_recolor_tree(ui->root, ui->pal, to);
    if(ui->sheet_grab) lv_obj_set_style_bg_color(ui->sheet_grab, HEX(sheet_grab_color()), 0);
    if(ui->col) lv_obj_invalidate(ui->col);      /* the lines draw with the palette's colours */
    ra_inline_set_ink(ui->inl, to->ink_body);
    lv_obj_t *parent = lv_obj_get_parent(ui->root);
    if(parent != NULL) {
        lv_obj_set_style_bg_color(parent, HEX(to->paper), 0);
        writes++;
    }
    ui->pal = to;
    ui->stat_theme_applies++;
    ui->stat_theme_writes += (uint32_t)writes;
    return writes;
}

int ra_ui_apply_fonts(ra_ui_t *ui)
{
    if(ui == NULL || ui->root == NULL) return 0;
    int to = ra_font_family_get();
    if(ui->fam == to) return 0;
    /* Only the book text and the screen titles follow the family. */
    int writes = ra_font_family_restyle(ui->text_area, ui->fam);
    writes += ra_font_family_restyle(ui->sheet, ui->fam);      /* the drawer's chapter title */
    ui->sh_title_ch = -2;
    ra_setpanel_apply_fonts(ui->setp);
    ui->fam = to;
    ui->menu_full[0] = '\0';
    ui->set.font = to;

    ra_chapter_t *ch = ui->chapter;
    if(ch != NULL && ui->texts != NULL && ui->st.chapter == ch) {
        /* Anchor: the playhead sentence while following (placed again by
         * follow), else the first sentence on screen at the same offset. */
        int follow = ui->st.follow;
        /* The first line in view is kept by its text: the sentence and the
         * byte it starts at map to its line in the new layout. */
        int anchor = -1;
        uint32_t anchor_off = 0;
        int32_t rel = 0;
        if(row_count(ui) > 0) {
            int k = item_at(ui, ui->scroll);
            if(k >= item_count(ui)) k = item_count(ui) - 1;
            anchor = ch->line_s[k];
            anchor_off = ch->line_off[k];
            rel = item_top(ui, k) - ui->scroll;
        }
        motion_stop(ui);
        if(ra_ui_paginate_rich(ch, ui->texts, ui->para_start, ui->figure_slot, ui->inline_map, ui->rich, NULL) == 0) {
            ui->st.follow = (uint8_t)follow;
        }
        col_layout(ui);
        int32_t y = 0;
        int sp = spoken_sentence(ui);
        if(follow && sp >= 0) y = follow_target(ui, sp, 1);
        else if(anchor >= 0 && anchor < row_count(ui)) y = clamp_scroll(ui, item_top(ui, item_of(ui, anchor, anchor_off)) - rel);
        ui->scroll = y + 1;           /* force the move and the bind */
        scroll_set(ui, y < 0 ? 0 : y);
        ui->built_serial = ui->chapter_serial;
    }
    ra_ui_refresh(ui);
    return writes;
}

uint32_t ra_ui_theme_apply_count(const ra_ui_t *ui)
{
    return ui ? ui->stat_theme_applies : 0;
}

/* ---- Contents ------------------------------------------------------------- */

static int current_chapter(const ra_ui_t *ui)
{
    return ui->cbs.current_chapter ? ui->cbs.current_chapter(ui->cbs.ctx) : -1;
}

static int notice_active(const ra_ui_t *ui)
{
    return ui->notice[0] != '\0';
}

static int wrong_audio(const ra_ui_t *ui)
{
    return ui->st.chapter != NULL && ui->st.has_audio && !ui->st.audio_ok;
}

static int32_t chapter_ms(const ra_ui_t *ui, int i)
{
    return ui->cbs.chapter_duration_ms ? ui->cbs.chapter_duration_ms(ui->cbs.ctx, i) : -1;
}

static int32_t chapter_left_ms(const ra_ui_t *ui);
static int chapter_permille(const ra_ui_t *ui);

/* Chapter row i into its slot: number (or now_reading on the current row),
 * title, second line ("18:02", "12:40 left · 22%", check + "18:02"). */
static void bind_chapter_row(ra_ui_t *ui, int i, int cur)
{
    int slot = i % CONTENTS_SLOTS;
    lv_obj_t *row = ui->buttons[RA_UI_BTN_CHAPTER_BASE + slot];
    btn_ctx_t *ctx = &ui->btn_ctx[RA_UI_BTN_CHAPTER_BASE + slot];
    int id = RA_UI_BTN_CHAPTER_BASE + i;
    if(ctx->id != id) {
        ctx->id = id;
        lv_obj_set_y(row, i * CHAPTER_ROW_H);
        const char *t = ui->cbs.chapter_title ? ui->cbs.chapter_title(ui->cbs.ctx, i) : NULL;
        char fit[160];
        ra_w_fit_text(fit, (int)sizeof(fit), (t && t[0]) ? t : "Untitled chapter", FONT_ROW, geo.w - 80, 2);
        lv_label_set_text(ui->crow[slot].title, fit);   /* "…" after the second line */
        /* A one-line title and its second line sit together, centred in
         * the row; a two-line title keeps the second line at y 50. */
        lv_point_t sz;
        lv_text_get_size(&sz, lv_label_get_text(ui->crow[slot].title), FONT_ROW, 0, 0, geo.w - 80, LV_TEXT_FLAG_NONE);
        int rh = lv_font_get_line_height(FONT_ROW), lh = lv_font_get_line_height(FONT_UI);
        int one = sz.y <= rh;
        int ty = one ? (CHAPTER_ROW_H - 1 - rh - 2 - lh) / 2 : 8;
        ui->crow[slot].sub_y = one ? ty + rh + 2 : CROW_SUB_Y;
        lv_obj_set_y(ui->crow[slot].title, ty);
        lv_obj_set_y(ui->crow[slot].num, ty + 2);
        lv_obj_set_y(ui->crow[slot].now, ui->crow[slot].sub_y + 1);
        lv_obj_set_y(ui->crow[slot].check, ui->crow[slot].sub_y + 1);
        char nb[8];
        lv_snprintf(nb, sizeof(nb), "%d", i + 1);
        lv_label_set_text(ui->crow[slot].num, nb);
    }
    int is_cur = i == cur;
    ui_set_bg_opa(ui, row, is_cur ? LV_OPA_COVER : LV_OPA_TRANSP);
    ui_set_hidden(ui, ui->crow[slot].bar, !is_cur);
    ui_set_hidden(ui, ui->crow[slot].now, !is_cur);
    /* The icon agrees with the state: the speaker while narration plays,
     * pause while it is paused (never a speaker beside "Paused"). */
    if(is_cur) ui_set_icon(ui, ui->crow[slot].now, ui->st.playing ? RA_ICON_NOW_READING : RA_ICON_PAUSE, 16);
    ui_set_text_color(ui, ui->crow[slot].title, is_cur ? COL_MARK_INK : COL_INK);

    char sub[40], tb[16];
    int32_t d = chapter_ms(ui, i);
    int done = cur >= 0 && i < cur;
    sub[0] = 0;
    if(is_cur && ui->chapter && ui->st.has_audio && ui->chapter->audio_duration_ms > 0) {
        /* The same clock as the status pill and the drawer. */
        fmt_clock(tb, sizeof(tb), chapter_left_ms(ui));
        lv_snprintf(sub, sizeof(sub), "%s left \xC2\xB7 %d%%", tb, chapter_permille(ui) / 10);
    }
    else if(is_cur && d > 0) {
        int32_t at = ui->st.media_ms;
        int32_t base = 0;
        /* media_ms is the book clock when the host shares one audio file; the
         * host reports per-chapter lengths, so clamp to this chapter. */
        if(ui->chapter) base = (int32_t)ui->chapter->start_ms;
        int32_t in = at - base;
        if(in < 0) in = 0;
        if(in > d) in = d;
        fmt_clock(tb, sizeof(tb), d - in);
        lv_snprintf(sub, sizeof(sub), "%s left \xC2\xB7 %d%%", tb, (int)((int64_t)in * 100 / d));
    }
    else if(d > 0) {
        fmt_clock(sub, sizeof(sub), d);
    }
    else if(is_cur) {
        lv_strlcpy(sub, ui->st.playing ? "Playing" : "Paused", sizeof(sub));
    }
    if(i == ui->loading_ch) lv_strlcpy(sub, "Loading\xE2\x80\xA6", sizeof(sub));
    ui_set_hidden(ui, ui->crow[slot].check, !done);
    ui_set_pos(ui, ui->crow[slot].sub, (done || is_cur) ? 64 : 44, ui->crow[slot].sub_y);
    ui_set_text(ui, ui->crow[slot].sub, sub);
}

static void display_chapters(ra_ui_t *ui, int cur)
{
    int n = ui->chapter_btn_count;
    int slots = n < CONTENTS_SLOTS ? n : CONTENTS_SLOTS;
    int first = ra_list_first(&ui->contents, 0, CHAPTER_ROW_H, n, slots);
    ui->chapter_first = first;
    for(int i = first; i < first + slots; i++) bind_chapter_row(ui, i, cur);
}

static void display_figures(ra_ui_t *ui)
{
    int n = ui->fig_count;
    int top = ui->chapter_btn_count * CHAPTER_ROW_H + BM_HEADER_H;
    int first = ra_list_first(&ui->contents, top, BM_ROW_H, n, CONTENTS_SLOTS);
    if(!n || first == ui->fig_first) return;
    ui->fig_first = first;
    for(int i = first; i < first + CONTENTS_SLOTS && i < n; i++) {
        int slot = RA_UI_BTN_FIGURE_ROW0 + i % CONTENTS_SLOTS;
        int k = ui->fig_index[i];
        btn_ctx_t *ctx = &ui->btn_ctx[slot];
        if(ctx->id == RA_UI_BTN_FIGURE_ROW0 + k) continue;
        lv_obj_t *row = ui->buttons[slot];
        ra_ui_figure_info_t fi = {0};
        if(ui->cbs.figure_info(ui->cbs.ctx, k, &fi) != 0) {
            ctx->id = -1;
            ui_set_hidden(ui, row, 1);
            continue;
        }
        ctx->id = RA_UI_BTN_FIGURE_ROW0 + k;
        ui_set_hidden(ui, row, 0);
        lv_obj_set_y(row, top + i * BM_ROW_H);
        fi.caption[sizeof(fi.caption) - 1] = 0;
        char title[40], fit[96];
        if(fi.number > 0) lv_snprintf(title, sizeof(title), "Figure %d \xC2\xB7 Ch %d", fi.number, fi.chapter + 1);
        else lv_snprintf(title, sizeof(title), "Figure \xC2\xB7 Ch %d", fi.chapter + 1);
        ra_w_fit_text(fit, (int)sizeof(fit), fi.caption, FONT_UI, FIG_ROW_TEXT_W, 1);
        ui_set_text(ui, lv_obj_get_child(row, 0), title);
        ui_set_text(ui, lv_obj_get_child(row, 1), fit);
    }
}

/* Opened from the drawer's Bookmarks row the panel is titled Bookmarks
 * while that section stands at the top; scrolled up to the chapters it is
 * Contents again. */
static void contents_title(ra_ui_t *ui)
{
    int bm = ui->contents_bm && ui->bm_header &&
             lv_obj_get_scroll_y(ui->chapter_list) + BM_HEADER_H >= ui->bm_y;
    ui_set_text(ui, ui->drawer_title, bm ? "Bookmarks" : "Contents");
}

static void chapter_scroll_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    contents_title(ui);
    int first = ra_list_first(&ui->contents, 0, CHAPTER_ROW_H, ui->chapter_btn_count, CONTENTS_SLOTS);
    if(first != ui->chapter_first) display_chapters(ui, current_chapter(ui));
    display_figures(ui);
}

static int bookmark_index(const ra_ui_t *ui, int chapter, int sentence)
{
    for(int i = 0; i < ui->bm_count; i++)
        if(ui->bm[i].chapter == chapter && ui->bm[i].sentence == sentence) return i;
    return -1;
}

/* Figures section after the chapters, above Bookmarks: a 36 px header
 * ("Figures", figure icon) and one 58 px row per figure of the book
 * ("Figure 3 · Ch 2" over a one-line caption, chevron). Hidden when the
 * book has none. As for chapters, retain just one window of widgets.
 * Bookmarks follow the full logical extent, including off-screen rows. */
static void refresh_figure_rows(ra_ui_t *ui)
{
    int n = ui->cbs.figure_count ? ui->cbs.figure_count(ui->cbs.ctx) : 0;
    if(n < 0) n = 0;
    if(n > RA_UI_MAX_FIGURES) n = RA_UI_MAX_FIGURES;
    if(ui->fig_known == n) return;
    ui->fig_known = n;
    int old = ui->fig_count;
    ui->fig_count = 0;
    ui->fig_first = -1;
    for(int k = 0; k < old && k < CONTENTS_SLOTS; k++) {
        lv_obj_t *b = ui->buttons[RA_UI_BTN_FIGURE_ROW0 + k];
        if(b) lv_obj_delete(b);
        ui->buttons[RA_UI_BTN_FIGURE_ROW0 + k] = NULL;
    }
    if(ui->fig_tail) {
        lv_obj_delete(ui->fig_tail);
        ui->fig_tail = NULL;
    }
    if(ui->fig_header) {
        lv_obj_delete(ui->fig_header);
        ui->fig_header = NULL;
    }
    ui->fig_section_h = 0;
    ui->bm_built_serial = -1;              /* Bookmarks follow at the new y */
    if(n == 0 || !ui->cbs.figure_info) return;
    int rows = 0;
    for(int k = 0; k < n; k++) {
        ra_ui_figure_info_t fi = {0};
        if(ui->cbs.figure_info(ui->cbs.ctx, k, &fi) == 0) ui->fig_index[rows++] = (uint8_t)k;
    }
    if(!rows) return;
    int y = ui->chapter_btn_count * CHAPTER_ROW_H;
    int lh = lv_font_get_line_height(FONT_UI);
    ui->fig_header = ra_w_box(ui->chapter_list, 0, y, geo.w, BM_HEADER_H, COL_SURFACE, LV_OPA_COVER);
    ra_w_icon(ui->fig_header, 16, 10, RA_ICON_FIGURE, 16, COL_ACCENT);
    ra_w_label(ui->fig_header, 38, (BM_HEADER_H - lh) / 2, 160, lh, "Figures", FONT_UI, COL_INK_SOFT,
               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    y += BM_HEADER_H;
    if(rows > CONTENTS_SLOTS)
        ui->fig_tail = ra_w_box(ui->chapter_list, 0, y + rows * BM_ROW_H - 1, 1, 1, COL_PAPER, LV_OPA_TRANSP);
    for(int i = 0; i < rows && i < CONTENTS_SLOTS; i++) {
        lv_obj_t *row = ra_w_button(ui->chapter_list, 0, y + i * BM_ROW_H, geo.w, BM_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        lv_obj_set_style_bg_color(row, HEX(COL_PAPER), 0);
        ra_w_pressable(row, COL_ACCENT_FILL);
        bubble(row);
        lv_obj_t *title = ra_w_label(row, 16, 9, FIG_ROW_TEXT_W, 20, "", FONT_ROW, COL_INK, LV_LABEL_LONG_MODE_DOTS,
                                     LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(title, COL_INK, COL_ON_ACCENT);
        lv_obj_t *sub = ra_w_label(row, 16, 31, FIG_ROW_TEXT_W, lh, "", FONT_UI, COL_INK_SOFT,
                                   LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(sub, COL_INK_SOFT, COL_ON_ACCENT);
        lv_obj_t *chev = ra_w_icon(row, geo.w - 24, 21, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
        ra_w_icon_states(chev, COL_INK_SOFT, COL_ON_ACCENT);
        ra_w_rule(row, 16, BM_ROW_H - 1, geo.w - 16);
        wire_button(ui, row, RA_UI_BTN_FIGURE_ROW0 + i);
        ui->btn_ctx[RA_UI_BTN_FIGURE_ROW0 + i].id = -1;
    }
    ui->fig_count = rows;
    ui->fig_section_h = BM_HEADER_H + rows * BM_ROW_H;
    display_figures(ui);
}

void ra_ui_figures_changed(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->fig_known = -1;
    if(ui->drawer_open) ra_ui_refresh(ui);
}

int ra_ui_figure_row_count(const ra_ui_t *ui)
{
    return ui ? ui->fig_count : 0;
}

/* A bookmark row's note chip: the right 88 px of the row (a full-height
 * target of its own), a pill reading "+ Note" until a tag is picked, then
 * the tag on accent. A tap moves to the next tag (ra_ui_on_bookmark_tag). */
static void style_tag_chip(ra_ui_t *ui, int k)
{
    lv_obj_t *pill = ui->brow[k].chip ? lv_obj_get_child(ui->brow[k].chip, 0) : NULL;
    if(pill == NULL) return;
    int tag = ui->bm[k].tag;
    lv_label_set_text(ui->brow[k].chip_label, tag ? ra_ui_tag_name(tag) : "+ Note");
    lv_obj_set_style_bg_color(pill, HEX(tag ? COL_ACCENT_FILL : COL_PAPER), 0);
    lv_obj_set_style_border_width(pill, tag ? 0 : 1, 0);
    ra_w_text_states(ui->brow[k].chip_label, tag ? COL_ON_ACCENT : COL_INK_SOFT, tag ? COL_ON_ACCENT : COL_INK);
}

static void build_tag_chip(ra_ui_t *ui, lv_obj_t *row, int k)
{
    lv_obj_t *chip = ra_w_button(row, geo.w - BM_CHIP_W, 0, BM_CHIP_W, BM_ROW_H - 1);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    ra_w_follow_state(chip);
    int lh = lv_font_get_line_height(FONT_UI);
    lv_obj_t *pill = ra_w_box(chip, 8, (BM_ROW_H - 26) / 2, BM_CHIP_W - 16, 26, COL_PAPER, LV_OPA_COVER);
    lv_obj_set_style_radius(pill, 13, 0);
    lv_obj_set_style_border_color(pill, HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_bg_color(pill, HEX(COL_ACCENT_DOWN), RA_W_STATE_DOWN);
    lv_obj_set_style_bg_color(pill, HEX(COL_ACCENT_DOWN), RA_W_STATE_HELD);
    ui->brow[k].chip = chip;
    ui->brow[k].chip_label = ra_w_label(pill, 0, (26 - lh) / 2 - 1, BM_CHIP_W - 18, lh, "", FONT_UI, COL_INK_SOFT,
                                        LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    style_tag_chip(ui, k);
    /* Not a target of its own (rows stack with no gap, 16.3): the row takes
     * the tap and a tap on its right 88 px sets the note (dispatch). */
    lv_obj_remove_flag(chip, LV_OBJ_FLAG_CLICKABLE);
    ui->buttons[RA_UI_BTN_BOOKMARK_TAG0 + k] = chip;
}

/* A bookmark row's Delete: in the note chip's place (the right 88 px, a
 * full-height target), a warn pill reading "Delete" in paper. Hidden until
 * a swipe left or a hold on the row reveals it (set_bm_prompt); like the
 * chip it is no target of its own: the row takes the tap and dispatches
 * on x. */
static void build_delete(ra_ui_t *ui, lv_obj_t *row, int k)
{
    lv_obj_t *del = ra_w_box(row, geo.w - BM_CHIP_W, 0, BM_CHIP_W, BM_ROW_H - 1, COL_SURFACE, LV_OPA_TRANSP);
    lv_obj_remove_flag(del, LV_OBJ_FLAG_CLICKABLE);
    int lh = lv_font_get_line_height(&ra_font_ui14sb);
    lv_obj_t *pill = ra_w_box(del, 8, (BM_ROW_H - 30) / 2, BM_CHIP_W - 16, 30, COL_WARN, LV_OPA_COVER);
    lv_obj_set_style_radius(pill, 15, 0);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    ra_w_label(pill, 0, (30 - lh) / 2, BM_CHIP_W - 16, lh, RA_UI_BM_DELETE_TEXT, &ra_font_ui14sb, COL_PAPER,
               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(del, LV_OBJ_FLAG_HIDDEN);
    ui->brow[k].del = del;
}

/* The bookmark row under (x, y) (screen), or -1. */
static int bm_row_at(const ra_ui_t *ui, int x, int y)
{
    for(int k = 0; k < ui->bm_built_count; k++) {
        lv_obj_t *r = ui->buttons[RA_UI_BTN_BOOKMARK_ROW0 + k];
        if(r == NULL || lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_area_t a;
        lv_obj_get_coords(r, &a);
        if(x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2) return k;
    }
    return -1;
}

/* Bookmarks section after the chapters: a 36 px header ("Bookmarks") and
 * one 58 px row per bookmark ("Ch 3 · 12:04" + snippet). Rebuilt only when
 * the list changes (a hold, a removal), never per poll. */
static void refresh_bookmark_rows(ra_ui_t *ui)
{
    if(ui->bm_built_serial == ui->bm_serial) return;
    ui->bm_built_serial = ui->bm_serial;
    for(int k = 0; k < ui->bm_built_count; k++) {
        lv_obj_t *b = ui->buttons[RA_UI_BTN_BOOKMARK_ROW0 + k];
        if(b) lv_obj_delete(b);
        ui->buttons[RA_UI_BTN_BOOKMARK_ROW0 + k] = NULL;
    }
    ui->bm_built_count = 0;
    if(ui->bm_header) {
        lv_obj_delete(ui->bm_header);
        ui->bm_header = NULL;
    }
    if(ui->bm_tail) {
        lv_obj_delete(ui->bm_tail);
        ui->bm_tail = NULL;
    }
    if(ui->bm_count <= 0) return;
    int y = ui->chapter_btn_count * CHAPTER_ROW_H + ui->fig_section_h;
    int lh = lv_font_get_line_height(FONT_UI);
    ui->bm_y = y;
    ui->bm_header = ra_w_box(ui->chapter_list, 0, y, geo.w, BM_HEADER_H, COL_SURFACE, LV_OPA_COVER);
    /* A short list could not scroll the section to the top. */
    if(ui->contents_bm && BM_HEADER_H + ui->bm_count * BM_ROW_H < geo.h - LIST_Y)
        ui->bm_tail = ra_w_box(ui->chapter_list, 0, y + geo.h - LIST_Y - 1, 1, 1, COL_PAPER, LV_OPA_TRANSP);
    ra_w_icon(ui->bm_header, 16, 10, RA_ICON_BOOKMARK, 16, COL_ACCENT);
    ra_w_label(ui->bm_header, 38, (BM_HEADER_H - lh) / 2, 160, lh, "Bookmarks", FONT_UI, COL_INK_SOFT,
               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    y += BM_HEADER_H;
    for(int k = 0; k < ui->bm_count; k++) {
        const ra_ui_bookmark_t *bm = &ui->bm[k];
        lv_obj_t *row = ra_w_button(ui->chapter_list, 0, y + k * BM_ROW_H, geo.w, BM_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        lv_obj_set_style_bg_color(row, HEX(COL_SURFACE), 0);
        ra_w_pressable(row, COL_ACCENT_FILL);
        bubble(row);
        char t[32], tb[16];
        fmt_clock(tb, sizeof(tb), bm->ms);
        lv_snprintf(t, sizeof(t), "Ch %d \xC2\xB7 %s", bm->chapter + 1, tb);
        ui->brow[k].title = ra_w_label(row, 16, 9, BM_TEXT_W, 20, t, FONT_ROW, COL_INK, LV_LABEL_LONG_MODE_DOTS,
                                       LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(ui->brow[k].title, COL_INK, COL_ON_ACCENT);
        char fit[96];
        ra_w_fit_text(fit, (int)sizeof(fit), bm->snippet, FONT_UI, BM_TEXT_W, 1);
        ui->brow[k].sub = ra_w_label(row, 16, 31, BM_TEXT_W, lh, fit, FONT_UI, COL_INK_SOFT,
                                     LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(ui->brow[k].sub, COL_INK_SOFT, COL_ON_ACCENT);
        ui->brow[k].chev = NULL;   /* the note chip takes the chevron's place */
        build_tag_chip(ui, row, k);
        build_delete(ui, row, k);
        ra_w_rule(row, 16, BM_ROW_H - 1, geo.w - 16);
        wire_button(ui, row, RA_UI_BTN_BOOKMARK_ROW0 + k);
        ui->bm_built_count++;
    }
}

/* Delete revealed on bookmark row k (a swipe left or a hold), in the note
 * chip's place; -1 hides it. A tap on Delete removes the bookmark, a tap
 * anywhere else or RA_UI_BM_REVEAL_MS keeps it. */
static void set_bm_prompt(ra_ui_t *ui, int k)
{
    if(ui->bm_prompt == k) {
        if(k >= 0 && ui->bm_prompt_timer) lv_timer_reset(ui->bm_prompt_timer);
        return;
    }
    if(ui->bm_prompt >= 0 && ui->bm_prompt < ui->bm_built_count) {
        int p = ui->bm_prompt;
        if(ui->brow[p].del) lv_obj_add_flag(ui->brow[p].del, LV_OBJ_FLAG_HIDDEN);
        if(ui->brow[p].chev) lv_obj_remove_flag(ui->brow[p].chev, LV_OBJ_FLAG_HIDDEN);
        if(ui->brow[p].chip) lv_obj_remove_flag(ui->brow[p].chip, LV_OBJ_FLAG_HIDDEN);
    }
    ui->bm_prompt = k;
    if(k >= 0 && k < ui->bm_built_count) {
        if(ui->brow[k].chev) lv_obj_add_flag(ui->brow[k].chev, LV_OBJ_FLAG_HIDDEN);
        if(ui->brow[k].chip) lv_obj_add_flag(ui->brow[k].chip, LV_OBJ_FLAG_HIDDEN);
        if(ui->brow[k].del) lv_obj_remove_flag(ui->brow[k].del, LV_OBJ_FLAG_HIDDEN);
        ui_status(ui, "bookmark: delete revealed");
        if(ui->bm_prompt_timer) {
            lv_timer_reset(ui->bm_prompt_timer);
            lv_timer_resume(ui->bm_prompt_timer);
        }
    }
    else if(ui->bm_prompt_timer) {
        lv_timer_pause(ui->bm_prompt_timer);
    }
}

static void bm_prompt_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    lv_timer_pause(t);
    if(ui) set_bm_prompt(ui, -1);
}

/* ---- Status strip (7.5) ---------------------------------------------------- */

static int book_end(const ra_ui_t *ui)
{
    int cur = current_chapter(ui);
    int total = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : 0;
    return ui->st.chapter_ended && (total <= 0 || cur >= total - 1);
}

/* The sentence narration is in, or the last one it was in (a gap or an
 * unmatched cue keeps it, so the browsing cue never flickers); a tapped
 * sentence the backend has not reported yet stands in for it. -1 none. */
static int spoken_sentence(const ra_ui_t *cui)
{
    ra_ui_t *ui = (ra_ui_t *)cui;     /* updates the last-spoken cache only */
    if(!ui->st.audio_ok || ui->chapter == NULL) return -1;
    if(ui->seek_target >= 0 && ui->seek_target < ui->chapter->sentence_count) return ui->seek_target;
    int s = (int)ui->st.active_sentence;
    if(s >= 0) {
        ui->last_spoken = s;
        ui->last_spoken_ch = ui->chapter;
    }
    else if(ui->last_spoken_ch == ui->chapter && ui->last_spoken >= 0) {
        s = ui->last_spoken;          /* a gap between cues: same sentence */
    }
    return s;
}

static int at_column_end(const ra_ui_t *ui)
{
    return ui->scroll >= ui->scroll_max - RA_UI_SENT_GAP;
}

/* The strip state without (skip_notice) or with the notice. */
static int strip_state_of(const ra_ui_t *ui, int skip_notice)
{
    if(wrong_audio(ui) || !ui->st.has_audio || ui->err1[0]) return RA_UI_STRIP_ERROR;
    if(!skip_notice && notice_active(ui)) return RA_UI_STRIP_NOTICE;
    /* Follow paused by scrolling away outranks "Back to where I was": then
     * strip B's job is to glide back to the spoken sentence. */
    if(!ui->st.follow && spoken_sentence(ui) >= 0) return RA_UI_STRIP_BROWSING;
    if(ui->back_active) return RA_UI_STRIP_BACK_TO;
    if(ui->resumed) return RA_UI_STRIP_RESUMED;
    /* "The end" only over the chapter's end: a reader looking at earlier
     * text sees the plain status instead of a contradiction. */
    if(book_end(ui) && at_column_end(ui)) return RA_UI_STRIP_BOOK_END;
    return RA_UI_STRIP_FOLLOWING;
}

/* Icon and its colour for a notice, picked from the message. */
static void notice_icon(const char *msg, int *icon, uint32_t *color)
{
    *icon = RA_ICON_CHECK;
    *color = COL_ACCENT;
    if(str_has(msg, "doesn't match")) { *icon = RA_ICON_WARNING; *color = COL_WARN; }   /* as the error */
    else if(str_has(msg, "ookmark")) *icon = RA_ICON_BOOKMARK;
    else if(str_has(msg, "Sleep")) *icon = RA_ICON_SLEEP_TIMER;
    else if(str_has(msg, "Not narrated")) { *icon = RA_ICON_AUDIO_OFF; *color = COL_INK_SOFT; }
    else if(str_has(msg, "Audio") || str_has(msg, "Seek")) { *icon = RA_ICON_AUDIO_OFF; *color = COL_WARN; }
    else if(str_has(msg, "Wrong") || str_has(msg, "Could not") || str_has(msg, "memory")) {
        *icon = RA_ICON_WARNING;
        *color = COL_WARN;
    }
}

/* ---- Rev 4 rendering of the strip states -----------------------------------
 * The strip state machine (RA_UI_STRIP_*) is unchanged; what it shows moved:
 *   following / book end -> the state bar dot (accent playing, ink_soft
 *                           paused) and the drawer's Play/Pause row;
 *   browsing             -> the now_reading glyph at the bar's head (a tap on
 *                           the bar glides back to the voice);
 *   error                -> the band (4000 ms, a tap or a scroll start), then
 *                           the warn dot and "No sound" in the drawer;
 *   notice, Back to, Resumed, The end -> the L4 pill (Back to and Resumed
 *                           are targets, as strip B was).
 * Every write is change-only; the bar is invalidated only when its head
 * pixel or its dot changes. */

static int32_t book_ms_total(const ra_ui_t *ui, int cur, int32_t *before)
{
    int n = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : 0;
    int32_t total = 0, b = 0;
    for(int i = 0; i < n; i++) {
        int32_t d = chapter_ms(ui, i);
        if(d < 0) return -1;
        if(i < cur) b += d;
        total += d;
    }
    if(before) *before = b;
    return total;
}

/* Where the chapter's narration ends in its audio file: its end_ms when the
 * package gives one (chapters can share one file), else the file's end. */
static int32_t chapter_end_ms(const ra_chapter_t *ch)
{
    if(ch == NULL) return 0;
    if(ch->end_ms > ch->start_ms && (ch->audio_duration_ms == 0 || ch->end_ms <= ch->audio_duration_ms))
        return (int32_t)ch->end_ms;
    return (int32_t)ch->audio_duration_ms;
}

/* Narration left in the chapter at media_ms (never below 0). */
static int32_t chapter_left_ms(const ra_ui_t *ui)
{
    int32_t left = ui->chapter ? chapter_end_ms(ui->chapter) - ui->st.media_ms : 0;
    return left < 0 ? 0 : left;
}

/* Chapter progress 0..1000 (narration when there is audio, else the view). */
static int chapter_permille(const ra_ui_t *ui)
{
    ra_chapter_t *ch = ui->chapter;
    if(ch == NULL) return 0;
    if(ui->st.has_audio && ch->audio_duration_ms > 0) {
        int32_t at = ui->st.media_ms - (int32_t)ch->start_ms;
        int32_t len = chapter_end_ms(ch) - (int32_t)ch->start_ms;
        if(len <= 0) len = (int32_t)ch->audio_duration_ms, at = ui->st.media_ms;
        if(at < 0) at = 0;
        if(at > len) at = len;
        return (int)((int64_t)at * 1000 / len);
    }
    if(ui->cbs.speak && ch->sentence_count > 0) {
        /* The voice is sentence-indexed: progress is the spoken sentence. */
        int sp = spoken_sentence(ui);
        if(sp >= 0) return (int)((int64_t)sp * 1000 / ch->sentence_count);
    }
    return scroll_percent(ui) * 10;
}

static void render_sheet(ra_ui_t *ui, int state)
{
    if(ui->sheet == NULL || !ui->sheet_open) return;
    ra_chapter_t *ch = ui->chapter;
    int cur = current_chapter(ui);
    int total = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : 0;
    char buf[64];
    if(cur >= 0 && total > 0) lv_snprintf(buf, sizeof(buf), "Chapter %d of %d", cur + 1, total);
    else buf[0] = 0;
    ui_set_text(ui, ui->sh_over, buf);
    if(ui->sh_title_ch != cur + 1000 * ui->fam) {
        ui->sh_title_ch = cur + 1000 * ui->fam;
        const char *t = (cur >= 0 && ui->cbs.chapter_title) ? ui->cbs.chapter_title(ui->cbs.ctx, cur) : NULL;
        char fit[160];
        if(lv_obj_get_style_text_font(ui->sh_title, LV_PART_MAIN) != ra_font_head) {
            lv_obj_set_style_text_font(ui->sh_title, ra_font_head, 0);
            lv_obj_set_style_text_line_space(ui->sh_title, 24 - lv_font_get_line_height(ra_font_head), 0);
        }
        ra_w_fit_text(fit, (int)sizeof(fit), t ? t : ui->book_title, ra_font_head, LAY->sheet_info.w - 40,
                      LAY->sheet_title_lines);
        ui_set_text(ui, ui->sh_title, fit);
        /* The progress block sits under the title as wrapped (two lines are
         * always kept free, so most titles leave it where it is). */
        if(!LAY->sheet_tiles) {
        lv_point_t sz;
        lv_text_get_size(&sz, fit, ra_font_head, 0, 0, LAY->sheet_info.w - 40, LV_TEXT_FLAG_NONE);
        int lines = sz.y / lv_font_get_line_height(ra_font_head);
        int dy = LAY->sheet_info.y + (lines > 2 ? (lines - 2) * 24 : 0);
        int under = lv_obj_get_style_x(ui->sh_left, LV_PART_MAIN) == lv_obj_get_style_x(ui->sh_pct, LV_PART_MAIN);
        ui_set_pos(ui, ui->sh_track, lv_obj_get_style_x(ui->sh_track, LV_PART_MAIN), dy + 106);
        ui_set_pos(ui, ui->sh_pct, lv_obj_get_style_x(ui->sh_pct, LV_PART_MAIN), dy + 114);
        ui_set_pos(ui, ui->sh_left, lv_obj_get_style_x(ui->sh_left, LV_PART_MAIN),
                   dy + 114 + (under ? lv_font_get_line_height(FONT_UI) + 2 : 0));
        }
    }
    /* % of the book and the time left in it (chapter lengths from the host;
     * without them the chapter). */
    int pm = chapter_permille(ui);
    int32_t before = 0, all = cur >= 0 ? book_ms_total(ui, cur, &before) : -1;
    int32_t chl = ch ? chapter_end_ms(ch) - (int32_t)ch->start_ms : 0;
    int32_t left;
    int book_pm;
    if(all > 0 && chl > 0) {
        int32_t at = before + (int32_t)((int64_t)chl * pm / 1000);
        book_pm = (int)((int64_t)at * 1000 / all);
        left = all - at;
        char c[16];
        fmt_clock(c, sizeof(c), left);
        lv_snprintf(buf, sizeof(buf), "%d%% of book", book_pm / 10);
        ui_set_text(ui, ui->sh_pct, buf);
        lv_snprintf(buf, sizeof(buf), "%s left", c);
        ui_set_text(ui, ui->sh_left, buf);
    }
    else {
        book_pm = pm;
        lv_snprintf(buf, sizeof(buf), "%d%% of chapter", pm / 10);
        ui_set_text(ui, ui->sh_pct, buf);
        ui_set_text(ui, ui->sh_left, "");
    }
    int fw = (LAY->sheet_info.w - 40) * book_pm / 1000;
    if(lv_obj_get_style_width(ui->sh_fill, LV_PART_MAIN) != fw) {
        lv_obj_set_width(ui->sh_fill, fw);
        ui->stat_lv_sets++;
    }
    if(ui->bm_count > 0) lv_snprintf(buf, sizeof(buf), "%d", ui->bm_count);
    else buf[0] = 0;
    ui_set_text(ui, ui->sh_bm_count, buf);

    (void)state;    /* play/pause is the physical key: no row (render_chrome keeps a_icon_id) */
}

static void band_hide(ra_ui_t *ui)
{
    ui->band_on = 0;
    if(ui->band_timer) lv_timer_pause(ui->band_timer);
    ui_set_hidden(ui, ui->band, 1);
}

/* ---- The status pill leaves (ra_layout.h pill_hide_ms) ----------------------
 * The pill and its paper take 60 rows. While the reader is at the spoken
 * line, playing or paused, they go to the text after 3 s; a touch, play or
 * pause, an error, a notice or a panel gives them back. The column never moves: only
 * the clip, the fade and the veil do, and the veil ends the text on a whole
 * line, so lines appear or go below the ones being read. The same holds
 * when it returns: follow waits (follow_hold) for the next sentence. */
static void pill_set_away(ra_ui_t *ui, int away)
{
    if(ui->pill_away == away) return;
    if(!away) {
        int s = spoken_sentence(ui);
        if(s >= 0 && ui->follow_hold < 0) {
            ui->follow_hold = s;
            ui->pill_hold = 1;
        }
    }
    else if(ui->pill_hold) {
        ui->follow_hold = -1;
        ui->pill_hold = 0;
    }
    ui->pill_away = away;
    lv_obj_set_height(ui->text_clip, text_bottom(ui) - RA_UI_TEXT_COL_Y);
    overlays_place(ui);
    veil_sync(ui);
    ui_set_hidden(ui, ui->pill, away || ui_panel(ui) || ui->sheet_open);
}

static void pill_wait(ra_ui_t *ui, int on)
{
    ui->pill_wait = on && ui->pill_timer;
    if(ui->pill_timer == NULL) return;
    if(!on) { lv_timer_pause(ui->pill_timer); return; }
    lv_timer_set_period(ui->pill_timer, (uint32_t)LAY->pill_hide_ms);
    lv_timer_reset(ui->pill_timer);
    lv_timer_resume(ui->pill_timer);
}

static int pill_may_hide(const ra_ui_t *ui, int state)
{
    return LAY->pill_hide_ms > 0 && (state == RA_UI_STRIP_FOLLOWING || state == RA_UI_STRIP_ERROR) && ui->st.follow && !ui->band_on && !ui->hints && !ui->sheet_open && !ui_panel(ui);
}

/* Every refresh: start the wait when it may go, bring it back when not. */
static void pill_sync(ra_ui_t *ui, int state)
{
    int may = pill_may_hide(ui, state);
    int say = (ui->st.playing ? 1 : 0) | (ui->st.audio_ok ? 2 : 0) | (state == RA_UI_STRIP_ERROR ? 4 : 0);
    if(ui->pill_play != say) {   /* play, pause or an error: say so, then go again */
        ui->pill_play = say;
        pill_set_away(ui, 0);
        if(may) pill_wait(ui, 1);
    }
    if(!may) {
        if(ui->pill_wait) pill_wait(ui, 0);
        pill_set_away(ui, 0);
    }
    else if(state == RA_UI_STRIP_ERROR && ui->band_on) pill_set_away(ui, 0);
    else if(!ui->pill_away && !ui->pill_wait) pill_wait(ui, 1);
}

/* A touch (or a host): show it now, and wait again from here. */
void ra_ui_show_pill(ra_ui_t *ui)
{
    if(ui == NULL || LAY->pill_hide_ms <= 0) return;
    pill_set_away(ui, 0);
    if(pill_may_hide(ui, ui->strip_state)) pill_wait(ui, 1);
}

int ra_ui_pill_away(const ra_ui_t *ui) { return ui ? ui->pill_away : 0; }

static void pill_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL || !pill_may_hide(ui, ui->strip_state)) {
        if(ui) pill_wait(ui, 0);
        return;
    }
    if(ui->sw.down) { lv_timer_reset(t); return; }
    /* Never under a glide, a fling or a slide: just after it. */
    if(ui->ep.on || ui->mo.mode != MO_NONE || ra_trans_active()) {
        lv_timer_set_period(t, 100);
        return;
    }
    pill_wait(ui, 0);
    pill_set_away(ui, 1);
}

static void render_chrome(ra_ui_t *ui, int state, int icon, const char *t1, const char *t2, const char *time)
{
    (void)time;
    int panel = ui_panel(ui);
    /* State bar: head and dot. */
    int pm = chapter_permille(ui);
    int head = BAR_X0 + 3 + (BAR_W - 6) * pm / 1000;
    int dot = state == RA_UI_STRIP_ERROR ? BAR_DOT_WARN
            : ui->strip_follow ? BAR_DOT_BROWSE
            : (ui->st.playing && ui->st.audio_ok) ? BAR_DOT_PLAY : BAR_DOT_PAUSE;
    if(head != ui->bar_head || dot != ui->bar_dot) {
        ui->bar_head = head;
        ui->bar_dot = dot;
    }
    {
        /* The status pill: % of the chapter and the time left in it. */
        ra_pill_state_t ps;
        char pct[8], left[24];
        ra_chapter_t *ch = ui->chapter;
        char c[16];
        fmt_clock(c, sizeof(c), chapter_left_ms(ui));
        lv_snprintf(pct, sizeof(pct), "%d%%", pm / 10);
        lv_snprintf(left, sizeof(left), "%s left", c);
        ps.kind = dot == BAR_DOT_BROWSE ? RA_PILL_BROWSING
                : (dot == BAR_DOT_WARN || !ui->st.has_audio) ? RA_PILL_NO_AUDIO
                : dot == BAR_DOT_PLAY ? RA_PILL_PLAYING : RA_PILL_PAUSED;
        ps.pct = pct;
        ps.left = ui->st.has_audio && ch && ch->audio_duration_ms > 0 ? left : "";
        ui->stat_lv_sets += (uint32_t)ra_comp_pill_set(ui->pill, &ps);
        pill_sync(ui, state);
        ui_set_hidden(ui, ui->pill, panel || ui->sheet_open || ui->pill_away);
        ui->pill_kind = ps.kind;
    }
    /* The pill says "Back" while browsing; nothing else at the bottom edge
     * (feedback 4: the old bar's glyph is gone). */
    ui_set_hidden(ui, ui->bar_glyph, 1);
    ui->b_icon_id = dot == BAR_DOT_BROWSE ? RA_ICON_NOW_READING : icon;
    {
        int a_ok = ui->st.audio_ok && !ui->err1[0] && !book_end(ui);
        ui->a_icon_id = state == RA_UI_STRIP_ERROR ? RA_ICON_AUDIO_OFF
                      : (ui->st.playing && a_ok) ? RA_ICON_PAUSE : RA_ICON_PLAY;
    }

    /* Band: once per error, 4000 ms, until a tap or a scroll start. */
    if(state == RA_UI_STRIP_ERROR) {
        char key[64];
        lv_snprintf(key, sizeof(key), "%s|%s", t1, t2 ? t2 : "");
        if(lv_strcmp(key, ui->band_for) != 0) {
            lv_strlcpy(ui->band_for, key, sizeof(ui->band_for));
            ui->band_on = 1;
            if(ui->band_timer) {
                lv_timer_reset(ui->band_timer);
                lv_timer_resume(ui->band_timer);
            }
        }
        ui_set_icon(ui, ui->band_icon, icon >= 0 ? icon : RA_ICON_WARNING, 20);
        ui_set_img_color(ui, ui->band_icon, icon == RA_ICON_AUDIO_OFF ? COL_INK_SOFT : COL_WARN);
        ui_set_text(ui, ui->band_l1, t1);
        ui_set_text(ui, ui->band_l2, t2 ? t2 : "");
    }
    else if(ui->band_for[0]) {
        ui->band_for[0] = 0;
        band_hide(ui);
    }
    ui_set_hidden(ui, ui->band, !ui->band_on || panel || ui->sheet_open);

    /* Pill: notices and the one-shot states. */
    const char *pill = NULL;
    int act = 0;
    switch(state) {
        case RA_UI_STRIP_NOTICE: pill = ui->notice; break;
        case RA_UI_STRIP_BACK_TO: pill = "Back to where I was"; act = 1; break;
        case RA_UI_STRIP_RESUMED: pill = t1; act = 1; break;
        case RA_UI_STRIP_BOOK_END: pill = "The end"; break;
        default: break;
    }
    int show = pill && pill[0] && !panel && !ui->sheet_open && !ui->band_on;
    /* After a bookmark removal the notice carries Undo (a target). */
    int undo = show && state == RA_UI_STRIP_NOTICE && ui->undo_on;
    if(undo) act = 1;
    if(show) {
        /* Text first, then the pill around it: the label is sized and set
         * before the pill shows, so no frame has an empty pill. */
        int tw = ra_w_text_w(pill, FONT_UI);
        int uw = undo ? ra_w_text_w(RA_UI_UNDO_TEXT, &ra_font_ui14sb) : 0;
        int gap = undo ? 16 : 0;
        int w = tw + gap + uw + 32;
        /* F13: in landscape centred on the text page, 8 px above its bottom. */
        int pw = geo.w;
        if(w > pw - 24) w = pw - 24;
        int lw = w - 32 - gap - uw;
        if(lv_obj_get_style_width(ui->toast_label, LV_PART_MAIN) != lw) {
            lv_obj_set_width(ui->toast_label, lw);
            ui->stat_lv_sets++;
        }
        ui_set_text(ui, ui->toast_label, pill);
        ui_set_text_color(ui, ui->toast_label, act && !undo ? COL_ACCENT : COL_INK);
        if(undo) {
            ui_set_pos(ui, ui->toast_undo, 16 + lw + gap, lv_obj_get_style_y(ui->toast_undo, LV_PART_MAIN));
            ui_set_text_color(ui, ui->toast_undo, COL_ACCENT);
        }
        ui_set_hidden(ui, ui->toast_undo, !undo);
        ui_set_rect(ui, ui->toast, geo.land ? pw - w - RA_COMP_FLOAT_RIGHT : (pw - w) / 2, PILL_Y, w, 32);
    }
    ui->toast_act = show && act;
    ui_set_clickable(ui, ui->toast, ui->toast_act);
    ui_set_hidden(ui, ui->toast, !show);
    veil_sync(ui);                  /* the pill's field: no text cut under it */
    render_sheet(ui, state);
}

static void refresh_strip(ra_ui_t *ui)
{
    ra_chapter_t *ch = ui->chapter;
    int state = strip_state_of(ui, 0);
    int under = strip_state_of(ui, 1);
    ui->strip_state = state;
    ui->strip_under = under;
    ui->strip_follow = (under == RA_UI_STRIP_BROWSING);

    const char *t1 = "", *t2 = NULL;
    char b1[48], tbuf[24];
    int icon = -1;
    uint32_t icon_col = COL_ACCENT, t1_col = COL_INK;
    int accent = 0, clickable = 1, show_time = 0, chev = -1;
    tbuf[0] = 0;
    switch(state) {
        case RA_UI_STRIP_ERROR:
            clickable = 0;
            /* Line 1 says what is wrong, line 2 what still works. */
            if(wrong_audio(ui)) {
                icon = RA_ICON_WARNING; t1 = RA_UI_ERR_WRONG_AUDIO; t2 = RA_UI_ERR_TEXT_ONLY;
            }
            else if(!ui->st.has_audio) {
                icon = RA_ICON_AUDIO_OFF; t1 = RA_UI_ERR_NO_AUDIO; t2 = RA_UI_ERR_TEXT_ONLY;
            }
            else {
                icon = RA_ICON_WARNING; t1 = ui->err1; t2 = ui->err2[0] ? ui->err2 : NULL;
            }
            icon_col = COL_WARN;
            t1_col = COL_WARN;
            break;
        case RA_UI_STRIP_NOTICE:
            notice_icon(ui->notice, &icon, &icon_col);
            t1 = ui->notice;
            clickable = under != RA_UI_STRIP_ERROR && under != RA_UI_STRIP_BOOK_END;
            break;
        case RA_UI_STRIP_BACK_TO:
            accent = 1; icon = RA_ICON_RETURN; t1 = "Back to where I was";
            break;
        case RA_UI_STRIP_BROWSING: {
            accent = 1; icon = RA_ICON_NOW_READING;
            int sp = spoken_sentence(ui);
            lv_snprintf(b1, sizeof(b1), "Now reading");
            t1 = b1;
            /* The column scrolls vertically, so the chevron points where
             * the spoken sentence is: down below the view, up above it. */
            int up = sp >= 0 && sp < row_count(ui) &&
                     row_top(ui, sp) + row_h(ui, sp) / 2 < ui->scroll + VIEW_H / 2;
            chev = up ? RA_ICON_CHEVRON_UP : RA_ICON_CHEVRON_DOWN;
            break;
        }
        case RA_UI_STRIP_RESUMED: {
            icon = RA_ICON_NOW_READING;
            fmt_clock(tbuf, sizeof(tbuf), ui->st.media_ms);
            lv_snprintf(b1, sizeof(b1), "Resumed \xC2\xB7 %s", tbuf);
            tbuf[0] = 0;
            t1 = b1;
            break;
        }
        case RA_UI_STRIP_BOOK_END:
            t1 = "The end";
            clickable = 0;
            break;
        default: {
            if (ui->cbs.speak) {
                t1 = ui->preparing_speech ? "Preparing voice" :
                     ui->st.playing ? "Reading aloud" : "Read aloud";
                break;
            }
            t1 = ui->st.playing ? "Playing" : "Paused";
            int32_t left = ch ? chapter_left_ms(ui) : 0;
            char c[16];
            fmt_clock(c, sizeof(c), left);
            lv_snprintf(tbuf, sizeof(tbuf), "%s left", c);
            show_time = 1;
            break;
        }
    }

    (void)icon_col; (void)t1_col; (void)accent; (void)clickable; (void)chev;
    render_chrome(ui, state, icon, t1, t2, show_time ? tbuf : "");
    /* Text for hosts and tests: words, second line and time joined. */
    lv_snprintf(ui->strip_buf, sizeof(ui->strip_buf), "%s%s%s%s%s", t1, t2 ? " " : "", t2 ? t2 : "",
                show_time ? " " : "", show_time ? tbuf : "");

}

/* One form of the top bar Contents label (0 "Ch 2 · 40%", 1 "2 · 40%",
 * 2 "40%"), with the percent given as text. */
static void menu_form_text(char *buf, size_t cap, int form, int cur, const char *pct)
{
    if(form == 0) lv_snprintf(buf, cap, "Ch %d \xC2\xB7 %s%%", cur + 1, pct);
    else if(form == 1) lv_snprintf(buf, cap, "%d \xC2\xB7 %s%%", cur + 1, pct);
    else lv_snprintf(buf, cap, "%s%%", pct);
}

/* How far down the chapter column the view is (0 top, 100 end). */
static int scroll_percent(const ra_ui_t *ui)
{
    if(ui->scroll_max <= 0) return 100;
    int32_t s = clamp_scroll(ui, ui->scroll);
    return (int)(((int64_t)s * 100 + ui->scroll_max / 2) / ui->scroll_max);
}

/* Top bar Contents label (F12): chapter and how far the view is through it.
 * The form is picked once per chapter for the widest percent ("100%"), so
 * scrolling never changes the form; the text only changes when the whole
 * percent does. */
static void refresh_menu(ra_ui_t *ui)
{
    if(ui->chapter == NULL) return;
    char buf[32];
    int cur = current_chapter(ui);
    int total = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : ui->chapter_btn_count;
    if(cur >= 0 && total <= 0) cur = -1;
    int key = (cur + 1) * 4 + ui->fam;
    if(key != ui->menu_key) {
        ui->menu_key = key;
        int form = cur >= 0 ? 0 : 2;
        for(; form < 2; form++) {
            menu_form_text(buf, sizeof(buf), form, cur, "100");
            if(ra_w_text_w(buf, FONT_UI) <= MENU_TEXT_W) break;
        }
        ui->menu_form = form;
    }
    char pct[8];
    lv_snprintf(pct, sizeof(pct), "%d", scroll_percent(ui));
    menu_form_text(buf, sizeof(buf), ui->menu_form, cur, pct);
    lv_strlcpy(ui->menu_text, buf, sizeof(ui->menu_text));
    ui_set_text(ui, ui->menu_label, ui->menu_text);
}

/* Reader nodes are hidden under a full-screen panel (rule 4: no hits, no
 * redraws beneath it). */
static void reader_hidden(ra_ui_t *ui, int hidden)
{
    ui_set_hidden(ui, ui->chrome_bottom, hidden);
    lv_obj_t *nodes[2] = { ui->text_area, NULL };
    for(int i = 0; nodes[i]; i++) ui_set_hidden(ui, nodes[i], hidden);
    if(hidden) {
        ui_set_hidden(ui, ui->sbar, 1);
        ui_set_hidden(ui, ui->band, 1);
        ui_set_hidden(ui, ui->toast, 1);
    }
}

void ra_ui_refresh(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->stat_refreshes++;
    if(ui->pal != ra_theme()) ra_ui_apply_theme(ui);
    if(ui->fam != ra_font_family_get()) ra_ui_apply_fonts(ui);

    if(ui->settings_open) ui->stat_lv_sets += (uint32_t)ra_setpanel_sync(ui->setp, &ui->set);
    int panel = ui_panel(ui);
    reader_hidden(ui, panel);

    ra_chapter_t *ch = ui->chapter;
    if(ch == NULL || ui->st.chapter == NULL) {
        ui->status_text[0] = 0;
        ui_set_text(ui, ui->b_text, "");
        ui_set_text(ui, ui->menu_label, "Contents");
        return;
    }

    if(ui->st.playing && lv_strcmp(ui->notice, SLEEP_NOTICE) == 0) {
        ui->notice[0] = '\0';
        if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    }
    if(ui->built_serial != ui->chapter_serial) {
        /* A new chapter (or none bound yet): lay the column out and put the
         * view where reading is (the spoken sentence while following, else
         * the page the state opened on), without motion. */
        ui->built_serial = ui->chapter_serial;
        motion_stop(ui);
        col_layout(ui);
        int32_t y = 0;
        int sp = spoken_sentence(ui);
        if(ui->st.follow && sp >= 0) y = follow_target(ui, sp, 1);
        else if(row_count(ui) > 0) {
            int s = ra_chapter_first_sentence_on_page(ch, ui->st.page);
            if(!ui->st.follow && sp >= 0 && ra_chapter_page_for_sentence(ch, sp) == ui->st.page) s = sp;
            if(s >= 0) y = clamp_scroll(ui, row_top(ui, s) - (s == sp ? RA_UI_FOLLOW_TOP : RA_UI_COL_PAD_V));
        }
        ui->scroll = (y < 0 ? 0 : y) + 1;
        scroll_set(ui, y < 0 ? 0 : y);
    }
    else {
        /* Nothing under a finger and nothing moving: a scroll that paused
         * follow before the spoken sentence existed (the lead-in) or near
         * where follow keeps it rejoins now. */
        if(!(ui->sw.down && ui->sw.in_col)) follow_rejoin(ui);
        follow_check(ui, 0);
    }
    if(!panel) {
        apply_highlight(ui);
        refresh_marks(ui);
        sbar_sync(ui);
    }
    veil_sync(ui);

    /* Status string (host/selftest API). */
    const char *status;
    if(wrong_audio(ui)) status = "Wrong audio";
    else if(notice_active(ui)) status = ui->notice;
    else if(ui->st.chapter_ended && ui->st.follow) status = "End of chapter";
    else if(ui->st.follow) status = ui->st.playing ? "Narrating" : "Paused";
    else if(!ui->st.has_audio) status = "Reader only";
    else status = "Browsing";
    lv_strlcpy(ui->status_text, status, sizeof(ui->status_text));

    refresh_strip(ui);
    refresh_menu(ui);

    if(ui->drawer_open) {
        int cur = current_chapter(ui);
        if(cur != ui->scrolled_cur) {
            ui->scrolled_cur = cur;
            int busy = ra_list_busy(&ui->contents);
            for(int i = 0; !busy && i < CONTENTS_SLOTS && i < ui->chapter_btn_count; ++i)
                busy = lv_obj_has_state(ui->buttons[RA_UI_BTN_CHAPTER_BASE + i], LV_STATE_PRESSED);
            if(!busy && cur >= 0 && cur < ui->chapter_btn_count) {
                lv_obj_update_layout(ui->chapter_list);
                int y = lv_obj_get_scroll_y(ui->chapter_list);
                int height = lv_obj_get_height(ui->chapter_list);
                int top = cur * CHAPTER_ROW_H;
                if(top < y || top + CHAPTER_ROW_H > y + height)
                    lv_obj_scroll_to_y(ui->chapter_list, top - (height - CHAPTER_ROW_H) / 2, LV_ANIM_OFF);
            }
        }
        display_chapters(ui, cur);
        refresh_figure_rows(ui);
        refresh_bookmark_rows(ui);
        contents_title(ui);
    }
}

/* ---- Notice / error / one-shot states ------------------------------------ */

static void notice_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    ui->notice[0] = '\0';
    ui->undo_on = 0;                /* Undo goes with its notice */
    lv_timer_pause(t);
    ra_ui_refresh(ui);
}

/* A notice for ms (RA_UI_NOTICE_MS, or RA_UI_UNDO_MS while it offers
 * Undo). Any new notice ends the Undo of the one before. */
static void notice_for(ra_ui_t *ui, const char *msg, uint32_t ms)
{
    lv_strlcpy(ui->notice, msg ? msg : "", sizeof(ui->notice));
    ui->undo_on = 0;
    if(ui->notice_timer) {
        lv_timer_set_period(ui->notice_timer, ms);
        lv_timer_reset(ui->notice_timer);
        lv_timer_resume(ui->notice_timer);
    }
}

void ra_ui_set_notice(ra_ui_t *ui, const char *msg)
{
    if(ui == NULL) return;
    notice_for(ui, msg, RA_UI_NOTICE_MS);
    ra_ui_refresh(ui);
}

void ra_ui_clear_notice(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->notice[0] = '\0';
    ui->undo_on = 0;
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    ra_ui_refresh(ui);
}

static void drop_notice(ra_ui_t *ui)
{
    ui->notice[0] = '\0';
    ui->undo_on = 0;
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
}

void ra_ui_set_error(ra_ui_t *ui, const char *line1, const char *line2)
{
    if(ui == NULL) return;
    lv_strlcpy(ui->err1, line1 ? line1 : "", sizeof(ui->err1));
    lv_strlcpy(ui->err2, (line1 && line2) ? line2 : "", sizeof(ui->err2));
    ra_ui_refresh(ui);
}

static void back_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    lv_timer_pause(t);
    if(ui == NULL) return;
    ui->back_active = 0;
    ra_ui_refresh(ui);
}

void ra_ui_mark_jump(ra_ui_t *ui, int chapter, int32_t ms)
{
    if(ui == NULL || chapter < 0) return;
    ui->back_ch = chapter;
    ui->back_ms = ms;
    ui->back_active = 1;
    if(ui->back_timer) {
        lv_timer_reset(ui->back_timer);
        lv_timer_resume(ui->back_timer);
    }
    ra_ui_refresh(ui);
}

static void clear_back(ra_ui_t *ui)
{
    ui->back_active = 0;
    if(ui->back_timer) lv_timer_pause(ui->back_timer);
}

static void resumed_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    lv_timer_pause(t);
    if(ui == NULL) return;
    ui->resumed = 0;
    ra_ui_refresh(ui);
}

void ra_ui_show_resumed(ra_ui_t *ui)
{
    if(ui == NULL || ui->chapter == NULL) return;
    /* Nothing to resume at the very start: never "Resumed · 0:00". */
    if(ui->st.media_ms <= (int32_t)ui->chapter->start_ms) return;
    ui->resumed = 1;
    if(ui->resumed_timer) {
        lv_timer_reset(ui->resumed_timer);
        lv_timer_resume(ui->resumed_timer);
    }
    ra_ui_refresh(ui);
}

static void clear_resumed(ra_ui_t *ui)
{
    ui->resumed = 0;
    if(ui->resumed_timer) lv_timer_pause(ui->resumed_timer);
}

/* ---- Chapter binding / snapshots ----------------------------------------- */

void ra_ui_open_chapter(ra_ui_t *ui, ra_chapter_t *ch,
                        const char *const *texts, const uint8_t *para_start,
                        const ra_ui_open_opts_t *opts)
{
    if(ui == NULL || ch == NULL || opts == NULL) return;

    lv_strlcpy(ui->book_title, opts->book_title ? opts->book_title : "", sizeof(ui->book_title));
    build_hints(ui);            /* first launch only (settings hints) */
    ui->sh_title_ch = -2;
    ui->chapter = ch;
    ui->last_spoken = -1;
    ui->last_spoken_ch = NULL;
    ui->texts = texts;
    ui->para_start = para_start;
    ui->figure_slot = opts->figure_slot;
    ui->inline_map = opts->inline_map;
    ui->rich = opts->rich;
    ra_ui_close_note(ui);
    ra_inline_view_bind(ui->inl, ui->inline_map);
    ui->chapter_serial++;
    ui->built_serial = -1;
    ui->marks_page = -1;
    ui->seek_target = -1;
    ui->paused_by_scroll = 0;
    motion_stop(ui);
    ep_end(ui);
    drop_notice(ui);
    ui->err1[0] = ui->err2[0] = 0;
    clear_resumed(ui);

    if (ui->cbs.speak) {
        ra_state_init(&ui->st);
        ui->st.chapter = ch;
        ui->st.has_audio = ui->st.audio_ok = ui->st.follow = 1;
        ui->preparing_speech = 0;
        ra_ui_refresh(ui);
        return;
    }
    ra_state_open_chapter(&ui->st, ch, opts->media_ms, opts->audio_id, opts->playing, opts->start_following);
    if(opts->audio_id == NULL) {
        /* No audio backend linked at all (reader-only): distinct from wrong audio. */
        ui->st.has_audio = 0;
        ui->st.audio_ok = 0;
        ui->st.follow = 0;
    }
    ra_ui_refresh(ui);
    if(ui->sj_pending) search_apply(ui);    /* a search result in this chapter */
}

/* ---- Sleep timer ----------------------------------------------------------
 * No timer object: the check rides on the snapshot poll the host already
 * runs while narration plays, so an idle (paused) reader does no work. */
static uint32_t sleep_limit_ms(const ra_ui_t *ui)
{
    if(ui->set.sleep_min <= 0) return 0;
    if(ui->sleep_test_ms) return ui->sleep_test_ms;
    return (uint32_t)ui->set.sleep_min * 60000u;
}

static void sleep_check(ra_ui_t *ui)
{
    uint32_t limit = sleep_limit_ms(ui);
    if(!ui->st.playing || limit == 0) {
        ui->sleep_running = 0;
        return;
    }
    if(!ui->sleep_running) {
        ui->sleep_running = 1;
        ui->sleep_t0 = lv_tick_get();
        return;
    }
    if(lv_tick_elaps(ui->sleep_t0) < limit) return;
    ui->sleep_running = 0;
    ui_status(ui, "sleep timer: pause");
    if(ui->cbs.set_playing) ui->cbs.set_playing(ui->cbs.ctx, 0);
    if(ui->cbs.save_position) ui->cbs.save_position(ui->cbs.ctx, "pause");
    ra_ui_set_notice(ui, SLEEP_NOTICE);
}

int32_t ra_ui_sleep_left_ms(const ra_ui_t *ui)
{
    if(ui == NULL || !ui->sleep_running) return -1;
    uint32_t limit = sleep_limit_ms(ui);
    uint32_t el = lv_tick_elaps(ui->sleep_t0);
    return el >= limit ? 0 : (int32_t)(limit - el);
}

void ra_ui_set_sleep_test_ms(ra_ui_t *ui, uint32_t ms)
{
    if(ui) ui->sleep_test_ms = ms;
}

void ra_ui_speech(ra_ui_t *ui, int sentence, int playing, int preparing, int ended)
{
    if (!ui || !ui->cbs.speak || !ui->chapter) return;
    ui->preparing_speech = preparing;
    ui->st.active_sentence = sentence;
    ui->st.playing = playing;
    ui->st.chapter_ended = ended;
    if (ui->st.follow && sentence >= 0) ra_state_follow_now(&ui->st);
    sleep_check(ui);
    ra_ui_refresh(ui);
}

uint32_t ra_ui_update(ra_ui_t *ui, const char *audio_id, int32_t media_ms, int playing)
{
    if(ui == NULL) return RA_CHANGE_NONE;
    int was_ended = ui->st.chapter_ended;
    uint32_t change = ra_state_update(&ui->st, audio_id, media_ms, playing);
    /* The backend reported where the tap's seek landed: follow that now. */
    if(ui->seek_target >= 0 && (ui->st.active_sentence >= 0 || !ui->st.audio_ok)) ui->seek_target = -1;
    if(playing && ui->resumed) clear_resumed(ui);
    (void)was_ended;
    if(ui->seek_play >= 0) {
        int want = ui->seek_play;
        if(lv_tick_elaps(ui->seek_play_t0) > RA_UI_SEEK_PLAY_MS) ui->seek_play = -1;
        else if((playing ? 1 : 0) != want && ui->st.audio_ok && ui->cbs.set_playing) {
            ui->seek_play = -1;                  /* once: the host's answer comes back here */
            ui_status(ui, want ? "seek: keep playing" : "seek: keep paused");
            ui->cbs.set_playing(ui->cbs.ctx, want);
            return change;
        }
    }
    sleep_check(ui);
    ra_ui_refresh(ui);
    return change;
}

/* ---- Handlers ------------------------------------------------------------ */

/* Pause follow because the reader scrolled (a drag or ra_ui_scroll_to). */
static void pause_follow(ra_ui_t *ui)
{
    if(!ui->st.follow || !ui->st.audio_ok) return;
    ui->st.follow = 0;
    ui->paused_by_scroll = 1;
    ui->scroll_stats.follow_pauses++;
    ui_status(ui, "follow paused: scrolled");
}

uint32_t ra_ui_scroll_to(ra_ui_t *ui, int32_t y)
{
    if(ui == NULL || row_count(ui) <= 0) return RA_CHANGE_NONE;
    motion_stop(ui);
    ep_end(ui);
    y = clamp_scroll(ui, y);        /* exact: hosts and tests place it (browse snaps to a line) */
    if(y == ui->scroll) return RA_CHANGE_NONE;
    int was = ui->st.follow;
    pause_follow(ui);
    scroll_set(ui, y);
    settle(ui);
    drop_notice(ui);
    ra_ui_refresh(ui);
    return RA_CHANGE_PAGE | (was != ui->st.follow ? RA_CHANGE_FOLLOW : 0);
}

/* Browse a screen at a time (hosts, keys, tests): the same as a drag of
 * one view less a line, without motion. */
uint32_t ra_ui_browse(ra_ui_t *ui, int delta)
{
    if(ui == NULL || row_count(ui) <= 0) return RA_CHANGE_NONE;
    int32_t step = TEXT_FIELD(ui) - lv_font_get_line_height(ra_font_body) - RA_UI_TEXT_LINE_SPACE;
    uint32_t change = ra_ui_scroll_to(ui, line_snap(ui, ui->scroll + delta * step));
    if(change) ui_status(ui, delta > 0 ? "browse next" : "browse prev");
    return change;
}

uint32_t ra_ui_follow(ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return RA_CHANGE_NONE;
    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, ui->st.has_audio ? RA_UI_ERR_WRONG_AUDIO : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "follow refused: wrong audio" : "follow refused: no audio");
        return RA_CHANGE_NONE;
    }
    uint32_t change = ra_state_follow_now(&ui->st);
    ui->paused_by_scroll = 0;
    drop_notice(ui);
    /* Glide back to the spoken sentence (the far ones jump). */
    if(ui->mo.mode == MO_FLING || (ui->mo.mode == MO_ANIM && ui->mo.an_kind == RA_UI_SCROLL_FINGER)) {
        motion_stop(ui);
        ep_end(ui);
    }
    int32_t to = follow_target(ui, spoken_sentence(ui), 1);
    if(to >= 0) glide_to(ui, to, RA_UI_GLIDE_MS, RA_UI_SCROLL_GLIDE);
    ra_ui_refresh(ui);
    ui_status(ui, "follow");
    return change;
}

void ra_ui_on_tap_sentence(ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->st.chapter == NULL) return;

    if (ui->cbs.speak) {
        ui->st.follow = 1;
        ui->cbs.speak(ui->cbs.ctx, sentence);
        return;
    }
    if(ra_inline_slot(ui->inline_map, sentence) >= 0) return;   /* an image row is not a sentence */
    int slot = ra_ui_figure_slot(ui, sentence);
    if(slot >= 0) {
        ui_status(ui, "open figure");
        if(ui->cbs.open_figure) ui_open_figure_row(ui, slot, sentence);
        return;
    }
    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, ui->st.has_audio ? RA_UI_ERR_WRONG_AUDIO : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "tap refused: wrong audio" : "tap refused: no audio");
        return;
    }
    clear_resumed(ui);
    int32_t target = 0;
    int from_ch = current_chapter(ui);
    int32_t from_ms = ui->st.media_ms;
    int from_s = (int)ui->st.active_sentence;
    if(ra_state_tap_sentence(&ui->st, sentence, &target)) {
        drop_notice(ui);
        ui->paused_by_scroll = 0;
        if(sentence != from_s) ui->seek_target = sentence;   /* follow it, not the old one */
        /* One rule for every seek a tap makes: the play state stays as it
         * was, also when the seek crosses into another chapter and the host
         * reopens it (ra_ui_update holds it for RA_UI_SEEK_PLAY_MS). */
        ui->seek_play = (int8_t)(ui->st.playing ? 1 : 0);
        ui->seek_play_t0 = lv_tick_get();
        /* A tap that moves narration to another sentence is a jump: offer
         * "Back to where I was" for 5 s (goals F9, one-level undo). */
        if(from_ch >= 0 && sentence != from_s) ra_ui_mark_jump(ui, from_ch, from_ms);
        ra_ui_refresh(ui);
        if(ui->cbs.seek) ui->cbs.seek(ui->cbs.ctx, target);
        else ra_ui_refresh(ui);
    }
    else {
        ra_ui_set_notice(ui, "Not narrated");
        ui_status(ui, "tap: not narrated (no seek)");
    }
}

int ra_ui_on_column_tap(ra_ui_t *ui, int y)
{
    return ra_ui_on_column_tap_xy(ui, -1, y);
}

int ra_ui_on_column_tap_xy(ra_ui_t *ui, int x, int y)
{
    if(ui == NULL) return -1;
    int r = ra_ui_column_hit_xy(ui, x, y);
    if(r >= 0) ra_ui_on_tap_sentence(ui, r);
    else if(ui->set.hints & RA_HINT_TOAST) {      /* first tap that hits no sentence */
        hints_seen(ui, RA_HINT_TOAST);
        ra_ui_set_notice(ui, HINT_TOAST);
    }
    /* r == -2, the rows below the chapter's last item: nothing. */
    return r;
}

void ra_ui_on_play_pause(ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return;
    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, ui->st.has_audio ? RA_UI_ERR_WRONG_AUDIO : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "transport refused: wrong audio" : "transport refused: no audio");
        return;
    }
    clear_resumed(ui);
    ui->seek_play = -1;                          /* the reader's own choice wins */
    int want = ui->st.playing ? 0 : 1;
    if(ui->cbs.set_playing) ui->cbs.set_playing(ui->cbs.ctx, want);
    if(!want && ui->cbs.save_position) ui->cbs.save_position(ui->cbs.ctx, "pause");
    ui->chrome_tick = lv_tick_get();
    ra_ui_refresh(ui);
}

void ra_ui_on_rewind15(ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return;
    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, ui->st.has_audio ? RA_UI_ERR_WRONG_AUDIO : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "rewind refused: wrong audio" : "rewind refused: no audio");
        return;
    }
    int32_t target = 0;
    if(ui->cbs.speak) return;     /* the voice has no clock to rewind */
    if(ra_state_rewind_15(&ui->st, &target)) {
        drop_notice(ui);
        ra_ui_refresh(ui);
        if(ui->cbs.seek) ui->cbs.seek(ui->cbs.ctx, target);
    }
}

void ra_ui_on_bookmark(ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return;
    if(ui->cbs.save_position) ui->cbs.save_position(ui->cbs.ctx, "bookmark");
    ra_ui_set_notice(ui, "Position saved");
    ui_status(ui, "bookmark");
}

/* Remove bookmark k: the list closes up, the host saves the .bm and
 * bookmarks.txt (bookmarks_changed), and the notice "Bookmark removed"
 * offers Undo for RA_UI_UNDO_MS (a tap on it puts the bookmark back, its
 * note and place in the list kept). */
static void bm_remove(ra_ui_t *ui, int k)
{
    if(k < 0 || k >= ui->bm_count) return;
    ra_ui_bookmark_t gone = ui->bm[k];
    for(int i = k; i + 1 < ui->bm_count; i++) ui->bm[i] = ui->bm[i + 1];
    ui->bm_count--;
    ui->bm_serial++;
    ui->bm_prompt = -1;
    if(ui->bm_prompt_timer) lv_timer_pause(ui->bm_prompt_timer);
    if(ui->cbs.bookmarks_changed) ui->cbs.bookmarks_changed(ui->cbs.ctx);
    ui_status(ui, "bookmark removed");
    notice_for(ui, RA_UI_BM_REMOVED, RA_UI_UNDO_MS);
    ui->undo_bm = gone;
    ui->undo_at = k;
    ui->undo_on = 1;
    ra_ui_refresh(ui);
}

int ra_ui_undo_active(const ra_ui_t *ui) { return ui ? ui->undo_on : 0; }

void ra_ui_on_undo(ra_ui_t *ui)
{
    if(ui == NULL || !ui->undo_on) return;
    ui->undo_on = 0;
    const ra_ui_bookmark_t *b = &ui->undo_bm;
    if(bookmark_index(ui, b->chapter, b->sentence) < 0) {
        if(ui->bm_count >= RA_UI_MAX_BOOKMARKS) {
            ra_ui_set_notice(ui, "Bookmarks full");
            return;
        }
        int at = ui->undo_at < 0 ? 0 : ui->undo_at > ui->bm_count ? ui->bm_count : ui->undo_at;
        for(int i = ui->bm_count; i > at; i--) ui->bm[i] = ui->bm[i - 1];
        ui->bm[at] = *b;
        ui->bm_count++;
        ui->bm_serial++;
        if(ui->cbs.bookmarks_changed) ui->cbs.bookmarks_changed(ui->cbs.ctx);
    }
    ui_status(ui, "bookmark restored");
    ra_ui_set_notice(ui, RA_UI_BM_RESTORED);
}

/* Hold on a sentence (600 ms): add a bookmark there. The mark appears in
 * the right margin and the strip says so. A hold on a sentence that has
 * one removes it (the notice offers Undo, bm_remove). A full list refuses
 * ("Bookmarks full") instead of dropping the oldest. */
void ra_ui_on_hold_sentence(ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->chapter == NULL || ui->texts == NULL) return;
    if(sentence < 0 || sentence >= ui->chapter->sentence_count) return;
    if(ra_ui_figure_slot(ui, sentence) >= 0) return;
    if(ra_inline_slot(ui->inline_map, sentence) >= 0) return;
    int cur = current_chapter(ui);
    int k = bookmark_index(ui, cur, sentence);
    if(k >= 0) {
        bm_remove(ui, k);
        return;
    }
    if(ui->bm_count >= RA_UI_MAX_BOOKMARKS) {
        ui_status(ui, "bookmark: list full");
        ra_ui_set_notice(ui, "Bookmarks full");
        return;
    }
    ra_ui_bookmark_t *b = &ui->bm[ui->bm_count++];
    b->chapter = (int16_t)cur;
    b->sentence = (int16_t)sentence;
    b->tag = RA_UI_TAG_NONE;
    int32_t ms = -1;
    int cue = ui->chapter->sentence_cue[sentence];
    if(cue >= 0 && cue < ui->chapter->cue_count) ms = (int32_t)ui->chapter->cues[cue].start_ms;
    b->ms = ms >= 0 ? ms : ui->st.media_ms;
    snippet_copy(b->snippet, sizeof(b->snippet), ui->texts[sentence]);
    ui->bm_serial++;
    if(ui->cbs.bookmarks_changed) ui->cbs.bookmarks_changed(ui->cbs.ctx);
    ui_status(ui, "bookmark added");
    ra_ui_set_notice(ui, "Bookmark added");
}

int ra_ui_bookmark_count(const ra_ui_t *ui) { return ui ? ui->bm_count : 0; }
const ra_ui_bookmark_t *ra_ui_bookmarks(const ra_ui_t *ui) { return ui ? ui->bm : NULL; }

void ra_ui_set_bookmarks(ra_ui_t *ui, const ra_ui_bookmark_t *b, int n)
{
    if(ui == NULL) return;
    if(n < 0) n = 0;
    if(n > RA_UI_MAX_BOOKMARKS) n = RA_UI_MAX_BOOKMARKS;
    for(int i = 0; i < n; i++) ui->bm[i] = b[i];
    ui->bm_count = n;
    ui->bm_serial++;
    ui->undo_on = 0;                /* another book's list: nothing to undo */
    ra_ui_refresh(ui);
}

/* Bookmark file (state/<book>.bm, goals F9): a "RABM1" line, then one line
 * per bookmark: "chapter sentence ms snippet" (snippet to the line end,
 * newlines in it become spaces). Plain text, no libc, so the device and
 * the mock share it. */
int ra_ui_bookmarks_format(const ra_ui_t *ui, char *buf, int cap)
{
    if(buf == NULL || cap < 8) return -1;
    int n = (int)lv_snprintf(buf, (uint32_t)cap, "RABM2\n");
    for(int k = 0; ui != NULL && k < ui->bm_count; k++) {
        const ra_ui_bookmark_t *b = &ui->bm[k];
        char s[sizeof(b->snippet)];
        lv_strlcpy(s, b->snippet, sizeof(s));
        for(char *p = s; *p; p++) if(*p == '\n' || *p == '\r') *p = ' ';
        int w = (int)lv_snprintf(buf + n, (uint32_t)(cap - n), "%d %d %d %d %s\n", (int)b->chapter, (int)b->sentence,
                                 (int)b->ms, (int)b->tag, s);
        if(w <= 0 || n + w >= cap) return -1;    /* never write a cut list */
        n += w;
    }
    return n;
}

static const char *bm_int(const char *p, const char *end, int32_t *out)
{
    int neg = 0, any = 0;
    int32_t v = 0;
    while(p < end && *p == ' ') p++;
    if(p < end && *p == '-') { neg = 1; p++; }
    while(p < end && *p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; any = 1; }
    if(!any) return NULL;
    *out = neg ? -v : v;
    return p;
}

int ra_ui_bookmarks_parse(ra_ui_t *ui, const char *buf, int len)
{
    if(ui == NULL || buf == NULL || len < 6) return -1;
    static const char magic[] = "RABM1\n";
    for(int i = 0; i < 6; i++) if(buf[i] != magic[i] && !(i == 4 && buf[i] == '2')) return -1;
    int v2 = buf[4] == '2';     /* RABM2 adds the tag after ms */
    ra_ui_bookmark_t list[RA_UI_MAX_BOOKMARKS];
    int n = 0;
    const char *p = buf + 6, *end = buf + len;
    while(p < end && n < RA_UI_MAX_BOOKMARKS) {
        const char *eol = p;
        while(eol < end && *eol != '\n') eol++;
        int32_t c, s, ms;
        const char *q = bm_int(p, eol, &c);
        if(q) q = bm_int(q, eol, &s);
        if(q) q = bm_int(q, eol, &ms);
        int32_t tag = 0;
        if(q && v2) q = bm_int(q, eol, &tag);
        if(q && c >= 0 && s >= 0) {
            ra_ui_bookmark_t *b = &list[n++];
            lv_memzero(b, sizeof(*b));
            b->chapter = (int16_t)c;
            b->sentence = (int16_t)s;
            b->ms = ms;
            b->tag = (uint8_t)(tag > 0 && tag < RA_UI_TAG_COUNT ? tag : 0);
            if(q < eol && *q == ' ') q++;
            int k = 0;
            while(q < eol && k < (int)sizeof(b->snippet) - 1) b->snippet[k++] = *q++;
            b->snippet[k] = 0;
        }
        p = eol < end ? eol + 1 : end;
    }
    ra_ui_set_bookmarks(ui, list, n);
    return n;
}

/* Seek to (chapter, ms) and follow; records where we came from (state 3). */
static void jump_to(ra_ui_t *ui, int chapter, int32_t ms, int record)
{
    int cur = current_chapter(ui);
    if(record && cur >= 0) ra_ui_mark_jump(ui, cur, ui->st.media_ms);
    if(chapter != cur && ui->cbs.switch_chapter) {
        ui->cbs.switch_chapter(ui->cbs.ctx, chapter);
        if(current_chapter(ui) != chapter) return;
    }
    if(ui->st.audio_ok) {
        ra_state_follow_now(&ui->st);
        if(ui->cbs.seek && !ui->cbs.speak && ms >= 0) ui->cbs.seek(ui->cbs.ctx, ms);
    }
    ra_ui_refresh(ui);
}

void ra_ui_set_chapter_loading(ra_ui_t *ui, int index)
{
    if(ui == NULL) return;
    if(index < 0 || index >= ui->chapter_btn_count) index = -1;
    if(ui->loading_ch == index) return;
    ui->loading_ch = index;
    if(ui->drawer_open) display_chapters(ui, current_chapter(ui));
}

void ra_ui_on_chapter_button(ra_ui_t *ui, int index)
{
    if(ui == NULL || ui->cbs.switch_chapter == NULL) return;
    if(index < 0 || index >= ui->chapter_btn_count) return;
    int cur = current_chapter(ui);
    if(index == cur) {
        ra_ui_set_drawer_open(ui, 0);
        return;
    }
    if(cur >= 0) ra_ui_mark_jump(ui, cur, ui->st.media_ms);
    int back = ui->back_ch;
    int32_t back_ms = ui->back_ms;
    ra_ui_set_chapter_loading(ui, index);     /* an asynchronous host shows it until ready */
    ui->cbs.switch_chapter(ui->cbs.ctx, index);
    ra_ui_set_chapter_loading(ui, -1);
    /* open_chapter cleared nothing of the jump record; keep it alive. */
    ui->back_ch = back;
    ui->back_ms = back_ms;
    if(current_chapter(ui) == index && ui->drawer_open) ra_ui_set_drawer_open(ui, 0);
}

static void on_bookmark_row(ra_ui_t *ui, int k)
{
    if(k < 0 || k >= ui->bm_count) return;
    if(ui->bm_prompt == k) {
        bm_remove(ui, k);
        return;
    }
    ra_ui_bookmark_t b = ui->bm[k];
    ra_ui_set_drawer_open(ui, 0);
    jump_to(ui, b.chapter, b.ms, 1);
}

static void jump_back(ra_ui_t *ui)
{
    int ch = ui->back_ch;
    int32_t ms = ui->back_ms;
    clear_back(ui);
    ui_status(ui, "back to where I was");
    jump_to(ui, ch, ms, 0);
}

/* ---- F11b played slides ---------------------------------------------------
 * Taps that switch screens play the snapshot + blit of an edge drag
 * (ra_trans_play): Back to the Library, Contents and Settings open and
 * close, a chapter or bookmark chosen in Contents, a figure from its row
 * (zoom) or from Contents (in from the right), and the viewer's Back.
 * Instant, a low audio lead or no memory switch at once (ra_transition.c
 * guards the lead for every frame). The switch runs inside ra_trans_play
 * between the two snapshots; it may destroy ui (the Library). */

static int ui_slides(const ra_ui_t *ui)
{
    return ui->set.transitions == RA_TRANS_SLIDE && ra_trans_enabled();
}

static int ui_play(ra_ui_t *ui, int kind, int push, ra_trans_switch_fn sw, int arg)
{
    ui->tr_arg = arg;
    if(!ui_slides(ui) || ui->root == NULL || (lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN) && kind != RA_TR_SETTINGS)) {
        sw(ui);
        return 0;
    }
    set_pressed_sentence(ui, -1);                    /* the snapshot shows it at rest */
    ra_w_clear_held();
    return ra_trans_play(kind, push, lv_obj_get_screen(ui->root), sw, ui);
}

static int sw_drawer(void *ctx)
{
    ra_ui_t *ui = ctx;
    ui->want_bm = ui->tr_arg == 2;
    ra_ui_set_drawer_open(ui, ui->tr_arg);
    if(ui->tr_arg == 2 && ui->drawer_open && ui->bm_header) {    /* at Bookmarks */
        lv_obj_update_layout(ui->chapter_list);
        lv_obj_scroll_to_y(ui->chapter_list, lv_obj_get_y(ui->bm_header), LV_ANIM_OFF);
        ui->scrolled_cur = current_chapter(ui);
    }
    return ui->drawer_open == (ui->tr_arg ? 1 : 0);
}

static int sw_settings(void *ctx)
{
    ra_ui_t *ui = ctx;
    ra_ui_set_settings_open(ui, ui->tr_arg);
    return ui->settings_open == (ui->tr_arg ? 1 : 0);
}

static int sw_chapter(void *ctx)
{
    ra_ui_t *ui = ctx;
    ra_ui_on_chapter_button(ui, ui->tr_arg);
    return !ui->drawer_open;
}

static int sw_bookmark(void *ctx)
{
    ra_ui_t *ui = ctx;
    on_bookmark_row(ui, ui->tr_arg);
    return !ui->drawer_open;
}

static int sw_library(void *ctx)
{
    ra_ui_t *ui = ctx;
    ra_ui_callbacks_t cbs = ui->cbs;
    if(ui->drawer_open) ra_ui_set_drawer_open(ui, 0);
    if(ui->settings_open) ra_ui_set_settings_open(ui, 0);
    ui_status(ui, "library");
    if(ui->sheet_open) sheet_show(ui, 0);
    if(cbs.exit_to_library) cbs.exit_to_library(cbs.ctx);     /* may destroy ui */
    lv_obj_t *lib = cbs.library_root ? cbs.library_root(cbs.ctx) : NULL;
    return lib != NULL && !lv_obj_has_flag(lib, LV_OBJ_FLAG_HIDDEN);
}

static int sw_book_figure(void *ctx)
{
    ra_ui_t *ui = ctx;
    ui->fig_from = -2;
    ui->cbs.open_book_figure(ui->cbs.ctx, ui->tr_arg);
    return lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
}

static int sw_figure_row(void *ctx)
{
    ra_ui_t *ui = ctx;
    int s = ui->tr_arg;
    ui->fig_from = s;
    ui->cbs.open_figure(ui->cbs.ctx, ra_ui_figure_slot(ui, s), s);
    return lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
}

/* The visible part of sentence s's row on screen. 0 when it is not bound. */
static int fig_row_area(const ra_ui_t *ui, int s, lv_area_t *out)
{
    int i = s >= 0 ? label_index_of(ui, s) : -1;
    if(i < 0 || ui->page_labels[i].obj == NULL || ui->text_area == NULL) return 0;
    lv_area_t row, view;
    lv_obj_get_coords(ui->page_labels[i].obj, &row);
    lv_obj_get_coords(ui->text_clip, &view);
    return lv_area_intersect(out, &row, &view);
}

int ra_ui_figure_row_area(const ra_ui_t *ui, int sentence, lv_area_t *out)
{
    return ui && out ? fig_row_area(ui, sentence, out) : 0;
}

static void fig_wait_end(ra_ui_t *ui)
{
    ui->fig_wait_s = -1;
    ui->fig_wait_root = NULL;
    if(ui->fig_wait_timer) lv_timer_delete(ui->fig_wait_timer);
    ui->fig_wait_timer = NULL;
}

static void fig_wait_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    ui_status(ui, "figure zoom: still loading, zooms now");
    ra_ui_figure_ready(ui);          /* deletes this timer */
}

/* The switch inside the zoom: the hidden viewer shows, the reader hides. */
static int sw_figure_reveal(void *ctx)
{
    ra_ui_t *ui = ctx;
    lv_obj_t *v = ui->fig_wait_root;
    int s = ui->fig_wait_s;
    fig_wait_end(ui);
    if(v == NULL) return 0;
    ui->fig_from = s;
    lv_obj_remove_flag(v, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(v, -1);
    lv_obj_add_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
    return 1;
}

/* A figure row tap. With slides the viewer is opened at once but hidden
 * (the host asks ra_ui_figure_defer), and the zoom out of the row plays
 * when the figure's pixels are in, so the growing card is the figure, never
 * "Loading figure…". */
static int ui_open_figure_row(ra_ui_t *ui, int slot, int sentence)
{
    (void)slot;
    ui->tr_arg = sentence;
    lv_area_t a;
    if(!ui_slides(ui) || !fig_row_area(ui, sentence, &a)) {
        sw_figure_row(ui);
        return 0;
    }
    fig_wait_end(ui);
    ui->fig_wait_s = sentence;
    ui->fig_from = sentence;
    ui->cbs.open_figure(ui->cbs.ctx, ra_ui_figure_slot(ui, sentence), sentence);
    if(ui->fig_wait_s != sentence || ui->fig_wait_root == NULL) {
        /* The host showed it itself (or opened nothing). */
        fig_wait_end(ui);
        return 0;
    }
    ui->fig_wait_timer = lv_timer_create(fig_wait_timer_cb, RA_UI_FIG_WAIT_MS, ui);
    set_pressed_sentence(ui, sentence);   /* the row stays pressed while it loads */
    return 0;
}

int ra_ui_figure_defer(ra_ui_t *ui, lv_obj_t *viewer_root)
{
    if(ui == NULL || viewer_root == NULL || ui->fig_wait_s < 0 || ui->fig_wait_root != NULL) return 0;
    ui->fig_wait_root = viewer_root;
    lv_obj_add_flag(viewer_root, LV_OBJ_FLAG_HIDDEN);
    return 1;
}

int ra_ui_figure_waiting(const ra_ui_t *ui)
{
    return ui && ui->fig_wait_root != NULL;
}

void ra_ui_figure_ready(ra_ui_t *ui)
{
    if(ui == NULL || ui->fig_wait_root == NULL) return;
    if(ui->fig_wait_timer) {
        lv_timer_delete(ui->fig_wait_timer);
        ui->fig_wait_timer = NULL;
    }
    lv_area_t a;
    set_pressed_sentence(ui, -1);
    if(!ui_slides(ui) || lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN) || ui_panel(ui) ||
       !fig_row_area(ui, ui->fig_wait_s, &a)) {
        sw_figure_reveal(ui);
        return;
    }
    motion_catch(ui, 1);
    if(!fig_row_area(ui, ui->fig_wait_s, &a)) {
        sw_figure_reveal(ui);
        return;
    }
    ra_trans_zoom(RA_TR_PLAY_PUSH, &a, lv_obj_get_screen(ui->root), sw_figure_reveal, ui);
}

void ra_ui_figure_cancel(ra_ui_t *ui)
{
    if(ui) fig_wait_end(ui);
}

int ra_ui_close_figure(ra_ui_t *ui, ra_trans_switch_fn close, void *ctx)
{
    if(close == NULL) return 0;
    if(ui == NULL || ui->root == NULL || !ui_slides(ui)) {
        if(ui) ui->fig_from = -1;
        close(ctx);
        return 0;
    }
    int from = ui->fig_from;
    ui->fig_from = -1;
    lv_obj_t *scr = lv_obj_get_screen(ui->root);
    lv_area_t a;
    if(from >= 0 && fig_row_area(ui, from, &a)) return ra_trans_zoom(RA_TR_PLAY_BACK, &a, scr, close, ctx);
    return ra_trans_play(RA_TR_LIBRARY, RA_TR_PLAY_BACK, scr, close, ctx);
}

/* ---- Panels --------------------------------------------------------------- */

/* ---- The drawer (sheet) ------------------------------------------------------ */

static void sheet_show(ra_ui_t *ui, int open)
{
    open = open ? 1 : 0;
    if(ui->sheet == NULL) return;
    if(open && (ui_panel(ui))) return;
    ui->sheet_open = open;
    ui_set_hidden(ui, ui->sheet, !open);
    ui_set_hidden(ui, ui->scrim, !open);
    if(open) {
        lv_obj_move_to_index(ui->scrim, -1);
        lv_obj_move_to_index(ui->sheet, -1);
        if(ui->hints) lv_obj_move_to_index(ui->hints, -1);
        ui->sh_title_ch = -2;
        if(ui->sheet_timer) {
            lv_timer_reset(ui->sheet_timer);
            lv_timer_resume(ui->sheet_timer);
        }
    }
    else if(ui->sheet_timer) lv_timer_pause(ui->sheet_timer);
    ra_ui_refresh(ui);
}

static int sw_sheet(void *ctx)
{
    ra_ui_t *ui = ctx;
    sheet_show(ui, ui->tr_arg);
    return ui->sheet_open == (ui->tr_arg ? 1 : 0);
}

/* Open or close the sheet, played (ra_trans_sheet) when slides are on. */
static int sheet_play(ra_ui_t *ui, int open)
{
    ui->tr_arg = open ? 1 : 0;
    if(ui->sheet_open == ui->tr_arg) return 0;
    if(!ui_slides(ui) || lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) {
        sw_sheet(ui);
        return 0;
    }
    set_pressed_sentence(ui, -1);
    ra_w_clear_held();
    return ra_trans_sheet(open, lv_obj_get_screen(ui->root), sw_sheet, ui);
}

static void sheet_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    lv_timer_pause(t);
    if(ui == NULL || !ui->sheet_open) return;
    if(ui->sw.down || ra_trans_active()) {       /* a finger is on it: wait again */
        lv_timer_reset(t);
        lv_timer_resume(t);
        return;
    }
    ui_status(ui, "drawer: idle close");
    sheet_play(ui, 0);
}

static void scrim_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui == NULL || !ui->sheet_open || ui->sw.long_tap) return;
    ui_status(ui, "drawer: tap on the page closes it");
    sheet_play(ui, 0);
}

static void band_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    lv_timer_pause(t);
    if(ui == NULL) return;
    band_hide(ui);
    ra_ui_refresh(ui);
}

static void band_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    band_hide(ui);
    ra_ui_refresh(ui);
}

static void toast_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui == NULL || !ui->toast_act) return;
    if(ui->undo_on && ui->strip_state == RA_UI_STRIP_NOTICE) {
        ra_ui_on_undo(ui);
        return;
    }
    strip_action(ui);
}

/* A scroll start dismisses the band and the hint toast (rule 6). */
static void layers_scrolled(ra_ui_t *ui)
{
    if(ui->band_on) band_hide(ui);
    if(ui->notice[0] && lv_strcmp(ui->notice, HINT_TOAST) == 0) drop_notice(ui);
}

void ra_ui_set_sheet_open(ra_ui_t *ui, int open)
{
    if(ui == NULL) return;
    sheet_show(ui, open);
}

int ra_ui_sheet_open(const ra_ui_t *ui) { return ui ? ui->sheet_open : 0; }
lv_obj_t *ra_ui_sheet(const ra_ui_t *ui) { return ui ? ui->sheet : NULL; }
lv_obj_t *ra_ui_state_bar(const ra_ui_t *ui) { return ui ? ui->chrome_bottom : NULL; }
lv_obj_t *ra_ui_band(const ra_ui_t *ui)
{
    return ui && ui->band && !lv_obj_has_flag(ui->band, LV_OBJ_FLAG_HIDDEN) ? ui->band : NULL;
}
lv_obj_t *ra_ui_toast(const ra_ui_t *ui)
{
    return ui && ui->toast && !lv_obj_has_flag(ui->toast, LV_OBJ_FLAG_HIDDEN) ? ui->toast : NULL;
}
lv_obj_t *ra_ui_hints(const ra_ui_t *ui) { return ui ? ui->hints : NULL; }

lv_obj_t *ra_ui_bookmark_mark(const ra_ui_t *ui, int k)
{
    if(ui == NULL || k < 0 || k >= BM_MARKS || ui->bm_mark[k] == NULL) return NULL;
    return lv_obj_has_flag(ui->bm_mark[k], LV_OBJ_FLAG_HIDDEN) ? NULL : ui->bm_mark[k];
}

lv_obj_t *ra_ui_veil(const ra_ui_t *ui)
{
    return ui && ui->veil && !lv_obj_has_flag(ui->veil, LV_OBJ_FLAG_HIDDEN) ? ui->veil : NULL;
}

int ra_ui_view_cut_px(const ra_ui_t *ui, int bottom)
{
    if(ui == NULL || row_count(ui) <= 0) return 0;
    int32_t t, b;
    if(!bottom) return line_box_at(ui, ui->scroll, &t, &b) && t < ui->scroll ? (int)(ui->scroll - t) : 0;
    int32_t lim = text_bottom(ui) - RA_UI_TEXT_COL_Y;
    if(ra_ui_veil(ui)) lim = lv_obj_get_style_y(ui->veil, LV_PART_MAIN) - RA_UI_TEXT_COL_Y;
    int32_t y = ui->scroll + lim - 1;          /* the last visible px row */
    return line_box_at(ui, y, &t, &b) && b > y + 1 ? (int)(y + 1 - t) : 0;
}

void ra_ui_set_chrome_open(ra_ui_t *ui, int open)
{
    (void)open;
    if(ui == NULL) return;
    ui->chrome_open = 1;
    ui->chrome_tick = lv_tick_get();
}

int ra_ui_chrome_open(const ra_ui_t *ui)
{
    return ui ? 1 : 0;
}

void ra_ui_set_mock_badge(ra_ui_t *ui, int on)
{
    (void)ui;
    (void)on;   /* the honest MOCK badge lives in the host log now */
}

lv_obj_t *ra_ui_chrome_strip(const ra_ui_t *ui)
{
    (void)ui;
    return NULL;
}

lv_obj_t *ra_ui_chrome_library(const ra_ui_t *ui)
{
    return ui ? ui->chrome_library_btn : NULL;
}

static void hide_settings(ra_ui_t *ui)
{
    ui->settings_open = 0;
    ra_setpanel_show(ui->setp, 0);
    lv_obj_t *panel = ra_setpanel_root(ui->setp);
    if(panel && lv_obj_get_parent(panel) != ui->root) lv_obj_set_parent(panel, ui->root);
}

void ra_ui_set_drawer_open(ra_ui_t *ui, int open)
{
    if(ui == NULL || ui->drawer == NULL) return;
    open = open ? 1 : 0;
    int bm = open && ui->want_bm;
    ui->want_bm = 0;
    if(open && bm != ui->contents_bm) {
        ui->contents_bm = bm;
        ui->bm_built_serial = -1;       /* with or without its tail */
    }
    if(open && ui->settings_open) hide_settings(ui);
    if(open && ui->sheet_open) {
        ui->sheet_open = 0;
        lv_obj_add_flag(ui->sheet, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui->scrim, LV_OBJ_FLAG_HIDDEN);
        if(ui->sheet_timer) lv_timer_pause(ui->sheet_timer);
    }
    ui->drawer_open = open;
    ui->scrolled_cur = -1;
    if(!open) { ra_list_stop(&ui->contents); set_bm_prompt(ui, -1); }
    if(open) {
        lv_obj_remove_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(ui->drawer, -1);
    }
    else {
        lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
    }
    ui->chrome_tick = lv_tick_get();
    ra_ui_refresh(ui);
}

int ra_ui_drawer_open(const ra_ui_t *ui)
{
    return ui ? ui->drawer_open : 0;
}

void ra_ui_set_settings_open(ra_ui_t *ui, int open)
{
    if(ui == NULL || ui->setp == NULL) return;
    open = open ? 1 : 0;
    if(open && ui->drawer_open) {
        ui->drawer_open = 0;
        lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
    }
    if(open && ui->sheet_open) {
        ui->sheet_open = 0;
        lv_obj_add_flag(ui->sheet, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui->scrim, LV_OBJ_FLAG_HIDDEN);
        if(ui->sheet_timer) lv_timer_pause(ui->sheet_timer);
    }
    if(ui->settings_open == open) return;
    if(open) {
        ui->settings_open = 1;
        ra_setpanel_show(ui->setp, 1);
        ra_setpanel_sync(ui->setp, &ui->set);
    }
    else hide_settings(ui);
    ui_status(ui, open ? "settings open" : "settings close");
    ra_ui_refresh(ui);
}

int ra_ui_settings_open(const ra_ui_t *ui)
{
    return ui ? ui->settings_open : 0;
}

void ra_ui_show_library_settings(ra_ui_t *ui)
{
    if(!ui || !ui->setp || ui->settings_open || !lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) return;
    /* Only the panel leaves the hidden tree. Keep the book hidden and
     * preserve the Library's scroll position across a close or swipe. */
    lv_obj_set_parent(ra_setpanel_root(ui->setp), lv_obj_get_parent(ui->root));
    ra_ui_set_settings_open(ui, 1);
}

struct ra_setpanel *ra_ui_settings_panel(const ra_ui_t *ui)
{
    return ui ? ui->setp : NULL;
}

void ra_ui_set_settings(ra_ui_t *ui, const ra_settings_t *s)
{
    if(ui == NULL || s == NULL) return;
    ui->set = *s;
    if(!ra_settings_valid_sleep(ui->set.sleep_min)) ui->set.sleep_min = 0;
    ui->sleep_running = 0;
    ra_setpanel_sync(ui->setp, &ui->set);
    ra_trans_set_enabled(ui->set.transitions == RA_TRANS_SLIDE);
    if(ui->hints && !(ui->set.hints & RA_HINT_OVERLAY)) {
        lv_obj_delete(ui->hints);
        ui->hints = NULL;
    }
}

const ra_settings_t *ra_ui_settings(const ra_ui_t *ui)
{
    return ui ? &ui->set : NULL;
}

void ra_ui_choose_setting(ra_ui_t *ui, int what, int value)
{
    if(ui == NULL) return;
    ra_settings_t *s = &ui->set;
    switch(what) {
        case RA_UI_SET_THEME: {
            if(value != RA_THEME_DARK && value != RA_THEME_AUTO) value = RA_THEME_LIGHT;
            int shown = ra_theme_resolve(value, ui->cbs.clock_hour ? ui->cbs.clock_hour(ui->cbs.ctx) : 12);
            if(s->theme == value && ra_theme_get() == shown) return;
            s->theme = value;
            ra_theme_set(shown);
            ra_ui_apply_theme(ui);       /* one restyle of the whole tree */
            break;
        }
        case RA_UI_SET_ACCENT:
            if(value < 0 || value >= RA_ACCENT_COUNT) value = RA_ACCENT_BLUE;
            if(s->accent == value && ra_theme_accent() == value) return;
            s->accent = value;
            ra_theme_set_accent(value);  /* a token swap: one restyle, no relayout */
            ra_ui_apply_theme(ui);
            break;
        case RA_UI_SET_SPEED:
            if(value != RA_SPEED_HALF && value != RA_SPEED_2X) value = RA_SPEED_1X;
            if(s->speed == value) return;
            s->speed = value;
            break;
        case RA_UI_SET_SLEEP:
            if(!ra_settings_valid_sleep(value)) return;
            if(s->sleep_min == value) return;
            s->sleep_min = value;
            ui->sleep_running = 0;
            sleep_check(ui);
            break;
        case RA_UI_SET_FIGURES:
            value = value ? 1 : 0;
            if(s->figures_on == value) return;
            s->figures_on = value;
            break;
        case RA_UI_SET_WORDS:
            value = value ? 1 : 0;
            if(s->words == value) return;
            s->words = value;
            break;
        case RA_UI_SET_TRANS:
            value = value == RA_TRANS_INSTANT ? RA_TRANS_INSTANT : RA_TRANS_SLIDE;
            if(s->transitions == value) return;
            s->transitions = value;
            ra_trans_set_enabled(value == RA_TRANS_SLIDE);
            break;
        case RA_UI_SET_FONT:
            value = value == RA_FONT_INTER ? RA_FONT_INTER : RA_FONT_VIBES;
            if(s->font == value && ra_font_family_get() == value) return;
            s->font = value;
            ra_font_family_set(value);
            ra_ui_apply_fonts(ui);       /* one restyle + one pagination */
            break;
        case RA_UI_SET_ORIENT:
            /* F13: the host owns the sensor and the rotation; it rotates
             * from settings_changed (spec 7.1). */
            if(value != RA_ORIENT_PORTRAIT && value != RA_ORIENT_LANDSCAPE) value = RA_ORIENT_AUTO;
            if(s->orientation == value) return;
            s->orientation = value;
            break;
        default:
            return;
    }
    if(ui->cbs.settings_changed) ui->cbs.settings_changed(ui->cbs.ctx, s, what);
    ra_ui_refresh(ui);
}

/* ---- Swipes ---------------------------------------------------------------- */

int ra_ui_swipe_classify(int x0, int y0, int dx, int dy)
{
    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    if(ax < RA_UI_SWIPE_MIN_PX && ay < RA_UI_SWIPE_MIN_PX) return RA_UI_SWIPE_NONE;
    if(ax >= ay) {
        /* F12: no sideways pages. Only the left-edge Library swipe. */
        if(dx > 0 && x0 < RA_UI_EDGE_PX && ax >= RA_UI_EDGE_TRAVEL) return RA_UI_SWIPE_LIBRARY;
        return RA_UI_SWIPE_NONE;
    }
    /* The same edges in both layouts, in the user's frame (ra_layout.h). */
    if(dy < 0 && y0 >= geo.h - LAY->bottom_zone) return RA_UI_SWIPE_SHEET;           /* Rev 4: the drawer */
    if(dy > 0 && y0 < LAY->top_zone) return RA_UI_SWIPE_SETTINGS;
    return RA_UI_SWIPE_NONE;
}

/* Contents closes with the reverse swipe: down when the list was at its top
 * as the finger went down (section 13: a downward drag that scrolls the
 * list, even back to its top, never closes it; the scroll position at
 * release cannot tell), or right from the left edge. */
static int contents_closes(int list_top0, int x0, int dx, int dy)
{
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if(ax < RA_UI_SWIPE_MIN_PX && ay < RA_UI_SWIPE_MIN_PX) return 0;
    if(ay > ax) return dy > 0 && list_top0;
    return dx > 0 && x0 < RA_UI_EDGE_PX && ax >= RA_UI_EDGE_TRAVEL;
}

static int list_at_top(const ra_ui_t *ui)
{
    return lv_obj_get_scroll_y(ui->chapter_list) <= 0;
}

/* Act on a recognised swipe: stats, the trace hook, then the action (which
 * can destroy ui: the Library switch). */
static void swipe_act(ra_ui_t *ui, int act, int path)
{
    if(path == RA_UI_SWIPE_PATH_GESTURE) ui->swipe_stats.by_gesture++;
    else if(path == RA_UI_SWIPE_PATH_SLIDE) ui->swipe_stats.by_slide++;
    else ui->swipe_stats.by_delta++;
    ui->swipe_stats.last_action = act;
    ui->swipe_stats.last_path = path;
    if(path != RA_UI_SWIPE_PATH_SLIDE && act == RA_UI_SWIPE_LIBRARY)
        ra_trans_why(RA_TR_LIBRARY, RA_TR_WHY_EVENT, ((uint32_t)ui->sw.x0 << 16) | ((uint32_t)(ui->sw.x - ui->sw.x0) & 0xffffu));
    if(ui->cbs.swiped) ui->cbs.swiped(ui->cbs.ctx, act, path);
    switch(act) {
        case RA_UI_SWIPE_PAGE_NEXT: ra_ui_browse(ui, +1); break;
        case RA_UI_SWIPE_PAGE_PREV: ra_ui_browse(ui, -1); break;
        case RA_UI_SWIPE_CONTENTS:
            ui_status(ui, "swipe: contents");
            ra_ui_set_drawer_open(ui, 1);
            break;
        case RA_UI_SWIPE_SHEET:
            ui_status(ui, "swipe: drawer");
            sheet_show(ui, 1);
            break;
        case RA_UI_SWIPE_SHEET_CLOSE:
            ui_status(ui, "swipe: close drawer");
            sheet_show(ui, 0);
            break;
        case RA_UI_SWIPE_SETTINGS:
            ui_status(ui, "swipe: settings");
            ra_ui_set_settings_open(ui, 1);
            break;
        case RA_UI_SWIPE_CLOSE:
            ui_status(ui, "swipe: close contents");
            ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_PUSH, sw_drawer, 0);   /* F11b */
            break;
        case RA_UI_SWIPE_LIBRARY:
            ui_status(ui, "swipe: library");
            if(ui->cbs.exit_to_library) ui->cbs.exit_to_library(ui->cbs.ctx);
            break;
        default: break;
    }
}

static int on_swipe(ra_ui_t *ui, int x0, int y0, int dx, int dy, int path, int list_top0)
{
    if(ui == NULL || ui->settings_open || lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN))
        return RA_UI_SWIPE_NONE;
    int act;
    if(ui->drawer_open) {
        /* A bookmark row: a swipe left reveals its Delete, a swipe right
         * hides it again (a right swipe from the left edge still closes
         * Contents). */
        int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        int k = bm_row_at(ui, x0, y0);
        if(k >= 0 && ax > ay && ax >= RA_UI_SWIPE_MIN_PX && (dx < 0 || (ui->bm_prompt == k && x0 >= RA_UI_EDGE_PX))) {
            set_bm_prompt(ui, dx < 0 ? k : -1);
            return RA_UI_SWIPE_NONE;
        }
        act = contents_closes(list_top0, x0, dx, dy) ? RA_UI_SWIPE_CLOSE : RA_UI_SWIPE_NONE;
    }
    else if(ui->sheet_open) {
        int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        act = (dy >= RA_UI_SWIPE_MIN_PX && ay > ax && y0 >= LAY->sheet_y) ? RA_UI_SWIPE_SHEET_CLOSE : RA_UI_SWIPE_NONE;
    }
    else act = ra_ui_swipe_classify(x0, y0, dx, dy);
    if(act == RA_UI_SWIPE_NONE) {
        ui->swipe_stats.ignored++;
        return act;
    }
    swipe_act(ui, act, path);
    return act;
}

/* ---- F11 interactive transitions ------------------------------------------
 * An edge drag from the reader (nothing open over it, Slide chosen) becomes
 * a transition once the finger has gone RA_UI_TAP_SLOP along the edge's
 * axis, toward the destination:
 *   - right from the left edge (x0 < RA_UI_EDGE_PX): Library;
 *   - up from the strip (y0 >= RA_UI_STRIP_Y): Contents;
 *   - down from the top bar (y0 < RA_UI_HEADER_H): Settings.
 * The snapshots are taken then, once (not at the press itself: a tap on a
 * strip or bar button must stay free). The release decides (1/3 of the
 * distance or a fling); a completed one switches at once through the same
 * action an instant swipe takes (path RA_UI_SWIPE_PATH_SLIDE) while the
 * overlay settles above the real destination. Any refusal (allocation, low
 * audio lead, no Library root) leaves the press to the instant rules. */

static int tr_dest(void *ctx, int kind, int on)
{
    ra_ui_t *ui = ctx;
    switch(kind) {
        case RA_TR_LIBRARY: {
            lv_obj_t *lib = ui->cbs.library_root ? ui->cbs.library_root(ui->cbs.ctx) : NULL;
            if(lib == NULL) return 0;
            if(on) {
                ui->sw.tr_lib_hidden = lv_obj_has_flag(lib, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(lib, LV_OBJ_FLAG_HIDDEN);
            }
            else {
                if(ui->sw.tr_lib_hidden) lv_obj_add_flag(lib, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
            }
            return 1;
        }
        case RA_TR_CONTENTS:
            if(ui->drawer == NULL) return 0;
            ui->drawer_open = on;
            ui->scrolled_cur = -1;
            if(on) {
                if(ui->contents_bm) ui->bm_built_serial = -1;
                ui->contents_bm = 0;
                lv_obj_remove_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_to_index(ui->drawer, -1);
            }
            else lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
            ra_ui_refresh(ui);
            return 1;
        case RA_TR_SETTINGS:
            if(ui->setp == NULL) return 0;
            if(on) ra_setpanel_sync(ui->setp, &ui->set);
            ra_setpanel_show(ui->setp, on);
            return 1;
        case RA_TR_SHEET:
        case RA_TR_SHEET_DOWN: {
            if(ui->sheet == NULL) return 0;
            int open = kind == RA_TR_SHEET ? on : !on;
            ui->sheet_open = open;
            lv_obj_t *o[2] = { ui->scrim, ui->sheet };
            for(int i = 0; i < 2; i++) {
                if(open) {
                    lv_obj_remove_flag(o[i], LV_OBJ_FLAG_HIDDEN);
                    lv_obj_move_to_index(o[i], -1);
                }
                else lv_obj_add_flag(o[i], LV_OBJ_FLAG_HIDDEN);
            }
            ui->sh_title_ch = -2;
            ra_ui_refresh(ui);
            return 1;
        }
        default:
            return 0;
    }
}

static int tr_travel(int kind, int dx, int dy)
{
    return kind == RA_TR_LIBRARY ? dx : (kind == RA_TR_CONTENTS || kind == RA_TR_SHEET) ? -dy : dy;
}

static void set_pressed_sentence(ra_ui_t *ui, int s);

/* PRESSING: start a transition once the drag is clear, then follow it. */
static void tr_track(ra_ui_t *ui, int dx, int dy)
{
    if(ui->sw.tr == 1) {
        if(ra_trans_dragging()) ra_trans_drag(tr_travel(ui->sw.tr_kind, dx, dy));
        if(!ra_trans_dragging()) ui->sw.tr = 2;     /* snapped (low lead): instant rules */
        return;
    }
    if(ui->sw.tr) return;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if(ax < RA_UI_TAP_SLOP && ay < RA_UI_TAP_SLOP) return;
    /* Every way out of here without a slide names itself (RATRANS reason=,
     * feedback 3: the device's left-edge swipe switched instantly). */
    int edge = ui->sw.x0 < RA_UI_EDGE_PX && dx > 0 ? RA_TR_LIBRARY : RA_TR_NONE;
    uint32_t at = ((uint32_t)ui->sw.x0 << 16) | ((uint32_t)ui->sw.y0 & 0xffffu);
    ui->sw.tr = 2;                                   /* decided now, once */
    if(ui->set.transitions != RA_TRANS_SLIDE) { ra_trans_why(edge, RA_TR_WHY_SETTING, at); return; }
    if(ui->sw.held || ui->sw.still || ui->sw.done) { ra_trans_why(edge, RA_TR_WHY_HELD, at); return; }
    if(ui_panel(ui) || lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) {
        /* Contents: its left edge or top pull-down closes it with a played
         * slide at the release (RA_UI_SWIPE_CLOSE), not an instant cut. */
        if(!ui->drawer_open) ra_trans_why(edge, RA_TR_WHY_PANEL, at);
        return;
    }
    if(lv_tick_elaps(ui->sw.t0) > RA_UI_SWIPE_MAX_MS) { ra_trans_why(edge, RA_TR_WHY_LATE, lv_tick_elaps(ui->sw.t0)); return; }
    int kind = RA_TR_NONE;
    if(ui->sheet_open) {
        /* Drag down on the drawer: it follows the finger back down. */
        if(ui->sw.y0 >= LAY->sheet_y && dy > 0 && ay > ax) kind = RA_TR_SHEET_DOWN;
    }
    /* The edge swipe needs only to lean right: the panel's first reports
     * off the bezel are coarse and often steeper than 45 degrees (the
     * device cause of feedback 3, the swipe then decided "no slide" for
     * good and the release switched instantly). */
    else if(edge == RA_TR_LIBRARY && 2 * ax >= ay) kind = RA_TR_LIBRARY;
    else if(ui->sw.y0 >= geo.h - LAY->bottom_zone && dy < 0 && ay > ax) kind = RA_TR_SHEET;
    else if(ui->sw.y0 < LAY->top_zone && dy > 0 && ay > ax) kind = RA_TR_SETTINGS;
    if(kind == RA_TR_NONE) {
        /* An edge start that is not yet clearly sideways decides later. */
        if(edge == RA_TR_LIBRARY && ax < RA_UI_EDGE_TRAVEL / 2) {
            ui->sw.tr = 0;
            return;
        }
        if(edge == RA_TR_LIBRARY) ra_trans_why(edge, RA_TR_WHY_AXIS, at);
        return;
    }
    /* The snapshot shows the reader at rest: no pressed tint. */
    set_pressed_sentence(ui, -1);
    lv_obj_t *act = lv_indev_get_active_obj();
    if(act) lv_obj_remove_state(act, LV_STATE_PRESSED);
    ra_w_clear_held();
    if(ui->hints) hints_seen(ui, RA_HINT_OVERLAY);
    motion_catch(ui, 1);                             /* the snapshot is the reader at rest */
    if(!ra_trans_begin(kind, lv_obj_get_screen(ui->root), tr_dest, ui)) {
        ui_status(ui, "slide refused: instant switch");      /* ra_transition.c traced why */
        return;
    }
    ui->sw.tr = 1;
    ui->sw.tr_kind = kind;
    ra_trans_drag(tr_travel(kind, dx, dy));
}

/* RELEASED with a transition being dragged: 1 when it handled the press. */
static int tr_release(ra_ui_t *ui, lv_indev_t *indev, int dx, int dy)
{
    if(ui->sw.tr != 1 || !ra_trans_dragging()) return 0;
    ui->sw.done = 1;
    lv_indev_reset(indev, NULL);                    /* never a click after a drag */
    int kind = ui->sw.tr_kind;
    ra_trans_drag(tr_travel(kind, dx, dy));
    int r = ra_trans_release();
    if(r < 0) {                                     /* snapped just now: instant rules */
        ui->sw.done = 0;
        ui->sw.tr = 2;
        return 0;
    }
    if(r == 0) {
        ui->swipe_stats.slide_back++;
        ui_status(ui, "slide: back");
        return 1;
    }
    int act = kind == RA_TR_LIBRARY ? RA_UI_SWIPE_LIBRARY :
              kind == RA_TR_CONTENTS ? RA_UI_SWIPE_CONTENTS :
              kind == RA_TR_SHEET ? RA_UI_SWIPE_SHEET :
              kind == RA_TR_SHEET_DOWN ? RA_UI_SWIPE_SHEET_CLOSE : RA_UI_SWIPE_SETTINGS;
    swipe_act(ui, act, RA_UI_SWIPE_PATH_SLIDE);     /* may destroy ui */
    ra_trans_raise();
    return 1;
}

int ra_ui_sliding(const ra_ui_t *ui)
{
    return ui && ui->sw.tr == 1 && ra_trans_dragging();
}

/* A swipe given whole (no press tracked): the list position now is the one
 * at its start. */
int ra_ui_on_swipe(ra_ui_t *ui, int x0, int y0, int dx, int dy, int path)
{
    if(ui == NULL) return RA_UI_SWIPE_NONE;
    return on_swipe(ui, x0, y0, dx, dy, path, list_at_top(ui));
}

void ra_ui_swipe_stats(const ra_ui_t *ui, ra_ui_swipe_stats_t *out)
{
    if(out == NULL) return;
    if(ui == NULL) { lv_memzero(out, sizeof(*out)); return; }
    *out = ui->swipe_stats;
}

/* One-finger press tracker on the reader root (every reader control and the
 * Contents panel bubble their press events here). Section 13:
 *  - travel < RA_UI_TAP_SLOP: a tap (or a hold, see text_area_event_cb);
 *  - RA_UI_TAP_SLOP .. RA_UI_SWIPE_MIN_PX: nothing at all (indev reset, so
 *    no click reaches the pressed widget);
 *  - >= RA_UI_SWIPE_MIN_PX within RA_UI_SWIPE_MAX_MS: a swipe along the
 *    dominant axis, from LVGL's gesture event or, for slow swipes LVGL does
 *    not recognise, from the release delta. Both use the real dx, dy. */
static void set_pressed_sentence(ra_ui_t *ui, int s);
static int press_page_changed(const ra_ui_t *ui);

/* A Contents bookmark row held still RA_UI_LONG_PRESS_MS asks to remove it
 * (once per press). */
static void bm_row_hold(ra_ui_t *ui)
{
    if(!ui->drawer_open || ui->sw.held) return;
    lv_obj_t *t = lv_indev_get_active_obj();
    for(int k = 0; k < ui->bm_built_count; k++) {
        if(t != ui->buttons[RA_UI_BTN_BOOKMARK_ROW0 + k]) continue;
        ui->sw.held = 1;
        set_bm_prompt(ui, k);
        break;
    }
}

static void root_event_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    lv_event_code_t code = lv_event_get_code(e);
    if(code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED &&
       code != LV_EVENT_PRESS_LOST && code != LV_EVENT_GESTURE) return;
    lv_indev_t *indev = lv_indev_active();
    if(indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    if(ui->drawer_open && ra_list_input(&ui->contents, code, p)) {
        ui->sw.done = 1;
        if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) ui->sw.down = 0;
        return;
    }
    switch(code) {
        case LV_EVENT_PRESSED:
            /* A press anywhere else ends a sentence's pressed tint that a
             * lost release (indev reset) may have left behind. */
            if(lv_event_get_target(e) != ui->text_area) set_pressed_sentence(ui, -1);
            /* Any touch dismisses the hints; a tap that did so does nothing
             * else (no seek under the card), a swipe still acts. */
            ui->sw.eaten = ui->hints != NULL;
            if(ui->hints) hints_seen(ui, RA_HINT_OVERLAY);
            if(ui->sheet_open && ui->sheet_timer) lv_timer_reset(ui->sheet_timer);
            ra_ui_show_pill(ui);
            ui->sw.down = 1;
            ui->sw.done = 0;
            ui->sw.held = 0;
            ui->sw.still = 0;
            ui->sw.long_tap = 0;
            ui->sw.page0 = 0;
            ui->sw.serial0 = ui->chapter_serial;
            ui->sw.in_col = lv_event_get_target(e) == ui->text_area;
            if(!ui->sw.in_col) {
                /* A finger on the bars or the drawer catches a fling too
                 * (the column catches its own presses). */
                motion_catch(ui, 0);
                ui->sw.scroll = 0;
                ui->sw.axis = 0;
                ui->sw.stopped = 0;
                ui->sw.at_press = ui->scroll;
            }
            ui->sw.x0 = ui->sw.x = p.x;
            ui->sw.y0 = ui->sw.y = p.y;
            ui->sw.moved = 0;
            ui->sw.t0 = lv_tick_get();
            ui->sw.list_top0 = list_at_top(ui);
            ui->sw.tr = 0;
            if(ra_trans_active()) ra_trans_abort();   /* a settle still running ends now */
            break;
        case LV_EVENT_PRESSING:
            if(ui->sw.down) {
                ui->sw.x = p.x;
                ui->sw.y = p.y;
                int32_t mx = p.x - ui->sw.x0, my = p.y - ui->sw.y0;
                if(mx < 0) mx = -mx;
                if(my < 0) my = -my;
                if(mx > ui->sw.moved) ui->sw.moved = mx;
                if(my > ui->sw.moved) ui->sw.moved = my;
                /* Still for RA_UI_LONG_PRESS_MS anywhere (margins, strip,
                 * top bar, Contents rows): a hold, so no swipe after it. */
                if(ui->sw.moved < RA_UI_TAP_SLOP && lv_tick_elaps(ui->sw.t0) >= RA_UI_LONG_PRESS_MS) {
                    ui->sw.still = 1;
                    bm_row_hold(ui);
                }
                if(!ui->sw.done) tr_track(ui, (int)(p.x - ui->sw.x0), (int)(p.y - ui->sw.y0));
            }
            break;
        case LV_EVENT_PRESS_LOST:
            ui->sw.down = 0;
            if(ui->sw.tr == 1 && ra_trans_dragging()) ra_trans_abort();
            ui->sw.tr = 2;
            break;
        case LV_EVENT_GESTURE: {
            if(!ui->sw.down || ui->sw.done || ui->sw.scroll) break;   /* F12: a column drag is no swipe */
            if(ui->sw.tr == 1 && ra_trans_dragging()) break;   /* the release decides */
            /* A hold (still RA_UI_LONG_PRESS_MS, acted or not) is never
             * followed by a swipe, and a swipe ends within
             * RA_UI_SWIPE_MAX_MS of the press: a flick after a long press
             * is not one, whatever the finger speed. */
            if(ui->sw.held || ui->sw.still || lv_tick_elaps(ui->sw.t0) > RA_UI_SWIPE_MAX_MS) {
                ui->sw.done = 1;
                lv_indev_wait_release(indev);
                break;
            }
            /* The current point, not the last PRESSING one: LVGL sends the
             * gesture on the read that crosses its threshold, one read after
             * sw.x was stored. */
            ui->sw.x = p.x;
            ui->sw.y = p.y;
            int dx = (int)(p.x - ui->sw.x0), dy = (int)(p.y - ui->sw.y0);
            int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
            if(ax < RA_UI_SWIPE_MIN_PX && ay < RA_UI_SWIPE_MIN_PX) break;   /* the release decides */
            /* A right swipe from the left edge that has not yet travelled
             * RA_UI_EDGE_TRAVEL is still becoming a Library (or close)
             * swipe: LVGL sends the gesture once, so let the release decide
             * with the whole travel instead of locking in a page turn. */
            if(dx > 0 && ax >= ay && ui->sw.x0 < RA_UI_EDGE_PX && ax < RA_UI_EDGE_TRAVEL) break;
            ui->sw.done = 1;
            lv_indev_wait_release(indev);
            on_swipe(ui, ui->sw.x0, ui->sw.y0, dx, dy, RA_UI_SWIPE_PATH_GESTURE, ui->sw.list_top0);
            break;
        }
        case LV_EVENT_RELEASED: {
            if(!ui->sw.down) break;
            ui->sw.down = 0;
            ra_ui_show_pill(ui);            /* 3 s from the finger leaving */
            if(ui->sw.done) break;
            int dx = (int)(p.x - ui->sw.x0);
            int dy = (int)(p.y - ui->sw.y0);
            if(tr_release(ui, indev, dx, dy)) break;        /* F11: may destroy ui */
            int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
            int moved = (int)ui->sw.moved;
            if(ax > moved) moved = ax;
            if(ay > moved) moved = ay;
            if(moved < RA_UI_TAP_SLOP) {
                /* Still, but held past RA_UI_LONG_PRESS_MS: a hold, not a
                 * tap. LVGL still sends CLICKED; the handlers drop it. */
                if(lv_tick_elaps(ui->sw.t0) >= RA_UI_LONG_PRESS_MS) {
                    ui->sw.long_tap = 1;
                    ui->sw.t_up = lv_tick_get();
                    /* Released on the first read past the hold time: no
                     * PRESSING read acted, so the hold acts now (a still
                     * press is a tap or a hold, never nothing). */
                    bm_row_hold(ui);
                }
                break;                                      /* a tap: let it click */
            }
            ui->sw.done = 1;
            lv_indev_reset(indev, NULL);                    /* never a click after a drag */
            if(ui->sw.held || ui->sw.still) break;          /* a hold: no swipe after it */
            if(lv_tick_elaps(ui->sw.t0) > RA_UI_SWIPE_MAX_MS) break;
            if(ax < RA_UI_SWIPE_MIN_PX && ay < RA_UI_SWIPE_MIN_PX) break;   /* dead band */
            on_swipe(ui, ui->sw.x0, ui->sw.y0, dx, dy, RA_UI_SWIPE_PATH_DELTA, ui->sw.list_top0);
            break;
        }
        default:
            break;
    }
}

/* ---- LVGL event callbacks ------------------------------------------------ */

/* The press that is ending was held past RA_UI_LONG_PRESS_MS (one use). */
static int take_long_tap(ra_ui_t *ui)
{
    if(!ui->sw.long_tap) return 0;
    ui->sw.long_tap = 0;
    return lv_tick_elaps(ui->sw.t_up) < 50;
}

/* The text under the finger moved (or the chapter changed) since it went
 * down. */
static int press_page_changed(const ra_ui_t *ui)
{
    return ui->sw.at_press != ui->scroll || ui->sw.serial0 != ui->chapter_serial;
}

static void set_pressed_sentence(ra_ui_t *ui, int s)
{
    if(s < 0) ui->press_cand = -1;   /* whatever ends the tint ends the press's claim to it */
    if(ui->pressed_sentence == s) return;
    ui->pressed_sentence = s;
    apply_highlight(ui);
}

/* ---- Column drag (F12) ----------------------------------------------------- */

static void drag_move(ra_ui_t *ui, int32_t y)
{
    scroll_set(ui, ra_scroll_drag(&ui->sw.track, y, ui->scroll_max, !lead_low()));
}

static void drag_begin(ra_ui_t *ui, int32_t y)
{
    ui->sw.scroll = 1;
    set_pressed_sentence(ui, -1);
    motion_stop(ui);
    ep_begin(ui, RA_UI_SCROLL_FINGER);
    ui->scroll_stats.drags++;
    layers_scrolled(ui);
    /* A column that cannot scroll only rubber-bands and comes back: that
     * is no scrolling away, so follow carries on. */
    if(ui->scroll_max > 0) pause_follow(ui);
    refresh_strip(ui);
    drag_move(ui, y);
}

/* The finger lifted off a drag: fling on, bounce back, or settle. */
static void drag_release(ra_ui_t *ui)
{
    ui->sw.scroll = 0;
    uint32_t age = ra_scroll_lift_age(&ui->sw.track);
    if(ui->scroll < 0 || ui->scroll > ui->scroll_max) bounce_back(ui);
    else if(!lead_low() && ra_scroll_release(&ui->sw.track, ui->scroll, ui->scroll_max)) {
        ui->scroll_stats.flings++;
        motion_start(ui, MO_FLING);
    }
    else {
        settle_rest(ui);
        return;
    }
    if(ui->mo.timer && age) {
        ui->mo.t_last -= age;
        if(ui->mo.mode == MO_ANIM) ui->mo.an_t0 -= age;
        mo_timer_cb(ui->mo.timer);
    }
}

/* The text column: tap by y (7.3), the pressed tint, the 600 ms hold, and
 * (F12) the vertical drag that scrolls the column. */
/* ---- F5 footnote sheet -----------------------------------------------------
 * A tap on a footnote marker raises a small sheet over the bottom of the
 * page with the note text; the page stays where it is (no navigation). Any
 * tap (on the sheet or the dimmed page) or Back closes it. Made on first
 * use and then only hidden, so a closed sheet costs nothing; it is static
 * while open (no timer, no animation). */
#define NOTE_PAD        16
#define NOTE_TITLE_H    22
#define NOTE_MAX_H      (geo.h - 120)
#define NOTE_RADIUS     12

static void note_event_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui != NULL && lv_event_get_code(e) == LV_EVENT_CLICKED) ra_ui_close_note(ui);
}

/* An L3 sheet (depth-system.md): the lit edge on the side facing the page,
 * the baked sheet body. Drawn only when LVGL redraws it (opening). */
static void note_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    ra_ui_t *ui = lv_event_get_user_data(e);
    int top = ui != NULL && ui->note_top;
    if(lv_event_get_code(e) == LV_EVENT_REFR_EXT_DRAW_SIZE) {
        lv_event_set_ext_draw_size(e, ra_comp_reach(RA_E3, RA_R_XL, RA_CORNER_TL | RA_CORNER_TR, 0));
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    /* E3 r20, rounded on the side facing the page */
    ra_comp_draw_body(layer, &a, RA_E3, RA_R_XL, RA_C_SHEET, top ? (RA_CORNER_BL | RA_CORNER_BR) : (RA_CORNER_TL | RA_CORNER_TR));
}

static void note_build(ra_ui_t *ui)
{
    if(ui->note_scrim != NULL) return;
    lv_obj_t *s = lv_obj_create(ui->root);
    lv_obj_remove_style_all(s);
    lv_obj_set_pos(s, 0, 0);
    lv_obj_set_size(s, geo.w, geo.h);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s, RA_DEPTH_DIM_OPA, 0);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s, note_event_cb, LV_EVENT_CLICKED, ui);
    lv_obj_t *sh = lv_obj_create(s);
    lv_obj_remove_style_all(sh);
    lv_obj_set_width(sh, geo.w);
    lv_obj_add_event_cb(sh, note_draw_cb, LV_EVENT_DRAW_MAIN_BEGIN, ui);
    lv_obj_add_event_cb(sh, note_draw_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, ui);
    lv_obj_remove_flag(sh, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(sh, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(sh, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_t *t = lv_label_create(sh);
    lv_obj_remove_style_all(t);
    lv_obj_set_pos(t, NOTE_PAD, 12);
    lv_obj_set_style_text_font(t, ra_font_ui, 0);
    lv_obj_set_style_text_color(t, HEX(COL_ACCENT), 0);
    lv_obj_t *b = lv_label_create(sh);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, NOTE_PAD, 12 + NOTE_TITLE_H);
    lv_obj_set_width(b, geo.w - 2 * NOTE_PAD);
    lv_label_set_long_mode(b, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(b, ra_font_body, 0);
    lv_obj_set_style_text_line_space(b, RA_UI_TEXT_LINE_SPACE, 0);
    lv_obj_set_style_text_color(b, HEX(COL_INK_BODY), 0);
    ui->note_scrim = s;
    ui->note_sheet = sh;
    ui->note_title = t;
    ui->note_body = b;
}

int ra_ui_open_note(ra_ui_t *ui, int note)
{
    const char *label, *text;
    if(ui == NULL || !ra_rich_note(ui->rich, note, &label, &text)) return 0;
    note_build(ui);
    char title[32];
    int ll = 0;
    while(label[ll] && label[ll] != '\t' && ll < 8) ll++;
    lv_snprintf(title, sizeof title, "Note %.*s", ll, label);
    lv_label_set_text(ui->note_title, title);
    lv_label_set_text(ui->note_body, text);
    lv_obj_set_style_text_font(ui->note_body, ra_font_body, 0);
    lv_point_t sz;
    lv_text_get_size(&sz, text, ra_font_body, 0, RA_UI_TEXT_LINE_SPACE, geo.w - 2 * NOTE_PAD, LV_TEXT_FLAG_NONE);
    int body_h = sz.y;
    int h = 12 + NOTE_TITLE_H + body_h + NOTE_PAD + 8;
    if(h > NOTE_MAX_H) {
        h = NOTE_MAX_H;
        body_h = h - (12 + NOTE_TITLE_H + NOTE_PAD + 8);
    }
    lv_obj_set_height(ui->note_body, body_h);
    /* Bottom by default; from the top when it would cover the marker that
     * opened it, so the note never hides the line it belongs to. */
    ui->note_top = ui->note_from_y > geo.h - h - 12;
    lv_obj_set_height(ui->note_sheet, h);
    lv_obj_set_pos(ui->note_sheet, 0, ui->note_top ? 0 : geo.h - h);
    lv_obj_refresh_ext_draw_size(ui->note_sheet);
    lv_obj_move_foreground(ui->note_scrim);
    lv_obj_remove_flag(ui->note_scrim, LV_OBJ_FLAG_HIDDEN);
    ui->note_open = note;
    ui->stat_note_opens++;
    ui_status(ui, "footnote opened");
    return 1;
}

void ra_ui_close_note(ra_ui_t *ui)
{
    if(ui == NULL || !ui->note_open) return;
    ui->note_open = 0;
    if(ui->note_scrim) lv_obj_add_flag(ui->note_scrim, LV_OBJ_FLAG_HIDDEN);
    ui_status(ui, "footnote closed");
}

int ra_ui_note_open(const ra_ui_t *ui) { return ui ? ui->note_open : 0; }
lv_obj_t *ra_ui_note_sheet(const ra_ui_t *ui) { return ui ? ui->note_sheet : NULL; }
uint32_t ra_ui_note_opens(const ra_ui_t *ui) { return ui ? ui->stat_note_opens : 0; }

/* Screen point of footnote marker k of a bound sentence (its glyph centre). */
int ra_ui_note_marker_point(const ra_ui_t *ui, int sentence, int k, lv_point_t *out, int *note)
{
    if(ui == NULL || out == NULL || k < 0 || row_count(ui) <= 0) return 0;
    /* Marker k of the sentence, counted over its lines in view, top first. */
    int a = sent_first_item(ui, sentence), b = sent_last_item(ui, sentence), seen = 0;
    for(int it = a; it <= b; it++) {
        const flow_line_t *L = line_of_item(ui, it);
        if(L == NULL) continue;
        for(int m = 0; m < L->nm; m++) {
            if(L->mk[m].s != sentence) continue;
            if(seen++ != k) continue;
            lv_area_t cc;
            line_screen_box(ui, L, &cc);
            out->x = cc.x1 + L->tx + L->mk[m].x + 3;
            out->y = cc.y1 + L->ty + lv_font_get_line_height(L->font) / 3;
            if(note) *note = L->mk[m].note;
            return 1;
        }
    }
    return 0;
}

/* A tap within reach of a footnote marker opens its note (the hit box is
 * 32 x (line + 16) px around the small raised label). */
static int note_hit(ra_ui_t *ui, int x, int y)
{
    if(ui->rich == NULL || ui->rich->notes == 0) return 0;
    int s = ra_ui_column_hit_xy(ui, x, y);
    if(s < 0 || row_count(ui) <= 0) return 0;
    /* The markers of every sentence on the lines around the finger. */
    for(int d = -1; d <= 1; d++) {
        int cand = s + d;
        if(cand < 0 || cand >= row_count(ui) || !ra_rich_has(ui->rich, cand)) continue;
        for(int k = 0; k < RA_RICH_MAX_REFS; k++) {
            lv_point_t p;
            int note = 0;
            if(!ra_ui_note_marker_point(ui, cand, k, &p, &note)) break;
            int dx = x - p.x, dy = y - p.y;
            if(dx < 0) dx = -dx;
            if(dy < 0) dy = -dy;
            if(dx <= 16 && dy <= 18) {
                ui->note_from_y = p.y;
                int ok = ra_ui_open_note(ui, note);
                ui->note_from_y = 0;
                return ok;
            }
        }
    }
    return 0;
}

static void text_area_event_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if(code == LV_EVENT_PRESSED) {
        if(indev == NULL) return;
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        ui->sw.scroll = 0;
        ui->sw.axis = 0;
        ui->sw.stopped = 0;
        if(ui->mo.mode == MO_FLING || (ui->mo.mode == MO_ANIM && ui->mo.an_kind == RA_UI_SCROLL_FINGER)) {
            /* A finger on a moving column stops it where it is: that press
             * is never a tap (it may still hold or drag on). */
            motion_stop(ui);
            ui->sw.stopped = 1;
            ui->scroll_stats.catches++;
        }
        else if(ui->mo.mode == MO_ANIM) {
            /* A follow glide stops where it is: the text under the finger is
             * the text the reader touched, and it stays there (follow waits
             * while the finger is on the column). Snapping to the glide's end
             * would move other text under the finger before the press is
             * recorded, and the tap would seek that. */
            motion_stop(ui);
            ep_end(ui);
        }
        ui->sw.at_press = ui->scroll;
        ra_scroll_press(&ui->sw.track, ui->scroll, p.y);
        /* The tint waits for the press to settle (ra_widgets.h, delayed
         * press): a scroll that starts on a sentence never flashes it. */
        set_pressed_sentence(ui, -1);
        if(!ui->sw.stopped) ui->press_cand = ra_ui_column_hit_xy(ui, (int)p.x, (int)p.y);
    }
    else if(code == LV_EVENT_PRESSING) {
        lv_point_t p = { 0, 0 };
        if(indev != NULL) lv_indev_get_point(indev, &p);
        if(ui->sw.scroll) {
            drag_move(ui, p.y);
            return;
        }
        /* The column gets PRESSING before it bubbles to the root tracker,
         * so measure this read's travel here instead of reading sw.moved. */
        int32_t moved = ui->sw.moved;
        int32_t mx = p.x - ui->sw.x0, my = p.y - ui->sw.y0;
        if(mx < 0) mx = -mx;
        if(my < 0) my = -my;
        if(indev != NULL) {
            if(mx > moved) moved = mx;
            if(my > moved) moved = my;
        }
        if(ui->press_cand >= 0 && ui->pressed_sentence < 0 && moved < RA_UI_TAP_SLOP && !ui->sw.held &&
           ra_w_press_settled(ui->sw.t0, (int)moved) && !press_page_changed(ui))
            set_pressed_sentence(ui, ui->press_cand);
        if(moved >= RA_UI_TAP_SLOP) {
            set_pressed_sentence(ui, -1);
            /* Up or down past the slop: the column follows the finger. A
             * hold that fired, or a sideways move (left-edge Library), never
             * scrolls. */
            if(ui->sw.axis || indev == NULL) return;
            ui->sw.axis = 1;                 /* decided once, at the slop */
            /* A pull down that starts in the top edge zone is Settings,
             * not a scroll (the root tracker takes it). */
            int top_pull = ui->sw.y0 < RA_UI_TOP_EDGE_PX && p.y > ui->sw.y0;
            if(ui->sw.down && !ui->sw.held && !ui->sw.still && !ui->sw.done && !top_pull &&
               my >= mx && row_count(ui) > 0 && !ui_panel(ui) && !ui->sheet_open)
                drag_begin(ui, p.y);
            return;
        }
        if(!ui->sw.held && !ui->sw.eaten && ui->sw.down && lv_tick_elaps(ui->sw.t0) >= RA_UI_LONG_PRESS_MS) {
            ui->sw.held = 1;
            set_pressed_sentence(ui, -1);
            /* Text that moved under the finger (a follow jump) is not the
             * text that was pressed: no bookmark at all. */
            if(!press_page_changed(ui)) {
                int s = ra_ui_column_hit_xy(ui, (int)ui->sw.x0, (int)ui->sw.y0);
                if(s >= 0) ra_ui_on_hold_sentence(ui, s);
            }
        }
    }
    else if(code == LV_EVENT_RELEASED) {
        set_pressed_sentence(ui, -1);
        if(ui->sw.scroll) {
            ui->sw.done = 1;
            if(indev != NULL) lv_indev_reset(indev, NULL);       /* never a click after a drag */
            drag_release(ui);
            return;
        }
        if(ui->scroll < 0 || ui->scroll > ui->scroll_max) bounce_back(ui);   /* a caught bounce */
        else if(ui->sw.stopped && ui->mo.mode == MO_NONE) settle(ui);
        /* Still and released on the first read at or past the hold time:
         * no PRESSING read fired the hold, and the release makes the press
         * a long tap (CLICKED dropped), so the hold acts here. */
        if(indev != NULL && !ui->sw.held && !ui->sw.eaten && ui->sw.down && lv_tick_elaps(ui->sw.t0) >= RA_UI_LONG_PRESS_MS) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            int32_t moved = ui->sw.moved;
            int32_t mx = p.x - ui->sw.x0, my = p.y - ui->sw.y0;
            if(mx < 0) mx = -mx;
            if(my < 0) my = -my;
            if(mx > moved) moved = mx;
            if(my > moved) moved = my;
            if(moved < RA_UI_TAP_SLOP) {
                ui->sw.held = 1;
                if(!press_page_changed(ui)) {
                    int s = ra_ui_column_hit_xy(ui, (int)ui->sw.x0, (int)ui->sw.y0);
                    if(s >= 0) ra_ui_on_hold_sentence(ui, s);
                }
            }
        }
    }
    else if(code == LV_EVENT_PRESS_LOST) {
        set_pressed_sentence(ui, -1);
        if(ui->sw.scroll) {
            ui->sw.scroll = 0;
            if(ui->scroll < 0 || ui->scroll > ui->scroll_max) bounce_back(ui);
            else settle(ui);
        }
    }
    else if(code == LV_EVENT_CLICKED) {
        if(ui->sw.held) {               /* the hold already acted */
            ui->sw.held = 0;
            return;
        }
        int y = indev ? (int)ui->sw.y0 : -1;
        if(y < 0) return;
        if(take_long_tap(ui)) return;
        if(ui->sw.eaten) {              /* that tap dismissed the hints */
            ui->sw.eaten = 0;
            ui_status(ui, "tap dismissed the hints");
            return;
        }
        if(ui->sw.stopped) {            /* that press caught a moving column */
            ui_status(ui, "tap dropped: it stopped a scroll");
            return;
        }
        if(press_page_changed(ui)) {    /* the text moved under the finger */
            ui_status(ui, "tap dropped: the text moved under the finger");
            return;
        }
        if(note_hit(ui, (int)ui->sw.x0, y)) return;
        ra_ui_on_column_tap_xy(ui, (int)ui->sw.x0, y);
    }
}

/* A tap on the pill: "Back to where I was" jumps back, "Resumed" plays. */
static void strip_action(ra_ui_t *ui)
{
    int st = ui->strip_state == RA_UI_STRIP_NOTICE ? ui->strip_under : ui->strip_state;
    switch(st) {
        case RA_UI_STRIP_BACK_TO: jump_back(ui); break;
        case RA_UI_STRIP_BROWSING: ra_ui_follow(ui); break;
        case RA_UI_STRIP_RESUMED:
            clear_resumed(ui);
            if(!ui->st.playing) ra_ui_on_play_pause(ui);
            else ra_ui_refresh(ui);
            break;
        default: break;
    }
}

static void ui_command(ra_ui_t *ui, int id);

static void btn_event_cb(lv_event_t *e)
{
    btn_ctx_t *bc = lv_event_get_user_data(e);
    if(bc == NULL || bc->ui == NULL) return;
    ra_ui_t *ui = bc->ui;
    int id = bc->id;
    ui->chrome_tick = lv_tick_get();

    if(ui->drawer_open && ui->sw.held) {   /* a bookmark-row hold, not a tap */
        ui->sw.held = 0;
        return;
    }
    if(take_long_tap(ui)) {                /* held 600 ms: a hold is never a tap */
        ui_status(ui, "hold on a control ignored");
        return;
    }
    if(ui->sw.eaten) {                     /* the tap dismissed the hints */
        ui->sw.eaten = 0;
        return;
    }
    ui_command(ui, id);
}

void ra_ui_command(ra_ui_t *ui, int id)
{
    if(ui == NULL || id < 0 || id >= RA_UI_BTN_COUNT) return;
    ui->chrome_tick = lv_tick_get();
    ui_command(ui, id);
}

static void ui_command(ra_ui_t *ui, int id)
{
    if(ui->bm_prompt >= 0 && !(id >= RA_UI_BTN_BOOKMARK_ROW0 && id < RA_UI_BTN_BOOKMARK_TAG0)) set_bm_prompt(ui, -1);
    if(id >= RA_UI_BTN_CHAPTER_BASE) {
        if(ui->drawer_open) ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_PUSH, sw_chapter, id - RA_UI_BTN_CHAPTER_BASE);
        else ra_ui_on_chapter_button(ui, id - RA_UI_BTN_CHAPTER_BASE);
        return;
    }
    if(id >= RA_UI_BTN_FIGURE_ROW0) {
        int k = id - RA_UI_BTN_FIGURE_ROW0;
        ui_status(ui, "contents figure");
        if(ui->cbs.open_book_figure) ui_play(ui, RA_TR_LIBRARY, RA_TR_PLAY_PUSH, sw_book_figure, k);
        return;
    }
    if(id >= RA_UI_BTN_BOOKMARK_TAG0) {
        ra_ui_on_bookmark_tag(ui, id - RA_UI_BTN_BOOKMARK_TAG0);
        return;
    }
    if(id >= RA_UI_BTN_BOOKMARK_ROW0) {
        int k = id - RA_UI_BTN_BOOKMARK_ROW0;
        if(ui->bm_prompt >= 0 && ui->bm_prompt != k) { set_bm_prompt(ui, -1); return; }
        lv_indev_t *in = lv_indev_active();
        if(ui->bm_prompt == k) {
            /* Delete revealed: a tap on it removes, a tap on the rest of
             * the row keeps the bookmark (a command without a pointer, a
             * key or a test, is the Delete). */
            int on_del = 1;
            if(in && k < RA_UI_MAX_BOOKMARKS && ui->brow[k].del) {
                lv_point_t p;
                lv_indev_get_point(in, &p);
                lv_area_t a;
                lv_obj_get_coords(ui->brow[k].del, &a);
                on_del = p.x >= a.x1;
            }
            if(on_del) on_bookmark_row(ui, k);
            else {
                ui_status(ui, "bookmark: kept");
                set_bm_prompt(ui, -1);
            }
            return;
        }
        if(in && ui->bm_prompt < 0 && ui->drawer_open && k < RA_UI_MAX_BOOKMARKS && ui->brow[k].chip) {
            lv_point_t p;
            lv_indev_get_point(in, &p);
            lv_area_t a;
            lv_obj_get_coords(ui->brow[k].chip, &a);
            if(p.x >= a.x1) { ra_ui_on_bookmark_tag(ui, k); return; }   /* the note chip */
        }
        if(ui->bm_prompt == k || !ui->drawer_open) on_bookmark_row(ui, k);   /* the delete stays put */
        else ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_PUSH, sw_bookmark, k);
        return;
    }
    switch(id) {
        case RA_UI_BTN_DRAWER_TOGGLE:
            ui_play(ui, RA_TR_CONTENTS, ui->drawer_open ? RA_TR_PLAY_PUSH : RA_TR_PLAY_BACK, sw_drawer, !ui->drawer_open);
            break;
        case RA_UI_BTN_BOOKMARK_LIST:      /* the drawer's Bookmarks row: Contents at Bookmarks */
            if(!ui->drawer_open) ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_BACK, sw_drawer, 2);
            break;
        case RA_UI_BTN_DRAWER_DONE:
            if(ui->drawer_open) ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_PUSH, sw_drawer, 0);
            break;
        case RA_UI_BTN_LIBRARY:
            ui_play(ui, RA_TR_LIBRARY, RA_TR_PLAY_BACK, sw_library, 0);   /* may destroy ui */
            break;
        case RA_UI_BTN_STRIP_A:
        case RA_UI_BTN_PLAY_PAUSE:
            /* A tap on play/pause while the spoken sentence is on this page
             * also rejoins it (no seek). */
            if(!ui->st.follow && ui->st.audio_ok && !ui->strip_follow) ra_state_follow_now(&ui->st);
            ra_ui_on_play_pause(ui);
            break;
        case RA_UI_BTN_STRIP:
        case RA_UI_BTN_FOLLOW:
            /* The state bar: glide back to the voice while browsing, else
             * the drawer (Rev 4: it never plays or pauses by itself). */
            if(ui->strip_follow) {
                ra_ui_follow(ui);
                ui->follow_tap_t = lv_tick_get();
                ui->follow_tap = 1;
            }
            /* One gesture, one action: a quick second tap on the bar that
             * just glided back is part of that tap, not a drawer tap. */
            else if(ui->follow_tap && lv_tick_elaps(ui->follow_tap_t) < RA_UI_STRIP_REPEAT_MS) {
                ui->follow_tap = 0;
                ui_status(ui, "strip tap dropped: the second tap of a follow");
            }
            else {
                ui->follow_tap = 0;
                sheet_play(ui, 1);
            }
            break;
        case RA_UI_BTN_SETTINGS:
            if(!ui->settings_open) ui_play(ui, RA_TR_SETTINGS, RA_TR_PLAY_BACK, sw_settings, 1);
            break;
        case RA_UI_BTN_SETTINGS_DONE:
            if(ui->settings_open) ui_play(ui, RA_TR_SETTINGS, RA_TR_PLAY_PUSH, sw_settings, 0);
            break;
        case RA_UI_BTN_REWIND15:
            ra_ui_on_rewind15(ui);
            break;
        case RA_UI_BTN_BOOKMARK:
            ra_ui_on_bookmark(ui);
            break;
        case RA_UI_BTN_SEARCH:
            if(!ui->search) ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_BACK, sw_search_open, 0);
            break;
        default:
            if(id >= RA_UI_BTN_SET_LIGHT && id <= RA_UI_BTN_SET_ACCENT_INDIGO) {
                int what, value;
                ra_setpanel_segment_choice(id - RA_UI_BTN_SET_LIGHT, &what, &value);
                ra_ui_choose_setting(ui, what, value);
            }
            break;
    }
}

static void sentence_event_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    lv_obj_t *target = lv_event_get_target(e);
    if(ui == NULL || target == NULL) return;
    int sentence = (int)(intptr_t)lv_obj_get_user_data(target);
    ra_ui_on_tap_sentence(ui, sentence);
}

static void line_click_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    flow_line_t *L = lv_obj_get_user_data(lv_event_get_target(e));
    if(ui == NULL || L == NULL || L->item < 0 || L->np <= 0) return;
    ra_ui_on_tap_sentence(ui, L->pc[0].s);
}

/* ---- Search and bookmark notes ------------------------------------------- */

static const void *sx_index(void *ctx, uint32_t *len)
{
    ra_ui_t *ui = ctx;
    return ui->cbs.search_index ? ui->cbs.search_index(ui->cbs.ctx, len) : NULL;
}

static void sx_release(void *ctx)
{
    ra_ui_t *ui = ctx;
    if(ui->cbs.search_release) ui->cbs.search_release(ui->cbs.ctx);
}

static int sx_line(void *ctx, int ch, int line, char *buf, int cap)
{
    ra_ui_t *ui = ctx;
    return ui->cbs.line_text ? ui->cbs.line_text(ui->cbs.ctx, ch, line, buf, cap) : -1;
}

static const char *sx_title(void *ctx, int ch)
{
    ra_ui_t *ui = ctx;
    return ui->cbs.chapter_title ? ui->cbs.chapter_title(ui->cbs.ctx, ch) : NULL;
}

/* Search opens, closes and jumps with the slide like Contents does (the
 * drawer's Search row: the reader slides up off it; the left-edge swipe:
 * the reader comes back down over it; a chosen line: in like a chapter). */
static int sw_search_jump(void *ctx)
{
    ra_ui_t *ui = ctx;
    ra_ui_search_jump(ui, ui->sx_ch, ui->sx_line, ui->sx_key);
    return ui->search == NULL;
}

static void sx_chose(void *ctx, int ch, int line, const char *key)
{
    ra_ui_t *ui = ctx;
    ui->sx_ch = ch;
    ui->sx_line = line;
    lv_strlcpy(ui->sx_key, key ? key : "", sizeof(ui->sx_key));   /* the row goes with the panel */
    ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_PUSH, sw_search_jump, 0);
}

static int sw_search_close(void *ctx)
{
    ra_ui_t *ui = ctx;
    ra_ui_close_search(ui);
    return ui->search == NULL;
}

static void sx_close(void *ctx)
{
    ra_ui_t *ui = ctx;
    if(ui && ui->search) ui_play(ui, RA_TR_CONTENTS, RA_TR_PLAY_PUSH, sw_search_close, 0);
}

static int sw_search_open(void *ctx)
{
    ra_ui_t *ui = ctx;
    ra_ui_open_search(ui);
    return ui->search != NULL;
}

void ra_ui_open_search(ra_ui_t *ui)
{
    if(ui == NULL || ui->search != NULL || ui->root == NULL) return;
    if(ui->sheet_open) sheet_show(ui, 0);
    ra_search_cbs_t c;
    lv_memzero(&c, sizeof(c));
    c.ctx = ui;
    c.index_acquire = sx_index;
    c.index_release = sx_release;
    c.line_text = sx_line;
    c.chapter_title = sx_title;
    c.chose = sx_chose;
    c.close = sx_close;
    set_pressed_sentence(ui, -1);
    ui->search = ra_search_open(ui->root, &c);
    ui_status(ui, ui->search ? "search open" : "search: no memory");
}

void ra_ui_close_search(ra_ui_t *ui)
{
    if(ui == NULL || ui->search == NULL) return;
    ra_search_close(ui->search);
    ui->search = NULL;
    ui_status(ui, "search closed");
}

struct ra_search *ra_ui_search(const ra_ui_t *ui) { return ui ? ui->search : NULL; }
int ra_ui_search_last_hit(const ra_ui_t *ui) { return ui ? ui->sj_hit : -1; }

/* The view's sentence for a file line: the index counts every non-empty
 * line, a view that drops figure markers (Figures off) has fewer, so look
 * back from line for the text the result showed. */
static int search_resolve(const ra_ui_t *ui, int line, const char *key)
{
    int n = row_count(ui);
    if(n <= 0) return -1;
    int s = line < n ? line : n - 1;
    int kl = key ? (int)lv_strlen(key) : 0;
    if(kl == 0) return s;
    for(int d = 0; d <= 64 && s - d >= 0; d++) {
        const char *t = ui->texts[s - d];
        if(t && lv_strncmp(t, key, (size_t)kl) == 0) return s - d;
    }
    return s;
}

static int search_apply(ra_ui_t *ui)
{
    if(!ui->sj_pending || current_chapter(ui) != ui->sj_ch || row_count(ui) <= 0) return -1;
    ui->sj_pending = 0;
    int s = search_resolve(ui, ui->sj_line, ui->sj_key);
    ui->sj_hit = s;
    if(s < 0) return -1;
    int32_t target = 0;
    if(ui->st.audio_ok && ra_state_tap_sentence(&ui->st, s, &target)) {
        /* Narrated: seek there; follow glides (near) or jumps (far). */
        drop_notice(ui);
        ui->paused_by_scroll = 0;
        ui->seek_target = s;
        ra_ui_refresh(ui);
        if(ui->cbs.seek) ui->cbs.seek(ui->cbs.ctx, target);
        ui_status(ui, "search: seek to result");
    }
    else {
        ra_ui_scroll_to_sentence(ui, s);
        ra_ui_set_notice(ui, "Not narrated");
        ui_status(ui, "search: result shown (not narrated)");
    }
    return s;
}

int ra_ui_search_jump(ra_ui_t *ui, int chapter, int line, const char *key)
{
    if(ui == NULL || chapter < 0 || line < 0) return -1;
    ra_ui_close_search(ui);
    if(ui->drawer_open) ra_ui_set_drawer_open(ui, 0);
    if(ui->sheet_open) sheet_show(ui, 0);
    ui->sj_pending = 1;
    ui->sj_ch = chapter;
    ui->sj_line = line;
    ui->sj_hit = -1;
    lv_strlcpy(ui->sj_key, key ? key : "", sizeof(ui->sj_key));
    int cur = current_chapter(ui);
    if(cur >= 0) ra_ui_mark_jump(ui, cur, ui->st.media_ms);    /* "Back to where I was" */
    if(chapter != cur && ui->cbs.switch_chapter) {
        int back = ui->back_ch;
        int32_t back_ms = ui->back_ms;
        ra_ui_set_chapter_loading(ui, chapter);
        ui->cbs.switch_chapter(ui->cbs.ctx, chapter);
        ra_ui_set_chapter_loading(ui, -1);
        ui->back_ch = back;
        ui->back_ms = back_ms;
    }
    if(!ui->sj_pending) return ui->sj_hit;   /* applied when the chapter bound */
    return search_apply(ui);
}

static const char *const TAG_NAMES[RA_UI_TAG_COUNT] = { "", "Quote", "Idea", "Check", "Reread" };

const char *ra_ui_tag_name(int tag)
{
    return (tag > 0 && tag < RA_UI_TAG_COUNT) ? TAG_NAMES[tag] : "";
}

int ra_ui_set_bookmark_tag(ra_ui_t *ui, int k, int tag)
{
    if(ui == NULL || k < 0 || k >= ui->bm_count) return -1;
    if(tag < 0 || tag >= RA_UI_TAG_COUNT) tag = RA_UI_TAG_NONE;
    if(ui->bm[k].tag == tag) return 0;
    ui->bm[k].tag = (uint8_t)tag;
    if(k < ui->bm_built_count) style_tag_chip(ui, k);    /* in place: no rebuild */
    if(ui->cbs.bookmarks_changed) ui->cbs.bookmarks_changed(ui->cbs.ctx);
    ui_status(ui, "bookmark note");
    return 0;
}

void ra_ui_on_bookmark_tag(ra_ui_t *ui, int k)
{
    if(ui == NULL || k < 0 || k >= ui->bm_count) return;
    ra_ui_set_bookmark_tag(ui, k, (ui->bm[k].tag + 1) % RA_UI_TAG_COUNT);
}

int ra_ui_bookmarks_export(const ra_ui_t *ui, char *buf, int cap)
{
    if(ui == NULL || buf == NULL || cap < 64) return -1;
    int n = (int)lv_snprintf(buf, (uint32_t)cap, "%s\nBookmarks and notes (ReadAlong)\n",
                             ui->book_title[0] ? ui->book_title : "Book");
    if(n >= cap) return -1;
    if(ui->bm_count == 0) {
        int w = (int)lv_snprintf(buf + n, (uint32_t)(cap - n), "\nNo bookmarks.\n");
        return n + w < cap ? n + w : -1;
    }
    for(int k = 0; k < ui->bm_count; k++) {
        const ra_ui_bookmark_t *b = &ui->bm[k];
        char tb[16];
        fmt_clock(tb, sizeof(tb), b->ms);
        const char *title = ui->cbs.chapter_title ? ui->cbs.chapter_title(ui->cbs.ctx, b->chapter) : NULL;
        char s[sizeof(b->snippet)];
        lv_strlcpy(s, b->snippet, sizeof(s));
        for(char *p = s; *p; p++) if(*p == '\n' || *p == '\r') *p = ' ';
        int w = (int)lv_snprintf(buf + n, (uint32_t)(cap - n), "\n%d. Ch %d%s%s \xC2\xB7 %s\n%s%s%s%s\n", k + 1,
                                 (int)b->chapter + 1, title && title[0] ? " \xC2\xB7 " : "", title ? title : "", tb,
                                 b->tag ? "[" : "", ra_ui_tag_name(b->tag), b->tag ? "] " : "", s);
        if(w <= 0 || n + w >= cap) return -1;
        n += w;
    }
    return n;
}

/* ---- Introspection ------------------------------------------------------- */

const ra_state_t *ra_ui_state(const ra_ui_t *ui) { return ui ? &ui->st : NULL; }
lv_obj_t *ra_ui_button(ra_ui_t *ui, int button_id) { return ui ? find_button(ui, button_id) : NULL; }

lv_obj_t *ra_ui_sentence_widget(ra_ui_t *ui, int sentence)
{
    if(ui == NULL) return NULL;
    int i = label_index_of(ui, sentence);
    if(i >= 0) return ui->page_labels[i].obj;
    if(row_count(ui) <= 0 || sentence < 0 || sentence >= row_count(ui)) return NULL;
    int a = sent_first_item(ui, sentence), b = sent_last_item(ui, sentence);
    for(int k = a; k <= b; k++) {
        flow_line_t *L = line_of_item(ui, k);
        if(L) return L->obj;
    }
    return NULL;
}

/* Sentences with text in view (a piece on a live line or a block row). */
static int sentences_live(const ra_ui_t *ui)
{
    if(ui == NULL || row_count(ui) <= 0) return 0;
    int n = 0, last = -1;
    for(int s = 0; s < row_count(ui); s++) {
        int a = sent_first_item(ui, s), b = sent_last_item(ui, s), on = label_index_of(ui, s) >= 0;
        for(int k = a; k <= b && !on; k++) on = line_of_item(ui, k) != NULL;
        if(on) { n++; last = s; }
        else if(last >= 0) break;
    }
    return n;
}
int ra_ui_sentence_widget_count(const ra_ui_t *ui) { return sentences_live(ui); }
int ra_ui_page_sentence_count(const ra_ui_t *ui) { return sentences_live(ui); }

int ra_ui_sentence_runs(const ra_ui_t *ui, int s, lv_area_t *out, int cap)
{
    if(ui == NULL || out == NULL || cap <= 0 || row_count(ui) <= 0 || s < 0 || s >= row_count(ui)) return 0;
    int a = sent_first_item(ui, s), b = sent_last_item(ui, s), n = 0;
    for(int k = a; k <= b && n < cap; k++) {
        const flow_line_t *L = line_of_item(ui, k);
        const line_piece_t *pc = L ? line_piece(L, s) : NULL;
        if(pc == NULL) continue;
        lv_area_t c;
        line_screen_box(ui, L, &c);
        int lh = lv_font_get_line_height(L->font);
        out[n].x1 = c.x1 + L->tx + pc->x0;
        out[n].x2 = c.x1 + L->tx + pc->x1 - 1;
        out[n].y1 = c.y1 + L->ty;
        out[n].y2 = c.y1 + L->ty + lh - 1;
        n++;
    }
    return n;
}

int ra_ui_sentence_shown(const ra_ui_t *ui, int s, char *buf, int cap)
{
    if(buf == NULL || cap <= 0) return -1;
    buf[0] = 0;
    if(ui == NULL || row_count(ui) <= 0 || s < 0 || s >= row_count(ui)) return -1;
    int a = sent_first_item(ui, s), b = sent_last_item(ui, s), n = 0, pieces = 0;
    uint32_t want = 0;
    for(int k = a; k <= b; k++) {
        const flow_line_t *L = line_of_item(ui, k);
        const line_piece_t *pc = L ? line_piece(L, s) : NULL;
        if(pc == NULL) return -1;                  /* a line of it is out of view */
        if(pc->p0 != want) return -1;              /* the pieces must cover it in order */
        want = pc->p1;
        if(n + pc->len + 1 > cap) return -1;
        lv_memcpy(buf + n, L->text + pc->at, pc->len);
        n += pc->len;
        buf[n] = 0;
        pieces++;
    }
    return pieces;
}

int ra_ui_sentence_look(const ra_ui_t *ui, int s, uint32_t *tint, uint32_t *ink, const lv_font_t **font)
{
    if(ui == NULL || row_count(ui) <= 0 || s < 0 || s >= row_count(ui)) return 0;
    int li = row_grp(ui, s) ? label_index_of(ui, s) : -1;
    if(li >= 0) {                                   /* F5 table cell: as apply_highlight paints its label */
        int pressed = s == ui->pressed_sentence, hi = s == ui->hi_now;
        if(tint) *tint = pressed ? COL_LINE : hi ? COL_MARK_TINT : RA_UI_NO_TINT;
        if(ink) *ink = hi && !pressed ? COL_MARK_INK : COL_INK_BODY;
        if(font) *font = ui->page_labels[li].font;
        return 1;
    }
    int a = sent_first_item(ui, s), b = sent_last_item(ui, s);
    for(int k = a; k <= b; k++) {
        const flow_line_t *L = line_of_item(ui, k);
        if(L == NULL || line_piece(L, s) == NULL) continue;
        int pressed = s == ui->pressed_sentence, hi = s == ui->hi_now;
        /* As line_draw_cb paints it. */
        if(tint) *tint = pressed ? COL_LINE : hi ? COL_MARK_TINT : RA_UI_NO_TINT;
        if(ink) *ink = hi && !pressed ? COL_MARK_INK : COL_INK_BODY;
        if(font) *font = L->font;
        return 1;
    }
    return 0;
}

int ra_ui_sentence_inset(const ra_ui_t *ui, int s, int *text_x, int *rule_h)
{
    if(ui == NULL || row_count(ui) <= 0 || s < 0 || s >= row_count(ui)) return 0;
    int a = sent_first_item(ui, s), b = sent_last_item(ui, s);
    for(int k = a; k <= b; k++) {
        const flow_line_t *L = line_of_item(ui, k);
        if(L == NULL || line_piece(L, s) == NULL) continue;
        if(text_x) *text_x = L->tx;
        if(rule_h) *rule_h = L->rule_h;
        return 1;
    }
    return 0;
}

int ra_ui_sentence_byte_xy(const ra_ui_t *ui, int s, uint32_t byte, int *x, int *baseline)
{
    if(ui == NULL || row_count(ui) <= 0 || s < 0 || s >= row_count(ui)) return 0;
    const flow_line_t *L = line_of_item(ui, item_of(ui, s, byte));
    const line_piece_t *pc = L ? line_piece(L, s) : NULL;
    if(pc == NULL || byte < pc->p0 || byte > pc->p1) return 0;
    uint32_t c0 = drawn_at(ui, s, pc->p0), c = drawn_at(ui, s, byte);
    uint32_t n = c > c0 ? c - c0 : 0;
    if(n > pc->len) n = pc->len;
    lv_area_t box;
    line_screen_box(ui, L, &box);
    if(x) *x = box.x1 + L->tx + pc->x0 + text_w(L->text + pc->at, n, L->font);
    if(baseline) *baseline = box.y1 + L->ty + lv_font_get_line_height(L->font) - L->font->base_line;
    return 1;
}

int ra_ui_live_lines(const ra_ui_t *ui) { return ui ? ui->line_live : 0; }
int ra_ui_line_objects(const ra_ui_t *ui) { return ui ? ui->line_capacity : 0; }
uint32_t ra_ui_line_redraws(const ra_ui_t *ui) { return ui ? ui->stat_line_redraws : 0; }
int ra_ui_column_items(const ra_ui_t *ui) { return ui && row_count(ui) > 0 ? item_count(ui) : 0; }
/* F12: the core's page (a screen-sized chunk of whole items) of the first
 * row in view. */
int ra_ui_built_page(const ra_ui_t *ui)
{
    if(ui == NULL || row_count(ui) <= 0) return -1;
    int s = ui->first_row < row_count(ui) ? ui->first_row : row_count(ui) - 1;
    return ui->chapter->sentence_page[s];
}
int ra_ui_highlighted_sentence(const ra_ui_t *ui) { return ui ? ui->highlighted : -1; }

int ra_ui_follow_enabled_ui(const ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return 0;
    if(wrong_audio(ui)) return 0;
    return ui->st.follow ? 1 : 0;
}

int ra_ui_wrong_audio_ui(const ra_ui_t *ui) { return ui ? wrong_audio(ui) : 0; }
/* Tests: every bound text row measured by LVGL's label itself (content
 * height) against the height the layout pass gave it; the worst difference.
 * Off the normal paths (it relayouts the labels it checks). */
int ra_ui_layout_overflow_px(const ra_ui_t *cui)
{
    ra_ui_t *ui = (ra_ui_t *)cui;
    if(ui == NULL || ui->col == NULL) return 0;
    int worst = 0;
    /* Lines: every glyph run inside the text width, the text inside the
     * line's box. */
    for(int i = 0; i < ui->line_capacity; i++) {
        const flow_line_t *L = ui->lines[i];
        if(L->item < 0) continue;
        int avail = RA_UI_TEXT_COL_W - RA_UI_SENT_PAD_H;
        for(int j = 0; j < L->np; j++) {
            int d = L->tx + L->pc[j].x1 - avail;
            if(d > worst) worst = d;
        }
        int d = L->ty + lv_font_get_line_height(L->font) - item_box_h(ui, L->item);
        if(d > worst) worst = d;
    }
    return worst;
}

int32_t ra_ui_scroll_y(const ra_ui_t *ui) { return ui ? ui->scroll : 0; }
int32_t ra_ui_scroll_max(const ra_ui_t *ui) { return ui ? ui->scroll_max : 0; }
int32_t ra_ui_column_h(const ra_ui_t *ui) { return ui ? ui->col_h : 0; }
int ra_ui_scroll_moving(const ra_ui_t *ui) { return ui ? ui->mo.mode : 0; }
int ra_ui_scroll_dragging(const ra_ui_t *ui) { return ui ? ui->sw.scroll : 0; }
int ra_ui_scroll_percent(const ra_ui_t *ui) { return ui && ui->chapter ? scroll_percent(ui) : 0; }
int ra_ui_live_rows(const ra_ui_t *ui) { return ui ? ui->label_count + ui->line_live : 0; }
int ra_ui_live_rows_max(const ra_ui_t *ui) { return ui ? ui->stat_live_max : 0; }
int ra_ui_row_objects(const ra_ui_t *ui) { return ui ? ui->label_capacity + ui->line_capacity : 0; }
int ra_ui_pressed_sentence(const ra_ui_t *ui) { return ui ? ui->pressed_sentence : -1; }
int ra_ui_first_visible(const ra_ui_t *ui) { return ui && row_count(ui) > 0 ? ui->first_row : -1; }
lv_obj_t *ra_ui_scrollbar(const ra_ui_t *ui) { return ui ? ui->sbar : NULL; }
lv_obj_t *ra_ui_edges(const ra_ui_t *ui) { return ui ? ui->edges : NULL; }
lv_obj_t *ra_ui_pill(const ra_ui_t *ui) { return ui ? ui->pill : NULL; }
lv_obj_t *ra_ui_mark_bar(const ra_ui_t *ui) { return ui ? ui->mark_bar : NULL; }
int ra_ui_word_area(const ra_ui_t *ui, lv_area_t *out)
{
    if(ui == NULL || out == NULL) return 0;
    return word_screen_area(ui, out);
}
int ra_ui_word_index(const ra_ui_t *ui) { return ui ? ui->word.w : -1; }
void ra_ui_word_stats(const ra_ui_t *ui, ra_ui_word_stats_t *out)
{
    if(out == NULL) return;
    lv_memzero(out, sizeof(*out));
    if(ui == NULL) return;
    out->moves = ui->word.moves;
    out->us_max = ui->word.us_max;
    out->us_total = ui->word.us_total;
    out->polls = ui->word.polls;
}

int32_t ra_ui_row_top(const ra_ui_t *ui, int sentence)
{
    if(ui == NULL || sentence < 0 || sentence >= row_count(ui)) return -1;
    return row_top(ui, sentence);
}

int ra_ui_row_height(const ra_ui_t *ui, int sentence)
{
    if(ui == NULL || sentence < 0 || sentence >= row_count(ui)) return 0;
    return row_h(ui, sentence);
}

int ra_ui_row_in_view(const ra_ui_t *ui, int sentence)
{
    return ui ? row_in_view(ui, sentence) : 0;
}

uint32_t ra_ui_scroll_to_sentence(ra_ui_t *ui, int sentence)
{
    if(ui == NULL || sentence < 0 || sentence >= row_count(ui)) return RA_CHANGE_NONE;
    return ra_ui_scroll_to(ui, row_top(ui, sentence) - RA_UI_COL_PAD_V);
}

void ra_ui_scroll_stats(const ra_ui_t *ui, ra_ui_scroll_stats_t *out)
{
    if(out == NULL) return;
    if(ui == NULL) { lv_memzero(out, sizeof(*out)); return; }
    *out = ui->scroll_stats;
    out->binds = ui->stat_binds;
    out->pool_full = ui->stat_pool_full;
}

const char *ra_ui_status_text(const ra_ui_t *ui)
{
    return ui ? ui->status_text : "";
}

const char *ra_ui_notice_text(const ra_ui_t *ui) { return ui ? ui->notice : ""; }
uint32_t ra_ui_lv_set_count(const ra_ui_t *ui) { return ui ? ui->stat_lv_sets : 0; }
uint32_t ra_ui_refresh_count(const ra_ui_t *ui) { return ui ? ui->stat_refreshes : 0; }

void ra_ui_reset_counters(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->stat_lv_sets = 0;
    ui->stat_refreshes = 0;
}

ra_inline_view_t *ra_ui_inline(const ra_ui_t *ui)
{
    return ui ? ui->inl : NULL;
}

int ra_ui_inline_slot(const ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->chapter == NULL || sentence < 0 || sentence >= ui->chapter->sentence_count) return -1;
    return ra_inline_slot(ui->inline_map, sentence);
}

int ra_ui_figure_slot(const ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->figure_slot == NULL || ui->chapter == NULL) return -1;
    if(sentence < 0 || sentence >= ui->chapter->sentence_count) return -1;
    return ui->figure_slot[sentence] ? (int)ui->figure_slot[sentence] - 1 : -1;
}

int ra_ui_strip_state(const ra_ui_t *ui) { return ui ? ui->strip_state : 0; }
const char *ra_ui_strip_text(const ra_ui_t *ui) { return ui ? ui->strip_buf : ""; }
int ra_ui_strip_icon(const ra_ui_t *ui) { return ui ? ui->b_icon_id : -1; }
int ra_ui_strip_a_icon(const ra_ui_t *ui) { return ui ? ui->a_icon_id : -1; }
int ra_ui_pill_kind(const ra_ui_t *ui) { return ui ? ui->pill_kind : -1; }

int ra_ui_strip_follow(const ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL || wrong_audio(ui)) return 0;
    return ui->strip_follow;
}

int ra_ui_bookmark_prompt(const ra_ui_t *ui)
{
    return ui ? ui->bm_prompt : -1;
}

lv_obj_t *ra_ui_bookmark_delete(const ra_ui_t *ui, int k)
{
    if(ui == NULL || k < 0 || k >= ui->bm_built_count || ui->brow[k].del == NULL) return NULL;
    return lv_obj_has_flag(ui->brow[k].del, LV_OBJ_FLAG_HIDDEN) ? NULL : ui->brow[k].del;
}

lv_obj_t *ra_ui_toast_undo(const ra_ui_t *ui)
{
    if(ui == NULL || ui->toast_undo == NULL || ra_ui_toast(ui) == NULL) return NULL;
    return lv_obj_has_flag(ui->toast_undo, LV_OBJ_FLAG_HIDDEN) ? NULL : ui->toast_undo;
}

const char *ra_ui_position_text(const ra_ui_t *ui)
{
    return ui ? ui->menu_text : "";
}

int ra_ui_chapter_button_count(const ra_ui_t *ui) { return ui ? ui->chapter_btn_count : 0; }
lv_obj_t *ra_ui_root(const ra_ui_t *ui) { return ui ? ui->root : NULL; }


/* ---- F13: both layouts from one table ------------------------------------- */

int ra_ui_layout(const ra_ui_t *ui)
{
    (void)ui;
    return geo.land ? RA_LAYOUT_LANDSCAPE : RA_LAYOUT_PORTRAIT;
}

int ra_ui_busy(const ra_ui_t *ui)
{
    if(ui == NULL) return 0;
    return ui->sw.down || ui->mo.mode != MO_NONE || ra_trans_active() ||
           ra_list_busy(&ui->contents) || ra_setpanel_busy(ui->setp);
}

lv_obj_t *ra_ui_text_area(const ra_ui_t *ui) { return ui ? ui->text_area : NULL; }
const ra_ui_layout_stats_t *ra_ui_layout_stats(const ra_ui_t *ui) { return ui ? &ui->layout_stats : NULL; }

/* F13: every panel at the layout's rects (ui/ra_layout.h), whichever is
 * open stays open. Floating parts move; the panels whose rows depend on the
 * width (drawer, Contents, Settings, Search, hints, footnote) are built
 * again: a turn is rare, a second set of rects would be kept for ever. */
static void relayout_panels(ra_ui_t *ui)
{
    const ra_layout_t *L = LAY;
    /* The panels below are made in the current palette and fonts: bring the
     * objects that stay to them first, so a later walk maps every one. */
    if(ui->pal != ra_theme()) ra_ui_apply_theme(ui);
    if(ui->fam != ra_font_family_get()) ra_ui_apply_fonts(ui);
    /* State strip and pill, band, notices. */
    lv_obj_set_pos(ui->chrome_bottom, 0, L->h - RA_UI_STRIP_H);
    lv_obj_set_width(ui->chrome_bottom, L->w);
    ra_comp_pill_place(ui->pill, L->w, L->pill_y);
    lv_obj_set_pos(ui->band, L->band.x, L->band.y);
    lv_obj_set_size(ui->band, L->band.w, L->band.h);
    lv_obj_set_width(ui->band_l1, L->band.w - 52);
    lv_obj_set_width(ui->band_l2, L->band.w - 52);
    lv_obj_set_y(ui->toast, L->toast_y);

    /* The drawer (sheet) and its dim. */
    int sheet_was = ui->sheet_open;
    if(ui->sheet_timer) lv_timer_delete(ui->sheet_timer);
    ui->sheet_timer = NULL;
    int ci = (int)lv_obj_get_index(ui->scrim), si = (int)lv_obj_get_index(ui->sheet);
    lv_obj_delete(ui->scrim);
    lv_obj_delete(ui->sheet);
    build_sheet(ui);
    lv_obj_move_to_index(ui->scrim, ci < si ? ci : si);
    lv_obj_move_to_index(ui->sheet, ci < si ? si : ci);
    if(sheet_was) sheet_show(ui, 1);

    /* Contents: rows and sections are bound again on the next refresh. */
    int dr = ui->drawer_open, di = (int)lv_obj_get_index(ui->drawer);
    /* Where the list stood and the Delete shown come back once the rows bind
     * again (ra_ui_set_layout, after its refresh). */
    ui->keep_list_y = dr ? lv_obj_get_scroll_y(ui->chapter_list) : -1;
    ui->keep_at_bm = 0;
    if(dr && ui->bm_header) {
        /* Standing at Bookmarks (as far as this height could scroll): stand
         * at Bookmarks in the new height too. */
        lv_obj_update_layout(ui->chapter_list);
        int32_t y = ui->keep_list_y, most = y + lv_obj_get_scroll_bottom(ui->chapter_list);
        int32_t at = lv_obj_get_y(ui->bm_header);
        ui->keep_at_bm = (at < most ? at : most) == y;
    }
    ui->keep_bm_prompt = dr ? ui->bm_prompt : -1;
    set_bm_prompt(ui, -1);
    ra_list_stop(&ui->contents);
    lv_obj_delete(ui->drawer);
    build_drawer(ui);
    lv_obj_move_to_index(ui->drawer, di);
    if(dr) {
        ui->drawer_open = 1;
        ui->scrolled_cur = -1;
        lv_obj_remove_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
    }

    /* Settings (the selection synced again), Search (the query typed
     * again), the first-launch hints, the footnote sheet. */
    if(ra_setpanel_layout(ui->setp)) ra_setpanel_sync(ui->setp, &ui->set);
    if(ui->search) {
        char q[64];
        lv_strlcpy(q, ra_search_query(ui->search), sizeof q);
        int kbd = ra_search_keyboard_shown(ui->search);
        int idx = (int)lv_obj_get_index(ra_search_root(ui->search));
        ra_ui_close_search(ui);
        ra_ui_open_search(ui);
        if(ui->search) {
            lv_obj_move_to_index(ra_search_root(ui->search), idx);
            for(int i = 0; q[i]; i++) ra_search_key_press(ui->search, q[i]);
            ra_search_show_keyboard(ui->search, kbd);
        }
    }
    if(ui->hints) {
        lv_obj_delete(ui->hints);
        ui->hints = NULL;
        build_hints(ui);
    }
    if(ui->note_scrim) {
        ui->note_open = 0;
        lv_obj_delete(ui->note_scrim);
        ui->note_scrim = ui->note_sheet = ui->note_title = ui->note_body = NULL;
    }
}

int ra_ui_set_layout(ra_ui_t *ui, int layout)
{
    if(ui == NULL || ui->root == NULL) return 0;
    int land = layout == RA_LAYOUT_LANDSCAPE;
    if(geo.land == land) return 0;

    /* 1. The anchor, in the old layout (spec 9.3): while following with the
     *    spoken line on screen, that line (a long sentence's line follows
     *    the narration, as follow_target does); else the first visible
     *    line. Its point in the sentence (per mille of its height) and its
     *    height in the viewport (per mille) carry over. */
    int n = row_count(ui) > 0 && ui->built_serial == ui->chapter_serial ? row_count(ui) : 0;
    int anchor = -1, following = 0;
    int32_t in_row = 0, in_view = 0, old_scroll = ui->scroll, rel_before = 0;
    if(n > 0) {
        int sp = spoken_sentence(ui);
        if(ui->st.follow && sp >= 0 && sp < n && row_in_view(ui, sp)) {
            anchor = sp;
            following = 1;
            int32_t y = row_top(ui, sp), h = row_h(ui, sp), line = y;
            const ra_chapter_t *ch = ui->chapter;
            int c = ch->sentence_cue[sp];
            if(h > RA_UI_TEXT_COL_H / 3 && c >= 0) {
                const ra_cue_t *cue = &ch->cues[c];
                int32_t len = (int32_t)cue->end_ms - (int32_t)cue->start_ms;
                int32_t el = ui->st.media_ms - (int32_t)cue->start_ms;
                if(len > 0 && el > 0) line = y + (int32_t)((int64_t)h * (el > len ? len : el) / len);
            }
            in_row = h > 0 ? (int32_t)((int64_t)(line - y) * 1000 / h) : 0;
            in_view = (int32_t)((int64_t)(line - ui->scroll) * 1000 / RA_UI_TEXT_COL_H);
        }
        else {
            int k = item_at(ui, ui->scroll);
            if(k >= item_count(ui)) k = item_count(ui) - 1;
            anchor = k >= 0 ? ui->chapter->line_s[k] : 0;
            if(anchor < 0 || anchor >= n) anchor = 0;
            int32_t y = row_top(ui, anchor), h = row_h(ui, anchor);
            in_row = h > 0 ? (int32_t)((int64_t)(ui->scroll - y) * 1000 / h) : 0;
            in_row = clamp_i32(in_row, 0, 1000);
            in_view = 0;
        }
        rel_before = row_top(ui, anchor) - ui->scroll;
    }
    motion_stop(ui);
    ep_end(ui);
    set_pressed_sentence(ui, -1);
    uint32_t t0 = lv_tick_get();

    /* 2. Geometry: pos/size writes on the existing objects; the panels
     *    follow the layout table (relayout_panels). */
    pill_wait(ui, 0);
    ui->pill_away = ui->pill_hold = 0;      /* placed from the start below */
    geo = land ? GEO_LANDSCAPE : GEO_PORTRAIT;
    ra_layout_set(land);
    ra_trans_set_size(geo.w, geo.h);
    lv_obj_set_size(ui->root, geo.w, geo.h);
    lv_obj_set_pos(ui->text_area, 0, geo.view_y);
    lv_obj_set_size(ui->text_area, geo.text_w, geo.view_h);
    lv_obj_set_size(ui->text_clip, geo.text_w, text_bottom(ui) - geo.view_y);
    lv_obj_set_width(ui->col, geo.text_w);
    for(int i = 0; i < ui->label_capacity; i++) {
        page_label_t *pl = &ui->page_labels[i];
        lv_obj_set_x(pl->obj, geo.col_x);
        lv_obj_set_width(pl->obj, geo.col_w);
        pl->x = 0;                      /* row_style's cache: a table cell sets its own again */
        pl->w = geo.col_w;
        if(pl->chev) lv_obj_set_x(pl->chev, FIG_TEXT_W + 4);
    }
    for(int i = 0; i < BM_MARKS; i++) lv_obj_set_x(ui->bm_mark[i], BM_MARK_X);
    lv_obj_set_x(ui->mark_bar, geo.bar_x);
    overlays_place(ui);
    relayout_panels(ui);
    ui->marks_page = -1;
    ui->highlighted = -1;
    int panel = ui->drawer_open || ui->settings_open;
    reader_hidden(ui, panel);

    /* 3. Re-measure the chapter at the new measure and put the anchor back
     *    at the same relative height. A round trip with no scroll since the
     *    last switch restores the exact offset. */
    int32_t y = 0;
    if(n > 0) {
        ra_chapter_t *ch = ui->chapter;
        int follow = ui->st.follow;
        int16_t page = ui->st.page;
        ra_ui_paginate_rich(ch, ui->texts, ui->para_start, ui->figure_slot, ui->inline_map, ui->rich, NULL);
        ui->st.follow = (uint8_t)follow;
        ui->st.page = page;
        col_layout(ui);
        int32_t top = row_top(ui, anchor), h = row_h(ui, anchor);
        int32_t point = top + (int32_t)((int64_t)h * in_row / 1000);
        if(following) {
            int32_t want = (int32_t)((int64_t)in_view * RA_UI_TEXT_COL_H / 1000);
            int lh = lv_font_get_line_height(ra_font_body);
            want = clamp_i32(want, 8, RA_UI_TEXT_COL_H - lh - 8);
            y = point - want;
        }
        /* The anchor stood below the top edge (the page top, a gap above the
         * first line): keep that gap, so the top of a chapter stays the top. */
        else if(in_row == 0 && rel_before > 0) y = top - rel_before;
        else y = point;
        y = clamp_scroll(ui, y);
        if(ui->rot.valid && ui->rot.to_land == !land && ui->rot.serial == ui->chapter_serial &&
           old_scroll == ui->rot.after)
            y = clamp_scroll(ui, ui->rot.before);
        ui->scroll = y + 1;           /* force the move and the bind */
        scroll_set(ui, y);
        ui->built_serial = ui->chapter_serial;
        ui->rot.valid = 1;
        ui->rot.to_land = land;
        ui->rot.serial = ui->chapter_serial;
        ui->rot.before = old_scroll;
        ui->rot.after = y;
        ui->follow_hold = following ? anchor : -1;
        ui->pill_hold = 0;
        ui->layout_stats.last_rel_after = row_top(ui, anchor) - ui->scroll;
    }
    else ui->built_serial = -1;    /* laid out when a chapter binds */
    ui->layout_stats.layouts++;
    ui->layout_stats.last_measure_ms = lv_tick_elaps(t0);
    ui->layout_stats.last_anchor = anchor;
    ui->layout_stats.last_rel_before = rel_before;
    ra_ui_refresh(ui);
    if(ui->drawer_open && ui->keep_list_y >= 0) {
        lv_obj_update_layout(ui->chapter_list);
        int32_t room = lv_obj_get_scroll_bottom(ui->chapter_list) + lv_obj_get_scroll_y(ui->chapter_list);
        int32_t want = clamp_i32(ui->keep_list_y, 0, room > 0 ? room : 0);
        if(ui->keep_at_bm && ui->bm_header) want = lv_obj_get_y(ui->bm_header);   /* as sw_drawer stands there */
        lv_obj_scroll_to_y(ui->chapter_list, want, LV_ANIM_OFF);
        ui->scrolled_cur = current_chapter(ui);
        ra_ui_refresh(ui);
        int k = ui->keep_bm_prompt;
        if(k >= 0 && k < ui->bm_built_count) set_bm_prompt(ui, k);
    }
    ui->keep_list_y = -1;
    ui->keep_bm_prompt = -1;
    lv_obj_invalidate(ui->root);
    return 1;
}
