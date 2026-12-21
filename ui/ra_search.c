/*
 * ra_search.c — full-screen in-book search (see ra_search.h).
 */
#include "ra_search.h"
#include "ra_layout.h"
#include "ra_theme.h"
#include "ra_widgets.h"

#define PAL      (ra_theme())
#define HEX(c)   lv_color_hex(c)
#define FONT_UI  RA_W_FONT_UI
#define FONT_ROW RA_W_FONT_ROW

/* F13: every rect from the layout table (ui/ra_layout.h), read when the
 * panel is built: portrait 240 x 432 with a 7 x 4 keyboard, landscape
 * 432 x 240 with a 10 x 3 one. A rotation builds the panel again. */
#undef RA_SEARCH_W
#undef RA_SEARCH_H
#undef RA_SEARCH_KEY_W
#undef RA_SEARCH_KEY_H
#undef RA_SEARCH_KEY_COLS
#undef RA_SEARCH_KEY_ROWS
#undef RA_SEARCH_STATUS_H
#define RA_SEARCH_W          (ra_layout()->w)
#define RA_SEARCH_H          (ra_layout()->h)
#define RA_SEARCH_KEY_W      (ra_layout()->key_w)
#define RA_SEARCH_KEY_H      (ra_layout()->key_h)
#define RA_SEARCH_KEY_COLS   (ra_layout()->key_cols)
#define RA_SEARCH_KEY_ROWS   (ra_layout()->key_rows)
#define RA_SEARCH_STATUS_H   (ra_layout()->search_status_h)
#define BACK_W    44        /* the back arrow, 44 x 44 */
#define FIELD_X   (BACK_W)
#define FIELD_Y   6
#define FIELD_W   (RA_SEARCH_W - FIELD_X - 8)
#define FIELD_H   32
#define ROW_PAD   8
#define ROW_TEXT_W (RA_SEARCH_W - 32)
#define KEY_CAP_IN_X 2
#define KEY_CAP_IN_Y 3
#define EDGE_PX   16
#define EDGE_TRAVEL 60
#define KEY_COUNT 28       /* a..z, space, delete: laid out on the grid of the layout */
#define ROW_KEY   32      /* bytes of a line kept to find it again */
#define ROW_TEXT  160

/* Depth tones (docs/ux/depth-system.md 3.2): a key is a raised L2 body
 * with a 2 px ledge under it; pressed it sinks into the well. */
static uint32_t tone_key(void)  { return ra_theme_get() == RA_THEME_DARK ? 0x2A2723 : 0xFDFAF5; }
static uint32_t tone_well(void) { return ra_theme_get() == RA_THEME_DARK ? 0x181410 : 0xEFE3D6; }
static uint32_t tone_l1(void)   { return ra_theme_get() == RA_THEME_DARK ? 0x211C18 : 0xFFF7EF; }
static uint32_t tone_cap(void)     { return tone_key(); }
static uint32_t tone_cap_down(void) { return tone_well(); }
static uint32_t tone_field(void)   { return tone_well(); }
static uint32_t tone_tray(void)    { return tone_l1(); }
static uint32_t tone_header(void)  { return PAL->paper; }

static const char KEYS[KEY_COUNT + 1] = "abcdefghijklmnopqrstuvwxyz \b";

typedef struct {
    lv_obj_t *btn, *title, *text;
    int ch, line;
    int filled;              /* 0 not yet, 1 shown, -1 unavailable */
    char key[ROW_KEY];
} srow_t;

struct ra_search {
    ra_search_cbs_t cbs;
    lv_obj_t *root, *back, *field, *field_text, *field_icon, *status, *list, *kbd;
    lv_obj_t *keys[KEY_COUNT];
    char query[RA_SX_QUERY_MAX + 1];
    char ran[RA_SX_QUERY_MAX + 1];    /* the query the rows show */
    char status_text[48];
    int kbd_shown;
    int row_h;
    /* index */
    ra_sx_t sx;
    int has_index;
    uint8_t *work;
    uint32_t work_bytes;
    uint32_t hits[RA_SEARCH_MAX_ROWS];
    srow_t rows[RA_SEARCH_MAX_ROWS];
    int row_count;
    lv_timer_t *debounce, *fill;
    ra_w_tap_t tap;
    int bs_held;
    lv_point_t edge_p0;
    int edge_down;
    ra_search_stats_t stats;
};

static int slen(const char *s) { int n = 0; while(s && s[n]) n++; return n; }

/* ---- status + field ------------------------------------------------------- */

static void set_status(ra_search_t *s, const char *t)
{
    lv_strlcpy(s->status_text, t, sizeof(s->status_text));
    if(s->status) lv_label_set_text(s->status, s->status_text);
}

static void show_field(ra_search_t *s)
{
    if(s->query[0]) {
        char t[RA_SX_QUERY_MAX + 4];
        lv_snprintf(t, sizeof(t), "%s|", s->query);
        lv_label_set_text(s->field_text, t);
        lv_obj_set_style_text_color(s->field_text, HEX(PAL->ink), 0);
    }
    else {
        lv_label_set_text(s->field_text, "Search this book");
        lv_obj_set_style_text_color(s->field_text, HEX(PAL->ink_soft), 0);
    }
}

/* ---- results -------------------------------------------------------------- */

static void clear_rows(ra_search_t *s)
{
    for(int i = 0; i < s->row_count; i++) if(s->rows[i].btn) lv_obj_delete(s->rows[i].btn);
    lv_memzero(s->rows, sizeof(s->rows));
    s->row_count = 0;
    s->stats.rows = 0;
    lv_obj_scroll_to_y(s->list, 0, LV_ANIM_OFF);
}

static int list_h(const ra_search_t *s)
{
    return (s->kbd_shown ? RA_SEARCH_KBD_Y : RA_SEARCH_H) - RA_SEARCH_LIST_Y;
}

static void fill_kick(ra_search_t *s)
{
    if(s->fill) {
        lv_timer_reset(s->fill);
        lv_timer_resume(s->fill);
    }
}

static void row_event(lv_event_t *e);

static void build_rows(ra_search_t *s, int n)
{
    int lh_ui = lv_font_get_line_height(FONT_UI);
    int lh_row = lv_font_get_line_height(FONT_ROW);
    for(int i = 0; i < n; i++) {
        srow_t *r = &s->rows[i];
        ra_sx_locate(&s->sx, s->hits[i], &r->ch, &r->line);
        r->btn = ra_w_button(s->list, 0, i * s->row_h, RA_SEARCH_W, s->row_h);
        lv_obj_add_flag(r->btn, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        lv_obj_add_flag(r->btn, LV_OBJ_FLAG_EVENT_BUBBLE);
        /* Press: the row sinks into the well (depth 5), content follows. */
        lv_obj_set_style_bg_color(r->btn, HEX(tone_well()), RA_W_STATE_DOWN);
        lv_obj_set_style_bg_opa(r->btn, LV_OPA_COVER, RA_W_STATE_DOWN);
        lv_obj_set_style_bg_color(r->btn, HEX(tone_well()), RA_W_STATE_HELD);
        lv_obj_set_style_bg_opa(r->btn, LV_OPA_COVER, RA_W_STATE_HELD);
        ra_w_press_events(r->btn);   /* delayed look: a scroll from a row never flashes it */
        ra_w_follow_state(r->btn);
        ra_w_tap_track(r->btn, &s->tap);
        char t[64];
        const char *ct = s->cbs.chapter_title ? s->cbs.chapter_title(s->cbs.ctx, r->ch) : NULL;
        if(ct && ct[0]) lv_snprintf(t, sizeof(t), "Ch %d \xC2\xB7 %s", r->ch + 1, ct);
        else lv_snprintf(t, sizeof(t), "Ch %d", r->ch + 1);
        r->title = ra_w_label(r->btn, 16, ROW_PAD, ROW_TEXT_W, lh_ui, t, FONT_UI, PAL->accent,
                              LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
        r->text = ra_w_label(r->btn, 16, ROW_PAD + lh_ui + 2, ROW_TEXT_W, 2 * lh_row, "\xE2\x80\xA6", FONT_ROW,
                             PAL->ink_body, LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
        lv_obj_set_style_translate_y(r->title, 1, RA_W_STATE_DOWN);
        lv_obj_set_style_translate_y(r->text, 1, RA_W_STATE_DOWN);
        lv_obj_set_style_translate_y(r->title, 1, RA_W_STATE_HELD);
        lv_obj_set_style_translate_y(r->text, 1, RA_W_STATE_HELD);
        ra_w_rule(r->btn, 16, s->row_h - 1, RA_SEARCH_W - 16);
        lv_obj_add_event_cb(r->btn, row_event, LV_EVENT_CLICKED, s);
    }
    s->row_count = n;
    s->stats.rows = n;
}

static void run_query(ra_search_t *s)
{
    if(s->debounce) lv_timer_pause(s->debounce);
    lv_strlcpy(s->ran, s->query, sizeof(s->ran));
    clear_rows(s);
    if(!s->has_index) { set_status(s, "This book has no search index"); return; }
    /* Words of one letter match nothing (they would match half the book). */
    int longest = 0, run = 0;
    for(const char *p = s->query; ; p++) {
        if(*p && *p != ' ') run++;
        else { if(run > longest) longest = run; run = 0; }
        if(!*p) break;
    }
    if(longest < 2) { set_status(s, s->query[0] ? "Type 2 letters or more" : ""); return; }
    int total = ra_sx_query(&s->sx, s->query, s->work, s->work_bytes, s->hits, RA_SEARCH_MAX_ROWS, &s->stats.last);
    s->stats.queries++;
    s->stats.total = total;
    if(total < 0) { set_status(s, "Search index damaged"); return; }
    char t[48];
    if(total == 0) lv_snprintf(t, sizeof(t), "No matches");
    else if(total == 1) lv_snprintf(t, sizeof(t), "1 match");
    else if(total > RA_SEARCH_MAX_ROWS) lv_snprintf(t, sizeof(t), "%d matches \xC2\xB7 first %d", total, RA_SEARCH_MAX_ROWS);
    else lv_snprintf(t, sizeof(t), "%d matches", total);
    set_status(s, t);
    build_rows(s, total < RA_SEARCH_MAX_ROWS ? total : RA_SEARCH_MAX_ROWS);
    fill_kick(s);
}

/* The sentence around the first match: back up a few words so the match
 * sits early on the first line, "…" when the line was cut in front. */
static void row_snippet(const ra_search_t *s, const char *line, char *out, int cap)
{
    int m = ra_sx_find(line, s->ran);
    int start = 0;
    if(m > 28) {
        start = m - 22;
        while(start < m && line[start] != ' ') start++;
        if(start < m) start++;
        while(start < m && ((unsigned char)line[start] & 0xC0) == 0x80) start++;
    }
    char buf[ROW_TEXT + 4];
    int n = 0;
    if(start > 0) { buf[n++] = (char)0xE2; buf[n++] = (char)0x80; buf[n++] = (char)0xA6; }
    for(int i = start; line[i] && n < ROW_TEXT; i++) buf[n++] = line[i];
    buf[n] = 0;
    ra_w_fit_text(out, cap, buf, FONT_ROW, ROW_TEXT_W, 2);
}

static void fill_cb(lv_timer_t *t)
{
    ra_search_t *s = lv_timer_get_user_data(t);
    if(s->cbs.line_text == NULL || s->row_count == 0) { lv_timer_pause(t); return; }
    int32_t y = lv_obj_get_scroll_y(s->list);
    int first = (int)(y / s->row_h);
    int last = (int)((y + list_h(s)) / s->row_h);
    if(first < 0) first = 0;
    if(last >= s->row_count) last = s->row_count - 1;
    int asked = 0, pending = 0;
    for(int i = first; i <= last; i++) {
        srow_t *r = &s->rows[i];
        if(r->filled) continue;
        if(asked >= RA_SEARCH_FILL_PER_TICK) { pending = 1; break; }
        char line[512];
        asked++;
        int rc = s->cbs.line_text(s->cbs.ctx, r->ch, r->line, line, sizeof(line));
        if(rc == 1) { s->stats.fill_defers++; pending = 1; break; }
        if(rc != 0) {
            r->filled = -1;
            s->stats.fill_fail++;
            lv_label_set_text(r->text, "");
            continue;
        }
        char fit[ROW_TEXT * 2];
        row_snippet(s, line, fit, sizeof(fit));
        lv_label_set_text(r->text, fit);
        lv_strlcpy(r->key, line, sizeof(r->key));
        r->filled = 1;
        s->stats.fills++;
    }
    if(!pending) lv_timer_pause(t);     /* nothing in view left: no idle tick */
}

static void row_event(lv_event_t *e)
{
    ra_search_t *s = lv_event_get_user_data(e);
    lv_obj_t *b = lv_event_get_current_target(e);
    if(!ra_w_tap_ok(&s->tap)) return;
    for(int i = 0; i < s->row_count; i++) {
        if(s->rows[i].btn != b) continue;
        if(s->cbs.chose) s->cbs.chose(s->cbs.ctx, s->rows[i].ch, s->rows[i].line, s->rows[i].key);
        return;
    }
}

/* ---- keyboard ------------------------------------------------------------- */

static void layout_list(ra_search_t *s)
{
    lv_obj_set_height(s->list, list_h(s));
    if(s->kbd_shown) lv_obj_remove_flag(s->kbd, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s->kbd, LV_OBJ_FLAG_HIDDEN);
    fill_kick(s);
}

void ra_search_show_keyboard(ra_search_t *s, int on)
{
    if(s == NULL || s->kbd_shown == (on ? 1 : 0)) return;
    s->kbd_shown = on ? 1 : 0;
    layout_list(s);
}

void ra_search_key_press(ra_search_t *s, char c)
{
    if(s == NULL) return;
    int n = slen(s->query);
    s->stats.keys++;
    if(c == RA_SEARCH_KEY_BS) {
        if(n > 0) s->query[n - 1] = 0;
    }
    else if(c == ' ') {
        if(n > 0 && s->query[n - 1] != ' ' && n < RA_SX_QUERY_MAX) { s->query[n] = ' '; s->query[n + 1] = 0; }
    }
    else if(c >= 'a' && c <= 'z' && n < RA_SX_QUERY_MAX) {
        s->query[n] = c;
        s->query[n + 1] = 0;
    }
    show_field(s);
    if(s->debounce) {
        lv_timer_reset(s->debounce);
        lv_timer_resume(s->debounce);
    }
}

static void key_event(lv_event_t *e)
{
    ra_search_t *s = lv_event_get_user_data(e);
    lv_obj_t *b = lv_event_get_current_target(e);
    lv_event_code_t code = lv_event_get_code(e);
    int k = 0;
    while(k < KEY_COUNT && s->keys[k] != b) k++;
    if(k == KEY_COUNT) return;
    if(code == LV_EVENT_PRESSED) { s->bs_held = 0; return; }
    if(code == LV_EVENT_LONG_PRESSED) {
        if(KEYS[k] == RA_SEARCH_KEY_BS) {            /* hold delete: clear the query */
            s->bs_held = 1;
            s->query[0] = 0;
            show_field(s);
            run_query(s);
        }
        return;
    }
    if(code != LV_EVENT_CLICKED || s->bs_held) return;
    ra_search_key_press(s, KEYS[k]);
}

static void debounce_cb(lv_timer_t *t)
{
    ra_search_t *s = lv_timer_get_user_data(t);
    lv_timer_pause(t);
    if(lv_strcmp(s->query, s->ran) != 0) run_query(s);
}

static lv_obj_t *build_key(ra_search_t *s, int k)
{
    int col = k % RA_SEARCH_KEY_COLS, row = k / RA_SEARCH_KEY_COLS;
    int x = (RA_SEARCH_W - RA_SEARCH_KEY_COLS * RA_SEARCH_KEY_W) / 2 + col * RA_SEARCH_KEY_W, y = row * RA_SEARCH_KEY_H;
    lv_obj_t *b = ra_w_button(s->kbd, x, y, RA_SEARCH_KEY_W, RA_SEARCH_KEY_H);
    lv_obj_add_flag(b, LV_OBJ_FLAG_EVENT_BUBBLE);    /* the root sees a left-edge swipe that starts on a key */
    ra_w_follow_state(b);
    lv_obj_t *cap = ra_w_box(b, KEY_CAP_IN_X, KEY_CAP_IN_Y, RA_SEARCH_KEY_W - 2 * KEY_CAP_IN_X,
                             RA_SEARCH_KEY_H - 2 * KEY_CAP_IN_Y, tone_cap(), LV_OPA_COVER);
    lv_obj_set_style_radius(cap, 6, 0);
    lv_obj_set_style_border_color(cap, HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_width(cap, 2, 0);
    lv_obj_set_style_border_side(cap, LV_BORDER_SIDE_BOTTOM, 0);
    /* Pressed: the key loses its height (well, wall on top, no ledge). */
    lv_obj_set_style_bg_color(cap, HEX(tone_cap_down()), LV_STATE_PRESSED);
    lv_obj_set_style_border_side(cap, LV_BORDER_SIDE_TOP, LV_STATE_PRESSED);
    int cw = RA_SEARCH_KEY_W - 2 * KEY_CAP_IN_X, chh = RA_SEARCH_KEY_H - 2 * KEY_CAP_IN_Y;
    char c = KEYS[k];
    lv_obj_t *content;
    if(c == RA_SEARCH_KEY_BS) {
        content = ra_w_icon(cap, (cw - 20) / 2, (chh - 20) / 2 - 1, RA_ICON_BACKSPACE, 20, PAL->ink);
        ra_w_icon_states(content, PAL->ink, PAL->ink);
    }
    else if(c == ' ') {
        /* A small open bracket: the classic space mark. */
        content = ra_w_box(cap, (cw - 16) / 2, chh / 2 + 1, 16, 6, tone_key(), LV_OPA_TRANSP);
        lv_obj_set_style_border_color(content, HEX(PAL->ink), 0);
        lv_obj_set_style_border_width(content, 2, 0);
        lv_obj_set_style_border_side(content, LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_RIGHT | LV_BORDER_SIDE_BOTTOM, 0);
    }
    else {
        char t[2] = {c, 0};
        int lh = lv_font_get_line_height(FONT_ROW);
        content = ra_w_label(cap, 0, (chh - lh) / 2 - 1, cw, lh, t, FONT_ROW, PAL->ink,
                             LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    }
    lv_obj_set_style_translate_y(content, 1, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, key_event, LV_EVENT_CLICKED, s);
    lv_obj_add_event_cb(b, key_event, LV_EVENT_PRESSED, s);
    lv_obj_add_event_cb(b, key_event, LV_EVENT_LONG_PRESSED, s);
    return b;
}

/* ---- chrome ---------------------------------------------------------------- */

static void back_event(lv_event_t *e)
{
    ra_search_t *s = lv_event_get_user_data(e);
    if(ra_w_tap_ok(&s->tap) && s->cbs.close) s->cbs.close(s->cbs.ctx);
}

static void field_event(lv_event_t *e)
{
    ra_search_t *s = lv_event_get_user_data(e);
    ra_search_show_keyboard(s, 1);
}

static void list_event(lv_event_t *e)
{
    ra_search_t *s = lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    if(code == LV_EVENT_SCROLL_BEGIN) {
        /* Reading the results: give them the keyboard's room. */
        if(s->kbd_shown && lv_obj_get_scroll_y(s->list) != 0) ra_search_show_keyboard(s, 0);
        else if(s->kbd_shown && s->row_count * s->row_h > list_h(s)) ra_search_show_keyboard(s, 0);
    }
    else if(code == LV_EVENT_SCROLL) fill_kick(s);
}

/* Left-edge swipe right closes, like every other panel. Every child that
 * takes presses (header, list, rows, keyboard tray, keys) bubbles them here:
 * under Rev 4 this swipe is the only way out, wherever it starts. */
static void root_event(lv_event_t *e)
{
    ra_search_t *s = lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if(in == NULL) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    if(code == LV_EVENT_PRESSED) {
        s->edge_down = p.x < EDGE_PX;
        s->edge_p0 = p;
    }
    else if(code == LV_EVENT_RELEASED && s->edge_down) {
        s->edge_down = 0;
        int dx = p.x - s->edge_p0.x, dy = p.y - s->edge_p0.y;
        if(dy < 0) dy = -dy;
        if(dx >= EDGE_TRAVEL && dy < dx && s->cbs.close) s->cbs.close(s->cbs.ctx);
    }
}

ra_search_t *ra_search_open(lv_obj_t *parent, const ra_search_cbs_t *cbs)
{
    if(parent == NULL || cbs == NULL) return NULL;
    ra_search_t *s = lv_malloc_zeroed(sizeof(*s));
    if(s == NULL) return NULL;
    s->cbs = *cbs;
    s->kbd_shown = 1;
    int lh_ui = lv_font_get_line_height(FONT_UI);
    int lh_row = lv_font_get_line_height(FONT_ROW);
    s->row_h = ROW_PAD + lh_ui + 2 + 2 * lh_row + ROW_PAD;

    uint32_t len = 0;
    const void *idx = cbs->index_acquire ? cbs->index_acquire(cbs->ctx, &len) : NULL;
    if(idx && ra_sx_open(&s->sx, idx, len) == 0) {
        s->work_bytes = 2 * ra_sx_bitmap_bytes(&s->sx);
        s->work = lv_malloc(s->work_bytes ? s->work_bytes : 1);
        s->has_index = s->work != NULL;
        s->stats.index_bytes = len;
        s->stats.work_bytes = s->work_bytes;
    }
    else if(idx && cbs->index_release) {
        cbs->index_release(cbs->ctx);
    }

    s->root = ra_w_box(parent, 0, 0, RA_SEARCH_W, RA_SEARCH_H, PAL->paper, LV_OPA_COVER);
    lv_obj_add_flag(s->root, LV_OBJ_FLAG_CLICKABLE);              /* opaque to touch */
    lv_obj_remove_flag(s->root, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_remove_flag(s->root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_style_text_font(s->root, FONT_UI, 0);
    lv_obj_add_event_cb(s->root, root_event, LV_EVENT_PRESSED, s);
    lv_obj_add_event_cb(s->root, root_event, LV_EVENT_RELEASED, s);

    /* Header: back, then the field (a well: the place text sinks into). */
    lv_obj_t *bar = ra_w_box(s->root, 0, 0, RA_SEARCH_W, RA_SEARCH_HEADER_H, tone_header(), LV_OPA_COVER);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    /* F13: the compact header of every list, a back arrow then the field;
     * the left-edge swipe closes too, as on every panel. */
    s->back = ra_w_button(bar, 0, 0, BACK_W, RA_SEARCH_HEADER_H);
    {
        lv_obj_t *im = ra_w_icon(s->back, (BACK_W - 20) / 2, (RA_SEARCH_HEADER_H - 20) / 2, RA_ICON_BACK, 20, PAL->accent);
        ra_w_icon_states(im, PAL->accent, PAL->on_accent);
    }
    ra_w_pressable(s->back, PAL->accent_fill);
    lv_obj_add_flag(s->back, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(s->back, back_event, LV_EVENT_CLICKED, s);
    s->field = ra_w_button(bar, FIELD_X, FIELD_Y, FIELD_W, FIELD_H);
    lv_obj_set_style_bg_color(s->field, HEX(tone_field()), 0);
    lv_obj_set_style_bg_opa(s->field, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s->field, 8, 0);
    lv_obj_set_style_border_color(s->field, HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_width(s->field, 2, 0);
    lv_obj_set_style_border_side(s->field, LV_BORDER_SIDE_TOP, 0);    /* inner wall: it is sunk */
    lv_obj_add_flag(s->field, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(s->field, field_event, LV_EVENT_CLICKED, s);
    s->field_icon = ra_w_icon(s->field, 8, (FIELD_H - 16) / 2 - 1, RA_ICON_SEARCH, 16, PAL->ink_soft);
    s->field_text = ra_w_label(s->field, 30, (FIELD_H - lh_row) / 2 - 1, FIELD_W - 38, lh_row, "", FONT_ROW,
                               PAL->ink_soft, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ra_w_rule(bar, 0, RA_SEARCH_HEADER_H - 1, RA_SEARCH_W);

    s->status = ra_w_label(s->root, 16, RA_SEARCH_HEADER_H + (RA_SEARCH_STATUS_H - lh_ui) / 2, RA_SEARCH_W - 32, lh_ui,
                           "", FONT_UI, PAL->ink_soft, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);

    s->list = ra_w_box(s->root, 0, RA_SEARCH_LIST_Y, RA_SEARCH_W, RA_SEARCH_KBD_Y - RA_SEARCH_LIST_Y, PAL->paper,
                       LV_OPA_TRANSP);
    lv_obj_add_flag(s->list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s->list, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s->list, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_remove_flag(s->list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_remove_flag(s->list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    ra_w_no_overscroll(s->list);
    lv_obj_set_scroll_dir(s->list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s->list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s->list, list_event, LV_EVENT_SCROLL_BEGIN, s);
    lv_obj_add_event_cb(s->list, list_event, LV_EVENT_SCROLL, s);

    /* Keyboard: an L1 tray with a lit top line; keys raised on it. */
    s->kbd = ra_w_box(s->root, 0, RA_SEARCH_KBD_Y, RA_SEARCH_W, RA_SEARCH_KBD_H, tone_tray(), LV_OPA_COVER);
    lv_obj_add_flag(s->kbd, LV_OBJ_FLAG_CLICKABLE);                  /* gaps between keys do nothing */
    lv_obj_add_flag(s->kbd, LV_OBJ_FLAG_EVENT_BUBBLE);               /* ...but the edge swipe still closes */
    ra_w_rule(s->kbd, 0, 0, RA_SEARCH_W);
    for(int k = 0; k < KEY_COUNT; k++) s->keys[k] = build_key(s, k);

    s->debounce = lv_timer_create(debounce_cb, RA_SEARCH_DEBOUNCE_MS, s);
    if(s->debounce) lv_timer_pause(s->debounce);
    s->fill = lv_timer_create(fill_cb, RA_SEARCH_FILL_MS, s);
    if(s->fill) lv_timer_pause(s->fill);
    show_field(s);
    set_status(s, s->has_index ? "" : "This book has no search index");
    return s;
}

void ra_search_close(ra_search_t *s)
{
    if(s == NULL) return;
    if(s->debounce) lv_timer_delete(s->debounce);
    if(s->fill) lv_timer_delete(s->fill);
    if(s->root) lv_obj_delete(s->root);
    if(s->work) lv_free(s->work);
    if(s->has_index && s->cbs.index_release) s->cbs.index_release(s->cbs.ctx);
    lv_free(s);
}

lv_obj_t *ra_search_root(const ra_search_t *s) { return s ? s->root : NULL; }

void ra_search_flush(ra_search_t *s)
{
    if(s && lv_strcmp(s->query, s->ran) != 0) run_query(s);
}

const char *ra_search_query(const ra_search_t *s) { return s ? s->query : ""; }
const char *ra_search_status(const ra_search_t *s) { return s ? s->status_text : ""; }
int ra_search_keyboard_shown(const ra_search_t *s) { return s ? s->kbd_shown : 0; }

lv_obj_t *ra_search_key(const ra_search_t *s, char c)
{
    if(s == NULL) return NULL;
    for(int k = 0; k < KEY_COUNT; k++) if(KEYS[k] == c) return s->keys[k];
    return NULL;
}

lv_obj_t *ra_search_back(const ra_search_t *s) { return s ? s->back : NULL; }
lv_obj_t *ra_search_field(const ra_search_t *s) { return s ? s->field : NULL; }
lv_obj_t *ra_search_list(const ra_search_t *s) { return s ? s->list : NULL; }

lv_obj_t *ra_search_row(const ra_search_t *s, int i)
{
    return (s && i >= 0 && i < s->row_count) ? s->rows[i].btn : NULL;
}

int ra_search_row_at(const ra_search_t *s, int i, int *ch, int *line)
{
    if(s == NULL || i < 0 || i >= s->row_count) return -1;
    if(ch) *ch = s->rows[i].ch;
    if(line) *line = s->rows[i].line;
    return 0;
}

const char *ra_search_row_text(const ra_search_t *s, int i)
{
    if(s == NULL || i < 0 || i >= s->row_count || s->rows[i].filled != 1) return "";
    return lv_label_get_text(s->rows[i].text);
}

void ra_search_stats(const ra_search_t *s, ra_search_stats_t *out)
{
    if(s && out) *out = s->stats;
}
