/* Reuse ReadAlong's S5 deterministic voice, FAT and decoder hooks.
 * Replace its total-free estimate with a bounded first-fit arena. */
#define main s5_main
#define hb_os_alloc s5_alloc
#define hb_os_free s5_free
#define hb_os_heap_largest s5_largest
#include "test_audio_host.c"
#undef main
#undef hb_os_alloc
#undef hb_os_free
#undef hb_os_heap_largest
#include "ra_chapter.h"
#include <stdalign.h>

#define REQUIRE(ok) do { if (!(ok)) { fprintf(stderr, "failed: %s at %d\n", #ok, __LINE__); exit(1); } } while (0)
static alignas(16) unsigned char arena[4 << 20];
static struct block { uint32_t start, size; } blocks[64];
static int used;

static uint32_t gap(int i, uint32_t *start)
{
    *start = i ? blocks[i-1].start + blocks[i-1].size : 0;
    return (i == used ? sizeof arena : blocks[i].start) - *start;
}

uint32_t hb_os_heap_largest(void)
{
    uint32_t best = 0, start;
    for (int i = 0; i <= used; ++i) {
        uint32_t n = gap(i, &start);
        if (n > best) best = n;
    }
    return best;
}

void *hb_os_alloc(uint32_t n)
{
    if (!n || n > sizeof arena || used == 64) return NULL;
    n = (n + 15) & ~15u;
    for (int i = 0; i <= used; ++i) {
        uint32_t start;
        if (gap(i, &start) < n) continue;
        memmove(blocks+i+1, blocks+i, (used-i)*sizeof *blocks);
        blocks[i] = (struct block){start, n};
        used++;
        return arena + start;
    }
    return NULL;
}

void hb_os_free(void *p)
{
    if (!p) return;
    int i = 0;
    while (i < used && arena + blocks[i].start != p) i++;
    REQUIRE(i < used);
    used--;
    memmove(blocks+i, blocks+i+1, (used-i)*sizeof *blocks);
}

static int read_text(const char *name, char *buf, int cap)
{
    int n = hb_fs_read(name, buf, cap);
    if (n >= cap) return -1;
    buf[n] = 0;
    return n;
}

#include "ra_manifest.h"
#include "ra_ui.h"
#include "ra_fonts.h"
#include "ra_icons.h"

static chapter_view_t primary;
static chapter_load_t load;
static package_t book;
static char manifest[RA_MANIFEST_BYTES + 1];
static int current;

static int current_chapter(void *ctx) { return current; }
static int chapter_count(void *ctx) { return book.chapter_count; }
static const char *chapter_title(void *ctx, int i) { return book.chapters[i].title; }

static void show_chapter(ra_ui_t *ui, chapter_view_t *view, int pos)
{
    const chapter_meta_t *ch = &book.chapters[current];
    ra_ui_open_opts_t opts = {
        .book_title = book.title, .chapter_id = ch->id, .audio_id = ch->audio_id,
        .media_ms = pos, .playing = 1, .start_following = 1, .figure_slot = view->fig_slot
    };
    ra_ui_open_chapter(ui, &view->chapter, view->lines, view->para, &opts);
}

static int step(void)
{
    int phase = load.phase;
    int rc = chapter_step(&load, read_text, ra_ui_paginate_step);
    if (rc < 0) fprintf(stderr, "Failed to prepare %s at phase %d\n", load.meta->id, phase);
    return rc;
}

/* Following one cue per sentence misses continuation and unspoken pages.
 * Visit every page and reconstruct the original strings from visible rows. */
static int check_pages(ra_ui_t *ui, chapter_view_t *v)
{
    ra_chapter_t *ch = &v->chapter;
    const char *cursor[RA_MAX_SENTENCES];
    char marker[RA_MAX_SENTENCES][32];
    for (int i = 0; i < ch->sentence_count; i++) {
        cursor[i] = v->lines[i];
        /* A registered marker replaces its numeric prefix with an icon.
         * A lookalike in plain text must retain the original prefix. */
        if (v->fig_slot[i]) {
            int num, prefix = 0;
            sscanf(cursor[i], "[Figure %d]%n", &num, &prefix);
            REQUIRE(prefix > 0);
            cursor[i] += prefix;
            while (*cursor[i] == ' ') cursor[i]++;
            /* The separate numbered caption must still appear in full
             * on its own row. Only its marker may use the short action. */
            if (i + 1 < ch->sentence_count) {
                int next;
                char sep = 0;
                if (sscanf(v->lines[i + 1], " Figure %d%c", &next, &sep) >= 1 &&
                    next == num && (!sep || sep == ' ' || sep == '.' || sep == ':')) {
                    snprintf(marker[i], sizeof marker[i], "View figure %d", num);
                    cursor[i] = marker[i];
                }
            }
        }
    }
    show_chapter(ui, v, ch->start_ms);
    REQUIRE(ch->page_count > 0);
    for (int page = 0; page < ch->page_count; ++page) {
        if (ra_ui_built_page(ui) != page) ra_ui_browse(ui, page - ra_ui_built_page(ui));
        int first = ra_ui_first_sentence_on_page(ch, page);
        int end = first + ra_ui_sentence_widget_count(ui);
        REQUIRE(first >= 0 && end > first && end <= ch->sentence_count);
        REQUIRE(ra_ui_built_page(ui) == page && !ra_ui_layout_overflow_px(ui));
        if (ra_ui_preview_sentence(ui) >= 0) {
            REQUIRE(ra_ui_preview_sentence(ui) == end && end < ch->sentence_count && !v->fig_slot[end]);
            lv_obj_t *row = ra_ui_sentence_widget(ui, first);
            REQUIRE(row);
            lv_obj_t *preview = lv_obj_get_child(lv_obj_get_parent(row), -1);
            REQUIRE(preview && lv_obj_is_visible(preview));
            REQUIRE(lv_obj_get_y(preview) + lv_obj_get_height(preview) <= RA_UI_PAGE_BUDGET);
            REQUIRE(lv_label_get_long_mode(preview) == LV_LABEL_LONG_MODE_WRAP);
            const char *prefix = lv_label_get_text(preview);
            size_t bytes = strlen(prefix);
            if (strcmp(prefix, v->lines[end])) {
                /* Whole lines in body ink, no "..." added: cut on a word. */
                REQUIRE(bytes < strlen(v->lines[end]));
                char after = v->lines[end][bytes];
                REQUIRE(after == ' ' || after == '\n' || after == '\r' || after == '\t');
            }
            REQUIRE(bytes && !strncmp(v->lines[end], prefix, bytes));
            lv_point_t size;
            lv_text_get_size(&size, prefix, ra_font_body, 0, RA_UI_TEXT_LINE_SPACE,
                             RA_UI_SENT_TEXT_W, LV_TEXT_FLAG_NONE);
            if (size.y + 2 * RA_UI_SENT_PAD_V != lv_obj_get_height(preview)) {
                fprintf(stderr, "preview height: ch=%d page=%d item=%d bytes=%zu need=%d have=%d\n",
                        current + 1, page + 1, end, bytes, (int)size.y + 2 * RA_UI_SENT_PAD_V,
                        (int)lv_obj_get_height(preview));
            }
            REQUIRE(size.y + 2 * RA_UI_SENT_PAD_V == lv_obj_get_height(preview));
        }
        for (int i = first; i < end; ++i) {
            lv_obj_t *label = ra_ui_sentence_widget(ui, i);
            REQUIRE(label && lv_obj_is_visible(label));
            if (v->fig_slot[i]) {
                lv_obj_t *icon = lv_obj_get_child(label, 0);
                REQUIRE(icon && lv_obj_is_visible(icon));
                REQUIRE(lv_image_get_src(icon) == ra_icon(RA_ICON_FIGURE, 16));
                REQUIRE(ra_ui_figure_slot(ui, i) == v->fig_slot[i] - 1);
            }
            else REQUIRE(ra_ui_figure_slot(ui, i) == -1);
            const char *part = lv_label_get_text(label);
            size_t bytes = strlen(part);
            REQUIRE((bytes || (v->fig_slot[i] && !*cursor[i])) && !strncmp(cursor[i], part, bytes));
            cursor[i] += bytes;
        }
    }
    for (int i = 0; i < ch->sentence_count; ++i) REQUIRE(!*cursor[i]);
    return ch->page_count;
}

static void visit_book(const ra_ui_callbacks_t *callbacks)
{
    chapter_view_t *views[] = {&primary, hb_os_alloc(sizeof primary)};
    REQUIRE(views[1]);
    puts("font,figures,chapters,pages");
    for (int font = RA_FONT_VIBES; font <= RA_FONT_INTER; ++font) {
        ra_font_family_set(font);
        for (int figures = 0; figures <= 1; ++figures) {
            current = 0;
            ra_ui_t *ui = ra_ui_create(lv_screen_active(), callbacks);
            REQUIRE(ui);
            int pages = 0;
            for (; current < book.chapter_count; ++current) {
                chapter_view_t *v = views[current % 2];
                chapter_begin(&load, v, &book.chapters[current]);
                load.figures_on = figures;
                while (load.phase != CH_READY) REQUIRE(step() >= 0);
                pages += check_pages(ui, v);
            }
            printf("%d,%d,%d,%d\n", font, figures, book.chapter_count, pages);
            ra_ui_destroy(ui);
        }
    }
    hb_os_free(views[1]);
}

/* One continuous, standard mono stream. Simulated time charges S5 file
 * and decode costs. The UI uses LVGL metrics and real widgets, without
 * display flush or a wall-time cost for drawing. */
int main(int argc, char **argv)
{
    REQUIRE(argc == 2);
    cfg_default();
    int n = read_text("manifest.json", manifest, sizeof manifest);
    REQUIRE(n > 0 && ra_manifest_parse(&book, manifest, n));

    lv_init();
    lv_display_t *display = lv_display_create(RA_UI_W, RA_UI_H);
    REQUIRE(display);
    ra_ui_callbacks_t callbacks = {
        .chapter_count = chapter_count, .current_chapter = current_chapter, .chapter_title = chapter_title
    };
    if (!strcmp(argv[1], "pages")) {
        visit_book(&callbacks);
        lv_display_delete(display);
        lv_deinit();
        return 0;
    }
    REQUIRE(!strcmp(argv[1], "50") || !strcmp(argv[1], "100") || !strcmp(argv[1], "200"));
    unsigned speed = (unsigned)atoi(argv[1]);
    REQUIRE(book.file_count == 1);
    const ra_stream_info_t *in = &book.files[0].stream;
    REQUIRE(in->present && in->sample_rate == 22050 && in->channels == 1);
    for (int i = 0; i < book.chapter_count; i++) {
        REQUIRE(!strcmp(book.chapters[i].audio_id, book.files[0].id));
    }
    ra_ui_t *ui = ra_ui_create(lv_screen_active(), &callbacks);
    REQUIRE(ui);
    chapter_begin(&load, &primary, book.chapters);
    while (load.phase != CH_READY) REQUIRE(step() >= 0);
    show_chapter(ui, &primary, 0);
    REQUIRE(ra_audio_open(".", in));
    REQUIRE(ra_audio_set_speed(speed));
    REQUIRE(ra_audio_start_at(0));

    chapter_view_t *views[] = {&primary, hb_os_alloc(sizeof primary)};
    REQUIRE(views[1]);
    uint32_t first = hb_os_heap_largest();
    uint64_t frames = 0, sample = 0;
    unsigned ticks = 0, slow = 0, polls = 0, turns = 0, overflow = 0;
    int preparing = 0, worst = 0, last_page = -1, markers = primary.fig_count;
    uint32_t last_poll = 0;
    puts("played_ms,position_ms,max_drift_ms,largest_free,chapter,underruns,starves,segments,"
         "lv_free,lv_largest,lv_frag,turns,polls,overflow");
    for (;;) {
        ra_audio_tick();
        ra_audio_state_t st;
        ra_audio_get_state(&st);
        REQUIRE((st.playing || st.ended) && nV == 1 && !V[0].quiet);
        /* Consume and discard the simulated mixer recording each tick. */
        frames += V[0].rec_n;
        V[0].rec_n = V[0].mark_n = 0;
        uint32_t elapsed = (uint32_t)(frames * 1000 / cfg.out_rate);
        int64_t clock_ms = (int64_t)((g_now_us - V[0].start_us) / 1000);
        /* The final poll may follow the last sample by one worker sleep. */
        REQUIRE(llabs(clock_ms - elapsed) <= (st.ended ? 51 : 1));
        int media = (int)((frames * speed / 100) * 1000 / cfg.out_rate);
        int drift = abs(st.pos_ms - media);
        if (drift > worst) worst = drift;

        int next = chapter_at(book.chapters, book.chapter_count, current, st.pos_ms);
        if (next != current) {
            REQUIRE(next == current + 1 && preparing == next && load.phase == CH_READY);
            current = next;
            show_chapter(ui, views[current % 2], st.pos_ms);
            markers += views[current % 2]->fig_count;
            last_page = -1;
        }
        if (current + 1 < book.chapter_count && preparing == current &&
            book.chapters[current + 1].start_ms <= (uint32_t)st.pos_ms + 20000u) {
            preparing++;
            chapter_begin(&load, views[preparing % 2], &book.chapters[preparing]);
        }
        if (load.phase != CH_READY) REQUIRE(step() >= 0);
        if (!polls || elapsed - last_poll >= 100 || st.ended) {
            lv_tick_inc(elapsed - last_poll);
            last_poll = elapsed;
            polls++;
            ra_ui_update(ui, book.files[0].id, st.pos_ms, st.playing);
            int page = ra_ui_built_page(ui);
            if (page != last_page) {
                turns++;
                last_page = page;
                if (ra_ui_layout_overflow_px(ui) > 0) overflow++;
            }
        }
        if (elapsed >= sample || st.ended) {
            ra_audio_perf_t p;
            ra_audio_get_perf(&p);
            lv_mem_monitor_t mem;
            lv_mem_monitor(&mem);
            printf("%u,%d,%d,%u,%d,%u,%u,%u,%zu,%zu,%u,%u,%u,%u\n",
                   elapsed, st.pos_ms, worst, hb_os_heap_largest(), current + 1, p.underruns,
                   p.starves, p.seg_prefetched, mem.free_size, mem.free_biggest_size,
                   mem.frag_pct, turns, polls, overflow);
            REQUIRE(hb_os_heap_largest() == first && !p.underruns && !p.starves && worst <= 1);
            if (st.ended) {
                uint64_t total = (uint64_t)in->total_frames * in->frame_samples;
                REQUIRE(frames == (total * 100 + speed - 1) / speed);
                REQUIRE(current == book.chapter_count - 1);
                REQUIRE(p.seg_prefetched + 1 == (unsigned)in->segment_count);
                break;
            }
            sample += 5000;
        }
        REQUIRE(g_now_us < ((uint64_t)in->duration_ms * 100 / speed + 10000) * 1000);
        uint32_t delay = ra_audio_refill_delay_us();
        slow += delay == 45000;
        ticks++;
        sim_advance(delay);
    }
    ra_audio_close();
    for (int i = 0; i < 150 && ra_out_voices_busy(); ++i) {
        sim_advance(20000);
        ra_audio_tick();
    }
    REQUIRE(!ra_out_voices_busy());
    hb_os_free(views[1]);
    REQUIRE(hb_os_heap_largest() == sizeof arena);
    ra_ui_destroy(ui);
    lv_display_delete(display);
    lv_deinit();
    fprintf(stderr, "PASS ticks=%u slow=%u frames=%llu markers=%d turns=%u overflow=%u restored=%u\n",
            ticks, slow, (unsigned long long)frames, markers, turns, overflow, hb_os_heap_largest());
    return 0;
}
