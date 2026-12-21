/*
 * ra_library.c — shared LVGL Library (multi-book home) screen for ReadAlong.
 * Layout and states: docs/ux/polish-spec.md section 10, see ra_library.h.
 *
 * Real LVGL 9 widgets for the 240x432 panel. No SDL, no file I/O, no libc
 * printf/malloc: strings use lv_snprintf / lv_strlcpy, allocation uses
 * lv_malloc_zeroed / lv_free, and the widget tree is rebuilt in place (never
 * from a callback). Icons are A8 images (ui/icons), never font glyphs.
 */
#include "ra_library.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_icons.h"
#include "ra_widgets.h"

#define PAL               (ra_theme())
#define COL_PAPER         (PAL->paper)
#define COL_SURFACE       (PAL->surface)
#define COL_LINE          (PAL->line)
#define COL_INK           (PAL->ink)
#define COL_INK_SOFT      (PAL->ink_soft)
#define COL_INK_FAINT     (PAL->ink_faint)
#define COL_ACCENT        (PAL->accent)
#define COL_ACCENT_FILL   (PAL->accent_fill)
#define COL_ON_ACCENT     (PAL->on_accent)
#define COL_MARK_TINT     (PAL->mark_tint)
#define COL_MARK_INK      (PAL->mark_ink)
#define COL_MARK_BAR      (PAL->mark_bar)
#define COL_WARN          (PAL->warn)
#define COL_CREAM         (PAL->cream)
#define COL_CHECK_INK     (PAL->check_ink)
#define COL_TRACK         (PAL->track)
#define COL_TOAST_BG      (PAL->toast_bg)
#define COL_TOAST_INK     (PAL->toast_ink)
#define COL_HEX(c)        lv_color_hex(c)
#define FONT_UI           RA_W_FONT_UI
#define FONT_ROW          RA_W_FONT_ROW

/* Generated-cover palette (deterministic from book id; ~4.5:1 on cream). */
#define COVER_SLATE       0x4A5E73u
#define COVER_CLAY        0x7A4E3Au
#define COVER_MOSS        0x55633Fu
#define COVER_PLUM        0x6B4F63u
#define COVER_OCHRE       0x80622Au
#define COVER_TEAL        0x3F6B6Bu

/* ---- Layout (root coordinates) ------------------------------------------- */
#define RA_LIB_HEADER_H       44
#define RA_LIB_LIST_Y         44
#define RA_LIB_LIST_H         (RA_LIB_H - RA_LIB_LIST_Y)
#define RA_LIB_NOW_H          58
#define RA_LIB_ROW_H          88     /* 87 + a 1 px rule 16..240 */
#define RA_LIB_COVER_X        16
#define RA_LIB_COVER_Y        12
#define RA_LIB_COVER_W        44
#define RA_LIB_COVER_H        62
#define RA_LIB_TEXT_X         72
#define RA_LIB_TEXT_W         132    /* 72..204 */
#define RA_LIB_BAR_Y          80
#define RA_LIB_BAR_W          152    /* 72..224 */
#define RA_LIB_TOAST_X        16
#define RA_LIB_TOAST_Y        376
#define RA_LIB_TOAST_W        208
#define RA_LIB_TOAST_H        48
#define RA_LIB_NOTICE_MS      2000
#define RA_LIB_TAP_SLOP       10
#define RA_LIB_FINISHED_OPA   178
#define RA_LIB_BROKEN_OPA     110
#define RA_LIB_MARQUEE_PX_S   30     /* one-shot marquee speed */

/* ---- Internal types ------------------------------------------------------- */

typedef struct {
    ra_library_t *ui;
    int index;
    int long_fired;
    lv_point_t press;

    lv_obj_t *row;
    lv_obj_t *cover;
    lv_obj_t *cover_mono;
    lv_obj_t *cover_rule;
    lv_obj_t *cover_img;
    lv_obj_t *spine;
    lv_obj_t *badge;
    lv_obj_t *title;
    lv_obj_t *meta_icon;
    lv_obj_t *meta;
    lv_obj_t *third;
    lv_obj_t *track;
    lv_obj_t *fill;
    lv_obj_t *chev;
} ra_library_row_t;

struct ra_library {
    ra_library_cbs_t cbs;
    const ra_palette_t *pal;
    int fam;

    lv_obj_t *root;
    lv_obj_t *bar;
    lv_obj_t *title_label;
    lv_obj_t *gear_btn;
    lv_obj_t *list;
    lv_obj_t *now_row;
    lv_obj_t *now_title;
    lv_obj_t *now_sub;
    int now_index;
    int now_chapter, now_playing, now_progress, now_state;
    int rows_y;

    lv_obj_t *toast;
    lv_obj_t *toast_label;
    lv_obj_t *toast_icon;
    lv_timer_t *notice_timer;
    char notice[96];

    lv_obj_t *marquee;          /* title label running its one-shot marquee */
    lv_timer_t *marquee_timer;

    int empty;                  /* empty state built */
    int built_rows;
    int visible;

    ra_library_row_t rows[RA_LIB_MAX_BOOKS];
};

/* ---- Small helpers -------------------------------------------------------- */

static void library_status(ra_library_t *ui, const char *text)
{
    if(ui != NULL && ui->cbs.status != NULL) ui->cbs.status(ui->cbs.ctx, text);
}

/* Copy a UTF-8 string into dst for display with the book fonts (ui/fonts).
 * Codepoints the fonts draw are copied unchanged; typographic marks they lack
 * are mapped to an equivalent that exists (dashes -> "-", curly quotes ->
 * ASCII quotes, ellipsis -> "...", U+00B7 -> bullet). Anything else is copied
 * as is (LVGL draws its placeholder box; the packer warns about it).
 * Multi-byte sequences are never cut in half. */
static void copy_font_safe(char *dst, size_t cap, const char *src)
{
    if(dst == NULL || cap == 0) return;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    while(*p != 0) {
        int n = 1;
        uint32_t cp = p[0];
        if((p[0] & 0xE0) == 0xC0) { n = 2; cp = p[0] & 0x1Fu; }
        else if((p[0] & 0xF0) == 0xE0) { n = 3; cp = p[0] & 0x0Fu; }
        else if((p[0] & 0xF8) == 0xF0) { n = 4; cp = p[0] & 0x07u; }
        for(int k = 1; k < n; k++) {
            if(p[k] == 0) { n = k; break; }
            cp = (cp << 6) | (uint32_t)(p[k] & 0x3Fu);
        }
        const char *rep = NULL;
        if(cp >= 0x80 && !ra_font_covers(cp)) {
            if(cp == 0x00B7) rep = "\xE2\x80\xA2";
            else if(cp >= 0x2010 && cp <= 0x2015) rep = "-";
            else if(cp == 0x2018 || cp == 0x2019) rep = "'";
            else if(cp == 0x201C || cp == 0x201D) rep = "\"";
            else if(cp == 0x2026) rep = "...";
        }
        if(rep != NULL) {
            int rl = 0;
            while(rep[rl] != 0) rl++;
            if(o + (size_t)rl >= cap) break;
            for(int k = 0; k < rl; k++) dst[o++] = rep[k];
        }
        else {
            if(o + (size_t)n >= cap) break;
            for(int k = 0; k < n; k++) dst[o++] = (char)p[k];
        }
        p += n;
    }
    dst[o] = '\0';
}

static uint32_t fnv1a32(const char *s)
{
    uint32_t h = 2166136261u;
    if(s == NULL) s = "";
    while(*s != '\0') {
        h ^= (uint32_t)(uint8_t)(*s);
        h *= 16777619u;
        s++;
    }
    return h;
}

static uint32_t cover_color_for(const char *id)
{
    static const uint32_t palette[6] = {
        COVER_SLATE, COVER_CLAY, COVER_MOSS, COVER_PLUM, COVER_OCHRE, COVER_TEAL
    };
    return palette[fnv1a32(id) % 6u];
}

/* Darken each RGB channel by 20% (spine strip / pressed cover tone). */
static uint32_t darken20(uint32_t c)
{
    uint32_t r = ((c >> 16) & 0xFFu) * 4u / 5u;
    uint32_t g = ((c >> 8) & 0xFFu) * 4u / 5u;
    uint32_t b = (c & 0xFFu) * 4u / 5u;
    return (r << 16) | (g << 8) | b;
}

static int ascii_alnum(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

static char ascii_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int word_is_stop(const char *w, int len)
{
    static const char *const stops[] = { "the", "a", "an", "of", "in", "and" };
    for(unsigned k = 0; k < sizeof(stops) / sizeof(stops[0]); k++) {
        const char *s = stops[k];
        int sl = 0;
        while(s[sl] != '\0') sl++;
        if(sl != len) continue;
        int same = 1;
        for(int j = 0; j < len; j++) {
            char c = w[j];
            if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if(c != s[j]) {
                same = 0;
                break;
            }
        }
        if(same) return 1;
    }
    return 0;
}

/* First letters of the first two significant words, skipping
 * the/a/an/of/in/and. "Thinking in Systems" -> "TS",
 * "The Art of Doing Science and Engineering" -> "AD". Falls back to the first
 * letters of any word (when every word is a stop word) or to the book id. */
static void monogram_for(const char *title, const char *id, char *out, size_t cap)
{
    if(out == NULL || cap == 0) return;
    out[0] = '\0';
    if(cap < 2) return;

    int n = 0;
    if(title != NULL) {
        const char *p = title;
        while(*p != '\0' && n < 2) {
            while(*p != '\0' && !ascii_alnum(*p)) p++;
            if(*p == '\0') break;
            const char *start = p;
            while(*p != '\0' && ascii_alnum(*p)) p++;
            int len = (int)(p - start);
            if(word_is_stop(start, len)) continue;
            out[n++] = ascii_upper(start[0]);
        }
        if(n == 0) {
            p = title;
            while(*p != '\0' && n < 2) {
                while(*p != '\0' && !ascii_alnum(*p)) p++;
                if(*p == '\0') break;
                out[n++] = ascii_upper(*p);
                while(*p != '\0' && ascii_alnum(*p)) p++;
            }
        }
    }
    if(n == 0 && id != NULL) {
        const char *p = id;
        while(*p != '\0' && !ascii_alnum(*p)) p++;
        if(*p != '\0') out[n++] = ascii_upper(*p);
    }
    if(n == 0) out[n++] = '?';
    out[n] = '\0';
}

/* ---- Callback readers ------------------------------------------------------ */

static int read_count(ra_library_t *ui)
{
    int n = (ui->cbs.book_count != NULL) ? ui->cbs.book_count(ui->cbs.ctx) : 0;
    if(n < 0) n = 0;
    if(n > RA_LIB_MAX_BOOKS) n = RA_LIB_MAX_BOOKS;
    return n;
}

static const char *read_id(ra_library_t *ui, int i)
{
    const char *s = (ui->cbs.book_id != NULL) ? ui->cbs.book_id(ui->cbs.ctx, i) : NULL;
    return s ? s : "";
}

static const char *read_title(ra_library_t *ui, int i)
{
    const char *s = (ui->cbs.book_title != NULL) ? ui->cbs.book_title(ui->cbs.ctx, i) : NULL;
    return (s != NULL && s[0] != '\0') ? s : "Untitled book";
}

static const char *read_author(ra_library_t *ui, int i)
{
    const char *s = (ui->cbs.book_author != NULL) ? ui->cbs.book_author(ui->cbs.ctx, i) : NULL;
    return s ? s : "";
}

static const char *read_raw_meta(ra_library_t *ui, int i)
{
    return (ui->cbs.book_meta != NULL) ? ui->cbs.book_meta(ui->cbs.ctx, i) : NULL;
}

/* Real cover descriptor from the optional callback, or NULL to fall back to
 * the generated cover. Only plain RGB565 image descriptors are accepted so
 * malformed host data can never reach the draw pipeline. */
static const lv_image_dsc_t *read_cover(ra_library_t *ui, int i, int hero)
{
    if(ui->cbs.book_cover == NULL) return NULL;
    const lv_image_dsc_t *d = ui->cbs.book_cover(ui->cbs.ctx, i, hero);
    if(d == NULL || d->data == NULL) return NULL;
    if(d->header.magic != LV_IMAGE_HEADER_MAGIC) return NULL;
    if(d->header.cf != LV_COLOR_FORMAT_RGB565) return NULL;
    if(d->header.w == 0 || d->header.h == 0) return NULL;
    return d;
}

static int read_state(ra_library_t *ui, int i)
{
    int s = (ui->cbs.book_state != NULL) ? ui->cbs.book_state(ui->cbs.ctx, i)
                                         : RA_LIB_STATE_NEW;
    if(s < RA_LIB_STATE_NEW || s > RA_LIB_STATE_BROKEN) s = RA_LIB_STATE_NEW;
    return s;
}

/* Progress in permille, or -1 when unread / unknown. */
static int read_progress(ra_library_t *ui, int i)
{
    int p = (ui->cbs.book_progress != NULL) ? ui->cbs.book_progress(ui->cbs.ctx, i) : -1;
    if(p < 0) return -1;
    if(p > 1000) p = 1000;
    return p;
}


/* Meta line, its colour and an optional leading icon for a book state. */
static void compute_meta(int state, int progress, const char *raw,
                         char *out, size_t cap, uint32_t *color, int *icon)
{
    *color = COL_INK_SOFT;
    *icon = -1;
    if(state == RA_LIB_STATE_FINISHED) {
        lv_strlcpy(out, "Finished", cap);
        *icon = RA_ICON_CHECK;
        return;
    }
    if(state == RA_LIB_STATE_BROKEN) {
        lv_strlcpy(out, "Can't open", cap);
        *color = COL_WARN;
        return;
    }
    if(raw != NULL && raw[0] != '\0') {
        copy_font_safe(out, cap, raw);
        if(state == RA_LIB_STATE_AUDIO_MISSING) *color = COL_WARN;
        return;
    }
    switch(state) {
        case RA_LIB_STATE_NEW:
            lv_strlcpy(out, "New", cap);
            break;
        case RA_LIB_STATE_AUDIO_MISSING:
            lv_strlcpy(out, "Audio file missing", cap);
            *color = COL_WARN;
            break;
        case RA_LIB_STATE_READING:
            if(progress < 0) lv_strlcpy(out, "Reading", cap);
            else lv_snprintf(out, cap, "%d%%", (progress * 100 + 500) / 1000);
            break;
        default:
            lv_strlcpy(out, "", cap);
            break;
    }
}

static int read_playing(ra_library_t *ui, int *chapter)
{
    int ch = -1, playing = 0;
    if(ui->cbs.now_reading == NULL) return -1;
    int idx = ui->cbs.now_reading(ui->cbs.ctx, &ch, &playing);
    if(chapter) *chapter = ch;
    return idx >= 0 ? (playing ? 1 : 0) : -1;
}

static int narration_playing(ra_library_t *ui)
{
    return read_playing(ui, NULL) == 1;
}

/* ---- Marquee (one-shot, never while narration plays) ---------------------- */

static void marquee_stop(ra_library_t *ui)
{
    if(ui->marquee != NULL) {
        lv_label_set_long_mode(ui->marquee, LV_LABEL_LONG_MODE_DOTS);
        ui->marquee = NULL;
    }
    if(ui->marquee_timer) lv_timer_pause(ui->marquee_timer);
}

static void marquee_timer_cb(lv_timer_t *t)
{
    ra_library_t *ui = lv_timer_get_user_data(t);
    if(ui) marquee_stop(ui);
}

static void marquee_start(ra_library_t *ui, lv_obj_t *label)
{
    if(label == NULL || narration_playing(ui)) return;
    const char *txt = lv_label_get_text(label);
    int over = ra_w_text_w(txt, lv_obj_get_style_text_font(label, LV_PART_MAIN)) - (int)lv_obj_get_width(label);
    if(over <= 0) return;
    marquee_stop(ui);
    /* One pass there and back at RA_LIB_MARQUEE_PX_S, then dots again. */
    uint32_t ms = (uint32_t)over * 1000u / RA_LIB_MARQUEE_PX_S;
    lv_obj_set_style_anim_duration(label, ms, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_SCROLL);
    ui->marquee = label;
    if(ui->marquee_timer) {
        lv_timer_set_period(ui->marquee_timer, 2 * ms + 400);
        lv_timer_reset(ui->marquee_timer);
        lv_timer_resume(ui->marquee_timer);
    }
}

/* ---- Event callbacks ------------------------------------------------------- */

static void library_open_book(ra_library_t *ui, int i)
{
    if(ui == NULL) return;
    if(read_state(ui, i) == RA_LIB_STATE_BROKEN) {
        const char *raw = read_raw_meta(ui, i);
        library_status(ui, "open refused: broken book");
        ra_library_set_notice(ui, (raw != NULL && raw[0] != '\0') ? raw : "Can't open this book\nCopy it to the iPod again");
        return;
    }
    if(ui->cbs.open_book != NULL) {
        marquee_stop(ui);
        library_status(ui, "open book");
        ui->cbs.open_book(ui->cbs.ctx, i);
    }
}

static void row_event_cb(lv_event_t *e)
{
    ra_library_row_t *r = lv_event_get_user_data(e);
    if(r == NULL || r->ui == NULL) return;
    ra_library_t *ui = r->ui;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();

    if(code == LV_EVENT_PRESSED) {
        r->long_fired = 0;
        if(indev) lv_indev_get_point(indev, &r->press);
        return;
    }
    if(code == LV_EVENT_LONG_PRESSED) {
        r->long_fired = 1;
        library_status(ui, "long press book");
        marquee_start(ui, r->title);
        if(ui->cbs.long_press_book != NULL) ui->cbs.long_press_book(ui->cbs.ctx, r->index);
        return;
    }
    if(code == LV_EVENT_CLICKED) {
        if(r->long_fired) {
            r->long_fired = 0;
            return;
        }
        if(indev) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            int dx = p.x - r->press.x, dy = p.y - r->press.y;
            if(dx < 0) dx = -dx;
            if(dy < 0) dy = -dy;
            if(dx >= RA_LIB_TAP_SLOP || dy >= RA_LIB_TAP_SLOP) return;   /* a drag never opens */
        }
        library_open_book(ui, r->index);
    }
}

static void now_row_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(ui == NULL || ui->cbs.resume_reader == NULL) return;
    library_status(ui, "now reading: back to the reader");
    marquee_stop(ui);
    ui->cbs.resume_reader(ui->cbs.ctx);
}

static void gear_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(ui == NULL || ui->cbs.open_settings == NULL) return;
    library_status(ui, "settings");
    ui->cbs.open_settings(ui->cbs.ctx);
}

static void notice_timer_cb(lv_timer_t *t)
{
    ra_library_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    ui->notice[0] = '\0';
    if(ui->toast != NULL) lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(t);
}

/* ---- Body ------------------------------------------------------------------ */

static void clear_body(ra_library_t *ui)
{
    marquee_stop(ui);
    if(ui->list != NULL) lv_obj_clean(ui->list);
    lv_memset(ui->rows, 0, sizeof(ui->rows));
    ui->built_rows = 0;
    ui->now_row = ui->now_title = ui->now_sub = NULL;
    ui->now_index = -1;
    ui->empty = 0;
}

static void build_empty(ra_library_t *ui)
{
    /* An empty cover outline (the shape of a Library row's cover), a
     * heading, and where the books go, in words. */
    int lh = lv_font_get_line_height(FONT_UI);
    int hh = lv_font_get_line_height(ra_font_head);
    int y = 112 - RA_LIB_LIST_Y;
    lv_obj_t *cv = ra_w_box(ui->list, (RA_LIB_W - RA_LIB_COVER_W) / 2, y, RA_LIB_COVER_W, RA_LIB_COVER_H, COL_SURFACE,
                            LV_OPA_COVER);
    lv_obj_set_style_radius(cv, 2, 0);
    lv_obj_set_style_border_width(cv, 1, 0);
    lv_obj_set_style_border_color(cv, COL_HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_opa(cv, LV_OPA_COVER, 0);
    y += RA_LIB_COVER_H + 16;
    ra_w_label(ui->list, 0, y, RA_LIB_W, hh, "No books yet", ra_font_head, COL_INK, LV_LABEL_LONG_MODE_CLIP,
               LV_TEXT_ALIGN_CENTER);
    y += hh + 8;
    ra_w_label(ui->list, 24, y, RA_LIB_W - 48, 5 * lh, "Connect the iPod to your computer and copy each book folder into ReadAlong/books on the iPod.",
               FONT_UI, COL_INK_SOFT, LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_CENTER);
    ui->empty = 1;
}

static void build_now_row(ra_library_t *ui)
{
    lv_obj_t *row = ra_w_button(ui->list, 0, 0, RA_LIB_W, RA_LIB_NOW_H);
    lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_style_bg_color(row, COL_HEX(COL_MARK_TINT), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    ra_w_pressable(row, COL_ACCENT_FILL);
    lv_obj_add_event_cb(row, now_row_cb, LV_EVENT_CLICKED, ui);
    ra_w_box(row, 0, 0, 4, RA_LIB_NOW_H, COL_MARK_BAR, LV_OPA_COVER);
    lv_obj_t *ic = ra_w_icon(row, 16, 19, RA_ICON_NOW_READING, 20, COL_ACCENT);
    ra_w_icon_states(ic, COL_ACCENT, COL_ON_ACCENT);
    ui->now_title = ra_w_label(row, 44, 9, 160, 20, "", FONT_ROW, COL_MARK_INK, LV_LABEL_LONG_MODE_DOTS,
                               LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->now_title, COL_MARK_INK, COL_ON_ACCENT);
    ui->now_sub = ra_w_label(row, 44, 31, 160, 18, "", FONT_UI, COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS,
                             LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(ui->now_sub, COL_INK_SOFT, COL_ON_ACCENT);
    lv_obj_t *ch = ra_w_icon(row, 216, 21, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
    ra_w_icon_states(ch, COL_INK_SOFT, COL_ON_ACCENT);
    ui->now_row = row;
}

static void create_row(ra_library_t *ui, int i)
{
    ra_library_row_t *r = &ui->rows[i];
    lv_memset(r, 0, sizeof(*r));
    r->ui = ui;
    r->index = i;

    lv_obj_t *row = ra_w_button(ui->list, 0, ui->rows_y + i * RA_LIB_ROW_H, RA_LIB_W, RA_LIB_ROW_H);
    /* A vertical drag that starts on a row scrolls the list (LVGL's scroll
     * limit, 10 px, cancels the click). */
    lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    ra_w_pressable(row, COL_ACCENT_FILL);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_CLICKED, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_LONG_PRESSED, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_PRESSED, r);
    r->row = row;

    /* Cover 44 x 62 at (16, 12): generated art (palette fill, 3 px darker
     * spine, cream monogram and rule) unless a real cover is given. */
    r->cover = ra_w_box(row, RA_LIB_COVER_X, RA_LIB_COVER_Y, RA_LIB_COVER_W, RA_LIB_COVER_H, COL_ACCENT,
                        LV_OPA_COVER);
    lv_obj_set_style_radius(r->cover, 2, 0);
    lv_obj_set_style_clip_corner(r->cover, 1, 0);
    r->cover_mono = ra_w_label(r->cover, 0, 16, RA_LIB_COVER_W, 26, "", ra_font_head, COL_CREAM,
                               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    r->cover_rule = ra_w_box(r->cover, 14, 44, 16, 2, COL_CREAM, LV_OPA_60);
    r->spine = ra_w_box(r->cover, 0, 0, 3, RA_LIB_COVER_H, COL_ACCENT, LV_OPA_COVER);   /* 3 px darker spine */
    if(ra_theme_get() == RA_THEME_DARK) {      /* 1 px line edge; an outline never shifts children */
        lv_obj_set_style_outline_width(r->cover, 1, 0);
        lv_obj_set_style_outline_color(r->cover, COL_HEX(COL_LINE), 0);
        lv_obj_set_style_outline_opa(r->cover, LV_OPA_COVER, 0);
    }

    r->title = ra_w_label(row, RA_LIB_TEXT_X, 8, RA_LIB_TEXT_W, 20, "", FONT_ROW, COL_INK,
                          LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(r->title, COL_INK, COL_ON_ACCENT);
    r->meta_icon = ra_w_icon(row, RA_LIB_TEXT_X, 31, RA_ICON_CHECK, 16, COL_INK_SOFT);
    ra_w_icon_states(r->meta_icon, COL_INK_SOFT, COL_ON_ACCENT);
    lv_obj_add_flag(r->meta_icon, LV_OBJ_FLAG_HIDDEN);
    r->meta = ra_w_label(row, RA_LIB_TEXT_X, 30, RA_LIB_TEXT_W, 18, "", FONT_UI, COL_INK_SOFT,
                         LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(r->meta, COL_INK_SOFT, COL_ON_ACCENT);
    r->third = ra_w_label(row, RA_LIB_TEXT_X, 50, RA_LIB_TEXT_W, 18, "", FONT_UI, COL_INK_SOFT,
                          LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(r->third, COL_INK_SOFT, COL_ON_ACCENT);
    r->track = ra_w_box(row, RA_LIB_TEXT_X, RA_LIB_BAR_Y, RA_LIB_BAR_W, 2, COL_TRACK, LV_OPA_COVER);
    r->fill = ra_w_box(r->track, 0, 0, 0, 2, COL_ACCENT, LV_OPA_COVER);
    /* Pressed row (accent_fill): the track darkens and the fill turns
     * on_accent, so the progress still reads while the finger is down. */
    lv_obj_set_style_bg_color(r->track, COL_HEX(PAL->accent_down), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(r->fill, COL_HEX(COL_ON_ACCENT), LV_STATE_PRESSED);
    r->chev = ra_w_icon(row, 216, 36, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
    ra_w_icon_states(r->chev, COL_INK_SOFT, COL_ON_ACCENT);
    ra_w_rule(row, 16, RA_LIB_ROW_H - 1, RA_LIB_W - 16);
}

static void ensure_rows(ra_library_t *ui, int n)
{
    while(ui->built_rows < n) {
        create_row(ui, ui->built_rows);
        ui->built_rows++;
    }
    while(ui->built_rows > n) {
        int k = ui->built_rows - 1;
        if(ui->rows[k].row != NULL) lv_obj_delete(ui->rows[k].row);
        lv_memset(&ui->rows[k], 0, sizeof(ui->rows[k]));
        ui->built_rows--;
    }
}

static void update_row(ra_library_t *ui, int i)
{
    ra_library_row_t *r = &ui->rows[i];
    if(r->row == NULL) return;
    /* The book in the Now reading row is not listed again below it: one
     * row per book, the rows after it move up one slot. */
    int now = ui->now_row != NULL ? ui->now_index : -1;
    int hide = (i == now);
    if(hide != lv_obj_has_flag(r->row, LV_OBJ_FLAG_HIDDEN)) {
        if(hide) lv_obj_add_flag(r->row, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(r->row, LV_OBJ_FLAG_HIDDEN);
    }
    int slot = (now >= 0 && i > now) ? i - 1 : i;
    if(lv_obj_get_y(r->row) != ui->rows_y + slot * RA_LIB_ROW_H) lv_obj_set_y(r->row, ui->rows_y + slot * RA_LIB_ROW_H);

    int state = read_state(ui, i);
    int prog = read_progress(ui, i);
    const char *id = read_id(ui, i);
    int broken = (state == RA_LIB_STATE_BROKEN);
    char title[128], author[64], meta[64];
    copy_font_safe(title, sizeof(title), read_title(ui, i));
    copy_font_safe(author, sizeof(author), read_author(ui, i));

    uint32_t c = cover_color_for(id);
    const lv_image_dsc_t *cover_dsc = read_cover(ui, i, 0);
    if(cover_dsc != NULL) {
        lv_obj_set_style_bg_opa(r->cover, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(r->cover_mono, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(r->cover_rule, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(r->spine, LV_OBJ_FLAG_HIDDEN);
        if(r->cover_img == NULL) {
            r->cover_img = lv_image_create(r->cover);
            lv_obj_remove_style_all(r->cover_img);
            lv_obj_remove_flag(r->cover_img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(r->cover_img, RA_LIB_COVER_W, RA_LIB_COVER_H);
            lv_image_set_inner_align(r->cover_img, LV_IMAGE_ALIGN_CENTER);
        }
        if(lv_image_get_src(r->cover_img) != (const void *)cover_dsc) lv_image_set_src(r->cover_img, cover_dsc);
        lv_obj_remove_flag(r->cover_img, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        char mono[4];
        monogram_for(read_title(ui, i), id, mono, sizeof(mono));
        lv_obj_set_style_bg_color(r->cover, COL_HEX(c), 0);
        lv_obj_set_style_bg_opa(r->cover, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r->spine, COL_HEX(darken20(c)), 0);
        lv_obj_remove_flag(r->spine, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(r->cover_mono, mono);
        lv_obj_remove_flag(r->cover_mono, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(r->cover_rule, LV_OBJ_FLAG_HIDDEN);
        if(r->cover_img) lv_obj_add_flag(r->cover_img, LV_OBJ_FLAG_HIDDEN);    }
    lv_opa_t opa = state == RA_LIB_STATE_FINISHED ? RA_LIB_FINISHED_OPA : broken ? RA_LIB_BROKEN_OPA : LV_OPA_COVER;
    lv_obj_set_style_opa(r->cover, opa, 0);
    /* Finished: a cream disc with a check in the cover's corner. */
    if(state == RA_LIB_STATE_FINISHED && r->badge == NULL) {
        r->badge = ra_w_box(r->row, RA_LIB_COVER_X + RA_LIB_COVER_W - 14, RA_LIB_COVER_Y + RA_LIB_COVER_H - 14,
                            18, 18, COL_CREAM, LV_OPA_COVER);
        lv_obj_set_style_radius(r->badge, LV_RADIUS_CIRCLE, 0);
        ra_w_icon(r->badge, 1, 1, RA_ICON_CHECK, 16, cover_dsc ? COL_CHECK_INK : c);
    }
    else if(state != RA_LIB_STATE_FINISHED && r->badge != NULL) {
        lv_obj_delete(r->badge);
        r->badge = NULL;
    }

    if(ui->marquee != r->title) lv_label_set_text(r->title, title);
    ra_w_text_states(r->title, broken ? COL_INK_SOFT : COL_INK, COL_ON_ACCENT);

    uint32_t meta_col;
    int meta_icon;
    compute_meta(state, prog, read_raw_meta(ui, i), meta, sizeof(meta), &meta_col, &meta_icon);
    lv_label_set_text(r->meta, meta);
    ra_w_text_states(r->meta, meta_col, COL_ON_ACCENT);
    if(meta_icon >= 0) lv_obj_remove_flag(r->meta_icon, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(r->meta_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(r->meta, RA_LIB_TEXT_X + (meta_icon >= 0 ? 20 : 0));

    /* Third line: the resume snippet in curly quotes on the last-read book
     * (F9), the author otherwise. */
    int last = ui->cbs.book_last_read ? ui->cbs.book_last_read(ui->cbs.ctx) : -1;
    const char *snip = (i == last && ui->cbs.book_snippet) ? ui->cbs.book_snippet(ui->cbs.ctx, i) : NULL;
    if(snip && snip[0]) {
        char q[96], s[80];
        copy_font_safe(s, sizeof(s), snip);
        lv_snprintf(q, sizeof(q), "\xE2\x80\x9C%s\xE2\x80\x9D", s);
        lv_label_set_text(r->third, q);
    }
    else {
        lv_label_set_text(r->third, author);
    }

    /* Progress line: 2 px track with the accent fill to the fraction. */
    int show = (state == RA_LIB_STATE_READING || state == RA_LIB_STATE_AUDIO_MISSING ||
                state == RA_LIB_STATE_FINISHED) && prog >= 0;
    if(state == RA_LIB_STATE_FINISHED) prog = 1000;
    if(show) {
        lv_obj_remove_flag(r->track, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(r->fill, RA_LIB_BAR_W * prog / 1000);
    }
    else {
        lv_obj_add_flag(r->track, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ---- Public API ------------------------------------------------------------ */

static void build_chrome(ra_library_t *ui)
{
    ui->bar = ra_w_top_bar(ui->root);
    int lh = lv_font_get_line_height(ra_font_head);
    ui->title_label = ra_w_label(ui->bar, 16, (RA_LIB_HEADER_H - lh) / 2, 160, lh, "Library", ra_font_head,
                                 COL_INK, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ui->gear_btn = NULL;
    if(ui->cbs.open_settings != NULL) {
        ui->gear_btn = ra_w_icon_button(ui->bar, 196, 0, 44, RA_LIB_HEADER_H, RA_ICON_SETTINGS, 20, COL_ACCENT, NULL);
        lv_obj_add_event_cb(ui->gear_btn, gear_cb, LV_EVENT_CLICKED, ui);
    }

    ui->list = ra_w_box(ui->root, 0, RA_LIB_LIST_Y, RA_LIB_W, RA_LIB_LIST_H, COL_PAPER, LV_OPA_COVER);
    lv_obj_add_flag(ui->list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(ui->list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_remove_flag(ui->list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(ui->list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ui->list, LV_SCROLLBAR_MODE_OFF);

    ui->toast = ra_w_box(ui->root, RA_LIB_TOAST_X, RA_LIB_TOAST_Y, RA_LIB_TOAST_W, RA_LIB_TOAST_H, COL_TOAST_BG,
                         LV_OPA_COVER);
    lv_obj_set_style_radius(ui->toast, 8, 0);
    /* Same weight in both themes: a raised panel with a line_strong border,
     * a warning icon and up to two lines (what happened, what to do). */
    lv_obj_set_style_border_width(ui->toast, 1, 0);
    lv_obj_set_style_border_color(ui->toast, COL_HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_opa(ui->toast, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(ui->toast, 0, 0);
    ui->toast_icon = ra_w_icon(ui->toast, 8, (RA_LIB_TOAST_H - 2 - 20) / 2, RA_ICON_WARNING, 20, COL_WARN);
    int th = lv_font_get_line_height(FONT_UI);
    ui->toast_label = ra_w_label(ui->toast, 34, (RA_LIB_TOAST_H - 2 - 2 * th) / 2, RA_LIB_TOAST_W - 2 - 40, 2 * th, "",
                                 FONT_UI, COL_TOAST_INK, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
}

ra_library_t *ra_library_create(lv_obj_t *parent, const ra_library_cbs_t *cbs)
{
    if(parent == NULL) parent = lv_screen_active();
    if(parent == NULL || cbs == NULL) return NULL;
    ra_library_t *ui = lv_malloc_zeroed(sizeof(*ui));
    if(ui == NULL) return NULL;
    ui->cbs = *cbs;
    ui->pal = ra_theme();
    ui->fam = ra_font_family_get();
    ui->visible = 1;
    ui->now_index = -1;

    ui->root = ra_w_box(parent, 0, 0, RA_LIB_W, RA_LIB_H, COL_PAPER, LV_OPA_COVER);
    lv_obj_set_style_text_font(ui->root, FONT_UI, 0);
    build_chrome(ui);

    ui->notice_timer = lv_timer_create(notice_timer_cb, RA_LIB_NOTICE_MS, ui);
    if(ui->notice_timer != NULL) lv_timer_pause(ui->notice_timer);
    ui->marquee_timer = lv_timer_create(marquee_timer_cb, 1000, ui);
    if(ui->marquee_timer != NULL) lv_timer_pause(ui->marquee_timer);

    ra_library_refresh(ui);
    return ui;
}

void ra_library_destroy(ra_library_t *ui)
{
    if(ui == NULL) return;
    if(ui->notice_timer != NULL) lv_timer_delete(ui->notice_timer);
    if(ui->marquee_timer != NULL) lv_timer_delete(ui->marquee_timer);
    ui->notice_timer = ui->marquee_timer = NULL;
    if(ui->root != NULL) lv_obj_delete(ui->root);
    ui->root = NULL;
    lv_free(ui);
}

/* The static palette walk cannot distinguish a generated slate cover
 * from a Light accent. Restore the per-book artwork after recoloring. */
static void restyle_cover(ra_library_row_t *r, int dark)
{
    uint32_t color = cover_color_for(read_id(r->ui, r->index));
    int image = r->cover_img && !lv_obj_has_flag(r->cover_img, LV_OBJ_FLAG_HIDDEN);
    if(!image) {
        lv_obj_set_style_bg_color(r->cover, COL_HEX(color), 0);
        lv_obj_set_style_bg_color(r->spine, COL_HEX(darken20(color)), 0);
    }
    lv_obj_set_style_outline_width(r->cover, dark, 0);
    lv_obj_set_style_outline_color(r->cover, COL_HEX(COL_LINE), 0);
    lv_obj_set_style_outline_opa(r->cover, LV_OPA_COVER, 0);
    if(r->badge) {
        lv_obj_t *check = lv_obj_get_child(r->badge, 0);
        if(check) lv_obj_set_style_image_recolor(check, COL_HEX(image ? COL_CHECK_INK : color), 0);
    }
}

int ra_library_apply_theme(ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL || ui->pal == ra_theme()) return 0;
    marquee_stop(ui);
    lv_display_t *display = lv_obj_get_display(ui->root);
    lv_display_enable_invalidation(display, false);
    ra_theme_recolor_tree(ui->root, ui->pal, ra_theme());
    ui->pal = ra_theme();
    int dark = ra_theme_get() == RA_THEME_DARK;
    lv_obj_set_style_bg_color(ui->toast, COL_HEX(COL_TOAST_BG), 0);
    lv_obj_set_style_text_color(ui->toast_label, COL_HEX(COL_TOAST_INK), 0);
    lv_obj_set_style_image_recolor(ui->toast_icon, COL_HEX(COL_WARN), 0);
    lv_obj_set_style_border_width(ui->toast, 1, 0);
    lv_obj_set_style_border_color(ui->toast, COL_HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_opa(ui->toast, LV_OPA_COVER, 0);
    for(int i = 0; i < ui->built_rows; i++) {
        restyle_cover(&ui->rows[i], dark);
        if(i % 3 == 2) ra_w_yield();
    }
    lv_display_enable_invalidation(display, true);
    lv_obj_t *scr = lv_obj_get_parent(ui->root);
    if(scr && !lv_obj_get_parent(scr)) lv_obj_set_style_bg_color(scr, COL_HEX(COL_PAPER), 0);
    lv_obj_invalidate(ui->root);
    return 1;
}

int ra_library_apply_fonts(ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL || ui->fam == ra_font_family_get()) return 0;
    marquee_stop(ui);
    lv_display_t *display = lv_obj_get_display(ui->root);
    lv_display_enable_invalidation(display, false);
    ui->fam = ra_font_family_get();
    int lh = lv_font_get_line_height(ra_font_head);
    lv_obj_set_style_text_font(ui->title_label, ra_font_head, 0);
    lv_obj_set_height(ui->title_label, lh);
    lv_obj_set_y(ui->title_label, (RA_LIB_HEADER_H - lh) / 2);
    for(int i = 0; i < ui->built_rows; i++) {
        lv_obj_set_style_text_font(ui->rows[i].cover_mono, ra_font_head, 0);
        if(i % 3 == 2) {
            ra_w_yield();
            lv_obj_update_layout(ui->root);
            ra_w_yield();
        }
    }
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(ui->root);
    return 1;
}

static void set_now_status(ra_library_t *ui, int chapter, int playing)
{
    char s[48];
    lv_snprintf(s, sizeof(s), "Ch %d \xC2\xB7 %s", chapter + 1, playing ? "Playing" : "Paused");
    lv_label_set_text(ui->now_sub, s);
    ui->now_chapter = chapter;
    ui->now_playing = playing;
    if(playing && ui->marquee) marquee_stop(ui);
}

static int now_book(ra_library_t *ui, int n, int *chapter, int *playing)
{
    int idx = ui->cbs.now_reading ? ui->cbs.now_reading(ui->cbs.ctx, chapter, playing) : -1;
    return idx >= 0 && idx < n ? idx : -1;
}

static void refresh_body(ra_library_t *ui)
{
    int n = read_count(ui);
    if(n <= 0) {
        if(!ui->empty) {
            clear_body(ui);
            build_empty(ui);
        }
        return;
    }
    if(ui->empty) clear_body(ui);

    /* Now reading row: only while a book is loaded mid-book. */
    int chapter = -1, playing = 0;
    int idx = now_book(ui, n, &chapter, &playing);
    if(idx >= 0 && ui->now_row == NULL) build_now_row(ui);
    if(idx < 0 && ui->now_row != NULL) {
        lv_obj_delete(ui->now_row);
        ui->now_row = ui->now_title = ui->now_sub = NULL;
    }
    ui->now_index = idx;
    ui->rows_y = idx >= 0 ? RA_LIB_NOW_H : 0;
    if(idx >= 0) {
        char t[128];
        copy_font_safe(t, sizeof(t), read_title(ui, idx));
        lv_label_set_text(ui->now_title, t);
        set_now_status(ui, chapter, playing);
        ui->now_progress = read_progress(ui, idx);
        ui->now_state = read_state(ui, idx);
    }

    ensure_rows(ui, n);
    for(int i = 0; i < n; i++) {
        update_row(ui, i);
        if(i % 3 == 2) {
            ra_w_yield();
            lv_obj_update_layout(ui->root);
            ra_w_yield();
        }
    }
}

void ra_library_refresh(ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL) return;
    lv_display_t *display = lv_obj_get_display(ui->root);
    lv_display_enable_invalidation(display, false);
    ra_library_apply_theme(ui);
    ra_library_apply_fonts(ui);
    refresh_body(ui);
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(ui->root);
}

int ra_library_update_playback(ra_library_t *ui)
{
    if(!ui || !ui->visible) return 0;
    int chapter = -1, playing = 0;
    int idx = now_book(ui, ui->built_rows, &chapter, &playing);
    if(idx != ui->now_index) {
        /* At EOF the list moves up by one row. Don't move a different
         * book under the finger during a press on Now reading. */
        if(ui->now_row && lv_obj_has_state(ui->now_row, LV_STATE_PRESSED)) return 0;
        ra_library_refresh(ui);
        return 1;
    }
    if(idx < 0) return 0;
    int changed = 0;
    if(chapter != ui->now_chapter || playing != ui->now_playing) {
        set_now_status(ui, chapter, playing);
        changed = 1;
    }
    int progress = read_progress(ui, idx), state = read_state(ui, idx);
    if(state != ui->now_state) {
        ui->now_state = state;
        ui->now_progress = progress;
        update_row(ui, idx);
        changed = 1;
    }
    else if(progress != ui->now_progress && state == RA_LIB_STATE_READING) {
        /* On autosave the cover, title, badge and styles are unchanged.
         * Reapplying them can stall the 2x decoder for a whole row layout. */
        ra_library_row_t *r = &ui->rows[idx];
        char meta[64];
        uint32_t color;
        int icon;
        compute_meta(state, progress, read_raw_meta(ui, idx), meta, sizeof(meta), &color, &icon);
        if(lv_strcmp(lv_label_get_text(r->meta), meta) != 0) {
            lv_label_set_text(r->meta, meta);
            changed = 1;
        }
        int width = RA_LIB_BAR_W * progress / 1000;
        if(width != RA_LIB_BAR_W * ui->now_progress / 1000) {
            lv_obj_set_width(r->fill, width);
            changed = 1;
        }
        ui->now_progress = progress;
    }
    return changed;
}

void ra_library_show(ra_library_t *ui, int visible)
{
    if(ui == NULL || ui->root == NULL) return;
    if(visible) {
        int was_hidden = !ui->visible;
        lv_obj_remove_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
        ui->visible = 1;
        if(was_hidden && ui->list != NULL) lv_obj_scroll_to_y(ui->list, 0, LV_ANIM_OFF);
        /* No marquee on entry: titles end in dots and stay still (rule 1;
         * a moving title also made the goldens differ by timing). A
         * long-press on a row still runs the one-shot marquee on request. */
        if(was_hidden) ra_library_refresh(ui);
    }
    else {
        marquee_stop(ui);
        lv_obj_add_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
        ui->visible = 0;
        if(ui->toast != NULL) lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
        ui->notice[0] = '\0';
        if(ui->notice_timer != NULL) lv_timer_pause(ui->notice_timer);
    }
}

void ra_library_set_notice(ra_library_t *ui, const char *msg)
{
    if(ui == NULL || ui->toast == NULL || ui->toast_label == NULL) return;
    if(msg == NULL || msg[0] == '\0') {
        ui->notice[0] = '\0';
        lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
        if(ui->notice_timer != NULL) lv_timer_pause(ui->notice_timer);
        return;
    }
    copy_font_safe(ui->notice, sizeof(ui->notice), msg);
    lv_label_set_text(ui->toast_label, ui->notice);
    lv_obj_remove_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(ui->toast, -1);
    if(ui->notice_timer != NULL) {
        lv_timer_reset(ui->notice_timer);
        lv_timer_resume(ui->notice_timer);
    }
}

lv_obj_t *ra_library_root(const ra_library_t *ui) { return ui ? ui->root : NULL; }

lv_obj_t *ra_library_row(const ra_library_t *ui, int i)
{
    if(ui == NULL || i < 0 || i >= ui->built_rows) return NULL;
    return ui->rows[i].row;
}

lv_obj_t *ra_library_now_row(const ra_library_t *ui) { return ui ? ui->now_row : NULL; }
int ra_library_row_count(const ra_library_t *ui) { return ui ? ui->built_rows : 0; }
lv_obj_t *ra_library_settings_button(const ra_library_t *ui) { return ui ? ui->gear_btn : NULL; }
int ra_library_marquee_running(const ra_library_t *ui) { return ui && ui->marquee ? 1 : 0; }
const char *ra_library_notice_text(const ra_library_t *ui) { return ui ? ui->notice : ""; }

static int over_rect(int x1, int y1, int x2, int y2, int bx1, int by1, int bx2, int by2)
{
    int over = 0;
    if(x1 < bx1 && bx1 - x1 > over) over = bx1 - x1;
    if(y1 < by1 && by1 - y1 > over) over = by1 - y1;
    if(x2 > bx2 && x2 - bx2 > over) over = x2 - bx2;
    if(y2 > by2 && y2 - by2 > over) over = y2 - by2;
    return over;
}

int ra_library_overflow_px(const ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL) return 0;
    lv_obj_update_layout(ui->root);
    int worst = 0;
    uint32_t nb = lv_obj_get_child_count(ui->bar);
    for(uint32_t c = 0; c < nb; c++) {
        lv_area_t a;
        lv_obj_get_coords(lv_obj_get_child(ui->bar, (int32_t)c), &a);
        int over = over_rect(a.x1, a.y1, a.x2, a.y2, 0, 0, RA_LIB_W - 1, RA_LIB_HEADER_H - 1);
        if(over > worst) worst = over;
    }
    for(int i = 0; i < ui->built_rows; i++) {
        lv_obj_t *row = ui->rows[i].row;
        uint32_t cnt = lv_obj_get_child_count(row);
        for(uint32_t c = 0; c < cnt; c++) {
            lv_obj_t *ch = lv_obj_get_child(row, (int32_t)c);
            int x = lv_obj_get_x(ch), y = lv_obj_get_y(ch);
            int over = over_rect(x, y, x + lv_obj_get_width(ch) - 1, y + lv_obj_get_height(ch) - 1, 0, 0,
                                 RA_LIB_W - 1, RA_LIB_ROW_H - 1);
            if(over > worst) worst = over;
        }
    }
    if(ui->empty) {
        uint32_t cnt = lv_obj_get_child_count(ui->list);
        for(uint32_t c = 0; c < cnt; c++) {
            lv_area_t a;
            lv_obj_get_coords(lv_obj_get_child(ui->list, (int32_t)c), &a);
            int over = over_rect(a.x1, a.y1, a.x2, a.y2, 0, 0, RA_LIB_W - 1, RA_LIB_H - 1);
            if(over > worst) worst = over;
        }
    }
    return worst;
}

static int count_objects(const lv_obj_t *obj)
{
    if(obj == NULL) return 0;
    int c = 1;
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) c += count_objects(lv_obj_get_child(obj, (int32_t)i));
    return c;
}

int ra_library_object_count(const ra_library_t *ui)
{
    return ui ? count_objects(ui->root) : 0;
}
