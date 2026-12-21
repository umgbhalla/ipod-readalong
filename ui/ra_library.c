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
#include "ra_layout.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_icons.h"
#include "ra_widgets.h"
#include "ra_transition.h"
#include "ra_scroll.h"
#include "ra_depth.h"
#include "ra_comp.h"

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

/* ---- Layout (root coordinates) -------------------------------------------
 * F13: the width and height come from the layout table (ui/ra_layout.h),
 * 240 x 432 or 432 x 240; every width below follows them. A rotation builds
 * the screen again (ra_library_set_layout). */
#undef RA_LIB_W
#undef RA_LIB_H
#define RA_LIB_W              (ra_layout()->w)
#define RA_LIB_H              (ra_layout()->h)
#define RA_LIB_HEADER_H       44
#define RA_LIB_LIST_Y         52     /* 8 px below the bar: the gear is never next to a row (rule 2) */
#define RA_LIB_LIST_H         (RA_LIB_H - RA_LIB_LIST_Y)
/* One row, two zones: beside the cover (72..208, the chevron at 216..232
 * centred on the cover) the title on up to two lines and the meta line;
 * under the cover, full width 16..224 (nothing beside them), the author and
 * the resume snippet, then the progress line. Cut text ends in "…". */
#define RA_LIB_ROW_H          126    /* 125 + a 1 px rule 16..240 */
/* Cards side by side when the screen is wide (landscape: two 216 px
 * columns, each card the portrait card's design at that width). */
#define RA_LIB_COLS           (RA_LIB_W >= 400 ? 2 : 1)
#define RA_LIB_COL_W          (RA_LIB_W / RA_LIB_COLS)
#define RA_LIB_TITLE_Y        8
#define RA_LIB_TITLE_LINES    2      /* titles wrap to two lines, then "…" */
#define RA_LIB_LINE_H         18     /* author, meta and snippet lines (Inter 14) */
#define RA_LIB_WIDE_X         16     /* author and snippet: 16..224 under the cover */
#define RA_LIB_WIDE_W         (RA_LIB_COL_W - 32)
#define RA_LIB_AUTHOR_Y       79     /* 5 px under the cover (r+12..74) */
#define RA_LIB_SNIPPET_Y      96
#define RA_LIB_COVER_X        16
#define RA_LIB_COVER_Y        12
#define RA_LIB_COVER_W        44
#define RA_LIB_COVER_H        62
#define RA_LIB_TEXT_X         72
#define RA_LIB_TEXT_W         (RA_LIB_COL_W - 104)    /* 72..208 */
#define RA_LIB_BAR_Y          115    /* 115..117: inside the current card (r+4..r+121) */
#define RA_UI_TARGET_GAP_LIB  8      /* rule 2 gap (RA_UI_TARGET_GAP) */
#define RA_LIB_BAR_X          16
#define RA_LIB_BAR_W          (RA_LIB_COL_W - 32)     /* 16..224 */
#define RA_LIB_TOAST_X        16
#define RA_LIB_TOAST_Y        (RA_LIB_H - 56)
#define RA_LIB_TOAST_W        (RA_LIB_W - 32)
#define RA_LIB_TOAST_H        48
#define RA_LIB_NOTICE_MS      2000
#define RA_LIB_TAP_SLOP       10
#define RA_LIB_HOLD_MS        600    /* RA_UI_LONG_PRESS_MS: one hold time on every screen */
#define RA_LIB_FINISHED_OPA   178
#define RA_LIB_BROKEN_OPA     110
#define RA_LIB_MARQUEE_PX_S   30     /* one-shot marquee speed */
#define RA_LIB_HOME_MAX_MS    1000   /* RA_UI_SWIPE_MAX_MS: an edge drag must start moving by then */

/* ---- Internal types ------------------------------------------------------- */

typedef struct {
    ra_library_t *ui;
    int index;
    int long_fired;
    int moved;                  /* the finger went RA_LIB_TAP_SLOP or more from the press */
    int down;                   /* a real press is in progress (not a synthetic click) */
    uint32_t press_t;
    lv_point_t press;
    char title_full[128];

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
    lv_obj_t *author;
    lv_obj_t *third;            /* resume snippet (books with a saved position) */
    lv_obj_t *nbar;             /* Now reading: 4 px mark_bar at the left edge */
    int lines;                  /* title lines laid out (1 or 2) */
    lv_obj_t *track;
    lv_obj_t *fill;
    lv_obj_t *chev;
} ra_library_row_t;

/* F11c: one press tracked from the left edge. */
typedef struct {
    int down;                   /* a press is in progress */
    int edge;                   /* it started at x < RA_LIB_EDGE_PX and Home is offered */
    int home;                   /* it moved right first: a swipe to Home */
    int tr;                     /* 0 undecided, 1 the slide is dragged, 2 instant rules */
    lv_point_t p0;
    uint32_t t0;
    /* The last reads (travel, tick), so a release without the overlay
     * (Instant, refused, a lead drop) has the same fling rule as the slide. */
    int16_t sx[8];
    uint32_t st[8];
    uint32_t sn;
} ra_library_edge_t;

struct ra_library {
    ra_library_cbs_t cbs;
    lv_obj_t *count_label;      /* header: "2 books" */
    lv_point_t pull0;           /* a pull down from the header */
    uint32_t pull_t0;
    ra_library_edge_t edge;
    ra_list_t scroll;
    uint32_t home_requests;
    int tr_arg;                 /* F11b: the book a played open switches to */
    const ra_palette_t *pal;
    int fam;

    lv_obj_t *root;
    lv_obj_t *bar;
    lv_obj_t *title_label;
    lv_obj_t *gear_btn;
    lv_obj_t *back_btn;         /* F13 compact header: back to Home */
    ra_w_tap_t gear_tap;        /* section 13: a hold or a drift on the gear is no tap */
    lv_obj_t *list;
    lv_obj_t *now_row;          /* the Now reading book's own row (top slot) */
    int now_index;
    int covered;                /* under the full-screen Settings panel */
    int now_chapter, now_playing;
    int rows_y;

    lv_obj_t *toast;
    lv_obj_t *toast_label;
    lv_obj_t *toast_icon;
    lv_timer_t *notice_timer;
    char notice[96];

    lv_obj_t *marquee;          /* title label running its one-shot marquee */
    char marquee_full[128];     /* its whole title (the label shows a fitted one) */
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

/* Inside a word: a letter or digit, an apostrophe (ASCII ' or U+2018/U+2019,
 * so "Keeper's" stays one word), or any other non-ASCII byte (accented
 * letters) except the rest of the General Punctuation block (dashes,
 * ellipsis), which separates words. */
static int word_byte_len(const char *p)
{
    unsigned char c = (unsigned char)p[0];
    if(ascii_alnum((char)c) || c == '\'') return 1;
    if(c < 0x80) return 0;
    if(c == 0xE2 && (unsigned char)p[1] == 0x80) {
        unsigned char c2 = (unsigned char)p[2];
        return (c2 == 0x98 || c2 == 0x99) ? 3 : 0;
    }
    int n = 1;
    while(n < 4 && ((unsigned char)p[n] & 0xC0u) == 0x80u) n++;
    return n;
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
void ra_library_monogram(const char *title, const char *id, char *out, size_t cap)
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
            int wl;
            while(*p != '\0' && (wl = word_byte_len(p)) > 0) p += wl;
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
                int wl;
                while(*p != '\0' && (wl = word_byte_len(p)) > 0) p += wl;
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
static void compute_meta(int state, int progress, const char *raw, int voice,
                         char *out, size_t cap, uint32_t *color, int *icon)
{
    *color = COL_INK_SOFT;
    *icon = -1;
    if(voice && state != RA_LIB_STATE_FINISHED && state != RA_LIB_STATE_BROKEN) {
        /* Voice badge: the book has no recording, the iPod voice reads it. */
        *icon = RA_ICON_VOICE;
        if(raw != NULL && raw[0] != '\0') copy_font_safe(out, cap, raw);
        else if(state == RA_LIB_STATE_READING && progress >= 0)
            lv_snprintf(out, cap, "iPod voice \xC2\xB7 %d%%", (progress * 100 + 500) / 1000);
        else lv_strlcpy(out, "iPod voice", cap);
        return;
    }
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
        /* Back to the still, fitted title (two lines, then "…"). */
        char fit[160];
        lv_label_set_long_mode(ui->marquee, LV_LABEL_LONG_MODE_WRAP);
        ra_w_fit_text(fit, (int)sizeof(fit), ui->marquee_full, FONT_ROW, RA_LIB_TEXT_W, RA_LIB_TITLE_LINES);
        lv_label_set_text(ui->marquee, fit);
        ui->marquee = NULL;
    }
    if(ui->marquee_timer) lv_timer_pause(ui->marquee_timer);
}

static void marquee_timer_cb(lv_timer_t *t)
{
    ra_library_t *ui = lv_timer_get_user_data(t);
    if(ui) marquee_stop(ui);
}

static void marquee_start(ra_library_t *ui, lv_obj_t *label, const char *full)
{
    if(label == NULL || full == NULL || narration_playing(ui)) return;
    const char *txt = full;
    lv_point_t sz;
    lv_text_get_size(&sz, txt, lv_obj_get_style_text_font(label, LV_PART_MAIN), 0, 0, lv_obj_get_width(label),
                     LV_TEXT_FLAG_NONE);
    int over = (int)sz.y - (int)lv_obj_get_height(label);   /* more lines than the label shows */
    if(over <= 0) return;
    marquee_stop(ui);
    lv_strlcpy(ui->marquee_full, full, sizeof(ui->marquee_full));
    lv_label_set_text(label, full);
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

/* F11b: the reader slides in from the right over the Library (the reverse
 * of the left-edge swipe back), through ra_trans_play: the open runs between
 * the two snapshots and only the pixels settle. A failed open leaves the
 * Library showing: nothing animates. Instant or a low lead: at once. */
static int lib_sw_open(void *ctx)
{
    ra_library_t *ui = ctx;
    ui->cbs.open_book(ui->cbs.ctx, ui->tr_arg);
    return lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
}

static int lib_sw_resume(void *ctx)
{
    ra_library_t *ui = ctx;
    ui->cbs.resume_reader(ui->cbs.ctx);
    return lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
}

static int lib_sw_settings(void *ctx)
{
    ra_library_t *ui = ctx;
    ui->cbs.open_settings(ui->cbs.ctx);
    return 1;
}

static void library_play(ra_library_t *ui, ra_trans_switch_fn sw)
{
    if(lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) {
        sw(ui);
        return;
    }
    ra_trans_play(RA_TR_LIBRARY, RA_TR_PLAY_PUSH, lv_obj_get_screen(ui->root), sw, ui);
}

static void library_open_book(ra_library_t *ui, int i)
{
    if(ui == NULL) return;
    if(read_state(ui, i) == RA_LIB_STATE_BROKEN) {
        const char *raw = read_raw_meta(ui, i);
        library_status(ui, "open refused: broken book");
        ra_library_set_notice(ui, (raw != NULL && raw[0] != '\0') ? raw : RA_LIB_BROKEN_NOTICE);
        return;
    }
    if(ui->cbs.open_book != NULL) {
        marquee_stop(ui);
        library_status(ui, "open book");
        ui->tr_arg = i;
        library_play(ui, lib_sw_open);
    }
}

/* ---- F11c: the left-edge swipe out to Home --------------------------------
 * Like the stock Settings swipe back, continued at the top level: a press
 * at x < RA_LIB_EDGE_PX that first moves RA_LIB_TAP_SLOP to the right
 * (more across than down) slides the Library off with the finger over the
 * Home picture, with the F11 depth (shadow on Home, 1/3 parallax, dim that
 * fades as Home is uncovered). The release decides (1/3 or a fling): the
 * owner's go_home queues RetailOS's own Home action and narration carries
 * on in the background service; otherwise the Library springs back. Rows,
 * the list and the bar all feed this one tracker. */
static int home_offered(const ra_library_t *ui)
{
    if(ui->cbs.go_home == NULL || !ui->visible || ui->covered) return 0;
    if(lv_obj_has_flag(ui->root, LV_OBJ_FLAG_HIDDEN)) return 0;
    lv_display_t *d = lv_obj_get_display(ui->root);
    /* Both layouts (F13): in landscape the slide uncovers the wallpaper
     * (the Home picture is portrait, ra_trans). */
    return d != NULL;
}

static int lib_go_home(void *ctx)
{
    ra_library_t *ui = ctx;
    ui->home_requests++;
    int ok = ui->cbs.go_home(ui->cbs.ctx);
    library_status(ui, ok ? "home: requested" : "home: request refused");
    return ok;
}

uint32_t ra_library_home_requests(const ra_library_t *ui)
{
    return ui ? ui->home_requests : 0;
}

/* Returns 1 when the press belongs to the Home swipe (the caller then
 * leaves it alone). */
static void edge_sample(ra_library_edge_t *g, int dx)
{
    unsigned k = g->sn % 8;
    g->sx[k] = (int16_t)dx;
    g->st[k] = lv_tick_get();
    g->sn++;
}

/* Forward speed (px/s) over the last RA_TR_VEL_WINDOW_MS, as the slide
 * measures it; 0 when the finger has been still that long. */
static int edge_speed(const ra_library_edge_t *g)
{
    if(g->sn < 2) return 0;
    unsigned newest = (g->sn - 1) % 8, count = g->sn < 8 ? g->sn : 8;
    uint32_t tn = g->st[newest];
    int old = -1;
    for(unsigned i = 1; i < count; i++) {
        unsigned k = (g->sn - 1 - i) % 8;
        if(tn - g->st[k] > RA_TR_VEL_WINDOW_MS) break;
        old = (int)k;
    }
    if(old < 0) return 0;
    uint32_t dt = tn - g->st[old];
    if(dt == 0) return 0;
    return (int)((g->sx[newest] - g->sx[old]) * 1000 / (int)dt);
}

static int edge_event(ra_library_t *ui, lv_event_code_t code)
{
    ra_library_edge_t *g = &ui->edge;
    lv_indev_t *indev = lv_indev_active();
    if(indev == NULL) return 0;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if(code == LV_EVENT_PRESSED) {
        lv_memzero(g, sizeof(*g));
        g->down = 1;
        g->p0 = p;
        g->t0 = lv_tick_get();
        g->edge = p.x < RA_LIB_EDGE_PX && home_offered(ui);
        return 0;
    }
    if(!g->down || !g->edge) return 0;
    int dx = p.x - g->p0.x, dy = p.y - g->p0.y;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if(code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) edge_sample(g, dx);
    if(code == LV_EVENT_PRESSING) {
        if(g->tr == 1) {
            if(ra_trans_dragging()) ra_trans_drag(dx);
            if(!ra_trans_dragging()) g->tr = 2;     /* snapped (low lead): instant rules */
            return 1;
        }
        if(g->tr) return g->home;
        if(ax < RA_LIB_TAP_SLOP && ay < RA_LIB_TAP_SLOP) return 0;
        g->tr = 2;                                   /* decided now, once */
        if(dx <= 0 || ax <= ay || lv_tick_elaps(g->t0) > RA_LIB_HOME_MAX_MS) {
            g->edge = 0;                             /* a scroll or a drift: not ours */
            return 0;
        }
        g->home = 1;
        lv_obj_t *act = lv_indev_get_active_obj();
        if(act) lv_obj_remove_state(act, LV_STATE_PRESSED);   /* the snapshot shows no press tint */
        marquee_stop(ui);
        if(!ra_trans_enabled()) return 1;            /* Instant: the release decides */
        if(!ra_trans_begin_home(lv_obj_get_screen(ui->root))) {
            library_status(ui, "home slide refused: instant rules");
            return 1;
        }
        g->tr = 1;
        ra_trans_drag(dx);
        return 1;
    }
    if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        g->down = 0;
        if(!g->home) return 0;
        if(g->tr == 1 && ra_trans_dragging()) {
            if(code == LV_EVENT_PRESS_LOST) {
                ra_trans_abort();
                return 1;
            }
            ra_trans_drag(dx);
            if(ra_trans_release_home(lib_go_home, ui) <= 0) library_status(ui, "home slide: back");
            return 1;
        }
        /* No overlay (Instant, refused, snapped): the same 1/3-or-fling rule. */
        if(code == LV_EVENT_RELEASED && ax > ay && ra_trans_commits(RA_TR_HOME, dx, edge_speed(g))) lib_go_home(ui);
        return 1;
    }
    return 0;
}

static void edge_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(!ui) return;
    lv_indev_t *in = lv_indev_active();
    if(in && lv_event_get_current_target(e) == ui->list) {
        lv_point_t p;
        lv_indev_get_point(in, &p);
        if(ra_list_input(&ui->scroll, lv_event_get_code(e), p)) return;
    }
    edge_event(ui, lv_event_get_code(e));
}

static void row_event_cb(lv_event_t *e)
{
    ra_library_row_t *r = lv_event_get_user_data(e);
    if(r == NULL || r->ui == NULL) return;
    ra_library_t *ui = r->ui;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if(code != LV_EVENT_CLICKED && indev) {
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        if(ra_list_input(&ui->scroll, code, p)) {
            r->moved = 1;
            return;
        }
    }
    if(code != LV_EVENT_CLICKED && edge_event(ui, code)) {
        r->moved = 1;                            /* never a tap or a hold */
        return;
    }
    if(code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) return;

    if(code == LV_EVENT_PRESSED) {
        r->long_fired = 0;
        r->moved = 0;
        r->down = 1;
        r->press_t = lv_tick_get();
        if(indev) lv_indev_get_point(indev, &r->press);
        return;
    }
    if(code == LV_EVENT_PRESSING) {
        /* Travel is the furthest the finger got, not where it let go: a
         * drift that goes out and comes back is still a drift (section 13). */
        if(indev && !r->moved) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            int dx = p.x - r->press.x, dy = p.y - r->press.y;
            if(dx < 0) dx = -dx;
            if(dy < 0) dy = -dy;
            if(dx >= RA_LIB_TAP_SLOP || dy >= RA_LIB_TAP_SLOP) r->moved = 1;
        }
        /* A hold starts at RA_LIB_HOLD_MS, as everywhere else; before that
         * a still press is a tap. */
        if(!r->moved && !r->long_fired && lv_tick_elaps(r->press_t) >= RA_LIB_HOLD_MS) {
            r->long_fired = 1;
            library_status(ui, "long press book");
            marquee_start(ui, r->title, r->title_full);
            if(ui->cbs.long_press_book != NULL) ui->cbs.long_press_book(ui->cbs.ctx, r->index);
        }
        return;
    }
    if(code == LV_EVENT_CLICKED) {
        int down = r->down && indev != NULL;    /* a synthetic click has no indev */
        r->down = 0;
        if(r->long_fired || (down && lv_tick_elaps(r->press_t) >= RA_LIB_HOLD_MS)) {
            r->long_fired = 0;
            return;
        }
        if(down && r->moved) return;             /* a drag never opens */
        if(indev && down) {
            lv_point_t p;
            lv_indev_get_point(indev, &p);
            int dx = p.x - r->press.x, dy = p.y - r->press.y;
            if(dx < 0) dx = -dx;
            if(dy < 0) dy = -dy;
            if(dx >= RA_LIB_TAP_SLOP || dy >= RA_LIB_TAP_SLOP) return;
        }
        if(ui->now_row != NULL && r->row == ui->now_row && ui->cbs.resume_reader != NULL) {
            /* The Now reading row returns to the reader without reloading. */
            library_status(ui, "now reading: back to the reader");
            marquee_stop(ui);
            library_play(ui, lib_sw_resume);
            return;
        }
        library_open_book(ui, r->index);
    }
}

/* The header's back arrow: Home, the same request as the edge swipe. */
static void back_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(ui == NULL || !home_offered(ui)) return;
    library_status(ui, "home: back arrow");
    lib_go_home(ui);
}

static void gear_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(ui == NULL || ui->cbs.open_settings == NULL) return;
    library_status(ui, "settings");
    /* F11b: the Library slides down over Settings (the reader's gear). */
    ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_BACK, lv_obj_get_screen(ui->root), lib_sw_settings, ui);
}

/* Rev 4: a pull down from the header (it has no targets) opens Settings,
 * as the pull from the reader's top edge does: >= 40 px down, mostly
 * vertical, within 1 s. */
static void pull_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    lv_indev_t *indev = lv_indev_active();
    if(ui == NULL || indev == NULL || ui->cbs.open_settings == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if(lv_event_get_code(e) == LV_EVENT_PRESSED) {
        ui->pull0 = p;
        ui->pull_t0 = lv_tick_get();
        return;
    }
    int dx = p.x - ui->pull0.x, dy = p.y - ui->pull0.y;
    if(dx < 0) dx = -dx;
    if(dy < 40 || dx >= dy || lv_tick_elaps(ui->pull_t0) > 1000) return;
    library_status(ui, "pull down: settings");
    ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_BACK, lv_obj_get_screen(ui->root), lib_sw_settings, ui);
}

/* While the toast shows, the list ends 8 px above it, so a tap on the toast
 * never reaches a row underneath (the toast itself is not a target). */
static void toast_room(ra_library_t *ui, int on)
{
    if(ui->list == NULL) return;
    int h = on ? RA_LIB_TOAST_Y - RA_UI_TARGET_GAP_LIB - RA_LIB_LIST_Y : RA_LIB_LIST_H;
    if(lv_obj_get_height(ui->list) != h || lv_obj_get_style_height(ui->list, LV_PART_MAIN) != h)
        lv_obj_set_height(ui->list, h);
}

static void notice_timer_cb(lv_timer_t *t)
{
    ra_library_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    ui->notice[0] = '\0';
    if(ui->toast != NULL) lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
    toast_room(ui, 0);
    lv_timer_pause(t);
}

/* ---- Body ------------------------------------------------------------------ */

static void clear_body(ra_library_t *ui)
{
    marquee_stop(ui);
    ra_list_stop(&ui->scroll);
    if(ui->list != NULL) lv_obj_clean(ui->list);
    lv_memset(ui->rows, 0, sizeof(ui->rows));
    ui->built_rows = 0;
    ui->now_row = NULL;
    ui->now_index = -1;
    ui->empty = 0;
}

/* Book illustration for the empty state: a slate cover with a darker
 * spine, two title lines and a page edge, so it reads as a book (an empty
 * outline read as a missing image). Same objects in both themes. */
static void build_book_art(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *pages = ra_w_box(parent, x + 4, y + 3, RA_LIB_COVER_W, RA_LIB_COVER_H, PAL->paper, LV_OPA_COVER);
    lv_obj_set_style_radius(pages, 2, 0);
    lv_obj_set_style_border_width(pages, 1, 0);
    lv_obj_set_style_border_color(pages, COL_HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_opa(pages, LV_OPA_COVER, 0);
    lv_obj_t *cv = ra_w_box(parent, x, y, RA_LIB_COVER_W, RA_LIB_COVER_H, COL_ACCENT_FILL, LV_OPA_COVER);
    lv_obj_set_style_radius(cv, 2, 0);
    /* accent_fill is 2.14:1 on dark paper, so never a graphic on paper by
     * itself (section 3): a 1 px line_strong edge (3.57 / 3.65), drawn over
     * the spine, carries the cover's shape in both themes. */
    lv_obj_set_style_border_width(cv, 1, 0);
    lv_obj_set_style_border_color(cv, COL_HEX(PAL->line_strong), 0);
    lv_obj_set_style_border_opa(cv, LV_OPA_COVER, 0);
    lv_obj_set_style_border_post(cv, 1, 0);
    /* The spine keeps the cover's rounded corners without clip_corner (a
     * clipped layer dropped the edge's top and bottom rows). */
    lv_obj_t *sp = ra_w_box(cv, 0, 0, 5, RA_LIB_COVER_H, PAL->accent_down, LV_OPA_COVER);
    lv_obj_set_style_radius(sp, 2, 0);
    ra_w_box(cv, 13, 16, 22, 3, COL_ON_ACCENT, LV_OPA_COVER);
    ra_w_box(cv, 13, 23, 14, 3, COL_ON_ACCENT, LV_OPA_COVER);
}

static void build_empty(ra_library_t *ui)
{
    /* A book, a heading, and where the books go, in words. */
    int lh = lv_font_get_line_height(FONT_UI);
    int hh = lv_font_get_line_height(RA_W_FONT_TITLE);
    int y = 112 - RA_LIB_LIST_Y;
    build_book_art(ui->list, (RA_LIB_W - RA_LIB_COVER_W) / 2 - 2, y);
    y += RA_LIB_COVER_H + 3 + 16;
    ra_w_label(ui->list, 0, y, RA_LIB_W, hh, "No books yet", RA_W_FONT_TITLE, COL_INK, LV_LABEL_LONG_MODE_CLIP,
               LV_TEXT_ALIGN_CENTER);
    y += hh + 8;
    ra_w_label(ui->list, 24, y, RA_LIB_W - 48, 5 * lh, "Connect the iPod to your computer and copy each book folder into ReadAlong/books on the iPod.",
               FONT_UI, COL_INK_SOFT, LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_CENTER);
    ui->empty = 1;
}

/* One design for every row (the Now reading row is the same row, moved to
 * the top and marked): cover, title on up to two lines, author, meta line,
 * resume snippet when the book has one, progress line, chevron. */
static void card_cb(lv_event_t *e);

static void create_row(ra_library_t *ui, int i)
{
    ra_library_row_t *r = &ui->rows[i];
    lv_memset(r, 0, sizeof(*r));
    r->ui = ui;
    r->index = i;

    lv_obj_t *row = ra_w_button(ui->list, (i % RA_LIB_COLS) * RA_LIB_COL_W, ui->rows_y + i / RA_LIB_COLS * RA_LIB_ROW_H,
                                RA_LIB_COL_W, RA_LIB_ROW_H);
    lv_obj_set_style_bg_color(row, COL_HEX(COL_MARK_TINT), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    ra_w_press_events(row);           /* the card sinks to E1 (card_cb), no flood */
    ra_w_follow_state(row);
    lv_obj_add_event_cb(row, card_cb, LV_EVENT_DRAW_MAIN_BEGIN, r);
    lv_obj_add_event_cb(row, card_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, r);
    lv_obj_add_event_cb(row, card_cb, (lv_event_code_t)ra_comp_shape_event(), r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_CLICKED, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_PRESSING, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_PRESSED, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_RELEASED, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_PRESS_LOST, r);
    r->row = row;
    /* The current card's ribbon: 3 px mark_bar 10..13, 2 px in from the
     * card's left edge (x 8) and 3 px clear of the cover (x 16), 12 px from
     * the card's top and bottom. */
    r->nbar = ra_w_box(row, 10, 16, 3, RA_LIB_ROW_H - 33, COL_MARK_BAR, LV_OPA_COVER);
    lv_obj_set_style_radius(r->nbar, 1, 0);
    lv_obj_add_flag(r->nbar, LV_OBJ_FLAG_HIDDEN);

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

    int rh = lv_font_get_line_height(FONT_ROW);
    /* Text is fitted before it is set (ra_w_fit_text, a real "…"), so the
     * labels clip instead of using LVGL's ASCII dots. */
    r->title = ra_w_label(row, RA_LIB_TEXT_X, RA_LIB_TITLE_Y, RA_LIB_TEXT_W, RA_LIB_TITLE_LINES * rh, "", FONT_ROW,
                          COL_INK, LV_LABEL_LONG_MODE_WRAP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(r->title, COL_INK, COL_INK);
    r->author = ra_w_label(row, RA_LIB_WIDE_X, RA_LIB_AUTHOR_Y, RA_LIB_WIDE_W, RA_LIB_LINE_H, "", FONT_UI, COL_INK_SOFT,
                           LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(r->author, COL_INK_SOFT, COL_INK_SOFT);
    r->meta_icon = ra_w_icon(row, RA_LIB_TEXT_X, 0, RA_ICON_CHECK, 16, COL_INK_SOFT);
    ra_w_icon_states(r->meta_icon, COL_INK_SOFT, COL_INK_SOFT);
    lv_obj_add_flag(r->meta_icon, LV_OBJ_FLAG_HIDDEN);
    r->meta = ra_w_label(row, RA_LIB_TEXT_X, 0, RA_LIB_TEXT_W, RA_LIB_LINE_H, "", FONT_UI, COL_INK_SOFT,
                         LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(r->meta, COL_INK_SOFT, COL_INK_SOFT);
    r->third = ra_w_label(row, RA_LIB_WIDE_X, RA_LIB_SNIPPET_Y, RA_LIB_WIDE_W, RA_LIB_LINE_H, "", FONT_UI, COL_INK_SOFT,
                          LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(r->third, COL_INK_SOFT, COL_INK_SOFT);
    r->track = ra_w_box(row, RA_LIB_BAR_X, RA_LIB_BAR_Y, RA_LIB_BAR_W, 2, COL_TRACK, LV_OPA_COVER);
    r->fill = ra_w_box(r->track, 0, 0, 0, 2, COL_ACCENT, LV_OPA_COVER);
    /* Pressed row (accent_fill): the track darkens and the fill turns
     * on_accent, so the progress still reads while the finger is down. */

    r->chev = ra_w_icon(row, RA_LIB_COL_W - 24, RA_LIB_COVER_Y + (RA_LIB_COVER_H - 16) / 2, RA_ICON_CHEVRON_RIGHT, 16, COL_INK_SOFT);
    ra_w_icon_states(r->chev, COL_INK_SOFT, COL_INK_SOFT);
    r->lines = 0;
}

/* Every book is an L2 card (components.md 3.8: E2 r12 raised) 8..232 x
 * row+4..row+121, no rules between them; pressed, it sinks to E1. */
static void card_cb(lv_event_t *e)
{
    ra_library_row_t *r = lv_event_get_user_data(e);
    if(lv_event_get_code(e) == LV_EVENT_REFR_EXT_DRAW_SIZE) {
        lv_event_set_ext_draw_size(e, ra_comp_reach(RA_E2, RA_R_L, RA_CORNERS_ALL, 0));
        return;
    }
    if(r == NULL || r->ui == NULL) return;
    int down = ra_w_sunk(r->row);   /* the delayed press look (ra_widgets.h) */
    lv_area_t a;
    lv_obj_get_coords(r->row, &a);
    a.x1 += 8; a.x2 -= 8; a.y1 += 4; a.y2 -= 5;
    if(lv_event_get_code(e) == (lv_event_code_t)ra_comp_shape_event()) {
        ra_comp_shape_t *q = lv_event_get_param(e);   /* tests: the pressed body */
        if(q) { q->area = a; q->radius = RA_R_L; q->elev = RA_E1; q->ok = 1; }
        return;
    }
    ra_comp_draw_body(lv_event_get_layer(e), &a, down ? RA_E1 : RA_E2, RA_R_L, RA_C_RAISED, RA_CORNERS_ALL);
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

/* Stack the text lines under a title of n lines (1 or 2). */
static void place_lines(ra_library_row_t *r, int n)
{
    if(r->lines == n) return;
    r->lines = n;
    int rh = lv_font_get_line_height(FONT_ROW);
    lv_obj_set_height(r->title, n * rh);
    int y = RA_LIB_TITLE_Y + n * rh + 2;   /* the meta line, beside the cover */
    lv_obj_set_y(r->meta, y);
    lv_obj_set_y(r->meta_icon, y + 1);
}

static void set_now_meta(ra_library_t *ui, ra_library_row_t *r, int chapter, int playing)
{
    (void)ui;
    char s[48];
    lv_snprintf(s, sizeof(s), "Ch %d \xC2\xB7 %s", chapter + 1, playing ? "Playing" : "Paused");
    lv_label_set_text(r->meta, s);
    ra_w_text_states(r->meta, COL_INK_SOFT, COL_INK_SOFT);
    /* The icon agrees with the word: speaker while playing, pause when paused. */
    ra_w_icon_set(r->meta_icon, playing ? RA_ICON_NOW_READING : RA_ICON_PAUSE, 16);
    ra_w_icon_states(r->meta_icon, COL_ACCENT, COL_ACCENT);
    lv_obj_remove_flag(r->meta_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(r->meta, RA_LIB_TEXT_X + 20);
}

/* Slot, tint and bar of row i: the book in Now reading is listed once, at
 * the top, marked (tint, bar, now_reading + "Ch 3 · Playing"); the rows
 * above it in the list move down one slot. Change-only. */
static void place_row(ra_library_t *ui, int i)
{
    ra_library_row_t *r = &ui->rows[i];
    if(r->row == NULL) return;
    int now = ui->now_row != NULL ? ui->now_index : -1;
    int is_now = (i == now);
    int slot = is_now ? 0 : (now >= 0 && i < now) ? i + 1 : i;
    int y = ui->rows_y + slot / RA_LIB_COLS * RA_LIB_ROW_H, x = slot % RA_LIB_COLS * RA_LIB_COL_W;
    /* The set position, not the laid-out one (a row made this frame has no
     * coordinates yet and read as 0: the move was skipped). */
    if(lv_obj_get_style_y(r->row, LV_PART_MAIN) != y) lv_obj_set_y(r->row, y);
    if(lv_obj_get_style_x(r->row, LV_PART_MAIN) != x) lv_obj_set_x(r->row, x);
    /* Rev 2 depth: the current book is a raised card (card_cb), no tint. */
    if(lv_obj_get_style_bg_opa(r->row, LV_PART_MAIN) != LV_OPA_TRANSP) lv_obj_set_style_bg_opa(r->row, LV_OPA_TRANSP, 0);
    if(is_now == lv_obj_has_flag(r->nbar, LV_OBJ_FLAG_HIDDEN)) {
        if(is_now) lv_obj_remove_flag(r->nbar, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(r->nbar, LV_OBJ_FLAG_HIDDEN);
    }
}

static void update_row(ra_library_t *ui, int i)
{
    ra_library_row_t *r = &ui->rows[i];
    if(r->row == NULL) return;
    int is_now = ui->now_row != NULL && i == ui->now_index;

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
        ra_library_monogram(read_title(ui, i), id, mono, sizeof(mono));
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

    /* Title on up to two lines (dots after the second), so a book that was
     * never opened can still be told from one with a similar start. */
    char fit[160];
    lv_strlcpy(r->title_full, title, sizeof(r->title_full));
    ra_w_fit_text(fit, (int)sizeof(fit), title, FONT_ROW, RA_LIB_TEXT_W, RA_LIB_TITLE_LINES);
    if(ui->marquee != r->title) lv_label_set_text(r->title, fit);
    lv_point_t sz;
    lv_text_get_size(&sz, title, FONT_ROW, 0, 0, RA_LIB_TEXT_W, LV_TEXT_FLAG_NONE);
    place_lines(r, sz.y > lv_font_get_line_height(FONT_ROW) ? RA_LIB_TITLE_LINES : 1);
    ra_w_text_states(r->title, broken ? COL_INK_SOFT : is_now ? COL_MARK_INK : COL_INK, COL_ON_ACCENT);
    ra_w_fit_text(fit, (int)sizeof(fit), author, FONT_UI, RA_LIB_WIDE_W, 1);
    lv_label_set_text(r->author, fit);

    if(is_now) {
        set_now_meta(ui, r, ui->now_chapter, ui->now_playing);
    }
    else {
        uint32_t meta_col;
        int meta_icon;
        compute_meta(state, prog, read_raw_meta(ui, i),
                     ui->cbs.book_voice != NULL && ui->cbs.book_voice(ui->cbs.ctx, i),
                     meta, sizeof(meta), &meta_col, &meta_icon);
        ra_w_fit_text(fit, (int)sizeof(fit), meta, FONT_UI, RA_LIB_TEXT_W - (meta_icon >= 0 ? 20 : 0), 1);
        lv_label_set_text(r->meta, fit);
        ra_w_text_states(r->meta, meta_col, COL_ON_ACCENT);
        if(meta_icon >= 0) {
            ra_w_icon_set(r->meta_icon, meta_icon, 16);
            ra_w_icon_states(r->meta_icon, COL_INK_SOFT, COL_INK_SOFT);
            lv_obj_remove_flag(r->meta_icon, LV_OBJ_FLAG_HIDDEN);
        }
        else lv_obj_add_flag(r->meta_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_x(r->meta, RA_LIB_TEXT_X + (meta_icon >= 0 ? 20 : 0));
    }

    /* Fourth line: the resume snippet in curly quotes (F9) when the host has
     * one for this book; the author always stays on its own line. */
    const char *snip = ui->cbs.book_snippet ? ui->cbs.book_snippet(ui->cbs.ctx, i) : NULL;
    if(snip && snip[0] && state != RA_LIB_STATE_NEW && state != RA_LIB_STATE_FINISHED) {
        char q[96], s[80];
        copy_font_safe(s, sizeof(s), snip);
        lv_snprintf(q, sizeof(q), "\xE2\x80\x9C%s\xE2\x80\x9D", s);
        ra_w_fit_text(fit, (int)sizeof(fit), q, FONT_UI, RA_LIB_WIDE_W, 1);
        lv_label_set_text(r->third, fit);
    }
    else {
        lv_label_set_text(r->third, "");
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
    /* The compact header of every list (F13): a back arrow (to Home, as
     * the left-edge swipe), the title, the count at the right; no gear:
     * Settings is a pull down from the top edge. */
    ui->title_label = ra_w_panel_title(ui->bar, "Library");
    lv_obj_set_x(ui->title_label, ui->cbs.go_home ? RA_LIB_HEADER_H : 16);
    lv_obj_set_style_text_align(ui->title_label, LV_TEXT_ALIGN_LEFT, 0);
    ui->back_btn = NULL;
    if(ui->cbs.go_home != NULL) {
        ui->back_btn = ra_w_icon_button(ui->bar, 0, 0, RA_LIB_HEADER_H, RA_LIB_HEADER_H, RA_ICON_BACK, 20, COL_ACCENT, NULL);
        lv_obj_add_event_cb(ui->back_btn, back_cb, LV_EVENT_CLICKED, ui);
    }
    int lh = lv_font_get_line_height(FONT_UI);
    ui->count_label = ra_w_label(ui->bar, RA_LIB_W - 120, (RA_LIB_HEADER_H - lh) / 2, 104, lh, "", FONT_UI, COL_INK_SOFT,
                                 LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    ui->gear_btn = NULL;
    if(ui->cbs.open_settings != NULL) {
        /* Hidden: kept for hosts that click it; the pull is the gesture. */
        ui->gear_btn = ra_w_icon_button(ui->bar, RA_LIB_W - 44, 0, 44, RA_LIB_HEADER_H, RA_ICON_SETTINGS, 20, COL_ACCENT, NULL);
        lv_obj_add_event_cb(ui->gear_btn, gear_cb, LV_EVENT_CLICKED, ui);
        lv_obj_add_flag(ui->gear_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(ui->bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(ui->bar, pull_cb, LV_EVENT_PRESSED, ui);
        lv_obj_add_event_cb(ui->bar, pull_cb, LV_EVENT_RELEASED, ui);
    }

    ui->list = ra_w_box(ui->root, 0, RA_LIB_LIST_Y, RA_LIB_W, RA_LIB_LIST_H, COL_PAPER, LV_OPA_COVER);
    ra_list_init(&ui->scroll, ui->list, RA_PULL_NONE);
    /* F11c: the edge swipe to Home starts anywhere along the left edge:
     * on a row (row_event_cb), the list's paper or the top bar. */
    lv_obj_add_flag(ui->bar, LV_OBJ_FLAG_CLICKABLE);
    static const lv_event_code_t edge_codes[] = { LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST };
    for(unsigned k = 0; k < sizeof(edge_codes) / sizeof(edge_codes[0]); k++) {
        lv_obj_add_event_cb(ui->list, edge_cb, edge_codes[k], ui);
        lv_obj_add_event_cb(ui->bar, edge_cb, edge_codes[k], ui);
    }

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
    ra_list_stop(&ui->scroll);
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
    /* The title stays Inter SemiBold 20; only the cover monograms follow
     * the book face. */
    for(int i = 0; i < ui->built_rows; i++) {
        lv_obj_set_style_text_font(ui->rows[i].cover_mono, ra_font_head, 0);
        if(i % 3 == 2) ra_w_yield();
    }
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(ui->root);
    return 1;
}

static void set_now_status(ra_library_t *ui, int chapter, int playing)
{
    ui->now_chapter = chapter;
    ui->now_playing = playing;
    if(playing && ui->marquee) marquee_stop(ui);
}

static int now_book(ra_library_t *ui, int n, int *chapter, int *playing)
{
    int idx = ui->cbs.now_reading ? ui->cbs.now_reading(ui->cbs.ctx, chapter, playing) : -1;
    return idx >= 0 && idx < n ? idx : -1;
}

static void refresh_body(ra_library_t *ui, int same_catalog)
{
    int n = read_count(ui);
    if(ui->count_label) {
        char c[24];
        if(n > 0) lv_snprintf(c, sizeof(c), "%d book%s", n, n == 1 ? "" : "s");
        else c[0] = 0;
        if(lv_strcmp(lv_label_get_text(ui->count_label), c) != 0) lv_label_set_text(ui->count_label, c);
    }
    if(n <= 0) {
        if(!ui->empty) {
            clear_body(ui);
            build_empty(ui);
        }
        return;
    }
    if(ui->empty) clear_body(ui);

    /* Now reading: only while a book is loaded mid-book; its own row moves
     * to the top slot and is marked. */
    int chapter = -1, playing = 0;
    int idx = now_book(ui, n, &chapter, &playing);
    ensure_rows(ui, n);
    /* The device can return to the loaded book without rescanning.
     * A new book or a last-read snippet can also change a second row. */
    int current = idx >= 0 ? idx : ui->now_index;
    int only_current = same_catalog && n == ui->built_rows && current >= 0 &&
                       (ui->now_index < 0 || ui->now_index == current) && !ui->cbs.book_last_read;
    ui->now_index = idx;
    ui->now_row = idx >= 0 ? ui->rows[idx].row : NULL;
    ui->rows_y = 0;
    if(idx >= 0) {
        set_now_status(ui, chapter, playing);
    }

    for(int i = 0; i < n; i++) {
        /* The Now reading book keeps its own row, moved to the top slot and
         * marked; its neighbours only move, and keep covers and labels. */
        place_row(ui, i);
        if(!only_current || i == current) update_row(ui, i);
        if(i % 3 == 2) ra_w_yield();
    }
    /* Resolve new cover fonts and all row positions together. */
    if(same_catalog || n >= 3) {
        if(n % 3) ra_w_yield();
        lv_obj_update_layout(ui->root);
        ra_w_yield();
    }
}

static void refresh_library(ra_library_t *ui, int same_catalog)
{
    if(ui == NULL || ui->root == NULL) return;
    lv_display_t *display = lv_obj_get_display(ui->root);
    lv_display_enable_invalidation(display, false);
    ra_library_apply_theme(ui);
    ra_library_apply_fonts(ui);
    refresh_body(ui, same_catalog);
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(ui->root);
}

void ra_library_refresh(ra_library_t *ui)
{
    refresh_library(ui, 0);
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
        refresh_library(ui, 1);
        return 1;
    }
    if(idx < 0 || (chapter == ui->now_chapter && playing == ui->now_playing)) return 0;
    /* Only the marked row's play state: its progress fill moves on the
     * next entry (an autosave relayout can stall the 2x decoder). */
    set_now_status(ui, chapter, playing);
    set_now_meta(ui, &ui->rows[idx], chapter, playing);
    return 1;
}

static void show_library(ra_library_t *ui, int visible, int same_catalog)
{
    if(ui == NULL || ui->root == NULL) return;
    if(visible) {
        int was_hidden = !ui->visible;
        lv_obj_remove_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
        ui->visible = 1;
        ra_library_set_covered(ui, 0);
        if(was_hidden && ui->list != NULL) lv_obj_scroll_to_y(ui->list, 0, LV_ANIM_OFF);
        /* The list stays still on entry. Long press for a one-shot marquee. */
        if(was_hidden) refresh_library(ui, same_catalog);
    }
    else {
        ra_list_stop(&ui->scroll);
        marquee_stop(ui);
        lv_obj_add_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
        ui->visible = 0;
        if(ui->toast != NULL) lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
        toast_room(ui, 0);
        ui->notice[0] = '\0';
        if(ui->notice_timer != NULL) lv_timer_pause(ui->notice_timer);
    }
}

void ra_library_show(ra_library_t *ui, int visible)
{
    show_library(ui, visible, 0);
}

int ra_library_busy(const ra_library_t *ui)
{
    return ui && ra_list_busy(&ui->scroll);
}

void ra_library_show_playback(ra_library_t *ui)
{
    show_library(ui, 1, 1);
}

void ra_library_set_covered(ra_library_t *ui, int covered)
{
    if(ui == NULL || ui->root == NULL) return;
    covered = covered ? 1 : 0;
    if(ui->covered == covered) return;
    ui->covered = covered;
    if(covered) ra_list_stop(&ui->scroll);
    /* Rule 4: under the full-screen Settings panel the bar and the list are
     * hidden, so nothing beneath it can be hit or redrawn. */
    lv_obj_t *nodes[3] = { ui->bar, ui->list, ui->toast };
    for(int k = 0; k < 3; k++) {
        if(nodes[k] == NULL) continue;
        if(covered) lv_obj_add_flag(nodes[k], LV_OBJ_FLAG_HIDDEN);
        else if(nodes[k] != ui->toast || ui->notice[0]) lv_obj_remove_flag(nodes[k], LV_OBJ_FLAG_HIDDEN);
    }
}

int ra_library_covered(const ra_library_t *ui) { return ui ? ui->covered : 0; }

void ra_library_set_notice(ra_library_t *ui, const char *msg)
{
    if(ui == NULL || ui->toast == NULL || ui->toast_label == NULL) return;
    if(msg == NULL || msg[0] == '\0') {
        ui->notice[0] = '\0';
        lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
        toast_room(ui, 0);
        if(ui->notice_timer != NULL) lv_timer_pause(ui->notice_timer);
        return;
    }
    copy_font_safe(ui->notice, sizeof(ui->notice), msg);
    lv_label_set_text(ui->toast_label, ui->notice);
    lv_obj_remove_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
    toast_room(ui, 1);
    lv_obj_move_to_index(ui->toast, -1);
    if(ui->notice_timer != NULL) {
        lv_timer_reset(ui->notice_timer);
        lv_timer_resume(ui->notice_timer);
    }
}

lv_obj_t *ra_library_root(const ra_library_t *ui) { return ui ? ui->root : NULL; }
lv_obj_t *ra_library_back_button(const ra_library_t *ui) { return ui ? ui->back_btn : NULL; }

int ra_library_set_layout(ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL || lv_obj_get_style_width(ui->root, LV_PART_MAIN) == RA_LIB_W) return 0;
    /* Bring what stays (the root) to the current palette and fonts first:
     * the new children are made in them. */
    ra_library_apply_theme(ui);
    ra_library_apply_fonts(ui);
    int covered = ui->covered;
    char notice[sizeof ui->notice];
    lv_strlcpy(notice, ui->notice, sizeof notice);
    clear_body(ui);
    lv_obj_clean(ui->root);
    ui->bar = ui->list = ui->toast = ui->toast_label = ui->toast_icon = NULL;
    ui->title_label = ui->count_label = ui->gear_btn = ui->back_btn = NULL;
    lv_obj_set_size(ui->root, RA_LIB_W, RA_LIB_H);
    build_chrome(ui);
    ui->covered = 0;
    if(covered) ra_library_set_covered(ui, 1);
    refresh_library(ui, 0);
    if(notice[0]) ra_library_set_notice(ui, notice);
    return 1;
}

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
                                 RA_LIB_COL_W - 1, RA_LIB_ROW_H - 1);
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
