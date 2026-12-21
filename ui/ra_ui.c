/*
 * ra_ui.c — shared LVGL reader UI for ReadAlong.
 *
 * Real LVGL widgets for the 240x432 panel, laid out exactly as
 * docs/ux/polish-spec.md (sections 6-9, 13, 14): top bar (Back "Library",
 * Contents, gear), the text column with tint + bar highlight, the two-target
 * status strip, the Contents panel and the Settings panel (ra_setpanel.c).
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
#include "ra_theme.h"
#include "ra_fonts.h"
#include "src/misc/lv_text_private.h"   /* same line breaks as lv_text_get_size */
#include "ra_icons.h"
#include "ra_widgets.h"
#include "ra_setpanel.h"
#include "ra_inline.h"
#include "ra_transition.h"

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
#define HEX(c)            lv_color_hex(c)
#define FONT_UI           RA_W_FONT_UI
#define FONT_ROW          RA_W_FONT_ROW

/* ---- Internal types ------------------------------------------------------ */
typedef struct {
    ra_ui_t *ui;
    int id;
} btn_ctx_t;

typedef struct {
    int sentence;
    lv_obj_t *obj;
    lv_obj_t *icon;  /* figure rows: the figure icon */
    lv_obj_t *chev;  /* figure rows: the chevron at the right */
    int figure;      /* F2 marker row: never highlighted, opens the viewer */
    int inl_h;       /* inline image row: fixed label height, 0 = text */
} page_label_t;

/* Top bar: Back 0..80 | 8 | Contents 88..188 | 8 | gear 196..240. */
#define MENU_BTN_X     88
#define MENU_BTN_W     100
#define MENU_TEXT_W    80
#define GEAR_X         196
/* Contents rows: pitch 58 (57 + a 1 px rule), recycled window of slots. */
#define CHAPTER_ROW_H  RA_UI_CONTENTS_ROW_H
#define BM_ROW_H       RA_UI_BOOKMARK_ROW_H
#define CHAPTER_ROWS   11
#define CROW_SUB_Y     50
#define BM_HEADER_H    36
#define BM_MARKS       8
#define BM_MARK_X      (RA_UI_TEXT_COL_X + RA_UI_TEXT_COL_W)   /* 224..240, the right margin */
#define LIST_Y         (RA_UI_HEADER_H + RA_UI_TARGET_GAP)   /* 8 px from Back (rule 2) */

struct ra_ui {
    ra_ui_callbacks_t cbs;
    const ra_palette_t *pal;    /* palette the widgets were painted with */
    ra_state_t st;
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
    lv_obj_t *text_area;
    lv_obj_t *mark_bar;         /* 4 px current-sentence bar 20..24 */
    lv_obj_t *preview;          /* first lines of the next page's sentence */
    int preview_sentence;
    lv_obj_t *bm_mark[BM_MARKS];
    int marks_page, marks_serial;
    int pressed_sentence;       /* tinted under the finger, -1 none */

    /* status strip */
    lv_obj_t *chrome_bottom;
    lv_obj_t *a_btn, *a_icon;
    lv_obj_t *b_btn, *b_icon, *b_text, *b_text2, *b_time, *b_chev;
    int strip_state, strip_under, strip_follow, b_accent;
    int b_icon_id, a_icon_id;
    char strip_buf[96];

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
    int bm_prompt;              /* Contents row asking "Remove bookmark?", -1 */
    lv_timer_t *bm_prompt_timer;

    /* Contents panel */
    lv_obj_t *drawer;
    lv_obj_t *drawer_title;
    lv_obj_t *done_btn;
    lv_obj_t *chapter_list;
    struct {
        lv_obj_t *num, *now, *title, *sub, *check, *chev, *bar;
        int sub_y;          /* second line: right under a one-line title */
    } crow[CHAPTER_ROWS];
    int chapter_first;
    int chapter_btn_count;
    int loading_ch;             /* chapter row whose second line reads "Loading…", -1 */
    int drawer_open;
    int scrolled_cur;
    lv_obj_t *bm_header;
    struct {
        lv_obj_t *title, *sub, *chev;
    } brow[RA_UI_MAX_BOOKMARKS];
    int bm_built_serial, bm_built_count;
    /* Figures section between the chapters and Bookmarks */
    lv_obj_t *fig_header;
    int fig_built_count;        /* rows built (RA_UI_BTN_FIGURE_ROW0 + k) */
    int fig_known;              /* host figure_count when the section was built, -1 dirty */
    int fig_section_h;          /* header + rows, 0 when hidden */

    /* Settings panel */
    ra_setpanel_t *setp;
    int settings_open;
    ra_settings_t set;
    int fam;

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
    } sw;
    ra_ui_swipe_stats_t swipe_stats;

    /* chapter binding */
    ra_chapter_t *chapter;
    const char *const *texts;
    const uint8_t *para_start;
    const uint8_t *figure_slot;
    const ra_inline_map_t *inline_map;   /* "[Image K]" rows (ui/ra_inline.h) */
    ra_inline_view_t *inl;
    int chapter_serial;
    int built_serial;
    int built_page;
    int label_count;
    int label_capacity;
    page_label_t page_labels[RA_MAX_SENTENCES];
    int highlighted;
    int layout_overflow_px;
    char book_title[RA_TITLE_CAP];
    int chrome_open;
    uint32_t chrome_tick;

    uint32_t stat_lv_sets;
    uint32_t stat_refreshes;
    uint32_t stat_theme_applies;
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
        int slot = RA_UI_BTN_CHAPTER_BASE + (id - RA_UI_BTN_CHAPTER_BASE) % CHAPTER_ROWS;
        return ui->btn_ctx[slot].id == id ? ui->buttons[slot] : NULL;
    }
    if(id >= RA_UI_BTN_SET_LIGHT && id <= RA_UI_BTN_SET_TRANS_INSTANT)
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
static void chapter_scroll_cb(lv_event_t *e);
static void refresh_bookmark_rows(ra_ui_t *ui);
static void refresh_figure_rows(ra_ui_t *ui);
static int bookmark_index(const ra_ui_t *ui, int chapter, int sentence);
static int current_chapter(const ra_ui_t *ui);

#define SLEEP_NOTICE "Sleep timer \xC2\xB7 Paused"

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

static void build_top_bar(ra_ui_t *ui)
{
    ui->chrome_top = ra_w_top_bar(ui->root);
    bubble(ui->chrome_top);

    ui->chrome_library_btn = ra_w_back_button(ui->chrome_top, "Library", &ui->chrome_library_label);
    bubble(ui->chrome_library_btn);
    wire_button(ui, ui->chrome_library_btn, RA_UI_BTN_LIBRARY);

    /* Contents: contents icon 16 + 4 px + the position label (ink), centred. */
    lv_obj_t *b = ra_w_button(ui->chrome_top, MENU_BTN_X, 0, MENU_BTN_W, RA_UI_HEADER_H);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(b, 4, 0);
    ui->menu_icon = ra_w_icon(b, 0, 0, RA_ICON_CONTENTS, 16, COL_ACCENT);
    ra_w_icon_states(ui->menu_icon, COL_ACCENT, COL_ON_ACCENT);
    ui->menu_label = lv_label_create(b);
    lv_obj_remove_style_all(ui->menu_label);
    lv_obj_remove_flag(ui->menu_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(ui->menu_label, FONT_UI, 0);
    lv_label_set_long_mode(ui->menu_label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_max_width(ui->menu_label, MENU_TEXT_W, 0);
    lv_label_set_text(ui->menu_label, "Contents");
    ra_w_text_states(ui->menu_label, COL_INK, COL_ON_ACCENT);
    ra_w_pressable(b, COL_ACCENT_FILL);
    ui->menu_btn = b;
    bubble(b);
    wire_button(ui, b, RA_UI_BTN_DRAWER_TOGGLE);

    ui->gear_btn = ra_w_icon_button(ui->chrome_top, GEAR_X, 0, RA_UI_W - GEAR_X, RA_UI_HEADER_H,
                                    RA_ICON_SETTINGS, 20, COL_ACCENT, NULL);
    bubble(ui->gear_btn);
    wire_button(ui, ui->gear_btn, RA_UI_BTN_SETTINGS);
}

static void build_reader(ra_ui_t *ui)
{
    /* The text column is ONE clickable container the full screen width
     * (0..240): taps resolve by the finger's y (section 7.3), so sentence
     * labels are not targets and the 16 px of paper beside the text belong
     * to the sentence at that height. Text is set in 16..224. Pages turn by
     * swipe only. */
    ui->text_area = ra_w_box(ui->root, 0, RA_UI_TEXT_COL_Y, RA_UI_W,
                             RA_UI_TEXT_COL_H, COL_PAPER, LV_OPA_TRANSP);
    lv_obj_add_flag(ui->text_area, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->text_area);
    lv_obj_set_style_pad_left(ui->text_area, RA_UI_TEXT_COL_X, 0);
    lv_obj_set_style_pad_right(ui->text_area, RA_UI_W - RA_UI_TEXT_COL_X - RA_UI_TEXT_COL_W, 0);
    lv_obj_set_style_pad_top(ui->text_area, RA_UI_COL_PAD_V, 0);
    lv_obj_set_style_pad_bottom(ui->text_area, RA_UI_COL_PAD_V, 0);
    lv_obj_set_style_pad_row(ui->text_area, RA_UI_SENT_GAP, 0);
    lv_obj_set_flex_flow(ui->text_area, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ui->text_area, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_event_cb(ui->text_area, text_area_event_cb, LV_EVENT_ALL, ui);

    /* Highlight bar (12..16) and bookmark marks (224..240) live in the side
     * margins above the column, never targets themselves. */
    int y = RA_UI_TEXT_COL_Y;
    ui->mark_bar = ra_w_box(ui->root, RA_UI_MARK_BAR_X, y, RA_UI_MARK_BAR_W, 20, COL_MARK_BAR, LV_OPA_COVER);
    lv_obj_add_flag(ui->mark_bar, LV_OBJ_FLAG_HIDDEN);
    for(int i = 0; i < BM_MARKS; i++) {
        ui->bm_mark[i] = ra_w_icon(ui->root, BM_MARK_X, y, RA_ICON_BOOKMARK, 16, COL_ACCENT);
        lv_obj_add_flag(ui->bm_mark[i], LV_OBJ_FLAG_HIDDEN);
    }
    ui->marks_page = -1;
    ui->marks_serial = -1;
    ui->pressed_sentence = -1;
    ui->preview_sentence = -1;
}

static void build_strip(ra_ui_t *ui)
{
    /* Two fixed targets, never relaid out: A play/pause 0..48, B 56..240. */
    ui->chrome_bottom = ra_w_box(ui->root, 0, RA_UI_STRIP_Y, RA_UI_W, RA_UI_STRIP_H, COL_SURFACE, LV_OPA_COVER);
    bubble(ui->chrome_bottom);

    ui->a_btn = ra_w_icon_button(ui->chrome_bottom, 0, 0, RA_UI_STRIP_A_W, RA_UI_STRIP_H,
                                 RA_ICON_PLAY, 20, COL_INK, &ui->a_icon);
    ui->a_icon_id = RA_ICON_PLAY;
    bubble(ui->a_btn);
    wire_button(ui, ui->a_btn, RA_UI_BTN_STRIP_A);
    ui->buttons[RA_UI_BTN_PLAY_PAUSE] = ui->a_btn;

    lv_obj_t *b = ra_w_button(ui->chrome_bottom, RA_UI_STRIP_B_X, 0, RA_UI_W - RA_UI_STRIP_B_X, RA_UI_STRIP_H);
    lv_obj_set_style_bg_color(b, HEX(COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    int lh = lv_font_get_line_height(FONT_UI);
    ui->b_icon = ra_w_icon(b, 8, 14, RA_ICON_NOW_READING, 20, COL_ACCENT);
    ra_w_icon_states(ui->b_icon, COL_ACCENT, COL_ON_ACCENT);
    lv_obj_add_flag(ui->b_icon, LV_OBJ_FLAG_HIDDEN);
    ui->b_icon_id = -1;
    ui->b_text = ra_w_label(b, 8, (RA_UI_STRIP_H - lh) / 2, 144, lh, "", FONT_UI, COL_INK,
                            LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->b_text, COL_INK, COL_ON_ACCENT);
    ui->b_text2 = ra_w_label(b, 32, 25, 144, lh, "", FONT_UI, COL_INK_SOFT,
                             LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->b_text2, COL_INK_SOFT, COL_ON_ACCENT);
    lv_obj_add_flag(ui->b_text2, LV_OBJ_FLAG_HIDDEN);
    /* Fixed-width right-aligned time: a tick redraws only this label. */
    ui->b_time = ra_w_label(b, 136 - RA_UI_STRIP_B_X, (RA_UI_STRIP_H - lh) / 2, 88, lh, "", FONT_UI,
                            COL_INK_SOFT, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    ra_w_text_states(ui->b_time, COL_INK_SOFT, COL_ON_ACCENT);
    ui->b_chev = ra_w_icon(b, 212 - RA_UI_STRIP_B_X, 14, RA_ICON_CHEVRON_RIGHT, 20, COL_ON_ACCENT);
    ra_w_icon_states(ui->b_chev, COL_ON_ACCENT, COL_ON_ACCENT);
    lv_obj_add_flag(ui->b_chev, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(b, HEX(COL_ACCENT_FILL), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    ra_w_follow_state(b);
    ui->b_btn = b;
    bubble(b);
    wire_button(ui, b, RA_UI_BTN_STRIP);
    ui->buttons[RA_UI_BTN_FOLLOW] = b;
    ui->strip_state = 0;
    /* The top rule is a child made after A and B, so it is drawn over B's
     * fill: one unbroken line across the strip (not a border: exact
     * hitboxes, and not covered by an opaque B). */
    ra_w_rule(ui->chrome_bottom, 0, 0, RA_UI_W);

    /* Legacy hidden hooks (never drawn, never clickable). */
    ui->rewind_btn = ra_w_button(ui->root, 0, 0, 1, 1);
    lv_obj_add_flag(ui->rewind_btn, LV_OBJ_FLAG_HIDDEN);
    wire_button(ui, ui->rewind_btn, RA_UI_BTN_REWIND15);
    ui->save_btn = ra_w_button(ui->root, 0, 0, 1, 1);
    lv_obj_add_flag(ui->save_btn, LV_OBJ_FLAG_HIDDEN);
    wire_button(ui, ui->save_btn, RA_UI_BTN_BOOKMARK);
    ui->chrome_open = 1;
}

/* One Contents chapter row slot (pitch 58). */
static lv_obj_t *build_chapter_row(ra_ui_t *ui, int slot)
{
    lv_obj_t *row = ra_w_button(ui->chapter_list, 0, 0, RA_UI_W, CHAPTER_ROW_H);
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
    ui->crow[slot].title = ra_w_label(row, 44, 8, 160, 2 * lv_font_get_line_height(FONT_ROW), "", FONT_ROW, COL_INK,
                                      LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->crow[slot].title, COL_INK, COL_ON_ACCENT);
    ui->crow[slot].check = ra_w_icon(row, 44, CROW_SUB_Y + 1, RA_ICON_CHECK, 16, COL_INK_SOFT);
    ra_w_icon_states(ui->crow[slot].check, COL_INK_SOFT, COL_ON_ACCENT);
    lv_obj_add_flag(ui->crow[slot].check, LV_OBJ_FLAG_HIDDEN);
    ui->crow[slot].sub = ra_w_label(row, 44, CROW_SUB_Y, 160, lh, "", FONT_UI, COL_INK_SOFT,
                                    LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->crow[slot].sub, COL_INK_SOFT, COL_ON_ACCENT);
    ui->crow[slot].chev = ra_w_icon(row, 216, (CHAPTER_ROW_H - 16) / 2, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
    ra_w_icon_states(ui->crow[slot].chev, COL_INK_SOFT, COL_ON_ACCENT);
    ra_w_rule(row, 16, CHAPTER_ROW_H - 1, RA_UI_W - 16);
    return row;
}

static void build_drawer(ra_ui_t *ui)
{
    /* Full-screen Contents panel, opaque to touch (rule 4). */
    ui->drawer = ra_w_box(ui->root, 0, 0, RA_UI_W, RA_UI_H, COL_PAPER, LV_OPA_COVER);
    lv_obj_add_flag(ui->drawer, LV_OBJ_FLAG_CLICKABLE);
    bubble(ui->drawer);
    lv_obj_t *bar = ra_w_top_bar(ui->drawer);
    bubble(bar);
    ui->done_btn = ra_w_back_button(bar, "Back", NULL);
    bubble(ui->done_btn);
    wire_button(ui, ui->done_btn, RA_UI_BTN_DRAWER_DONE);
    ui->drawer_title = ra_w_panel_title(bar, "Contents");

    ui->chapter_list = ra_w_box(ui->drawer, 0, LIST_Y, RA_UI_W, RA_UI_H - LIST_Y, COL_PAPER, LV_OPA_TRANSP);
    lv_obj_add_flag(ui->chapter_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ui->chapter_list, LV_OBJ_FLAG_CLICKABLE);
    /* Finger scrolling only: no momentum, no elastic, no scrollbar. */
    lv_obj_remove_flag(ui->chapter_list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_remove_flag(ui->chapter_list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    ra_w_no_overscroll(ui->chapter_list);    /* no drag past an end, no animated scroll back */
    lv_obj_set_scroll_dir(ui->chapter_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ui->chapter_list, LV_SCROLLBAR_MODE_OFF);
    bubble(ui->chapter_list);

    int n = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : 0;
    if(n < 0) n = 0;
    if(n > RA_UI_MAX_CHAPTER_BUTTONS) n = RA_UI_MAX_CHAPTER_BUTTONS;
    ui->chapter_btn_count = n;
    /* Keep the scroll extent constant as the visible rows move. */
    if(n > CHAPTER_ROWS) ra_w_box(ui->chapter_list, 0, n * CHAPTER_ROW_H - 1, 1, 1, COL_PAPER, LV_OPA_TRANSP);
    for(int i = 0; i < n && i < CHAPTER_ROWS; i++) {
        lv_obj_t *row = build_chapter_row(ui, i);
        wire_button(ui, row, RA_UI_BTN_CHAPTER_BASE + i);
        ui->btn_ctx[RA_UI_BTN_CHAPTER_BASE + i].id = -1;   /* bound on first display */
    }
    if(n > CHAPTER_ROWS) lv_obj_add_event_cb(ui->chapter_list, chapter_scroll_cb, LV_EVENT_SCROLL, ui);

    /* Figures section (built on open when the book has figures). */
    ui->fig_header = NULL;
    ui->fig_built_count = 0;
    ui->fig_known = -1;
    ui->fig_section_h = 0;
    /* Bookmarks section (built when the list has bookmarks). */
    ui->bm_header = NULL;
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

static void setp_close(void *ctx)
{
    ra_ui_set_settings_open((ra_ui_t *)ctx, 0);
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
    ui->chapter_btn_count = 0;
    ui->loading_ch = -1;
    ui->pal = ra_theme();
    ra_settings_defaults(&ui->set);
    ui->set.theme = ra_theme_get();
    ui->set.font = ra_font_family_get();
    ui->fam = ra_font_family_get();

    lv_obj_set_style_bg_color(parent, HEX(COL_PAPER), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    /* A label made without an explicit font never falls back to Montserrat. */
    lv_obj_set_style_text_font(parent, FONT_UI, 0);

    ui->root = ra_w_box(parent, 0, 0, RA_UI_W, RA_UI_H, COL_PAPER, LV_OPA_COVER);
    lv_obj_set_style_text_font(ui->root, FONT_UI, 0);
    lv_obj_add_flag(ui->root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ui->root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(ui->root, root_event_cb, LV_EVENT_ALL, ui);

    build_reader(ui);
    build_top_bar(ui);
    build_strip(ui);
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
    ui->bm_prompt_timer = lv_timer_create(bm_prompt_timer_cb, 3000, ui);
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
    lv_timer_t **timers[4] = { &ui->notice_timer, &ui->back_timer, &ui->resumed_timer, &ui->bm_prompt_timer };
    for(int i = 0; i < 4; i++) {
        if(*timers[i]) lv_timer_delete(*timers[i]);
        *timers[i] = NULL;
    }
    ra_inline_view_destroy(ui->inl);
    ui->inl = NULL;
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

/* ---- Pagination using real LVGL text metrics ----------------------------- */

static int sentence_item_height(const char *const *texts, int count, int s, int paragraph_start, int fig)
{
    lv_point_t sz;
    int w = RA_UI_SENT_TEXT_W;
    const char *text = texts[s];
    (void)count;
    if(fig) return RA_UI_FIG_ROW_H;   /* one line, a fixed 44 px row */
    lv_text_get_size(&sz, text ? text : "", ra_font_body, 0, RA_UI_TEXT_LINE_SPACE, w, LV_TEXT_FLAG_NONE);
    int h = (int)sz.y;
    return h + 2 * RA_UI_SENT_PAD_V + (paragraph_start ? RA_UI_PARA_EXTRA : 0);
}
static int item_padding(int para)
{
    return 2 * RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
}

static int lines_per_page(int para)
{
    int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
    return (RA_UI_PAGE_BUDGET - item_padding(para) + RA_UI_TEXT_LINE_SPACE) / pitch;
}

/* Kerning can change at a page cut. LVGL measures the last character
 * against the next one, but the label ends at the cut. Recheck that
 * last line with the same terminator when counting and showing pages. */
static uint32_t page_line(const char *text, lv_text_attributes_t *attrs, int last)
{
    uint32_t n = lv_text_get_next_line(text, LV_TEXT_LEN_MAX, ra_font_body, NULL, attrs);
    if(!last || !n || !text[n]) return n;
    char line[4 * RA_UI_SENT_TEXT_W + 1];
    if(n >= sizeof(line)) {
        n = sizeof(line) - 1;
        while(n && ((unsigned char)text[n] & 0xc0) == 0x80) n--;
    }
    lv_memcpy(line, text, n);
    for(;;) {
        line[n] = 0;
        uint32_t fit = lv_text_get_next_line(line, LV_TEXT_LEN_MAX, ra_font_body, NULL, attrs);
        if(fit >= n || !fit) return n;
        n = fit;
    }
}

/* Use LVGL's line breaks without measuring every glyph a second time
 * for a maximum width we never use. Stop even inside a long item. */
#define LINES_PER_SLICE 64

static int place_sentence(ra_pagination_t *p, int para, int fig)
{
    int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
    int height = fig ? RA_UI_FIG_ROW_H : p->rows * pitch - RA_UI_TEXT_LINE_SPACE + item_padding(para);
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

/* An inline image row: a fixed height, never split over pages. */
static int place_image_row(ra_pagination_t *p, int row_h, int para)
{
    int height = row_h + item_padding(para);
    if(p->used_px && p->used_px + RA_UI_SENT_GAP + height > RA_UI_PAGE_BUDGET) {
        p->page++;
        p->used_px = 0;
    }
    if(p->page >= INT16_MAX) return RA_ERR_FULL;
    p->starts[p->sentence] = (uint16_t)p->page;
    p->used_px += (p->used_px ? RA_UI_SENT_GAP : 0) + height;
    if(p->used_px > p->max_px) p->max_px = p->used_px;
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
    attrs.line_space = RA_UI_TEXT_LINE_SPACE;

    for(int line = 0; line < LINES_PER_SLICE && p->sentence < ch->sentence_count; line++) {
        int i = p->sentence;
        int img_h = p->byte_offset ? 0 : ra_inline_row_h(p->inline_map, i);
        if(img_h) {
            int rc = place_image_row(p, img_h, para_start && para_start[i]);
            if(rc < 0) return rc;
            continue;
        }
        /* A figure row is one fixed 44 px item (7.1): "Figure N" on one
         * line between the figure icon and a chevron. */
        int fig = p->figure_slot && p->figure_slot[i];
        if(fig) {
            p->rows = 1;
            int rc = place_sentence(p, 0, 1);
            if(rc < 0) return rc;
            continue;
        }
        attrs.max_width = RA_UI_SENT_TEXT_W;
        const char *shown = texts[i];
        const char *text = shown ? shown + p->byte_offset : "";
        p->rows++;
        if(*text) {
            int fit = lines_per_page(para_start && para_start[i]);
            if(fit < 1) return RA_ERR_FULL;
            uint32_t n = page_line(text, &attrs, p->rows % fit == 0);
            if(!n) return RA_ERR_ARG;
            p->byte_offset += n;
            if(text[n]) continue;
            if(text[n-1] == '\n' || text[n-1] == '\r') p->rows++;
        }
        int rc = place_sentence(p, para_start && para_start[i], 0);
        if(rc < 0) return rc;
    }
    if(p->sentence < ch->sentence_count) return 1;
    int count = p->page + (p->used_px != 0);
    if(count > INT16_MAX) return RA_ERR_FULL;
    lv_memcpy(ch->sentence_page, p->starts, ch->sentence_count * sizeof p->starts[0]);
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
    ra_pagination_t p = {.figure_slot = figure_slot, .inline_map = inline_map};
    int rc;
    while((rc = ra_ui_paginate_step(ch, texts, para_start, &p)) > 0) ra_w_yield();
    if(out_max_used_px) *out_max_used_px = rc == 0 ? p.max_px : 0;
    return rc;
}

int ra_ui_paginate(ra_chapter_t *ch, const char *const *texts,
                   const uint8_t *para_start, int *out_max_used_px)
{
    return ra_ui_paginate_with_figures(ch, texts, para_start, NULL, out_max_used_px);
}

int ra_ui_first_sentence_on_page(const ra_chapter_t *ch, int page)
{
    if(!ch || page < 0 || page >= ch->page_count) return -1;
    int i = 0;
    while(i < ch->sentence_count && ch->sentence_page[i] < page) i++;
    if(i < ch->sentence_count && ch->sentence_page[i] == page) return i;
    return i - 1;  /* a continuation of the previous start */
}


/* ---- Page rendering ------------------------------------------------------ */

static int label_index_of(const ra_ui_t *ui, int sentence)
{
    for(int i = 0; i < ui->label_count; i++)
        if(ui->page_labels[i].sentence == sentence) return i;
    return -1;
}

/* Current sentence: mark_tint behind the whole sentence box, mark_ink text
 * and the 4 px mark_bar in 20..24 over the same y range. Square corners, no
 * padding change: it never reflows. The sentence under a finger gets the
 * same tint without the bar. */
static void apply_highlight(ra_ui_t *ui)
{
    int hi = -1;
    if(ui->st.chapter != NULL && ui->st.audio_ok && ui->st.active_sentence >= 0)
        hi = (int)ui->st.active_sentence;

    int shown = -1;
    lv_obj_t *bar_obj = NULL;
    for(int i = 0; i < ui->label_count; i++) {
        page_label_t *pl = &ui->page_labels[i];
        int pressed = pl->sentence == ui->pressed_sentence;
        if(pl->figure) {
            /* Always filled (surface); line while the finger is down. */
            ui_set_bg_color(ui, pl->obj, pressed ? COL_LINE : COL_SURFACE);
            ui_set_bg_opa(ui, pl->obj, LV_OPA_COVER);
            continue;
        }
        int active = (pl->sentence == hi);
        if(active) { shown = hi; bar_obj = pl->obj; }
        /* Pressed is its own fill (line), so a press shows on the current
         * sentence too and never looks like the highlight moved. */
        ui_set_bg_color(ui, pl->obj, pressed ? COL_LINE : COL_MARK_TINT);
        ui_set_bg_opa(ui, pl->obj, (active || pressed) ? LV_OPA_COVER : LV_OPA_TRANSP);
        ui_set_text_color(ui, pl->obj, active && !pressed ? COL_MARK_INK : COL_INK_BODY);
    }
    ui->highlighted = shown;
    /* Rule 4: under Contents or Settings the reader is hidden; a page turn
     * there (rebuild_page) must not show or move the bar beneath the panel.
     * ra_ui_refresh re-applies it when the panel closes. */
    if(ui->drawer_open || ui->settings_open) {
        ui_set_hidden(ui, ui->mark_bar, 1);
        return;
    }
    if(bar_obj != NULL) {
        lv_area_t a;
        lv_obj_get_coords(bar_obj, &a);
        ui_set_rect(ui, ui->mark_bar, RA_UI_MARK_BAR_X, a.y1, RA_UI_MARK_BAR_W, a.y2 - a.y1 + 1);
    }
    ui_set_hidden(ui, ui->mark_bar, bar_obj == NULL);
}

static lv_obj_t *mk_sentence_label(ra_ui_t *ui)
{
    lv_obj_t *l = lv_label_create(ui->text_area);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);   /* the column is the target */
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
    /* Synthetic CLICKED on a label (hosts, tests) taps that sentence. */
    lv_obj_add_event_cb(l, sentence_event_cb, LV_EVENT_CLICKED, ui);
    return l;
}

/* Keep the column intact when a figure enters or leaves a page. Only
 * the marker needs a child and a different inset. The column owns taps. */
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
    lv_obj_set_height(l, fig ? RA_UI_FIG_ROW_H : LV_SIZE_CONTENT);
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

/* Top padding of a page item: a figure row centres its one line in 44 px. */
static int item_pad_top(int para, int fig)
{
    if(fig) return (RA_UI_FIG_ROW_H - lv_font_get_line_height(ra_font_body)) / 2;
    return RA_UI_SENT_PAD_V + (para ? RA_UI_PARA_EXTRA : 0);
}

static int preview_line_h(void)
{
    return lv_font_get_line_height(ra_font_body);
}

static int preview_space(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

/* Bytes of t to keep: the complete lines [0, end), backed up to a word
 * boundary when a long word was split, less trailing spaces. */
static int preview_keep_lines(const char *t, int end)
{
    int keep = end;
    if(!preview_space(t[end])) {
        while(keep && !preview_space(t[keep - 1])) keep--;
    }
    while(keep && preview_space(t[keep - 1])) keep--;
    return keep;
}

/* Ask the same LVGL line breaker for byte offsets only on tall items.
 * The label owns its slice. Never insert a terminator in chapter storage. */
static void set_page_text(ra_ui_t *ui, lv_obj_t *label, int sentence, int page)
{
    const ra_chapter_t *ch = ui->chapter;
    int fig = ui->figure_slot && ui->figure_slot[sentence];
    char mb[96];
    if(fig) {
        char fit[128];
        ra_w_fit_text(fit, (int)sizeof(fit),
                      marker_text((const char *const *)ui->texts, ch->sentence_count, sentence, mb, (int)sizeof(mb)),
                      ra_font_body, FIG_TEXT_W, 1);
        ui_set_text(ui, label, fit);
        return;
    }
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
        first += page_line(first, &attrs, (i + 1) % fit == 0);
        if((i + 1) % LINES_PER_SLICE == 0) ra_w_yield();
    }
    const char *end = first;
    for(int i = 0; i < fit && *end; i++)
        end += page_line(end, &attrs, i + 1 == fit);
    lv_label_set_text_fmt(label, "%.*s", (int)(end - first), first);
    ui->stat_lv_sets++;
}

static void rebuild_page(ra_ui_t *ui)
{
    ra_chapter_t *ch = ui->chapter;
    const lv_font_t *body = ra_font_body;

    int old_count = ui->label_count;
    ui->label_count = 0;
    ui->highlighted = -1;
    ui->layout_overflow_px = 0;
    ui->built_page = -1;
    ui->preview_sentence = -1;
    ui->pressed_sentence = -1;
    ra_inline_page_begin(ui->inl);

    if(ch == NULL || ch->sentence_count <= 0 || ui->texts == NULL) {
        ra_inline_page_end(ui->inl);
        lv_obj_clean(ui->text_area);
        ui->preview = NULL;
        ui->label_capacity = 0;
        ra_w_label(ui->text_area, 0, 0, RA_UI_TEXT_COL_W, 24, "This chapter has no text.", body,
                   COL_INK_SOFT, LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
        ui->built_serial = ui->chapter_serial;
        return;
    }

    int pages = ch->page_count > 0 ? ch->page_count : 1;
    int page = clamp_i32((int)ui->st.page, 0, pages - 1);
    int first = ra_ui_first_sentence_on_page(ch, page);
    if(first < 0) first = 0;
    int last = first + 1;
    while(last < ch->sentence_count && ch->sentence_page[last] == page) last++;
    /* A tall sentence continued over several pages fills them alone. */
    int tall = (int)ch->sentence_page[first] != page ||
               (last == first + 1 && (first + 1 < ch->sentence_count ? (int)ch->sentence_page[first + 1]
                                                                     : ch->page_count) > page + 1);

    /* Keep styled rows across page turns. Never retarget a held finger. */
    int reset = ui->label_capacity == 0;
    for(int i = 0; i < ui->label_capacity && !reset; i++) {
        page_label_t *pl = &ui->page_labels[i];
        if(lv_obj_get_style_text_font(pl->obj, LV_PART_MAIN) != body) reset = 1;
        if(lv_obj_has_state(pl->obj, LV_STATE_PRESSED)) reset = 1;   /* never retarget a held row */
    }
    if(reset) {
        lv_obj_clean(ui->text_area);
        ui->preview = NULL;
        ui->label_capacity = old_count = 0;
    }
    for(int i = last - first; i < old_count; i++) {
        lv_obj_t *l = ui->page_labels[i].obj;
        ui_set_hidden(ui, l, 1);
        ui_set_text(ui, l, "");
    }

    for(int s = first; s < last; s++) {
        int para = (ui->para_start != NULL && ui->para_start[s]) ? 1 : 0;
        int fig = (ui->figure_slot != NULL && ui->figure_slot[s] != 0) ? 1 : 0;
        page_label_t *pl = &ui->page_labels[ui->label_count++];
        if(ui->label_count > ui->label_capacity) {
            ra_w_yield();
            *pl = (page_label_t){.obj = mk_sentence_label(ui)};
            ui->label_capacity = ui->label_count;
        }
        else if(s != first && (s - first) % 3 == 0) ra_w_yield();
        set_marker(ui, pl, fig);
        lv_obj_t *l = pl->obj;
        pl->sentence = s;
        lv_obj_set_user_data(l, (void *)(intptr_t)s);
        int top = item_pad_top(para, fig);
        if(lv_obj_get_style_pad_top(l, LV_PART_MAIN) != top) lv_obj_set_style_pad_top(l, top, 0);
        /* Inline image row (ra_inline.h): an empty label of the image's
         * height holds the image; the pixels arrive later (lazy load). */
        int img_h = fig ? 0 : ra_inline_row_h(ui->inline_map, s);
        int box_h = img_h ? img_h + top + RA_UI_SENT_PAD_V : 0;
        if(pl->inl_h != box_h) {
            lv_obj_set_height(l, box_h ? box_h : LV_SIZE_CONTENT);
            pl->inl_h = box_h;
        }
        if(img_h) {
            ui_set_text(ui, l, "");
            ra_inline_page_row(ui->inl, l, ra_inline_slot(ui->inline_map, s), RA_UI_TEXT_COL_W,
                               RA_UI_SENT_PAD_H, RA_INLINE_PAD_V, COL_INK_BODY);
        }
        else set_page_text(ui, l, s, page);
        ui_set_hidden(ui, l, 0);
    }

    /* Page fill (7.4): the next sentence starts the next page complete; its
     * first whole lines that fit the leftover height show here in ink_soft,
     * clipped at a line boundary. Static, laid out with the page. */
    int used = 0;
    for(int s = first; !tall && s < last; s++) {
        int para = (ui->para_start != NULL && ui->para_start[s]) ? 1 : 0;
        int fig = ui->figure_slot && ui->figure_slot[s];
        int img_h = ra_inline_row_h(ui->inline_map, s);
        used += (used == 0 ? 0 : RA_UI_SENT_GAP) +
                (img_h ? img_h + item_padding(para)
                       : sentence_item_height((const char *const *)ui->texts, ch->sentence_count, s, para, fig));
    }
    int next = last;
    int lines = 0;
    int preview_bytes = 0;
    if(!tall && next < ch->sentence_count && !(ui->figure_slot && ui->figure_slot[next]) &&
       ra_inline_slot(ui->inline_map, next) < 0) {
        int left = RA_UI_PAGE_BUDGET - used - RA_UI_SENT_GAP - 2 * RA_UI_SENT_PAD_V;
        int fh = preview_line_h();
        /* A single sentence can fill the text pool. Measure and copy
         * only the lines that are visible in this preview. */
        lv_text_attributes_t attrs;
        lv_text_attributes_init(&attrs);
        attrs.max_width = RA_UI_SENT_TEXT_W;
        attrs.line_space = RA_UI_TEXT_LINE_SPACE;
        const char *text = ui->texts[next];
        while(text && text[preview_bytes] && left >= fh + (lines ? RA_UI_TEXT_LINE_SPACE : 0)) {
            uint32_t n = lv_text_get_next_line(text + preview_bytes, LV_TEXT_LEN_MAX, body, NULL, &attrs);
            if(!n) break;
            preview_bytes += n;
            left -= fh + (lines ? RA_UI_TEXT_LINE_SPACE : 0);
            lines++;
        }
    }
    if(ui->preview == NULL) {
        ui->preview = lv_label_create(ui->text_area);
        lv_obj_remove_style_all(ui->preview);
        lv_obj_remove_flag(ui->preview, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_width(ui->preview, RA_UI_TEXT_COL_W);
        /* A cut word can change the last wrap. Only the visible lines
         * belong to this seek target, even if a whole line disappeared. */
        lv_obj_set_height(ui->preview, LV_SIZE_CONTENT);
        lv_label_set_long_mode(ui->preview, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(ui->preview, body, 0);
        lv_obj_set_style_text_color(ui->preview, HEX(COL_INK_BODY), 0);
        lv_obj_set_style_text_line_space(ui->preview, RA_UI_TEXT_LINE_SPACE, 0);
        lv_obj_set_style_pad_hor(ui->preview, RA_UI_SENT_PAD_H, 0);
        lv_obj_set_style_pad_ver(ui->preview, RA_UI_SENT_PAD_V, 0);
        lv_obj_set_style_bg_color(ui->preview, HEX(COL_MARK_TINT), 0);
        lv_obj_set_style_bg_opa(ui->preview, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(ui->preview, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_obj_move_to_index(ui->preview, -1);
    }
    const char *pt = lines ? ui->texts[next] : NULL;
    int cut = pt && pt[preview_bytes];
    int keep = cut ? preview_keep_lines(pt, preview_bytes) : preview_bytes;
    if(keep > 0) {
        /* The next sentence's first whole lines in body ink, like a printed
         * page that runs on: no fade, no "..."; the page turn carries on. */
        lv_label_set_text_fmt(ui->preview, "%.*s", keep, pt);
        ui->stat_lv_sets++;
        ui_set_hidden(ui, ui->preview, 0);
        ui->preview_sentence = next;
    }
    else {
        ui_set_hidden(ui, ui->preview, 1);
        ui_set_text(ui, ui->preview, "");
    }

    ra_inline_page_end(ui->inl);
    ui->built_serial = ui->chapter_serial;
    ui->built_page = page;

    /* Verify the column really fits (lv_text_get_size vs label layout). */
    ra_w_yield();
    lv_obj_update_layout(ui->text_area);
    ra_w_yield();
    for(int i = 0; i < ui->label_count; i++) {
        lv_obj_t *l = ui->page_labels[i].obj;
        int bottom = lv_obj_get_y(l) + lv_obj_get_height(l);
        int over = bottom - RA_UI_PAGE_BUDGET;
        if(over > ui->layout_overflow_px) ui->layout_overflow_px = over;
    }

    apply_highlight(ui);
}

/* Bookmark marks in the right margin (static, not clickable). */
static void refresh_marks(ra_ui_t *ui)
{
    if(ui->marks_page == ui->built_page && ui->marks_serial == ui->bm_serial + ui->chapter_serial * 4096) return;
    ui->marks_page = ui->built_page;
    ui->marks_serial = ui->bm_serial + ui->chapter_serial * 4096;
    int cur = current_chapter(ui);
    int k = 0;
    for(int i = 0; i < ui->label_count && k < BM_MARKS; i++) {
        page_label_t *pl = &ui->page_labels[i];
        if(pl->figure || bookmark_index(ui, cur, pl->sentence) < 0) continue;
        int top = lv_obj_get_style_pad_top(pl->obj, LV_PART_MAIN);
        lv_area_t a;
        lv_obj_get_coords(pl->obj, &a);
        int y = a.y1 + top;
        ui_set_pos(ui, ui->bm_mark[k], BM_MARK_X, y);
        ui_set_hidden(ui, ui->bm_mark[k], 0);
        k++;
    }
    for(; k < BM_MARKS; k++) ui_set_hidden(ui, ui->bm_mark[k], 1);
}

/* ---- Column hit test (7.3) ------------------------------------------------ */

/* How far a box's tap band reaches past it: 8 px, or enough to make the
 * band RA_UI_MIN_TAP_PX tall for a short box (7.3: a one-line sentence still
 * gets a 44 px target). */
#define HIT_MAX_BOXES 32   /* a page holds at most budget / 27 px items */

static int hit_ext(int h)
{
    int need = (RA_UI_MIN_TAP_PX - h + 1) / 2;
    return need > RA_UI_HIT_BAND ? need : RA_UI_HIT_BAND;
}

int ra_ui_column_hit(const ra_ui_t *ui, int y)
{
    if(ui == NULL || ui->label_count <= 0) return -1;
    /* The sentence boxes and the preview block, top to bottom. */
    lv_area_t box[HIT_MAX_BOXES + 1];
    int who[HIT_MAX_BOXES + 1], firm[HIT_MAX_BOXES + 1];
    int n = 0;
    for(int i = 0; i < ui->label_count && n < HIT_MAX_BOXES; i++) {
        const page_label_t *pl = &ui->page_labels[i];
        if(lv_obj_has_flag(pl->obj, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_obj_get_coords(pl->obj, &box[n]);
        firm[n] = pl->figure;     /* a figure row is a drawn 44 px control: its box is all its own */
        who[n++] = pl->sentence;
    }
    if(ui->preview_sentence >= 0 && ui->preview && !lv_obj_has_flag(ui->preview, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_get_coords(ui->preview, &box[n]);
        firm[n] = 0;
        who[n++] = ui->preview_sentence;
    }
    int col_end = RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H;
    if(ui->text_area) {
        lv_area_t c;
        lv_obj_get_coords(ui->text_area, &c);
        col_end = c.y2 + 1;
    }
    int col_top = RA_UI_TEXT_COL_Y;
    if(ui->text_area) {
        lv_area_t c;
        lv_obj_get_coords(ui->text_area, &c);
        col_top = c.y1;
    }
    /* Bands [top, bot) partition the column without overlapping. Each
     * starts as the box plus hit_ext(h) above and below (44 px for a short
     * box). Where two bands overlap the boundary goes where rule 1 puts it:
     * a short box keeps its whole band over a taller neighbour; otherwise
     * the midpoint between the two centres, kept inside the gap between
     * the boxes. Then a band still under 44 px (two short neighbours split
     * their overlap) grows, up first, into a neighbouring band that keeps
     * 44 px or into free rows, the last one down to the 44 px next-page
     * zone. So every item keeps 44 px and no two bands overlap. */
    int top[HIT_MAX_BOXES + 1], bot[HIT_MAX_BOXES + 1], hgt[HIT_MAX_BOXES + 1];
    for(int i = 0; i < n; i++) {
        hgt[i] = box[i].y2 - box[i].y1 + 1;
        int e = hit_ext(hgt[i]);
        top[i] = box[i].y1 - e;
        bot[i] = box[i].y2 + 1 + e;
        if(top[i] < col_top) top[i] = col_top;   /* rows above the column are not the column */
    }
    for(int i = 0; i + 1 < n; i++) {
        if(top[i + 1] < bot[i]) {
            int si = hgt[i] < RA_UI_MIN_TAP_PX || firm[i], sj = hgt[i + 1] < RA_UI_MIN_TAP_PX || firm[i + 1];
            int ci = (box[i].y1 + box[i].y2) / 2, cj = (box[i + 1].y1 + box[i + 1].y2) / 2;
            int b = (ci + cj + 1) / 2;
            if(si && !sj) b = bot[i];
            else if(sj && !si) b = top[i + 1];
            else {
                int lo = box[i].y2 + 1, hi = box[i + 1].y1;
                if(hi < lo) hi = lo;
                b = b < lo ? lo : b > hi ? hi : b;
            }
            if(b < top[i]) b = top[i];
            if(b > bot[i + 1]) b = bot[i + 1];
            bot[i] = top[i + 1] = b;
        }
        if(top[i + 1] < bot[i]) top[i + 1] = bot[i];
    }
    int zone_from = col_end - RA_UI_NEXT_MIN_PX;
    for(int i = 0; i < n; i++) {
        int need = RA_UI_MIN_TAP_PX - (bot[i] - top[i]);
        if(need <= 0) continue;
        /* Up: into the band above, or free rows. */
        int lim;
        if(i > 0 && bot[i - 1] == top[i]) lim = top[i - 1] + RA_UI_MIN_TAP_PX;
        else lim = i > 0 ? bot[i - 1] : col_top;
        if(i > 0 && firm[i - 1] && lim < box[i - 1].y2 + 1) lim = box[i - 1].y2 + 1;
        int t = top[i] - need;
        if(t < lim) t = lim;
        if(t < top[i]) {
            if(i > 0 && bot[i - 1] == top[i]) bot[i - 1] = t;
            top[i] = t;
        }
        need = RA_UI_MIN_TAP_PX - (bot[i] - top[i]);
        if(need <= 0) continue;
        /* Down: into the band below, or free rows above the next-page zone. */
        if(i + 1 < n && top[i + 1] == bot[i]) lim = bot[i + 1] - RA_UI_MIN_TAP_PX;
        else lim = i + 1 < n ? top[i + 1] : zone_from;
        if(i + 1 < n && firm[i + 1] && lim > box[i + 1].y1) lim = box[i + 1].y1;
        int b = bot[i] + need;
        if(b > lim) b = lim;
        if(b > bot[i]) {
            if(i + 1 < n && top[i + 1] == bot[i]) top[i + 1] = b;
            bot[i] = b;
        }
    }
    /* Rule 3: the next-page zone starts where the last item's band ends.
     * The page budget keeps RA_UI_NEXT_MIN_PX below that on every page; if
     * a layout ever ran over, the zone still never starts inside a box. */
    int last_bottom = RA_UI_TEXT_COL_Y, next_from = RA_UI_TEXT_COL_Y;
    for(int i = 0; i < n; i++) {
        if(box[i].y2 + 1 > last_bottom) last_bottom = box[i].y2 + 1;
        if(bot[i] > next_from) next_from = bot[i];
    }
    if(col_end - next_from < RA_UI_NEXT_MIN_PX) next_from = col_end - RA_UI_NEXT_MIN_PX;
    if(next_from < last_bottom) next_from = last_bottom;
    if(y >= next_from) return -2;
    for(int i = 0; i < n; i++)
        if(y >= top[i] && y < bot[i]) return who[i];
    return -1;
}

int ra_ui_preview_sentence(const ra_ui_t *ui)
{
    return ui ? ui->preview_sentence : -1;
}

/* ---- Theme / fonts -------------------------------------------------------- */

int ra_ui_apply_theme(ra_ui_t *ui)
{
    if(ui == NULL || ui->root == NULL) return 0;
    const ra_palette_t *to = ra_theme();
    if(ui->pal == to) return 0;
    int writes = ra_setpanel_apply_theme(ui->setp);
    /* While the Settings panel is open the reader under it is hidden
     * (rule 4): restyle only the panel now and walk the reader tree when the
     * panel closes (ra_ui_refresh), so a theme tap during narration costs one
     * panel redraw, not a full-tree restyle on top of it. */
    if(ui->settings_open) return writes;
    writes += ra_theme_recolor_tree(ui->root, ui->pal, to);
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
    ra_setpanel_apply_fonts(ui->setp);
    ui->fam = to;
    ui->menu_full[0] = '\0';
    ui->set.font = to;

    ra_chapter_t *ch = ui->chapter;
    if(ch != NULL && ui->texts != NULL && ui->st.chapter == ch) {
        /* Anchor: the playhead sentence while following, else the first
         * sentence of the page on screen. */
        int follow = ui->st.follow;
        int anchor = -1;
        if(follow && ui->st.active_sentence >= 0) anchor = ui->st.active_sentence;
        if(anchor < 0) anchor = ra_ui_first_sentence_on_page(ch, ui->st.page);
        if(ra_ui_paginate_ex(ch, ui->texts, ui->para_start, ui->figure_slot, ui->inline_map, NULL) == 0) {
            int p = anchor >= 0 ? ra_chapter_page_for_sentence(ch, anchor) : 0;
            if(p < 0) p = 0;
            ui->st.page = (int16_t)p;
            ui->st.follow = (uint8_t)follow;
        }
        ui->built_serial = -1;
        ui->built_page = -1;
        ui->marks_page = -1;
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

/* Chapter row i into its slot: number (or now_reading on the current row),
 * title, second line ("18:02", "12:40 left · 22%", check + "18:02"). */
static void bind_chapter_row(ra_ui_t *ui, int i, int cur)
{
    int slot = i % CHAPTER_ROWS;
    lv_obj_t *row = ui->buttons[RA_UI_BTN_CHAPTER_BASE + slot];
    btn_ctx_t *ctx = &ui->btn_ctx[RA_UI_BTN_CHAPTER_BASE + slot];
    int id = RA_UI_BTN_CHAPTER_BASE + i;
    if(ctx->id != id) {
        ctx->id = id;
        lv_obj_set_y(row, i * CHAPTER_ROW_H);
        const char *t = ui->cbs.chapter_title ? ui->cbs.chapter_title(ui->cbs.ctx, i) : NULL;
        char fit[160];
        ra_w_fit_text(fit, (int)sizeof(fit), (t && t[0]) ? t : "Untitled chapter", FONT_ROW, 160, 2);
        lv_label_set_text(ui->crow[slot].title, fit);   /* "…" after the second line */
        /* A one-line title and its second line sit together, centred in
         * the row; a two-line title keeps the second line at y 50. */
        lv_point_t sz;
        lv_text_get_size(&sz, lv_label_get_text(ui->crow[slot].title), FONT_ROW, 0, 0, 160, LV_TEXT_FLAG_NONE);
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
    if(is_cur && d > 0) {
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
    int slots = n < CHAPTER_ROWS ? n : CHAPTER_ROWS;
    int first = clamp_i32(lv_obj_get_scroll_y(ui->chapter_list) / CHAPTER_ROW_H - 1, 0, n - slots);
    ui->chapter_first = first;
    for(int i = first; i < first + slots; i++) bind_chapter_row(ui, i, cur);
}

static void chapter_scroll_cb(lv_event_t *e)
{
    ra_ui_t *ui = lv_event_get_user_data(e);
    int first = clamp_i32(lv_obj_get_scroll_y(ui->chapter_list) / CHAPTER_ROW_H - 1, 0,
                          ui->chapter_btn_count - CHAPTER_ROWS);
    if(first != ui->chapter_first) display_chapters(ui, current_chapter(ui));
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
 * book has none. Rebuilt only when the host's count changes (or it says
 * the list changed), never per poll; Bookmarks move below it. */
static void refresh_figure_rows(ra_ui_t *ui)
{
    int n = ui->cbs.figure_count ? ui->cbs.figure_count(ui->cbs.ctx) : 0;
    if(n < 0) n = 0;
    if(n > RA_UI_MAX_FIGURES) n = RA_UI_MAX_FIGURES;
    if(ui->fig_known == n) return;
    ui->fig_known = n;
    for(int k = 0; k < ui->fig_built_count; k++) {
        lv_obj_t *b = ui->buttons[RA_UI_BTN_FIGURE_ROW0 + k];
        if(b) lv_obj_delete(b);
        ui->buttons[RA_UI_BTN_FIGURE_ROW0 + k] = NULL;
    }
    ui->fig_built_count = 0;
    if(ui->fig_header) {
        lv_obj_delete(ui->fig_header);
        ui->fig_header = NULL;
    }
    ui->fig_section_h = 0;
    ui->bm_built_serial = -1;              /* Bookmarks follow at the new y */
    if(n == 0 || !ui->cbs.figure_info) return;
    int y = ui->chapter_btn_count * CHAPTER_ROW_H;
    int lh = lv_font_get_line_height(FONT_UI);
    ui->fig_header = ra_w_box(ui->chapter_list, 0, y, RA_UI_W, BM_HEADER_H, COL_SURFACE, LV_OPA_COVER);
    ra_w_icon(ui->fig_header, 16, 10, RA_ICON_FIGURE, 16, COL_ACCENT);
    ra_w_label(ui->fig_header, 38, (BM_HEADER_H - lh) / 2, 160, lh, "Figures", FONT_UI, COL_INK_SOFT,
               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    y += BM_HEADER_H;
    int rows = 0;
    for(int k = 0; k < n; k++) {
        ra_ui_figure_info_t fi;
        lv_memzero(&fi, sizeof(fi));
        if(ui->cbs.figure_info(ui->cbs.ctx, k, &fi) != 0) continue;
        fi.caption[sizeof(fi.caption) - 1] = 0;
        lv_obj_t *row = ra_w_button(ui->chapter_list, 0, y + rows * BM_ROW_H, RA_UI_W, BM_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        lv_obj_set_style_bg_color(row, HEX(COL_PAPER), 0);
        ra_w_pressable(row, COL_ACCENT_FILL);
        bubble(row);
        char t[40];
        if(fi.number > 0) lv_snprintf(t, sizeof(t), "Figure %d \xC2\xB7 Ch %d", fi.number, fi.chapter + 1);
        else lv_snprintf(t, sizeof(t), "Figure \xC2\xB7 Ch %d", fi.chapter + 1);
        lv_obj_t *title = ra_w_label(row, 16, 9, 188, 20, t, FONT_ROW, COL_INK, LV_LABEL_LONG_MODE_DOTS,
                                     LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(title, COL_INK, COL_ON_ACCENT);
        char fit[96];
        ra_w_fit_text(fit, (int)sizeof(fit), fi.caption, FONT_UI, 188, 1);
        lv_obj_t *sub = ra_w_label(row, 16, 31, 188, lh, fit, FONT_UI, COL_INK_SOFT,
                                   LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(sub, COL_INK_SOFT, COL_ON_ACCENT);
        lv_obj_t *chev = ra_w_icon(row, 216, 21, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
        ra_w_icon_states(chev, COL_INK_SOFT, COL_ON_ACCENT);
        ra_w_rule(row, 16, BM_ROW_H - 1, RA_UI_W - 16);
        /* Row k opens figure k of the host's list, whichever rows it skipped. */
        wire_button(ui, row, RA_UI_BTN_FIGURE_ROW0 + rows);
        ui->btn_ctx[RA_UI_BTN_FIGURE_ROW0 + rows].id = RA_UI_BTN_FIGURE_ROW0 + k;
        rows++;
    }
    ui->fig_built_count = rows;
    ui->fig_section_h = BM_HEADER_H + rows * BM_ROW_H;
}

void ra_ui_figures_changed(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->fig_known = -1;
    if(ui->drawer_open) ra_ui_refresh(ui);
}

int ra_ui_figure_row_count(const ra_ui_t *ui)
{
    return ui ? ui->fig_built_count : 0;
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
    if(ui->bm_count <= 0) return;
    int y = ui->chapter_btn_count * CHAPTER_ROW_H + ui->fig_section_h;
    int lh = lv_font_get_line_height(FONT_UI);
    ui->bm_header = ra_w_box(ui->chapter_list, 0, y, RA_UI_W, BM_HEADER_H, COL_SURFACE, LV_OPA_COVER);
    ra_w_icon(ui->bm_header, 16, 10, RA_ICON_BOOKMARK, 16, COL_ACCENT);
    ra_w_label(ui->bm_header, 38, (BM_HEADER_H - lh) / 2, 160, lh, "Bookmarks", FONT_UI, COL_INK_SOFT,
               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    y += BM_HEADER_H;
    for(int k = 0; k < ui->bm_count; k++) {
        const ra_ui_bookmark_t *bm = &ui->bm[k];
        lv_obj_t *row = ra_w_button(ui->chapter_list, 0, y + k * BM_ROW_H, RA_UI_W, BM_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        lv_obj_set_style_bg_color(row, HEX(COL_SURFACE), 0);
        ra_w_pressable(row, COL_ACCENT_FILL);
        bubble(row);
        char t[32], tb[16];
        fmt_clock(tb, sizeof(tb), bm->ms);
        lv_snprintf(t, sizeof(t), "Ch %d \xC2\xB7 %s", bm->chapter + 1, tb);
        ui->brow[k].title = ra_w_label(row, 16, 9, 188, 20, t, FONT_ROW, COL_INK, LV_LABEL_LONG_MODE_DOTS,
                                       LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(ui->brow[k].title, COL_INK, COL_ON_ACCENT);
        char fit[96];
        ra_w_fit_text(fit, (int)sizeof(fit), bm->snippet, FONT_UI, 188, 1);
        ui->brow[k].sub = ra_w_label(row, 16, 31, 188, lh, fit, FONT_UI, COL_INK_SOFT,
                                     LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
        ra_w_text_states(ui->brow[k].sub, COL_INK_SOFT, COL_ON_ACCENT);
        lv_obj_t *chev = ra_w_icon(row, 216, 21, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
        ra_w_icon_states(chev, COL_INK_SOFT, COL_ON_ACCENT);
        ui->brow[k].chev = chev;
        ra_w_rule(row, 16, BM_ROW_H - 1, RA_UI_W - 16);
        wire_button(ui, row, RA_UI_BTN_BOOKMARK_ROW0 + k);
        ui->bm_built_count++;
    }
}

/* "Remove bookmark?" prompt on bookmark row k (-1 restores). */
static void set_bm_prompt(ra_ui_t *ui, int k)
{
    if(ui->bm_prompt == k) return;
    if(ui->bm_prompt >= 0 && ui->bm_prompt < ui->bm_built_count) {
        int p = ui->bm_prompt;
        char t[32], tb[16];
        fmt_clock(tb, sizeof(tb), ui->bm[p].ms);
        lv_snprintf(t, sizeof(t), "Ch %d \xC2\xB7 %s", ui->bm[p].chapter + 1, tb);
        lv_label_set_text(ui->brow[p].title, t);
        ra_w_text_states(ui->brow[p].title, COL_INK, COL_ON_ACCENT);
        char fit[96];
        ra_w_fit_text(fit, (int)sizeof(fit), ui->bm[p].snippet, FONT_UI, 188, 1);
        lv_label_set_text(ui->brow[p].sub, fit);
        if(ui->brow[p].chev) lv_obj_remove_flag(ui->brow[p].chev, LV_OBJ_FLAG_HIDDEN);
    }
    ui->bm_prompt = k;
    if(k >= 0 && k < ui->bm_built_count) {
        /* A confirmation, not a link: no "go there" chevron, and the second
         * line says how to back out. */
        lv_label_set_text(ui->brow[k].title, RA_UI_BM_REMOVE_ASK);
        ra_w_text_states(ui->brow[k].title, COL_WARN, COL_ON_ACCENT);
        lv_label_set_text(ui->brow[k].sub, RA_UI_BM_REMOVE_KEEP);
        if(ui->brow[k].chev) lv_obj_add_flag(ui->brow[k].chev, LV_OBJ_FLAG_HIDDEN);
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

static int spoken_page(const ra_ui_t *cui)
{
    ra_ui_t *ui = (ra_ui_t *)cui;     /* updates the last-spoken cache only */
    if(!ui->st.audio_ok || ui->chapter == NULL) return -1;
    int s = (int)ui->st.active_sentence;
    if(s >= 0) {
        ui->last_spoken = s;
        ui->last_spoken_ch = ui->chapter;
    }
    else if(ui->last_spoken_ch == ui->chapter && ui->last_spoken >= 0) {
        s = ui->last_spoken;          /* a gap between cues: same page */
    }
    if(s < 0) return -1;
    return ra_chapter_page_for_sentence(ui->chapter, s);
}

/* The strip state without (skip_notice) or with the notice. */
static int strip_state_of(const ra_ui_t *ui, int page, int skip_notice)
{
    if(wrong_audio(ui) || !ui->st.has_audio || ui->err1[0]) return RA_UI_STRIP_ERROR;
    if(!skip_notice && notice_active(ui)) return RA_UI_STRIP_NOTICE;
    /* Browsing away outranks "Back to where I was": once the reader pages
     * off, strip B's job is to return to the spoken page. */
    int sp = spoken_page(ui);
    if(!ui->st.follow && sp >= 0 && sp != page) return RA_UI_STRIP_BROWSING;
    if(ui->back_active) return RA_UI_STRIP_BACK_TO;
    if(ui->resumed) return RA_UI_STRIP_RESUMED;
    /* "The end" only over the book's last page: a reader looking at an
     * earlier page sees the plain status instead of a contradiction. */
    if(book_end(ui) && page >= (int)page_count_of(ui) - 1) return RA_UI_STRIP_BOOK_END;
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

static void refresh_strip(ra_ui_t *ui, int page)
{
    ra_chapter_t *ch = ui->chapter;
    int state = strip_state_of(ui, page, 0);
    int under = strip_state_of(ui, page, 1);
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
            int sp = spoken_page(ui);
            lv_snprintf(b1, sizeof(b1), "Now reading \xC2\xB7 p %d", sp + 1);
            if(ra_w_text_w(b1, FONT_UI) > 120) lv_snprintf(b1, sizeof(b1), "Now p %d", sp + 1);
            t1 = b1;
            /* Pages turn sideways, so the chevron points the way a swipe
             * would go: left to an earlier page, right to a
             * later one. */
            chev = sp < page ? RA_ICON_CHEVRON_LEFT : RA_ICON_CHEVRON_RIGHT;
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
            t1 = ui->st.playing ? "Playing" : "Paused";
            int32_t left = ch ? (int32_t)ch->audio_duration_ms - ui->st.media_ms : 0;
            if(left < 0) left = 0;
            char c[16];
            fmt_clock(c, sizeof(c), left);
            lv_snprintf(tbuf, sizeof(tbuf), "%s left", c);
            show_time = 1;
            break;
        }
    }

    /* B fill: accent whenever its tap navigates (rule 3), pressed one step
     * darker; surface otherwise, pressed accent_fill. */
    ui_set_bg_color(ui, ui->b_btn, accent ? COL_ACCENT_FILL : COL_SURFACE);
    if(accent != ui->b_accent) {
        ui->b_accent = accent;
        lv_obj_set_style_bg_color(ui->b_btn, HEX(accent ? COL_ACCENT_DOWN : COL_ACCENT_FILL), LV_STATE_PRESSED);
        ui->stat_lv_sets++;
    }
    /* B is a target only while it navigates (accent fill, rule 3): a slot
     * that shows a status ("Paused 0:48 left", a notice, "Resumed") is a
     * label, and play/pause lives on A alone, so a press on B never fills a
     * plain status line with slate and never pauses by surprise. */
    ui_set_clickable(ui, ui->b_btn, clickable && accent);

    int lh = lv_font_get_line_height(FONT_UI);
    int x = icon >= 0 ? 32 : 8;
    ui_set_hidden(ui, ui->b_icon, icon < 0);
    if(icon >= 0) {
        ui_set_icon(ui, ui->b_icon, icon, 20);
        ui_set_img_color(ui, ui->b_icon, accent ? COL_ON_ACCENT : icon_col);
    }
    ui->b_icon_id = icon;
    ui_set_text(ui, ui->b_text, t1);
    ui_set_text_color(ui, ui->b_text, accent ? COL_ON_ACCENT : t1_col);
    ui_set_hidden(ui, ui->b_text2, t2 == NULL);
    if(t2) {
        ui_set_text(ui, ui->b_text2, t2);
        ui_set_pos(ui, ui->b_text, x, 5);
        ui_set_pos(ui, ui->b_text2, x, 25);
    }
    else {
        ui_set_pos(ui, ui->b_text, x, (RA_UI_STRIP_H - lh) / 2);
    }
    /* Following: the word sits at x 64 (no icon), the time fills 136..224. */
    int tw = chev >= 0 ? 152 - x : (show_time ? 72 : 176 - x);
    if(lv_obj_get_style_width(ui->b_text, LV_PART_MAIN) != tw) {
        lv_obj_set_width(ui->b_text, tw);
        ui->stat_lv_sets++;
    }
    ui_set_hidden(ui, ui->b_time, !show_time);
    ui_set_text(ui, ui->b_time, show_time ? tbuf : "");
    ui_set_hidden(ui, ui->b_chev, chev < 0);
    if(chev >= 0) ui_set_icon(ui, ui->b_chev, chev, 20);

    /* A: always play/pause; play in ink_faint and not clickable at the
     * book end; audio_off in ink_faint without usable audio, so the greyed
     * control says why it cannot play. */
    int a_ok = ui->st.audio_ok && !ui->err1[0] && !book_end(ui);
    int a_icon = (ui->st.playing && a_ok) ? RA_ICON_PAUSE : RA_ICON_PLAY;
    if(state == RA_UI_STRIP_ERROR) a_icon = RA_ICON_AUDIO_OFF;   /* every error: nothing plays */
    ui_set_icon(ui, ui->a_icon, a_icon, 20);
    ui->a_icon_id = a_icon;
    ui_set_img_color(ui, ui->a_icon, a_ok ? COL_INK : COL_INK_FAINT);
    ui_set_clickable(ui, ui->a_btn, a_ok);

    /* Text for hosts and tests: words, second line and time joined. */
    lv_snprintf(ui->strip_buf, sizeof(ui->strip_buf), "%s%s%s%s%s", t1, t2 ? " " : "", t2 ? t2 : "",
                show_time ? " " : "", show_time ? tbuf : "");

}

/* One form of the top bar Contents label (0 "Ch 2 · p 1/3", 1 "2 · p 1/3",
 * 2 "p 1/3", 3 "1/3"), with the page number given as text. */
static void menu_form_text(char *buf, size_t cap, int form, int cur, const char *page, int pages)
{
    if(form == 0) lv_snprintf(buf, cap, "Ch %d \xC2\xB7 p %s/%d", cur + 1, page, pages);
    else if(form == 1) lv_snprintf(buf, cap, "%d \xC2\xB7 p %s/%d", cur + 1, page, pages);
    else if(form == 2) lv_snprintf(buf, cap, "p %s/%d", page, pages);
    else lv_snprintf(buf, cap, "%s/%d", page, pages);
}

/* Top bar Contents label: the first form that fits MENU_TEXT_W for every
 * page of the chapter (measured with the widest page number), so turning a
 * page never changes the form ("Ch 2 · p 1/3" then "2 · p 2/3"). */
static void refresh_menu(ra_ui_t *ui, int page, int pages)
{
    char buf[32];
    int cur = current_chapter(ui);
    int total = ui->cbs.chapter_count ? ui->cbs.chapter_count(ui->cbs.ctx) : ui->chapter_btn_count;
    if(cur >= 0 && total <= 0) cur = -1;
    char pnum[12];
    lv_snprintf(pnum, sizeof(pnum), "%d", page + 1);
    /* "p" labels the page count so "1/2" never reads as chapter 1 of 2. */
    menu_form_text(buf, sizeof(buf), cur >= 0 ? 0 : 2, cur, pnum, pages);
    if(lv_strcmp(buf, ui->menu_full) != 0) {
        lv_strlcpy(ui->menu_full, buf, sizeof(ui->menu_full));
        /* The widest page number of this chapter: its digit count, each digit
         * the widest one in the UI font. */
        char wd = '0';
        int ww = -1;
        for(char d = '0'; d <= '9'; d++) {
            char s[2] = { d, '\0' };
            int w = ra_w_text_w(s, FONT_UI);
            if(w > ww) { ww = w; wd = d; }
        }
        char widest[12];
        int nd = 0;
        for(int n = pages > 0 ? pages : 1; n > 0 && nd < (int)sizeof(widest) - 1; n /= 10) widest[nd++] = wd;
        widest[nd] = '\0';
        int form = cur >= 0 ? 0 : 2;
        for(; form < 3; form++) {
            menu_form_text(buf, sizeof(buf), form, cur, widest, pages);
            if(ra_w_text_w(buf, FONT_UI) <= MENU_TEXT_W) break;
        }
        menu_form_text(buf, sizeof(buf), form, cur, pnum, pages);
        lv_strlcpy(ui->menu_text, buf, sizeof(ui->menu_text));
    }
    ui_set_text(ui, ui->menu_label, ui->menu_text);
}

/* Reader nodes are hidden under a full-screen panel (rule 4: no hits, no
 * redraws beneath it). */
static void reader_hidden(ra_ui_t *ui, int hidden)
{
    lv_obj_t *nodes[4] = { ui->chrome_top, ui->text_area, ui->chrome_bottom, NULL };
    for(int i = 0; nodes[i]; i++) ui_set_hidden(ui, nodes[i], hidden);
    if(hidden) {
        ui_set_hidden(ui, ui->mark_bar, 1);
        for(int k = 0; k < BM_MARKS; k++) ui_set_hidden(ui, ui->bm_mark[k], 1);
        ui->marks_page = -1;
    }
}

void ra_ui_refresh(ra_ui_t *ui)
{
    if(ui == NULL) return;
    ui->stat_refreshes++;
    if(ui->pal != ra_theme()) ra_ui_apply_theme(ui);
    if(ui->fam != ra_font_family_get()) ra_ui_apply_fonts(ui);

    if(ui->settings_open) ui->stat_lv_sets += (uint32_t)ra_setpanel_sync(ui->setp, &ui->set);
    int panel = ui->drawer_open || ui->settings_open;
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
    int pages = page_count_of(ui) > 0 ? (int)page_count_of(ui) : 1;
    int page = clamp_i32((int)ui->st.page, 0, pages - 1);

    if(ui->built_serial != ui->chapter_serial || ui->built_page != page) rebuild_page(ui);
    if(!panel) {
        apply_highlight(ui);
        refresh_marks(ui);
    }

    /* Status string (host/selftest API). */
    const char *status;
    if(wrong_audio(ui)) status = "Wrong audio";
    else if(notice_active(ui)) status = ui->notice;
    else if(ui->st.chapter_ended && ui->st.follow) status = "End of chapter";
    else if(ui->st.follow) status = ui->st.playing ? "Narrating" : "Paused";
    else if(!ui->st.has_audio) status = "Reader only";
    else status = "Browsing";
    lv_strlcpy(ui->status_text, status, sizeof(ui->status_text));

    refresh_strip(ui, page);
    refresh_menu(ui, page, pages);

    if(ui->drawer_open) {
        int cur = current_chapter(ui);
        if(cur != ui->scrolled_cur) {
            ui->scrolled_cur = cur;
            int busy = lv_obj_is_scrolling(ui->chapter_list);
            for(int i = 0; !busy && i < CHAPTER_ROWS && i < ui->chapter_btn_count; ++i)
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
    }
}

/* ---- Notice / error / one-shot states ------------------------------------ */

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

static void drop_notice(ra_ui_t *ui)
{
    ui->notice[0] = '\0';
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
    ui->chapter = ch;
    ui->last_spoken = -1;
    ui->last_spoken_ch = NULL;
    ui->texts = texts;
    ui->para_start = para_start;
    ui->figure_slot = opts->figure_slot;
    ui->inline_map = opts->inline_map;
    ra_inline_view_bind(ui->inl, ui->inline_map);
    ui->chapter_serial++;
    ui->built_serial = -1;
    ui->built_page = -1;
    ui->marks_page = -1;
    drop_notice(ui);
    ui->err1[0] = ui->err2[0] = 0;
    clear_resumed(ui);

    ra_state_open_chapter(&ui->st, ch, opts->media_ms, opts->audio_id, opts->playing, opts->start_following);
    if(opts->audio_id == NULL) {
        /* No audio backend linked at all (reader-only): distinct from wrong audio. */
        ui->st.has_audio = 0;
        ui->st.audio_ok = 0;
        ui->st.follow = 0;
    }
    ra_ui_refresh(ui);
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

uint32_t ra_ui_update(ra_ui_t *ui, const char *audio_id, int32_t media_ms, int playing)
{
    if(ui == NULL) return RA_CHANGE_NONE;
    int was_ended = ui->st.chapter_ended;
    uint32_t change = ra_state_update(&ui->st, audio_id, media_ms, playing);
    if(playing && ui->resumed) clear_resumed(ui);
    (void)was_ended;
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
        /* Paging back onto the spoken page rejoins narration: the strip
         * says "Playing" there, so the next page turn must follow too. */
        if(!ui->st.follow && ui->st.audio_ok) {
            int sp = spoken_page(ui);
            if(sp >= 0 && sp == (int)ui->st.page) ra_state_follow_now(&ui->st);
        }
        drop_notice(ui);
        ra_ui_refresh(ui);
        ui_status(ui, delta > 0 ? "browse next" : "browse prev");
    }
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
    drop_notice(ui);
    ra_ui_refresh(ui);
    ui_status(ui, "follow");
    return change;
}

void ra_ui_on_tap_sentence(ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->st.chapter == NULL) return;

    if(ra_inline_slot(ui->inline_map, sentence) >= 0) return;   /* an image row is not a sentence */
    int slot = ra_ui_figure_slot(ui, sentence);
    if(slot >= 0) {
        ui_status(ui, "open figure");
        if(ui->cbs.open_figure) ui->cbs.open_figure(ui->cbs.ctx, slot, sentence);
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
    if(ui == NULL) return -1;
    int r = ra_ui_column_hit(ui, y);
    if(r >= 0) ra_ui_on_tap_sentence(ui, r);
    /* r == -2, the rows below the last item: nothing. Pages turn by swipe only. */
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

/* Hold on a sentence (600 ms): add a bookmark there. The mark appears in
 * the right margin and the strip says so. A sentence that already has one
 * keeps it ("Already bookmarked"): removal asks first, in Contents. A full
 * list refuses ("Bookmarks full") instead of dropping the oldest. */
void ra_ui_on_hold_sentence(ra_ui_t *ui, int sentence)
{
    if(ui == NULL || ui->chapter == NULL || ui->texts == NULL) return;
    if(sentence < 0 || sentence >= ui->chapter->sentence_count) return;
    if(ra_ui_figure_slot(ui, sentence) >= 0) return;
    if(ra_inline_slot(ui->inline_map, sentence) >= 0) return;
    int cur = current_chapter(ui);
    int k = bookmark_index(ui, cur, sentence);
    if(k >= 0) {
        ui_status(ui, "bookmark: already there");
        ra_ui_set_notice(ui, "Already bookmarked");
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
    ra_ui_refresh(ui);
}

/* Bookmark file (state/<book>.bm, goals F9): a "RABM1" line, then one line
 * per bookmark: "chapter sentence ms snippet" (snippet to the line end,
 * newlines in it become spaces). Plain text, no libc, so the device and
 * the mock share it. */
int ra_ui_bookmarks_format(const ra_ui_t *ui, char *buf, int cap)
{
    if(buf == NULL || cap < 8) return -1;
    int n = (int)lv_snprintf(buf, (uint32_t)cap, "RABM1\n");
    for(int k = 0; ui != NULL && k < ui->bm_count; k++) {
        const ra_ui_bookmark_t *b = &ui->bm[k];
        char s[sizeof(b->snippet)];
        lv_strlcpy(s, b->snippet, sizeof(s));
        for(char *p = s; *p; p++) if(*p == '\n' || *p == '\r') *p = ' ';
        int w = (int)lv_snprintf(buf + n, (uint32_t)(cap - n), "%d %d %d %s\n", (int)b->chapter, (int)b->sentence,
                                 (int)b->ms, s);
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
    for(int i = 0; i < 6; i++) if(buf[i] != magic[i]) return -1;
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
        if(q && c >= 0 && s >= 0) {
            ra_ui_bookmark_t *b = &list[n++];
            lv_memzero(b, sizeof(*b));
            b->chapter = (int16_t)c;
            b->sentence = (int16_t)s;
            b->ms = ms;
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
        if(ui->cbs.seek && ms >= 0) ui->cbs.seek(ui->cbs.ctx, ms);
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
        for(int i = k; i + 1 < ui->bm_count; i++) ui->bm[i] = ui->bm[i + 1];
        ui->bm_count--;
        ui->bm_serial++;
        ui->bm_prompt = -1;
        if(ui->bm_prompt_timer) lv_timer_pause(ui->bm_prompt_timer);
        if(ui->cbs.bookmarks_changed) ui->cbs.bookmarks_changed(ui->cbs.ctx);
        ra_ui_set_notice(ui, "Bookmark removed");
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

/* ---- Panels --------------------------------------------------------------- */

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
    if(open && ui->settings_open) hide_settings(ui);
    ui->drawer_open = open;
    ui->scrolled_cur = -1;
    if(!open) set_bm_prompt(ui, -1);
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
            ui->sleep_running = 0;
            sleep_check(ui);
            break;
        case RA_UI_SET_FIGURES:
            value = value ? 1 : 0;
            if(s->figures_on == value) return;
            s->figures_on = value;
            break;
        case RA_UI_SET_TRANS:
            value = value == RA_TRANS_INSTANT ? RA_TRANS_INSTANT : RA_TRANS_SLIDE;
            if(s->transitions == value) return;
            s->transitions = value;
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

/* ---- Swipes ---------------------------------------------------------------- */

int ra_ui_swipe_classify(int x0, int y0, int dx, int dy)
{
    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    if(ax < RA_UI_SWIPE_MIN_PX && ay < RA_UI_SWIPE_MIN_PX) return RA_UI_SWIPE_NONE;
    if(ax >= ay) {
        /* Any horizontal swipe turns the page, from the top bar too. */
        if(dx > 0 && x0 < RA_UI_EDGE_PX)
            return ax >= RA_UI_EDGE_TRAVEL ? RA_UI_SWIPE_LIBRARY : RA_UI_SWIPE_PAGE_PREV;
        return dx < 0 ? RA_UI_SWIPE_PAGE_NEXT : RA_UI_SWIPE_PAGE_PREV;
    }
    if(dy < 0 && y0 >= RA_UI_STRIP_Y) return RA_UI_SWIPE_CONTENTS;
    if(dy > 0 && y0 < RA_UI_HEADER_H) return RA_UI_SWIPE_SETTINGS;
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
        case RA_UI_SWIPE_CLOSE:
            ui_status(ui, "swipe: close contents");
            ra_ui_set_drawer_open(ui, 0);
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
    if(ui->drawer_open) act = contents_closes(list_top0, x0, dx, dy) ? RA_UI_SWIPE_CLOSE : RA_UI_SWIPE_NONE;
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
        default:
            return 0;
    }
}

static int tr_travel(int kind, int dx, int dy)
{
    return kind == RA_TR_LIBRARY ? dx : kind == RA_TR_CONTENTS ? -dy : dy;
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
    ui->sw.tr = 2;                                   /* decided now, once */
    if(ui->set.transitions != RA_TRANS_SLIDE || ui->sw.held || ui->sw.still || ui->sw.done) return;
    if(ui->drawer_open || ui->settings_open || lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) return;
    if(lv_tick_elaps(ui->sw.t0) > RA_UI_SWIPE_MAX_MS) return;
    int kind = RA_TR_NONE;
    if(ui->sw.x0 < RA_UI_EDGE_PX && dx > 0 && ax > ay) kind = RA_TR_LIBRARY;
    else if(ui->sw.y0 >= RA_UI_STRIP_Y && dy < 0 && ay > ax) kind = RA_TR_CONTENTS;
    else if(ui->sw.y0 < RA_UI_HEADER_H && dy > 0 && ay > ax) kind = RA_TR_SETTINGS;
    if(kind == RA_TR_NONE) return;
    /* The snapshot shows the reader at rest: no pressed tint. */
    set_pressed_sentence(ui, -1);
    lv_obj_t *act = lv_indev_get_active_obj();
    if(act) lv_obj_remove_state(act, LV_STATE_PRESSED);
    if(!ra_trans_begin(kind, lv_obj_get_screen(ui->root), tr_dest, ui)) {
        ui_status(ui, "slide refused: instant switch");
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
              kind == RA_TR_CONTENTS ? RA_UI_SWIPE_CONTENTS : RA_UI_SWIPE_SETTINGS;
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

/* A page-turn swipe whose page turned under the finger (narration auto-
 * turned it after the press) is dropped (section 13): turning from the new
 * page would skip one. Swipes that open or close a screen are not about
 * the page and still act. */
static int swipe_page_turned(ra_ui_t *ui, int dx, int dy)
{
    if(ui->drawer_open || ui->settings_open || !press_page_changed(ui)) return 0;
    int act = ra_ui_swipe_classify(ui->sw.x0, ui->sw.y0, dx, dy);
    if(act != RA_UI_SWIPE_PAGE_NEXT && act != RA_UI_SWIPE_PAGE_PREV) return 0;
    ui_status(ui, "swipe dropped: the page turned under the finger");
    return 1;
}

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

    switch(code) {
        case LV_EVENT_PRESSED:
            /* A press anywhere else ends a sentence's pressed tint that a
             * lost release (indev reset) may have left behind. */
            if(lv_event_get_target(e) != ui->text_area) set_pressed_sentence(ui, -1);
            ui->sw.down = 1;
            ui->sw.done = 0;
            ui->sw.held = 0;
            ui->sw.still = 0;
            ui->sw.long_tap = 0;
            ui->sw.page0 = ui->built_page;
            ui->sw.serial0 = ui->chapter_serial;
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
            if(!ui->sw.down || ui->sw.done) break;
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
            if(swipe_page_turned(ui, dx, dy)) break;
            on_swipe(ui, ui->sw.x0, ui->sw.y0, dx, dy, RA_UI_SWIPE_PATH_GESTURE, ui->sw.list_top0);
            break;
        }
        case LV_EVENT_RELEASED: {
            if(!ui->sw.down) break;
            ui->sw.down = 0;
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
            if(swipe_page_turned(ui, dx, dy)) break;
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

/* The page under the finger changed since it went down. */
static int press_page_changed(const ra_ui_t *ui)
{
    return ui->sw.page0 != ui->built_page || ui->sw.serial0 != ui->chapter_serial;
}

static void set_pressed_sentence(ra_ui_t *ui, int s)
{
    if(ui->pressed_sentence == s) return;
    ui->pressed_sentence = s;
    apply_highlight(ui);
}

/* The text column: tap by y (7.3), the pressed tint, and the 600 ms hold. */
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
        int s = ra_ui_column_hit(ui, (int)p.y);
        /* The current sentence too: its pressed fill is the line colour
         * with the bar kept (apply_highlight), so a press never looks like
         * the highlight moved and never shows nothing (section 14). */
        set_pressed_sentence(ui, s);
    }
    else if(code == LV_EVENT_PRESSING) {
        /* The column gets PRESSING before it bubbles to the root tracker,
         * so measure this read's travel here instead of reading sw.moved. */
        int32_t moved = ui->sw.moved;
        if(indev != NULL) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            int32_t mx = p.x - ui->sw.x0, my = p.y - ui->sw.y0;
            if(mx < 0) mx = -mx;
            if(my < 0) my = -my;
            if(mx > moved) moved = mx;
            if(my > moved) moved = my;
        }
        if(moved >= RA_UI_TAP_SLOP) {
            set_pressed_sentence(ui, -1);
            return;
        }
        if(!ui->sw.held && ui->sw.down && lv_tick_elaps(ui->sw.t0) >= RA_UI_LONG_PRESS_MS) {
            ui->sw.held = 1;
            set_pressed_sentence(ui, -1);
            /* A page that turned under the finger (narration moved on) is
             * not the page that was pressed: no bookmark at all. */
            if(!press_page_changed(ui)) {
                int s = ra_ui_column_hit(ui, (int)ui->sw.y0);
                if(s >= 0) ra_ui_on_hold_sentence(ui, s);
            }
        }
    }
    else if(code == LV_EVENT_RELEASED) {
        set_pressed_sentence(ui, -1);
        /* Still and released on the first read at or past the hold time:
         * no PRESSING read fired the hold, and the release makes the press
         * a long tap (CLICKED dropped), so the hold acts here. */
        if(indev != NULL && !ui->sw.held && ui->sw.down && lv_tick_elaps(ui->sw.t0) >= RA_UI_LONG_PRESS_MS) {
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
                    int s = ra_ui_column_hit(ui, (int)ui->sw.y0);
                    if(s >= 0) ra_ui_on_hold_sentence(ui, s);
                }
            }
        }
    }
    else if(code == LV_EVENT_PRESS_LOST) {
        set_pressed_sentence(ui, -1);
    }
    else if(code == LV_EVENT_CLICKED) {
        if(ui->sw.held) {               /* the hold already acted */
            ui->sw.held = 0;
            return;
        }
        int y = indev ? (int)ui->sw.y0 : -1;
        if(y < 0) return;
        if(take_long_tap(ui)) return;
        if(press_page_changed(ui)) {    /* the press was on another page */
            ui_status(ui, "tap dropped: the page turned under the finger");
            return;
        }
        ra_ui_on_column_tap(ui, y);
    }
}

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
    if(ui->bm_prompt >= 0 && !(id >= RA_UI_BTN_BOOKMARK_ROW0 && id < RA_UI_BTN_FIGURE_ROW0)) set_bm_prompt(ui, -1);
    if(id >= RA_UI_BTN_CHAPTER_BASE) {
        ra_ui_on_chapter_button(ui, id - RA_UI_BTN_CHAPTER_BASE);
        return;
    }
    if(id >= RA_UI_BTN_FIGURE_ROW0) {
        int k = id - RA_UI_BTN_FIGURE_ROW0;
        ui_status(ui, "contents figure");
        if(ui->cbs.open_book_figure) ui->cbs.open_book_figure(ui->cbs.ctx, k);
        return;
    }
    if(id >= RA_UI_BTN_BOOKMARK_ROW0) {
        int k = id - RA_UI_BTN_BOOKMARK_ROW0;
        if(ui->bm_prompt >= 0 && ui->bm_prompt != k) { set_bm_prompt(ui, -1); return; }
        on_bookmark_row(ui, k);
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
            if(ui->drawer_open) ra_ui_set_drawer_open(ui, 0);
            if(ui->settings_open) ra_ui_set_settings_open(ui, 0);
            ui_status(ui, "library");
            if(ui->cbs.exit_to_library) ui->cbs.exit_to_library(ui->cbs.ctx);
            break;
        case RA_UI_BTN_STRIP_A:
        case RA_UI_BTN_PLAY_PAUSE:
            /* A tap on play/pause while the spoken sentence is on this page
             * also rejoins it (no seek). */
            if(!ui->st.follow && ui->st.audio_ok && !ui->strip_follow) ra_state_follow_now(&ui->st);
            ra_ui_on_play_pause(ui);
            break;
        case RA_UI_BTN_STRIP:
        case RA_UI_BTN_FOLLOW: {
            int st = ui->strip_state == RA_UI_STRIP_NOTICE ? ui->strip_under : ui->strip_state;
            switch(st) {
                case RA_UI_STRIP_BACK_TO: jump_back(ui); break;
                case RA_UI_STRIP_BROWSING: ra_ui_follow(ui); break;
                case RA_UI_STRIP_RESUMED:
                    clear_resumed(ui);
                    if(!ui->st.playing) ra_ui_on_play_pause(ui);
                    else ra_ui_refresh(ui);
                    break;
                case RA_UI_STRIP_FOLLOWING:
                    if(!ui->st.follow && ui->st.audio_ok) ra_state_follow_now(&ui->st);
                    ra_ui_on_play_pause(ui);
                    break;
                default: break;   /* errors and the book end: no tap */
            }
            break;
        }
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
            if(id >= RA_UI_BTN_SET_LIGHT && id <= RA_UI_BTN_SET_TRANS_INSTANT) {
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

/* ---- Introspection ------------------------------------------------------- */

const ra_state_t *ra_ui_state(const ra_ui_t *ui) { return ui ? &ui->st : NULL; }
lv_obj_t *ra_ui_button(ra_ui_t *ui, int button_id) { return ui ? find_button(ui, button_id) : NULL; }

lv_obj_t *ra_ui_sentence_widget(ra_ui_t *ui, int sentence)
{
    if(ui == NULL) return NULL;
    int i = label_index_of(ui, sentence);
    return i >= 0 ? ui->page_labels[i].obj : NULL;
}

int ra_ui_sentence_widget_count(const ra_ui_t *ui) { return ui ? ui->label_count : 0; }
int ra_ui_page_sentence_count(const ra_ui_t *ui) { return ui ? ui->label_count : 0; }
int ra_ui_built_page(const ra_ui_t *ui) { return ui ? ui->built_page : -1; }
int ra_ui_highlighted_sentence(const ra_ui_t *ui) { return ui ? ui->highlighted : -1; }

int ra_ui_follow_enabled_ui(const ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL) return 0;
    if(wrong_audio(ui)) return 0;
    return ui->st.follow ? 1 : 0;
}

int ra_ui_wrong_audio_ui(const ra_ui_t *ui) { return ui ? wrong_audio(ui) : 0; }
int ra_ui_layout_overflow_px(const ra_ui_t *ui) { return ui ? ui->layout_overflow_px : 0; }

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

int ra_ui_strip_follow(const ra_ui_t *ui)
{
    if(ui == NULL || ui->st.chapter == NULL || wrong_audio(ui)) return 0;
    return ui->strip_follow;
}

int ra_ui_bookmark_prompt(const ra_ui_t *ui)
{
    return ui ? ui->bm_prompt : -1;
}

const char *ra_ui_position_text(const ra_ui_t *ui)
{
    return (ui && ui->menu_label) ? lv_label_get_text(ui->menu_label) : "";
}

int ra_ui_chapter_button_count(const ra_ui_t *ui) { return ui ? ui->chapter_btn_count : 0; }
lv_obj_t *ra_ui_root(const ra_ui_t *ui) { return ui ? ui->root : NULL; }

