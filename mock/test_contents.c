/* Exercise real LVGL layout, scrolling and clicks without an SDL window. */
#include "ra_ui.h"
#include "ra_scroll.h"
#include "ra_transition.h"
#include "ra_library.h"
#include "ra_setpanel.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_widgets.h"
#include "ra_comp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>


static int count, current, selected;
static ra_chapter_t chapter;
static const char *lines[] = { "A light on the point." };

static int chapter_count(void *ctx) { (void)ctx; return count; }
static int current_chapter(void *ctx) { (void)ctx; return current; }
static void choose(void *ctx, int i) { (void)ctx; selected = i; }
static const char *title(void *ctx, int i)
{
    (void)ctx;
    static char text[32];
    assert(i >= 0 && i < count);
    snprintf(text, sizeof text, "Chapter %d", i + 1);
    return text;
}

static void check_book(int n)
{
    count = n;
    current = 0;
    ra_ui_callbacks_t callbacks = {
        .chapter_count = chapter_count, .current_chapter = current_chapter,
        .chapter_title = title, .switch_chapter = choose
    };
    ra_ui_open_opts_t opts = {
        .book_title = "Book", .chapter_id = "ch1", .audio_id = "main",
        .playing = 1, .start_following = 1
    };
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &callbacks);
    assert(ui && ra_ui_chapter_button_count(ui) == count);
    ra_ui_open_chapter(ui, &chapter, lines, NULL, &opts);
    ra_ui_set_drawer_open(ui, 1);
    lv_obj_t *list = lv_obj_get_parent(ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE));
    lv_obj_update_layout(list);
    unsigned children = lv_obj_get_child_count(list);
    assert(children <= 12);
    if(count == RA_MAX_CHAPTERS) {
        lv_obj_t *held = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE);
        assert(ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + count - 1) == NULL);
        lv_obj_add_state(held, LV_STATE_PRESSED);
        current = count - 1;
        ra_ui_refresh(ui);
        lv_obj_update_layout(list);
        assert(lv_obj_get_scroll_y(list) == 0);
        assert(ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE) == held);
        lv_obj_remove_state(held, LV_STATE_PRESSED);
        current = 0;
        ra_ui_refresh(ui);
    }
    for(int pass = 0; pass < 3; ++pass) {
        for(int k = 0; k < count; ++k) {
            int i = pass == 0 ? k : pass == 1 ? count - 1 - k : (k % 2 ? count - 1 - k/2 : k/2);
            lv_obj_scroll_to_y(list, RA_UI_CONTENTS_ROW_H * i, LV_ANIM_OFF);
            lv_obj_update_layout(list);
            assert(lv_obj_get_child_count(list) == children);
            lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + i);
            assert(row && lv_obj_is_visible(row));
            assert(lv_obj_get_y(row) == RA_UI_CONTENTS_ROW_H * i);
            assert(!strcmp(lv_label_get_text(lv_obj_get_child(row, RA_UI_CONTENTS_TITLE_CHILD)), title(NULL, i)));
            if(i != current) {
                selected = -1;
                lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
                assert(selected == i);
            }
        }
    }
    ra_ui_set_drawer_open(ui, 0);
    current = count - 1;
    ra_ui_set_drawer_open(ui, 1);
    lv_obj_update_layout(list);
    lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + current);
    assert(row && lv_obj_is_visible(row));
    lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
    assert(!ra_ui_drawer_open(ui));
    ra_ui_destroy(ui);
}

static int figure_total;
static int figure_count(void *ctx) { (void)ctx; return figure_total; }
static int figure_info(void *ctx, int k, ra_ui_figure_info_t *out)
{
    (void)ctx;
    assert(k >= 0 && k < figure_total);
    if(k == 5 || k == 17) return -1;  /* host omitted these entries */
    out->chapter = 0;
    out->number = k + 1;
    snprintf(out->caption, sizeof(out->caption), "Plate %d", k);
    return 0;
}

static void check_figure_window(void)
{
    count = 1;  /* Figures can overflow even when chapters do not. */
    current = 0;
    figure_total = RA_UI_MAX_FIGURES;
    ra_ui_callbacks_t cb = {
        .chapter_count = chapter_count, .current_chapter = current_chapter, .chapter_title = title,
        .figure_count = figure_count, .figure_info = figure_info, .open_book_figure = choose
    };
    ra_ui_open_opts_t opts = { .book_title = "Atlas", .chapter_id = "ch1", .audio_id = "main" };
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &cb);
    ra_ui_open_chapter(ui, &chapter, lines, NULL, &opts);
    ra_ui_set_drawer_open(ui, 1);
    int n = ra_ui_figure_row_count(ui);
    assert(n == figure_total - 2);
    lv_obj_t *first = ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0);
    lv_obj_t *list = lv_obj_get_parent(first);
    lv_obj_update_layout(list);
    int top = lv_obj_get_y(first);
    unsigned children = lv_obj_get_child_count(list);
    assert(children <= 14 && !ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0 + n - 1));
    for(int step = 0; step < n; step++) {
        int i = step % 2 ? step / 2 : n - 1 - step / 2;
        int k = i + (i >= 5) + (i >= 16);
        int y = top + i * RA_UI_BOOKMARK_ROW_H;
        lv_obj_scroll_to_y(list, y, LV_ANIM_OFF);
        lv_obj_update_layout(list);
        lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0 + i);
        assert(lv_obj_get_child_count(list) == children);
        assert(row && lv_obj_is_visible(row) && lv_obj_get_y(row) == y);
        char caption[32];
        snprintf(caption, sizeof caption, "Plate %d", k);
        assert(!strcmp(lv_label_get_text(lv_obj_get_child(row, 1)), caption));
        selected = -1;
        lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
        assert(selected == k);
    }
    figure_total = 2;
    ra_ui_figures_changed(ui);
    lv_obj_update_layout(list);
    assert(ra_ui_figure_row_count(ui) == 2);
    assert(lv_obj_get_scroll_y(list) == 0 && lv_obj_get_scroll_bottom(list) <= 0);
    assert(!ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0 + 2));
    ra_ui_destroy(ui);
}

static int taps, tapped_ms, figures;
static void seek(void *ctx, int32_t ms) { (void)ctx; taps++; tapped_ms = ms; }
static void open_figure(void *ctx, int slot, int sentence)
{
    assert(slot == 2 && sentence == (ctx ? 0 : 1));
    figures++;
}

/* A point on sentence s's first glyph run in view (paragraph flow). */
static int run_xy(ra_ui_t *ui, int s, int *x, int *y)
{
    lv_area_t r[8];
    int n = ra_ui_sentence_runs(ui, s, r, 8);
    if(n <= 0) return 0;
    *x = (r[0].x1 + r[0].x2) / 2;
    *y = (r[0].y1 + r[0].y2) / 2;
    return 1;
}

static int shown_is(ra_ui_t *ui, int s, const char *text)
{
    static char buf[8192];
    return ra_ui_sentence_shown(ui, s, buf, (int)sizeof buf) >= 1 && !strcmp(buf, text);
}

static void check_rows(void)
{
    const char *text[] = {"One.", "Two.", "Three.", "Four.", "Five."};
    const uint8_t para[] = {0, 0, 1, 0, 0};
    ra_ui_callbacks_t callbacks = {.seek = seek, .open_figure = open_figure};
    ra_ui_open_opts_t opts = {
        .book_title = "Book", .chapter_id = "ch1", .audio_id = "main",
        .playing = 1, .start_following = 1
    };
    assert(ra_chapter_init(&chapter, "ch1", "Title", "main", 5000, 0, 5000) == 0);
    for(int i = 0; i < 5; i++) {
        assert(ra_chapter_add_sentence(&chapter, text[i]) == i);
        assert(ra_chapter_add_cue(&chapter, chapter.text_id[i], 1000*i, 1000*(i+1), RA_CUE_TEXT) == i);
    }
    assert(!ra_chapter_finish(&chapter));
    /* No layout pass by the host: the reader measures the rows itself. */
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &callbacks);
    assert(ui);
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    lv_obj_update_layout(lv_screen_active());
    assert(ra_ui_sentence_widget_count(ui) == 5 && ra_ui_scroll_max(ui) == 0);
    /* Paragraph flow: the sentences of a paragraph run together on shared
     * lines; the next paragraph starts a line of its own, below a gap and
     * the paragraph spacing. */
    lv_obj_t *w[5];
    lv_area_t run[5];
    for(int s = 0; s < 5; s++) {
        w[s] = ra_ui_sentence_widget(ui, s);
        assert(w[s] && lv_obj_is_visible(w[s]) && shown_is(ui, s, text[s]));
        assert(ra_ui_sentence_runs(ui, s, &run[s], 1) == 1);
    }
    assert(w[0] == w[1] && w[2] == w[3] && w[3] == w[4] && w[1] != w[2]);
    assert(run[1].y1 == run[0].y1 && run[1].x1 > run[0].x2 && run[3].y1 == run[2].y1 && run[4].x1 > run[3].x2);
    assert(ra_ui_row_top(ui, 1) == ra_ui_row_top(ui, 0) && ra_ui_row_top(ui, 4) == ra_ui_row_top(ui, 2));
    assert(ra_ui_row_top(ui, 2) >= ra_ui_row_top(ui, 0) + ra_ui_row_height(ui, 0) + RA_UI_SENT_GAP);
    lv_area_t c0, c2;
    lv_obj_get_coords(w[0], &c0);
    lv_obj_get_coords(w[2], &c2);
    assert(c0.y1 == RA_UI_TEXT_COL_Y + ra_ui_row_top(ui, 0) && c2.y1 == RA_UI_TEXT_COL_Y + ra_ui_row_top(ui, 2));
    assert(run[0].y1 - c0.y1 == RA_UI_SENT_PAD_V);
    assert(run[2].y1 - c2.y1 == RA_UI_SENT_PAD_V + RA_UI_PARA_EXTRA);
    int objects = ra_ui_row_objects(ui);
    for(int i = 0; i < 20; ++i) {
        ra_ui_update(ui, "main", 2100, 1);
        assert(ra_ui_highlighted_sentence(ui) == 2 && ra_ui_sentence_widget(ui, 2) == w[2]);
        ra_theme_set(i % 2 ? RA_THEME_LIGHT : RA_THEME_DARK);
        ra_ui_refresh(ui);
        ra_ui_update(ui, "main", 3100, 1);
        assert(ra_ui_sentence_widget(ui, 4) == w[4] && ra_ui_highlighted_sentence(ui) == 3);
        /* The tint covers exactly the spoken sentence's run. */
        uint32_t tint, ink;
        assert(ra_ui_sentence_look(ui, 4, &tint, &ink, NULL) && tint == RA_UI_NO_TINT && ink == ra_theme()->ink_body);
        assert(ra_ui_sentence_look(ui, 3, &tint, &ink, NULL) && tint == ra_theme()->mark_tint && ink == ra_theme()->mark_ink);
        assert(ra_ui_sentence_look(ui, 2, &tint, &ink, NULL) && tint == RA_UI_NO_TINT && ink == ra_theme()->ink_body);
        assert(!ra_ui_layout_overflow_px(ui));
        /* A tap on a glyph seeks its sentence, even mid-line. */
        int x, y;
        assert(run_xy(ui, 4, &x, &y) && ra_ui_column_hit_xy(ui, x, y) == 4);
        assert(ra_ui_on_column_tap_xy(ui, x, y) == 4);
        assert(taps == i+1 && tapped_ms == 4000);
        ra_ui_update(ui, "main", 0, 1);
        assert(ra_ui_sentence_widget(ui, 0) == w[0] && ra_ui_scroll_y(ui) == 0);
    }
    assert(ra_ui_row_objects(ui) == objects);
    /* A marker row (figure icon) is a block of its own with its own action,
     * even at the same index. */
    const uint8_t markers[] = {0, 3, 0, 0, 0};
    opts.figure_slot = markers;
    for(int i = 0; i < 12; ++i) {
        opts.figure_slot = i % 2 ? NULL : markers;
        assert(!ra_ui_paginate_with_figures(&chapter, text, para, opts.figure_slot, NULL));   /* as a host does */
        ra_ui_open_chapter(ui, &chapter, text, para, &opts);
        lv_obj_update_layout(lv_screen_active());
        lv_obj_t *second = ra_ui_sentence_widget(ui, 1);
        assert(second);
        if(i % 2) {
            assert(ra_ui_figure_slot(ui, 1) == -1 && shown_is(ui, 1, text[1]));
            uint32_t tint, ink;
            assert(ra_ui_sentence_look(ui, 1, &tint, &ink, NULL) && ink == ra_theme()->ink_body);
        }
        else {
            assert(lv_obj_get_child_count(second) == 2 && ra_ui_row_height(ui, 1) == RA_UI_FIG_ROW_H);
            assert(lv_obj_get_style_pad_left(second, 0) == RA_UI_SENT_PAD_H + RA_UI_FIG_ICON_W);
            assert(lv_color_eq(lv_obj_get_style_text_color(second, 0), lv_color_hex(ra_theme()->accent)));
            assert(lv_color_eq(lv_obj_get_style_image_recolor(lv_obj_get_child(second, 0), 0),
                               lv_color_hex(ra_theme()->accent)));
            /* The block splits the paragraph: 0 above it, 2.. below. */
            assert(ra_ui_row_top(ui, 1) >= ra_ui_row_top(ui, 0) + ra_ui_row_height(ui, 0));
            assert(ra_ui_row_top(ui, 2) >= ra_ui_row_top(ui, 1) + ra_ui_row_height(ui, 1));
        }
        assert(!ra_ui_layout_overflow_px(ui));
        ra_theme_set(i % 2 ? RA_THEME_LIGHT : RA_THEME_DARK);
        ra_ui_refresh(ui);
    }
    opts.figure_slot = markers;
    assert(!ra_ui_paginate_with_figures(&chapter, text, para, markers, NULL));
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    lv_obj_send_event(ra_ui_sentence_widget(ui, 1), LV_EVENT_CLICKED, NULL);
    assert(figures == 1 && taps == 20);
    opts.figure_slot = NULL;
    assert(!ra_ui_paginate(&chapter, text, para, NULL));
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    lv_obj_update_layout(lv_screen_active());
    lv_obj_t *second = ra_ui_sentence_widget(ui, 1);
    assert(second && lv_obj_get_child_count(second) == 0);
    int x, y;
    assert(run_xy(ui, 1, &x, &y) && ra_ui_on_column_tap_xy(ui, x, y) == 1);
    assert(figures == 1 && taps == 21 && tapped_ms == 1000);
    /* A hold bookmarks the sentence under the finger. */
    int marks = ra_ui_bookmark_count(ui);
    ra_ui_on_hold_sentence(ui, ra_ui_column_hit_xy(ui, x, y));
    assert(ra_ui_bookmark_count(ui) == marks + 1);
    ra_theme_set(RA_THEME_LIGHT);
    ra_ui_destroy(ui);
}

/* A registered figure is one 44 px row: icon, "Figure 5 · " and as much
 * of a long caption as fits one line, then a chevron. A literal prefix in
 * a sentence has neither the icon nor a figure tap; its long text is one
 * tall row the column scrolls through. */
static void check_caption(int family, int illustrated)
{
    ra_font_family_set(family);
    char tall[4096] = "[Figure 5] ";
    for(int i = 0; i < 65; i++) strcat(tall, "Café lights and rain — 80% at dawn. ");
    const char *text[] = {tall, "End."};
    const uint8_t slots[] = {3, 0};
    assert(!ra_chapter_init(&chapter, "ch1", "Title", "main", 1000, 0, 1000));
    assert(ra_chapter_add_sentence(&chapter, text[0]) == 0);
    assert(ra_chapter_add_sentence(&chapter, text[1]) == 1);
    assert(ra_chapter_add_cue(&chapter, chapter.text_id[1], 0, 1000, RA_CUE_TEXT) == 0);
    assert(!ra_chapter_finish(&chapter));
    const uint8_t *markers = illustrated ? slots : NULL;
    assert(!ra_ui_paginate_with_figures(&chapter, text, NULL, markers, NULL));
    ra_ui_callbacks_t cb = {.open_figure = open_figure, .ctx = &chapter};
    ra_ui_open_opts_t opts = {.book_title = "Book", .chapter_id = "ch1",
                              .audio_id = "main", .figure_slot = markers};
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &cb);
    ra_ui_open_chapter(ui, &chapter, text, NULL, &opts);
    if(illustrated) {
        assert(chapter.sentence_page[0] == 0 && chapter.sentence_page[1] == 0);
        lv_obj_t *label = ra_ui_sentence_widget(ui, 0);
        assert(label);
        lv_obj_update_layout(label);
        assert(lv_obj_get_height(label) == RA_UI_FIG_ROW_H && lv_obj_get_child_count(label) == 2);
        const char *t = lv_label_get_text(label);
        assert(!strncmp(t, "Figure 5 \xC2\xB7 Caf", 15) && strstr(t, "\xE2\x80\xA6"));
        lv_obj_t *icon = lv_obj_get_child(label, 0);
        assert(icon && lv_obj_is_visible(icon) && lv_image_get_src(icon) == ra_icon(RA_ICON_FIGURE, 16));
        assert(lv_image_get_src(lv_obj_get_child(label, 1)) == ra_icon(RA_ICON_CHEVRON_RIGHT, 16));
        int before = figures;
        lv_obj_send_event(label, LV_EVENT_CLICKED, NULL);
        assert(figures == before + 1 && !ra_ui_layout_overflow_px(ui));
        ra_ui_destroy(ui);
        return;
    }
    /* One tall row, whole text, scrolled through a screen at a time. */
    int h = ra_ui_row_height(ui, 0);
    assert(h > 5 * RA_UI_TEXT_COL_H && ra_ui_scroll_max(ui) > 4 * RA_UI_TEXT_COL_H);
    int screens = 0;
    while(ra_ui_scroll_y(ui) + RA_UI_TEXT_COL_H < h) {
        lv_obj_t *label = ra_ui_sentence_widget(ui, 0);
        lv_obj_update_layout(lv_screen_active());
        lv_area_t rr[32];
        /* Paragraph flow: lines of its text fill the view (no icon). */
        assert(label && !lv_obj_get_child_count(label) && ra_ui_sentence_runs(ui, 0, rr, 32) >= 10);
        assert(ra_ui_live_rows(ui) == ra_ui_live_lines(ui) && !ra_ui_layout_overflow_px(ui));
        assert(ra_ui_browse(ui, 1));
        screens++;
    }
    assert(screens > 4 && ra_ui_sentence_widget(ui, 1));
    ra_ui_destroy(ui);
}

static unsigned yields;
static void count_yield(void) { yields++; }

static void check_line_count(int family)
{
    ra_font_family_set(family);
    static char long_item[65536];
    const char phrase[] = "Café lights — the rain, then sun. ";
    size_t len = 0;
    while(len + sizeof phrase < sizeof long_item) {
        memcpy(long_item + len, phrase, sizeof phrase);
        len += sizeof phrase - 1;
    }
    const char *cases[] = {"A", "B\n", "C\r", "D\n\nE", "Wide W / slim i", long_item};
    int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
    int padding = 2 * RA_UI_SENT_PAD_V;
    assert(!ra_chapter_init(&chapter, "ch1", "Title", "main", 1000, 0, 1000));
    assert(ra_chapter_add_sentence(&chapter, "A") == 0);
    ra_w_set_yield(count_yield);
    for(unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        lv_point_t size;
        lv_text_get_size(&size, cases[i], ra_font_body, 0, RA_UI_TEXT_LINE_SPACE,
                         RA_UI_SENT_TEXT_W, LV_TEXT_FLAG_NONE);
        int rows = (size.y + RA_UI_TEXT_LINE_SPACE) / pitch;
        /* Paragraph flow lays out lines with lv_text_get_next_line: a
         * trailing line break opens no empty line after it. */
        size_t cl = strlen(cases[i]);
        if(cl > 1 && (cases[i][cl - 1] == '\n' || cases[i][cl - 1] == '\r')) rows--;
        int height = 0;
        yields = 0;
        assert(!ra_ui_paginate(&chapter, &cases[i], NULL, &height));
        /* F12 + paragraph flow: the sentence's box is its lines' whole
         * height; a sentence longer than a page runs on over pages (each
         * turning at its share of the sentence, F10). */
        int want = rows * pitch - RA_UI_TEXT_LINE_SPACE + padding;
        assert(chapter.sentence_h[0] == (uint32_t)want);
        if(cases[i] != long_item) {
            assert(chapter.page_count == 1 && height == want + RA_UI_SENT_GAP);   /* the gap under a block is its last item's */
            assert(yields == 0);
            continue;
        }
        assert(chapter.page_count > 1 && height <= RA_UI_PAGE_BUDGET + RA_UI_SENT_GAP);
        for(int pg = 1; pg < chapter.page_count; pg++) assert(chapter.page_offset[pg] > 0 && chapter.page_frac[pg] > 0);
        assert(yields >= 10);
        int count = chapter.page_count;
        chapter.page_count = 2;
        chapter.sentence_page[0] = 1;
        ra_pagination_t pending = {0};
        unsigned steps = 0;
        int rc;
        while((rc = ra_ui_paginate_step(&chapter, &cases[i], NULL, &pending)) > 0) {
            assert(chapter.page_count == 2 && chapter.sentence_page[0] == 1);
            assert(pending.sentence == 0 && pending.byte_offset > 0);
            assert(++steps <= yields);
        }
        assert(!rc && steps == yields && pending.max_px == height);
        assert(chapter.page_count == count && !chapter.sentence_page[0]);
    }
    ra_w_set_yield(NULL);
}

/* F12: a sentence taller than the view is one row. Follow tracks its
 * spoken line (its cue's elapsed share of the row) in the upper part of
 * the view; it is hit, highlighted, seeks to its start and bookmarks once
 * wherever it is scrolled; a font change keeps the reader on it. */
static void check_tall(int family)
{
    ra_font_family_set(family);
    char tall[4096] = "", solid[1201];
    for(int i = 0; i < 25; i++) strcat(tall, "Café lights — a 50% chance of rain, then sun. ");
    memset(solid, 'W', sizeof solid - 1);
    solid[sizeof solid - 1] = 0;
    const char *text[] = {"Before.", tall, solid, "After."};
    const uint8_t para[] = {0, 1, 0, 1};
    assert(!ra_chapter_init(&chapter, "ch1", "Title", "main", 4000, 0, 4000));
    for(int i = 0; i < 4; i++) {
        assert(ra_chapter_add_sentence(&chapter, text[i]) == i);
        assert(ra_chapter_add_cue(&chapter, chapter.text_id[i], i*1000, (i+1)*1000, RA_CUE_TEXT) == i);
    }
    assert(!ra_chapter_finish(&chapter));
    assert(!ra_ui_paginate(&chapter, text, para, NULL));
    ra_ui_callbacks_t cb = {.seek = seek};
    ra_ui_open_opts_t opts = {
        .book_title = "Book", .chapter_id = "ch1", .audio_id = "main",
        .playing = 1, .start_following = 1
    };
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &cb);
    ra_settings_t set;
    ra_settings_defaults(&set);
    set.theme = ra_theme_get();
    set.font = family;
    set.transitions = RA_TRANS_INSTANT;     /* follow jumps: no timers in this test */
    ra_ui_set_settings(ui, &set);
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    for(int s = 1; s <= 2; s++) {
        int h = ra_ui_row_height(ui, s);
        assert(h > RA_UI_TEXT_COL_H);
        ra_ui_update(ui, "main", s*1000 + 1, 1);
        assert(ra_ui_highlighted_sentence(ui) == s);
        int32_t prev = ra_ui_scroll_y(ui);
        assert(ra_ui_row_top(ui, s) - prev >= 0 && ra_ui_row_top(ui, s) - prev <= RA_UI_FOLLOW_ZONE);
        for(int ms = 50; ms < 1000; ms += 50) {
            ra_ui_update(ui, "main", s*1000 + ms, 1);
            int32_t y = ra_ui_scroll_y(ui);
            /* The spoken line: the one holding the spoken word (inside a
             * word longer than a line, its time share of the word). */
            int32_t now = s*1000 + ms;
            int w = ra_word_at(&chapter, s, text[s], now);
            uint32_t b0 = 0, b1 = 0;
            assert(w >= 0 && ra_word_span(text[s], w, &b0, &b1));
            int32_t t0 = ra_word_start_ms(&chapter, s, text[s], w), t1 = ra_word_start_ms(&chapter, s, text[s], w + 1);
            if(t1 <= t0) t1 = (s+1)*1000;
            uint32_t b = b0 + (uint32_t)((uint64_t)(b1 - b0) * (uint32_t)(now - t0 > t1 - t0 ? t1 - t0 : now - t0) / (uint32_t)(t1 - t0));
            int bx = 0, base = 0;
            lv_obj_update_layout(lv_screen_active());
            int on = ra_ui_sentence_byte_xy(ui, s, b, &bx, &base);
            int32_t line = base - RA_UI_TEXT_COL_Y;
            assert(y >= prev && ra_ui_highlighted_sentence(ui) == s);
            /* In view, in its upper two thirds, unless the column is at
             * its end. */
            assert(on && line >= 0 && (line <= 2 * RA_UI_TEXT_COL_H / 3 + lv_font_get_line_height(ra_font_body) ||
                                       (y == ra_ui_scroll_max(ui) && line < RA_UI_TEXT_COL_H)));
            prev = y;
        }
        assert(prev > ra_ui_row_top(ui, s));
        /* Hit anywhere in view, seek to the start, one bookmark. */
        for(int k = 0; k < 3; k++) {
            ra_ui_scroll_to(ui, ra_ui_row_top(ui, s) + k * (h - RA_UI_TEXT_COL_H) / 2);
            lv_obj_t *row = ra_ui_sentence_widget(ui, s);
            assert(row);
            lv_obj_update_layout(lv_screen_active());
            lv_area_t rr[32];
            assert(lv_obj_is_visible(row) && ra_ui_sentence_runs(ui, s, rr, 32) > 0);
            assert(!ra_ui_layout_overflow_px(ui) && ra_ui_highlighted_sentence(ui) == s);
            int y = RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H / 2;
            assert(ra_ui_column_hit(ui, y) == s);
            int before = taps;
            assert(ra_ui_on_column_tap(ui, y) == s);
            assert(taps == before + 1 && tapped_ms == s*1000);
            int marks = ra_ui_bookmark_count(ui);
            ra_ui_on_hold_sentence(ui, s);
            /* a hold toggles: added, removed (Undo offered), added again */
            assert(ra_ui_bookmark_count(ui) == (k % 2 ? marks - 1 : marks + 1));
            assert(ra_ui_undo_active(ui) == (k % 2));
        }
        ra_ui_follow(ui);
    }
    ra_ui_update(ui, "main", 3200, 1);
    assert(ra_ui_highlighted_sentence(ui) == 3 && ra_ui_scroll_y(ui) == ra_ui_scroll_max(ui));
    lv_obj_update_layout(lv_screen_active());
    assert(shown_is(ui, 3, text[3]));
    ra_ui_browse(ui, -1);
    assert(ra_ui_sentence_widget(ui, 2) && !ra_ui_layout_overflow_px(ui));
    int anchor = ra_ui_first_visible(ui);
    lv_obj_update_layout(lv_screen_active());
    int top_s = ra_ui_column_hit_xy(ui, -1, RA_UI_TEXT_COL_Y + 1);
    lv_display_t *display = lv_display_get_default();
    assert(lv_display_is_invalidation_enabled(display));
    if(family == RA_FONT_INTER) lv_display_enable_invalidation(display, false);
    ra_font_family_set(family == RA_FONT_VIBES ? RA_FONT_INTER : RA_FONT_VIBES);
    ra_ui_refresh(ui);
    if(family == RA_FONT_INTER) {
        assert(!lv_display_is_invalidation_enabled(display));
        lv_display_enable_invalidation(display, true);
    }
    assert(lv_display_is_invalidation_enabled(display));
    /* Paragraph flow: the first line in view is kept by its text (its
     * sentence and byte map to its line in the new layout), so the first
     * sentence in view and the one at the top stay (unless the new
     * column's end clamps it). */
    int32_t now_y = ra_ui_scroll_y(ui);
    lv_obj_update_layout(lv_screen_active());
    if(now_y < ra_ui_scroll_max(ui)) assert(ra_ui_first_visible(ui) == anchor && ra_ui_column_hit_xy(ui, -1, RA_UI_TEXT_COL_Y + 1) == top_s);
    else assert(ra_ui_row_in_view(ui, anchor) || ra_ui_row_top(ui, anchor) < now_y);
    assert(ra_ui_sentence_widget(ui, 2) && !ra_ui_layout_overflow_px(ui));
    ra_ui_destroy(ui);
}

/* F12: a long chapter is one column. Scrolled through end to end in both
 * fonts and themes, exactly the rows in view are bound (never more than
 * RA_UI_MAX_LIVE_ROWS labels), each at its measured top with the whole
 * sentence, rows abut with one gap, nothing overflows, a figure row stays
 * 44 px, and the position bar and percent track the scroll. */
static void check_column(int family, int theme)
{
    ra_font_family_set(family);
    ra_theme_set(theme);
    static const char *pool[] = {
        "Yes.",
        "The keeper climbed the stairs, counting each worn step as she went.",
        "Below, the harbour lay still; above, the gulls wheeled and cried over the rocks.",
        "She trimmed the wick.",
        "When the wind rose after midnight, the old tower hummed like a struck bell, and every window rattled in its lead.",
        "Nobody answered.",
        "Far out, a single boat was turning for home, its lantern swinging low over the black water.",
    };
    enum { N = 300 };
    static const char *text[N];
    static uint8_t para[N], figs[N];
    char figtext[] = "[Figure 1] The tower at dusk.";
    assert(!ra_chapter_init(&chapter, "ch1", "Title", "main", N * 1000, 0, N * 1000));
    for(int i = 0; i < N; i++) {
        static char buf[N][160];
        snprintf(buf[i], sizeof buf[i], "%s %d", pool[(i * 5) % 7], i);
        text[i] = buf[i];
        para[i] = i % 6 == 0;
        figs[i] = 0;
    }
    text[20] = figtext;
    figs[20] = 1;
    for(int i = 0; i < N; i++) assert(ra_chapter_add_sentence(&chapter, text[i]) == i);
    for(int i = 0; i < N; i++)
        if(!figs[i]) assert(ra_chapter_add_cue(&chapter, chapter.text_id[i], i*1000, (i+1)*1000, RA_CUE_TEXT) >= 0);
    assert(!ra_chapter_finish(&chapter));
    assert(!ra_ui_paginate_with_figures(&chapter, text, para, figs, NULL));
    assert(chapter.page_count >= 3);
    ra_ui_callbacks_t cb = {.seek = seek, .open_figure = open_figure};
    ra_ui_open_opts_t opts = {.book_title = "Book", .chapter_id = "ch1", .audio_id = "main", .figure_slot = figs};
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &cb);
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    assert(ra_ui_row_height(ui, 20) == RA_UI_FIG_ROW_H);
    /* Paragraph flow: a paragraph's sentences share lines (a sentence
     * starts on the line the one before it ends on, or the next one); a
     * paragraph starts below the one before by a gap. */
    for(int s = 1; s < N; s++) {
        int32_t prev_bot = ra_ui_row_top(ui, s - 1) + ra_ui_row_height(ui, s - 1);
        if(para[s] || figs[s] || figs[s - 1]) assert(ra_ui_row_top(ui, s) == prev_bot + RA_UI_SENT_GAP);
        else assert(ra_ui_row_top(ui, s) >= ra_ui_row_top(ui, s - 1) && ra_ui_row_top(ui, s) <= prev_bot);
    }
    {
        int32_t body = ra_ui_row_top(ui, N - 1) + ra_ui_row_height(ui, N - 1) + RA_UI_COL_PAD_V;
        assert(ra_ui_column_h(ui) == body + (body > RA_UI_PILL_FIELD ? RA_UI_COL_TAIL : 0));
    }
    static int seen[N];
    memset(seen, 0, sizeof seen);
    int steps = 0, last_pct = -1;
    lv_obj_t *bar = ra_ui_scrollbar(ui);
    int32_t bar_y = -1;
    for(int32_t y = 0;; y += 97) {
        ra_ui_scroll_to(ui, y);
        int32_t top = ra_ui_scroll_y(ui);
        int bound = 0;
        for(int s = 0; s < N; s++) {
            int32_t r0 = ra_ui_row_top(ui, s) - top, r1 = r0 + ra_ui_row_height(ui, s);
            int vis = r1 > 0 && r0 < RA_UI_TEXT_COL_H;
            lv_obj_t *w = ra_ui_sentence_widget(ui, s);
            /* (a line's item reaches over the gap under its block) */
            assert(!vis == !w || (w && r1 <= 0 && r1 > -RA_UI_SENT_GAP - 1));
            if(!w) continue;
            bound++;
            seen[s] = 1;
            lv_obj_update_layout(lv_screen_active());
            lv_area_t a;
            lv_obj_get_coords(w, &a);
            /* Its first line in view (a figure: its row) at its measured top. */
            if(figs[s] || r0 >= 0) assert(a.y1 == RA_UI_TEXT_COL_Y + r0);
            if(figs[s]) assert(lv_obj_get_height(w) == ra_ui_row_height(ui, s));
            else if(r0 >= 0 && r1 <= RA_UI_TEXT_COL_H) assert(shown_is(ui, s, text[s]));   /* whole in view: its exact text */
        }
        assert(bound == ra_ui_sentence_widget_count(ui) && bound >= 3);
        assert(ra_ui_line_objects(ui) <= RA_UI_MAX_LIVE_LINES && ra_ui_live_rows(ui) <= RA_UI_MAX_LIVE_ROWS + RA_UI_MAX_LIVE_LINES);
        assert(!ra_ui_layout_overflow_px(ui));
        int pct = ra_ui_scroll_percent(ui);
        assert(pct >= last_pct && strstr(ra_ui_position_text(ui), "%"));
        last_pct = pct;
        /* the scroll thumb shows only under a finger or a fling (selftest) */
        assert(!lv_obj_is_visible(bar) && ra_comp_scroll_thumb_opa(bar) == 0);
        (void)bar_y;
        steps++;
        if(top >= ra_ui_scroll_max(ui)) break;
    }
    for(int s = 0; s < N; s++) assert(seen[s]);
    assert(last_pct == 100 && ra_ui_live_rows_max(ui) <= RA_UI_MAX_LIVE_ROWS + RA_UI_MAX_LIVE_LINES);
    assert(ra_ui_row_objects(ui) <= RA_UI_MAX_LIVE_ROWS + RA_UI_MAX_LIVE_LINES);
    printf("column %s %s: %d rows, %d px, %d positions, at most %d row labels (pool %d)\n",
           family == RA_FONT_VIBES ? "vibes" : "inter", theme == RA_THEME_DARK ? "dark" : "light",
           N, (int)ra_ui_column_h(ui), steps, ra_ui_live_rows_max(ui), ra_ui_row_objects(ui));
    ra_ui_destroy(ui);
    ra_theme_set(RA_THEME_LIGHT);
}

static int lib_chapter, lib_playing, lib_progress, lib_reads, lib_other_reads, lib_invalidations;
static int lib_count(void *ctx) { return RA_LIB_MAX_BOOKS; }
static int lib_now(void *ctx, int *chapter, int *playing)
{
    *chapter = lib_chapter;
    *playing = lib_playing;
    return lib_progress < 1000 ? 0 : -1;
}
static int book_progress(void *ctx, int i) { return i ? -1 : lib_progress; }
static int book_status(void *ctx, int i)
{
    if(i) return RA_LIB_STATE_NEW;
    return lib_progress < 1000 ? RA_LIB_STATE_READING : RA_LIB_STATE_FINISHED;
}
static const char *book_title(void *ctx, int i)
{
    lib_reads++;
    if(i) lib_other_reads++;
    return "Book";
}
static void invalidated(lv_event_t *e) { lib_invalidations++; }

static int child_text(lv_obj_t *parent, const char *s)
{
    for(uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *obj = lv_obj_get_child(parent, i);
        if(lv_obj_check_type(obj, &lv_label_class) && !strcmp(lv_label_get_text(obj), s)) return 1;
    }
    return 0;
}

static void check_library_settings(void)
{
    lv_obj_t *screen = lv_screen_active();
    uint32_t children = lv_obj_get_child_count(screen);
    ra_trans_set_enabled(0);   /* F11b: Instant here; mock --selftest plays the slides */
    ra_ui_callbacks_t cb = {0};
    ra_ui_t *ui = ra_ui_create(screen, &cb);
    lv_obj_t *reader = ra_ui_root(ui);
    ra_setpanel_t *panel = ra_ui_settings_panel(ui);
    lv_obj_t *root = ra_setpanel_root(panel);
    assert(lv_obj_get_parent(root) == reader);
    ra_ui_show_library_settings(ui);
    assert(!ra_ui_settings_open(ui));  /* Only a hidden reader can lend it. */
    lv_obj_add_flag(reader, LV_OBJ_FLAG_HIDDEN);
    int original = ra_theme_get();
    for(int i = 0; i < 6; i++) {
        ra_ui_show_library_settings(ui);
        assert(ra_ui_settings_open(ui) && lv_obj_get_parent(root) == screen);
        lv_obj_update_layout(screen);
        assert(lv_obj_is_visible(root) && !lv_obj_is_visible(reader));
        int next = ra_theme_get() == RA_THEME_LIGHT ? RA_THEME_DARK : RA_THEME_LIGHT;
        lv_obj_send_event(ra_setpanel_segment(panel, next == RA_THEME_DARK ? 1 : 0), LV_EVENT_CLICKED, NULL);
        assert(ra_theme_get() == next && ra_ui_settings(ui)->theme == next);
        lv_obj_send_event(ra_setpanel_back(panel), LV_EVENT_CLICKED, NULL);
        assert(!ra_ui_settings_open(ui) && lv_obj_get_parent(root) == reader);
        assert(!lv_obj_is_visible(reader) && !lv_obj_is_visible(root));
    }
    assert(ra_theme_get() == original && ra_ui_settings_panel(ui) == panel);
    ra_ui_show_library_settings(ui);
    ra_ui_set_drawer_open(ui, 1);
    assert(lv_obj_get_parent(root) == reader && !ra_ui_settings_open(ui));
    ra_ui_set_drawer_open(ui, 0);
    lv_obj_remove_flag(reader, LV_OBJ_FLAG_HIDDEN);
    ra_ui_set_settings_open(ui, 1);
    lv_obj_update_layout(screen);
    assert(lv_obj_get_parent(root) == reader && lv_obj_is_visible(root));
    ra_ui_set_settings_open(ui, 0);
    lv_obj_add_flag(reader, LV_OBJ_FLAG_HIDDEN);
    ra_ui_show_library_settings(ui);
    ra_ui_destroy(ui);    /* Exit while the Library has the panel. */
    assert(lv_obj_get_child_count(screen) == children);
    ra_trans_set_enabled(1);
}

static void check_library_playback(lv_display_t *display)
{
    ra_library_cbs_t cb = {.book_count = lib_count, .book_title = book_title, .book_state = book_status,
                           .book_progress = book_progress, .now_reading = lib_now};
    lib_playing = 1;
    lib_progress = 125;
    ra_library_t *lib = ra_library_create(lv_screen_active(), &cb);
    lv_obj_t *now = ra_library_now_row(lib);
    lv_obj_t *row = ra_library_row(lib, 0);
    /* One row per book: the Now reading row is book 0's own row, marked. */
    assert(now && row && now == row && child_text(now, "Ch 1 · Playing"));
    lv_obj_update_layout(ra_library_root(lib));
    int objects = ra_library_object_count(lib);
    lv_display_add_event_cb(display, invalidated, LV_EVENT_INVALIDATE_AREA, NULL);
    lib_reads = lib_invalidations = 0;
    for(int i = 0; i < 1000; ++i) assert(!ra_library_update_playback(lib));
    assert(!lib_reads && !lib_invalidations);
    lib_chapter++;
    assert(ra_library_update_playback(lib) && child_text(now, "Ch 2 · Playing"));
    assert(!lib_reads && lib_invalidations > 0);
    lib_playing = 0;
    assert(ra_library_update_playback(lib) && child_text(now, "Ch 2 · Paused"));
    assert(!lib_reads);
    lib_progress = 510;
    assert(!ra_library_update_playback(lib) && child_text(row, "Ch 2 · Paused"));
    assert(!lib_reads);
    lib_invalidations = 0;
    lib_progress = 511;
    assert(!ra_library_update_playback(lib) && !lib_invalidations);
    assert(ra_library_row(lib, 0) == row && ra_library_now_row(lib) == now);
    assert(ra_library_object_count(lib) == objects && !ra_library_overflow_px(lib));
    ra_library_show(lib, 0);
    lib_playing = 1;
    assert(!ra_library_update_playback(lib) && child_text(now, "Ch 2 · Paused"));
    lib_other_reads = 0;
    ra_library_show_playback(lib);
    assert(child_text(now, "Ch 2 · Playing") && !lib_other_reads);
    lv_obj_add_state(now, LV_STATE_PRESSED);
    lib_progress = 1000;
    assert(!ra_library_update_playback(lib) && ra_library_now_row(lib) == now);
    lv_obj_remove_state(now, LV_STATE_PRESSED);
    assert(ra_library_update_playback(lib) && !ra_library_now_row(lib));
    assert(ra_library_row(lib, 0) == row && child_text(row, "Finished"));
    assert(!ra_library_update_playback(lib));
    assert(!ra_library_overflow_px(lib) && ra_library_row_count(lib) == RA_LIB_MAX_BOOKS);
    /* First entry during playback must make room for Now reading without
     * reading the other eleven books again. A regular show scans them. */
    assert(!lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN) && lv_obj_get_y(row) == 0);
    ra_library_show(lib, 0);
    lib_progress = 425;
    lib_other_reads = 0;
    ra_library_show_playback(lib);
    /* One row per book: the playing book's row is marked in the top slot
     * and the others keep theirs (book 0 already led the list). */
    assert(!lib_other_reads && ra_library_now_row(lib) == row);
    assert(!lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN) && lv_obj_get_y(row) == 0);
    assert(lv_obj_get_y(ra_library_row(lib, 1)) == 126);
    assert(lv_obj_get_y(ra_library_row(lib, 11)) == 11 * 126);
    ra_library_show(lib, 0);
    ra_library_show(lib, 1);
    assert(lib_other_reads && !ra_library_overflow_px(lib));
    lv_display_remove_event_cb_with_user_data(display, invalidated, NULL);
    ra_library_destroy(lib);
    puts("Library playback passed chapter, pause, progress, idle invalidations and EOF");
}

/* A short chapter can fit the old touch rectangle yet run under the
 * status pill. Its last line must still scroll entirely into view. */
static void check_readable_end(void)
{
    char labels[20][24];
    const char *text[20];
    uint8_t para[20];
    int checked = 0;
    for(int n = 8; n <= 20; n++) {
        ra_ui_callbacks_t callbacks = { .seek = seek };
        ra_ui_open_opts_t opts = { .book_title = "Book", .chapter_id = "ch1", .audio_id = "main" };
        assert(!ra_chapter_init(&chapter, "ch1", "Title", "main", n * 1000, 0, n * 1000));
        for(int i = 0; i < n; i++) {
            snprintf(labels[i], sizeof(labels[i]), "Whole line %d.", i);
            text[i] = labels[i];
            para[i] = 1;
            assert(ra_chapter_add_sentence(&chapter, text[i]) == i);
            assert(ra_chapter_add_cue(&chapter, chapter.text_id[i], 1000*i, 1000*(i+1), RA_CUE_TEXT) == i);
        }
        assert(!ra_chapter_finish(&chapter));
        ra_ui_t *ui = ra_ui_create(lv_screen_active(), &callbacks);
        assert(ui);
        ra_ui_open_chapter(ui, &chapter, text, para, &opts);
        int bottom = ra_ui_row_top(ui, n - 1) + ra_ui_row_height(ui, n - 1);
        if(bottom > RA_UI_PILL_FIELD && bottom < RA_UI_TEXT_COL_H) {
            assert(ra_ui_scroll_max(ui) > 0);
            ra_ui_scroll_to(ui, ra_ui_scroll_max(ui));
            assert(ra_ui_row_in_view(ui, n - 1));
            assert(bottom - ra_ui_scroll_y(ui) <= RA_UI_PILL_FIELD);
            checked++;
        }
        ra_ui_destroy(ui);
    }
    assert(checked > 0);
}

static void check_list_interrupt(void)
{
    ra_list_t list = {0};
    lv_obj_t *view = lv_obj_create(lv_screen_active());
    lv_obj_set_size(view, 200, 300);
    lv_obj_set_size(lv_obj_create(view), 130, 600);
    ra_list_init(&list, view, RA_PULL_NONE);
    lv_obj_update_layout(view);
    for(int bottom = 0; bottom <= 1; bottom++) {
        if(bottom) lv_obj_scroll_to_y(view, list.max, LV_ANIM_OFF);
        lv_point_t p = {100, 150};
        ra_list_input(&list, LV_EVENT_PRESSED, p);
        p.y += bottom ? -110 : 110;
        lv_tick_inc(16);
        assert(ra_list_input(&list, LV_EVENT_PRESSING, p));
        int outside = list.pos;
        assert(bottom ? outside > list.max : outside < 0);
        assert(ra_list_input(&list, LV_EVENT_PRESS_LOST, p));
        assert(list.timer && list.returning);
        /* A finger can catch the spring. Covering the list must instead
         * leave it in range when the covering panel comes back off. */
        ra_list_input(&list, LV_EVENT_PRESSED, p);
        assert(!list.timer && list.caught && list.pos == outside);
        ra_list_stop(&list);
        assert(!ra_list_busy(&list) && list.pos == (bottom ? list.max : 0));
        assert(lv_obj_get_scroll_y(view) == list.pos);
    }
    lv_obj_delete(view);
}

static void check_motion(void)
{
    ra_scroll_t s;
    ra_scroll_press(&s, 100, 350);
    lv_tick_inc(100);
    assert(ra_scroll_drag(&s, 300, 1000, true) == 150);
    for(int i = 1; i <= 5; i++) {
        lv_tick_inc(10);
        assert(ra_scroll_drag(&s, 300 - i * 8, 1000, true) == 150 + i * 8);
    }
    /* Only the last 50 ms contribute. A stationary hold before lift
     * yields neither a fling nor one more move on a stale UP coordinate. */
    assert(ra_scroll_release(&s, 190, 1000) && s.speed == 800 && s.pos_m == 190000);
    lv_tick_inc(16);
    assert(ra_scroll_lift_age(&s) == 16 && ra_scroll_release(&s, 190, 1000));
    int32_t first;
    assert(ra_scroll_coast(&s, ra_scroll_lift_age(&s), 1000, true, &first) && first > 190 && first < 204);
    for(int i = 0; i < 6; i++) {
        lv_tick_inc(10);
        assert(ra_scroll_drag(&s, 260, 1000, true) == 190);
    }
    assert(!ra_scroll_release(&s, 190, 1000));
    ra_scroll_press(&s, 0, 20);
    int32_t y = ra_scroll_drag(&s, 220, 1000, true);
    assert(y < 0 && y > -RA_UI_OVERSCROLL_MAX);
    assert(!ra_scroll_release(&s, y, 1000));
    ra_scroll_press(&s, y, 220);
    assert(ra_scroll_drag(&s, 220, 1000, true) == y);
    assert(ra_scroll_drag(&s, 230, 1000, false) == 0);
    ra_scroll_press(&s, 1000, 210);
    assert(ra_scroll_drag(&s, 10, 1000, true) == 1000 - y);
    int32_t end = 0;
    for(int step = 8; step <= 32; step *= 2) {
        ra_scroll_t coast = { .speed = 900, .pos_m = 100000 };
        int32_t pos = 100;
        for(int t = 0; t < 320; t += step) {
            int32_t v0 = coast.speed, y0 = pos;
            assert(ra_scroll_coast(&coast, step, 1000, true, &pos));
            assert(coast.speed > 0 && coast.speed < v0 && pos > y0);
        }
        if(end) assert(LV_ABS(pos - end) <= 3);
        end = pos;
    }
    for(int d = 1; d <= 300; d++) {
        int last = 0;
        for(int t = 16; t <= 288; t += 16) {
            int a = ra_scroll_ease(0, d, t, 260);
            assert(a == -ra_scroll_ease(0, -d, t, 260));
            assert((last == d || a > last) && a <= d);
            last = a;
        }
        assert(last == d);
    }
}

int main(void)
{
    lv_init();
    check_motion();
    lv_display_t *display = lv_display_create(RA_UI_W, RA_UI_H);
    assert(display);
    check_list_interrupt();
    assert(ra_chapter_init(&chapter, "ch1", "Title", "main", 1000, 0, 1000) == 0);
    assert(ra_chapter_add_sentence(&chapter, lines[0]) == 0);
    assert(ra_chapter_add_cue(&chapter, chapter.text_id[0], 0, 1000, RA_CUE_TEXT) == 0);
    assert(ra_chapter_finish(&chapter) == 0);
    check_book(1);
    check_book(11);
    check_book(12);
    check_book(128);
    check_book(2);
    check_figure_window();
    check_rows();
    check_readable_end();
    check_library_playback(display);
    check_library_settings();
    check_line_count(RA_FONT_VIBES);
    check_line_count(RA_FONT_INTER);
    check_tall(RA_FONT_VIBES);
    check_tall(RA_FONT_INTER);
    for(int theme = 0; theme < 2; theme++) {
        check_column(RA_FONT_VIBES, theme ? RA_THEME_DARK : RA_THEME_LIGHT);
        check_column(RA_FONT_INTER, theme ? RA_THEME_DARK : RA_THEME_LIGHT);
    }
    for(int illustrated = 0; illustrated <= 1; illustrated++) {
        check_caption(RA_FONT_VIBES, illustrated);
        check_caption(RA_FONT_INTER, illustrated);
    }
    lv_display_delete(display);
    lv_deinit();
    puts("Contents passed at 1, 11, 12, 128 and 2 chapters");
    puts("Reader rows passed layout, theme, tap and marker changes");
    puts("Tall sentences passed both fonts: one row, spoken-line follow, hit, seek, bookmark, reflow anchor");
    puts("Scrolling column passed both fonts and themes: virtualized rows, exact tops, whole text, bar, percent");
    return 0;
}
