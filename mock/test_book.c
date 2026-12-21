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
#include <time.h>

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
#include "ra_rich.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_icons.h"

static chapter_view_t primary;
static chapter_load_t load;
static package_t book;
static char manifest[RA_MANIFEST_BYTES + 1];
static int current;

/* The simulated mixer clock pays for I/O and MP3 decode. Keep the actual
 * host cost (including reader updates) separate from that device model. */
static uint64_t host_us(void)
{
    struct timespec ts;
    REQUIRE(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000;
}

static uint32_t min_lead_ms = UINT32_MAX, lead_samples;

static void observe_lead(void)
{
    ra_out_stats_t out;
    ra_out_get_stats(&out);
    if (out.source_done) return;  /* intentional end-of-file drain */
    uint32_t ms = (uint64_t)ra_out_confirmed_lead() * 1000 / cfg.out_rate;
    if (ms < min_lead_ms) min_lead_ms = ms;
    ++lead_samples;
}

/* A book can produce more events than the host trace array holds. Check
 * and drain it every loop so late decoder errors cannot disappear. */
static void check_trace(void)
{
    REQUIRE(nT < (int)(sizeof T / sizeof T[0]));
    for (int i = 0; i < nT; ++i) {
        if (!strcmp(T[i].tag, "RADEC") || !strcmp(T[i].tag, "RAERR") ||
            !strcmp(T[i].tag, "RALOST") || !strcmp(T[i].tag, "RAHWERR")) {
            fprintf(stderr, "%s %u %u\n", T[i].tag, T[i].v1, T[i].v2);
            exit(1);
        }
    }
    nT = 0;
}

static int current_chapter(void *ctx) { return current; }
static int chapter_count(void *ctx) { return book.chapter_count; }
static const char *chapter_title(void *ctx, int i) { return book.chapters[i].title; }

static void show_chapter(ra_ui_t *ui, chapter_view_t *view, int pos)
{
    const chapter_meta_t *ch = &book.chapters[current];
    ra_ui_open_opts_t opts = {
        .book_title = book.title, .chapter_id = ch->id, .audio_id = ch->audio_id,
        .media_ms = pos, .playing = 1, .start_following = 1, .figure_slot = view->fig_slot,
        .inline_map = view->inl.count ? &view->inl : NULL,  /* as the app: rows the pages were laid out with */
        .rich = view->rich.rows ? &view->rich : NULL
    };
    ra_ui_open_chapter(ui, &view->chapter, view->lines, view->para, &opts);
}

static uint64_t pages_ns, pages_max_ns;

static uint64_t mono_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int step(void)
{
    int phase = load.phase;
    uint64_t t0 = mono_ns();
    int rc = chapter_step(&load, read_text, ra_ui_paginate_step);
    if (phase == CH_PAGES) {
        uint64_t d = mono_ns() - t0;   /* host time of one layout slice */
        pages_ns += d;
        if (d > pages_max_ns) pages_max_ns = d;
    }
    if (rc < 0) fprintf(stderr, "Failed to prepare %s at phase %d\n", load.meta->id, phase);
    return rc;
}

/* The UI stages one slice per frame (app/readalong.c:1645), independently
 * of the worker's 20/45 ms sleep. Model at most 100 slices/s, below the
 * 114.82 callbacks/s observed on device (G8). Charge every read to the
 * mixer and let a read that straddles the wake time delay the next tick. */
static void refill_sleep(uint32_t delay)
{
    uint64_t wake = g_now_us + delay;
    while (load.phase != CH_READY && g_now_us + 10000u <= wake) {
        sim_advance(10000u);
        REQUIRE(step() >= 0);
    }
    if (g_now_us < wake) sim_advance((uint32_t)(wake - g_now_us));
}

/* F12 + paragraph flow: scroll the whole column of the chapter, half a view
 * at a time, and check every sentence comes into view drawn whole: its
 * pieces on the lines in view join to exactly its (composed) bytes, in
 * order; its glyph runs (what the tint covers) never overlap another
 * sentence's run on a shared line and each one, tapped in its middle, hits
 * that sentence (no sentence unreachable). Figure rows show "Figure N",
 * image rows no words; the lines never overflow and the pools stay
 * bounded. */
static int max_live, rich_rows, cells_side, shots_on, flowed_lines, max_line_objs;

/* RA_SHOT_DIR: evidence of the F5 layout on a real book. The first
 * side-by-side table row and the first list item of each chapter, scrolled
 * to the top of the column and drawn by LVGL (lv_snapshot), as BMP. */
static void shot(ra_ui_t *ui, int s, const char *what)
{
    const char *dir = getenv("RA_SHOT_DIR");
    if (!dir || !shots_on) return;
    ra_ui_scroll_to_sentence(ui, s);
    lv_draw_buf_t *b = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_XRGB8888);
    if (!b) return;
    char path[512];
    snprintf(path, sizeof path, "%s/ch%02d_%s_s%d.bmp", dir, current + 1, what, s);
    FILE *f = fopen(path, "wb");
    if (f) {
        int w = b->header.w, h = b->header.h;
        uint32_t size = 54u + (uint32_t)(w * h * 4);
        uint8_t hd[54] = {'B', 'M'};
        memcpy(hd + 2, &size, 4);
        hd[10] = 54; hd[14] = 40;
        int32_t nh = -h;
        memcpy(hd + 18, &w, 4);
        memcpy(hd + 22, &nh, 4);
        hd[26] = 1; hd[28] = 32;
        fwrite(hd, 1, 54, f);
        for (int y = 0; y < h; ++y) fwrite(b->data + y * b->header.stride, 1, (size_t)w * 4, f);
        fclose(f);
    }
    lv_draw_buf_destroy(b);
}

/* F5: the cells of one side-by-side table row share the row's top, sit in
 * disjoint columns inside the text column, and the next row starts below
 * the tallest of them. Returns the cells checked. */
static int check_tables(ra_ui_t *ui, chapter_view_t *v)
{
    ra_chapter_t *ch = &v->chapter;
    int n = 0, shot_done = 0, list_done = 0, stack_done = 0;
    for (int s = 0; s < ch->sentence_count; ++s) {
        ra_rich_row_t r;
        ra_rich_row(&v->rich, s, &r);
        if (r.marker[0] && !list_done) { shot(ui, s, "list"); list_done = 1; }
        ra_rich_block_t b;
        if (!r.grp && ra_rich_block(&v->rich, s, &b) && b.cell && !stack_done) {
            /* a table too wide: stacked, after its figure row when packed with one */
            shot(ui, s > 0 && ra_ui_figure_slot(ui, s - 1) >= 0 ? s - 1 : s, "stacked");
            stack_done = 1;
        }
        if (!r.grp) continue;
        REQUIRE(r.w > 0 && r.x >= 0 && r.x + r.w <= RA_UI_TEXT_COL_W);
        int head = s;
        while (head > 0) {
            ra_rich_row_t p;
            ra_rich_row(&v->rich, head - 1, &p);
            if (p.grp != r.grp) break;
            --head;
        }
        int32_t band_bot = 0;
        for (int k = head; k < ch->sentence_count; ++k) {
            ra_rich_row_t q;
            ra_rich_row(&v->rich, k, &q);
            if (q.grp != r.grp) {
                REQUIRE(ra_ui_row_top(ui, k) >= band_bot);   /* the next row starts below the band */
                break;
            }
            int32_t b = ra_ui_row_top(ui, k) + ra_ui_row_height(ui, k);
            if (b > band_bot) band_bot = b;
            if (q.x != r.x) REQUIRE(q.x >= r.x + r.w || q.x + q.w <= r.x);   /* columns never overlap */
        }
        REQUIRE(ra_ui_row_top(ui, s) >= ra_ui_row_top(ui, head));
        if (r.x == 0 && s != head) REQUIRE(ra_ui_row_top(ui, s) > ra_ui_row_top(ui, head));
        if (!shot_done) { shot(ui, head, "table"); shot_done = 1; }
        ++n;
    }
    return n;
}

/* The two pools retain their high-water marks across chapters and
 * rotations. row_objects includes the text lines as well as block rows. */
static void check_pools(const ra_ui_t *ui)
{
    int lines = ra_ui_line_objects(ui);
    int blocks = ra_ui_row_objects(ui) - lines;
    REQUIRE(lines >= 0 && lines <= RA_UI_MAX_LIVE_LINES);
    REQUIRE(blocks >= 0 && blocks <= RA_UI_MAX_LIVE_ROWS);
    REQUIRE(ra_ui_live_rows(ui) <= lines + blocks);
    ra_ui_scroll_stats_t stats;
    ra_ui_scroll_stats(ui, &stats);
    REQUIRE(stats.pool_full == 0);
}

static int check_column(ra_ui_t *ui, chapter_view_t *v)
{
    ra_chapter_t *ch = &v->chapter;
    static uint8_t seen[RA_MAX_SENTENCES], hit[RA_MAX_SENTENCES];
    static char shown[RA_RICH_COMPOSE_CAP * 2];
    memset(seen, 0, sizeof seen);
    memset(hit, 0, sizeof hit);
    show_chapter(ui, v, ch->start_ms);
    lv_obj_update_layout(lv_screen_active());   /* screen coords for the hit test, as after a frame */
    REQUIRE(ch->page_count > 0 && ra_ui_column_h(ui) > 0 && ch->line_count > 0);
    /* The items only move forward through the text. */
    for (int k = 1; k < ch->line_count; ++k)
        REQUIRE(ch->line_s[k] > ch->line_s[k - 1] || (ch->line_s[k] == ch->line_s[k - 1] && ch->line_off[k] > ch->line_off[k - 1]));
    flowed_lines += ch->line_count;
    int32_t view_h = ra_ui_layout(ui) == RA_LAYOUT_LANDSCAPE ? RA_UI_LAND_H : RA_UI_TEXT_COL_H;   /* F13 */
    int32_t step_px = view_h / 2, max = ra_ui_scroll_max(ui);
    /* The text column on screen in this layout (F13). */
    int land = ra_ui_layout(ui) == RA_LAYOUT_LANDSCAPE;
    lv_area_t ta;
    lv_obj_get_coords(ra_ui_text_area(ui), &ta);
    int col_x0 = land ? RA_UI_LAND_COL_X : RA_UI_TEXT_COL_X, col_w = land ? RA_UI_LAND_COL_W : RA_UI_TEXT_COL_W, col_y0 = ta.y1;
    for (int32_t y = 0;; y += step_px) {
        if (y > max) y = max;
        ra_ui_scroll_to(ui, y);
        REQUIRE(ra_ui_scroll_y(ui) == y);
        if (ra_ui_layout_overflow_px(ui)) {
            fprintf(stderr, "DBG overflow ch=%d y=%d over=%d\n", current + 1, (int)y, ra_ui_layout_overflow_px(ui));
            REQUIRE(0);
        }
        check_pools(ui);
        if (ra_ui_line_objects(ui) > max_line_objs) max_line_objs = ra_ui_line_objects(ui);
        if (ra_ui_live_rows(ui) > max_live) max_live = ra_ui_live_rows(ui);
        for (int i = ra_ui_first_visible(ui); i >= 0 && i < ch->sentence_count &&
                                               ra_ui_row_top(ui, i) - ra_ui_scroll_y(ui) < view_h; ++i) {
            int32_t top = ra_ui_row_top(ui, i) - ra_ui_scroll_y(ui), bot = top + ra_ui_row_height(ui, i);
            if (bot <= 0) continue;   /* above the view */
            int whole = top >= 0 && bot <= view_h;
            if (v->fig_slot[i]) {
                lv_obj_t *label = ra_ui_sentence_widget(ui, i);
                REQUIRE(label && !lv_obj_has_flag(label, LV_OBJ_FLAG_HIDDEN));
                REQUIRE(lv_obj_get_height(label) == ra_ui_row_height(ui, i));
                lv_obj_t *icon = lv_obj_get_child(label, 0);
                REQUIRE(icon && !lv_obj_has_flag(icon, LV_OBJ_FLAG_HIDDEN));
                REQUIRE(lv_image_get_src(icon) == ra_icon(RA_ICON_FIGURE, 16));
                REQUIRE(ra_ui_figure_slot(ui, i) == v->fig_slot[i] - 1);
                REQUIRE(!strncmp(lv_label_get_text(label), "Figure ", 7));
                seen[i] = hit[i] = 1;
                continue;
            }
            REQUIRE(ra_ui_figure_slot(ui, i) == -1);
            if (ra_ui_inline_slot(ui, i) >= 0) {
                REQUIRE(ra_ui_sentence_widget(ui, i) != NULL);
                seen[i] = hit[i] = 1;
                continue;
            }
            {   /* F5: a side-by-side table cell is a label in its column of the row */
                ra_rich_row_t rr;
                ra_rich_row(&v->rich, i, &rr);
                if (rr.grp) {
                    lv_obj_t *label = ra_ui_sentence_widget(ui, i);
                    REQUIRE(label && !lv_obj_has_flag(label, LV_OBJ_FLAG_HIDDEN));
                    REQUIRE(lv_obj_get_height(label) == ra_ui_row_height(ui, i));
                    lv_area_t a;
                    lv_obj_get_coords(label, &a);
                    int cx = (a.x1 + a.x2) / 2, cy = a.y1 + (a.y2 - a.y1) / 2;
                    if (cy >= col_y0 && cy < col_y0 + view_h) {
                        int got = ra_ui_column_hit_xy(ui, cx, cy);
                        if (got != i) {
                            fprintf(stderr, "DBG cell hit ch=%d s=%d (%d,%d) got %d\n", current + 1, i, cx, cy, got);
                            REQUIRE(0);
                        }
                        hit[i] = 1;
                    }
                    if (whole) { seen[i] = 1; ++rich_rows; }
                    continue;
                }
            }
            /* The runs in view: each hit in its middle is this sentence. */
            lv_area_t run[64];
            int nr = ra_ui_sentence_runs(ui, i, run, 64);
            for (int r = 0; r < nr; ++r) {
                REQUIRE(run[r].x2 >= run[r].x1 - 1);
                if (!(run[r].x1 >= ta.x1 + col_x0 && run[r].x2 < ta.x1 + col_x0 + col_w)) {
                    fprintf(stderr, "DBG run ch=%d s=%d run %d/%d x %d..%d y %d '%.60s'\n", current + 1, i, r, nr, run[r].x1, run[r].x2,
                            run[r].y1, v->lines[i]);
                    REQUIRE(0);
                }
                if (r) REQUIRE(run[r].y1 > run[r - 1].y1);
                int cy = (run[r].y1 + run[r].y2) / 2;
                if (cy < col_y0 || cy >= col_y0 + view_h) continue;
                int cx = (run[r].x1 + run[r].x2) / 2;
                int got = ra_ui_column_hit_xy(ui, cx, cy);
                if (got != i) {
                    fprintf(stderr, "DBG hit ch=%d s=%d run %d (%d,%d)-(%d,%d) got %d\n", current + 1, i, r,
                            run[r].x1, run[r].y1, run[r].x2, run[r].y2, got);
                    REQUIRE(0);
                }
                hit[i] = 1;
                /* A run never overlaps the next sentence's run on its line. */
                if (i + 1 < ch->sentence_count && r == nr - 1) {
                    lv_area_t nx[64];
                    int nn = ra_ui_sentence_runs(ui, i + 1, nx, 64);
                    if (nn > 0 && nx[0].y1 == run[r].y1) REQUIRE(nx[0].x1 > run[r].x2);
                }
            }
            if (!whole) continue;
            /* Drawn whole: the pieces join to the sentence's exact bytes. */
            static char comp[RA_RICH_COMPOSE_CAP];
            const char *want = v->lines[i];
            if (ra_rich_has(&v->rich, i) &&
                ra_rich_compose(&v->rich, i, v->lines[i], comp, (int)sizeof comp, NULL, NULL, NULL, 0) >= 0)
                want = comp;
            int pieces = ra_ui_sentence_shown(ui, i, shown, (int)sizeof shown);
            if (pieces < 1 || strcmp(shown, want) || pieces != nr) {
                fprintf(stderr, "DBG shown ch=%d s=%d pieces=%d runs=%d\n want '%s'\n  got '%s'\n", current + 1, i, pieces, nr, want, shown);
                REQUIRE(0);
            }
            if (ra_rich_has(&v->rich, i)) ++rich_rows;
            seen[i] = 1;
        }
        if (y == max) break;
    }
    cells_side += check_tables(ui, v);
    for (int i = 0; i < ch->sentence_count; ++i) {
        if (!seen[i] && ra_ui_row_height(ui, i) <= view_h) {
            fprintf(stderr, "DBG unseen ch=%d s=%d/%d h=%d top=%d max=%d fig=%d inl=%d '%.40s'\n", current + 1, i,
                    ch->sentence_count, ra_ui_row_height(ui, i), (int)ra_ui_row_top(ui, i), (int)max, v->fig_slot[i],
                    ra_ui_inline_slot(ui, i), v->lines[i]);
            REQUIRE(0);
        }
        if (!hit[i]) {
            fprintf(stderr, "DBG unreachable ch=%d s=%d '%.40s'\n", current + 1, i, v->lines[i]);
            REQUIRE(0);
        }
    }
    return ch->sentence_count;
}

static void visit_book(const ra_ui_callbacks_t *callbacks)
{
    chapter_view_t *views[] = {&primary, hb_os_alloc(sizeof primary)};
    REQUIRE(views[1]);
    /* RA_RAG=0: the label's own wrap (compare layout time and rows). */
    const char *rag = getenv("RA_RAG");
    if (rag && !strcmp(rag, "0")) ra_ui_set_rag(0);
    puts("font,figures,chapters,sentences,max_live_rows,rich_rows_seen,lines,max_line_objects,layout_us,max_slice_us,side_by_side_cells,layout");
    /* F13: every chapter in both layouts (portrait 240 x 432, landscape
     * 432 x 240 at the 360 px measure). */
    for (int layout = RA_LAYOUT_PORTRAIT; layout <= RA_LAYOUT_LANDSCAPE; ++layout)
    for (int font = RA_FONT_VIBES; font <= RA_FONT_INTER; ++font) {
        ra_font_family_set(font);
        for (int figures = 0; figures <= 1; ++figures) {
            current = 0;
            lv_display_set_rotation(lv_display_get_default(),
                                    layout == RA_LAYOUT_LANDSCAPE ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_0);
            ra_ui_t *ui = ra_ui_create(lv_screen_active(), callbacks);
            REQUIRE(ui);
            ra_ui_set_layout(ui, layout);
            REQUIRE(ra_ui_layout(ui) == layout);
            int rows = 0;
            max_live = 0;
            rich_rows = 0;
            cells_side = 0;
            shots_on = font == RA_FONT_VIBES && figures == 1;
            flowed_lines = 0;
            max_line_objs = 0;
            pages_ns = pages_max_ns = 0;
            for (; current < book.chapter_count; ++current) {
                chapter_view_t *v = views[current % 2];
                chapter_begin(&load, v, &book.chapters[current]);
                load.figures_on = figures;
                while (load.phase != CH_READY) REQUIRE(step() >= 0);
                rows += check_column(ui, v);
            }
            printf("%d,%d,%d,%d,%d,%d,%d,%d,%llu,%llu,%d,%d\n", font, figures, book.chapter_count, rows, max_live, rich_rows, flowed_lines,
                   max_line_objs,
                   (unsigned long long)(pages_ns / 1000), (unsigned long long)(pages_max_ns / 1000), cells_side, layout);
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
    /* RA_THEME=dark: build the reader in that theme. Default light. */
    const char *theme = getenv("RA_THEME");
    if (theme && !strcmp(theme, "dark")) ra_theme_set(RA_THEME_DARK);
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
    /* Run the reader's follow timers. There is no LCD in this test. */
    lv_timer_pause(lv_display_get_refr_timer(display));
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
    /* Word timings the device loader attached (chapters/chNN.words) and the
     * underline's moves while the book plays (Settings default: on). */
    unsigned timed_words = primary.chapter.word_used;
    uint32_t last_poll = 0, last_tick = 0;
    uint64_t max_host_us = 0;
    /* F13: turn the reader every 60 s of narration (portrait <-> landscape,
     * through the same re-layout the device runs): the audio checks below
     * must not notice, and the OS heap must not move. */
    unsigned rotations = 0;
    uint32_t next_turn = 60000;
    int layout = RA_LAYOUT_PORTRAIT;
    puts("played_ms,position_ms,max_drift_ms,largest_free,chapter,underruns,starves,segments,"
         "lv_free,lv_largest,lv_frag,turns,polls,overflow,min_lead_ms,lead_samples,"
         "max_loop_us,max_tick_us,max_host_us");
    for (;;) {
        uint64_t started = host_us();
        observe_lead();
        ra_audio_tick();
        observe_lead();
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

        lv_tick_inc(elapsed - last_tick);
        last_tick = elapsed;
        if (ra_ui_scroll_moving(ui)) lv_timer_handler();
        int next = chapter_at(book.chapters, book.chapter_count, current, st.pos_ms);
        if (next != current) {
            REQUIRE(next == current + 1 && preparing == next && load.phase == CH_READY);
            current = next;
            show_chapter(ui, views[current % 2], st.pos_ms);
            markers += views[current % 2]->fig_count;
            timed_words += views[current % 2]->chapter.word_used;
            last_page = -1;
        }
        if (current + 1 < book.chapter_count && preparing == current &&
            book.chapters[current + 1].start_ms <= (uint32_t)st.pos_ms + 20000u) {
            preparing++;
            chapter_begin(&load, views[preparing % 2], &book.chapters[preparing]);
        }
        if (elapsed >= next_turn && !st.ended && !ra_ui_busy(ui)) {
            next_turn += 60000;
            layout ^= 1;
            lv_display_set_rotation(display, layout ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_0);
            REQUIRE(ra_ui_set_layout(ui, layout) == 1);
            rotations++;
        }
        if (!polls || elapsed - last_poll >= 100 || st.ended) {
            last_poll = elapsed;
            polls++;
            ra_ui_update(ui, book.files[0].id, st.pos_ms, st.playing);
            check_pools(ui);
            int page = ra_ui_built_page(ui);
            if (page != last_page) {
                turns++;
                last_page = page;
                if (ra_ui_layout_overflow_px(ui) > 0) overflow++;
            }
        }
        check_trace();
        if (elapsed >= sample || st.ended) {
            ra_audio_perf_t p;
            ra_audio_get_perf(&p);
            lv_mem_monitor_t mem;
            lv_mem_monitor(&mem);
            printf("%u,%d,%d,%u,%d,%u,%u,%u,%zu,%zu,%u,%u,%u,%u,%u,%u,%u,%u,%llu\n",
                   elapsed, st.pos_ms, worst, hb_os_heap_largest(), current + 1, p.underruns,
                   p.starves, p.seg_prefetched, mem.free_size, mem.free_biggest_size,
                   mem.frag_pct, turns, polls, overflow, min_lead_ms, lead_samples,
                   p.max_loop_us, p.max_tick_us, (unsigned long long)max_host_us);
            REQUIRE(hb_os_heap_largest() == first && !p.underruns && !p.starves && worst <= 1);
            REQUIRE(!p.seg_prefetch_fail && !p.seg_prefetch_finished);
            REQUIRE(lv_mem_test() == LV_RESULT_OK);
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
        refill_sleep(delay);
        uint64_t work_us = host_us() - started;
        if (work_us > max_host_us) max_host_us = work_us;
    }
    ra_audio_close();
    for (int i = 0; i < 150 && ra_out_voices_busy(); ++i) {
        sim_advance(20000);
        ra_audio_tick();
    }
    REQUIRE(!ra_out_voices_busy());
    hb_os_free(views[1]);
    REQUIRE(hb_os_heap_largest() == sizeof arena);
    ra_ui_word_stats_t ws;
    ra_ui_word_stats(ui, &ws);
    ra_ui_destroy(ui);
    lv_display_delete(display);
    lv_deinit();
    fprintf(stderr, "PASS ticks=%u slow=%u frames=%llu markers=%d turns=%u overflow=%u restored=%u "
            "timed_words=%u word_moves=%u rotations=%u\n",
            ticks, slow, (unsigned long long)frames, markers, turns, overflow, hb_os_heap_largest(),
            timed_words, (unsigned)ws.moves, rotations);
    return 0;
}
