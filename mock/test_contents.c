/* Exercise real LVGL layout, scrolling and clicks without an SDL window. */
#include "ra_ui.h"
#include "ra_library.h"
#include "ra_setpanel.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_widgets.h"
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

static int taps, tapped_ms, row_deleted, figures;
static void seek(void *ctx, int32_t ms) { (void)ctx; taps++; tapped_ms = ms; }
static void deleted(lv_event_t *e) { (void)e; row_deleted++; }
static void open_figure(void *ctx, int slot, int sentence)
{
    assert(slot == 2 && sentence == (ctx ? 0 : 1));
    figures++;
}

static void check_pages(void)
{
    const char *text[] = {"One.", "Two.", "Three.", "Four.", "Five."};
    const uint16_t pages[] = {0, 2, 3};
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
    assert(!ra_chapter_set_pages(&chapter, pages, 3));
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &callbacks);
    assert(ui);
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    lv_obj_t *first = ra_ui_sentence_widget(ui, 0);
    lv_obj_t *second = ra_ui_sentence_widget(ui, 1);
    assert(first && second);
    for(int i = 0; i < 20; ++i) {
        ra_ui_update(ui, "main", 2100, 1);
        assert(ra_ui_sentence_widget_count(ui) == 1);
        assert(ra_ui_sentence_widget(ui, 2) == first);
        assert(!ra_ui_sentence_widget(ui, 1) && !lv_obj_is_visible(second));
        assert(lv_obj_get_style_pad_top(first, 0) == RA_UI_SENT_PAD_V + RA_UI_PARA_EXTRA);
        ra_theme_set(i % 2 ? RA_THEME_LIGHT : RA_THEME_DARK);
        ra_ui_refresh(ui);
        ra_ui_update(ui, "main", 3100, 1);
        assert(ra_ui_sentence_widget(ui, 4) == second && lv_obj_is_visible(second));
        assert(!strcmp(lv_label_get_text(second), text[4]));
        assert(lv_color_eq(lv_obj_get_style_text_color(second, 0), lv_color_hex(ra_theme()->ink_body)));
        assert(lv_obj_get_style_pad_top(first, 0) == RA_UI_SENT_PAD_V);
        assert(!ra_ui_layout_overflow_px(ui));
        lv_obj_send_event(second, LV_EVENT_CLICKED, NULL);
        assert(taps == i+1 && tapped_ms == 4000);
        ra_ui_update(ui, "main", 0, 1);
        assert(ra_ui_sentence_widget(ui, 0) == first);
    }
    /* A release on the old page must never seek a newly bound row. */
    lv_obj_add_event_cb(first, deleted, LV_EVENT_DELETE, NULL);
    lv_obj_add_state(first, LV_STATE_PRESSED);
    ra_ui_update(ui, "main", 2100, 1);
    assert(row_deleted == 1 && taps == 20);
    /* A marker row (figure icon) has its own action, even at the same index. */
    const uint8_t markers[] = {0, 3, 0, 0, 0};
    opts.figure_slot = markers;
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    second = ra_ui_sentence_widget(ui, 1);
    assert(second && lv_obj_get_child_count(second) == 2);   /* the figure icon and chevron */
    first = ra_ui_sentence_widget(ui, 0);
    lv_obj_add_event_cb(first, deleted, LV_EVENT_DELETE, NULL);
    lv_obj_add_event_cb(second, deleted, LV_EVENT_DELETE, NULL);
    for(int i = 0; i < 12; ++i) {
        assert(lv_obj_get_style_pad_left(second, 0) == RA_UI_SENT_PAD_H + RA_UI_FIG_ICON_W);
        assert(lv_color_eq(lv_obj_get_style_text_color(second, 0), lv_color_hex(ra_theme()->accent)));
        if(i % 2) {
            /* A short page leaves the marker hidden until a later page
             * needs that row for ordinary text. */
            ra_ui_update(ui, "main", 2100, 1);
            assert(!lv_obj_is_visible(second) && ra_ui_sentence_widget(ui, 2) == first);
        }
        ra_ui_update(ui, "main", 3100, 1);
        assert(row_deleted == 1 && ra_ui_sentence_widget(ui, 3) == first);
        assert(ra_ui_sentence_widget(ui, 4) == second && !lv_obj_get_child_count(second));
        assert(lv_obj_get_style_pad_left(second, 0) == RA_UI_SENT_PAD_H);
        assert(lv_color_eq(lv_obj_get_style_text_color(second, 0), lv_color_hex(ra_theme()->ink_body)));
        ra_theme_set(i % 2 ? RA_THEME_LIGHT : RA_THEME_DARK);
        ra_ui_update(ui, "main", 0, 1);
        assert(row_deleted == 1 && ra_ui_sentence_widget(ui, 1) == second);
        assert(lv_obj_get_child_count(second) == 2 && !ra_ui_layout_overflow_px(ui));
        assert(lv_color_eq(lv_obj_get_style_image_recolor(lv_obj_get_child(second, 0), 0),
                           lv_color_hex(ra_theme()->accent)));
    }
    lv_obj_send_event(second, LV_EVENT_CLICKED, NULL);
    assert(figures == 1 && taps == 20);
    opts.figure_slot = NULL;
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    second = ra_ui_sentence_widget(ui, 1);
    assert(second && lv_obj_get_child_count(second) == 0);
    lv_obj_send_event(second, LV_EVENT_CLICKED, NULL);
    assert(figures == 1 && taps == 21 && tapped_ms == 1000);
    ra_ui_destroy(ui);
}

/* A registered figure is one 44 px row on one page: icon, "Figure 5 · "
 * and as much of a long caption as fits one line, then a chevron. A literal
 * prefix in a sentence has neither the icon nor a figure tap, and its long
 * text continues over pages. */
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
    /* F10: "End." follows the tall sentence's last part on its page. */
    int parts = chapter.page_count;
    assert(parts > 5 && chapter.sentence_page[1] == parts - 1);
    const char *cursor = illustrated ? tall + strlen("[Figure 5] ") : tall;
    for(int page = 0; page < parts; ++page) {
        ra_ui_browse(ui, page - ra_ui_built_page(ui));
        lv_obj_t *label = ra_ui_sentence_widget(ui, 0);
        assert(label && !ra_ui_layout_overflow_px(ui));
        const char *part = lv_label_get_text(label);
        assert(*part && !strncmp(cursor, part, strlen(part)));
        cursor += strlen(part);
        if(!illustrated) {
            assert(!lv_obj_get_child_count(label));
            continue;
        }
        lv_obj_t *icon = lv_obj_get_child(label, 0);
        assert(icon && lv_obj_is_visible(icon) && lv_image_get_src(icon) == ra_icon(RA_ICON_FIGURE, 16));
        int before = figures;
        lv_obj_send_event(label, LV_EVENT_CLICKED, NULL);
        assert(figures == before + 1);
    }
    assert(!*cursor);
    ra_ui_destroy(ui);
}

/* At the Inter line width the last comma fits next to the following
 * digit, but would wrap if the label stopped just after the comma. */
static void check_cut_kerning(void)
{
    ra_font_family_set(RA_FONT_INTER);
    int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
    int fit = (RA_UI_PAGE_BUDGET - 2 * RA_UI_SENT_PAD_V + RA_UI_TEXT_LINE_SPACE) / pitch;
    char item[512] = "";
    for(int i = 1; i < fit; ++i) strcat(item, "A\n");
    strcat(item, "Ai ");
    for(int i = 0; i < 30; ++i) strcat(item, "1,");
    const char *text[] = { item };
    assert(!ra_chapter_init(&chapter, "ch1", "Title", "main", 1000, 0, 1000));
    assert(ra_chapter_add_sentence(&chapter, item) == 0);
    assert(!ra_chapter_finish(&chapter));
    assert(!ra_ui_paginate(&chapter, text, NULL, NULL));
    assert(chapter.page_count == 2);
    ra_ui_open_opts_t opts = {.book_title = "Book", .chapter_id = "ch1", .audio_id = "main"};
    ra_ui_callbacks_t callbacks = {0};
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &callbacks);
    ra_ui_open_chapter(ui, &chapter, text, NULL, &opts);
    const char *cursor = item;
    for(int page = 0; page < 2; ++page) {
        if(page) ra_ui_browse(ui, 1);
        assert(!ra_ui_layout_overflow_px(ui));
        const char *part = lv_label_get_text(ra_ui_sentence_widget(ui, 0));
        assert(*part && !strncmp(part, cursor, strlen(part)));
        cursor += strlen(part);
    }
    assert(!*cursor);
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
    int fit = (RA_UI_PAGE_BUDGET - padding + RA_UI_TEXT_LINE_SPACE) / pitch;
    assert(!ra_chapter_init(&chapter, "ch1", "Title", "main", 1000, 0, 1000));
    assert(ra_chapter_add_sentence(&chapter, "A") == 0);
    ra_w_set_yield(count_yield);
    for(unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        lv_point_t size;
        lv_text_get_size(&size, cases[i], ra_font_body, 0, RA_UI_TEXT_LINE_SPACE,
                         RA_UI_SENT_TEXT_W, LV_TEXT_FLAG_NONE);
        int rows = (size.y + RA_UI_TEXT_LINE_SPACE) / pitch;
        int height = 0;
        yields = 0;
        assert(!ra_ui_paginate(&chapter, &cases[i], NULL, &height));
        assert(chapter.page_count == (rows + fit - 1) / fit);
        assert(height == (rows < fit ? rows : fit) * pitch - RA_UI_TEXT_LINE_SPACE + padding);
        if(cases[i] != long_item) {
            assert(yields == 0);
            continue;
        }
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

/* Bottom of the last text line of the built page, and the column end
 * the page may fill to (F10). */
static void page_bottom(ra_ui_t *ui, int *line_bottom, int *col_end)
{
    lv_obj_t *area = NULL;
    *line_bottom = 0;
    for(int s = 0; s < chapter.sentence_count; s++) {
        lv_obj_t *w = ra_ui_sentence_widget(ui, s);
        if(!w) continue;
        area = lv_obj_get_parent(w);
        lv_obj_update_layout(w);
        lv_area_t a;
        lv_obj_get_coords(w, &a);
        int b = a.y2 + 1 - lv_obj_get_style_pad_bottom(w, 0);
        if(b > *line_bottom) *line_bottom = b;
    }
    assert(area);
    lv_area_t c;
    lv_obj_get_coords(area, &c);
    *col_end = c.y2 + 1 - RA_UI_COL_PAD_V;
}

/* F10: a sentence taller than the rest of a page continues on the next
 * page at a line boundary, so pages fill to the strip. Both parts are one
 * sentence: one highlight that follows the spoken part over the page turn,
 * one seek target, one bookmark. */
static void check_continuations(int family)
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
    int used = 0;
    assert(!ra_ui_paginate(&chapter, text, para, &used) && used <= RA_UI_PAGE_BUDGET);
    /* "Before." and the start of the tall sentence share page 1. */
    assert(chapter.sentence_page[0] == 0 && chapter.sentence_page[1] == 0 && chapter.page_offset[1] > 0);
    ra_ui_callbacks_t cb = {.seek = seek};
    ra_ui_open_opts_t opts = {
        .book_title = "Book", .chapter_id = "ch1", .audio_id = "main",
        .playing = 1, .start_following = 1
    };
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &cb);
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    for(int s = 1; s <= 2; s++) {
        int start = chapter.sentence_page[s], end = start;
        while(end + 1 < chapter.page_count && ra_ui_first_sentence_on_page(&chapter, end + 1) == s &&
              chapter.page_offset[end + 1])
            end++;
        assert(end - start >= 2);
        /* Follow: the page turns when the spoken share of the sentence's
         * cue reaches the share of its bytes before the page break. */
        ra_ui_update(ui, "main", s*1000 + 1, 1);
        ra_ui_follow(ui);
        assert(ra_ui_built_page(ui) == start && ra_ui_highlighted_sentence(ui) == s);
        for(int q = start + 1; q <= end; q++) {
            int32_t turn = s*1000 + (int32_t)(((int64_t)chapter.page_frac[q] * 1000 + 65535) / 65536);
            assert(turn > s*1000 && turn < (s+1)*1000);
            ra_ui_update(ui, "main", turn - 2, 1);
            assert(ra_ui_built_page(ui) == q - 1 && ra_ui_highlighted_sentence(ui) == s);
            ra_ui_update(ui, "main", turn + 1, 1);
            assert(ra_ui_built_page(ui) == q && ra_ui_highlighted_sentence(ui) == s);
            assert(ra_chapter_page_at(&chapter, s, turn + 1) == q);
        }
        /* The parts join to the sentence; each part is highlighted, hit by
         * the column and seeks to the sentence's start, back on its first page. */
        const char *cursor = text[s];
        for(int page = start; page <= end; page++) {
            ra_ui_update(ui, "main", s*1000 + 500, 1);
            ra_ui_browse(ui, page - ra_ui_built_page(ui));
            assert(ra_ui_built_page(ui) == page && !ra_ui_layout_overflow_px(ui));
            assert(ra_ui_first_sentence_on_page(&chapter, page) <= s && ra_ui_last_sentence_on_page(&chapter, page) >= s);
            assert(ra_ui_highlighted_sentence(ui) == s);
            lv_obj_t *row = ra_ui_sentence_widget(ui, s);
            assert(row && lv_obj_is_visible(row));
            const char *fragment = lv_label_get_text(row);
            assert(*fragment && !strncmp(cursor, fragment, strlen(fragment)));
            cursor += strlen(fragment);
            /* A continued part carries no paragraph space. */
            if(page > start) assert(lv_obj_get_style_pad_top(row, 0) == RA_UI_SENT_PAD_V);
            lv_area_t a;
            lv_obj_get_coords(row, &a);
            assert(ra_ui_column_hit(ui, (a.y1 + a.y2) / 2) == s);
            int before = taps;
            assert(ra_ui_on_column_tap(ui, (a.y1 + a.y2) / 2) == s);
            assert(taps == before + 1 && tapped_ms == s*1000);
            assert(ra_ui_built_page(ui) == start);
            /* Pages run to the strip: only the chapter's last page ends early. */
            if(page < chapter.page_count - 1) {
                int bottom, col_end;
                ra_ui_browse(ui, page - ra_ui_built_page(ui));
                page_bottom(ui, &bottom, &col_end);
                int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
                assert(bottom <= col_end && col_end - bottom < pitch + 2 * RA_UI_SENT_PAD_V + RA_UI_SENT_GAP + RA_UI_PARA_EXTRA);
            }
        }
        assert(!*cursor);
        /* A hold on either part bookmarks the sentence once. */
        int marks = ra_ui_bookmark_count(ui);
        ra_ui_browse(ui, end - ra_ui_built_page(ui));
        ra_ui_on_hold_sentence(ui, s);
        assert(ra_ui_bookmark_count(ui) == marks + 1 && ra_ui_bookmarks(ui)[marks].sentence == s);
        assert(ra_ui_bookmarks(ui)[marks].ms == s*1000);
        ra_ui_browse(ui, start - ra_ui_built_page(ui));
        ra_ui_on_hold_sentence(ui, s);
        assert(ra_ui_bookmark_count(ui) == marks + 1);
        ra_ui_follow(ui);
    }
    ra_ui_update(ui, "main", 3200, 1);
    assert(ra_ui_built_page(ui) == chapter.page_count - 1);
    assert(!strcmp(lv_label_get_text(ra_ui_sentence_widget(ui, 3)), text[3]));
    ra_ui_browse(ui, -1);
    assert(ra_ui_sentence_widget(ui, 2) && !ra_ui_layout_overflow_px(ui));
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
    assert(ra_ui_sentence_widget(ui, 2) && !ra_ui_layout_overflow_px(ui));
    ra_ui_destroy(ui);
}

/* F10: ordinary prose fills every page to the strip in both fonts and
 * themes: a page ends early only when the next item's first line (or a
 * whole figure row) cannot fit, every sentence reads whole across its
 * parts, and nothing overflows. A figure row is never split. */
static void check_fill(int family, int theme)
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
    enum { N = 48 };
    const char *text[N];
    uint8_t para[N], figs[N];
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
    int used = 0;
    assert(!ra_ui_paginate_with_figures(&chapter, text, para, figs, &used) && used <= RA_UI_PAGE_BUDGET);
    assert(chapter.page_count >= 3);
    ra_ui_callbacks_t cb = {.seek = seek, .open_figure = open_figure};
    ra_ui_open_opts_t opts = {.book_title = "Book", .chapter_id = "ch1", .audio_id = "main", .figure_slot = figs};
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &cb);
    ra_ui_open_chapter(ui, &chapter, text, para, &opts);
    static char joined[N][512];
    memset(joined, 0, sizeof joined);
    int lh = lv_font_get_line_height(ra_font_body), pitch = lh + RA_UI_TEXT_LINE_SPACE, worst = 0, splits = 0;
    for(int page = 0; page < chapter.page_count; page++) {
        ra_ui_browse(ui, page - ra_ui_built_page(ui));
        assert(ra_ui_built_page(ui) == page && !ra_ui_layout_overflow_px(ui));
        int first = ra_ui_first_sentence_on_page(&chapter, page), last = ra_ui_last_sentence_on_page(&chapter, page);
        assert(first >= 0 && last >= first && ra_ui_sentence_widget_count(ui) == last - first + 1);
        for(int s = first; s <= last; s++) {
            lv_obj_t *w = ra_ui_sentence_widget(ui, s);
            assert(w);
            if(figs[s]) {
                assert(first < s || !chapter.page_offset[page]);
                lv_obj_update_layout(w);
                assert(lv_obj_get_height(w) == RA_UI_FIG_ROW_H);
                continue;
            }
            strcat(joined[s], lv_label_get_text(w));
        }
        if(page + 1 >= chapter.page_count) continue;
        int bottom, col_end;
        page_bottom(ui, &bottom, &col_end);
        int next = ra_ui_first_sentence_on_page(&chapter, page + 1);
        int need;
        if(chapter.page_offset[page + 1]) { need = pitch; splits++; }
        else if(figs[next]) need = RA_UI_SENT_GAP + RA_UI_FIG_ROW_H;
        else need = RA_UI_SENT_GAP + lh + 2 * RA_UI_SENT_PAD_V + (para[next] ? RA_UI_PARA_EXTRA : 0);
        /* The bottom padding of the last box sits under its line. */
        int free_px = col_end - (bottom + RA_UI_SENT_PAD_V);
        assert(bottom <= col_end && free_px >= 0 && free_px < need);
        if(!figs[next] && RA_UI_STRIP_Y - bottom > worst) worst = RA_UI_STRIP_Y - bottom;
    }
    for(int s = 0; s < N; s++) assert(figs[s] || !strcmp(joined[s], text[s]));
    assert(splits >= 1);
    printf("fill %s %s: %d pages, %d split sentences, last line <= %d px above the strip (line %d px)\n",
           family == RA_FONT_VIBES ? "vibes" : "inter", theme == RA_THEME_DARK ? "dark" : "light",
           chapter.page_count, splits, worst, pitch);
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

int main(void)
{
    lv_init();
    lv_display_t *display = lv_display_create(RA_UI_W, RA_UI_H);
    assert(display);
    assert(ra_chapter_init(&chapter, "ch1", "Title", "main", 1000, 0, 1000) == 0);
    assert(ra_chapter_add_sentence(&chapter, lines[0]) == 0);
    assert(ra_chapter_add_cue(&chapter, chapter.text_id[0], 0, 1000, RA_CUE_TEXT) == 0);
    assert(ra_chapter_finish(&chapter) == 0);
    check_book(1);
    check_book(11);
    check_book(12);
    check_book(128);
    check_book(2);
    check_pages();
    check_library_playback(display);
    check_library_settings();
    check_line_count(RA_FONT_VIBES);
    check_line_count(RA_FONT_INTER);
    check_continuations(RA_FONT_VIBES);
    check_continuations(RA_FONT_INTER);
    check_cut_kerning();
    for(int theme = 0; theme < 2; theme++) {
        check_fill(RA_FONT_VIBES, theme ? RA_THEME_DARK : RA_THEME_LIGHT);
        check_fill(RA_FONT_INTER, theme ? RA_THEME_DARK : RA_THEME_LIGHT);
    }
    for(int illustrated = 0; illustrated <= 1; illustrated++) {
        check_caption(RA_FONT_VIBES, illustrated);
        check_caption(RA_FONT_INTER, illustrated);
    }
    lv_display_delete(display);
    lv_deinit();
    puts("Contents passed at 1, 11, 12, 128 and 2 chapters");
    puts("Reader rows passed page, theme, tap, held press and marker changes");
    puts("Oversized sentences passed both fonts, exact text, highlight, seek and reflow");
    puts("Line-filled pages passed both fonts and themes: split sentences, follow, seek, bookmarks, figure rows");
    return 0;
}
