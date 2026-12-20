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

/* ---- Palette (iOS reading-app paper + muted slate accent) ----------------- */
/* Guidance from the Claude design consult: paper / ink / hairline / warm
 * marker highlight / one slate accent; no heavy brick-red blocks or web pills. */
#define COL_PAPER         0xF6F0E4u  /* page background: warm paper             */
#define COL_PAPER_HOVER   0xEADDC3u  /* pressed / hover fill on transparent btns */
#define COL_CHROME        0xEDE4D4u  /* on-demand top/bottom bars               */
#define COL_DRAWER        0xF1E9DAu  /* bottom sheet                            */
#define COL_CARD          0xF7F0E2u  /* outline rows                            */
#define COL_ROW_CURRENT   0xE6DAC2u  /* current chapter row                     */
#define COL_INK           0x2A2520u  /* primary text: dark warm ink             */
#define COL_INK_BODY      0x332C25u  /* inactive body text (slightly soft)      */
#define COL_INK_SOFT      0x8C8170u  /* secondary text                          */
#define COL_INK_FAINT     0xC5B9A4u  /* disabled arrows                         */
#define COL_HAIR          0xDCCFB8u  /* hairlines / borders                     */
#define COL_HILITE        0xEBDABAu  /* active-sentence warm marker             */
#define COL_ACCENT        0x4A5E73u  /* muted slate: Follow / progress / chrome */
#define COL_ACCENT_DARK   0x394A5Cu  /* pressed accent                          */
#define COL_CREAM         0xFFF9EEu  /* text on accent                          */
#define COL_TRACK         0xE3D6BEu  /* progress track / handle                 */
#define COL_BADGE         0xE8DCC6u  /* MOCK badge                              */
#define COL_BADGE_INK     0x7A6E5Au

#define COL_PAPER_HEX(c)  lv_color_hex(c)

/* ---- Internal types ------------------------------------------------------ */
typedef struct {
    ra_ui_t *ui;
    int id;
} btn_ctx_t;

typedef struct {
    int sentence;
    lv_obj_t *obj;
} page_label_t;

struct ra_ui {
    ra_ui_callbacks_t cbs;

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
    lv_obj_t *chrome_play_btn;
    lv_obj_t *chrome_play_label;
    lv_obj_t *chrome_rewind_btn;
    lv_obj_t *chrome_bookmark_btn;
    lv_timer_t *chrome_timer;
    uint32_t chrome_tick;
    int chrome_open;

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

    /* bottom action row */
    lv_obj_t *status_label;
    lv_obj_t *follow_btn;
    lv_obj_t *follow_label;
    lv_obj_t *menu_btn;
    lv_obj_t *menu_label;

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
    lv_obj_t *chapter_btn[RA_UI_MAX_CHAPTER_BUTTONS];
    lv_obj_t *chapter_btn_label[RA_UI_MAX_CHAPTER_BUTTONS];
    int chapter_btn_count;
    lv_obj_t *save_btn;
    lv_obj_t *save_label;
    lv_obj_t *info_label;

    /* chapter binding */
    ra_chapter_t *chapter;
    const char *const *texts;
    const uint8_t *para_start;
    int chapter_serial;
    int built_serial;
    int built_page;
    int label_count;
    page_label_t page_labels[RA_MAX_SENTENCES];
    int highlighted;
    int layout_overflow_px;
    char book_title[RA_TITLE_CAP];

    /* transient notice */
    char notice[48];
    lv_timer_t *notice_timer;

    int drawer_open;

    btn_ctx_t btn_ctx[RA_UI_BTN_COUNT];
    lv_obj_t *buttons[RA_UI_BTN_COUNT];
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

static lv_obj_t *find_button(ra_ui_t *ui, int id)
{
    if(id < 0 || id >= RA_UI_BTN_COUNT) return NULL;
    return ui->buttons[id];
}

/* Forward declarations of callbacks. */
static void btn_event_cb(lv_event_t *e);
static void sentence_event_cb(lv_event_t *e);
static void gesture_event_cb(lv_event_t *e);
static void notice_timer_cb(lv_timer_t *t);
static void chrome_timer_cb(lv_timer_t *t);
static void chrome_toggle(ra_ui_t *ui);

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
    /* Reading mode has no permanent app bar: the chapter heading is part of
     * the page typography (chapter_label is bottom-aligned in refresh). */
    ui->chapter_label = mk_label(ui->root, 16, 45, RA_UI_TEXT_COL_W, 44, "", &lv_font_montserrat_20,
                                 COL_INK, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
}

static void build_reader(ra_ui_t *ui)
{
    /* Paged text column: one clickable lv_label per sentence. */
    ui->text_area = mk_box(ui->root, 0, RA_UI_TEXT_COL_Y, RA_UI_W, RA_UI_TEXT_COL_H,
                           COL_PAPER, LV_OPA_COVER, 0);
    lv_obj_add_flag(ui->text_area, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_left(ui->text_area, RA_UI_TEXT_COL_X, 0);
    lv_obj_set_style_pad_right(ui->text_area,
                               RA_UI_W - RA_UI_TEXT_COL_X - RA_UI_TEXT_COL_W, 0);
    lv_obj_set_style_pad_top(ui->text_area, RA_UI_COL_PAD_V, 0);
    lv_obj_set_style_pad_bottom(ui->text_area, RA_UI_COL_PAD_V, 0);
    lv_obj_set_style_pad_row(ui->text_area, RA_UI_SENT_GAP, 0);
    lv_obj_set_flex_flow(ui->text_area, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ui->text_area, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_add_event_cb(ui->text_area, gesture_event_cb, LV_EVENT_GESTURE, ui);

    /* Invisible edge tap zones: no permanent arrows or pill buttons. A very
     * faint chevron is the only hint; the zones never overlap body text. */
    ui->prev_btn = mk_button(ui->root, 0, RA_UI_TEXT_COL_Y, RA_UI_PAGE_ZONE_W, RA_UI_TEXT_COL_H,
                             COL_PAPER, LV_OPA_TRANSP, COL_PAPER, 0, COL_PAPER_HOVER, 0,
                             LV_SYMBOL_LEFT, COL_INK_FAINT, &lv_font_montserrat_20,
                             &ui->prev_label);
    ui->next_btn = mk_button(ui->root, RA_UI_W - RA_UI_PAGE_ZONE_W, RA_UI_TEXT_COL_Y,
                             RA_UI_PAGE_ZONE_W, RA_UI_TEXT_COL_H,
                             COL_PAPER, LV_OPA_TRANSP, COL_PAPER, 0, COL_PAPER_HOVER, 0,
                             LV_SYMBOL_RIGHT, COL_INK_FAINT, &lv_font_montserrat_20,
                             &ui->next_label);
    lv_obj_set_style_bg_opa(ui->prev_btn, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(ui->next_btn, LV_OPA_TRANSP, LV_STATE_PRESSED);
    wire_button(ui, ui->prev_btn, RA_UI_BTN_PAGE_PREV);
    wire_button(ui, ui->next_btn, RA_UI_BTN_PAGE_NEXT);
}

static void build_progress(ra_ui_t *ui)
{
    /* Quiet footer: a hairline progress rule, a tiny page count and a quiet
     * demo/notice line — no pills, no permanent transport. */
    ui->page_label = mk_label(ui->root, 186, 392, 40, 18, "1 / 1", &lv_font_montserrat_14,
                              COL_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);

    ui->progress_bar = lv_bar_create(ui->root);
    lv_obj_remove_style_all(ui->progress_bar);
    strip_scroll(ui->progress_bar);
    lv_obj_remove_flag(ui->progress_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(ui->progress_bar, 16, 384);
    lv_obj_set_size(ui->progress_bar, 210, 2);
    lv_obj_set_style_radius(ui->progress_bar, 1, 0);
    lv_obj_set_style_bg_color(ui->progress_bar, COL_PAPER_HEX(COL_TRACK), 0);
    lv_obj_set_style_bg_opa(ui->progress_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ui->progress_bar, 1, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(ui->progress_bar, COL_PAPER_HEX(COL_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ui->progress_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_bar_set_range(ui->progress_bar, 0, 1000);
    lv_bar_set_value(ui->progress_bar, 0, LV_ANIM_OFF);
}

static void build_actions(ra_ui_t *ui)
{
    /* Quiet reading-mode line: demo disclosure / wrong-audio warning / notice. */
    ui->demo_label = mk_label(ui->root, 16, 392, 166, 18, "Demo - mock audio", &lv_font_montserrat_14,
                              COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);

    /* Status text is kept for introspection and the chrome drawer; reading mode
     * uses demo_label instead of a permanent status line. */
    ui->status_label = mk_label(ui->root, 16, 404, 146, 18, "", &lv_font_montserrat_14,
                                COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(ui->status_label, LV_OBJ_FLAG_HIDDEN);

    /* On-demand Follow pill: only exists while browsing with valid audio. */
    ui->follow_btn = mk_button(ui->root, 84, 346, 72, 26,
                               COL_ACCENT, LV_OPA_COVER, COL_ACCENT, 0, COL_ACCENT_DARK, 13,
                               "Follow", COL_CREAM, &lv_font_montserrat_14, &ui->follow_label);
    wire_button(ui, ui->follow_btn, RA_UI_BTN_FOLLOW);
}

static void chrome_strip_cb(lv_event_t *e);
static void chrome_done_cb(lv_event_t *e);

static void build_chrome(ra_ui_t *ui)
{
    /* Invisible tap strips at the top/bottom page margin reveal the chrome.
     * They never overlap sentence labels (text column starts at y=74). */
    ui->chrome_strip_top = mk_button(ui->root, 0, 0, RA_UI_W, 20,
                                     COL_PAPER, LV_OPA_TRANSP, COL_PAPER, 0, COL_PAPER_HOVER, 0,
                                     "", COL_INK, &lv_font_montserrat_14, NULL);
    strip_scroll(ui->chrome_strip_top);
    lv_obj_add_event_cb(ui->chrome_strip_top, chrome_strip_cb, LV_EVENT_CLICKED, ui);

    ui->chrome_strip_bottom = mk_button(ui->root, 0, 410, RA_UI_W, 22,
                                        COL_PAPER, LV_OPA_TRANSP, COL_PAPER, 0, COL_PAPER_HOVER, 0,
                                        "", COL_INK, &lv_font_montserrat_14, NULL);
    strip_scroll(ui->chrome_strip_bottom);
    lv_obj_add_event_cb(ui->chrome_strip_bottom, chrome_strip_cb, LV_EVENT_CLICKED, ui);

    /* ---- Top nav bar (y 0..34): Chapters | book title | MOCK | Done ------- */
    ui->chrome_top = mk_box(ui->root, 0, 0, RA_UI_W, 34, COL_CHROME, LV_OPA_COVER, 0);
    lv_obj_t *top_line = mk_box(ui->chrome_top, 0, 33, RA_UI_W, 1, COL_HAIR, LV_OPA_COVER, 0);
    (void)top_line;

    ui->menu_btn = mk_button(ui->chrome_top, 0, 2, 74, 30,
                             COL_CHROME, LV_OPA_TRANSP, COL_CHROME, 0, COL_PAPER_HOVER, 8,
                             "Chapters", COL_ACCENT, &lv_font_montserrat_14, &ui->menu_label);
    wire_button(ui, ui->menu_btn, RA_UI_BTN_DRAWER_TOGGLE);

    /* On a 240 px bar, book title + Chapters + badge + Done is too cramped.
     * Keep the nav bar native: Chapters on the left, honest MOCK badge in the
     * centre, Done on the right. The book title lives in the reading surface. */
    ui->book_label = mk_label(ui->chrome_top, 0, 0, 1, 1, "", &lv_font_montserrat_14,
                              COL_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(ui->book_label, LV_OBJ_FLAG_HIDDEN);

    ui->badge = mk_box(ui->chrome_top, 98, 9, 44, 16, COL_BADGE, LV_OPA_COVER, 8);
    ui->badge_label = mk_label(ui->badge, 0, 0, 44, 16, "MOCK", &lv_font_montserrat_14,
                               COL_BADGE_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);

    ui->chrome_done_btn = mk_button(ui->chrome_top, 198, 2, 40, 30,
                                    COL_CHROME, LV_OPA_TRANSP, COL_CHROME, 0, COL_PAPER_HOVER, 8,
                                    "Done", COL_ACCENT, &lv_font_montserrat_14, NULL);
    lv_obj_add_event_cb(ui->chrome_done_btn, chrome_done_cb, LV_EVENT_CLICKED, ui);

    /* ---- Bottom toolbar (y 386..432): -15s | Play/Pause | Bookmark -------- */
    ui->chrome_bottom = mk_box(ui->root, 0, 386, RA_UI_W, RA_UI_H - 386, COL_CHROME, LV_OPA_COVER, 0);
    lv_obj_t *bot_line = mk_box(ui->chrome_bottom, 0, 0, RA_UI_W, 1, COL_HAIR, LV_OPA_COVER, 0);
    (void)bot_line;

    ui->chrome_rewind_btn = mk_button(ui->chrome_bottom, 12, 8, 72, 32,
                                      COL_CHROME, LV_OPA_TRANSP, COL_CHROME, 0, COL_PAPER_HOVER, 16,
                                      "-15s", COL_INK, &lv_font_montserrat_14, &ui->rewind_label);
    wire_button(ui, ui->chrome_rewind_btn, RA_UI_BTN_REWIND15);

    ui->chrome_play_btn = mk_button(ui->chrome_bottom, 92, 6, 56, 34,
                                    COL_ACCENT, LV_OPA_COVER, COL_ACCENT, 0, COL_ACCENT_DARK, 17,
                                    "Pause", COL_CREAM, &lv_font_montserrat_14, &ui->chrome_play_label);
    wire_button(ui, ui->chrome_play_btn, RA_UI_BTN_PLAY_PAUSE);

    ui->chrome_bookmark_btn = mk_button(ui->chrome_bottom, 156, 8, 74, 32,
                                        COL_CHROME, LV_OPA_TRANSP, COL_CHROME, 0, COL_PAPER_HOVER, 16,
                                        "Bookmark", COL_ACCENT, &lv_font_montserrat_14, NULL);
    wire_button(ui, ui->chrome_bookmark_btn, RA_UI_BTN_BOOKMARK);

    lv_obj_add_flag(ui->chrome_top, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ui->chrome_bottom, LV_OBJ_FLAG_HIDDEN);
    ui->chrome_open = 0;
}

static void build_drawer(ra_ui_t *ui)
{
    /* Subdued bottom sheet: transport, chapter list, bookmark, mock time. */
    ui->drawer = mk_box(ui->root, 0, 142, RA_UI_W, RA_UI_H - 142, COL_DRAWER, LV_OPA_COVER, 16);
    lv_obj_set_style_border_color(ui->drawer, COL_PAPER_HEX(COL_HAIR), 0);
    lv_obj_set_style_border_width(ui->drawer, 1, 0);

    ui->drawer_handle = mk_box(ui->drawer, 102, 8, 36, 4, COL_INK_FAINT, LV_OPA_COVER, 2);

    ui->drawer_title = mk_label(ui->drawer, 16, 17, 146, 28, "Listen", &lv_font_montserrat_20,
                                COL_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);

    ui->done_btn = mk_button(ui->drawer, 174, 16, 52, 28,
                             COL_DRAWER, LV_OPA_TRANSP, COL_DRAWER, 0, COL_PAPER_HOVER, 8,
                             "Done", COL_ACCENT, &lv_font_montserrat_14, &ui->done_label);
    wire_button(ui, ui->done_btn, RA_UI_BTN_DRAWER_DONE);

    /* Play/pause and rewind for the MOCK transport (no physical buttons). */
    ui->play_btn = mk_button(ui->drawer, 16, 54, 100, 36,
                             COL_ACCENT, LV_OPA_COVER, COL_ACCENT, 0, COL_ACCENT_DARK, 10,
                             "Play", COL_CREAM, &lv_font_montserrat_14, &ui->play_label);
    wire_button(ui, ui->play_btn, RA_UI_BTN_PLAY_PAUSE);

    ui->rewind_btn = mk_button(ui->drawer, 124, 54, 100, 36,
                               COL_CARD, LV_OPA_COVER, COL_HAIR, 1, COL_PAPER_HOVER, 10,
                               "Rewind 15s", COL_INK, &lv_font_montserrat_14, &ui->rewind_label);
    wire_button(ui, ui->rewind_btn, RA_UI_BTN_REWIND15);

    ui->chapters_label = mk_label(ui->drawer, 16, 102, 208, 18, "Chapters",
                                  &lv_font_montserrat_14, COL_INK_SOFT,
                                  LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);

    /* Scrollable chapter list (two rows visible, more scroll). */
    ui->chapter_list = mk_box(ui->drawer, 16, 120, 208, 80, COL_DRAWER, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(ui->chapter_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ui->chapter_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ui->chapter_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_row(ui->chapter_list, 4, 0);
    lv_obj_set_style_pad_right(ui->chapter_list, 2, 0);
    lv_obj_set_flex_flow(ui->chapter_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ui->chapter_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    int n = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : 0;
    if(n < 0) n = 0;
    if(n > RA_UI_MAX_CHAPTER_BUTTONS) n = RA_UI_MAX_CHAPTER_BUTTONS;
    ui->chapter_btn_count = n;
    for(int i = 0; i < n; i++) {
        char text[RA_TITLE_CAP];
        const char *t = (ui->cbs.chapter_title) ? ui->cbs.chapter_title(ui->cbs.ctx, i) : NULL;
        lv_strlcpy(text, t ? t : "Untitled chapter", sizeof(text));

        lv_obj_t *row = lv_button_create(ui->chapter_list);
        lv_obj_remove_style_all(row);
        strip_scroll(row);
        lv_obj_set_size(row, 204, 38);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_bg_color(row, COL_PAPER_HEX(COL_CARD), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(row, COL_PAPER_HEX(COL_HAIR), 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_left(row, 12, 0);
        lv_obj_set_style_pad_right(row, 8, 0);
        lv_obj_set_style_bg_color(row, COL_PAPER_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);

        lv_obj_t *l = lv_label_create(row);
        lv_obj_remove_style_all(l);
        lv_obj_set_width(l, 180);
        lv_obj_set_height(l, 18);   /* one line; DOTS ellipsizes anything longer */
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, COL_PAPER_HEX(COL_INK), 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(l, text);

        ui->chapter_btn[i] = row;
        ui->chapter_btn_label[i] = l;
        ui->buttons[RA_UI_BTN_CHAPTER_BASE + i] = row;
        wire_button(ui, row, RA_UI_BTN_CHAPTER_BASE + i);
    }

    ui->save_btn = mk_button(ui->drawer, 16, 208, 208, 34,
                             COL_CARD, LV_OPA_COVER, COL_HAIR, 1, COL_PAPER_HOVER, 10,
                             "Save listening position", COL_INK, &lv_font_montserrat_14,
                             &ui->save_label);
    wire_button(ui, ui->save_btn, RA_UI_BTN_BOOKMARK);

    ui->info_label = mk_label(ui->drawer, 16, 251, 208, 18, "", &lv_font_montserrat_14,
                              COL_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);

    lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
    ui->drawer_open = 0;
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
    ui->chapter_btn_count = 0;

    /* Paint the parent with paper too so the window edge matches. */
    lv_obj_set_style_bg_color(parent, COL_PAPER_HEX(COL_PAPER), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);

    ui->root = mk_box(parent, 0, 0, RA_UI_W, RA_UI_H, COL_PAPER, LV_OPA_COVER, 0);

    build_header(ui);
    build_reader(ui);
    build_progress(ui);
    build_actions(ui);
    build_chrome(ui);
    build_drawer(ui);

    ui->notice_timer = lv_timer_create(notice_timer_cb, 2000, ui);
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);
    ui->chrome_timer = lv_timer_create(chrome_timer_cb, 200, ui);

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
    if(ui->root) {
        lv_obj_delete(ui->root);
        ui->root = NULL;
    }
    lv_free(ui);
}

/* ---- Pagination using real LVGL text metrics ----------------------------- */

static int sentence_item_height(const char *text, int paragraph_start)
{
    lv_point_t sz;
    lv_text_get_size(&sz, text ? text : "", &lv_font_montserrat_20, 0,
                     RA_UI_TEXT_LINE_SPACE, RA_UI_SENT_TEXT_W, LV_TEXT_FLAG_NONE);
    return (int)sz.y + 2 * RA_UI_SENT_PAD_V + (paragraph_start ? RA_UI_PARA_EXTRA : 0);
}

int ra_ui_paginate(ra_chapter_t *ch, const char *const *texts,
                   const uint8_t *para_start, int *out_max_used_px)
{
    uint16_t first[RA_MAX_PAGES];
    int pages = 0;
    int used = 0;
    int max_used = 0;

    if(out_max_used_px) *out_max_used_px = 0;
    if(ch == NULL || texts == NULL || ch->sentence_count <= 0) return RA_ERR_ARG;

    first[pages++] = 0;
    for(int i = 0; i < ch->sentence_count; i++) {
        int para = (para_start != NULL && para_start[i]) ? 1 : 0;
        int item_h = sentence_item_height(texts[i], para);
        int need = (used == 0 ? 0 : RA_UI_SENT_GAP) + item_h;

        if(used > 0 && used + need > RA_UI_PAGE_BUDGET) {
            if(pages >= RA_MAX_PAGES) return RA_ERR_FULL;
            if(used > max_used) max_used = used;
            first[pages++] = (uint16_t)i;
            used = 0;
            need = item_h;
        }
        used += need;
    }
    if(used > max_used) max_used = used;
    if(out_max_used_px) *out_max_used_px = max_used;
    return ra_chapter_set_pages(ch, first, pages);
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
        int active = (pl->sentence == hi);
        if(active) shown = hi;
        lv_obj_set_style_bg_opa(pl->obj, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(pl->obj,
                                    COL_PAPER_HEX(active ? COL_INK : COL_INK_BODY), 0);
    }
    ui->highlighted = shown;
}

static void rebuild_page(ra_ui_t *ui)
{
    ra_chapter_t *ch = ui->chapter;

    lv_obj_clean(ui->text_area);
    ui->label_count = 0;
    ui->highlighted = -1;
    ui->layout_overflow_px = 0;
    ui->built_page = -1;

    if(ch == NULL || ch->sentence_count <= 0 || ui->texts == NULL) {
        lv_obj_t *l = mk_label(ui->text_area, 0, 0, RA_UI_TEXT_COL_W, 24,
                               "This chapter has no text.", &lv_font_montserrat_20,
                               COL_INK_SOFT, LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
        (void)l;
        ui->built_serial = ui->chapter_serial;
        return;
    }

    int pages = ch->page_count > 0 ? ch->page_count : 1;
    int page = clamp_i32((int)ui->st.page, 0, pages - 1);
    int first = -1, last = -1;
    for(int s = 0; s < ch->sentence_count; s++) {
        if((int)ch->sentence_page[s] == page) {
            if(first < 0) first = s;
            last = s + 1;
        }
        else if(first >= 0) {
            break;
        }
    }
    if(first < 0) first = last = 0;

    for(int s = first; s < last; s++) {
        int para = (ui->para_start != NULL && ui->para_start[s]) ? 1 : 0;
        lv_obj_t *l = lv_label_create(ui->text_area);
        lv_obj_remove_style_all(l);
        strip_scroll(l);
        lv_label_set_text(l, ui->texts[s]);
        lv_obj_set_width(l, RA_UI_TEXT_COL_W);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, COL_PAPER_HEX(COL_INK), 0);
        lv_obj_set_style_text_line_space(l, RA_UI_TEXT_LINE_SPACE, 0);
        lv_obj_set_style_pad_left(l, RA_UI_SENT_PAD_H, 0);
        lv_obj_set_style_pad_right(l, RA_UI_SENT_PAD_H, 0);
        lv_obj_set_style_pad_top(l, RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0), 0);
        lv_obj_set_style_pad_bottom(l, RA_UI_SENT_PAD_V, 0);
        lv_obj_set_style_radius(l, RA_UI_SENT_RADIUS, 0);
        lv_obj_set_style_bg_color(l, COL_PAPER_HEX(COL_HILITE), 0);
        lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(l, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(l, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_user_data(l, (void *)(intptr_t)s);
        lv_obj_add_event_cb(l, sentence_event_cb, LV_EVENT_CLICKED, ui);

        ui->page_labels[ui->label_count].sentence = s;
        ui->page_labels[ui->label_count].obj = l;
        ui->label_count++;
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

/* ---- Refresh ------------------------------------------------------------- */

static int notice_active(const ra_ui_t *ui)
{
    return ui->notice[0] != '\0';
}

static int wrong_audio(const ra_ui_t *ui)
{
    return ui->st.chapter != NULL && ui->st.has_audio && !ui->st.audio_ok;
}

void ra_ui_refresh(ra_ui_t *ui)
{
    if(ui == NULL) return;

    ra_chapter_t *ch = ui->chapter;
    if(ch == NULL || ui->st.chapter == NULL) {
        lv_label_set_text(ui->chapter_label, "No chapter");
        lv_label_set_text(ui->demo_label, "");
        lv_label_set_text(ui->status_label, "");
        lv_label_set_text(ui->page_label, "0 / 0");
        return;
    }

    int wrong = wrong_audio(ui);
    int notice = notice_active(ui);
    int pages = page_count_of(ui) > 0 ? (int)page_count_of(ui) : 1;
    int page = clamp_i32((int)ui->st.page, 0, pages - 1);

    /* Page labels are rebuilt only when the chapter binding or page changes. */
    if(ui->built_serial != ui->chapter_serial || ui->built_page != page) {
        rebuild_page(ui);
    }
    apply_highlight(ui);

    /* Reading-mode chapter heading: part of the page, bottom-aligned above the
     * text column (one line if it fits, up to two lines otherwise). */
    {
        const char *title = ch->title;
        lv_point_t one;
        int th;
        lv_text_get_size(&one, title, &lv_font_montserrat_20, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        th = (int)one.y;
        if(one.x > RA_UI_TEXT_COL_W) {
            lv_point_t wrapped;
            lv_text_get_size(&wrapped, title, &lv_font_montserrat_20, 0, 0,
                             RA_UI_TEXT_COL_W, LV_TEXT_FLAG_NONE);
            th = (int)wrapped.y;
        }
        if(th > 44) th = 44;
        if(th < 22) th = 22;
        lv_obj_set_pos(ui->chapter_label, 16, RA_UI_HEADER_H - 5 - th);
        lv_obj_set_size(ui->chapter_label, RA_UI_TEXT_COL_W, th);
        lv_label_set_long_mode(ui->chapter_label, LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(ui->chapter_label, title);
    }

    /* Chrome top bar: book title + honest MOCK/ERR badge. */
    if(wrong) {
        lv_label_set_text(ui->book_label, "Wrong audio");
        lv_obj_set_style_text_color(ui->book_label, COL_PAPER_HEX(COL_ACCENT), 0);
        lv_obj_set_style_bg_color(ui->badge, COL_PAPER_HEX(COL_ACCENT), 0);
        lv_label_set_text(ui->badge_label, "ERR");
        lv_obj_set_style_text_color(ui->badge_label, COL_PAPER_HEX(COL_CREAM), 0);
    }
    else {
        lv_label_set_text(ui->book_label, ui->book_title);
        lv_obj_set_style_text_color(ui->book_label, COL_PAPER_HEX(COL_INK), 0);
        lv_obj_set_style_bg_color(ui->badge, COL_PAPER_HEX(COL_BADGE), 0);
        lv_label_set_text(ui->badge_label, "MOCK");
        lv_obj_set_style_text_color(ui->badge_label, COL_PAPER_HEX(COL_BADGE_INK), 0);
    }

    /* Progress strip: chapter position (per-mille of the chapter range). */
    int value = 0;
    if(!wrong) {
        int64_t span = (int64_t)ch->end_ms - (int64_t)ch->start_ms;
        int64_t rel = (int64_t)ui->st.media_ms - (int64_t)ch->start_ms;
        if(ui->st.chapter_ended) {
            value = 1000;
        }
        else if(span > 0) {
            int64_t v = rel * 1000 / span;
            value = (int)clamp_i32((int32_t)v, 0, 1000);
        }
    }
    lv_bar_set_value(ui->progress_bar, value, LV_ANIM_OFF);
    char buf[64];
    lv_snprintf(buf, sizeof(buf), "%d / %d", page + 1, pages);
    lv_label_set_text(ui->page_label, buf);

    /* Edge hints dim at the ends of the chapter. */
    lv_obj_set_style_text_color(ui->prev_label,
                                COL_PAPER_HEX(page <= 0 ? COL_INK_FAINT : COL_INK_SOFT), 0);
    lv_obj_set_style_text_color(ui->next_label,
                                COL_PAPER_HEX(page >= pages - 1 ? COL_INK_FAINT : COL_INK_SOFT), 0);

    /* Status string (for tests / hosts) and Follow affordance. */
    const char *status;
    int show_follow = 0;
    uint32_t status_color = COL_INK_SOFT;
    if(wrong) {
        status = "Wrong audio";
        status_color = COL_ACCENT;
    }
    else if(notice) {
        status = ui->notice;
        status_color = COL_ACCENT;
    }
    else if(ui->st.chapter_ended && ui->st.follow) {
        status = "End of chapter";
    }
    else if(ui->st.follow) {
        status = ui->st.playing ? "Narrating" : "Paused";
    }
    else {
        status = "Browsing";
        show_follow = 1;
    }
    lv_label_set_text(ui->status_label, status);
    lv_obj_set_style_text_color(ui->status_label, COL_PAPER_HEX(status_color), 0);

    if(show_follow) lv_obj_remove_flag(ui->follow_btn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(ui->follow_btn, LV_OBJ_FLAG_HIDDEN);

    /* Quiet reading-mode footer line: notice > wrong audio > reader-only >
     * demo disclosure. Never loud in the reading surface, never hidden. */
    const char *quiet;
    uint32_t quiet_color = COL_INK_SOFT;
    if(wrong) {
        quiet = "Wrong audio - follow off";
        quiet_color = COL_ACCENT;
    }
    else if(notice) {
        quiet = ui->notice;
        quiet_color = COL_ACCENT;
    }
    else if(ui->st.chapter_ended && ui->st.follow) {
        quiet = "End of chapter";
    }
    else if(!ui->st.audio_ok && !ui->st.has_audio) {
        quiet = "Reader only - audio not linked";
    }
    else {
        quiet = "Demo - mock audio";
    }
    lv_label_set_text(ui->demo_label, quiet);
    lv_obj_set_style_text_color(ui->demo_label, COL_PAPER_HEX(quiet_color), 0);

    /* Chrome bottom toolbar + drawer labels. */
    if(ui->chrome_play_label) lv_label_set_text(ui->chrome_play_label, ui->st.playing ? "Pause" : "Play");
    lv_label_set_text(ui->play_label, ui->st.playing ? "Pause" : "Play");

    int cur = ui->cbs.current_chapter ? ui->cbs.current_chapter(ui->cbs.ctx) : -1;
    for(int i = 0; i < ui->chapter_btn_count; i++) {
        lv_obj_t *row = ui->chapter_btn[i];
        int is_cur = (i == cur);
        lv_obj_set_style_bg_color(row, COL_PAPER_HEX(is_cur ? COL_ROW_CURRENT : COL_CARD), 0);
        lv_obj_set_style_bg_opa(row, is_cur ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, is_cur ? 1 : 0, 0);
        lv_obj_set_style_border_color(row, COL_PAPER_HEX(COL_ACCENT), 0);
        lv_obj_set_style_border_opa(row, is_cur ? 90 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, is_cur ? 1 : 0, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    }

    char t_cur[16], t_tot[16];
    fmt_clock(t_cur, sizeof(t_cur), wrong ? 0 : ui->st.media_ms);
    fmt_clock(t_tot, sizeof(t_tot), (int32_t)ch->audio_duration_ms);
    if(notice) {
        lv_label_set_text(ui->info_label, ui->notice);
        lv_obj_set_style_text_color(ui->info_label, COL_PAPER_HEX(COL_ACCENT), 0);
    }
    else {
        lv_snprintf(buf, sizeof(buf), "MOCK audio \xE2\x80\xA2 %s / %s", t_cur, t_tot);
        lv_label_set_text(ui->info_label, buf);
        lv_obj_set_style_text_color(ui->info_label, COL_PAPER_HEX(COL_INK_SOFT), 0);
    }

    if(ui->drawer_open && cur >= 0 && cur < ui->chapter_btn_count && ui->cbs.current_chapter) {
        lv_obj_scroll_to_view(ui->chapter_btn[cur], LV_ANIM_OFF);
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
    ui->chapter_serial++;
    ui->built_serial = -1;
    ui->built_page = -1;
    ui->notice[0] = '\0';
    if(ui->notice_timer) lv_timer_pause(ui->notice_timer);

    ra_state_open_chapter(&ui->st, ch, opts->media_ms, opts->audio_id,
                          opts->playing, opts->start_following);
    if(!ui->drawer_open) ra_ui_set_chrome_open(ui, 0);
    ra_ui_refresh(ui);
}

uint32_t ra_ui_update(ra_ui_t *ui, const char *audio_id, int32_t media_ms,
                      int playing)
{
    if(ui == NULL) return RA_CHANGE_NONE;
    uint32_t change = ra_state_update(&ui->st, audio_id, media_ms, playing);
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
        ra_ui_set_notice(ui, "Wrong audio");
        ui_status(ui, "follow refused: wrong audio");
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

    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, "Wrong audio");
        ui_status(ui, "tap refused: wrong audio");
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
    /* A direct sentence tap returns to the clean reading surface. */
    if(ui->chrome_open && !ui->drawer_open) {
        ra_ui_set_chrome_open(ui, 0);
        ra_ui_refresh(ui);
    }
}

void ra_ui_on_play_pause(ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return;
    if(!ui->st.audio_ok) {
        ra_ui_set_notice(ui, "Wrong audio");
        ui_status(ui, "transport refused: wrong audio");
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
        ra_ui_set_notice(ui, "Wrong audio");
        ui_status(ui, "rewind refused: wrong audio");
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
    if(ui == NULL || ui->chrome_top == NULL || ui->chrome_bottom == NULL) return;
    ui->chrome_open = open ? 1 : 0;
    if(ui->chrome_open) {
        lv_obj_remove_flag(ui->chrome_top, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(ui->chrome_bottom, LV_OBJ_FLAG_HIDDEN);
        /* The nav bar overlays the page-heading area; hide the heading while
         * chrome is up so its first line is never clipped behind the bar. */
        if(ui->chapter_label) lv_obj_add_flag(ui->chapter_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_to_index(ui->chrome_top, -1);
        lv_obj_move_to_index(ui->chrome_bottom, -1);
        if(ui->drawer_open && ui->drawer) lv_obj_move_to_index(ui->drawer, -1);
    }
    else {
        lv_obj_add_flag(ui->chrome_top, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui->chrome_bottom, LV_OBJ_FLAG_HIDDEN);
        if(ui->chapter_label) lv_obj_remove_flag(ui->chapter_label, LV_OBJ_FLAG_HIDDEN);
    }
    ui->chrome_tick = lv_tick_get();
}

int ra_ui_chrome_open(const ra_ui_t *ui)
{
    return ui ? ui->chrome_open : 0;
}

lv_obj_t *ra_ui_chrome_strip(const ra_ui_t *ui)
{
    return ui ? ui->chrome_strip_top : NULL;
}

lv_obj_t *ra_ui_chrome_done(const ra_ui_t *ui)
{
    return ui ? ui->chrome_done_btn : NULL;
}

static void chrome_toggle(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ra_ui_set_chrome_open(ui, !ui->chrome_open);
    ui_status(ui, ui->chrome_open ? "chrome show" : "chrome hide");
    ra_ui_refresh(ui);
}

static void chrome_strip_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    chrome_toggle(ui);
}

static void chrome_done_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    ra_ui_set_chrome_open(ui, 0);
    ui_status(ui, "chrome hide");
    ra_ui_refresh(ui);
}

static void chrome_timer_cb(lv_timer_t *t)
{
    ra_ui_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    if(!ui->chrome_open || ui->drawer_open) return;
    if(!ui->st.playing || ui->st.chapter == NULL) return;   /* stay while paused */
    if(lv_tick_elaps(ui->chrome_tick) >= 3000u) {
        ra_ui_set_chrome_open(ui, 0);
        ui_status(ui, "chrome auto-hide");
    }
}

void ra_ui_set_drawer_open(ra_ui_t *ui, int open)
{
    if(ui == NULL || ui->drawer == NULL) return;
    ui->drawer_open = open ? 1 : 0;
    if(ui->drawer_open) {
        lv_obj_remove_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
        if(!ui->chrome_open) ra_ui_set_chrome_open(ui, 1);
        lv_obj_move_to_index(ui->drawer, -1);
    }
    else {
        lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_HIDDEN);
        if(ui->chrome_open) lv_obj_move_to_index(ui->chrome_top, -1),
                            lv_obj_move_to_index(ui->chrome_bottom, -1);
    }
    ui->chrome_tick = lv_tick_get();
    ra_ui_refresh(ui);
}

int ra_ui_drawer_open(const ra_ui_t *ui)
{
    return ui ? ui->drawer_open : 0;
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
        case RA_UI_BTN_REWIND15:
            ra_ui_on_rewind15(ui);
            break;
        case RA_UI_BTN_BOOKMARK:
            ra_ui_on_bookmark(ui);
            break;
        default:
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

static void gesture_event_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    lv_indev_t *indev = lv_indev_active();
    if(indev == NULL) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if(dir == LV_DIR_LEFT) ra_ui_browse(ui, +1);
    else if(dir == LV_DIR_RIGHT) ra_ui_browse(ui, -1);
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

int ra_ui_chapter_button_count(const ra_ui_t *ui)
{
    return ui ? ui->chapter_btn_count : 0;
}

lv_obj_t *ra_ui_root(const ra_ui_t *ui)
{
    return ui ? ui->root : NULL;
}
