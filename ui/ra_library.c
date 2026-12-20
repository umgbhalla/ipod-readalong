/*
 * ra_library.c — shared LVGL Library (multi-book home) screen for ReadAlong.
 *
 * Real LVGL 9 widgets laid out for the 240x432 iPod nano 7 panel, matching
 * the reader's palette and the book fonts in ui/fonts
 * (ra_font_ui / ra_font_head: Vibes Mono or Inter, ui/fonts/ra_fonts.h). No SDL, no file I/O, no libc printf/malloc:
 * strings use lv_snprintf / lv_strlcpy, allocation uses lv_malloc_zeroed /
 * lv_free, and the widget tree is rebuilt in place (never from a callback).
 *
 * Layout:
 *   header   y  0..60 : "Library" 20 px ink at (16,16), right-aligned 14 px
 *                       count ending at x=224, hairline at y=60
 *   list     y 61..432: scrollable; 0 books = empty state, 1 book = hero,
 *                       2+ books = 88 px rows with generated covers
 *   toast    y 384..416: transient notice, 2 s, top layer
 */
#include "ra_library.h"

/* ---- Palette (global theme, ui/ra_theme.h) ------------------------------- */
#include "ra_theme.h"
#include "ra_fonts.h"
#define COL_PAPER         (ra_theme()->paper)        /* screen background      */
#define COL_PAPER_HOVER   (ra_theme()->paper_hover)  /* pressed row fill       */
#define COL_CARD          (ra_theme()->card)         /* empty book page        */
#define COL_INK           (ra_theme()->ink)          /* primary text           */
#define COL_INK_SOFT      (ra_theme()->ink_soft)     /* secondary text         */
#define COL_INK_FAINT     (ra_theme()->ink_faint)    /* disabled text          */
#define COL_HAIR          (ra_theme()->hair)         /* outlines               */
#define COL_ACCENT        (ra_theme()->accent)       /* progress fill, toggle  */
#define COL_ACCENT_DARK   (ra_theme()->accent_dark)  /* audio-missing meta     */
#define COL_CREAM         (ra_theme()->cream)        /* text on covers         */
#define COL_CHECK_INK     (ra_theme()->check_ink)    /* check on cream disc    */
#define COL_TRACK         (ra_theme()->track)        /* progress track         */
#define COL_TOAST_BG      (ra_theme()->toast_bg)
#define COL_TOAST_INK     (ra_theme()->toast_ink)

#define COL_HEX(c) lv_color_hex(c)

/* Generated-cover palette (deterministic from book id; ~4.5:1 on cream). */
#define COVER_SLATE       0x4A5E73u
#define COVER_CLAY        0x7A4E3Au
#define COVER_MOSS        0x55633Fu
#define COVER_PLUM        0x6B4F63u
#define COVER_OCHRE       0x80622Au
#define COVER_TEAL        0x3F6B6Bu

/* ---- Layout constants (root coordinates) ---------------------------------- */
#define RA_LIB_HEADER_H       56
#define RA_LIB_LIST_Y         56
#define RA_LIB_LIST_H         (RA_LIB_H - RA_LIB_LIST_Y)   /* 376 px visible */

#define RA_LIB_ROW_H          92
#define RA_LIB_ROW_COVER_X    16
#define RA_LIB_ROW_COVER_Y    10
#define RA_LIB_ROW_COVER_W    52
#define RA_LIB_ROW_COVER_H    72
#define RA_LIB_ROW_TEXT_X     82
#define RA_LIB_ROW_TEXT_W     142
#define RA_LIB_ROW_BAR_Y      84
#define RA_LIB_ROW_BAR_H      3

#define RA_LIB_HERO_COVER_X   60
#define RA_LIB_HERO_COVER_Y   (68 - RA_LIB_LIST_Y)         /* list-relative */
#define RA_LIB_HERO_COVER_W   120
#define RA_LIB_HERO_COVER_H   168

#define RA_LIB_THEME_X        144   /* header theme toggle target            */
#define RA_LIB_THEME_Y        8
#define RA_LIB_THEME_W        96
#define RA_LIB_THEME_H        40

#define RA_LIB_TOAST_Y        384
#define RA_LIB_FOOTER_Y       388   /* optional bottom bar: "Figures: On"    */
#define RA_LIB_FOOTER_H       44
#define RA_LIB_FOOTER_W       160
#define RA_LIB_TOAST_H        32
#define RA_LIB_NOTICE_MS      2000

#define RA_LIB_FINISHED_OPA   178   /* ~70% cover opacity for finished books */
#define RA_LIB_BROKEN_OPA     110   /* greyed cover for broken books         */

/* Body modes. */
#define RA_LIB_MODE_NONE      (-1)
#define RA_LIB_MODE_EMPTY     0
#define RA_LIB_MODE_HERO      1
#define RA_LIB_MODE_ROWS      2

/* ---- Internal types ------------------------------------------------------- */

typedef struct {
    ra_library_t *ui;
    int index;
    int long_fired;       /* a long press ran; swallow the trailing CLICKED */

    lv_obj_t *row;        /* 240x88 lv_button                                 */
    lv_obj_t *cover;      /* 52x72 cover container (generated art or image)   */
    lv_obj_t *cover_mono; /* 20 px cream monogram (generated art)             */
    lv_obj_t *cover_rule; /* 20x2 cream rule (generated art)                  */
    lv_obj_t *cover_img;  /* lazy real-cover image (hidden for generated art) */
    lv_obj_t *badge;      /* lazy finished badge (cream disc + check)         */
    lv_obj_t *badge_label;
    lv_obj_t *title;
    lv_obj_t *author;
    lv_obj_t *meta;
    lv_obj_t *bar;        /* 144x3 progress bar                               */
    lv_obj_t *hair;       /* inset bottom hairline                            */
} ra_library_row_t;

typedef struct {
    lv_obj_t *bg;         /* transparent press catcher: long-press anywhere   */
    int long_fired;

    lv_obj_t *cover;      /* 120x168 hero cover container (clickable)         */
    lv_obj_t *cover_title;/* generated cover artwork (hidden for real cover)  */
    lv_obj_t *cover_rule;
    lv_obj_t *cover_author;
    lv_obj_t *cover_img;  /* lazy real-cover image (hidden for generated art) */
    lv_obj_t *badge;
    lv_obj_t *badge_label;

    lv_obj_t *title;
    lv_obj_t *author;
    lv_obj_t *meta;
    lv_obj_t *bar;        /* 120x3 progress bar                               */
    lv_obj_t *hint;       /* quiet "Tap the cover to open" 14 px line         */
} ra_library_hero_t;

struct ra_library {
    ra_library_cbs_t cbs;
    const ra_palette_t *pal;  /* palette the current widgets were painted with */
    int fam;                  /* font family they were built with (F8) */
    lv_obj_t *theme_btn;      /* header right: "Dark" / "Light" (NULL: no cb)  */
    lv_obj_t *theme_label;
    lv_obj_t *footer;         /* bottom bar (NULL without set_figures)          */
    lv_obj_t *figures_btn;    /* "Figures: On" / "Figures: Off"                 */
    lv_obj_t *figures_label;
    int figures_on;
    int list_h;               /* visible list height (shorter with the footer)  */

    lv_obj_t *root;
    lv_obj_t *title_label;
    lv_obj_t *count_label;
    lv_obj_t *header_line;
    lv_obj_t *list;
    lv_obj_t *footnote;       /* "Add books from your Mac" (2..4 books)        */

    lv_obj_t *toast;
    lv_obj_t *toast_label;
    lv_timer_t *notice_timer;
    char notice[96];

    int mode;                 /* RA_LIB_MODE_*                                  */
    int built_rows;           /* rows currently created (rows mode)             */
    int visible;

    ra_library_hero_t hero;
    ra_library_row_t rows[RA_LIB_MAX_BOOKS];
};

/* ---- Small helpers -------------------------------------------------------- */

static void library_status(ra_library_t *ui, const char *text)
{
    if(ui != NULL && ui->cbs.status != NULL) ui->cbs.status(ui->cbs.ctx, text);
}

static void strip_scroll(lv_obj_t *obj)
{
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLL_CHAIN);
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

/* Plain coloured container (no theme styles, not clickable). */
static lv_obj_t *mk_box(lv_obj_t *parent, int x, int y, int w, int h,
                        uint32_t bg, lv_opa_t bg_opa, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    strip_scroll(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, COL_HEX(bg), 0);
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
    lv_obj_set_style_text_color(l, COL_HEX(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, mode);
    lv_label_set_text(l, text ? text : "");
    return l;
}

/* Thin progress bar: COL_TRACK track, COL_ACCENT indicator, 0..1000. */
static lv_obj_t *mk_bar(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *b = lv_bar_create(parent);
    lv_obj_remove_style_all(b);
    strip_scroll(b);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, 1, 0);
    lv_obj_set_style_bg_color(b, COL_HEX(COL_TRACK), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, 1, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(b, COL_HEX(COL_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_bar_set_range(b, 0, 1000);
    lv_bar_set_value(b, 0, LV_ANIM_OFF);
    return b;
}

/* ---- Generated cover helpers ---------------------------------------------- */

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

/* Lazily create / update / delete a cream disc badge with a check glyph.
 * x, y and size are relative to the cover; ink is the glyph colour. */
static void badge_update(lv_obj_t *cover, lv_obj_t **badge, lv_obj_t **badge_label,
                         int show, int x, int y, int size, uint32_t ink)
{
    if(cover == NULL) return;
    if(show) {
        if(*badge == NULL) {
            lv_obj_t *b = mk_box(cover, x, y, size, size, COL_CREAM, LV_OPA_COVER,
                                 LV_RADIUS_CIRCLE);
            lv_obj_t *l = mk_label(b, 0, 0, size, size, LV_SYMBOL_OK,
                                   ra_font_ui, ink,
                                   LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
            *badge = b;
            *badge_label = l;
        }
        else if(*badge_label != NULL) {
            lv_obj_set_style_text_color(*badge_label, COL_HEX(ink), 0);
        }
    }
    else if(*badge != NULL) {
        lv_obj_delete(*badge);
        *badge = NULL;
        *badge_label = NULL;
    }
}

/* Show, swap or hide a real-cover lv_image child. The image widget is created
 * lazily on the first non-NULL descriptor and then kept (hidden when NULL) so
 * a later refresh can swap the cover without reallocating. x, y are relative
 * to the parent's content origin; the rounded corners come from the radius
 * style, which LVGL applies as a clip radius when drawing the image. */
static void cover_image_update(lv_obj_t *parent, lv_obj_t **img,
                               const lv_image_dsc_t *dsc, int x, int y,
                               int w, int h, int radius)
{
    if(parent == NULL) return;
    if(dsc == NULL) {
        if(*img != NULL) lv_obj_add_flag(*img, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if(*img == NULL) {
        lv_obj_t *im = lv_image_create(parent);
        lv_obj_remove_style_all(im);
        strip_scroll(im);
        lv_obj_remove_flag(im, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(im, x, y);
        lv_obj_set_size(im, w, h);
        lv_obj_set_style_radius(im, radius, 0);
        *img = im;
    }
    if(lv_image_get_src(*img) != (const void *)dsc) lv_image_set_src(*img, dsc);
    lv_obj_remove_flag(*img, LV_OBJ_FLAG_HIDDEN);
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

/* Meta line + colour for a book state. */
static void compute_meta(int state, int progress, const char *raw,
                         char *out, size_t cap, uint32_t *color)
{
    *color = COL_INK_SOFT;
    if(state == RA_LIB_STATE_FINISHED) {
        lv_strlcpy(out, LV_SYMBOL_OK " Finished", cap);
        return;
    }
    if(state == RA_LIB_STATE_BROKEN) {
        lv_strlcpy(out, "Can't open", cap);
        return;
    }
    if(raw != NULL && raw[0] != '\0') {
        /* NEW stays muted (soft), like every non-warning meta line. */
        copy_font_safe(out, cap, raw);
        if(state == RA_LIB_STATE_AUDIO_MISSING) *color = COL_ACCENT_DARK;
        return;
    }
    switch(state) {
        case RA_LIB_STATE_NEW:
            lv_strlcpy(out, "New", cap);
            break;
        case RA_LIB_STATE_AUDIO_MISSING:
            lv_strlcpy(out, "Audio file missing", cap);
            *color = COL_ACCENT_DARK;
            break;
        case RA_LIB_STATE_READING:
            if(progress < 0) {
                lv_strlcpy(out, "Reading", cap);
            }
            else {
                int pct = (progress * 100 + 500) / 1000;
                lv_snprintf(out, cap, "%d%% read", pct);
            }
            break;
        default:
            lv_strlcpy(out, "", cap);
            break;
    }
}

/* Number of lines a 14 px row title needs at width 142 (1 or 2). */
static int row_title_lines(const char *title)
{
    lv_point_t sz;
    sz.x = 0;
    sz.y = 0;
    lv_text_get_size(&sz, title ? title : "", ra_font_ui, 0, 0,
                     RA_LIB_ROW_TEXT_W, LV_TEXT_FLAG_NONE);
    return (sz.y > lv_font_get_line_height(ra_font_ui)) ? 2 : 1;
}

/* Number of lines a 20 px hero title needs at width 208 (1 or 2). */
static int hero_title_lines(const char *title)
{
    lv_point_t sz;
    sz.x = 0;
    sz.y = 0;
    lv_text_get_size(&sz, title ? title : "", ra_font_head, 0, 0,
                     RA_LIB_W - 32, LV_TEXT_FLAG_NONE);
    return (sz.y > lv_font_get_line_height(ra_font_head)) ? 2 : 1;
}

/* ---- Forward declarations -------------------------------------------------- */

static void row_event_cb(lv_event_t *e);
static void hero_item_event_cb(lv_event_t *e);
static void notice_timer_cb(lv_timer_t *t);
static void clear_body(ra_library_t *ui);
static void build_empty(ra_library_t *ui);
static void build_hero(ra_library_t *ui);
static void build_rows(ra_library_t *ui);
static void update_hero(ra_library_t *ui);
static void update_row(ra_library_t *ui, int i);
static void update_footnote(ra_library_t *ui, int n);
static void ensure_rows(ra_library_t *ui, int n);

/* ---- Event callbacks ------------------------------------------------------- */

/* Open (or refuse) book i. Does not touch `ui` after a host callback. */
static void library_open_book(ra_library_t *ui, int i)
{
    if(ui == NULL) return;
    if(read_state(ui, i) == RA_LIB_STATE_BROKEN) {
        const char *raw = read_raw_meta(ui, i);
        library_status(ui, "open refused: broken book");
        ra_library_set_notice(ui, (raw != NULL && raw[0] != '\0') ? raw
                                                                : "Can't open this book");
        return;
    }
    if(ui->cbs.open_book != NULL) {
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

    if(code == LV_EVENT_PRESSED) {
        r->long_fired = 0;
        return;
    }
    if(code == LV_EVENT_LONG_PRESSED) {
        if(ui->cbs.long_press_book == NULL) return;
        r->long_fired = 1;
        library_status(ui, "long press book");
        ui->cbs.long_press_book(ui->cbs.ctx, r->index);
        return;
    }
    if(code == LV_EVENT_CLICKED) {
        /* LVGL also sends CLICKED on release after a long press; swallow it. */
        if(r->long_fired) {
            r->long_fired = 0;
            return;
        }
        library_open_book(ui, r->index);
    }
}

/* Hero tap targets: the cover container and the full-list background behind
 * the title/author/meta/bar/hint labels (which are not clickable, so presses
 * on the hero title area land on the background). Tap opens the book;
 * long-press calls the host sheet. LVGL also sends CLICKED on release after a
 * long press; `long_fired` swallows that one. */
static void hero_item_event_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    lv_event_code_t code = lv_event_get_code(e);

    if(code == LV_EVENT_PRESSED) {
        ui->hero.long_fired = 0;
        return;
    }
    if(code == LV_EVENT_LONG_PRESSED) {
        if(ui->cbs.long_press_book == NULL) return;
        ui->hero.long_fired = 1;
        library_status(ui, "long press book");
        ui->cbs.long_press_book(ui->cbs.ctx, 0);
        return;
    }
    if(code == LV_EVENT_CLICKED) {
        if(ui->hero.long_fired) {
            ui->hero.long_fired = 0;
            return;
        }
        library_open_book(ui, 0);
    }
}

static void notice_timer_cb(lv_timer_t *t)
{
    ra_library_t *ui = lv_timer_get_user_data(t);
    if(ui == NULL) return;
    ui->notice[0] = '\0';
    if(ui->toast != NULL) lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(t);
}

/* ---- Empty state (0 books) ------------------------------------------------- */

static void build_empty(ra_library_t *ui)
{
    /* Closed-book outline: 64x88 at root (88,120), COL_HAIR 2 px border,
     * 6 px spine and three faint rules on the cover face. */
    lv_obj_t *book = mk_box(ui->list, 88, 120 - RA_LIB_LIST_Y, 64, 88,
                            COL_CARD, LV_OPA_COVER, 4);
    lv_obj_set_style_border_color(book, COL_HEX(COL_HAIR), 0);
    lv_obj_set_style_border_width(book, 2, 0);
    lv_obj_set_style_border_opa(book, LV_OPA_COVER, 0);

    lv_obj_t *spine = mk_box(book, 2, 2, 6, 84, COL_HAIR, LV_OPA_COVER, 2);
    lv_obj_t *rule1 = mk_box(book, 20, 24, 30, 4, COL_HAIR, LV_OPA_COVER, 2);
    lv_obj_t *rule2 = mk_box(book, 20, 36, 22, 3, COL_HAIR, LV_OPA_COVER, 1);
    lv_obj_t *rule3 = mk_box(book, 20, 46, 26, 3, COL_HAIR, LV_OPA_COVER, 1);
    (void)spine;
    (void)rule1;
    (void)rule2;
    (void)rule3;

    mk_label(ui->list, 0, 228 - RA_LIB_LIST_Y, RA_LIB_W, 28, "No books yet",
             ra_font_head, COL_INK, LV_LABEL_LONG_MODE_CLIP,
             LV_TEXT_ALIGN_CENTER);

    lv_obj_t *body = mk_label(ui->list, 20, 262 - RA_LIB_LIST_Y, 200, 76,
                              "Pack a book on your Mac,\nthen copy it to\n"
                              "/Data/ReadAlong/books\non this iPod.",
                              ra_font_ui, COL_INK_SOFT,
                              LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_text_line_space(body, 2, 0);
}

/* ---- Hero (1 book) --------------------------------------------------------- */

static void build_hero(ra_library_t *ui)
{
    ra_library_hero_t *h = &ui->hero;
    lv_memset(&ui->hero, 0, sizeof(ui->hero));

    /* Full-list transparent catcher. The title/author/meta/bar/hint widgets
     * above it are not clickable, so taps and long-presses anywhere on the
     * hero (cover or title area) land here and open the book / book sheet. */
    h->bg = mk_box(ui->list, 0, 0, RA_LIB_W, ui->list_h, COL_PAPER, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(h->bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(h->bg, hero_item_event_cb, LV_EVENT_CLICKED, ui);
    lv_obj_add_event_cb(h->bg, hero_item_event_cb, LV_EVENT_LONG_PRESSED, ui);
    lv_obj_add_event_cb(h->bg, hero_item_event_cb, LV_EVENT_PRESSED, ui);

    /* 120x168 cover container at (60,72). Generated artwork: 6 px darker
     * spine border, palette fill, cream title, cream rule at y=124, 70%
     * cream author. A real cover image replaces the artwork when available;
     * the container is the tappable cover and the badge host in both cases. */
    h->cover = mk_box(ui->list, RA_LIB_HERO_COVER_X, RA_LIB_HERO_COVER_Y,
                      RA_LIB_HERO_COVER_W, RA_LIB_HERO_COVER_H,
                      COL_ACCENT, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(h->cover, COL_HEX(darken20(COL_ACCENT)), 0);
    lv_obj_set_style_border_width(h->cover, 6, 0);
    lv_obj_set_style_border_side(h->cover, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_opa(h->cover, LV_OPA_COVER, 0);
    lv_obj_add_flag(h->cover, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(h->cover, hero_item_event_cb, LV_EVENT_CLICKED, ui);
    lv_obj_add_event_cb(h->cover, hero_item_event_cb, LV_EVENT_LONG_PRESSED, ui);
    lv_obj_add_event_cb(h->cover, hero_item_event_cb, LV_EVENT_PRESSED, ui);

    /* Generated artwork is positioned from the cover's content origin, which
     * starts 6 px in because of the spine border (the border keeps its width
     * but turns transparent in real-cover mode, so content offsets never
     * change): x=8 lands at 14 on the cover. */
    h->cover_title = mk_label(h->cover, 8, 18, 92, 82, "", ra_font_ui,
                              COL_CREAM, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    h->cover_rule = mk_box(h->cover, 40, 124, 28, 2, COL_CREAM, LV_OPA_60, 1);
    h->cover_author = mk_label(h->cover, 8, 134, 92, 18, "", ra_font_ui,
                               COL_CREAM, LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_opa(h->cover_author, LV_OPA_70, 0);

    /* Under the cover, list-relative (root y minus 61): title y250, author
     * y302, meta y324, bar y346, quiet hint y366. There is deliberately no
     * filled primary button: the cover and this title area are the target. */
    h->title = mk_label(ui->list, 16, 254 - RA_LIB_LIST_Y, RA_LIB_W - 32, 48, "",
                        ra_font_head, COL_INK, LV_LABEL_LONG_MODE_DOTS,
                        LV_TEXT_ALIGN_CENTER);
    h->author = mk_label(ui->list, 16, 310 - RA_LIB_LIST_Y, RA_LIB_W - 32, 18, "",
                         ra_font_ui, COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS,
                         LV_TEXT_ALIGN_CENTER);
    h->meta = mk_label(ui->list, 16, 332 - RA_LIB_LIST_Y, RA_LIB_W - 32, 18, "",
                       ra_font_ui, COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS,
                       LV_TEXT_ALIGN_CENTER);
    h->bar = mk_bar(ui->list, 60, 356 - RA_LIB_LIST_Y, 120, 3);

    /* Quiet muted hint; the cover/title area is the tap target. */
    h->hint = mk_label(ui->list, 16, (ui->footer ? 364 : 382) - RA_LIB_LIST_Y, RA_LIB_W - 32, 18,
                       "Tap to open", ra_font_ui, COL_INK_SOFT,
                       LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
}

static void update_hero(ra_library_t *ui)
{
    ra_library_hero_t *h = &ui->hero;
    if(h->cover == NULL) return;

    int state = read_state(ui, 0);
    int prog = read_progress(ui, 0);
    const char *id = read_id(ui, 0);
    const char *author = read_author(ui, 0);
    const char *raw_meta = read_raw_meta(ui, 0);
    const lv_image_dsc_t *cover_dsc = read_cover(ui, 0, 1);
    int broken = (state == RA_LIB_STATE_BROKEN);
    char title[128];
    char author_s[64];
    copy_font_safe(title, sizeof(title), read_title(ui, 0));
    copy_font_safe(author_s, sizeof(author_s), author);

    uint32_t c = cover_color_for(id);

    if(cover_dsc != NULL) {
        /* Real cover image fills the whole 120x168 box. Content x=-6
         * compensates the always-present 6 px spine reserve; the border and
         * fill turn transparent and the generated artwork is hidden. */
        lv_obj_set_style_bg_opa(h->cover, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_opa(h->cover, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(h->cover_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(h->cover_rule, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(h->cover_author, LV_OBJ_FLAG_HIDDEN);
        cover_image_update(h->cover, &h->cover_img, cover_dsc, -6, 0,
                           RA_LIB_HERO_COVER_W, RA_LIB_HERO_COVER_H, 3);
    }
    else {
        lv_obj_set_style_bg_color(h->cover, COL_HEX(c), 0);
        lv_obj_set_style_bg_opa(h->cover, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(h->cover, COL_HEX(darken20(c)), 0);
        lv_obj_set_style_border_opa(h->cover, LV_OPA_COVER, 0);
        lv_obj_remove_flag(h->cover_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(h->cover_rule, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(h->cover_author, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(h->cover_title, title);
        lv_label_set_text(h->cover_author, author_s);
        lv_obj_set_width(h->cover_author, (state == RA_LIB_STATE_FINISHED) ? 70 : 92);
        cover_image_update(h->cover, &h->cover_img, NULL, -6, 0,
                           RA_LIB_HERO_COVER_W, RA_LIB_HERO_COVER_H, 3);
    }

    /* Screen title: 2 lines at y252 or 1 line centred in the same slot. */
    int tlines = hero_title_lines(title);
    lv_label_set_text(h->title, title);
    lv_obj_set_pos(h->title, 16, (tlines > 1 ? 252 : 263) - RA_LIB_LIST_Y);
    lv_obj_set_height(h->title, (tlines > 1 ? 2 : 1) * lv_font_get_line_height(ra_font_head));

    lv_label_set_text(h->author, author_s);

    char meta_buf[64];
    uint32_t meta_col = COL_INK_SOFT;
    compute_meta(state, prog, raw_meta, meta_buf, sizeof(meta_buf), &meta_col);
    lv_label_set_text(h->meta, meta_buf);
    lv_obj_set_style_text_color(h->meta, COL_HEX(meta_col), 0);

    /* Progress bar: only for books that are being read. */
    int show_bar = (state == RA_LIB_STATE_READING || state == RA_LIB_STATE_AUDIO_MISSING) &&
                   prog >= 0;
    if(show_bar) {
        lv_bar_set_value(h->bar, prog, LV_ANIM_OFF);
        lv_obj_remove_flag(h->bar, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_obj_add_flag(h->bar, LV_OBJ_FLAG_HIDDEN);
    }

    /* Quiet hint below the meta/bar (no filled pill button in the hero). */
    if(h->hint != NULL) {
        lv_label_set_text(h->hint, "Tap to open");
        lv_obj_set_style_text_color(h->hint, COL_HEX(COL_INK_SOFT), 0);
    }

    /* Cover dimming + finished badge (lazy, so non-finished heroes cost 0).
     * Badge at cover (96,144), i.e. content (90,144) behind the 6 px spine. */
    lv_opa_t cover_opa = LV_OPA_COVER;
    if(state == RA_LIB_STATE_FINISHED) cover_opa = RA_LIB_FINISHED_OPA;
    else if(broken) cover_opa = RA_LIB_BROKEN_OPA;
    lv_obj_set_style_opa(h->cover, cover_opa, 0);
    badge_update(h->cover, &h->badge, &h->badge_label,
                 state == RA_LIB_STATE_FINISHED, 90, 144, 20,
                 (cover_dsc != NULL) ? COL_CHECK_INK : c);

    /* Broken books are greyed out. */
    lv_obj_set_style_text_color(h->title, COL_HEX(broken ? COL_INK_SOFT : COL_INK), 0);
    lv_obj_set_style_text_color(h->author, COL_HEX(broken ? COL_INK_FAINT : COL_INK_SOFT), 0);
}

/* ---- Rows (2+ books) -------------------------------------------------------- */

static void clear_body(ra_library_t *ui)
{
    if(ui->list != NULL) lv_obj_clean(ui->list);
    lv_memset(&ui->hero, 0, sizeof(ui->hero));
    lv_memset(ui->rows, 0, sizeof(ui->rows));
    ui->built_rows = 0;
    ui->footnote = NULL;
    ui->mode = RA_LIB_MODE_NONE;
}

static void create_row(ra_library_t *ui, int i)
{
    ra_library_row_t *r = &ui->rows[i];
    lv_memset(r, 0, sizeof(*r));
    r->ui = ui;
    r->index = i;

    /* Row button: transparent on paper, COL_PAPER_HOVER while pressed. */
    lv_obj_t *row = lv_button_create(ui->list);
    lv_obj_remove_style_all(row);
    strip_scroll(row);
    /* The row itself never scrolls, but a vertical drag that starts on a row
     * must chain to the scrollable list (tap vs drag is decided by LVGL's
     * scroll limit; a drag cancels the row click). */
    lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_pos(row, 0, i * RA_LIB_ROW_H);
    lv_obj_set_size(row, RA_LIB_W, RA_LIB_ROW_H);
    lv_obj_set_style_bg_color(row, COL_HEX(COL_PAPER_HOVER), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_CLICKED, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_LONG_PRESSED, r);
    lv_obj_add_event_cb(row, row_event_cb, LV_EVENT_PRESSED, r);
    r->row = row;

    /* Cover container 52x72 at (16,8). Generated artwork: solid palette fill,
     * 4 px darker spine strip on the left, 20 px cream monogram, 20 px cream
     * rule at y=52. A real cover image (book_cover callback, hero == 0) is
     * shown instead when available. The 4 px left border always keeps its
     * width (only its opacity/colour change) so child content offsets are
     * stable in both modes. */
    r->cover = mk_box(row, RA_LIB_ROW_COVER_X, RA_LIB_ROW_COVER_Y,
                      RA_LIB_ROW_COVER_W, RA_LIB_ROW_COVER_H,
                      COL_ACCENT, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(r->cover, COL_HEX(COL_ACCENT_DARK), 0);
    lv_obj_set_style_border_width(r->cover, 4, 0);
    lv_obj_set_style_border_side(r->cover, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_opa(r->cover, LV_OPA_COVER, 0);
    /* Content origin starts 4 px in: monogram x=-2 w=48 and rule x=12 are
     * centred on the 52 px cover. */
    r->cover_mono = mk_label(r->cover, -2, 20, 48, 26, "",
                             ra_font_head, COL_CREAM,
                             LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    r->cover_rule = mk_box(r->cover, 12, 52, 20, 2, COL_CREAM, LV_OPA_60, 1);

    /* Text column x=82 w=142: title (1-2 lines), author, meta, progress bar.
     * No separator rules; whitespace alone groups each 92 px row. */
    r->title = mk_label(row, RA_LIB_ROW_TEXT_X, 18, RA_LIB_ROW_TEXT_W, 18, "",
                        ra_font_ui, COL_INK, LV_LABEL_LONG_MODE_DOTS,
                        LV_TEXT_ALIGN_LEFT);
    r->author = mk_label(row, RA_LIB_ROW_TEXT_X, 38, RA_LIB_ROW_TEXT_W, 18, "",
                         ra_font_ui, COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS,
                         LV_TEXT_ALIGN_LEFT);
    r->meta = mk_label(row, RA_LIB_ROW_TEXT_X, 58, RA_LIB_ROW_TEXT_W, 18, "",
                       ra_font_ui, COL_INK_SOFT, LV_LABEL_LONG_MODE_DOTS,
                       LV_TEXT_ALIGN_LEFT);
    r->bar = mk_bar(row, RA_LIB_ROW_TEXT_X, RA_LIB_ROW_BAR_Y, RA_LIB_ROW_TEXT_W,
                    RA_LIB_ROW_BAR_H);
    r->hair = NULL;
}

static void build_rows(ra_library_t *ui)
{
    ui->footnote = mk_label(ui->list, 0, 0, RA_LIB_W, 18, "Add books from your Mac",
                            ra_font_ui, COL_INK_FAINT,
                            LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(ui->footnote, LV_OBJ_FLAG_HIDDEN);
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

static void update_footnote(ra_library_t *ui, int n)
{
    if(ui->footnote == NULL) return;
    (void)n;
    lv_obj_add_flag(ui->footnote, LV_OBJ_FLAG_HIDDEN);
}

static void update_row(ra_library_t *ui, int i)
{
    ra_library_row_t *r = &ui->rows[i];
    if(r->row == NULL) return;

    int state = read_state(ui, i);
    int prog = read_progress(ui, i);
    const char *id = read_id(ui, i);
    const char *raw_meta = read_raw_meta(ui, i);
    int broken = (state == RA_LIB_STATE_BROKEN);
    char title[128];
    char author[64];
    copy_font_safe(title, sizeof(title), read_title(ui, i));
    copy_font_safe(author, sizeof(author), read_author(ui, i));

    /* Cover: real EPUB thumbnail when the callback supplies one, otherwise
     * the generated palette colour + spine + monogram + rule. */
    uint32_t c = cover_color_for(id);
    const lv_image_dsc_t *cover_dsc = read_cover(ui, i, 0);
    if(cover_dsc != NULL) {
        /* Image fills the whole 52x72 box; content x=-4 compensates the
         * always-present 4 px spine reserve. Palette fill and spine turn
         * transparent and the generated artwork is hidden. */
        lv_obj_set_style_bg_opa(r->cover, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_opa(r->cover, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(r->cover_mono, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(r->cover_rule, LV_OBJ_FLAG_HIDDEN);
        cover_image_update(r->cover, &r->cover_img, cover_dsc, -4, 0,
                           RA_LIB_ROW_COVER_W, RA_LIB_ROW_COVER_H, 2);
    }
    else {
        lv_obj_set_style_bg_color(r->cover, COL_HEX(c), 0);
        lv_obj_set_style_bg_opa(r->cover, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(r->cover, COL_HEX(darken20(c)), 0);
        lv_obj_set_style_border_opa(r->cover, LV_OPA_COVER, 0);
        lv_obj_remove_flag(r->cover_mono, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(r->cover_rule, LV_OBJ_FLAG_HIDDEN);
        char mono[4];
        monogram_for(title, id, mono, sizeof(mono));
        lv_label_set_text(r->cover_mono, mono);
        cover_image_update(r->cover, &r->cover_img, NULL, -4, 0,
                           RA_LIB_ROW_COVER_W, RA_LIB_ROW_COVER_H, 2);
    }

    /* Title: two lines when it wraps at width 142, otherwise one line.
     * Inter 14 lines are 18 px. One line: title 18..36, author 38, meta 58.
     * Two lines: title 4..40 (2 full lines, descenders kept), author 42,
     * meta 62..80; the bar stays at y=84 inside the 92 px row. */
    int tlines = row_title_lines(title);
    int32_t lh = lv_font_get_line_height(ra_font_ui);
    int32_t ty = (tlines > 1) ? 4 : 18;
    int32_t th = tlines * lh;
    lv_label_set_text(r->title, title);
    lv_obj_set_pos(r->title, RA_LIB_ROW_TEXT_X, ty);
    lv_obj_set_height(r->title, th);
    lv_label_set_text(r->author, author);
    lv_obj_set_pos(r->author, RA_LIB_ROW_TEXT_X, ty + th + 2);
    lv_obj_set_pos(r->meta, RA_LIB_ROW_TEXT_X, ty + th + 22);

    /* Meta line. */
    char meta_buf[64];
    uint32_t meta_col = COL_INK_SOFT;
    compute_meta(state, prog, raw_meta, meta_buf, sizeof(meta_buf), &meta_col);
    lv_label_set_text(r->meta, meta_buf);
    lv_obj_set_style_text_color(r->meta, COL_HEX(meta_col), 0);

    /* Progress bar: hidden for NEW / FINISHED / BROKEN. */
    int show_bar = (state == RA_LIB_STATE_READING || state == RA_LIB_STATE_AUDIO_MISSING) &&
                   prog >= 0;
    if(show_bar) {
        lv_bar_set_value(r->bar, prog, LV_ANIM_OFF);
        lv_obj_remove_flag(r->bar, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_obj_add_flag(r->bar, LV_OBJ_FLAG_HIDDEN);
    }

    /* Finished: cover dimmed to ~70% + check badge. Broken: greyed cover. */
    lv_opa_t cover_opa = LV_OPA_COVER;
    if(state == RA_LIB_STATE_FINISHED) cover_opa = RA_LIB_FINISHED_OPA;
    else if(broken) cover_opa = RA_LIB_BROKEN_OPA;
    lv_obj_set_style_opa(r->cover, cover_opa, 0);
    /* Badge at cover (35,55), i.e. content (31,55) behind the 4 px spine. */
    badge_update(r->cover, &r->badge, &r->badge_label,
                 state == RA_LIB_STATE_FINISHED, 31, 55, 16,
                 (cover_dsc != NULL) ? COL_CHECK_INK : c);

    lv_obj_set_style_text_color(r->title, COL_HEX(broken ? COL_INK_SOFT : COL_INK), 0);
    lv_obj_set_style_text_color(r->author, COL_HEX(broken ? COL_INK_FAINT : COL_INK_SOFT), 0);
}

/* ---- Public API ------------------------------------------------------------- */

/* ---- Theme toggle ---------------------------------------------------------- */

/* The toggle names the theme a tap switches to. */
static const char *theme_btn_text(void)
{
    return ra_theme_get() == RA_THEME_DARK ? "Light" : "Dark";
}

static void theme_btn_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    int next = (ra_theme_get() == RA_THEME_DARK) ? RA_THEME_LIGHT : RA_THEME_DARK;
    ra_theme_set(next);
    ra_library_apply_theme(ui);
    library_status(ui, next == RA_THEME_DARK ? "theme dark" : "theme light");
    if(ui->cbs.set_theme != NULL) ui->cbs.set_theme(ui->cbs.ctx, next);
}

int ra_library_apply_theme(ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL) return 0;
    if(ui->pal == ra_theme()) return 0;
    ui->pal = ra_theme();

    lv_obj_t *parent = lv_obj_get_parent(ui->root);
    if(parent != NULL) lv_obj_set_style_bg_color(parent, COL_HEX(COL_PAPER), 0);
    lv_obj_set_style_bg_color(ui->root, COL_HEX(COL_PAPER), 0);
    lv_obj_set_style_text_color(ui->title_label, COL_HEX(COL_INK), 0);
    lv_obj_set_style_text_color(ui->count_label, COL_HEX(COL_INK_SOFT), 0);
    if(ui->theme_btn != NULL) {
        lv_obj_set_style_bg_color(ui->theme_btn, COL_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
        lv_obj_set_style_text_color(ui->theme_label, COL_HEX(COL_ACCENT), 0);
        lv_label_set_text(ui->theme_label, theme_btn_text());
    }
    lv_obj_set_style_bg_color(ui->list, COL_HEX(COL_PAPER), 0);
    lv_obj_set_style_bg_color(ui->list, COL_HEX(COL_TRACK), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(ui->toast, COL_HEX(COL_TOAST_BG), 0);
    lv_obj_set_style_text_color(ui->toast_label, COL_HEX(COL_TOAST_INK), 0);
    if(ui->footer != NULL) {
        lv_obj_set_style_bg_color(ui->footer, COL_HEX(COL_PAPER), 0);
        lv_obj_set_style_bg_color(ui->figures_btn, COL_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
        lv_obj_set_style_text_color(ui->figures_label, COL_HEX(COL_ACCENT), 0);
    }

    /* Body widgets (rows / hero / empty state) carry many per-state colours:
     * rebuild them once from the new palette instead of patching each. */
    clear_body(ui);
    ui->mode = RA_LIB_MODE_NONE;
    ra_library_refresh(ui);
    return 1;
}

int ra_library_apply_fonts(ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL) return 0;
    if(ui->fam == ra_font_family_get()) return 0;
    /* Header, footer and toast keep their widgets; the body is rebuilt so
     * title line counts and heights come from the new metrics. */
    ra_font_family_restyle(ui->root, ui->fam);
    ui->fam = ra_font_family_get();
    clear_body(ui);
    ui->mode = RA_LIB_MODE_NONE;
    ra_library_refresh(ui);
    return 1;
}

lv_obj_t *ra_library_theme_button(const ra_library_t *ui)
{
    return (ui != NULL) ? ui->theme_btn : NULL;
}

/* ---- Figures setting (F2) -------------------------------------------------- */

static const char *figures_btn_text(const ra_library_t *ui)
{
    return ui->figures_on ? "Figures: On" : "Figures: Off";
}

static void figures_btn_cb(lv_event_t *e)
{
    ra_library_t *ui = lv_event_get_user_data(e);
    if(ui == NULL) return;
    ui->figures_on = !ui->figures_on;
    lv_label_set_text(ui->figures_label, figures_btn_text(ui));
    library_status(ui, ui->figures_on ? "figures on" : "figures off");
    if(ui->cbs.set_figures != NULL) ui->cbs.set_figures(ui->cbs.ctx, ui->figures_on);
}

lv_obj_t *ra_library_figures_button(const ra_library_t *ui)
{
    return (ui != NULL) ? ui->figures_btn : NULL;
}

ra_library_t *ra_library_create(lv_obj_t *parent, const ra_library_cbs_t *cbs)
{
    if(parent == NULL) parent = lv_screen_active();
    if(parent == NULL || cbs == NULL) return NULL;

    ra_library_t *ui = lv_malloc_zeroed(sizeof(*ui));
    if(ui == NULL) return NULL;
    ui->cbs = *cbs;
    ui->mode = RA_LIB_MODE_NONE;
    ui->visible = 1;
    ui->pal = ra_theme();
    ui->fam = ra_font_family_get();
    ui->figures_on = (cbs->figures_on != NULL) ? (cbs->figures_on(cbs->ctx) ? 1 : 0) : 1;
    ui->list_h = (cbs->set_figures != NULL) ? (RA_LIB_FOOTER_Y - RA_LIB_LIST_Y) : RA_LIB_LIST_H;

    /* Paint the parent with paper too so the window edge matches. */
    lv_obj_set_style_bg_color(parent, COL_HEX(COL_PAPER), 0);
    lv_obj_set_style_bg_opa(parent, LV_OPA_COVER, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);

    ui->root = mk_box(parent, 0, 0, RA_LIB_W, RA_LIB_H, COL_PAPER, LV_OPA_COVER, 0);

    /* Header y 0..56: "Library" 20 px ink at (16,14) and a right-aligned
     * 14 px soft count; whitespace separates the list, no rule line. */
    ui->title_label = mk_label(ui->root, 16, 14, 96, 26, "Library",   /* Vibes Bold 20: 7 x 13 px */
                               ra_font_head, COL_INK,
                               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ui->count_label = mk_label(ui->root, 112, 21, 112, 18, "",
                               ra_font_ui, COL_INK_SOFT,
                               LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    lv_obj_add_flag(ui->count_label, LV_OBJ_FLAG_HIDDEN);
    ui->header_line = NULL;

    /* Theme toggle: the header's second column ("Library" | "Dark"). A plain
     * text target (no pill, no border), 96x40, label right-aligned at x=224.
     * It names the theme a tap switches to. With a toggle the book count
     * leaves the header so the bar keeps exactly two columns. */
    if(ui->cbs.set_theme != NULL) {
        lv_obj_t *b = lv_button_create(ui->root);
        lv_obj_remove_style_all(b);
        strip_scroll(b);
        lv_obj_set_pos(b, RA_LIB_THEME_X, RA_LIB_THEME_Y);
        lv_obj_set_size(b, RA_LIB_THEME_W, RA_LIB_THEME_H);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(b, COL_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_radius(b, 0, 0);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_set_style_pad_all(b, 0, 0);
        lv_obj_add_event_cb(b, theme_btn_cb, LV_EVENT_CLICKED, ui);
        ui->theme_btn = b;
        ui->theme_label = mk_label(b, 0, 12, RA_LIB_THEME_W - 16, 18, theme_btn_text(),
                                   ra_font_ui, COL_ACCENT,
                                   LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_RIGHT);
    }

    /* Scrollable list area y 61..432 (body children are added on refresh). */
    /* Optional bottom bar (F2): one text column, "Figures: On" / "Off". */
    if(ui->cbs.set_figures != NULL) {
        ui->footer = mk_box(ui->root, 0, RA_LIB_FOOTER_Y, RA_LIB_W, RA_LIB_FOOTER_H,
                            COL_PAPER, LV_OPA_COVER, 0);
        lv_obj_t *b = lv_button_create(ui->footer);
        lv_obj_remove_style_all(b);
        strip_scroll(b);
        lv_obj_set_pos(b, 0, 0);
        lv_obj_set_size(b, RA_LIB_FOOTER_W, RA_LIB_FOOTER_H);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(b, COL_HEX(COL_PAPER_HOVER), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_radius(b, 0, 0);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_set_style_pad_all(b, 0, 0);
        lv_obj_add_event_cb(b, figures_btn_cb, LV_EVENT_CLICKED, ui);
        ui->figures_btn = b;
        ui->figures_label = mk_label(b, 16, 13, RA_LIB_FOOTER_W - 16, 18, figures_btn_text(ui),
                                     ra_font_ui, COL_ACCENT,
                                     LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    }

    ui->list = mk_box(ui->root, 0, RA_LIB_LIST_Y, RA_LIB_W, ui->list_h,
                      COL_PAPER, LV_OPA_COVER, 0);
    lv_obj_add_flag(ui->list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ui->list, LV_DIR_VER);
    /* 2 px COL_TRACK indicator only while the list is being scrolled. */
    lv_obj_set_scrollbar_mode(ui->list, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_style_width(ui->list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(ui->list, COL_HEX(COL_TRACK), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(ui->list, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(ui->list, 1, LV_PART_SCROLLBAR);

    /* Transient notice overlay (top layer, hidden until set_notice). */
    ui->toast = mk_box(ui->root, 60, ui->footer ? RA_LIB_FOOTER_Y - RA_LIB_TOAST_H - 8 : RA_LIB_TOAST_Y, 120, RA_LIB_TOAST_H,
                       COL_TOAST_BG, LV_OPA_90, 10);
    ui->toast_label = mk_label(ui->toast, 8, 7, 104, 18, "",
                               ra_font_ui, COL_TOAST_INK,
                               LV_LABEL_LONG_MODE_DOTS, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);

    ui->notice_timer = lv_timer_create(notice_timer_cb, RA_LIB_NOTICE_MS, ui);
    if(ui->notice_timer != NULL) lv_timer_pause(ui->notice_timer);

    ra_library_refresh(ui);
    return ui;
}

void ra_library_destroy(ra_library_t *ui)
{
    if(ui == NULL) return;
    if(ui->notice_timer != NULL) {
        lv_timer_delete(ui->notice_timer);
        ui->notice_timer = NULL;
    }
    if(ui->root != NULL) {
        lv_obj_delete(ui->root);
        ui->root = NULL;
    }
    lv_free(ui);
}

void ra_library_refresh(ra_library_t *ui)
{
    if(ui == NULL || ui->root == NULL) return;

    int n = read_count(ui);

    /* One-time restyle when the global theme changed since the last paint. */
    if(ui->pal != ra_theme()) {
        ra_library_apply_theme(ui);
        return;
    }
    if(ui->fam != ra_font_family_get()) {
        ra_library_apply_fonts(ui);
        return;
    }

    /* Header count: "1 book" / "3 books"; hidden for the empty state and
     * whenever the theme toggle holds the header's second column. */
    if(n <= 0 || ui->theme_btn != NULL) {
        lv_label_set_text(ui->count_label, "");
        lv_obj_add_flag(ui->count_label, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        char buf[24];
        lv_snprintf(buf, sizeof(buf), "%d book%s", n, (n == 1) ? "" : "s");
        lv_label_set_text(ui->count_label, buf);
        lv_obj_remove_flag(ui->count_label, LV_OBJ_FLAG_HIDDEN);
    }

    int want = (n <= 0) ? RA_LIB_MODE_EMPTY
                        : ((n == 1) ? RA_LIB_MODE_HERO : RA_LIB_MODE_ROWS);
    if(want != ui->mode) {
        clear_body(ui);
        ui->mode = want;
        if(ui->list != NULL) {
            lv_obj_scroll_to_y(ui->list, 0, LV_ANIM_OFF);
            if(want == RA_LIB_MODE_ROWS) lv_obj_add_flag(ui->list, LV_OBJ_FLAG_SCROLLABLE);
            else lv_obj_remove_flag(ui->list, LV_OBJ_FLAG_SCROLLABLE);
        }
        if(want == RA_LIB_MODE_EMPTY) build_empty(ui);
        else if(want == RA_LIB_MODE_HERO) build_hero(ui);
        else build_rows(ui);
    }

    if(want == RA_LIB_MODE_HERO) {
        update_hero(ui);
    }
    else if(want == RA_LIB_MODE_ROWS) {
        ensure_rows(ui, n);
        for(int i = 0; i < n; i++) update_row(ui, i);
        update_footnote(ui, n);
    }
}

void ra_library_show(ra_library_t *ui, int visible)
{
    if(ui == NULL || ui->root == NULL) return;
    if(visible) {
        int was_hidden = !ui->visible;
        lv_obj_remove_flag(ui->root, LV_OBJ_FLAG_HIDDEN);
        ui->visible = 1;
        /* Every Library entry starts at the top of the list. */
        if(was_hidden && ui->list != NULL) lv_obj_scroll_to_y(ui->list, 0, LV_ANIM_OFF);
    }
    else {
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

    /* Size the tinted box to the text, clamped to 80..224 px, centred. */
    lv_point_t sz;
    sz.x = 0;
    sz.y = 0;
    lv_text_get_size(&sz, ui->notice, ra_font_ui, 0, 0,
                     LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    int w = (int)sz.x + 28;
    if(w < 80) w = 80;
    if(w > RA_LIB_W - 16) w = RA_LIB_W - 16;
    lv_obj_set_pos(ui->toast, (RA_LIB_W - w) / 2,
                   ui->footer ? RA_LIB_FOOTER_Y - RA_LIB_TOAST_H - 8 : RA_LIB_TOAST_Y);
    lv_obj_set_width(ui->toast, w);
    lv_obj_set_pos(ui->toast_label, 8, 7);
    lv_obj_set_size(ui->toast_label, w - 16, lv_font_get_line_height(ra_font_ui));
    lv_obj_remove_flag(ui->toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(ui->toast, -1);

    if(ui->notice_timer != NULL) {
        lv_timer_reset(ui->notice_timer);
        lv_timer_resume(ui->notice_timer);
    }
}

lv_obj_t *ra_library_root(const ra_library_t *ui)
{
    return (ui != NULL) ? ui->root : NULL;
}

lv_obj_t *ra_library_row(const ra_library_t *ui, int i)
{
    if(ui == NULL) return NULL;
    if(ui->mode == RA_LIB_MODE_ROWS) {
        if(i < 0 || i >= ui->built_rows) return NULL;
        return ui->rows[i].row;
    }
    if(ui->mode == RA_LIB_MODE_HERO && i == 0) return ui->hero.cover;
    return NULL;
}

int ra_library_row_count(const ra_library_t *ui)
{
    if(ui == NULL) return 0;
    if(ui->mode == RA_LIB_MODE_HERO) return 1;
    if(ui->mode == RA_LIB_MODE_ROWS) return ui->built_rows;
    return 0;
}

lv_obj_t *ra_library_hero_cover(const ra_library_t *ui)
{
    if(ui == NULL || ui->mode != RA_LIB_MODE_HERO) return NULL;
    return ui->hero.cover;
}

/* Kept for existing callers: the filled primary button is gone, so the
 * tappable hero cover is the hero's action widget. */
lv_obj_t *ra_library_hero_button(const ra_library_t *ui)
{
    if(ui == NULL || ui->mode != RA_LIB_MODE_HERO) return NULL;
    return ui->hero.cover;
}

const char *ra_library_notice_text(const ra_library_t *ui)
{
    return (ui != NULL) ? ui->notice : "";
}

/* How far rectangle (x1,y1)-(x2,y2) sticks out of the bounds box, in px. */
static int over_rect(int x1, int y1, int x2, int y2,
                     int bx1, int by1, int bx2, int by2)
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

    /* Header labels must stay inside the 240x60 header band. */
    lv_obj_t *hdr[3] = { ui->title_label, ui->count_label, ui->theme_btn };
    for(int k = 0; k < 3; k++) {
        lv_obj_t *l = hdr[k];
        if(l == NULL) continue;
        if(k >= 1 && lv_obj_has_flag(l, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_area_t a;
        lv_obj_get_coords(l, &a);
        int over = over_rect((int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2,
                             0, 0, RA_LIB_W - 1, RA_LIB_HEADER_H - 1);
        if(over > worst) worst = over;
    }

    if(ui->mode == RA_LIB_MODE_ROWS) {
        for(int i = 0; i < ui->built_rows; i++) {
            lv_obj_t *row = ui->rows[i].row;
            if(row == NULL) continue;
            uint32_t cnt = lv_obj_get_child_count(row);
            for(uint32_t c = 0; c < cnt; c++) {
                lv_obj_t *ch = lv_obj_get_child(row, (int32_t)c);
                int x = (int)lv_obj_get_x(ch);
                int y = (int)lv_obj_get_y(ch);
                int w = (int)lv_obj_get_width(ch);
                int h = (int)lv_obj_get_height(ch);
                int over = over_rect(x, y, x + w - 1, y + h - 1,
                                     0, 0, RA_LIB_W - 1, RA_LIB_ROW_H - 1);
                if(over > worst) worst = over;
            }
        }
    }
    else if(ui->list != NULL) {
        /* Empty state and hero must stay on screen (scroll is disabled). */
        uint32_t cnt = lv_obj_get_child_count(ui->list);
        for(uint32_t c = 0; c < cnt; c++) {
            lv_obj_t *ch = lv_obj_get_child(ui->list, (int32_t)c);
            lv_area_t a;
            lv_obj_get_coords(ch, &a);
            int over = over_rect((int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2,
                                 0, 0, RA_LIB_W - 1, RA_LIB_LIST_Y + ui->list_h - 1);
            if(over > worst) worst = over;
        }
    }
    if(ui->figures_btn != NULL) {
        lv_area_t a;
        lv_obj_get_coords(ui->figures_label, &a);
        int over = over_rect((int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2,
                             0, RA_LIB_FOOTER_Y, RA_LIB_W - 1, RA_LIB_H - 1);
        if(over > worst) worst = over;
    }
    return worst;
}

static int count_objects(const lv_obj_t *obj)
{
    if(obj == NULL) return 0;
    int c = 1;
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) {
        c += count_objects(lv_obj_get_child(obj, (int32_t)i));
    }
    return c;
}

int ra_library_object_count(const ra_library_t *ui)
{
    return (ui != NULL) ? count_objects(ui->root) : 0;
}
