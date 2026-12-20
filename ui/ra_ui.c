/*
 * ra_ui.c — shared LVGL reader UI for ReadAlong (Phase 1 core reader UI).
 *
 * Everything here is real LVGL widgets (lv_label, lv_button, lv_bar, flex
 * containers, a scrollable chapter list) laid out for the 240x432 panel.
 * There is no SDL or filesystem access in this file; see ui/ra_ui.h for the
 * host contract.
 */
#include "ra_ui.h"

/*
 * Portability: this file is shared by the macOS mock and the freestanding
 * NanoApps ARM build. Do not include libc headers here (no stdio.h, no
 * string.h, no libc printf/malloc): formatting goes through lv_snprintf /
 * lv_strlcpy and allocation through lv_malloc_zeroed / lv_free.
 */

/* ---- Palette ------------------------------------------------------------ */
/* Paper / ink / one slate accent, read from the current global theme
 * (ui/ra_theme.h). Each name resolves at call time, so widgets built after a
 * theme switch pick up the new palette; ra_ui_apply_theme() recolours the
 * widgets that already exist, once per switch. */
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_edge.h"
#include "src/misc/lv_text_private.h"   /* same line breaks as lv_text_get_size */
#define COL_PAPER         (ra_theme()->paper)
#define COL_PAPER_HOVER   (ra_theme()->paper_hover)
#define COL_ROW_CURRENT   (ra_theme()->row_current)
#define COL_INK           (ra_theme()->ink)
#define COL_INK_BODY      (ra_theme()->ink_body)
#define COL_INK_SOFT      (ra_theme()->ink_soft)
#define COL_INK_FAINT     (ra_theme()->ink_faint)
#define COL_HILITE        (ra_theme()->hilite)
#define COL_INK_ACTIVE    (ra_theme()->ink_active)
#define COL_ACCENT        (ra_theme()->accent)
#define COL_BADGE         (ra_theme()->badge)
#define COL_BADGE_INK     (ra_theme()->badge_ink)

#define COL_PAPER_HEX(c)  lv_color_hex(c)

/* ---- Internal types ------------------------------------------------------ */
typedef struct {
    ra_ui_t *ui;
    int id;
} btn_ctx_t;

typedef struct {
    int sentence;
    lv_obj_t *obj;
    int figure;     /* F2 marker row: never highlighted, opens the viewer */
} page_label_t;

/* At most nine rows intersect the viewport. Keep one spare at
 * each end. The number of live LVGL objects is independent of book size. */
/* Top bar: Library | 8 | Contents ("Ch N · p/n") | 8 | gear 44. */
#define MENU_BTN_X  94
#define MENU_BTN_W  (RA_UI_W - 44 - RA_UI_TARGET_GAP - MENU_BTN_X)
#define MENU_TEXT_W (MENU_BTN_W - 12)  /* 2 px right padding + a visible 10 px from Library */
#define CHAPTER_ROW_H 48
#define CHAPTER_ROWS 11

struct ra_ui {
    ra_ui_callbacks_t cbs;

    /* Palette the existing widgets were painted with (see ra_ui_apply_theme). */
    const ra_palette_t *pal;

    ra_state_t st;

    lv_obj_t *root;

    /* reading-mode chapter heading */
    lv_obj_t *chapter_label;

    /* on-demand chrome (hidden in reading mode) */
    lv_obj_t *chrome_top;
    lv_obj_t *chrome_bottom;
    lv_obj_t *chrome_strip_top;
    lv_obj_t *chrome_strip_bottom;
    lv_obj_t *book_label;
    lv_obj_t *badge;
    lv_obj_t *badge_label;
    lv_obj_t *chrome_done_btn;
    lv_obj_t *chrome_library_btn;
    lv_obj_t *chrome_library_label;
    lv_obj_t *chrome_play_btn;
    lv_obj_t *chrome_play_label;
    lv_obj_t *chrome_rewind_btn;
    lv_obj_t *chrome_bookmark_btn;
    lv_timer_t *chrome_timer;
    uint32_t chrome_tick;
    int chrome_open;
    int mock_badge;

    /* quiet reading-mode footer text (notice / wrong audio / demo disclosure) */
    lv_obj_t *demo_label;

    /* reader */
    lv_obj_t *text_area;
    lv_obj_t *prev_btn;
    lv_obj_t *next_btn;
    lv_obj_t *prev_label;
    lv_obj_t *next_label;

    /* progress strip */
    lv_obj_t *progress_bar;
    lv_obj_t *page_label;

    /* bottom status strip (one full-width target) */
    lv_obj_t *status_label;
    lv_obj_t *strip_btn;
    lv_obj_t *strip_label;
    int strip_follow;           /* strip currently offers Follow */
    lv_obj_t *menu_btn;         /* top bar "Ch N · p/n" (opens Contents) */
    lv_obj_t *menu_label;
    char menu_full[32];         /* last full "Ch N · p/n" measured */
    char menu_text[32];         /* what fits the button in the current font */
    lv_obj_t *gear_btn;         /* top bar Settings */

    /* Settings panel */
    lv_obj_t *settings;
    lv_obj_t *settings_title;
    lv_obj_t *settings_done;
    lv_obj_t *seg[RA_UI_BTN_SET_FONT_INTER - RA_UI_BTN_SET_LIGHT + 1];
    lv_obj_t *seg_label[RA_UI_BTN_SET_FONT_INTER - RA_UI_BTN_SET_LIGHT + 1];
    int settings_open;
    ra_settings_t set;
    int fam;                    /* font family the tree was built with (F8) */

    /* F7 key echo beside the physical keys */
    ra_edge_t *edge;

    /* sleep timer: counts LVGL ticks of uninterrupted playback */
    int sleep_running;
    uint32_t sleep_t0;
    uint32_t sleep_test_ms;

    /* swipe tracker (one finger) */
    struct {
        int down;
        int done;
        int32_t x0, y0, x, y;
        int32_t moved;      /* farthest the finger got from (x0, y0), px */
        uint32_t t0;
    } sw;
    ra_ui_swipe_stats_t swipe_stats;

    /* transport drawer */
    lv_obj_t *drawer;
    lv_obj_t *drawer_handle;
    lv_obj_t *drawer_title;
    lv_obj_t *done_btn;
    lv_obj_t *done_label;
    lv_obj_t *play_btn;
    lv_obj_t *play_label;
    lv_obj_t *rewind_btn;
    lv_obj_t *rewind_label;
    lv_obj_t *chapters_label;
    lv_obj_t *chapter_list;
    lv_obj_t *chapter_btn_label[CHAPTER_ROWS];
    int chapter_first;
    int chapter_btn_count;
    lv_obj_t *save_btn;
    lv_obj_t *save_label;
    lv_obj_t *info_label;

    /* chapter binding */
    ra_chapter_t *chapter;
    const char *const *texts;
    const uint8_t *para_start;
    const uint8_t *figure_slot;
    int chapter_serial;
    int built_serial;
    int built_page;
    int label_count;
    int label_capacity;
    page_label_t page_labels[RA_MAX_SENTENCES];
    int highlighted;
    int layout_overflow_px;
    char book_title[RA_TITLE_CAP];

    /* transient notice */
    char notice[48];
    lv_timer_t *notice_timer;

    int drawer_open;

    /* S1 change-driven refresh: Contents row scrolled into view for this
     * drawer opening (-1 = scroll on next refresh), and refresh stats. */
    int scrolled_cur;
    uint32_t stat_lv_sets;     /* LVGL setters actually issued by refresh */
    uint32_t stat_refreshes;   /* ra_ui_refresh() calls */
    uint32_t stat_theme_applies; /* real recolours (theme switches) */
    uint32_t stat_theme_writes;

    btn_ctx_t btn_ctx[RA_UI_BTN_CHAPTER_BASE + CHAPTER_ROWS];
    lv_obj_t *buttons[RA_UI_BTN_CHAPTER_BASE + CHAPTER_ROWS];
};

/* ---- Small helpers ------------------------------------------------------- */

static void ui_status(ra_ui_t *ui, const char *text)
{
    if(ui->cbs.status) ui->cbs.status(ui->cbs.ctx, text);
}

static uint32_t page_count_of(const ra_ui_t *ui)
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
    int total_s = (int)(ms / 1000);
    lv_snprintf(out, cap, "%d:%02d", total_s / 60, total_s % 60);
}

static void strip_scroll(lv_obj_t *obj)
{
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLL_CHAIN);
}

/* Plain coloured container (no theme styles). */
static lv_obj_t *mk_box(lv_obj_t *parent, int x, int y, int w, int h,
                        uint32_t bg, lv_opa_t bg_opa, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    strip_scroll(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, COL_PAPER_HEX(bg), 0);
    lv_obj_set_style_bg_opa(o, bg_opa, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    return o;
}

/* Plain label with explicit geometry. */
static lv_obj_t *mk_label(lv_obj_t *parent, int x, int y, int w, int h,
                          const char *text, const lv_font_t *font, uint32_t color,
                          lv_label_long_mode_t mode, lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, COL_PAPER_HEX(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, mode);
    lv_label_set_text(l, text ? text : "");
    return l;
}

/* Pill button with a centred single label. Returns the button, writes the
 * label through out_label when non-NULL. */
static lv_obj_t *mk_button(lv_obj_t *parent, int x, int y, int w, int h,
                           uint32_t bg, lv_opa_t bg_opa, uint32_t border, int border_w,
                           uint32_t pressed_bg, int radius, const char *text,
                           uint32_t fg, const lv_font_t *font, lv_obj_t **out_label)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    strip_scroll(b);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, COL_PAPER_HEX(bg), 0);
    lv_obj_set_style_bg_opa(b, bg_opa, 0);
    lv_obj_set_style_radius(b, radius, 0);
    lv_obj_set_style_border_color(b, COL_PAPER_HEX(border), 0);
    lv_obj_set_style_border_width(b, border_w, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_bg_color(b, COL_PAPER_HEX(pressed_bg), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_border_opa(b, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    lv_obj_t *l = lv_label_create(b);
    lv_obj_remove_style_all(l);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, COL_PAPER_HEX(fg), 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_label_set_text(l, text ? text : "");
    if(out_label) *out_label = l;
    return b;
}

/* Text-only bar control (no pill, no fill): a full-height touch target with
 * left/right aligned label. Used for the persistent top and bottom bars. */
static lv_obj_t *mk_text_button(lv_obj_t *parent, int x, int y, int w, int h,
                                const char *text, uint32_t fg,
                                const lv_font_t *font, lv_text_align_t align,
                                lv_obj_t **out_label)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    strip_scroll(b);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(b, COL_PAPER_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    if(align == LV_TEXT_ALIGN_LEFT) lv_obj_set_style_pad_left(b, 16, 0);
    else if(align == LV_TEXT_ALIGN_RIGHT) lv_obj_set_style_pad_right(b, 16, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b,
                          align == LV_TEXT_ALIGN_LEFT ? LV_FLEX_ALIGN_START :
                          align == LV_TEXT_ALIGN_RIGHT ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *l = lv_label_create(b);
    lv_obj_remove_style_all(l);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, COL_PAPER_HEX(fg), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_label_set_text(l, text ? text : "");
    if(out_label) *out_label = l;
    return b;
}

static lv_obj_t *find_button(ra_ui_t *ui, int id)
{
    if(id < 0 || id >= RA_UI_BTN_COUNT) return NULL;
    if(id >= RA_UI_BTN_CHAPTER_BASE) {
        int slot = RA_UI_BTN_CHAPTER_BASE + (id - RA_UI_BTN_CHAPTER_BASE) % CHAPTER_ROWS;
        return ui->btn_ctx[slot].id == id ? ui->buttons[slot] : NULL;
    }
    return ui->buttons[id];
}

/* Forward declarations of callbacks. */
static void btn_event_cb(lv_event_t *e);
static void sentence_event_cb(lv_event_t *e);
static void root_event_cb(lv_event_t *e);
static void notice_timer_cb(lv_timer_t *t);

/* Strip notice when the sleep timer pauses: keeps the play affordance. */
#define SLEEP_NOTICE LV_SYMBOL_PLAY "  Paused \xC2\xB7 Sleep timer"

static void wire_button(ra_ui_t *ui, lv_obj_t *btn, int id)
{
    ui->btn_ctx[id].ui = ui;
    ui->btn_ctx[id].id = id;
    ui->buttons[id] = btn;
    lv_obj_add_event_cb(btn, btn_event_cb, LV_EVENT_CLICKED, &ui->btn_ctx[id]);
}

/* ---- Widget tree construction ------------------------------------------- */

static void build_header(ra_ui_t *ui)
{
    /* Legacy chapter heading widget kept (hidden): the persistent top bar
     * now carries "Ch N of M" on the right. */
    ui->chapter_label = mk_label(ui->root, 0, 0, 1, 1, "", ra_font_ui,
                                 COL_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(ui->chapter_label, LV_OBJ_FLAG_HIDDEN);
}

/* Press/release events of a reader control reach root_event_cb (swipes). */
static void bubble(lv_obj_t *o)
{
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

static void build_reader(ra_ui_t *ui)
{
    /* Paged text column: one clickable lv_label per sentence. The box spans
     * the full width; the column sits inside its left/right padding, which
     * the page-turn margins (build_progress) cover. */
    ui->text_area = mk_box(ui->root, 0, RA_UI_TEXT_COL_Y, RA_UI_W, RA_UI_TEXT_COL_H,
                           COL_PAPER, LV_OPA_COVER, 0);
    lv_obj_add_flag(ui->text_area, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->text_area);
    lv_obj_set_style_pad_left(ui->text_area, RA_UI_TEXT_COL_X, 0);
    lv_obj_set_style_pad_right(ui->text_area,
                               RA_UI_W - RA_UI_TEXT_COL_X - RA_UI_TEXT_COL_W, 0);
    lv_obj_set_style_pad_top(ui->text_area, RA_UI_COL_PAD_V, 0);
    lv_obj_set_style_pad_bottom(ui->text_area, RA_UI_COL_PAD_V, 0);
    lv_obj_set_style_pad_row(ui->text_area, RA_UI_SENT_GAP, 0);
    lv_obj_set_flex_flow(ui->text_area, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ui->text_area, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
}

static void build_progress(ra_ui_t *ui)
{
    /* No page bar. Page turns are swipes in the text, with the outer 24 px
     * of the text area as tap fallback: two invisible full-height targets
     * (pressed tint only), 8 px clear of the top bar and the strip. The
     * page number lives in the top bar ("Ch N · p/n"). */
    ui->progress_bar = NULL;
    int y = RA_UI_HEADER_H + RA_UI_TARGET_GAP;
    int h = RA_UI_STRIP_Y - RA_UI_TARGET_GAP - y;
    ui->prev_btn = mk_text_button(ui->root, 0, y, RA_UI_MARGIN_W, h, "", COL_INK_SOFT,
                                  ra_font_ui, LV_TEXT_ALIGN_CENTER, &ui->prev_label);
    ui->next_btn = mk_text_button(ui->root, RA_UI_W - RA_UI_MARGIN_W, y, RA_UI_MARGIN_W, h, "",
                                  COL_INK_SOFT, ra_font_ui, LV_TEXT_ALIGN_CENTER, &ui->next_label);
    bubble(ui->prev_btn);
    bubble(ui->next_btn);
    wire_button(ui, ui->prev_btn, RA_UI_BTN_PAGE_PREV);
    wire_button(ui, ui->next_btn, RA_UI_BTN_PAGE_NEXT);
    ui->page_label = NULL;
}

static void build_actions(ra_ui_t *ui)
{
    /* Legacy notice/status labels: kept hidden for host introspection APIs. */
    ui->demo_label = mk_label(ui->root, 0, 0, 1, 1, "", ra_font_ui,
                              COL_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(ui->demo_label, LV_OBJ_FLAG_HIDDEN);

    ui->status_label = mk_label(ui->root, 0, 0, 200, 18, "", ra_font_ui,
                                COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(ui->status_label, LV_OBJ_FLAG_HIDDEN);
}

static void build_chrome(ra_ui_t *ui)
{
    /* Persistent chrome (never hidden, never auto-dismissed):
     *   top    44 px : "‹ Library" | "Ch N · p/n" (Contents) | gear (Settings)
     *   bottom 48 px : one full-width status strip (play/pause or Follow)
     * Plain text on paper, every target >= 44 x 44, 8 px between them. */

    ui->chrome_strip_top = NULL;
    ui->chrome_strip_bottom = NULL;

    ui->chrome_top = mk_box(ui->root, 0, 0, RA_UI_W, RA_UI_HEADER_H, COL_PAPER, LV_OPA_COVER, 0);
    bubble(ui->chrome_top);

    /* 86 + 8 + 94 + 8 + 44 = 240; "‹ Library" fits both families (Vibes
     * Mono: 9 px cells) with 4 px of left padding. */
    ui->chrome_library_btn = mk_text_button(ui->chrome_top, 0, 0, MENU_BTN_X - RA_UI_TARGET_GAP, RA_UI_HEADER_H,
                                            LV_SYMBOL_LEFT " Library", COL_ACCENT,
                                            ra_font_ui, LV_TEXT_ALIGN_LEFT,
                                            &ui->chrome_library_label);
    lv_obj_set_style_pad_left(ui->chrome_library_btn, 4, 0);
    bubble(ui->chrome_library_btn);
    wire_button(ui, ui->chrome_library_btn, RA_UI_BTN_LIBRARY);

    ui->book_label = mk_label(ui->chrome_top, 0, 0, 1, 1, "", ra_font_ui,
                              COL_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(ui->book_label, LV_OBJ_FLAG_HIDDEN);

    ui->badge = mk_box(ui->chrome_top, 0, 0, 1, 1, COL_BADGE, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(ui->badge, LV_OBJ_FLAG_HIDDEN);
    ui->badge_label = mk_label(ui->badge, 0, 0, 1, 1, "", ra_font_ui,
                               COL_BADGE_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);

    ui->menu_btn = mk_text_button(ui->chrome_top, MENU_BTN_X, 0, MENU_BTN_W, RA_UI_HEADER_H,
                                  "Contents", COL_ACCENT, ra_font_ui,
                                  LV_TEXT_ALIGN_RIGHT, &ui->menu_label);
    lv_obj_set_style_pad_right(ui->menu_btn, 2, 0);
    bubble(ui->menu_btn);
    wire_button(ui, ui->menu_btn, RA_UI_BTN_DRAWER_TOGGLE);

    ui->gear_btn = mk_text_button(ui->chrome_top, RA_UI_W - 44, 0, 44, RA_UI_HEADER_H,
                                  LV_SYMBOL_SETTINGS, COL_ACCENT, ra_font_ui,
                                  LV_TEXT_ALIGN_CENTER, NULL);
    bubble(ui->gear_btn);
    wire_button(ui, ui->gear_btn, RA_UI_BTN_SETTINGS);

    /* ---- Bottom: one status strip, the whole bar is the hitbox ------------ */
    ui->chrome_bottom = mk_box(ui->root, 0, RA_UI_STRIP_Y, RA_UI_W, RA_UI_STRIP_H,
                               COL_PAPER, LV_OPA_COVER, 0);
    bubble(ui->chrome_bottom);
    ui->strip_btn = mk_text_button(ui->chrome_bottom, 0, 0, RA_UI_W, RA_UI_STRIP_H,
                                   "Paused", COL_ACCENT, ra_font_ui,
                                   LV_TEXT_ALIGN_CENTER, &ui->strip_label);
    lv_obj_set_style_border_side(ui->strip_btn, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(ui->strip_btn, 1, 0);
    lv_obj_set_style_border_color(ui->strip_btn, COL_PAPER_HEX(COL_INK_FAINT), 0);
    lv_obj_set_style_border_opa(ui->strip_btn, LV_OPA_COVER, 0);
    bubble(ui->strip_btn);
    wire_button(ui, ui->strip_btn, RA_UI_BTN_STRIP);
    /* Old ids keep working for hosts and tests: both are the strip now. */
    ui->buttons[RA_UI_BTN_PLAY_PAUSE] = ui->strip_btn;
    ui->buttons[RA_UI_BTN_FOLLOW] = ui->strip_btn;
    ui->chrome_play_btn = ui->strip_btn;
    ui->chrome_play_label = ui->strip_label;

    ui->chrome_rewind_btn = NULL;     /* removed from the visible transport */
    ui->chrome_bookmark_btn = NULL;

    /* Legacy controls kept only as hidden test hooks (never drawn/clickable). */
    ui->rewind_btn = mk_text_button(ui->root, 0, 0, 1, 1, "", COL_ACCENT,
                                    ra_font_ui, LV_TEXT_ALIGN_LEFT, &ui->rewind_label);
    lv_obj_add_flag(ui->rewind_btn, LV_OBJ_FLAG_HIDDEN);
    wire_button(ui, ui->rewind_btn, RA_UI_BTN_REWIND15);
    ui->save_btn = mk_text_button(ui->root, 0, 0, 1, 1, "", COL_ACCENT,
                                  ra_font_ui, LV_TEXT_ALIGN_LEFT, &ui->save_label);
    lv_obj_add_flag(ui->save_btn, LV_OBJ_FLAG_HIDDEN);
    wire_button(ui, ui->save_btn, RA_UI_BTN_BOOKMARK);

    ui->chrome_open = 1;
}

static void chapter_scroll_cb(lv_event_t *e);

static void build_drawer(ra_ui_t *ui)
{
    /* Full-screen Contents (the old bottom drawer is gone). One column of
     * 48 px chapter rows, top bar "Contents" / "Back". */
    ui->drawer = mk_box(ui->root, 0, 0, RA_UI_W, RA_UI_H, COL_PAPER, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ui->drawer, 0, 0);

    ui->drawer_title = mk_label(ui->drawer, 16, 12, 120, 20, "Contents", ra_font_body,
                                COL_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);

    ui->done_btn = mk_text_button(ui->drawer, 140, 0, 100, RA_UI_HEADER_H,
                                  LV_SYMBOL_LEFT " Back", COL_ACCENT,
                                  ra_font_ui, LV_TEXT_ALIGN_RIGHT, &ui->done_label);
    wire_button(ui, ui->done_btn, RA_UI_BTN_DRAWER_DONE);

    ui->drawer_handle = NULL;
    ui->play_btn = NULL;
    ui->info_label = NULL;

    ui->chapter_list = mk_box(ui->drawer, 0, RA_UI_HEADER_H + RA_UI_TARGET_GAP, RA_UI_W,
                              RA_UI_H - RA_UI_HEADER_H - RA_UI_TARGET_GAP, COL_PAPER, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(ui->chapter_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ui->chapter_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ui->chapter_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_row(ui->chapter_list, 0, 0);
    lv_obj_set_style_pad_left(ui->chapter_list, 0, 0);
    lv_obj_set_style_pad_right(ui->chapter_list, 0, 0);
    lv_obj_set_style_pad_top(ui->chapter_list, 0, 0);
    lv_obj_set_style_pad_bottom(ui->chapter_list, 8, 0);
    int n = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : 0;
    if(n < 0) n = 0;
    if(n > RA_UI_MAX_CHAPTER_BUTTONS) n = RA_UI_MAX_CHAPTER_BUTTONS;
    ui->chapter_btn_count = n;
    /* Keep the scroll extent constant as the visible buttons move. */
    if(n > CHAPTER_ROWS)
        mk_box(ui->chapter_list, 0, n * CHAPTER_ROW_H - 1, 1, 1, COL_PAPER, LV_OPA_TRANSP, 0);
    for(int i = 0; i < n && i < CHAPTER_ROWS; i++) {
        char text[RA_TITLE_CAP];
        const char *t = (ui->cbs.chapter_title) ? ui->cbs.chapter_title(ui->cbs.ctx, i) : NULL;
        lv_strlcpy(text, t ? t : "Untitled chapter", sizeof(text));

        lv_obj_t *row = lv_button_create(ui->chapter_list);
        lv_obj_remove_style_all(row);
        strip_scroll(row);
        lv_obj_set_y(row, i * CHAPTER_ROW_H);
        lv_obj_set_size(row, RA_UI_W, CHAPTER_ROW_H);
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(row, COL_PAPER_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_left(row, 16, 0);
        lv_obj_set_style_pad_right(row, 16, 0);
        lv_obj_set_style_pad_top(row, 0, 0);
        lv_obj_set_style_pad_bottom(row, 0, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);

        lv_obj_t *l = lv_label_create(row);
        lv_obj_remove_style_all(l);
        lv_obj_set_width(l, RA_UI_W - 32);
        lv_obj_set_height(l, 20);
        lv_obj_set_style_text_font(l, ra_font_body, 0);
        lv_obj_set_style_text_color(l, COL_PAPER_HEX(COL_INK), 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(l, text);

        ui->chapter_btn_label[i] = l;
        wire_button(ui, row, RA_UI_BTN_CHAPTER_BASE + i);
    }
    if(n > CHAPTER_ROWS)
        lv_obj_add_event_cb(ui->chapter_list, chapter_scroll_cb, LV_EVENT_SCROLL, ui);

    lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
    ui->drawer_open = 0;
    ui->chapters_label = NULL;
}

/* Settings panel: full screen like Contents. Four rows of segmented
 * choices, each segment >= 44 x 44 with 8 px between segments and rows. */
static void build_settings(ra_ui_t *ui)
{
    ui->settings = mk_box(ui->root, 0, 0, RA_UI_W, RA_UI_H, COL_PAPER, LV_OPA_COVER, 0);
    ui->settings_title = mk_label(ui->settings, 16, 12, 120, 20, "Settings", ra_font_body,
                                  COL_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ui->settings_done = mk_text_button(ui->settings, 140, 0, 100, RA_UI_HEADER_H,
                                       LV_SYMBOL_LEFT " Back", COL_ACCENT, ra_font_ui,
                                       LV_TEXT_ALIGN_RIGHT, NULL);
    wire_button(ui, ui->settings_done, RA_UI_BTN_SETTINGS_DONE);

    /* half: 0 full width, 1 left half, 2 right half of the same line. */
    static const struct {
        const char *title;
        int first, count, half;
        const char *names[4];
    } rows[6] = {
        { "Theme",               RA_UI_BTN_SET_LIGHT,       2, 1, { "Light", "Dark" } },
        { "Font",                RA_UI_BTN_SET_FONT_VIBES,  2, 2, { "Vibes", "Inter" } },
        { "Speed",               RA_UI_BTN_SET_SPEED_HALF,  3, 0, { "\xC2\xBD\xC3\x97", "1\xC3\x97", "2\xC3\x97" } },
        { "Sleep timer (min)",   RA_UI_BTN_SET_SLEEP_OFF,   4, 0, { "Off", "15", "30", "60" } },
        { "Figures",             RA_UI_BTN_SET_FIG_ON,      2, 0, { "On", "Off" } },
        { "Key echo motion",     RA_UI_BTN_SET_MOTION_FULL, 2, 0, { "Full", "Reduced" } },
    };
    /* Five lines of 44 px segments (Theme and Font share the first), 8 px
     * between a line and the next title; halves are 8 px apart. */
    int y = RA_UI_HEADER_H + 4;
    const int span = RA_UI_W - 32, seg_h = 44;
    const int half_w = (span - RA_UI_TARGET_GAP) / 2;
    for(int r = 0; r < 6; r++) {
        int x0 = rows[r].half == 2 ? 16 + half_w + RA_UI_TARGET_GAP : 16;
        int row_w = rows[r].half ? half_w : span;
        mk_label(ui->settings, x0, y, row_w, 18, rows[r].title, ra_font_ui, COL_INK_SOFT,
                 LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        int n = rows[r].count;
        int w = (row_w - RA_UI_TARGET_GAP * (n - 1)) / n;
        for(int k = 0; k < n; k++) {
            int id = rows[r].first + k;
            int x = x0 + k * (w + RA_UI_TARGET_GAP);
            lv_obj_t *lab = NULL;
            lv_obj_t *b = mk_button(ui->settings, x, y + 20, w, seg_h, COL_ROW_CURRENT, LV_OPA_COVER,
                                    COL_ROW_CURRENT, 0, COL_PAPER_HOVER, 8, rows[r].names[k],
                                    COL_INK, ra_font_ui, &lab);
            ui->seg[id - RA_UI_BTN_SET_LIGHT] = b;
            ui->seg_label[id - RA_UI_BTN_SET_LIGHT] = lab;
            wire_button(ui, b, id);
        }
        if(rows[r].half != 1) y += 20 + seg_h + 8;
    }
    lv_obj_add_flag(ui->settings, LV_OBJ_FLAG_HIDDEN);
    ui->settings_open = 0;
}

ra_ui_t *ra_ui_create(lv_obj_t *parent, const ra_ui_callbacks_t *cbs)
{
    if(parent == NULL) parent = lv_screen_active();
    if(parent == NULL || cbs == NULL) return NULL;

    ra_ui_t *ui = lv_malloc_zeroed(sizeof(*ui));
    if(ui == NULL) return NULL;
    ui->cbs = *cbs;
    ui->built_page = -1;
    ui->built_serial = -1;
    ui->highlighted = -1;
    ui->scrolled_cur = -1;
    ui->mock_badge = 1;
    ui->chapter_btn_count = 0;
    ui->pal = ra_theme();
    ra_settings_defaults(&ui->set);
    ui->set.theme = ra_theme_get();
    ui->set.font = ra_font_family_get();
    ui->fam = ra_font_family_get();

    /* Paint the parent with paper too so the window edge matches. */
    lv_obj_set_style_bg_color(parent, COL_PAPER_HEX(COL_PAPER), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);

    ui->root = mk_box(parent, 0, 0, RA_UI_W, RA_UI_H, COL_PAPER, LV_OPA_COVER, 0);
    /* Every press of a reader control bubbles here (swipe tracking), and
     * LVGL gestures stop here instead of travelling on to the screen. */
    lv_obj_add_flag(ui->root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ui->root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(ui->root, root_event_cb, LV_EVENT_ALL, ui);

    build_header(ui);
    build_reader(ui);
    build_chrome(ui);      /* persistent bars first; overlays are added later */
    build_progress(ui);
    build_actions(ui);
    /* F7: under Contents/Settings (the dent moves to the front per press). */
    ui->edge = ra_edge_create(ui->root, ui->set.key_y);
    build_drawer(ui);      /* full-screen Contents overlay on top */
    build_settings(ui);    /* full-screen Settings overlay */
    ra_edge_to_front(ui->edge);   /* dent + tile above everything, tab stays below */

    ui->notice_timer = lv_timer_create(notice_timer_cb, 2000, ui);
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    ui->chrome_timer = NULL;

    ra_state_init(&ui->st);
    return ui;
}

void ra_ui_destroy(ra_ui_t *ui)
{
    if(ui == NULL) return;
    if(ui->notice_timer) {
        lv_timer_delete(ui->notice_timer);
        ui->notice_timer = NULL;
    }
    if(ui->chrome_timer) {
        lv_timer_delete(ui->chrome_timer);
        ui->chrome_timer = NULL;
    }
    ra_edge_destroy(ui->edge);
    ui->edge = NULL;
    if(ui->root) {
        lv_obj_delete(ui->root);
        ui->root = NULL;
    }
    lv_free(ui);
}

/* ---- Pagination using real LVGL text metrics ----------------------------- */

static int item_padding(int para)
{
    return 2 * RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
}

static int lines_per_page(int para)
{
    int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
    return (RA_UI_PAGE_BUDGET - item_padding(para) + RA_UI_TEXT_LINE_SPACE) / pitch;
}

/* Use LVGL's line breaks without measuring every glyph a second time
 * for a maximum width we never use. Stop even inside a long item. */
#define LINES_PER_SLICE 64

static int place_sentence(ra_pagination_t *p, int para)
{
    int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
    int height = p->rows * pitch - RA_UI_TEXT_LINE_SPACE + item_padding(para);
    if(p->used_px && p->used_px + RA_UI_SENT_GAP + height > RA_UI_PAGE_BUDGET) {
        p->page++;
        p->used_px = 0;
    }
    if(p->page >= INT16_MAX) return RA_ERR_FULL;
    p->starts[p->sentence] = (uint16_t)p->page;
    if(height > RA_UI_PAGE_BUDGET) {
        /* Each part stands alone. Keep the first page as the seek anchor. */
        int fit = lines_per_page(para);
        if(fit < 1) return RA_ERR_FULL;
        p->page += (p->rows + fit - 1) / fit;
        height = fit * pitch - RA_UI_TEXT_LINE_SPACE + item_padding(para);
    }
    else {
        p->used_px += (p->used_px ? RA_UI_SENT_GAP : 0) + height;
        height = p->used_px;
    }
    if(height > p->max_px) p->max_px = height;
    p->sentence++;
    p->rows = 0;
    p->byte_offset = 0;
    return 0;
}

int ra_ui_paginate_step(ra_chapter_t *ch, const char *const *texts,
                        const uint8_t *para_start, ra_pagination_t *p)
{
    if(!ch || !texts || !p || ch->sentence_count <= 0 || ch->sentence_count > RA_MAX_SENTENCES)
        return RA_ERR_ARG;
    lv_text_attributes_t attrs;
    lv_text_attributes_init(&attrs);
    attrs.max_width = RA_UI_SENT_TEXT_W;
    attrs.line_space = RA_UI_TEXT_LINE_SPACE;

    for(int line = 0; line < LINES_PER_SLICE && p->sentence < ch->sentence_count; line++) {
        int i = p->sentence;
        const char *text = texts[i] ? texts[i] + p->byte_offset : "";
        p->rows++;
        if(*text) {
            uint32_t n = lv_text_get_next_line(text, LV_TEXT_LEN_MAX, ra_font_body, NULL, &attrs);
            if(!n) return RA_ERR_ARG;
            p->byte_offset += n;
            if(text[n]) continue;
            if(text[n-1] == '\n' || text[n-1] == '\r') p->rows++;
        }
        int rc = place_sentence(p, para_start && para_start[i]);
        if(rc < 0) return rc;
    }
    if(p->sentence < ch->sentence_count) return 1;
    int count = p->page + (p->used_px != 0);
    if(count > INT16_MAX) return RA_ERR_FULL;
    lv_memcpy(ch->sentence_page, p->starts, ch->sentence_count * sizeof p->starts[0]);
    ch->page_count = count;
    return 0;
}

int ra_ui_paginate(ra_chapter_t *ch, const char *const *texts,
                   const uint8_t *para_start, int *out_max_used_px)
{
    ra_pagination_t p = {0};
    int rc;
    while((rc = ra_ui_paginate_step(ch, texts, para_start, &p)) > 0) ra_font_yield();
    if(out_max_used_px) *out_max_used_px = rc == 0 ? p.max_px : 0;
    return rc;
}

int ra_ui_first_sentence_on_page(const ra_chapter_t *ch, int page)
{
    if(!ch || page < 0 || page >= ch->page_count) return -1;
    int i = 0;
    while(i < ch->sentence_count && ch->sentence_page[i] < page) i++;
    if(i < ch->sentence_count && ch->sentence_page[i] == page) return i;
    return i - 1;  /* a continuation of the previous start */
}

/* ---- Change-only LVGL setters (S1) --------------------------------------- *
 * LVGL never compares on set: lv_label_set_text frees/mallocs/relayouts and
 * every lv_obj_set_style_* invalidates the object, even for identical values.
 * The refresh path therefore goes through these helpers, which compare with
 * the widget's current label text / local style value / flag and only call
 * LVGL on a real change. Each real write counts in ui->stat_lv_sets. */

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
    lv_color_t c = COL_PAPER_HEX(hex);
    lv_style_value_t v;
    if(local_prop(o, LV_STYLE_TEXT_COLOR, &v) && lv_color_eq(v.color, c)) return;
    lv_obj_set_style_text_color(o, c, 0);
    ui->stat_lv_sets++;
}

static void ui_set_bg_color(ra_ui_t *ui, lv_obj_t *o, uint32_t hex)
{
    if(o == NULL) return;
    lv_color_t c = COL_PAPER_HEX(hex);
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

/* ---- Page rendering ------------------------------------------------------ */

static void apply_highlight(ra_ui_t *ui)
{
    int hi = -1;
    if(ui->st.chapter != NULL && ui->st.audio_ok && ui->st.active_sentence >= 0) {
        hi = (int)ui->st.active_sentence;
    }

    int shown = -1;
    for(int i = 0; i < ui->label_count; i++) {
        page_label_t *pl = &ui->page_labels[i];
        if(pl->figure) continue;          /* markers have no cue: never active */
        int active = (pl->sentence == hi);
        if(active) shown = hi;
        ui_set_bg_opa(ui, pl->obj, active ? LV_OPA_COVER : LV_OPA_TRANSP);
        ui_set_text_color(ui, pl->obj, active ? COL_INK_ACTIVE : COL_INK_BODY);
    }
    ui->highlighted = shown;
}

/* Ask the same LVGL line breaker for byte offsets only on tall items.
 * The label owns its slice. Never insert a terminator in chapter storage. */
static void set_page_text(ra_ui_t *ui, lv_obj_t *label, int sentence, int page)
{
    const ra_chapter_t *ch = ui->chapter;
    const char *text = ui->texts[sentence];
    int start = ch->sentence_page[sentence];
    int next = sentence + 1 < ch->sentence_count ? ch->sentence_page[sentence + 1] : ch->page_count;
    if(next <= start + 1 || !text) {
        ui_set_text(ui, label, text);
        return;
    }

    lv_text_attributes_t attrs;
    lv_text_attributes_init(&attrs);
    attrs.max_width = RA_UI_SENT_TEXT_W;
    attrs.line_space = RA_UI_TEXT_LINE_SPACE;
    int fit = lines_per_page(ui->para_start && ui->para_start[sentence]);
    int skip = (page - start) * fit;
    const char *first = text;
    for(int i = 0; i < skip && *first; i++) {
        first += lv_text_get_next_line(first, LV_TEXT_LEN_MAX, ra_font_body, NULL, &attrs);
        if((i + 1) % LINES_PER_SLICE == 0) ra_font_yield();
    }
    const char *end = first;
    for(int i = 0; i < fit && *end; i++)
        end += lv_text_get_next_line(end, LV_TEXT_LEN_MAX, ra_font_body, NULL, &attrs);
    lv_label_set_text_fmt(label, "%.*s", (int)(end - first), first);
    ui->stat_lv_sets++;
}

static void rebuild_page(ra_ui_t *ui)
{
    ra_chapter_t *ch = ui->chapter;
    const lv_font_t *body = ra_font_body;   /* current family (F8) */

    int old_count = ui->label_count;
    ui->label_count = 0;
    ui->highlighted = -1;
    ui->layout_overflow_px = 0;
    ui->built_page = -1;

    if(ch == NULL || ch->sentence_count <= 0 || ui->texts == NULL) {
        lv_obj_clean(ui->text_area);
        ui->label_capacity = 0;
        lv_obj_t *l = mk_label(ui->text_area, 0, 0, RA_UI_TEXT_COL_W, 24,
                               "This chapter has no text.", ra_font_body,
                               COL_INK_SOFT, LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
        (void)l;
        ui->built_serial = ui->chapter_serial;
        return;
    }

    int pages = ch->page_count > 0 ? ch->page_count : 1;
    int page = clamp_i32((int)ui->st.page, 0, pages - 1);
    int first = ra_ui_first_sentence_on_page(ch, page);
    if(first < 0) return;
    int last = first + 1;
    while(last < ch->sentence_count && ch->sentence_page[last] == page) last++;

    /* Keep styled rows across page turns. Never retarget a held finger
     * or reuse a marker as body text. An empty chapter has a placeholder. */
    int reset = ui->label_capacity == 0;
    for(int i = 0; i < ui->label_capacity && !reset; i++) {
        page_label_t *pl = &ui->page_labels[i];
        if(lv_obj_has_state(pl->obj, LV_STATE_PRESSED) ||
           lv_obj_get_style_text_font(pl->obj, LV_PART_MAIN) != body) reset = 1;
        if(i < last - first) {
            int marker = ui->figure_slot && ui->figure_slot[first + i];
            if(pl->figure != marker) reset = 1;
        }
    }
    if(reset) {
        lv_obj_clean(ui->text_area);
        ui->label_capacity = old_count = 0;
    }
    for(int i = last - first; i < old_count; i++) {
        lv_obj_t *l = ui->page_labels[i].obj;
        ui_set_hidden(ui, l, 1);
        ui_set_text(ui, l, "");
    }

    for(int s = first; s < last; s++) {
        int para = (ui->para_start != NULL && ui->para_start[s]) ? 1 : 0;
        if(ui->label_count < ui->label_capacity) {
            page_label_t *pl = &ui->page_labels[ui->label_count++];
            lv_obj_t *l = pl->obj;
            pl->sentence = s;
            lv_obj_set_user_data(l, (void *)(intptr_t)s);
            int top = RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
            if(lv_obj_get_style_pad_top(l, LV_PART_MAIN) != top)
                lv_obj_set_style_pad_top(l, top, 0);
            set_page_text(ui, l, s, page);
            ui_set_hidden(ui, l, 0);
            continue;
        }
        lv_obj_t *l = lv_label_create(ui->text_area);
        lv_obj_remove_style_all(l);
        strip_scroll(l);
        set_page_text(ui, l, s, page);
        lv_obj_set_width(l, RA_UI_TEXT_COL_W);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(l, body, 0);
        lv_obj_set_style_text_color(l, COL_PAPER_HEX(COL_INK_BODY), 0);
        lv_obj_set_style_text_line_space(l, RA_UI_TEXT_LINE_SPACE, 0);
        lv_obj_set_style_pad_left(l, RA_UI_SENT_PAD_H, 0);
        lv_obj_set_style_pad_right(l, RA_UI_SENT_PAD_H, 0);
        lv_obj_set_style_pad_top(l, RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0), 0);
        lv_obj_set_style_pad_bottom(l, RA_UI_SENT_PAD_V, 0);
        lv_obj_set_style_radius(l, RA_UI_SENT_RADIUS, 0);
        lv_obj_set_style_bg_color(l, COL_PAPER_HEX(COL_HILITE), 0);
        lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
        int fig = (ui->figure_slot != NULL && ui->figure_slot[s] != 0) ? 1 : 0;
        if(fig) {
            /* F2 marker: accent text, 2 px accent rule on the left (inside
             * the same left padding, so wrapping matches pagination), paper
             * hover fill while pressed. Full-width real tap target. */
            lv_obj_set_style_text_color(l, COL_PAPER_HEX(COL_ACCENT), 0);
            lv_obj_set_style_border_side(l, LV_BORDER_SIDE_LEFT, 0);
            lv_obj_set_style_border_width(l, 2, 0);
            lv_obj_set_style_border_color(l, COL_PAPER_HEX(COL_ACCENT), 0);
            lv_obj_set_style_border_opa(l, LV_OPA_COVER, 0);
            lv_obj_set_style_pad_left(l, RA_UI_SENT_PAD_H - 2, 0);
            lv_obj_set_style_radius(l, 0, 0);
            lv_obj_set_style_bg_color(l, COL_PAPER_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(l, LV_OPA_COVER, LV_STATE_PRESSED);
        }
        lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(l, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(l, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_user_data(l, (void *)(intptr_t)s);
        lv_obj_add_event_cb(l, sentence_event_cb, LV_EVENT_CLICKED, ui);

        ui->page_labels[ui->label_count].sentence = s;
        ui->page_labels[ui->label_count].obj = l;
        ui->page_labels[ui->label_count].figure = fig;
        ui->label_count++;
        ui->label_capacity = ui->label_count;
    }

    ui->built_serial = ui->chapter_serial;
    ui->built_page = page;

    /* Verify the flex column really fits inside the text area budget. This
     * catches any mismatch between lv_text_get_size() and label layout. */
    lv_obj_update_layout(ui->text_area);
    for(int i = 0; i < ui->label_count; i++) {
        lv_obj_t *l = ui->page_labels[i].obj;
        int bottom = lv_obj_get_y(l) + lv_obj_get_height(l);
        int over = bottom - RA_UI_PAGE_BUDGET;
        if(over > ui->layout_overflow_px) ui->layout_overflow_px = over;
    }

    apply_highlight(ui);
}

/* ---- Theme ---------------------------------------------------------------- */

int ra_ui_apply_theme(ra_ui_t *ui)
{
    if(ui == NULL || ui->root == NULL) return 0;
    const ra_palette_t *to = ra_theme();
    if(ui->pal == to) return 0;
    int writes = ra_theme_recolor_tree(ui->root, ui->pal, to);
    writes += ra_edge_apply_theme(ui->edge);
    lv_obj_t *parent = lv_obj_get_parent(ui->root);
    if(parent != NULL) {
        lv_obj_set_style_bg_color(parent, COL_PAPER_HEX(to->paper), 0);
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
    int writes = ra_font_family_restyle(ui->root, ui->fam);
    ui->fam = to;
    ui->menu_full[0] = '\0';      /* re-measure the top bar text */
    ui->set.font = to;

    ra_chapter_t *ch = ui->chapter;
    if(ch != NULL && ui->texts != NULL && ui->st.chapter == ch) {
        /* Anchor: the playhead sentence while following, else the first
         * sentence of the page on screen. */
        int follow = ui->st.follow;
        int anchor = -1;
        if(follow && ui->st.active_sentence >= 0) anchor = ui->st.active_sentence;
        if(anchor < 0) anchor = ra_ui_first_sentence_on_page(ch, ui->st.page);
        if(ra_ui_paginate(ch, ui->texts, ui->para_start, NULL) == 0) {
            int p = anchor >= 0 ? ra_chapter_page_for_sentence(ch, anchor) : 0;
            if(p < 0) p = 0;
            ui->st.page = (int16_t)p;
            ui->st.follow = (uint8_t)follow;
        }
        ui->built_serial = -1;   /* the page widgets are rebuilt with the new font */
        ui->built_page = -1;
    }
    ra_ui_refresh(ui);
    return writes;
}

uint32_t ra_ui_theme_apply_count(const ra_ui_t *ui)
{
    return ui ? ui->stat_theme_applies : 0;
}

/* ---- Refresh ------------------------------------------------------------- */

static int notice_active(const ra_ui_t *ui)
{
    return ui->notice[0] != '\0';
}

static int wrong_audio(const ra_ui_t *ui)
{
    return ui->st.chapter != NULL && ui->st.has_audio && !ui->st.audio_ok;
}

/* Every real chapter has one slot modulo CHAPTER_ROWS. A one-row
 * scroll rebinds only the button that just left the viewport. */
static void display_chapters(ra_ui_t *ui, int cur)
{
    int n = ui->chapter_btn_count;
    int slots = n < CHAPTER_ROWS ? n : CHAPTER_ROWS;
    int first = clamp_i32(lv_obj_get_scroll_y(ui->chapter_list) / CHAPTER_ROW_H - 1,
                          0, n - slots);
    ui->chapter_first = first;
    for(int i = first; i < first + slots; i++) {
        int slot = i % CHAPTER_ROWS;
        lv_obj_t *row = ui->buttons[RA_UI_BTN_CHAPTER_BASE + slot];
        lv_obj_t *lab = ui->chapter_btn_label[slot];
        btn_ctx_t *ctx = &ui->btn_ctx[RA_UI_BTN_CHAPTER_BASE + slot];
        int id = RA_UI_BTN_CHAPTER_BASE + i;
        if(ctx->id != id) {
            ctx->id = id;
            lv_obj_set_y(row, i * CHAPTER_ROW_H);
            const char *t = ui->cbs.chapter_title ? ui->cbs.chapter_title(ui->cbs.ctx, i) : NULL;
            lv_label_set_text(lab, t ? t : "Untitled chapter");
        }
        ui_set_bg_color(ui, row, COL_ROW_CURRENT);
        ui_set_bg_opa(ui, row, i == cur ? LV_OPA_COVER : LV_OPA_TRANSP);
        ui_set_text_color(ui, lab, i == cur ? COL_ACCENT : COL_INK);
    }
}

static void chapter_scroll_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    int first = clamp_i32(lv_obj_get_scroll_y(ui->chapter_list) / CHAPTER_ROW_H - 1,
                          0, ui->chapter_btn_count - CHAPTER_ROWS);
    if(first != ui->chapter_first) display_chapters(ui, ui->scrolled_cur);
}

/* Settings panel segments: the chosen one filled with the accent. Only
 * real changes reach LVGL (same S1 rule as the reader). */
static int seg_selected(const ra_ui_t *ui, int id)
{
    const ra_settings_t *s = &ui->set;
    switch(id) {
        case RA_UI_BTN_SET_LIGHT:      return s->theme == RA_THEME_LIGHT;
        case RA_UI_BTN_SET_DARK:       return s->theme == RA_THEME_DARK;
        case RA_UI_BTN_SET_SPEED_HALF: return s->speed == RA_SPEED_HALF;
        case RA_UI_BTN_SET_SPEED_1X:   return s->speed == RA_SPEED_1X;
        case RA_UI_BTN_SET_SPEED_2X:   return s->speed == RA_SPEED_2X;
        case RA_UI_BTN_SET_SLEEP_OFF:  return s->sleep_min == 0;
        case RA_UI_BTN_SET_SLEEP_15:   return s->sleep_min == 15;
        case RA_UI_BTN_SET_SLEEP_30:   return s->sleep_min == 30;
        case RA_UI_BTN_SET_SLEEP_60:   return s->sleep_min == 60;
        case RA_UI_BTN_SET_FIG_ON:     return s->figures_on != 0;
        case RA_UI_BTN_SET_FIG_OFF:    return s->figures_on == 0;
        case RA_UI_BTN_SET_MOTION_FULL:    return s->reduce_motion == 0;
        case RA_UI_BTN_SET_MOTION_REDUCED: return s->reduce_motion != 0;
        case RA_UI_BTN_SET_FONT_VIBES: return s->font != RA_FONT_INTER;
        case RA_UI_BTN_SET_FONT_INTER: return s->font == RA_FONT_INTER;
        default:                       return 0;
    }
}

static void refresh_settings(ra_ui_t *ui)
{
    if(ui->settings == NULL || !ui->settings_open) return;
    for(int id = RA_UI_BTN_SET_LIGHT; id <= RA_UI_BTN_SET_FONT_INTER; id++) {
        int on = seg_selected(ui, id);
        ui_set_bg_color(ui, ui->seg[id - RA_UI_BTN_SET_LIGHT], on ? COL_ACCENT : COL_ROW_CURRENT);
        ui_set_text_color(ui, ui->seg_label[id - RA_UI_BTN_SET_LIGHT], on ? COL_PAPER : COL_INK);
    }
}

void ra_ui_refresh(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->stat_refreshes++;
    /* One pointer compare per poll; the recolour itself runs once per switch. */
    if(ui->pal != ra_theme()) ra_ui_apply_theme(ui);
    if(ui->fam != ra_font_family_get()) ra_ui_apply_fonts(ui);

    ra_chapter_t *ch = ui->chapter;
    if(ch == NULL || ui->st.chapter == NULL) {
        ui_set_text(ui, ui->chapter_label, "");
        ui_set_text(ui, ui->demo_label, "");
        ui_set_text(ui, ui->status_label, "");
        ui_set_text(ui, ui->strip_label, "");
        ui_set_text(ui, ui->menu_label, "Contents");
        ui->stat_lv_sets += (uint32_t)ra_edge_set_tab(ui->edge, 0);
        refresh_settings(ui);
        return;
    }

    int wrong = wrong_audio(ui);
    /* The sleep-timer notice says "Paused": drop it as soon as play resumes. */
    if(ui->st.playing && lv_strcmp(ui->notice, SLEEP_NOTICE) == 0) {
        ui->notice[0] = '\0';
        if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    }
    int notice = notice_active(ui);
    int pages = page_count_of(ui) > 0 ? (int)page_count_of(ui) : 1;
    int page = clamp_i32((int)ui->st.page, 0, pages - 1);

    /* Page labels are rebuilt only when the chapter binding or page changes. */
    if(ui->built_serial != ui->chapter_serial || ui->built_page != page) {
        rebuild_page(ui);
    }
    apply_highlight(ui);

    /* Chapter position lives in the persistent top bar ("Ch N of M"). */
    ui_set_hidden(ui, ui->chapter_label, 1);

    char buf[64];

    /* Margins: dimmed tint target only; nothing drawn at rest. */
    ui_set_hidden(ui, ui->prev_btn, 0);
    ui_set_hidden(ui, ui->next_btn, 0);

    /* Status string (host/selftest API) and Follow affordance. */
    const char *status;
    int show_follow = 0;
    if(wrong) {
        status = "Wrong audio";
    }
    else if(notice) {
        status = ui->notice;
    }
    else if(ui->st.chapter_ended && ui->st.follow) {
        status = "End of chapter";
    }
    else if(ui->st.follow) {
        status = ui->st.playing ? "Narrating" : "Paused";
    }
    else if(!ui->st.has_audio) {
        status = "Reader only";
        show_follow = 0;
    }
    else {
        status = "Browsing";
        show_follow = 1;
    }
    ui_set_text(ui, ui->status_label, status);
    ui_set_hidden(ui, ui->status_label, 1);

    /* Bottom strip: one target. Following: "❚❚ Playing · 0:32 left" (tap
     * pauses) or "▶ Paused · 0:32 left" (tap plays). Browsing away:
     * "Paused 0:32 · Follow ‹ p 3" (tap returns to the spoken sentence's
     * page); when that sentence is on this page the strip stays plain
     * play/pause and its tap also rejoins the narration. Warnings
     * and notices take the whole strip. The text changes at most once a
     * second while playing (time left), never per poll. */
    const char *strip = buf;
    uint32_t strip_color = COL_ACCENT;
    if(wrong) {
        strip = "Wrong audio";
    }
    else if(!ui->st.has_audio) {
        strip = "Audio unavailable";
    }
    else if(notice) {
        strip = ui->notice;
    }
    else if(ui->st.chapter_ended && ui->st.follow) {
        strip = LV_SYMBOL_PLAY "  End of chapter";
        strip_color = COL_INK_SOFT;
    }
    else {
        char tbuf[32];
        int32_t left = (int32_t)ch->audio_duration_ms - ui->st.media_ms;
        if(left < 0) left = 0;
        fmt_clock(tbuf, sizeof(tbuf), left);
        int ppage = -1;
        if(show_follow && ui->st.active_sentence >= 0)
            ppage = ra_chapter_page_for_sentence(ch, ui->st.active_sentence);
        if(show_follow && ppage >= 0 && ppage != page) {
            /* Browsing away: state and time stay visible; the arrow points
             * to where the narration is and the tap goes there. */
            lv_snprintf(buf, sizeof(buf), ppage < page ? "%s %s \xC2\xB7 Follow \xE2\x80\xB9 p %d"
                                                       : "%s %s \xC2\xB7 Follow p %d \xE2\x80\xBA",
                        ui->st.playing ? "Playing" : "Paused", tbuf, ppage + 1);
        }
        else {
            /* Following, or not following but the spoken sentence is on this
             * page: plain play/pause (the tap also rejoins the narration). */
            show_follow = 0;
            lv_snprintf(buf, sizeof(buf), "%s  %s \xC2\xB7 %s left",
                        ui->st.playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY,
                        ui->st.playing ? "Playing" : "Paused", tbuf);
        }
        if(!ui->st.playing) strip_color = COL_INK_SOFT;
    }
    /* A notice owns the strip: its tap is play/pause, never a hidden Follow. */
    if(notice || wrong || !ui->st.has_audio) show_follow = 0;
    ui->strip_follow = show_follow;
    /* F7: a small static tab beside Play/Pause while paused ("waiting for
     * your press"). One write on the state change, none per poll. */
    ui->stat_lv_sets += (uint32_t)ra_edge_set_tab(ui->edge, ui->st.has_audio && ui->st.audio_ok &&
                                                  !wrong && !ui->st.playing);
    ui_set_text(ui, ui->strip_label, strip);
    ui_set_text_color(ui, ui->strip_label, strip_color);

    /* Top bar right: chapter and page ("Ch 1 · 2/3"); opens Contents. */
    int cur = ui->cbs.current_chapter ? ui->cbs.current_chapter(ui->cbs.ctx) : -1;
    int total = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : ui->chapter_btn_count;
    if(cur >= 0 && total > 0) lv_snprintf(buf, sizeof(buf), "Ch %d \xC2\xB7 %d/%d", cur + 1, page + 1, pages);
    else lv_snprintf(buf, sizeof(buf), "%d/%d", page + 1, pages);
    if(lv_strcmp(buf, ui->menu_full) != 0) {
        /* Measured only when the text changes: a wide (monospace) font that
         * cannot fit "Ch 12 · 10/12" gets "Ch12·10/12", then "10/12". */
        lv_strlcpy(ui->menu_full, buf, sizeof(ui->menu_full));
        lv_point_t sz;
        lv_text_get_size(&sz, buf, ra_font_ui, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if(sz.x > MENU_TEXT_W && cur >= 0 && total > 0) {
            lv_snprintf(buf, sizeof(buf), "Ch%d\xC2\xB7%d/%d", cur + 1, page + 1, pages);
            lv_text_get_size(&sz, buf, ra_font_ui, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        }
        if(sz.x > MENU_TEXT_W) lv_snprintf(buf, sizeof(buf), "%d/%d", page + 1, pages);
        lv_strlcpy(ui->menu_text, buf, sizeof(ui->menu_text));
    }
    ui_set_text(ui, ui->menu_label, ui->menu_text);

    refresh_settings(ui);

    /* Legacy hidden labels (kept for host introspection). */
    ui_set_text(ui, ui->demo_label, "");
    ui_set_hidden(ui, ui->demo_label, 1);
    ui_set_hidden(ui, ui->badge, 1);

    if(ui->drawer_open && cur != ui->scrolled_cur) {
        ui->scrolled_cur = cur;
        /* A chapter crossing must not move a button under a finger. */
        int busy = lv_obj_is_scrolling(ui->chapter_list);
        for(int i = 0; !busy && i < CHAPTER_ROWS && i < ui->chapter_btn_count; ++i)
            busy = lv_obj_has_state(ui->buttons[RA_UI_BTN_CHAPTER_BASE + i], LV_STATE_PRESSED);
        if(!busy && cur >= 0 && cur < ui->chapter_btn_count) {
            lv_obj_update_layout(ui->chapter_list);
            int y = lv_obj_get_scroll_y(ui->chapter_list);
            int height = lv_obj_get_height(ui->chapter_list);
            int top = cur * CHAPTER_ROW_H;
            if(top < y || top + CHAPTER_ROW_H > y + height)
                lv_obj_scroll_to_y(ui->chapter_list, top - (height - CHAPTER_ROW_H) / 2,
                                   LV_ANIM_OFF);
        }
        display_chapters(ui, cur);
    }
}

/* ---- Notice timer -------------------------------------------------------- */

static void notice_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    ui->notice[0] = '\0';
    lv_timer_pause(t);
    ra_ui_refresh(ui);
}

void ra_ui_set_notice(ra_ui_t *ui, const char *msg)
{
    if(ui == NULL) return;
    lv_strlcpy(ui->notice, msg ? msg : "", sizeof(ui->notice));
    if(ui->notice_timer) {
        lv_timer_reset(ui->notice_timer);
        lv_timer_resume(ui->notice_timer);
    }
    ra_ui_refresh(ui);
}

void ra_ui_clear_notice(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->notice[0] = '\0';
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    ra_ui_refresh(ui);
}

/* ---- Chapter binding / snapshots ----------------------------------------- */

void ra_ui_open_chapter(ra_ui_t *ui, ra_chapter_t *ch,
                        const char *const *texts, const uint8_t *para_start,
                        const ra_ui_open_opts_t *opts)
{
    if(ui == NULL || ch == NULL || opts == NULL) return;

    lv_strlcpy(ui->book_title, opts->book_title ? opts->book_title : "",
               sizeof(ui->book_title));
    ui->chapter = ch;
    ui->texts = texts;
    ui->para_start = para_start;
    ui->figure_slot = opts->figure_slot;
    ui->chapter_serial++;
    ui->built_serial = -1;
    ui->built_page = -1;
    ui->notice[0] = '\0';
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);

    ra_state_open_chapter(&ui->st, ch, opts->media_ms, opts->audio_id,
                          opts->playing, opts->start_following);
    if(opts->audio_id == NULL) {
        /* No audio backend linked at all (reader-only): distinct from wrong audio. */
        ui->st.has_audio = 0;
        ui->st.audio_ok = 0;
        ui->st.follow = 0;
    }
    ra_ui_set_chrome_open(ui, 1);
    ra_ui_refresh(ui);
}

/* ---- Sleep timer ----------------------------------------------------------
 * No timer object: the check rides on the snapshot poll the host already
 * runs while narration plays, so an idle (paused) reader does no work. The
 * clock starts when playback starts (or the setting changes while playing)
 * and stops on pause; at the limit it pauses like the Pause control. */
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
    /* The strip keeps the play affordance: its tap plays again. */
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

uint32_t ra_ui_update(ra_ui_t *ui, const char *audio_id, int32_t media_ms,
                      int playing)
{
    if(ui == NULL) return RA_CHANGE_NONE;
    uint32_t change = ra_state_update(&ui->st, audio_id, media_ms, playing);
    sleep_check(ui);
    ra_ui_refresh(ui);
    return change;
}

/* ---- Handlers ------------------------------------------------------------ */

uint32_t ra_ui_browse(ra_ui_t *ui, int delta)
{
    if(ui == NULL) return RA_CHANGE_NONE;
    uint32_t change = ra_state_browse(&ui->st, delta);
    if(change & RA_CHANGE_PAGE) {
        ui->notice[0] = '\0';
        if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
        ra_ui_refresh(ui);
        ui_status(ui, delta > 0 ? "browse next" : "browse prev");
    }
    return change;
}

uint32_t ra_ui_follow(ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return RA_CHANGE_NONE;
    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, ui->st.has_audio ? "Wrong audio" : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "follow refused: wrong audio" : "follow refused: no audio");
        return RA_CHANGE_NONE;
    }
    uint32_t change = ra_state_follow_now(&ui->st);
    ui->notice[0] = '\0';
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    ra_ui_refresh(ui);
    ui_status(ui, "follow");
    return change;
}

void ra_ui_on_tap_sentence(ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->st.chapter == NULL) return;

    int slot = ra_ui_figure_slot(ui, sentence);
    if(slot >= 0) {
        /* F2: a figure marker opens the viewer; it never seeks and never
         * reports "Not narrated" (it is not narration). */
        ui_status(ui, "open figure");
        if(ui->cbs.open_figure) ui->cbs.open_figure(ui->cbs.ctx, slot, sentence);
        return;
    }

    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, ui->st.has_audio ? "Wrong audio" : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "tap refused: wrong audio" : "tap refused: no audio");
        return;
    }

    int32_t target = 0;
    if(ra_state_tap_sentence(&ui->st, sentence, &target)) {
        ui->notice[0] = '\0';
        if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
        ra_ui_refresh(ui);
        if(ui->cbs.seek) ui->cbs.seek(ui->cbs.ctx, target);
        else ra_ui_refresh(ui);
    }
    else {
        ra_ui_set_notice(ui, "Not narrated");
        ui_status(ui, "tap: not narrated (no seek)");
    }
}

void ra_ui_on_play_pause(ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return;
    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, ui->st.has_audio ? "Wrong audio" : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "transport refused: wrong audio" : "transport refused: no audio");
        return;
    }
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
        ra_ui_set_notice(ui, ui->st.has_audio ? "Wrong audio" : "Audio not linked");
        ui_status(ui, ui->st.has_audio ? "rewind refused: wrong audio" : "rewind refused: no audio");
        return;
    }
    int32_t target = 0;
    if(ra_state_rewind_15(&ui->st, &target)) {
        ui->notice[0] = '\0';
        if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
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

void ra_ui_on_chapter_button(ra_ui_t *ui, int index)
{
    if(ui == NULL || ui->cbs.switch_chapter == NULL) return;
    if(index < 0 || index >= ui->chapter_btn_count) return;
    int cur = ui->cbs.current_chapter ? ui->cbs.current_chapter(ui->cbs.ctx) : -1;
    if(index == cur) {
        ra_ui_set_drawer_open(ui, 0);
        return;
    }
    ui->cbs.switch_chapter(ui->cbs.ctx, index);
}

/* ---- On-demand chrome control ------------------------------------------- */

void ra_ui_set_chrome_open(ra_ui_t *ui, int open)
{
    (void)open;
    /* The two bars are persistent; there is no hidden chrome to toggle. */
    if(ui == NULL || ui->chrome_top == NULL || ui->chrome_bottom == NULL) return;
    ui->chrome_open = 1;
    lv_obj_remove_flag(ui->chrome_top, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ui->chrome_bottom, LV_OBJ_FLAG_HIDDEN);
    if(ui->drawer_open && ui->drawer) {
        lv_obj_move_to_index(ui->drawer, -1);
        ra_edge_to_front(ui->edge);
    }
    ui->chrome_tick = lv_tick_get();
}

int ra_ui_chrome_open(const ra_ui_t *ui)
{
    return ui ? 1 : 0;
}

void ra_ui_set_mock_badge(ra_ui_t *ui, int on)
{
    if(ui == NULL) return;
    ui->mock_badge = on ? 1 : 0;
    if(ui->badge) lv_obj_add_flag(ui->badge, LV_OBJ_FLAG_HIDDEN);
}

lv_obj_t *ra_ui_chrome_strip(const ra_ui_t *ui)
{
    return ui ? ui->chrome_strip_top : NULL;
}

lv_obj_t *ra_ui_chrome_library(const ra_ui_t *ui)
{
    return ui ? ui->chrome_library_btn : NULL;
}

void ra_ui_set_drawer_open(ra_ui_t *ui, int open)
{
    if(ui == NULL || ui->drawer == NULL) return;
    ui->drawer_open = open ? 1 : 0;
    ui->scrolled_cur = -1;
    if(ui->drawer_open && ui->settings_open) {
        ui->settings_open = 0;
        lv_obj_add_flag(ui->settings, LV_OBJ_FLAG_HIDDEN);
    }
    if(ui->drawer_open) {
        lv_obj_remove_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(ui->drawer, -1);
        ra_edge_to_front(ui->edge);     /* the key echo stays visible */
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

/* ---- Settings panel -------------------------------------------------------- */

void ra_ui_set_settings_open(ra_ui_t *ui, int open)
{
    if(ui == NULL || ui->settings == NULL) return;
    open = open ? 1 : 0;
    if(open && ui->drawer_open) {
        ui->drawer_open = 0;
        lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
    }
    if(ui->settings_open == open) return;
    ui->settings_open = open;
    if(open) {
        lv_obj_remove_flag(ui->settings, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(ui->settings, -1);
        ra_edge_to_front(ui->edge);     /* the key echo stays visible */
    }
    else {
        lv_obj_add_flag(ui->settings, LV_OBJ_FLAG_HIDDEN);
    }
    ui_status(ui, open ? "settings open" : "settings close");
    ra_ui_refresh(ui);
}

int ra_ui_settings_open(const ra_ui_t *ui)
{
    return ui ? ui->settings_open : 0;
}

void ra_ui_set_settings(ra_ui_t *ui, const ra_settings_t *s)
{
    if(ui == NULL || s == NULL) return;
    ui->set = *s;
    if(!ra_settings_valid_sleep(ui->set.sleep_min)) ui->set.sleep_min = 0;
    ra_edge_set_key_y(ui->edge, ui->set.key_y);
    ui->sleep_running = 0;
    refresh_settings(ui);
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
        case RA_UI_SET_THEME:
            value = value == RA_THEME_DARK ? RA_THEME_DARK : RA_THEME_LIGHT;
            if(s->theme == value && ra_theme_get() == value) return;
            s->theme = value;
            ra_theme_set(value);
            ra_ui_apply_theme(ui);       /* one restyle of the whole tree */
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
            ui->sleep_running = 0;       /* restarts at the next playing poll */
            sleep_check(ui);
            break;
        case RA_UI_SET_FIGURES:
            value = value ? 1 : 0;
            if(s->figures_on == value) return;
            s->figures_on = value;
            break;
        case RA_UI_SET_MOTION:
            value = value ? 1 : 0;
            if(s->reduce_motion == value) return;
            s->reduce_motion = value;
            break;
        case RA_UI_SET_FONT:
            value = value == RA_FONT_INTER ? RA_FONT_INTER : RA_FONT_VIBES;
            if(s->font == value && ra_font_family_get() == value) return;
            s->font = value;
            ra_font_family_set(value);
            ra_ui_apply_fonts(ui);       /* one restyle + one pagination */
            break;
        default:
            return;
    }
    if(ui->cbs.settings_changed) ui->cbs.settings_changed(ui->cbs.ctx, s, what);
    ra_ui_refresh(ui);
}

static void on_settings_button(ra_ui_t *ui, int id)
{
    switch(id) {
        case RA_UI_BTN_SET_LIGHT:      ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_LIGHT); break;
        case RA_UI_BTN_SET_DARK:       ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_DARK); break;
        case RA_UI_BTN_SET_SPEED_HALF: ra_ui_choose_setting(ui, RA_UI_SET_SPEED, RA_SPEED_HALF); break;
        case RA_UI_BTN_SET_SPEED_1X:   ra_ui_choose_setting(ui, RA_UI_SET_SPEED, RA_SPEED_1X); break;
        case RA_UI_BTN_SET_SPEED_2X:   ra_ui_choose_setting(ui, RA_UI_SET_SPEED, RA_SPEED_2X); break;
        case RA_UI_BTN_SET_SLEEP_OFF:  ra_ui_choose_setting(ui, RA_UI_SET_SLEEP, 0); break;
        case RA_UI_BTN_SET_SLEEP_15:   ra_ui_choose_setting(ui, RA_UI_SET_SLEEP, 15); break;
        case RA_UI_BTN_SET_SLEEP_30:   ra_ui_choose_setting(ui, RA_UI_SET_SLEEP, 30); break;
        case RA_UI_BTN_SET_SLEEP_60:   ra_ui_choose_setting(ui, RA_UI_SET_SLEEP, 60); break;
        case RA_UI_BTN_SET_FIG_ON:     ra_ui_choose_setting(ui, RA_UI_SET_FIGURES, 1); break;
        case RA_UI_BTN_SET_FIG_OFF:    ra_ui_choose_setting(ui, RA_UI_SET_FIGURES, 0); break;
        case RA_UI_BTN_SET_MOTION_FULL:    ra_ui_choose_setting(ui, RA_UI_SET_MOTION, 0); break;
        case RA_UI_BTN_SET_MOTION_REDUCED: ra_ui_choose_setting(ui, RA_UI_SET_MOTION, 1); break;
        case RA_UI_BTN_SET_FONT_VIBES: ra_ui_choose_setting(ui, RA_UI_SET_FONT, RA_FONT_VIBES); break;
        case RA_UI_BTN_SET_FONT_INTER: ra_ui_choose_setting(ui, RA_UI_SET_FONT, RA_FONT_INTER); break;
        default: break;
    }
}

/* ---- Swipes ---------------------------------------------------------------- */

int ra_ui_swipe_classify(int x0, int y0, int dx, int dy)
{
    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    if(ax == 0 && ay == 0) return RA_UI_SWIPE_NONE;
    if(ax >= ay) {
        if(dx > 0 && x0 < RA_UI_EDGE_PX) return RA_UI_SWIPE_LIBRARY;
        return dx < 0 ? RA_UI_SWIPE_PAGE_NEXT : RA_UI_SWIPE_PAGE_PREV;
    }
    if(dy < 0 && y0 >= RA_UI_H - RA_UI_EDGE_PX) return RA_UI_SWIPE_CONTENTS;
    if(dy > 0 && y0 < RA_UI_EDGE_PX) return RA_UI_SWIPE_SETTINGS;
    return RA_UI_SWIPE_NONE;
}

int ra_ui_on_swipe(ra_ui_t *ui, int x0, int y0, int dx, int dy, int path)
{
    if(ui == NULL || ui->drawer_open || ui->settings_open || lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN))
        return RA_UI_SWIPE_NONE;
    int act = ra_ui_swipe_classify(x0, y0, dx, dy);
    if(act == RA_UI_SWIPE_NONE) {
        ui->swipe_stats.ignored++;
        return act;
    }
    if(path == RA_UI_SWIPE_PATH_GESTURE) ui->swipe_stats.by_gesture++;
    else ui->swipe_stats.by_delta++;
    ui->swipe_stats.last_action = act;
    ui->swipe_stats.last_path = path;
    if(ui->cbs.swiped) ui->cbs.swiped(ui->cbs.ctx, act, path);
    switch(act) {
        case RA_UI_SWIPE_PAGE_NEXT: ra_ui_browse(ui, +1); break;
        case RA_UI_SWIPE_PAGE_PREV: ra_ui_browse(ui, -1); break;
        case RA_UI_SWIPE_CONTENTS:
            ui_status(ui, "swipe: contents");
            ra_ui_set_drawer_open(ui, 1);
            break;
        case RA_UI_SWIPE_SETTINGS:
            ui_status(ui, "swipe: settings");
            ra_ui_set_settings_open(ui, 1);
            break;
        case RA_UI_SWIPE_LIBRARY:
            ui_status(ui, "swipe: library");
            if(ui->cbs.exit_to_library) ui->cbs.exit_to_library(ui->cbs.ctx);
            break;
        default: break;
    }
    return act;
}

void ra_ui_swipe_stats(const ra_ui_t *ui, ra_ui_swipe_stats_t *out)
{
    if(out == NULL) return;
    if(ui == NULL) { lv_memzero(out, sizeof(*out)); return; }
    *out = ui->swipe_stats;
}

/* One-finger swipe tracking on the reader root. Two independent paths:
 *  - LV_EVENT_GESTURE: LVGL's own recogniser (the root is where reader
 *    gestures stop; every reader control has GESTURE_BUBBLE);
 *  - the press/release delta: LVGL drops a gesture when the finger moves
 *    fewer than gesture_min_velocity px between two reads (slow swipes, a
 *    fast touch poll), so on release a move of >= RA_UI_SWIPE_MIN_PX within
 *    RA_UI_SWIPE_MAX_MS counts too.
 * Whichever fires first acts once per press, and the press then produces
 * no click (no tap-to-seek or button action at the end of a swipe).
 * Click suppression depends on movement, not time: a press whose finger
 * travelled >= RA_UI_SWIPE_MIN_PX is never a tap, however slow, even when
 * it is too slow to count as a swipe. */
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

    switch(code) {
        case LV_EVENT_PRESSED:
            ui->sw.down = 1;
            ui->sw.done = 0;
            ui->sw.x0 = ui->sw.x = p.x;
            ui->sw.y0 = ui->sw.y = p.y;
            ui->sw.moved = 0;
            ui->sw.t0 = lv_tick_get();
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
            }
            break;
        case LV_EVENT_PRESS_LOST:
            ui->sw.down = 0;
            break;
        case LV_EVENT_GESTURE: {
            if(!ui->sw.down || ui->sw.done) break;
            lv_dir_t dir = lv_indev_get_gesture_dir(indev);
            int dx = dir == LV_DIR_LEFT ? -RA_UI_SWIPE_MIN_PX : dir == LV_DIR_RIGHT ? RA_UI_SWIPE_MIN_PX : 0;
            int dy = dir == LV_DIR_TOP ? -RA_UI_SWIPE_MIN_PX : dir == LV_DIR_BOTTOM ? RA_UI_SWIPE_MIN_PX : 0;
            if(dx == 0 && dy == 0) break;
            ui->sw.done = 1;
            /* No click at the end of this press, whatever the swipe did. */
            lv_indev_wait_release(indev);
            ra_ui_on_swipe(ui, ui->sw.x0, ui->sw.y0, dx, dy, RA_UI_SWIPE_PATH_GESTURE);
            break;
        }
        case LV_EVENT_RELEASED: {
            if(!ui->sw.down) break;
            ui->sw.down = 0;
            if(ui->sw.done) break;
            int dx = (int)(p.x - ui->sw.x0);
            int dy = (int)(p.y - ui->sw.y0);
            int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
            int moved = (int)ui->sw.moved;
            if(ax > moved) moved = ax;
            if(ay > moved) moved = ay;
            if(moved < RA_UI_SWIPE_MIN_PX) break;           /* a tap: let it click */
            ui->sw.done = 1;
            /* The finger moved: stop LVGL before it sends CLICKED to the
             * pressed widget, whether or not this counts as a swipe. */
            lv_indev_reset(indev, NULL);
            if(lv_tick_elaps(ui->sw.t0) > RA_UI_SWIPE_MAX_MS) break;
            if(ax < RA_UI_SWIPE_MIN_PX && ay < RA_UI_SWIPE_MIN_PX) break;
            ra_ui_on_swipe(ui, ui->sw.x0, ui->sw.y0, dx, dy, RA_UI_SWIPE_PATH_DELTA);
            break;
        }
        default:
            break;
    }
}

/* ---- LVGL event callbacks ------------------------------------------------ */

static void btn_event_cb(lv_event_t *e)
{
    btn_ctx_t *bc = lv_event_get_user_data(e);
    if(bc == NULL || bc->ui == NULL) return;
    ra_ui_t *ui = bc->ui;
    int id = bc->id;
    ui->chrome_tick = lv_tick_get();   /* any chrome interaction postpones auto-hide */

    if(id >= RA_UI_BTN_CHAPTER_BASE) {
        ra_ui_on_chapter_button(ui, id - RA_UI_BTN_CHAPTER_BASE);
        return;
    }
    switch(id) {
        case RA_UI_BTN_DRAWER_TOGGLE:
            ra_ui_set_drawer_open(ui, !ui->drawer_open);
            break;
        case RA_UI_BTN_DRAWER_DONE:
            ra_ui_set_drawer_open(ui, 0);
            break;
        case RA_UI_BTN_LIBRARY:
            ra_ui_set_chrome_open(ui, 0);
            if(ui->drawer_open) ra_ui_set_drawer_open(ui, 0);
            if(ui->settings_open) ra_ui_set_settings_open(ui, 0);
            ui_status(ui, "library");
            if(ui->cbs.exit_to_library) ui->cbs.exit_to_library(ui->cbs.ctx);
            break;
        case RA_UI_BTN_FOLLOW:
            ra_ui_follow(ui);
            break;
        case RA_UI_BTN_PAGE_PREV:
            ra_ui_browse(ui, -1);
            break;
        case RA_UI_BTN_PAGE_NEXT:
            ra_ui_browse(ui, +1);
            break;
        case RA_UI_BTN_PLAY_PAUSE:
            ra_ui_on_play_pause(ui);
            break;
        case RA_UI_BTN_STRIP:
            /* One target: Follow while browsing away, else play/pause. */
            if(ui->strip_follow) ra_ui_follow(ui);
            else {
                /* Spoken sentence on this page while not following: the
                 * play/pause tap also rejoins it (no seek). */
                if(!ui->st.follow && ui->st.audio_ok) ra_ui_follow(ui);
                ra_ui_on_play_pause(ui);
            }
            break;
        case RA_UI_BTN_SETTINGS:
            ra_ui_set_settings_open(ui, 1);
            break;
        case RA_UI_BTN_SETTINGS_DONE:
            ra_ui_set_settings_open(ui, 0);
            break;
        case RA_UI_BTN_REWIND15:
            ra_ui_on_rewind15(ui);
            break;
        case RA_UI_BTN_BOOKMARK:
            ra_ui_on_bookmark(ui);
            break;
        default:
            if(id >= RA_UI_BTN_SET_LIGHT && id <= RA_UI_BTN_SET_FONT_INTER) on_settings_button(ui, id);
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

/* ---- Introspection ------------------------------------------------------- */

const ra_state_t *ra_ui_state(const ra_ui_t *ui)
{
    return ui ? &ui->st : NULL;
}

lv_obj_t *ra_ui_button(ra_ui_t *ui, int button_id)
{
    return ui ? find_button(ui, button_id) : NULL;
}

lv_obj_t *ra_ui_sentence_widget(ra_ui_t *ui, int sentence)
{
    if(ui == NULL) return NULL;
    for(int i = 0; i < ui->label_count; i++) {
        if(ui->page_labels[i].sentence == sentence) return ui->page_labels[i].obj;
    }
    return NULL;
}

int ra_ui_sentence_widget_count(const ra_ui_t *ui)
{
    return ui ? ui->label_count : 0;
}

int ra_ui_page_sentence_count(const ra_ui_t *ui)
{
    return ui ? ui->label_count : 0;
}

int ra_ui_built_page(const ra_ui_t *ui)
{
    return ui ? ui->built_page : -1;
}

int ra_ui_highlighted_sentence(const ra_ui_t *ui)
{
    return ui ? ui->highlighted : -1;
}

int ra_ui_follow_enabled_ui(const ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return 0;
    if(wrong_audio(ui)) return 0;
    return ui->st.follow ? 1 : 0;
}

int ra_ui_wrong_audio_ui(const ra_ui_t *ui)
{
    return ui ? wrong_audio(ui) : 0;
}

int ra_ui_layout_overflow_px(const ra_ui_t *ui)
{
    return ui ? ui->layout_overflow_px : 0;
}

const char *ra_ui_status_text(const ra_ui_t *ui)
{
    if(ui == NULL || ui->status_label == NULL) return "";
    return lv_label_get_text(ui->status_label);
}

const char *ra_ui_notice_text(const ra_ui_t *ui)
{
    return ui ? ui->notice : "";
}

uint32_t ra_ui_lv_set_count(const ra_ui_t *ui)
{
    return ui ? ui->stat_lv_sets : 0;
}

uint32_t ra_ui_refresh_count(const ra_ui_t *ui)
{
    return ui ? ui->stat_refreshes : 0;
}

void ra_ui_reset_counters(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->stat_lv_sets = 0;
    ui->stat_refreshes = 0;
}

int ra_ui_figure_slot(const ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->figure_slot == NULL || ui->chapter == NULL) return -1;
    if(sentence < 0 || sentence >= ui->chapter->sentence_count) return -1;
    return ui->figure_slot[sentence] ? (int)ui->figure_slot[sentence] - 1 : -1;
}

const char *ra_ui_strip_text(const ra_ui_t *ui)
{
    return (ui && ui->strip_label) ? lv_label_get_text(ui->strip_label) : "";
}

int ra_ui_strip_follow(const ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL || wrong_audio(ui)) return 0;
    return ui->strip_follow;
}

const char *ra_ui_position_text(const ra_ui_t *ui)
{
    return (ui && ui->menu_label) ? lv_label_get_text(ui->menu_label) : "";
}

int ra_ui_chapter_button_count(const ra_ui_t *ui)
{
    return ui ? ui->chapter_btn_count : 0;
}

lv_obj_t *ra_ui_root(const ra_ui_t *ui)
{
    return ui ? ui->root : NULL;
}

/* ---- F7 hardware-key echo --------------------------------------------------- */

void ra_ui_key_echo_flags(ra_ui_t *ui, int action, int flags)
{
    if(ui == NULL || ui->edge == NULL) return;
    /* Nothing to see under the Library: no work either. */
    if(lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) return;
    int glyph;
    switch(action) {
        case RA_UI_ECHO_PLAY:  glyph = RA_EDGE_GLYPH_PLAY; break;
        case RA_UI_ECHO_PAUSE: glyph = RA_EDGE_GLYPH_PAUSE; break;
        case RA_UI_ECHO_NEXT:  glyph = RA_EDGE_GLYPH_NEXT; break;
        case RA_UI_ECHO_PREV:  glyph = RA_EDGE_GLYPH_PREV; break;
        default:               glyph = RA_EDGE_GLYPH_NA; break;
    }
    int still = ui->set.reduce_motion || (flags & RA_UI_ECHO_LOW_LEAD);
    ra_edge_press(ui->edge, RA_EDGE_KEY_PLAY, glyph, still ? RA_EDGE_STATIC : 0);
}

void ra_ui_key_echo(ra_ui_t *ui, int action)
{
    ra_ui_key_echo_flags(ui, action, 0);
}

void ra_ui_key_edge(ra_ui_t *ui, int key, int down, int flags)
{
    if(ui == NULL || ui->edge == NULL) return;
    if(lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) return;
    int still = ui->set.reduce_motion || (flags & RA_UI_ECHO_LOW_LEAD);
    if(down) ra_edge_key_down(ui->edge, key, still ? RA_EDGE_STATIC : 0);
    else ra_edge_key_up(ui->edge, key);
}

struct ra_edge *ra_ui_edge(const ra_ui_t *ui)
{
    return ui ? ui->edge : NULL;
}
