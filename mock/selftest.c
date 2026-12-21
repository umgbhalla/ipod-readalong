/*
 * selftest.c — scripted, synthetic-click end-to-end test for the ReadAlong
 * mock frontend. Drives the real LVGL widgets and the same C handlers a
 * mouse/touch user triggers (LV_EVENT_CLICKED sent to the real widget), with
 * a virtual clock in headless mode (or real time with --window).
 *
 * Flow: start narration -> follow across a page boundary -> pause 1 s ->
 * resume -> wake/re-anchor -> tap another sentence -> browse ahead -> Follow ->
 * rewind 15 s -> bookmark/quit -> relaunch/resume -> wrong-audio scenario.
 *
 * Exits non-zero if any check fails.
 */
#define _POSIX_C_SOURCE 200809L

#include "selftest.h"

#include "app.h"
#include "ra_rotate.h"
#include "lvgl.h"
#include "mock_backend.h"
#include "ra_package.h"
#include "ra_ui.h"
#include "ra_comp.h"
#include "ra_library.h"
#include "ra_setpanel.h"
#include "ra_widgets.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_figure.h"
#include "ra_inline.h"
#include "ra_rich.h"
#include "ra_depth.h"
#include "ra_transition.h"
#include "ra_search.h"
#include "ra_layout.h"
#include "src/misc/lv_text_private.h"   /* lv_text_encoded_get_char_id (word underline) */
#include "src/core/lv_obj_private.h"    /* ext_click_pad (hit boxes) */
#include "src/misc/lv_area_private.h"   /* lv_area_intersect / _increase */
#include "st_perm.h"

#include <math.h>

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const selftest_opts_t *o;
    int failures;
    int checks;
    int steps;
    int evidence_count;
    char sandbox[1024];
    char path_a[1200];   /* state file for phase A -> relaunch */
    char path_c[1200];   /* state file for wrong-audio phase */
    char path_d[1200];   /* state file for chapter-switch / not-narrated phase */
    int shot_mid;        /* F11b: st_shot of a frame mid-transition on purpose */
} st_t;

/* ---- small utilities ------------------------------------------------------ */

static uint64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void st_out(st_t *st, const char *fmt, ...)
{
    (void)st;
    va_list ap;
    va_start(ap, fmt);
    fputs("[selftest] ", stdout);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    va_end(ap);
}

static int obj_shown(lv_obj_t *o);
static int st_check(st_t *st, int cond, const char *fmt, ...)
{
    st->checks++;
    if(cond) return 1;
    st->failures++;
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    st_out(st, "    FAIL: %s", msg);
    return 0;
}

static void fmt_state(char *buf, size_t cap, const app_t *app)
{
    const ra_state_t *s = app_state(app);
    const ra_ui_t *ui = app_ui(app);
    const ra_media_t *m = app_last_media(app);
    if(s == NULL || ui == NULL) {
        snprintf(buf, cap, "(no state)");
        return;
    }
    snprintf(buf, cap,
             "media_ms=%d active=%d highlight=%d page=%d/%d(built=%d) follow=%d(ui=%d) playing=%d "
             "audio_ok=%d audio_id=%s status='%s'",
             (int)s->media_ms, (int)s->active_sentence, ra_ui_highlighted_sentence(ui),
             (int)s->page + 1, s->chapter ? s->chapter->page_count : 0, ra_ui_built_page(ui),
             (int)s->follow, ra_ui_follow_enabled_ui(ui), (int)s->playing, (int)s->audio_ok,
             m ? m->audio_id : "?", ra_ui_status_text(ui));
}

static int st_step_begin(st_t *st, const char *id, const char *title)
{
    st->steps++;
    st_out(st, "STEP %s  %s", id, title);
    return st->failures;
}

static void st_step_end(st_t *st, const char *id, int fail_before, const app_t *app,
                        const char *fmt, ...)
{
    char detail[700];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);
    char state[600];
    if(app != NULL) fmt_state(state, sizeof(state), app);
    else snprintf(state, sizeof(state), "(app destroyed)");
    st_out(st, "  %s %s | %s | %s", id, st->failures > fail_before ? "FAIL" : "PASS",
           detail, state);
}

static void advance_ms(st_t *st, app_t *app, int total_ms);

static void st_shot(st_t *st, app_t *app, const char *name)
{
    if(st->o->evidence_dir == NULL || app == NULL) return;
    /* F11b: evidence shows screens at rest; a played slide settles first
     * (a finger drag or an on-purpose mid-flight golden is shot as is). */
    for(int i = 0; !st->shot_mid && i < 30 && ra_trans_active() && !ra_trans_dragging(); i++) advance_ms(st, app, 10);
    char path[1400];
    snprintf(path, sizeof(path), "%s/%s.bmp", st->o->evidence_dir, name);
    if(app_screenshot(app, path) == 0) {
        st->evidence_count++;
        st_out(st, "    evidence: %s", path);
    }
    else {
        st_check(st, 0, "screenshot failed: %s", path);
    }
}

static int do_click(st_t *st, lv_obj_t *w, const char *what)
{
    if(w == NULL) {
        st_check(st, 0, "widget not found for click: %s", what);
        return -1;
    }
    lv_obj_send_event(w, LV_EVENT_CLICKED, NULL);
    return 0;
}

/* An action with no on-screen control (Rev 4): Play/Pause is the physical
 * key, Library the left-edge swipe, Settings the pull down from the top. */
static int do_cmd(st_t *st, ra_ui_t *ui, int id, const char *what)
{
    if(ui == NULL) {
        st_check(st, 0, "no reader for: %s", what);
        return -1;
    }
    ra_ui_command(ui, id);
    return 0;
}

/* Advance time: virtual (headless) or real (--window). In virtual mode every
 * 10 ms step increments the LVGL tick, advances the MOCK backend clock by the
 * same amount through app_tick(), and runs LVGL timers (the 10 Hz snapshot
 * poll timer fires on its own schedule). */
static void advance_ms(st_t *st, app_t *app, int total_ms)
{
    if(!st->o->use_window) {
        int done = 0;
        while(done < total_ms) {
            int step = total_ms - done;
            if(step > 10) step = 10;
            lv_tick_inc((uint32_t)step);
            app_tick(app, (uint32_t)step);
            lv_timer_handler();
            done += step;
        }
    }
    else {
        uint64_t t0 = mono_us();
        uint64_t last = t0;
        while((mono_us() - t0) / 1000ull < (uint64_t)total_ms) {
            uint64_t now = mono_us();
            uint32_t el = (uint32_t)((now - last) / 1000ull);
            if(el > 0) {
                app_tick(app, el);
                last += (uint64_t)el * 1000ull;
            }
            lv_timer_handler();
            usleep(2000);
        }
    }
}

static ra_ui_t *ui_of(app_t *app)
{
    return (ra_ui_t *)app_ui(app);
}

static const ra_chapter_t *ch_of(const app_t *app)
{
    ra_loaded_chapter_t *lc = app_loaded((app_t *)app);
    return lc ? &lc->ch : NULL;
}

/* Sentence that the core engine highlights at absolute media time ms, or -1. */
static int sentence_at(const ra_chapter_t *ch, int32_t ms)
{
    int c = ra_cue_at(ch, ms);
    if(c < 0) return -1;
    return ch->cues[c].kind == RA_CUE_TEXT ? (int)ch->cues[c].sentence : -1;
}

static void open_drawer(st_t *st, app_t *app)
{
    if(!ra_ui_drawer_open(app_ui(app))) {
        do_click(st, ra_ui_button(ui_of(app), RA_UI_BTN_DRAWER_TOGGLE), "Menu");
        lv_timer_handler();
    }
    st_check(st, ra_ui_drawer_open(app_ui(app)) == 1, "drawer should be open after tapping Menu");
}

static void close_drawer(st_t *st, app_t *app)
{
    if(ra_ui_drawer_open(app_ui(app))) {
        do_click(st, ra_ui_button(ui_of(app), RA_UI_BTN_DRAWER_DONE), "Done");
        lv_timer_handler();
    }
    st_check(st, ra_ui_drawer_open(app_ui(app)) == 0, "drawer should be closed after tapping Done");
}

/* The bottom strip offers Follow (one full-width target, always shown). */
/* F12: let a glide, fling or bounce of the reader column finish (the
 * clock runs on, as it does for a user). */
static void ui_settle(st_t *st, app_t *app)
{
    for(int i = 0; i < 100 && ui_of(app) != NULL && ra_ui_scroll_moving(ui_of(app)); i++) advance_ms(st, app, 10);
}

static int follow_btn_visible(app_t *app)
{
    lv_obj_t *b = ra_ui_button(ui_of(app), RA_UI_BTN_FOLLOW);
    return b != NULL && !lv_obj_has_flag(b, LV_OBJ_FLAG_HIDDEN) && ra_ui_strip_follow(ui_of(app));
}

/* ---- chapter / target selection helpers ---------------------------------- */

static int count_narrated_on_page(const ra_chapter_t *ch, int page, int except)
{
    int n = 0;
    for(int s = 0; s < ch->sentence_count; s++) {
        if((int)ch->sentence_page[s] == page && s != except && ch->sentence_cue[s] >= 0) n++;
    }
    return n;
}

/* Pick a narrated sentence to jump to via wake/re-anchor. Prefers a different
 * page that still has a second narrated sentence (for the tap test) and has
 * at least one later page (for the browse-ahead test). */
static int pick_wake_sentence(const app_t *app)
{
    const ra_chapter_t *ch = ch_of(app);
    const ra_state_t *s = app_state(app);
    int pages = ch->page_count;
    int best = -1;
    long best_score = -1000;
    for(int i = 0; i < ch->sentence_count; i++) {
        if(i == s->active_sentence) continue;
        int ci = ch->sentence_cue[i];
        if(ci < 0) continue;
        const ra_cue_t *c = &ch->cues[ci];
        if(c->kind != RA_CUE_TEXT || c->sentence != i) continue;
        int32_t target = (int32_t)c->start_ms + 50;
        if(target >= (int32_t)c->end_ms) target = (int32_t)c->start_ms;
        if(target >= (int32_t)ch->end_ms) continue;
        int pg = ch->sentence_page[i];
        long score = 0;
        if(pg != s->page) score += 4;
        if(pg >= 1) score += 2;
        if(pg < pages - 1) score += 2;
        if(count_narrated_on_page(ch, pg, i) > 0) score += 6;
        if((int32_t)c->start_ms >= s->media_ms + 1000) score += 3;
        else score -= 2;
        if(score > best_score) { best_score = score; best = i; }
    }
    return best;
}

/* Find a narrated sentence (with a clickable label widget) different from
 * `active`; prefers the currently built page. Returns -1 if none exists. */
static int find_tap_target(const app_t *app, int active, int *out_page, int *out_needs_browse)
{
    const ra_chapter_t *ch = ch_of(app);
    const ra_ui_t *ui = app_ui(app);
    const ra_state_t *s = ra_ui_state(ui);
    *out_needs_browse = 0;
    /* Paragraph flow: the fixture chapter nearly fits the 400 px view, so
     * only its last sentence can leave it when the reader scrolls (step 07
     * browses away from the sentence tapped here). */
    if(ra_ui_scroll_max(ui) < RA_UI_TEXT_COL_H / 2) {
        for(int x = ch->sentence_count - 1; x >= 0; x--) {
            if(x == active || ch->sentence_cue[x] < 0) continue;
            *out_page = ch->sentence_page[x];
            *out_needs_browse = ra_ui_sentence_widget((ra_ui_t *)ui, x) == NULL;
            return x;
        }
    }
    for(int x = 0; x < ch->sentence_count; x++) {
        if((int)ch->sentence_page[x] == s->page && x != active && ch->sentence_cue[x] >= 0 &&
           ra_ui_sentence_widget((ra_ui_t *)ui, x) != NULL) {
            *out_page = s->page;
            return x;
        }
    }
    for(int pg = 0; pg < ch->page_count; pg++) {
        if(pg == s->page) continue;
        for(int x = 0; x < ch->sentence_count; x++) {
            if((int)ch->sentence_page[x] == pg && x != active && ch->sentence_cue[x] >= 0) {
                *out_page = pg;
                *out_needs_browse = 1;
                return x;
            }
        }
    }
    return -1;
}

/* ======================================================================== *
 *  Phase A steps (app starts paused, fresh)                                 *
 * ======================================================================== */

static void step_start_narration(st_t *st, app_t *app)
{
    const char *id = "01";
    int fb = st_step_begin(st, id, "start narration (Open drawer -> Play -> Done; MOCK clock advances)");
    ra_ui_t *ui = ui_of(app);
    const ra_state_t *s = app_state(app);

    st_check(st, s->playing == 0, "app should start paused (selftest creates it with start_playing=0)");
    st_check(st, s->follow == 1 && ra_ui_follow_enabled_ui(ui) == 1, "fresh launch should be in follow mode");
    st_check(st, strcmp(ra_ui_status_text(ui), "Paused") == 0, "status should read 'Paused' (got '%s')", ra_ui_status_text(ui));
    st_check(st, !follow_btn_visible(app), "Follow button must be hidden while following");

    open_drawer(st, app);
    st_shot(st, app, "01_drawer_playback_paused");

    st_check(st, do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "Play") == 0, "click Play failed");
    lv_timer_handler();
    s = app_state(app);
    st_check(st, s->playing == 1 && app_last_media(app)->playing == 1, "MOCK backend should be playing after Play");
    st_check(st, mock_backend_playing(app_backend(app)) == 1, "mock_backend playing flag should be 1");
    st_check(st, ra_ui_follow_enabled_ui(ui) == 1, "follow should stay enabled after Play");
    st_check(st, strcmp(ra_ui_status_text(ui), "Narrating") == 0, "status should read 'Narrating' (got '%s')", ra_ui_status_text(ui));

    int32_t p0 = mock_backend_position(app_backend(app));
    close_drawer(st, app);
    advance_ms(st, app, 300);
    int32_t p1 = mock_backend_position(app_backend(app));
    s = app_state(app);
    st_check(st, p1 - p0 >= 300 && p1 - p0 <= 330, "MOCK clock should advance ~300 ms in 300 ms (advanced %d ms)", (int)(p1 - p0));
    st_check(st, s->media_ms > p0 && s->media_ms <= p1,
             "engine media_ms (%d) should track the 10 Hz snapshot between %d and %d", (int)s->media_ms, (int)p0, (int)p1);

    st_step_end(st, id, fb, app, "Play via drawer; no seek; MOCK clock %d -> %d ms in 300 ms (+%d)", (int)p0, (int)p1, (int)(p1 - p0));
}

static void step_page_boundary(st_t *st, app_t *app)
{
    const char *id = "02";
    int fb = st_step_begin(st, id, "follow across a page boundary (no seek; gaps must not turn the page)");
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    int pages = ch->page_count;

    if(!st_check(st, pages >= 2, "chapter %s needs >= 2 pages for the boundary test (has %d)", ch->id, pages)) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }

    const ra_state_t *s = app_state(app);
    int start_page = s->page;
    int last_page = start_page;
    int last_active = s->active_sentence;
    int crossed = 0;
    int32_t cross_ms = 0, cross_elapsed = 0;
    int gap_entries = 0;
    int gap_page_ok = 1;
    int max_elapsed = (int)(ch->end_ms - ch->start_ms) + 5000;

    for(int elapsed = 0; elapsed < max_elapsed && !crossed; elapsed += 10) {
        lv_tick_inc(10);
        app_tick(app, 10);
        lv_timer_handler();
        s = app_state(app);
        if(s->page != last_page || s->active_sentence != last_active) {
            if(s->page != last_page) {
                if(s->active_sentence < 0) {
                    gap_page_ok = 0;   /* page moved in a gap / unmatched range */
                }
                else if(s->page == ra_chapter_page_at(ch, s->active_sentence, s->media_ms)) {
                    crossed = 1;
                    cross_ms = s->media_ms;
                    cross_elapsed = elapsed;
                }
            }
            if(s->active_sentence < 0 && last_active >= 0) gap_entries++;
            last_page = s->page;
            last_active = s->active_sentence;
        }
        if(s->chapter_ended || s->media_ms >= (int32_t)ch->end_ms) break;
    }

    s = app_state(app);
    st_check(st, crossed, "page never advanced across a boundary in follow mode (page=%d media=%d ended=%d)",
             (int)s->page + 1, (int)s->media_ms, (int)s->chapter_ended);
    st_check(st, gap_page_ok, "page advanced automatically during a gap/unmatched cue");
    st_check(st, s->follow == 1, "follow should remain 1 after the automatic page turn");
    st_check(st, s->page != start_page, "page should differ from start page after crossing");
    st_check(st, s->active_sentence >= 0 && s->page == ra_chapter_page_at(ch, s->active_sentence, s->media_ms),
             "follow page (%d) should be the page of the active sentence (%d)", (int)s->page + 1,
             s->active_sentence >= 0 ? ra_chapter_page_at(ch, s->active_sentence, s->media_ms) + 1 : -1);
    ui_settle(st, app);
    s = app_state(app);
    st_check(st, ra_ui_row_in_view(ui, s->active_sentence) &&
                 (ra_ui_row_top(ui, s->active_sentence) - ra_ui_scroll_y(ui) <= RA_UI_FOLLOW_ZONE ||
                  ra_ui_scroll_y(ui) == ra_ui_scroll_max(ui)),
             "F12: the column followed: spoken sentence %d in view, top in the upper third or the column's end (top %d, view %d)",
             (int)s->active_sentence, (int)ra_ui_row_top(ui, s->active_sentence), (int)ra_ui_scroll_y(ui));
    st_check(st, ra_ui_highlighted_sentence(ui) == s->active_sentence,
             "highlighted sentence (%d) should equal active sentence (%d)",
             ra_ui_highlighted_sentence(ui), (int)s->active_sentence);
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page labels must fit inside the text area (overflow=%d px)",
             ra_ui_layout_overflow_px(ui));

    st_shot(st, app, "02_follow_page_turn");
    st_step_end(st, id, fb, app,
                "seek: none (auto page turn); page %d -> %d after +%d ms at media_ms=%d; %d gap/unmatched highlight clear(s)",
                start_page + 1, (int)s->page + 1, (int)cross_elapsed, (int)cross_ms, gap_entries);
}

static void step_pause_1s(st_t *st, app_t *app)
{
    const char *id = "03";
    int fb = st_step_begin(st, id, "pause for 1 s (Pause via drawer -> state saved on pause; clock and highlight freeze)");
    ra_ui_t *ui = ui_of(app);
    open_drawer(st, app);
    st_check(st, do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "Pause") == 0, "click Pause failed");
    lv_timer_handler();

    const ra_state_t *s = app_state(app);
    int32_t paused_at = mock_backend_position(app_backend(app));
    int paused_active = s->active_sentence;
    int paused_page = s->page;
    st_check(st, s->playing == 0 && mock_backend_playing(app_backend(app)) == 0, "MOCK backend should be paused");
    st_check(st, s->media_ms == paused_at, "engine media_ms (%d) should equal paused clock (%d)", (int)s->media_ms, (int)paused_at);
    st_check(st, strcmp(ra_ui_status_text(ui), "Paused") == 0, "status should read 'Paused' (got '%s')", ra_ui_status_text(ui));
    st_check(st, strcmp(ra_ui_notice_text(ui), "Position saved") != 0, "pause should not show the bookmark notice");

    /* Pause saved the listening position: verify the state file contents now. */
    ra_saved_pos_t sp;
    memset(&sp, 0, sizeof(sp));
    int loaded = ra_state_load(st->path_a, &sp) == 0;
    st_check(st, loaded, "state file %s should exist after pause", st->path_a);
    if(loaded) {
        st_check(st, strcmp(sp.book_id, app_manifest(app)->book_id) == 0, "saved book id mismatch");
        st_check(st, strcmp(sp.chapter_id, ch_of(app)->id) == 0, "saved chapter id mismatch");
        const char *tid = ra_state_active_text_id(s);
        st_check(st, strcmp(sp.text_id, tid) == 0, "saved text id '%s' should equal active text id '%s'", sp.text_id, tid);
        st_check(st, strcmp(sp.audio_id, ch_of(app)->audio_id) == 0, "saved audio id '%s' mismatch", sp.audio_id);
        st_check(st, sp.media_ms == paused_at, "saved media_ms (%d) should equal paused clock (%d)", (int)sp.media_ms, (int)paused_at);
    }

    st_shot(st, app, "03_drawer_paused");
    advance_ms(st, app, 1000);
    s = app_state(app);
    int32_t after = mock_backend_position(app_backend(app));
    st_check(st, after == paused_at, "MOCK clock advanced while paused (%d -> %d)", (int)paused_at, (int)after);
    st_check(st, s->media_ms == paused_at, "engine media_ms changed while paused (%d -> %d)", (int)paused_at, (int)s->media_ms);
    st_check(st, s->active_sentence == paused_active, "active sentence changed while paused");
    st_check(st, s->page == paused_page && ra_ui_highlighted_sentence(ui) == paused_active,
             "page/highlight changed while paused");

    st_step_end(st, id, fb, app,
                "seek: none; paused at %d ms; still %d ms after 1000 ms; state file saved on pause (media_ms=%d, text=%s)",
                (int)paused_at, (int)after, (int)paused_at, loaded ? sp.text_id : "?");
}

static void step_resume(st_t *st, app_t *app)
{
    const char *id = "04";
    int fb = st_step_begin(st, id, "resume (Play in the still-open drawer; clock advances from the paused position)");
    ra_ui_t *ui = ui_of(app);
    int32_t p0 = mock_backend_position(app_backend(app));
    st_check(st, do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "Play") == 0, "click Play failed");
    lv_timer_handler();
    const ra_state_t *s = app_state(app);
    st_check(st, s->playing == 1 && mock_backend_playing(app_backend(app)) == 1, "MOCK backend should be playing after resume");
    st_check(st, strcmp(ra_ui_status_text(ui), "Narrating") == 0, "status should read 'Narrating' (got '%s')", ra_ui_status_text(ui));
    close_drawer(st, app);
    advance_ms(st, app, 500);
    int32_t p1 = mock_backend_position(app_backend(app));
    s = app_state(app);
    st_check(st, p1 - p0 >= 500 && p1 - p0 <= 530, "MOCK clock should advance ~500 ms after resume (advanced %d ms)", (int)(p1 - p0));
    st_check(st, s->media_ms > p0 && s->media_ms <= p1, "engine media_ms (%d) should advance with snapshots after resume", (int)s->media_ms);
    st_check(st, s->playing == 1, "engine should still be playing");
    st_step_end(st, id, fb, app, "Play via drawer; no seek; MOCK clock %d -> %d ms (+%d in 500 ms)", (int)p0, (int)p1, (int)(p1 - p0));
}

static void step_wake_reanchor(st_t *st, app_t *app)
{
    const char *id = "05";
    int fb = st_step_begin(st, id, "wake / re-anchor (MOCK clock jumps without seek_ms; highlight + page re-anchor to snapshot)");
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    int target_sentence = pick_wake_sentence(app);
    if(!st_check(st, target_sentence >= 0, "no other narrated sentence available for wake/re-anchor")) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }
    const ra_cue_t *cue = &ch->cues[ch->sentence_cue[target_sentence]];
    int32_t target = (int32_t)cue->start_ms + 50;
    if(target >= (int32_t)cue->end_ms || target >= (int32_t)ch->end_ms) target = (int32_t)cue->start_ms;

    int32_t seeks_before = mock_backend_seek_count(app_backend(app));
    int32_t serial_before = mock_backend_seek_serial(app_backend(app));
    int32_t pos_before = mock_backend_position(app_backend(app));

    app_simulate_wake(app, target);
    lv_timer_handler();

    const ra_state_t *s = app_state(app);
    st_check(st, mock_backend_position(app_backend(app)) == target, "MOCK clock should jump to %d", (int)target);
    st_check(st, mock_backend_seek_serial(app_backend(app)) == serial_before + 1, "wake/re-anchor should bump seek_serial");
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks_before, "wake must not call seek_ms");
    st_check(st, s->media_ms == target, "engine media_ms (%d) should adopt re-anchored snapshot (%d)", (int)s->media_ms, (int)target);
    st_check(st, s->active_sentence == target_sentence, "active sentence (%d) should re-anchor to %d", (int)s->active_sentence, target_sentence);
    st_check(st, s->follow == 1, "follow should stay 1 across wake");
    st_check(st, s->page == (int)ch->sentence_page[target_sentence], "page (%d) should re-anchor to sentence page (%d)",
             (int)s->page + 1, (int)ch->sentence_page[target_sentence] + 1);
    ui_settle(st, app);
    st_check(st, ra_ui_row_in_view(ui, target_sentence), "F12: the column follows the re-anchored sentence into view");
    st_check(st, ra_ui_highlighted_sentence(ui) == target_sentence, "highlight (%d) should re-anchor to %d",
             ra_ui_highlighted_sentence(ui), target_sentence);

    st_shot(st, app, "04_after_wake_reanchor");
    st_step_end(st, id, fb, app,
                "seek: none (wake jump %d -> %d ms, seek_serial %d -> %d); active re-anchored to %d",
                (int)pos_before, (int)target, (int)serial_before, (int)serial_before + 1, target_sentence);
}

static void step_tap_sentence(st_t *st, app_t *app)
{
    const char *id = "06";
    int fb = st_step_begin(st, id, "tap another sentence (synthetic click on its LVGL label -> seek to cue start -> readback)");
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    const ra_state_t *s = app_state(app);

    int target = -1, target_page = -1, needs_browse = 0;
    int active_before = s->active_sentence;
    int page_before = s->page;
    target = find_tap_target(app, active_before, &target_page, &needs_browse);
    if(!st_check(st, target >= 0, "no other narrated sentence with a label to tap")) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }
    if(needs_browse) {
        st_out(st, "    note: no second narrated sentence on this page; browsing to page %d to tap sentence %d",
               target_page + 1, target);
        ra_ui_scroll_to_sentence(ui, target);   /* F12: the drag tests drive the pointer */
        lv_timer_handler();
    }

    lv_obj_t *label = ra_ui_sentence_widget(ui, target);
    if(!st_check(st, label != NULL, "label widget for sentence %d should be on the built page", target)) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }
    const ra_cue_t *cue = &ch->cues[ch->sentence_cue[target]];
    int32_t cue_start = (int32_t)cue->start_ms;
    int32_t seeks_before = mock_backend_seek_count(app_backend(app));
    int32_t serial_before = mock_backend_seek_serial(app_backend(app));

    lv_obj_send_event(label, LV_EVENT_CLICKED, NULL);
    lv_timer_handler();

    s = app_state(app);
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks_before + 1, "tapping a narrated sentence should issue exactly one seek");
    st_check(st, mock_backend_last_seek_requested(app_backend(app)) == cue_start, "requested seek (%d) should equal cue start (%d)",
             (int)mock_backend_last_seek_requested(app_backend(app)), (int)cue_start);
    st_check(st, mock_backend_last_seek_actual(app_backend(app)) == cue_start, "actual seek (%d) should equal cue start (%d)",
             (int)mock_backend_last_seek_actual(app_backend(app)), (int)cue_start);
    st_check(st, mock_backend_position(app_backend(app)) == cue_start, "MOCK clock should sit at cue start after the seek");
    st_check(st, mock_backend_seek_serial(app_backend(app)) == serial_before + 1, "seek_serial should increment once");
    st_check(st, s->media_ms == cue_start, "engine media_ms (%d) should equal cue start (%d) after readback", (int)s->media_ms, (int)cue_start);
    st_check(st, s->active_sentence == target, "highlighted active sentence (%d) should become tapped sentence %d", (int)s->active_sentence, target);
    st_check(st, s->follow == 1 && ra_ui_follow_enabled_ui(ui) == 1, "tapping a sentence should re-enable follow");
    st_check(st, s->page == (int)ch->sentence_page[target], "page (%d) should be the tapped sentence page (%d)",
             (int)s->page + 1, (int)ch->sentence_page[target] + 1);
    ui_settle(st, app);
    st_check(st, ra_ui_row_in_view(ui, target), "F12: the tapped sentence stays in view");
    st_check(st, ra_ui_highlighted_sentence(ui) == target, "visible highlight (%d) should be the tapped sentence %d",
             ra_ui_highlighted_sentence(ui), target);
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page labels must fit (overflow=%d px)", ra_ui_layout_overflow_px(ui));

    st_shot(st, app, "05_after_tap_sentence");
    st_step_end(st, id, fb, app,
                "seek requested=%d ms actual=%d ms (cue start; seek_serial %d -> %d); active %d -> %d (page %d -> %d)",
                (int)cue_start, (int)mock_backend_last_seek_actual(app_backend(app)),
                (int)serial_before, (int)serial_before + 1, active_before, target, page_before + 1, (int)s->page + 1);
}

static void step_browse_ahead(st_t *st, app_t *app)
{
    const char *id = "07";
    int fb = st_step_begin(st, id, "browse ahead (tap right page zone -> follow=0, Follow button shown, no seek, no clock change)");
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    const ra_state_t *s0 = app_state(app);
    int pages = ch->page_count;

    if(!st_check(st, pages >= 2, "chapter needs >= 2 pages to browse ahead")) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }

    /* Browse off the narrated page: ahead, or back when the playhead sits on
     * the last page (browsing onto the narrated page is not "away"). */
    int stepped_back = 0;
    int page_before = s0->page;
    int dir = +1;
    if(page_before >= pages - 1) {
        dir = -1;
        stepped_back = 1;
    }

    const ra_state_t *s = app_state(app);
    int active_before = s->active_sentence;
    int32_t media_before = s->media_ms;
    int32_t pos_before = mock_backend_position(app_backend(app));
    int32_t seeks_before = mock_backend_seek_count(app_backend(app));
    int total_before = ch->sentence_count;

    int32_t y_before = ra_ui_scroll_y(ui);
    /* Browse toward the far end: a short trip that leaves the spoken
     * sentence in the follow zone is no browsing away (follow rejoins). */
    if(dir > 0 && 2 * y_before >= ra_ui_scroll_max(ui)) dir = -1;
    ra_ui_browse(ui, dir);   /* a screen of scroll (step 29 drives the real pointer) */
    lv_timer_handler();

    s = app_state(app);
    st_check(st, s->page == page_before, "F12: scrolling leaves the core page alone (%d -> %d)", page_before + 1, (int)s->page + 1);
    /* Rev 4: the 400 px view holds nearly all of the fixture's 5-sentence
     * chapter (scroll max ~90): a screen of travel and "out of view" are
     * checked only where there is room (test_book runs them on the real
     * books' long chapters). */
    int room = ra_ui_scroll_max(ui) >= RA_UI_TEXT_COL_H / 2;    if(!room) st_out(st, "    fixture chapter fits the view (max %d): browse travel checked on real books", (int)ra_ui_scroll_max(ui));
    st_check(st, !room || (ra_ui_scroll_y(ui) - y_before) * dir > RA_UI_TEXT_COL_H / 2, "F12: the column scrolled a screen %s (%d -> %d)",
             dir > 0 ? "down" : "up", (int)y_before, (int)ra_ui_scroll_y(ui));
    st_check(st, ra_ui_strip_state(ui) == RA_UI_STRIP_BROWSING && strstr(ra_ui_strip_text(ui), "Now reading") != NULL &&
             ra_ui_strip_follow(ui),
             "browsing: strip B reads 'Now reading' and returns to the narration (is '%s')", ra_ui_strip_text(ui));
    st_check(st, s->follow == 0, "browsing should clear follow");
    st_check(st, ra_ui_follow_enabled_ui(ui) == 0, "UI follow state should be off while browsing");
    st_check(st, s->active_sentence == active_before, "browsing must not change the active sentence/playhead");
    st_check(st, s->media_ms == media_before, "browsing must not change media_ms (%d -> %d)", (int)media_before, (int)s->media_ms);
    st_check(st, mock_backend_position(app_backend(app)) == pos_before, "browsing must not move the MOCK clock");
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks_before, "browsing must not issue a seek");
    int active_on_page = s->active_sentence >= 0 && ra_ui_sentence_widget(ui, s->active_sentence) != NULL;
    st_check(st, ra_ui_highlighted_sentence(ui) == (active_on_page ? active_before : -1),
             "highlighted sentence (%d) must match whether the playhead sentence (%d) is in view",
             ra_ui_highlighted_sentence(ui), active_before);
    st_check(st, !room || !ra_ui_row_in_view(ui, active_before), "F12: browsed away: the spoken sentence is out of view");
    st_check(st, follow_btn_visible(app), "Follow button should be visible while browsing");
    st_check(st, strcmp(ra_ui_status_text(ui), "Browsing") == 0, "status should read 'Browsing' (got '%s')", ra_ui_status_text(ui));
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page labels must fit (overflow=%d px)", ra_ui_layout_overflow_px(ui));
    (void)total_before;

    st_shot(st, app, "06_browsing_follow_affordance");
    st_step_end(st, id, fb, app,
                "browse %d -> %d (tap %s page zone%s); seek: none (backend stays %d ms, seek_count=%d); Follow button shown",
                page_before + 1, (int)s->page + 1, dir > 0 ? "right" : "left",
                stepped_back ? ", playhead on the last page" : "",
                (int)pos_before, (int)seeks_before);
}

static void step_follow_again(st_t *st, app_t *app)
{
    const char *id = "08";
    int fb = st_step_begin(st, id, "Follow (tap the Follow button -> jump to playhead page, follow=1, highlight restored)");
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    const ra_state_t *s = app_state(app);
    int page_before = s->page;
    int active = s->active_sentence;
    int32_t media_before = s->media_ms;
    int32_t seeks_before = mock_backend_seek_count(app_backend(app));

    st_check(st, follow_btn_visible(app), "Follow button should be visible before clicking");
    if(!st_check(st, do_click(st, ra_ui_button(ui, RA_UI_BTN_FOLLOW), "Follow") == 0, "click Follow failed")) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }
    lv_timer_handler();

    s = app_state(app);
    int exp_page = active >= 0 ? ra_chapter_page_at(ch, active, s->media_ms) : page_before;
    st_check(st, s->follow == 1 && ra_ui_follow_enabled_ui(ui) == 1, "follow should be re-enabled");
    st_check(st, s->page == exp_page, "page (%d) should jump to the playhead page (%d)", (int)s->page + 1, exp_page + 1);
    st_check(st, ra_ui_scroll_moving(ui) == 2 || ra_ui_row_in_view(ui, active), "F12: Follow glides back to the spoken sentence");
    ui_settle(st, app);
    s = app_state(app);
    active = s->active_sentence;
    st_check(st, ra_ui_row_in_view(ui, active) && (ra_ui_row_top(ui, active) - ra_ui_scroll_y(ui) <= RA_UI_FOLLOW_ZONE ||
                                                   ra_ui_scroll_y(ui) == ra_ui_scroll_max(ui)),
             "F12: after the glide the spoken sentence sits in the upper third (or the column's end)");
    st_check(st, ra_ui_highlighted_sentence(ui) == active, "highlight (%d) should be restored to active sentence (%d)",
             ra_ui_highlighted_sentence(ui), active);
    st_check(st, !follow_btn_visible(app), "Follow button should hide after following");
    st_check(st, s->media_ms >= media_before, "Follow must not move the playhead back");
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks_before, "Follow must not seek");
    st_check(st, mock_backend_position(app_backend(app)) == media_before ||
             mock_backend_position(app_backend(app)) >= media_before, "MOCK clock should keep moving forward only");
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page labels must fit (overflow=%d px)", ra_ui_layout_overflow_px(ui));

    st_shot(st, app, "07_after_follow");
    st_step_end(st, id, fb, app, "browse page %d -> follow page %d; seek: none (seek_count=%d); active=%d",
                page_before + 1, (int)s->page + 1, (int)seeks_before, active);
}

static void step_rewind15(st_t *st, app_t *app)
{
    const char *id = "09";
    int fb = st_step_begin(st, id, "rewind 15 s (Open drawer -> Rewind 15s -> seek requested vs actual -> readback highlight/page)");
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);

    open_drawer(st, app);
    const ra_state_t *s = app_state(app);
    int32_t media_before = s->media_ms;
    int page_before = s->page;
    int32_t expected_req = media_before - 15000;
    if(expected_req < 0) expected_req = 0;
    int32_t expected_actual = expected_req;
    if(expected_actual < 0) expected_actual = 0;
    if(expected_actual > mock_backend_duration(app_backend(app))) expected_actual = mock_backend_duration(app_backend(app));
    int32_t seeks_before = mock_backend_seek_count(app_backend(app));
    int32_t serial_before = mock_backend_seek_serial(app_backend(app));

    if(!st_check(st, do_click(st, ra_ui_button(ui, RA_UI_BTN_REWIND15), "Rewind 15s") == 0, "click Rewind 15s failed")) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }
    lv_timer_handler();

    s = app_state(app);
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks_before + 1, "Rewind 15s should issue exactly one seek");
    st_check(st, mock_backend_last_seek_requested(app_backend(app)) == expected_req,
             "requested seek (%d) should equal max(0, media_ms - 15000) = %d",
             (int)mock_backend_last_seek_requested(app_backend(app)), (int)expected_req);
    st_check(st, mock_backend_last_seek_actual(app_backend(app)) == expected_actual,
             "actual landed seek (%d) should equal clamped target (%d)",
             (int)mock_backend_last_seek_actual(app_backend(app)), (int)expected_actual);
    st_check(st, mock_backend_seek_serial(app_backend(app)) == serial_before + 1, "seek_serial should increment once");
    st_check(st, mock_backend_position(app_backend(app)) == expected_actual, "MOCK clock should equal landed target");
    st_check(st, s->media_ms == expected_actual, "engine media_ms (%d) should equal readback (%d)", (int)s->media_ms, (int)expected_actual);
    st_check(st, s->follow == 1, "rewind should re-enable follow");

    int exp_active = sentence_at(ch, expected_actual);
    int exp_page = exp_active >= 0 ? ra_chapter_page_at(ch, exp_active, s->media_ms) : page_before;
    st_check(st, s->active_sentence == exp_active, "active sentence (%d) should match cue at %d ms (%d)",
             (int)s->active_sentence, (int)expected_actual, exp_active);
    st_check(st, s->page == exp_page, "page (%d) should be %d after rewind readback", (int)s->page + 1, exp_page + 1);
    st_check(st, ra_ui_built_page(ui) == s->page, "built page should equal state page");
    st_check(st, ra_ui_highlighted_sentence(ui) == exp_active, "highlight (%d) should match active (%d) after rewind",
             ra_ui_highlighted_sentence(ui), exp_active);
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page labels must fit (overflow=%d px)", ra_ui_layout_overflow_px(ui));

    st_shot(st, app, "08_after_rewind15_drawer");
    st_step_end(st, id, fb, app,
                "seek requested=%d ms actual=%d ms (from media_ms=%d; seek_serial %d -> %d); active=%d",
                (int)expected_req, (int)mock_backend_last_seek_actual(app_backend(app)), (int)media_before,
                (int)serial_before, (int)serial_before + 1, exp_active);
}

static void step_bookmark(st_t *st, app_t *app)
{
    const char *id = "10";
    int fb = st_step_begin(st, id, "bookmark (Save listening position -> verify state file contents + notice)");
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    const ra_state_t *s = app_state(app);

    int hi_before = ra_ui_highlighted_sentence(ui);   /* a gap keeps the sentence before it */
    open_drawer(st, app);
    if(!st_check(st, do_click(st, ra_ui_button(ui, RA_UI_BTN_BOOKMARK), "Save listening position") == 0, "click bookmark failed")) {
        st_step_end(st, id, fb, app, "seek: none");
        return;
    }
    lv_timer_handler();

    s = app_state(app);
    const char *exp_text = ra_state_active_text_id(s);
    ra_saved_pos_t sp;
    memset(&sp, 0, sizeof(sp));
    int loaded = ra_state_load(st->path_a, &sp) == 0;
    st_check(st, loaded, "state file %s should exist after bookmark", st->path_a);
    if(loaded) {
        st_check(st, strcmp(sp.book_id, app_manifest(app)->book_id) == 0, "saved book id '%s' mismatch", sp.book_id);
        st_check(st, strcmp(sp.chapter_id, ch->id) == 0, "saved chapter id '%s' should be '%s'", sp.chapter_id, ch->id);
        st_check(st, strcmp(sp.text_id, exp_text) == 0, "saved text id '%s' should be active text id '%s'", sp.text_id, exp_text);
        st_check(st, strcmp(sp.audio_id, ch->audio_id) == 0, "saved audio id '%s' should be '%s'", sp.audio_id, ch->audio_id);
        st_check(st, sp.media_ms == s->media_ms, "saved media_ms (%d) should equal authoritative media_ms (%d)", (int)sp.media_ms, (int)s->media_ms);
    }
    st_check(st, strcmp(ra_ui_notice_text(ui), "Position saved") == 0, "notice should read 'Position saved' (got '%s')", ra_ui_notice_text(ui));
    st_check(st, ra_ui_highlighted_sentence(ui) == hi_before, "bookmark must not disturb highlight (%d -> %d)", hi_before,
             ra_ui_highlighted_sentence(ui));

    st_shot(st, app, "09_drawer_bookmark_saved");
    st_step_end(st, id, fb, app, "seek: none; saved book=%s chapter=%s text=%s audio=%s media_ms=%d -> %s",
                loaded ? sp.book_id : "?", loaded ? sp.chapter_id : "?", loaded ? (sp.text_id[0] ? sp.text_id : "(gap)") : "?",
                loaded ? sp.audio_id : "?", loaded ? (int)sp.media_ms : -1, st->path_a);
}

static void step_quit(st_t *st, app_t *app, ra_saved_pos_t *out_saved)
{
    const char *id = "11";
    int fb = st_step_begin(st, id, "quit (save position on quit, verify file, close the app)");
    const ra_state_t *s = app_state(app);
    int32_t media_at_quit = s->media_ms;
    int active_at_quit = s->active_sentence;

    app_request_quit(app);
    st_check(st, app_quit_requested(app) == 1, "quit flag should be set");
    st_check(st, mock_backend_seek_count(app_backend(app)) >= 0, "sanity");

    ra_saved_pos_t sp;
    memset(&sp, 0, sizeof(sp));
    int loaded = ra_state_load(st->path_a, &sp) == 0;
    st_check(st, loaded, "state file %s should exist after quit", st->path_a);
    if(loaded) {
        st_check(st, sp.media_ms == media_at_quit, "saved media_ms (%d) should equal media_ms at quit (%d)", (int)sp.media_ms, (int)media_at_quit);
        st_check(st, strcmp(sp.chapter_id, ch_of(app)->id) == 0, "saved chapter id '%s' should be '%s'", sp.chapter_id, ch_of(app)->id);
        st_check(st, strcmp(sp.audio_id, ch_of(app)->audio_id) == 0, "saved audio id '%s' should be '%s'", sp.audio_id, ch_of(app)->audio_id);
        if(out_saved) *out_saved = sp;
    }

    st_step_end(st, id, fb, app, "seek: none; saved on quit media_ms=%d active=%d -> %s", (int)media_at_quit, active_at_quit,
                loaded ? st->path_a : "?");
    app_destroy(app);
}

/* ======================================================================== *
 *  Phase B: relaunch from the saved state file                              *
 * ======================================================================== */

static void step_relaunch_resume(st_t *st, const app_opts_t *base, const ra_saved_pos_t *saved)
{
    const char *id = "12";
    int fb = st_step_begin(st, id, "relaunch / resume (same package + state file, --fresh NOT set: confirm book+chapter+audio, restore position)");

    app_opts_t ao = *base;
    ao.fresh = 0;
    ao.wrong_audio = 0;
    ao.start_playing = 0;
    ao.state_path = st->path_a;
    ao.headless = st->o->use_window ? 0 : 1;

    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "relaunch failed: %s", err)) {
        st_out(st, "  %s FAIL | seek: none | (no app)", id);
        return;
    }
    ra_ui_t *ui = ui_of(app);
    const ra_state_t *s = app_state(app);
    const ra_chapter_t *ch = ch_of(app);
    const ra_media_t *m = app_last_media(app);

    int32_t exp_pos = ra_chapter_resume_ms(ch, saved->media_ms);
    st_check(st, app_restored_from_state(app) == 1, "state file should be accepted (book+chapter+audio match)");
    st_check(st, app_chapter_index(app) == ra_manifest_find_chapter(app_manifest(app), saved->chapter_id),
             "restored chapter index (%d) should match saved chapter '%s'", app_chapter_index(app), saved->chapter_id);
    st_check(st, strcmp(ch->id, saved->chapter_id) == 0, "loaded chapter '%s' should equal saved '%s'", ch->id, saved->chapter_id);
    st_check(st, strcmp(m->audio_id, saved->audio_id) == 0 && strcmp(m->audio_id, ch->audio_id) == 0,
             "MOCK audio id '%s' should match saved '%s' and chapter '%s'", m->audio_id, saved->audio_id, ch->audio_id);
    st_check(st, m->position_ms == exp_pos, "MOCK clock (%d) should be restored to %d ms", (int)m->position_ms, (int)exp_pos);
    st_check(st, mock_backend_position(app_backend(app)) == exp_pos, "mock backend position should equal restored position");
    st_check(st, s->media_ms == exp_pos, "engine media_ms (%d) should equal restored position (%d)", (int)s->media_ms, (int)exp_pos);
    st_check(st, s->audio_ok == 1, "audio identity should be verified ok after relaunch");
    st_check(st, s->follow == 1 && ra_ui_follow_enabled_ui(ui) == 1, "restored session should be in follow mode");
    st_check(st, s->playing == 0, "restored session should start paused in this phase");
    st_check(st, strcmp(ra_ui_status_text(ui), "Paused") == 0, "status should read 'Paused' after restore (got '%s')", ra_ui_status_text(ui));

    int exp_active = sentence_at(ch, exp_pos);
    int exp_page = exp_active >= 0 ? ra_chapter_page_at(ch, exp_active, s->media_ms) : 0;
    st_check(st, s->active_sentence == exp_active, "active sentence (%d) should equal cue at restored position (%d)",
             (int)s->active_sentence, exp_active);
    st_check(st, s->page == exp_page, "page (%d) should equal %d after restore", (int)s->page + 1, exp_page + 1);
    st_check(st, ra_ui_built_page(ui) == exp_page, "built page should equal restored page");
    st_check(st, ra_ui_highlighted_sentence(ui) == exp_active, "highlight (%d) should equal %d after restore",
             ra_ui_highlighted_sentence(ui), exp_active);
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page labels must fit (overflow=%d px)", ra_ui_layout_overflow_px(ui));

    st_shot(st, app, "10_relaunched_restored_paused");

    /* Resume playback from the restored position using the drawer Play button. */
    open_drawer(st, app);
    st_check(st, do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "Play (relaunch)") == 0, "click Play failed after relaunch");
    lv_timer_handler();
    close_drawer(st, app);
    advance_ms(st, app, 600);
    s = app_state(app);
    int32_t expected_clock = exp_pos + 600;
    if(expected_clock > mock_backend_duration(app_backend(app))) expected_clock = mock_backend_duration(app_backend(app));
    st_check(st, mock_backend_playing(app_backend(app)) == 1 || expected_clock >= mock_backend_duration(app_backend(app)),
             "MOCK backend should be playing after Play on relaunch");
    st_check(st, mock_backend_position(app_backend(app)) == expected_clock, "MOCK clock (%d) should be restored+600 = %d",
             (int)mock_backend_position(app_backend(app)), (int)expected_clock);
    st_check(st, s->media_ms > exp_pos && s->media_ms <= expected_clock, "engine media_ms (%d) should advance from restored position after resume",
             (int)s->media_ms);
    st_check(st, s->follow == 1 || expected_clock >= mock_backend_duration(app_backend(app)), "follow should stay enabled after resume");

    st_step_end(st, id, fb, app,
                "restored chapter=%s media_ms=%d (saved %d) active=%d; then Play -> MOCK clock %d -> %d ms after 600 ms; seek: none on restore",
                ch->id, (int)exp_pos, (int)saved->media_ms, exp_active, (int)exp_pos, (int)mock_backend_position(app_backend(app)));

    app_request_quit(app);
    app_destroy(app);
}

/* ======================================================================== *
 *  Phase C: wrong audio id scenario                                         *
 * ======================================================================== */

static void step_wrong_audio(st_t *st, const app_opts_t *base)
{
    const char *id = "13";
    int fb = st_step_begin(st, id, "wrong audio (--wrong-audio: follow disabled, highlight cleared, warning shown, taps do not seek)");

    app_opts_t ao = *base;
    ao.fresh = 1;
    ao.wrong_audio = 1;
    ao.start_playing = 1;     /* even with the wrong track playing, nothing may highlight */
    ao.state_path = st->path_c;
    ao.headless = st->o->use_window ? 0 : 1;

    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "wrong-audio launch failed: %s", err)) {
        st_out(st, "  %s FAIL | seek: none | (no app)", id);
        return;
    }
    ra_ui_t *ui = ui_of(app);
    const ra_state_t *s = app_state(app);
    const ra_chapter_t *ch = ch_of(app);
    const ra_media_t *m = app_last_media(app);

    st_check(st, strcmp(m->audio_id, ch->audio_id) != 0, "MOCK backend should report a different audio_id ('%s' vs '%s')",
             m->audio_id, ch->audio_id);
    st_check(st, s->has_audio == 1 && s->audio_ok == 0, "engine should flag audio_ok=0");
    st_check(st, s->follow == 0 && ra_ui_follow_enabled_ui(ui) == 0, "follow must be disabled under wrong audio");
    st_check(st, !follow_btn_visible(app), "Follow button must be hidden under wrong audio");
    st_check(st, ra_ui_wrong_audio_ui(ui) == 1, "UI should be in wrong-audio state");
    st_check(st, s->active_sentence == -1 && s->active_cue == -1, "no cue/sentence may be active under wrong audio");
    st_check(st, ra_ui_highlighted_sentence(ui) == -1, "no sentence may be highlighted under wrong audio");
    st_check(st, strcmp(ra_ui_status_text(ui), "Wrong audio") == 0, "status should read 'Wrong audio' (got '%s')", ra_ui_status_text(ui));

    int32_t engine_before = s->media_ms;
    int32_t start_pos = mock_backend_position(app_backend(app));
    int page_before = s->page;
    int32_t seeks_before = mock_backend_seek_count(app_backend(app));
    int32_t serial_before = mock_backend_seek_serial(app_backend(app));

    advance_ms(st, app, 500);
    s = app_state(app);
    st_check(st, mock_backend_position(app_backend(app)) >= start_pos + 480, "the (wrong) MOCK track keeps playing during the 500 ms wait");
    st_check(st, s->media_ms == engine_before, "engine media_ms (%d) must not adopt the wrong track's clock (%d)", (int)s->media_ms, (int)engine_before);
    st_check(st, s->audio_ok == 0 && s->follow == 0, "wrong-audio flags should persist across snapshot polls");
    st_check(st, ra_ui_highlighted_sentence(ui) == -1 && s->active_sentence == -1, "highlight must stay cleared");

    /* Tapping a sentence in wrong-audio state must not seek or highlight. */
    lv_obj_t *label = ra_ui_sentence_widget(ui, 0);
    if(st_check(st, label != NULL, "page 0 should still render sentence labels under wrong audio")) {
        lv_obj_send_event(label, LV_EVENT_CLICKED, NULL);
        lv_timer_handler();
    }
    s = app_state(app);
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks_before, "tapping a sentence under wrong audio must not seek");
    st_check(st, mock_backend_seek_serial(app_backend(app)) == serial_before, "seek_serial must not change under wrong audio");
    st_check(st, s->follow == 0 && s->active_sentence == -1 && ra_ui_highlighted_sentence(ui) == -1,
             "wrong-audio tap must not enable follow or highlight");
    st_check(st, s->page == page_before, "tap under wrong audio should not change page");

    /* Even a synthetic click on the hidden Follow button must not enable follow. */
    do_click(st, ra_ui_button(ui, RA_UI_BTN_FOLLOW), "Follow (hidden)");
    lv_timer_handler();
    s = app_state(app);
    st_check(st, s->follow == 0 && ra_ui_follow_enabled_ui(ui) == 0, "Follow must stay disabled even if its handler is invoked");
    st_check(st, ra_ui_highlighted_sentence(ui) == -1, "highlight must stay cleared after Follow attempt");
    st_check(st, strcmp(ra_ui_status_text(ui), "Wrong audio") == 0, "status should still read 'Wrong audio' (got '%s')", ra_ui_status_text(ui));

    st_shot(st, app, "11_wrong_audio_warning");
    st_step_end(st, id, fb, app,
                "audio_id='%s' (chapter expects '%s'); 500 ms of wrong-track play: clock %d -> %d ms, engine stayed %d ms; tap/Follow issued no seek (seek_count=%d)",
                m->audio_id, ch->audio_id, (int)start_pos, (int)mock_backend_position(app_backend(app)), (int)engine_before, (int)seeks_before);

    app_request_quit(app);
    app_destroy(app);
}


/* ======================================================================== *
 *  Phase D: chapter list switching, in-session resume, unmatched sentence   *
 * ======================================================================== */

/* Find a chapter (other than skip_index) that has an un-narrated sentence.
 * Loads chapters with the same package loader, without touching the app. */
static int find_chapter_with_unmatched(st_t *st, const ra_manifest_t *m, int skip_index,
                                       int *out_sentence)
{
    for(int i = 0; i < m->chapter_count; i++) {
        if(i == skip_index) continue;
        ra_loaded_chapter_t *tmp = (ra_loaded_chapter_t *)calloc(1, sizeof(*tmp));
        if(tmp == NULL) continue;
        char e[RA_PKG_ERR_CAP];
        e[0] = '\0';
        if(ra_chapter_load(st->o->package_dir, &m->chapters[i], tmp, e, sizeof(e)) == 0) {
            int found = -1;
            for(int s = 0; s < tmp->ch.sentence_count; s++) {
                if(tmp->ch.sentence_cue[s] < 0) { found = s; break; }
            }
            ra_chapter_unload(tmp);
            free(tmp);
            if(found >= 0) {
                if(out_sentence) *out_sentence = found;
                return i;
            }
        }
        else {
            ra_chapter_unload(tmp);
            free(tmp);
        }
    }
    return -1;
}

static void step_chapter_switch_unmatched(st_t *st, const app_opts_t *base)
{
    const char *id = "14";
    int fb = st_step_begin(st, id, "chapter list switch + un-narrated sentence (seek to chapter start, 'Not narrated' with no seek, in-session resume)");

    /* Fresh paused launch of the same package, separate state file. */
    app_opts_t ao = *base;
    ao.fresh = 1;
    ao.wrong_audio = 0;
    ao.start_playing = 0;
    ao.state_path = st->path_d;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "phase D launch failed: %s", err)) {
        st_out(st, "  %s FAIL | seek: none | (no app)", id);
        return;
    }
    ra_ui_t *ui = ui_of(app);
    const ra_manifest_t *m = app_manifest(app);
    if(!st_check(st, m->chapter_count >= 2, "package needs >= 2 chapters to exercise the chapter list")) {
        st_step_end(st, id, fb, app, "seek: none");
        app_request_quit(app);
        app_destroy(app);
        return;
    }

    /* Move the playhead a little so in-session resume is non-trivial, then pause. */
    open_drawer(st, app);
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "Play (phase D)");
    lv_timer_handler();
    advance_ms(st, app, 500);
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "Pause (phase D)");
    lv_timer_handler();
    int32_t resume0 = mock_backend_position(app_backend(app));
    st_check(st, app_state(app)->playing == 0, "phase D app should be paused before switching chapters");
    int old_index = app_chapter_index(app);
    const char *old_id = m->chapters[old_index].id;
    int old_seek_count = (int)mock_backend_seek_count(app_backend(app));

    /* Choose a chapter with an un-narrated sentence if the package has one. */
    int unmatched_s = -1;
    int target = find_chapter_with_unmatched(st, m, old_index, &unmatched_s);
    int has_unmatched = (target >= 0);
    if(!has_unmatched) target = (old_index == 0) ? 1 : 0;

    /* Click the chapter row in the open drawer (real LVGL button event). */
    lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + target);
    if(!st_check(st, row != NULL, "chapter row widget %d should exist", target)) {
        st_step_end(st, id, fb, app, "seek: none");
        app_request_quit(app);
        app_destroy(app);
        return;
    }
    lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
    lv_timer_handler();

    const ra_chapter_meta_t *meta_t = &m->chapters[target];
    const ra_chapter_t *ch = ch_of(app);
    const ra_state_t *s = app_state(app);
    int32_t exp_start = (int32_t)meta_t->start_ms;
    st_check(st, app_chapter_index(app) == target, "current chapter (%d) should become %d", app_chapter_index(app), target);
    st_check(st, strcmp(ch->id, meta_t->id) == 0, "loaded chapter '%s' should be '%s'", ch->id, meta_t->id);
    st_check(st, mock_backend_seek_count(app_backend(app)) == old_seek_count + 1, "chapter switch should seek exactly once");
    st_check(st, mock_backend_last_seek_requested(app_backend(app)) == exp_start,
             "chapter switch seek requested (%d) should be the new chapter start (%d)",
             (int)mock_backend_last_seek_requested(app_backend(app)), (int)exp_start);
    st_check(st, mock_backend_last_seek_actual(app_backend(app)) == exp_start,
             "chapter switch seek actual (%d) should be %d", (int)mock_backend_last_seek_actual(app_backend(app)), (int)exp_start);
    st_check(st, mock_backend_position(app_backend(app)) == exp_start, "MOCK clock should sit at the new chapter start");
    st_check(st, s->media_ms == exp_start, "engine media_ms (%d) should equal chapter start (%d)", (int)s->media_ms, (int)exp_start);
    st_check(st, s->follow == 1 && ra_ui_follow_enabled_ui(ui) == 1, "new chapter should open in follow mode");
    st_check(st, s->playing == 0, "paused state should carry across the chapter switch");
    st_check(st, ra_ui_drawer_open(app_ui(app)) == 0, "Contents closes once the chosen chapter is ready");
    st_check(st, ra_ui_strip_state(ui) == RA_UI_STRIP_BACK_TO && strstr(ra_ui_strip_text(ui), "Back to where I was") != NULL,
             "after a Contents jump strip B offers 'Back to where I was' (is '%s')", ra_ui_strip_text(ui));

    int exp_active = sentence_at(ch, exp_start);
    int exp_page = exp_active >= 0 ? ra_chapter_page_at(ch, exp_active, s->media_ms) : 0;
    st_check(st, s->active_sentence == exp_active, "active sentence (%d) should match cue at chapter start (%d)", (int)s->active_sentence, exp_active);
    st_check(st, s->page == exp_page, "page (%d) should be %d in the new chapter", (int)s->page + 1, exp_page + 1);
    st_check(st, ra_ui_built_page(ui) == exp_page, "built page should equal new chapter page");
    st_check(st, ra_ui_highlighted_sentence(ui) == exp_active, "highlight (%d) should match active (%d) in new chapter",
             ra_ui_highlighted_sentence(ui), exp_active);
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "new chapter page labels must fit (overflow=%d px)", ra_ui_layout_overflow_px(ui));

    ra_saved_pos_t sp;
    memset(&sp, 0, sizeof(sp));
    int loaded = ra_state_load(st->path_d, &sp) == 0;
    st_check(st, loaded && strcmp(sp.chapter_id, meta_t->id) == 0 && sp.media_ms == exp_start,
             "state file should follow the chapter change (chapter=%s media_ms=%d)",
             loaded ? sp.chapter_id : "?", loaded ? (int)sp.media_ms : -1);

    st_shot(st, app, "12_chapter_switched");

    /* Un-narrated sentence: browse to its page, tap it, expect "Not narrated" and NO seek. */
    int unmatched_seek_delta = 0;
    int unmatched_status_ok = 0;
    if(has_unmatched) {
        close_drawer(st, app);
        int upage = (int)ch->sentence_page[unmatched_s];
        while(app_state(app)->page != upage) {
            int dir = upage > app_state(app)->page ? +1 : -1;
            ra_ui_browse(ui, dir);
            lv_timer_handler();
        }
        s = app_state(app);
        int active_before = s->active_sentence;
        int32_t media_before = s->media_ms;
        int32_t pos_before = mock_backend_position(app_backend(app));
        int32_t seeks_before = mock_backend_seek_count(app_backend(app));
        int32_t serial_before = mock_backend_seek_serial(app_backend(app));
        int follow_before = s->follow;

        lv_obj_t *ulabel = ra_ui_sentence_widget(ui, unmatched_s);
        st_check(st, ulabel != NULL, "un-narrated sentence %d should have a label on page %d", unmatched_s, upage + 1);
        if(ulabel != NULL) {
            lv_obj_send_event(ulabel, LV_EVENT_CLICKED, NULL);
            lv_timer_handler();
        }
        s = app_state(app);
        unmatched_seek_delta = (int)(mock_backend_seek_count(app_backend(app)) - seeks_before);
        int exp_hi = (active_before >= 0 && ra_chapter_page_at(ch, active_before, s->media_ms) == (int)s->page) ? active_before : -1;
        st_check(st, unmatched_seek_delta == 0, "tapping an un-narrated sentence must not seek (seek_count delta=%d)", unmatched_seek_delta);
        st_check(st, mock_backend_position(app_backend(app)) == pos_before, "tapping an un-narrated sentence must not move the MOCK clock");
        st_check(st, mock_backend_seek_serial(app_backend(app)) == serial_before, "seek_serial must not change for an un-narrated sentence");
        st_check(st, s->active_sentence == active_before, "un-narrated tap must not change the active sentence");
        st_check(st, s->media_ms == media_before, "un-narrated tap must not change media_ms");
        st_check(st, s->follow == follow_before, "un-narrated tap must not enable follow");
        st_check(st, strcmp(ra_ui_notice_text(ui), "Not narrated") == 0, "notice should read 'Not narrated' (got '%s')", ra_ui_notice_text(ui));
        st_check(st, strcmp(ra_ui_status_text(ui), "Not narrated") == 0, "status should read 'Not narrated' (got '%s')", ra_ui_status_text(ui));
        st_check(st, ra_ui_highlighted_sentence(ui) == exp_hi, "visible highlight (%d) should stay %d after un-narrated tap",
                 ra_ui_highlighted_sentence(ui), exp_hi);
        unmatched_status_ok = (strcmp(ra_ui_notice_text(ui), "Not narrated") == 0);
        st_shot(st, app, "13_not_narrated_status");
    }
    else {
        st_out(st, "    note: package has no un-narrated sentence; 'Not narrated' tap path not exercised");
        close_drawer(st, app);
    }

    /* Switch back to the first chapter: in-session resume at the old position. */
    open_drawer(st, app);
    int back_to = old_index;
    lv_obj_t *back_row = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + back_to);
    int32_t seeks_before_back = mock_backend_seek_count(app_backend(app));
    if(st_check(st, back_row != NULL, "chapter row widget %d should exist", back_to)) {
        lv_obj_send_event(back_row, LV_EVENT_CLICKED, NULL);
        lv_timer_handler();
    }
    s = app_state(app);
    ch = ch_of(app);
    st_check(st, app_chapter_index(app) == back_to, "switching back should select chapter %d (got %d)", back_to, app_chapter_index(app));
    st_check(st, strcmp(ch->id, old_id) == 0, "chapter '%s' should be reloaded (got '%s')", old_id, ch->id);
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks_before_back + 1, "switching back should seek exactly once");
    st_check(st, mock_backend_last_seek_requested(app_backend(app)) == resume0,
             "switching back should request the in-session resume position %d ms (requested %d)",
             (int)resume0, (int)mock_backend_last_seek_requested(app_backend(app)));
    st_check(st, mock_backend_last_seek_actual(app_backend(app)) == resume0, "switching back seek actual (%d) should be %d",
             (int)mock_backend_last_seek_actual(app_backend(app)), (int)resume0);
    st_check(st, mock_backend_position(app_backend(app)) == resume0 && s->media_ms == resume0,
             "clock/media_ms should resume at %d ms", (int)resume0);
    int back_active = sentence_at(ch, resume0);
    int back_page = back_active >= 0 ? ra_chapter_page_at(ch, back_active, s->media_ms) : 0;
    st_check(st, s->active_sentence == back_active, "resume active sentence (%d) should match cue at %d ms (%d)",
             (int)s->active_sentence, (int)resume0, back_active);
    st_check(st, s->page == back_page && ra_ui_built_page(ui) == back_page, "resume page (%d) should be %d", (int)s->page + 1, back_page + 1);
    st_check(st, ra_ui_highlighted_sentence(ui) == back_active, "resume highlight (%d) should be %d", ra_ui_highlighted_sentence(ui), back_active);
    st_check(st, s->follow == 1 && ra_ui_follow_enabled_ui(ui) == 1, "follow should be re-enabled after switching back");
    st_check(st, strcmp(ra_ui_status_text(ui), "Paused") == 0, "status should be 'Paused' after resuming paused (got '%s')", ra_ui_status_text(ui));

    st_shot(st, app, "14_chapter_resume");

    /* Feedback 7: a tap never changes the play state, also right after a
     * chapter switch (one rule in the seek path). Paused here: a tap seeks
     * and stays paused; then playing, across another switch, a tap seeks
     * and keeps playing. */
    {
        int tgt = -1;
        for(int k = ch->sentence_count - 1; k >= 0 && tgt < 0; k--)
            if(ch->sentence_cue[k] >= 0 && k != (int)app_state(app)->active_sentence) tgt = k;
        if(st_check(st, tgt >= 0 && app_state(app)->playing == 0, "a narrated sentence to tap, paused after the switch")) {
            int32_t sk0 = mock_backend_seek_count(app_backend(app));
            ra_ui_on_tap_sentence(ui, tgt);
            advance_ms(st, app, 600);
            st_check(st, mock_backend_seek_count(app_backend(app)) == sk0 + 1 && app_state(app)->playing == 0 &&
                         app_state(app)->active_sentence == tgt,
                     "paused + tap after a chapter switch: seeks to %d and stays paused (playing %d, active %d)", tgt,
                     app_state(app)->playing, (int)app_state(app)->active_sentence);
        }
        do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "play before the next switch");
        advance_ms(st, app, 200);
        int other = back_to == 0 ? 1 : 0;
        if(app_switch_chapter(app, other) == 0) {
            advance_ms(st, app, 200);
            ui = app_ui_mut(app);
            ch = ch_of(app);
            int was = app_state(app)->playing;
            int tgt2 = -1;
            for(int k = ch->sentence_count - 1; k >= 0 && tgt2 < 0; k--)
                if(ch->sentence_cue[k] >= 0 && k != (int)app_state(app)->active_sentence) tgt2 = k;
            if(st_check(st, tgt2 >= 0, "a narrated sentence in chapter %d", other)) {
                ra_ui_on_tap_sentence(ui, tgt2);
                advance_ms(st, app, 600);
                st_check(st, app_state(app)->playing == was && was == 1,
                         "playing + tap after a chapter switch: keeps playing (was %d, now %d)", was, app_state(app)->playing);
            }
        }
    }

    st_step_end(st, id, fb, app,
                "chapter %s -> %s: seek requested=%d actual=%d ms (start); un-narrated tap: seek delta=%d%s; back -> %s: seek requested=%d actual=%d ms (resume %d ms)",
                old_id, meta_t->id, (int)exp_start, (int)exp_start, unmatched_seek_delta,
                has_unmatched ? (unmatched_status_ok ? " (status 'Not narrated')" : " (status missing)") : " (no unmatched sentence in package)",
                old_id, (int)resume0, (int)resume0, (int)resume0);

    app_request_quit(app);
    app_destroy(app);
}

/* ======================================================================== *
 *  Phase E: saved state must be rejected when book/chapter/audio differ     *
 * ======================================================================== */

static void step_state_rejected(st_t *st, const app_opts_t *base)
{
    const char *id = "15";
    int fb = st_step_begin(st, id, "state validation (saved state is ignored when audio id or book id does not match)");

    ra_manifest_t m;
    char err[RA_PKG_ERR_CAP];
    err[0] = '\0';
    if(!st_check(st, ra_manifest_load(st->o->package_dir, &m, err, sizeof(err)) == 0, "manifest re-load failed: %s", err)) {
        st_out(st, "  %s FAIL | seek: none | (no app)", id);
        return;
    }

    char bad_path[1300];
    snprintf(bad_path, sizeof(bad_path), "%s/phaseBad.state", st->sandbox);
    int32_t bogus_ms = (int32_t)m.chapters[0].start_ms + 4567;
    if(bogus_ms >= (int32_t)m.chapters[0].end_ms) bogus_ms = (int32_t)m.chapters[0].start_ms;
    int rejected_audio = 0, rejected_book = 0;

    for(int variant = 0; variant < 2; variant++) {
        ra_saved_pos_t bad;
        memset(&bad, 0, sizeof(bad));
        snprintf(bad.book_id, sizeof(bad.book_id), "%s", m.book_id);
        snprintf(bad.chapter_id, sizeof(bad.chapter_id), "%s", m.chapters[0].id);
        bad.text_id[0] = '\0';
        snprintf(bad.audio_id, sizeof(bad.audio_id), "%s",
                 variant == 0 ? "not-the-chapter-audio" : m.chapters[0].audio_id);
        bad.media_ms = bogus_ms;
        if(variant == 1) snprintf(bad.book_id, sizeof(bad.book_id), "some-other-book");
        st_check(st, ra_state_save(bad_path, &bad) == 0, "could not write bad state file %s", bad_path);

        app_opts_t ao = *base;
        ao.fresh = 0;
        ao.wrong_audio = 0;
        ao.start_playing = 0;
        ao.state_path = bad_path;
        ao.headless = st->o->use_window ? 0 : 1;
        char e2[512];
        e2[0] = '\0';
        app_t *app = app_create(&ao, e2, sizeof(e2));
        if(!st_check(st, app != NULL, "app_create with bad state failed: %s", e2)) continue;
        const ra_chapter_t *ch = ch_of(app);
        int rejected = app_restored_from_state(app) == 0 &&
                       app_last_media(app)->position_ms == (int32_t)ch->start_ms &&
                       app_state(app)->media_ms == (int32_t)ch->start_ms;
        if(variant == 0) rejected_audio = rejected;
        else rejected_book = rejected;
        st_check(st, rejected, "%s mismatch should reject saved state and start at chapter start (restored=%d pos=%d start=%d)",
                 variant == 0 ? "audio id" : "book id", app_restored_from_state(app),
                 (int)app_last_media(app)->position_ms, (int)ch->start_ms);
        if(variant == 0) st_shot(st, app, "15_state_mismatch_fresh_start");
        app_request_quit(app);
        app_destroy(app);
    }
    remove(bad_path);

    st_out(st, "  %s %s | seek: none | audio mismatch rejected=%d, book mismatch rejected=%d (bogus saved media_ms=%d ignored; fresh start at chapter start)",
           id, st->failures > fb ? "FAIL" : "PASS", rejected_audio, rejected_book, (int)bogus_ms);
}

/* ======================================================================== *
 *  Entry point                                                               *
 * ======================================================================== */

static void ensure_dir(const char *path)
{
    if(path == NULL || path[0] == '\0') return;
    if(mkdir(path, 0755) != 0 && errno != EEXIST) {
        /* try creating one level of parent (e.g. $TMPDIR/foo/bar) */
        char tmp[1024];
        snprintf(tmp, sizeof(tmp), "%s", path);
        char *slash = strrchr(tmp, '/');
        if(slash != NULL && slash != tmp) {
            *slash = '\0';
            mkdir(tmp, 0755);
            mkdir(path, 0755);
        }
    }
}

/* ======================================================================== *
 *  Phase F: on-demand iOS-style chrome (hidden in reading mode)             *
 * ======================================================================== */

/* ======================================================================== *
 *  Phase G: multi-book library (--library mode)                             *
 * ======================================================================== */

static int st_write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if(f == NULL) return -1;
    fwrite(text, 1, strlen(text), f);
    return fclose(f) == 0 ? 0 : -1;
}

static int st_replace_in_file(const char *path, const char *from, const char *to)
{
    FILE *f = fopen(path, "rb");
    if(f == NULL) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if(sz <= 0 || sz > 1024 * 1024) { fclose(f); return -1; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if(buf == NULL) { fclose(f); return -1; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if(got != (size_t)sz || !*from) { free(buf); return -1; }
    buf[got] = '\0';
    size_t fl = strlen(from), tl = strlen(to);
    /* Most manifest bytes are unchanged even when the replacement is
     * shorter. At most got / fl non-overlapping matches can grow. */
    size_t extra = tl > fl ? tl - fl : 0;
    if(extra && got / fl > (SIZE_MAX - got - 1) / extra) { free(buf); return -1; }
    char *out = (char *)malloc(got + (got / fl) * extra + 1);
    if(out == NULL) { free(buf); return -1; }
    size_t o = 0;
    char *p = buf;
    while(*p) {
        char *hit = strstr(p, from);
        if(hit == NULL) { size_t n = strlen(p); memcpy(out + o, p, n); o += n; break; }
        size_t pre = (size_t)(hit - p);
        memcpy(out + o, p, pre); o += pre;
        memcpy(out + o, to, tl); o += tl;
        p = hit + fl;
    }
    out[o] = '\0';
    int rc = st_write_text(path, out);
    free(buf);
    free(out);
    return rc;
}

static void st_rm_rf_sandbox(const char *path)
{
    char cmd[1500];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
    int rc = system(cmd);
    (void)rc;
}

/* Library row text label (ra_font_ui) whose text is exactly `text`. */
static lv_obj_t *lib_row_label(lv_obj_t *obj, const char *text)
{
    if(obj == NULL) return NULL;
    if(lv_obj_check_type(obj, &lv_label_class)) {
        const char *t = lv_label_get_text(obj);
        if(t != NULL && strcmp(t, text) == 0) return obj;
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = lib_row_label(lv_obj_get_child(obj, (int32_t)i), text);
        if(hit != NULL) return hit;
    }
    return NULL;
}

/* First row label (ra_font_ui) whose text starts with the first n bytes of
 * text: a title cut to two lines carries LVGL's DOTS ending. */
static lv_obj_t *lib_row_label_prefix(lv_obj_t *obj, const char *text, size_t n)
{
    if(obj == NULL) return NULL;
    if(lv_obj_check_type(obj, &lv_label_class)) {
        const char *t = lv_label_get_text(obj);
        if(t != NULL && strncmp(t, text, n) == 0) return obj;
    }
    uint32_t c = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < c; i++) {
        lv_obj_t *hit = lib_row_label_prefix(lv_obj_get_child(obj, (int32_t)i), text, n);
        if(hit != NULL) return hit;
    }
    return NULL;
}

/* Row geometry (polish spec 10): the title beside the cover at r+8 in
 * 72..208, one or two lines (then "…"); the author full width 16..224 under
 * the cover at r+82, so it is never squeezed beside it; pitch 126. */
static void check_row_title(st_t *st, lv_obj_t *row, const char *title, const char *author, int want_lines)
{
    /* The author label is the title's next sibling (create_row order); its
     * text may already carry LVGL's DOTS truncation, so match its start only. */
    lv_obj_t *tl = lib_row_label(row, title);
    if(tl == NULL) tl = lib_row_label_prefix(row, title, 12);
    /* The author line, always right under the title (one row design). */
    lv_obj_t *al = tl ? lv_obj_get_child(lv_obj_get_parent(tl), lv_obj_get_index(tl) + 1) : NULL;
    const char *at = (al && lv_obj_check_type(al, &lv_label_class)) ? lv_label_get_text(al) : NULL;
    int author_ok = at != NULL && strncmp(at, author, 8) == 0;
    if(tl == NULL) {
        for(uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_t *c = lv_obj_get_child(row, (int32_t)i);
            if(lv_obj_check_type(c, &lv_label_class)) st_out(st, "      row label %u: '%s'", (unsigned)i, lv_label_get_text(c));
        }
    }
    if(!st_check(st, tl != NULL && author_ok, "row labels '%s' / '%s' must exist (author got '%s')", title, author, at ? at : "?")) return;
    lv_obj_update_layout(row);
    lv_point_t sz;
    lv_text_get_size(&sz, title, &ra_font_body16, 0, 0, 136, LV_TEXT_FLAG_NONE);
    int lines = sz.y > 20 ? 2 : 1;
    if(want_lines > 0) st_check(st, lines == want_lines, "row title '%s' takes %d lines (want %d)", title, lines, want_lines);
    int32_t ty = lv_obj_get_y(tl), ay = lv_obj_get_y(al);
    st_check(st, ty == 8 && lv_obj_get_x(tl) == 72 && lv_obj_get_width(tl) == 136 && lv_obj_get_height(tl) == lines * 20 &&
             lv_label_get_long_mode(tl) == LV_LABEL_LONG_MODE_WRAP,
             "row title '%s' is %d line(s) at 72..208, y r+8 (got x %d y %d w %d h %d)", title, lines, (int)lv_obj_get_x(tl),
             (int)ty, (int)lv_obj_get_width(tl), (int)lv_obj_get_height(tl));
    {
        /* The progress line stays inside the card (r+4..r+121) and the
         * now-reading ribbon keeps a gap from the cover (x 16). */
        int bar_bad = 0, rib_bad = 0;
        for(uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_t *c = lv_obj_get_child(row, (int32_t)i);
            int32_t cx = lv_obj_get_x(c), cy = lv_obj_get_y(c), cw = lv_obj_get_width(c), ch_ = lv_obj_get_height(c);
            if(cw == 208 && ch_ <= 3 && cx == 16 && cy + ch_ > 121) bar_bad++;
            if(cw == 3 && cx < 16 && ch_ > 40 && cx + cw > 16 - 3) rib_bad++;
        }
        st_check(st, bar_bad == 0 && rib_bad == 0, "row '%s': progress line inside the card, ribbon clear of the cover (%d, %d)", title,
                 bar_bad, rib_bad);
    }
    st_check(st, ay == 79 && lv_obj_get_x(al) == 16 && lv_obj_get_width(al) == 208,
             "row author '%s' full width 16..224 under the cover (got x %d y %d w %d)", author, (int)lv_obj_get_x(al), (int)ay,
             (int)lv_obj_get_width(al));
    /* Nothing in the row is cut with ASCII dots: a fitted line ends in "…"
     * and the whole author shows when it fits 208 px. */
    for(uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
        lv_obj_t *c = lv_obj_get_child(row, (int32_t)i);
        if(!lv_obj_check_type(c, &lv_label_class)) continue;
        st_check(st, lv_label_get_long_mode(c) != LV_LABEL_LONG_MODE_DOTS && strstr(lv_label_get_text(c), "...") == NULL,
                 "row '%s': label '%s' must not use ASCII dots", title, lv_label_get_text(c));
    }
    if(ra_w_text_w(author, &ra_font_ui14) <= 208)
        st_check(st, strcmp(lv_label_get_text(al), author) == 0, "row author '%s' shows whole (got '%s')", author, lv_label_get_text(al));
    st_check(st, lv_obj_get_height(row) == 126, "row pitch 126 (got %d)", (int)lv_obj_get_height(row));
}

static void step_library(st_t *st, const app_opts_t *base)
{
    const char *id = "17";
    int fb = st_step_begin(st, id, "multi-book library (two books, open/switch/progress, Library button, per-book resume)");

    char libdir[1400], statedir[1400], booksdir[1500], b1[1500], b2[1500], tmp[1600];
    snprintf(libdir, sizeof(libdir), "%s/library", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/library-state", st->sandbox);
    snprintf(booksdir, sizeof(booksdir), "%s/books", libdir);
    snprintf(b1, sizeof(b1), "%s/books/the-lantern-keeper", libdir);
    snprintf(b2, sizeof(b2), "%s/books/the-tide-almanac", libdir);
    st_rm_rf_sandbox(libdir);
    st_rm_rf_sandbox(statedir);
    mkdir(libdir, 0755);
    mkdir(statedir, 0755);
    mkdir(booksdir, 0755);
    char cmd[3000];
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s' && cp -R '%s' '%s'", st->o->package_dir, b1, st->o->package_dir, b2);
    if(st_check(st, system(cmd) == 0, "could not stage two-book library under %s", libdir)) {
        snprintf(tmp, sizeof(tmp), "%s/manifest.json", b2);
        st_check(st, st_replace_in_file(tmp, "the-lantern-keeper", "the-tide-almanac") == 0 &&
                     st_replace_in_file(tmp, "The Lantern Keeper", "The Tide Almanac") == 0 &&
                     st_replace_in_file(tmp, "ReadAlong Fixture Authors", "Another Author") == 0,
                 "could not prepare the second manifest");
    }

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = booksdir;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.wrong_audio = 0;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;

    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "library app failed: %s", err)) {
        st_out(st, "  %s FAIL | seek: none | (no app)", id);
        return;
    }
    lv_timer_handler();
    st_check(st, app_library_book_count(app) == 2, "library must discover 2 books (got %d)", app_library_book_count(app));
    st_check(st, app_library_in_library(app) == 1, "app must start on the Library screen");
    st_check(st, app_ui(app) == NULL, "reader UI must not be created until a book is opened");
    st_shot(st, app, "18_library_two_books");

    lv_obj_t *row0 = app_library_row(app, 0);
    lv_obj_t *row1 = app_library_row(app, 1);
    st_check(st, row0 != NULL && row1 != NULL, "library rows must exist for both books");
    /* Inter fits both titles on one 142 px line; Vibes Mono (9 px cells, 15
     * columns) wraps them to two. */
    int short_lines = ra_font_family_get() == RA_FONT_INTER ? 1 : 2;
    if(row0 != NULL) check_row_title(st, row0, "The Lantern Keeper", "ReadAlong Fixture Authors", short_lines);
    if(row1 != NULL) check_row_title(st, row1, "The Tide Almanac", "Another Author", 0);
    if(row0 != NULL) {
        st_check(st, do_click(st, row0, "library row 0") == 0, "tap row 0 failed");
        lv_timer_handler();
    }
    st_check(st, app_library_in_library(app) == 0, "tapping a row must leave the Library");
    st_check(st, app_ui(app) != NULL, "reader UI must exist after opening a book");
    st_check(st, app_manifest(app) != NULL && strcmp(app_manifest(app)->book_id, "the-lantern-keeper") == 0,
             "row 0 should open The Lantern Keeper (got '%s')", app_manifest(app) ? app_manifest(app)->book_id : "?");
    st_shot(st, app, "19_library_book_opened");

    /* Play a little, then return to Library through the chrome Library button. */
    ra_ui_t *ui = (ra_ui_t *)app_ui(app);
    st_check(st, ui == NULL || (ra_ui_chrome_library(ui) != NULL && ra_ui_button(ui, RA_UI_BTN_LIBRARY) == ra_ui_chrome_library(ui) &&
                                !obj_shown(ra_ui_chrome_library(ui))),
             "Library is a drawer row (feedback 6), not on the page: the left-edge swipe or the drawer goes back");
    if(ui != NULL) {
        do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "library reader play (key)");
        advance_ms(st, app, 3200);
        app_poll_now(app);
    }
    st_check(st, mock_backend_position(app_backend(app)) > 2000,
             "mock clock should have advanced after Play (pos=%d)", (int)mock_backend_position(app_backend(app)));
    /* Paused, the Library stops the book and drops the reader (narration that
     * is still playing keeps going there instead: step 21). */
    if(ui != NULL && app_state(app)->playing) ra_ui_on_play_pause(ui);
    /* F9: a bookmark made here outlives the reader. */
    int bm_sentence = -1;
    if(ui != NULL) {
        int n0 = ra_ui_bookmark_count(ui);
        bm_sentence = ra_ui_highlighted_sentence(ui) >= 0 ? ra_ui_highlighted_sentence(ui) : 0;
        ra_ui_on_hold_sentence(ui, bm_sentence);
        st_check(st, ra_ui_bookmark_count(ui) == n0 + 1, "a hold adds a bookmark (%d -> %d)", n0, ra_ui_bookmark_count(ui));
    }
    if(ui != NULL) {
        ra_ui_on_swipe(ui, 4, 200, 120, 0, RA_UI_SWIPE_PATH_GESTURE);   /* the left-edge swipe */
        lv_timer_handler();
    }
    st_check(st, app_library_in_library(app) == 1, "the left-edge swipe must return to the Library screen");
    st_check(st, app_ui(app) == NULL, "reader UI must be destroyed while in the Library");
    st_shot(st, app, "20_library_with_progress");

    /* Open the second book; it must start fresh at its own chapter. */
    row1 = app_library_row(app, 1);
    if(row1 != NULL) {
        do_click(st, row1, "library row 1");
        lv_timer_handler();
    }
    st_check(st, app_manifest(app) != NULL && strcmp(app_manifest(app)->book_id, "the-tide-almanac") == 0,
             "row 1 should open The Tide Almanac (got '%s')", app_manifest(app) ? app_manifest(app)->book_id : "?");
    st_check(st, mock_backend_position(app_backend(app)) < 1000,
             "second book must start at its own beginning (pos=%d)", (int)mock_backend_position(app_backend(app)));
    st_check(st, app_restored_from_state(app) == 0, "second book must not inherit the first book's state");

    /* Back to Library, then reopen the first book: saved position must restore. */
    app_show_library(app);
    lv_timer_handler();
    row0 = app_library_row(app, 0);
    if(row0 != NULL) {
        do_click(st, row0, "library row 0 again");
        lv_timer_handler();
    }
    st_check(st, app_restored_from_state(app) == 1, "reopening the first book must restore its saved position");
    st_check(st, mock_backend_position(app_backend(app)) > 2000,
             "restored position should be the saved listening position (pos=%d)", (int)mock_backend_position(app_backend(app)));
    st_check(st, strstr(app_state_path(app), "the-lantern-keeper") != NULL,
             "each book must use its own state file (%s)", app_state_path(app));
    ui = (ra_ui_t *)app_ui(app);
    st_check(st, ui != NULL && ra_ui_strip_state(ui) == RA_UI_STRIP_RESUMED,
             "a reopened book says where it resumed (strip state %d)", ui ? ra_ui_strip_state(ui) : -1);
    st_check(st, ui != NULL && ra_ui_bookmark_count(ui) == 1 && ra_ui_bookmarks(ui)[0].sentence == bm_sentence,
             "the bookmark is read back on reopen (count %d)", ui ? ra_ui_bookmark_count(ui) : -1);
    st_shot(st, app, "21_library_resumed_book");

    st_step_end(st, id, fb, app, "seek: none (mock) | 2 books discovered; row tap opens; Library button returns; per-book progress and resume isolated");
    app_destroy(app);
}


/* ======================================================================== *
 *  Phase H: F4 global Light/Dark theme                                      *
 * ======================================================================== */

static double th_lum(uint32_t hex)
{
    double c[3];
    for(int k = 0; k < 3; k++) {
        double v = (double)((hex >> (16 - 8 * k)) & 0xFFu) / 255.0;
        c[k] = (v <= 0.03928) ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    }
    return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
}

static double th_ratio(uint32_t a, uint32_t b)
{
    double x = th_lum(a), y = th_lum(b);
    if(x < y) { double t = x; x = y; y = t; }
    return (x + 0.05) / (y + 0.05);
}

static int th_bg_is(lv_obj_t *o, uint32_t hex)
{
    return o != NULL && lv_color_eq(lv_obj_get_style_bg_color(o, LV_PART_MAIN), lv_color_hex(hex));
}

/* Text colour of a label, or the recolour of an icon (lv_image). */
static int th_text_is(lv_obj_t *o, uint32_t hex)
{
    if(o == NULL) return 0;
    if(lv_obj_check_type(o, &lv_image_class))
        return lv_color_eq(lv_obj_get_style_image_recolor(o, LV_PART_MAIN), lv_color_hex(hex));
    return lv_color_eq(lv_obj_get_style_text_color(o, LV_PART_MAIN), lv_color_hex(hex));
}

/* Paragraph flow: sentences are glyph runs on shared lines the reader draws
 * itself. How it draws sentence s now (tint behind its runs, text colour). */
static int st_look_is(ra_ui_t *ui, int s, uint32_t tint, uint32_t ink)
{
    uint32_t t = 0, k = 0;
    return ui != NULL && s >= 0 && ra_ui_sentence_look(ui, s, &t, &k, NULL) && t == tint && k == ink;
}
static const lv_font_t *st_sentence_font(ra_ui_t *ui, int s)
{
    const lv_font_t *f = NULL;
    return ui != NULL && ra_ui_sentence_look(ui, s, NULL, NULL, &f) ? f : NULL;
}
/* A screen point on sentence s's first glyph run in view; 0 when none. */
static int st_sentence_xy(ra_ui_t *ui, int s, int *x, int *y)
{
    lv_area_t r[16];
    int n = ui != NULL && s >= 0 ? ra_ui_sentence_runs(ui, s, r, 16) : 0;
    for(int i = 0; i < n; i++) {
        int cy = (r[i].y1 + r[i].y2) / 2;
        if(cy < RA_UI_TEXT_COL_Y || cy >= RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H) continue;
        *x = (r[i].x1 + r[i].x2) / 2;
        *y = cy;
        return 1;
    }
    return 0;
}

static const char *th_button_text(lv_obj_t *btn)
{
    lv_obj_t *l = (btn != NULL && lv_obj_get_child_count(btn) > 0) ? lv_obj_get_child(btn, 0) : NULL;
    return l ? lv_label_get_text(l) : "";
}

static int th_read_file(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if(f == NULL) { buf[0] = '\0'; return -1; }
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return (int)n;
}

/* Polish spec 3: every pair of the palette table at its threshold. */
typedef struct { const char *what; size_t fg, bg; double min; } th_pair_t;
#define PO(f) offsetof(ra_palette_t, f)
static const th_pair_t th_pairs[] = {
    { "ink on paper", PO(ink), PO(paper), 7.0 },
    { "ink_body (book text) on paper", PO(ink_body), PO(paper), 7.0 },
    { "ink_soft (secondary) on paper", PO(ink_soft), PO(paper), 4.5 },
    { "ink_soft on surface", PO(ink_soft), PO(surface), 4.5 },
    { "ink_faint (disabled) on paper", PO(ink_faint), PO(paper), 3.0 },
    { "ink_faint on surface", PO(ink_faint), PO(surface), 3.0 },
    { "line_strong (control border) on paper", PO(line_strong), PO(paper), 3.0 },
    { "line_strong on surface", PO(line_strong), PO(surface), 3.0 },
    { "accent on paper", PO(accent), PO(paper), 4.5 },
    { "accent on surface", PO(accent), PO(surface), 4.5 },
    { "on_accent on accent_fill", PO(on_accent), PO(accent_fill), 4.5 },
    { "on_accent on accent_down", PO(on_accent), PO(accent_down), 4.5 },
    { "mark_ink on mark_tint", PO(mark_ink), PO(mark_tint), 7.0 },
    { "mark_bar on paper", PO(mark_bar), PO(paper), 3.0 },
    { "mark_bar on mark_tint", PO(mark_bar), PO(mark_tint), 3.0 },
    { "accent on track", PO(accent), PO(track), 3.0 },
    { "warn on paper", PO(warn), PO(paper), 4.5 },
    { "warn on surface", PO(warn), PO(surface), 4.5 },
    { "toast_ink on toast_bg", PO(toast_ink), PO(toast_bg), 7.0 },
    { "check_ink on cream", PO(check_ink), PO(cream), 3.0 },
};
#undef PO

static void th_palette_checks(st_t *st)
{
    for(int t = 0; t < RA_THEME_COUNT; t++) {
        const ra_palette_t *p = ra_theme_palette(t);
        const char *nm = ra_theme_name(t);
        const uint8_t *base = (const uint8_t *)p;
        char line[1200];
        int at = snprintf(line, sizeof(line), "    contrast %-5s", nm);
        for(size_t k = 0; k < sizeof(th_pairs) / sizeof(th_pairs[0]); k++) {
            uint32_t fg = *(const uint32_t *)(base + th_pairs[k].fg);
            uint32_t bg = *(const uint32_t *)(base + th_pairs[k].bg);
            double r = th_ratio(fg, bg);
            if(at < (int)sizeof(line) - 16) at += snprintf(line + at, sizeof(line) - (size_t)at, " %.2f", r);
            st_check(st, r >= th_pairs[k].min, "%s: %s must be >= %.1f:1 (%.2f)", nm, th_pairs[k].what,
                     th_pairs[k].min, r);
        }
        st_out(st, "%s", line);
        /* The reader recolour maps fields by value: they must be unique. */
        const uint32_t *f = (const uint32_t *)p;
        int dup = 0;
        for(int i = 0; i < RA_THEME_RECOLOR_FIELDS; i++)
            for(int j = i + 1; j < RA_THEME_RECOLOR_FIELDS; j++)
                if(f[i] == f[j]) dup++;
        st_check(st, dup == 0, "%s: reader-set colours must be unique for the recolour walk (%d duplicates)", nm, dup);
    }

    const char *s1 = "theme=dark\n";
    const char *s2 = "# ReadAlong settings\nimages=on\n  theme = light \r\n";
    const char *s3 = "theme=blue\n";
    st_check(st, ra_theme_parse(s1, (int)strlen(s1), RA_THEME_LIGHT) == RA_THEME_DARK, "parse 'theme=dark'");
    st_check(st, ra_theme_parse("theme=classic\n", 14, RA_THEME_DARK) == RA_THEME_LIGHT,
             "parse 'theme=classic' (retired) reads as Light");
    st_check(st, ra_theme_parse("theme=auto\n", 11, RA_THEME_LIGHT) == RA_THEME_AUTO, "parse 'theme=auto'");
    st_check(st, ra_theme_resolve(RA_THEME_AUTO, 19) == RA_THEME_LIGHT && ra_theme_resolve(RA_THEME_AUTO, 20) == RA_THEME_DARK &&
                 ra_theme_resolve(RA_THEME_AUTO, 6) == RA_THEME_DARK && ra_theme_resolve(RA_THEME_AUTO, 7) == RA_THEME_LIGHT &&
                 ra_theme_resolve(RA_THEME_AUTO, -1) == RA_THEME_LIGHT,
             "Auto: Dark from 20:00 to 07:00, Light otherwise and without a clock");
    {
        ra_settings_t cs;
        ra_settings_parse("theme=classic\naccent=teal\n", 26, &cs);
        st_check(st, cs.theme == RA_THEME_LIGHT && cs.accent == RA_ACCENT_TEAL, "settings.cfg theme=classic loads as Light (theme %d)",
                 cs.theme);
    }
    st_check(st, ra_theme_parse(s2, (int)strlen(s2), RA_THEME_DARK) == RA_THEME_LIGHT, "parse spaced 'theme = light' after other keys");
    st_check(st, ra_theme_parse(s3, (int)strlen(s3), RA_THEME_LIGHT) == RA_THEME_LIGHT, "unknown theme value keeps the fallback");
    st_check(st, ra_theme_parse("", 0, RA_THEME_LIGHT) == RA_THEME_LIGHT, "empty settings mean light");
    char fb[32];
    int fl = ra_theme_format(RA_THEME_DARK, fb, (int)sizeof(fb));
    st_check(st, fl == 11 && strcmp(fb, "theme=dark\n") == 0, "format dark -> 'theme=dark\\n' (got '%s')", fb);
    st_check(st, ra_theme_parse(fb, fl, RA_THEME_LIGHT) == RA_THEME_DARK, "format/parse round trip");
}

static void step_theme(st_t *st, const app_opts_t *base)
{
    const char *id = "18";
    int fb = st_step_begin(st, id, "F4 global Light/Dark theme (contrast, Library toggle, persisted settings.cfg, reader + Contents restyle once)");

    th_palette_checks(st);

    char booksdir[1500], statedir[1400], settings[1600], buf[256];
    snprintf(booksdir, sizeof(booksdir), "%s/library/books", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/theme-state", st->sandbox);
    snprintf(settings, sizeof(settings), "%s/settings.cfg", statedir);
    st_rm_rf_sandbox(statedir);
    mkdir(statedir, 0755);
    ra_theme_set(RA_THEME_LIGHT);

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = booksdir;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_FILE;
    ao.headless = st->o->use_window ? 0 : 1;

    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "theme library app failed: %s", err)) return;
    lv_timer_handler();
    const ra_palette_t *L = ra_theme_palette(RA_THEME_LIGHT);
    const ra_palette_t *D = ra_theme_palette(RA_THEME_DARK);
    ra_library_t *lib = (ra_library_t *)app_library(app);
    lv_obj_t *gear = app_library_settings_button(app);

    st_check(st, ra_theme_get() == RA_THEME_LIGHT, "no settings file must start light");
    st_check(st, strcmp(app_settings_path(app), settings) == 0, "settings path must be <state_dir>/settings.cfg (%s)", app_settings_path(app));
    st_check(st, gear != NULL, "Library top bar must show the Settings gear");
    st_check(st, gear != NULL && lv_obj_get_width(gear) >= 44 && lv_obj_get_height(gear) >= 44,
             "the gear must be a 44 x 44 target");
    st_check(st, th_bg_is(ra_library_root(lib), L->paper), "light Library background");
    st_check(st, ra_library_overflow_px(lib) == 0, "light Library header/rows must not overflow (%d)", ra_library_overflow_px(lib));
    st_check(st, access(settings, F_OK) != 0, "settings file must not be written before a toggle");
    st_shot(st, app, "22_theme_library_light");

    /* Gear, then the Theme "Dark" segment, then Back. */
    do_click(st, gear, "Library gear");
    lv_timer_handler();
    ra_setpanel_t *lset = app_library_setpanel(app);
    st_check(st, lset != NULL && ra_setpanel_is_open(lset), "the gear must open Settings over the Library");
    st_shot(st, app, "73_settings_library_light");
    do_click(st, lset ? ra_setpanel_segment(lset, 1) : NULL, "Settings Theme Dark");
    lv_timer_handler();
    th_read_file(settings, buf, sizeof(buf));
    st_check(st, ra_theme_get() == RA_THEME_DARK, "tapping 'Dark' must switch the global theme");
    st_check(st, strstr(buf, "theme=dark\n") != NULL, "settings.cfg must hold 'theme=dark' (got '%s')", buf);
    st_check(st, lset && lv_obj_has_state(ra_setpanel_segment(lset, 1), LV_STATE_CHECKED) &&
             !lv_obj_has_state(ra_setpanel_segment(lset, 0), LV_STATE_CHECKED), "Dark segment selected");
    st_check(st, th_bg_is(ra_setpanel_root(lset), D->paper), "Settings over the Library restyles dark");
    st_shot(st, app, "73_settings_library_dark");
    do_click(st, lset ? ra_setpanel_back(lset) : NULL, "Settings Back");
    lv_timer_handler();
    st_check(st, lset && !ra_setpanel_is_open(lset), "Back closes Settings over the Library");
    st_check(st, th_bg_is(ra_library_root(lib), D->paper), "dark Library background");
    st_check(st, th_bg_is(lv_screen_active(), D->paper), "screen behind the Library must turn dark too");
    st_check(st, ra_library_overflow_px(lib) == 0, "dark Library must not overflow (%d)", ra_library_overflow_px(lib));
    st_check(st, ra_library_row_count(lib) == 2, "dark Library must rebuild both rows (got %d)", ra_library_row_count(lib));
    st_check(st, ra_library_apply_theme(lib) == 0, "a second Library apply must be a no-op");
    st_shot(st, app, "23_theme_library_dark");

    /* Open the first book in dark. */
    lv_obj_t *row0 = app_library_row(app, 0);
    if(row0 != NULL) {
        do_click(st, row0, "dark library row 0");
        lv_timer_handler();
    }
    ra_ui_t *ui = ui_of(app);
    if(!st_check(st, ui != NULL, "reader must open from the dark Library")) {
        app_destroy(app);
        ra_theme_set(RA_THEME_LIGHT);
        return;
    }
    st_check(st, th_bg_is(ra_ui_root(ui), D->paper), "dark reader page background");
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "dark reader play");
    advance_ms(st, app, 3000);
    app_poll_now(app);
    int hi = ra_ui_highlighted_sentence(ui);
    st_check(st, hi >= 0 && ra_ui_sentence_look(ui, hi, NULL, NULL, NULL), "a sentence must be highlighted while playing in dark");
    /* Paragraph flow: the tint is a run behind the spoken sentence's glyphs
     * (drawn opaque by the line itself). */
    uint32_t tint = 0, ink = 0;
    if(hi >= 0) ra_ui_sentence_look(ui, hi, &tint, &ink, NULL);
    st_check(st, tint == D->mark_tint, "dark highlight must use the dark mark tint, fully opaque");
    st_check(st, ink == D->mark_ink, "dark active sentence text colour (mark_ink)");
    int other = -1;
    const ra_chapter_t *ch = ch_of(app);
    for(int s = 0; ch != NULL && s < ch->sentence_count && other < 0; s++) {
        if(s != hi && ra_ui_sentence_look(ui, s, NULL, NULL, NULL)) other = s;
    }
    st_check(st, st_look_is(ui, other, RA_UI_NO_TINT, D->ink_body), "dark inactive body text colour");
    st_check(st, ra_ui_strip_state(ui) == RA_UI_STRIP_FOLLOWING && ra_ui_strip_a_icon(ui) == RA_ICON_PAUSE,
             "dark state bar: following, playing (its dot is drawn from the theme at draw time)");
    st_check(st, ra_ui_chrome_library(ui) != NULL && !obj_shown(ra_ui_chrome_library(ui)),
             "dark: the Library row lives in the closed drawer, nothing on the page");
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "dark page must not overflow");
    st_shot(st, app, "24_theme_reader_dark");

    /* S1: idle paused polls after a theme switch stay at 0 sets. */
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "dark reader pause");
    advance_ms(st, app, 300);
    ra_ui_reset_counters(ui);
    uint32_t applies0 = ra_ui_theme_apply_count(ui);
    advance_ms(st, app, 1000);
    st_check(st, ra_ui_refresh_count(ui) >= 9 && ra_ui_lv_set_count(ui) == 0,
             "S1: dark idle polls must do 0 LVGL sets (sets=%u over %u refreshes)",
             (unsigned)ra_ui_lv_set_count(ui), (unsigned)ra_ui_refresh_count(ui));
    st_check(st, ra_ui_theme_apply_count(ui) == applies0, "polls must never re-apply the theme");

    /* Contents in dark. */
    open_drawer(st, app);
    int cur = app_chapter_index(app);
    lv_obj_t *crow = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + (cur >= 0 ? cur : 0));
    st_check(st, crow != NULL && th_bg_is(crow, D->mark_tint), "dark Contents current row tint");
    st_check(st, crow != NULL && th_text_is(lv_obj_get_child(crow, RA_UI_CONTENTS_TITLE_CHILD), D->mark_ink), "dark Contents current row title in mark_ink");
    st_shot(st, app, "25_theme_contents_dark");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), "Contents Back");
    lv_timer_handler();

    /* A live reader across a switch (the device keeps its reader hidden
     * while the Library shows): one recolour, then nothing. */
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "dark reader play again");
    advance_ms(st, app, 400);
    ra_theme_set(RA_THEME_LIGHT);
    int writes = ra_ui_apply_theme(ui);
    st_check(st, writes > 20, "live reader recolour must restyle the existing widgets (%d writes)", writes);
    st_check(st, ra_ui_apply_theme(ui) == 0, "second apply with the same theme must write nothing");
    st_check(st, th_bg_is(ra_ui_root(ui), L->paper), "live switch: light page background");
    hi = ra_ui_highlighted_sentence(ui);
    st_check(st, st_look_is(ui, hi, L->mark_tint, L->mark_ink), "live switch: light tint + mark ink");
    advance_ms(st, app, 600);
    st_shot(st, app, "26_theme_reader_light");
    ra_theme_set(RA_THEME_DARK);
    uint32_t a1 = ra_ui_theme_apply_count(ui);
    ra_ui_refresh(ui);
    st_check(st, ra_ui_theme_apply_count(ui) == a1 + 1 && th_bg_is(ra_ui_root(ui), D->paper),
             "ra_ui_refresh must apply a pending theme change exactly once");

    app_show_library(app);
    lv_timer_handler();
    st_check(st, th_bg_is(ra_library_root(lib), D->paper), "Library stays dark after the reader");
    app_destroy(app);
    app = NULL;

    /* Relaunch: the saved theme is read before any widget is built. */
    ra_theme_set(RA_THEME_LIGHT);
    app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "theme relaunch failed: %s", err)) { ra_theme_set(RA_THEME_LIGHT); return; }
    lv_timer_handler();
    lib = (ra_library_t *)app_library(app);
    gear = app_library_settings_button(app);
    st_check(st, ra_theme_get() == RA_THEME_DARK, "relaunch must restore the saved dark theme");
    st_check(st, th_bg_is(ra_library_root(lib), D->paper), "relaunched Library is dark from the first frame");
    do_click(st, gear, "Library gear (dark)");
    lset = app_library_setpanel(app);
    st_check(st, lset && lv_obj_has_state(ra_setpanel_segment(lset, 1), LV_STATE_CHECKED),
             "relaunched Settings shows Dark selected");
    do_click(st, lset ? ra_setpanel_segment(lset, 0) : NULL, "Settings Theme Light");
    do_click(st, lset ? ra_setpanel_back(lset) : NULL, "Settings Back");
    lv_timer_handler();
    th_read_file(settings, buf, sizeof(buf));
    st_check(st, ra_theme_get() == RA_THEME_LIGHT && strstr(buf, "theme=light\n") != NULL,
             "tapping 'Light' must switch back and save 'theme=light' (got '%s')", buf);
    st_check(st, th_bg_is(ra_library_root(lib), L->paper), "Library back to light");

    st_step_end(st, id, fb, app, "theme: settings %s | light/dark contrast ok; toggle persists; reader/Contents restyle once", settings);
    app_destroy(app);
    ra_theme_set(RA_THEME_LIGHT);
}

/* ======================================================================== *
 *  Phase I: F1 book fonts (typography renders, no folding, no tofu)         *
 * ======================================================================== */

/* Depth-first search for a label whose text contains needle. */
/* F10: the first media time at which following narration shows `page`
 * (a page that opens inside a split sentence turns part-way through it). */
static int32_t st_turn_ms(const ra_chapter_t *ch, int page)
{
    for(int c = 0; ch && c < ch->cue_count; c++) {
        const ra_cue_t *q = &ch->cues[c];
        if(q->kind != RA_CUE_TEXT) continue;
        if(ra_chapter_page_at(ch, q->sentence, (int32_t)q->end_ms - 1) < page) continue;
        for(int32_t t = (int32_t)q->start_ms; t < (int32_t)q->end_ms; t++)
            if(ra_chapter_page_at(ch, q->sentence, t) >= page) return t;
    }
    return -1;
}

/* F10: the text of sentence s as the reader shows it, both parts joined
 * when the sentence is split over pages. Browses there and back. */

static int st_sentence_text(ra_ui_t *ui, const ra_chapter_t *ch, int s, char *out, size_t cap)
{
    out[0] = '\0';
    if(!ui || !ch || s < 0 || s >= ch->sentence_count) return 0;
    /* Paragraph flow: the lines in view draw the sentence's pieces; bring it
     * into view, join them, and put the column back. */
    int32_t home = ra_ui_scroll_y(ui);
    if(!ra_ui_row_in_view(ui, s)) ra_ui_scroll_to_sentence(ui, s);
    int parts = ra_ui_sentence_shown(ui, s, out, (int)cap);
    if(ra_ui_scroll_y(ui) != home) ra_ui_scroll_to(ui, home);
    return parts < 0 ? 0 : parts;
}

static lv_obj_t *ft_find_label(lv_obj_t *obj, const char *needle)
{
    if(obj == NULL) return NULL;
    if(lv_obj_check_type(obj, &lv_label_class)) {
        const char *t = lv_label_get_text(obj);
        if(t != NULL && strstr(t, needle) != NULL) return obj;
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = ft_find_label(lv_obj_get_child(obj, (int32_t)i), needle);
        if(hit != NULL) return hit;
    }
    return NULL;
}

static lv_obj_t *ft_find_label_font(lv_obj_t *obj, const char *needle, const lv_font_t *font)
{
    if(obj == NULL) return NULL;
    if(lv_obj_check_type(obj, &lv_label_class) && lv_obj_get_style_text_font(obj, LV_PART_MAIN) == font) {
        const char *t = lv_label_get_text(obj);
        if(t != NULL && strstr(t, needle) != NULL) return obj;
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = ft_find_label_font(lv_obj_get_child(obj, (int32_t)i), needle, font);
        if(hit != NULL) return hit;
    }
    return NULL;
}

/* Rewrite one sentence line of a staged chapter and its cue text_id. */
static int ft_retext(const char *pkg, const char *cid, const char *from, const char *to)
{
    char txt[1700], cues[1700], oid[RA_TEXT_ID_CAP], nid[RA_TEXT_ID_CAP];
    snprintf(txt, sizeof(txt), "%s/chapters/%s.txt", pkg, cid);
    snprintf(cues, sizeof(cues), "%s/chapters/%s.cues", pkg, cid);
    if(ra_make_text_id(cid, from, oid) != 0 || ra_make_text_id(cid, to, nid) != 0) return -1;
    if(st_replace_in_file(txt, from, to) != 0) return -1;
    return st_replace_in_file(cues, oid, nid);
}

static void step_fonts(st_t *st, const app_opts_t *base)
{
    const char *id = "19";
    int fb = st_step_begin(st, id, "F1 book fonts (Inter 14/16/20 and Vibes Mono 14/20 with Inter fallback cover the books' typography; reader, Contents and Library draw it unfolded)");

    /* 1. Every glyph the packaged books use, in every font, without placeholder. */
    static const uint32_t book_cps[] = {
        0x2014, 0x2019, 0x201D, 0x201C, 0x2026, 0x2013, 0x00D7, 0x00B0, 0x2022,
        0x00F6, 0x00B1, 0x00E1, 0x2018, 0x00E9, 0x00F7,
    };
    /* F8: the Vibes Mono fonts count through their Inter fallback chain. */
    const lv_font_t *fonts[6] = { &ra_font_body16, &ra_font_ui14, &ra_font_head20,
                                  &ra_font_vibes14, &ra_font_vibes_ui14, &ra_font_vibes20b };
    const char *fnames[6] = { "body16", "ui14", "head20", "vibes14", "vibes_ui14", "vibes20b" };
    int missing = 0;
    for(int f = 0; f < 6; f++) {
        for(uint32_t c = 0x20; c < 0x7F; c++) {
            lv_font_glyph_dsc_t g;
            if(!lv_font_get_glyph_dsc(fonts[f], &g, c, 0)) { missing++; st_out(st, "  %s lacks U+%04X", fnames[f], (unsigned)c); }
        }
        for(size_t i = 0; i < sizeof(book_cps) / sizeof(book_cps[0]); i++) {
            lv_font_glyph_dsc_t g;
            if(!lv_font_get_glyph_dsc(fonts[f], &g, book_cps[i], 0) || !ra_font_covers(book_cps[i])) {
                missing++;
                st_out(st, "  %s lacks U+%04X", fnames[f], (unsigned)book_cps[i]);
            }
        }
    }
    lv_font_glyph_dsc_t gs;
    int sym = lv_font_get_glyph_dsc(&ra_font_ui14, &gs, 0xF053, 0) && lv_font_get_glyph_dsc(&ra_font_ui14, &gs, 0xF054, 0) &&
              lv_font_get_glyph_dsc(&ra_font_ui14, &gs, 0xF00C, 0);
    st_check(st, missing == 0, "all ASCII + 15 book codepoints must be in all six fonts (%d missing)", missing);
    st_check(st, sym, "ui14 must carry LV_SYMBOL_LEFT/RIGHT/OK");
    st_check(st, !ra_font_covers(0x00EF) && !ra_font_covers(0x4E00), "codepoints outside the set must report uncovered");
    st_check(st, ra_font_body16.line_height >= 16 && ra_font_body16.line_height <= 22,
             "body16 line height sane (%d)", (int)ra_font_body16.line_height);

    /* 2. Stage the fixture with typographic sentences (cue IDs rewritten). */
    char root[1400], books[1500], pkg[1600], tmp[1700], cmd[3400];
    snprintf(root, sizeof(root), "%s/fonts-lib", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(pkg, sizeof(pkg), "%s/the-lantern-keeper", books);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", st->o->package_dir, pkg);
    int staged = system(cmd) == 0;
    static const char *S1o = "Every evening, just as the sun slipped behind the hills, Mara climbed the winding path to the old stone lighthouse.";
    static const char *S1n = "Every evening\xE2\x80\x94just as the sun slipped behind the hills\xE2\x80\x94Mara climbed the winding path to the old stone lighthouse.";
    static const char *S2o = "She carried a small brass lantern carefully in her right hand.";
    static const char *S2n = "She carried a small brass lantern, \xE2\x80\x9Cher father\xE2\x80\x99s,\xE2\x80\x9D carefully in her right hand\xE2\x80\xA6";
    static const char *S3o = "At the top of the tower, she trimmed the wick and lit the great lamp.";
    static const char *S3n = "At the top of the tower she trimmed the wick \xE2\x80\x93 2 \xC3\x97 3 turns, \xC2\xB1""5\xC2\xB0 \xE2\x80\x93 and lit the great lamp.";
    static const char *S4o = "Its warm golden beam swept slowly across the quiet harbor and the sleeping boats.";
    static const char *S4n = "Its warm golden beam swept across the quiet harbor of Caf\xC3\xA9 S\xC3\xB6""der and the sleeping boats.";
    if(staged) {
        staged = ft_retext(pkg, "ch01", S1o, S1n) == 0 && ft_retext(pkg, "ch01", S2o, S2n) == 0 &&
                 ft_retext(pkg, "ch01", S3o, S3n) == 0 && ft_retext(pkg, "ch01", S4o, S4n) == 0;
        snprintf(tmp, sizeof(tmp), "%s/manifest.json", pkg);
        staged = staged && st_replace_in_file(tmp, "\"The Light on the Point\"", "\"Dusk \xE2\x80\x94 \xE2\x80\x9CThe Point\xE2\x80\x9D\"") == 0;
        staged = staged && st_replace_in_file(tmp, "\"The Lantern Keeper\"", "\"The Keeper\xE2\x80\x99s Lantern\"") == 0;
    }
    st_check(st, staged, "could not stage the typography package under %s", root);

    /* 3. Reader: the sentences reach LVGL unfolded and fit the page. */
    app_opts_t ao = *base;
    char statep[1600];
    snprintf(statep, sizeof(statep), "%s/fonts.state", root);
    ao.package_dir = pkg;
    ao.state_path = statep;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "typography reader failed: %s", err)) {
        st_out(st, "  %s FAIL | seek: none | (no app)", id);
        return;
    }
    lv_timer_handler();
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    st_check(st, ch != NULL && ch->sentence_count >= 4, "typography chapter must load (all cues resolved)");
    {
        char t0[512], t1[512];
        int p0 = st_sentence_text(ui, ch, 0, t0, sizeof t0), p1 = st_sentence_text(ui, ch, 1, t1, sizeof t1);
        st_check(st, p0 >= 1 && strcmp(t0, S1n) == 0, "em dashes must reach the reader label unfolded");
        st_check(st, p1 >= 1 && strcmp(t1, S2n) == 0, "curly quotes, apostrophe and ellipsis must reach the label unfolded");
    }
    st_check(st, st_sentence_font(ui, 0) == ra_font_body &&
                 ra_font_body == &ra_font_vibes14, "reader sentences use ra_font_body (Vibes Mono 14 by default)");
    st_check(st, ui != NULL && ra_ui_layout_overflow_px(ui) == 0, "typography page must not overflow (%d px)", ui ? ra_ui_layout_overflow_px(ui) : -1);
    st_check(st, app_loaded(app)->max_page_used_px <= RA_UI_PAGE_BUDGET, "paginated with Vibes Mono 14 metrics within the page budget (%d/%d)",
             app_loaded(app)->max_page_used_px, RA_UI_PAGE_BUDGET);
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "typography play");
    advance_ms(st, app, 8500);    /* into sentence 2 (the quoted one) */
    app_poll_now(app);
    int hi = ui ? ra_ui_highlighted_sentence(ui) : -1;
    st_check(st, hi >= 1, "a typographic sentence must be highlighted while playing (got %d)", hi);
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "typography pause");
    lv_timer_handler();
    st_shot(st, app, "27_fonts_reader_typography");

    /* S1 is unchanged by the fonts: idle polls still do 0 sets. */
    advance_ms(st, app, 300);
    ra_ui_reset_counters(ui);
    advance_ms(st, app, 1000);
    st_check(st, ra_ui_refresh_count(ui) >= 9 && ra_ui_lv_set_count(ui) == 0,
             "S1: idle polls with book fonts must do 0 LVGL sets (sets=%u)", (unsigned)ra_ui_lv_set_count(ui));

    /* The en dash / multiply / plus-minus / degree and the accented
     * sentences: whole, or both parts of a sentence split over pages (F10). */
    {
        char joined[512];
        int parts = st_sentence_text(ui, ch, 2, joined, sizeof joined);
        st_check(st, parts >= 1 && strcmp(joined, S3n) == 0, "en dash, multiply, plus-minus and degree must reach the reader unfolded (%d parts)", parts);
        parts = st_sentence_text(ui, ch, 3, joined, sizeof joined);
        st_check(st, parts >= 1 && strcmp(joined, S4n) == 0, "accented letters must reach the reader unfolded (%d parts)", parts);
    }
    if(ui) ra_ui_browse(ui, +1);
    lv_timer_handler();
    st_check(st, ui != NULL && ra_ui_layout_overflow_px(ui) == 0, "typography page 2 must not overflow");
    st_shot(st, app, "28_fonts_reader_page2");

    open_drawer(st, app);
    lv_obj_t *crow = ft_find_label(lv_screen_active(), "Dusk \xE2\x80\x94 \xE2\x80\x9CThe Point\xE2\x80\x9D");
    st_check(st, crow != NULL, "Contents must show the chapter title with its em dash and quotes");
    st_shot(st, app, "29_fonts_contents_typography");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), "Contents Back");
    lv_timer_handler();
    app_destroy(app);

    /* 4. Library: the title keeps its apostrophe (no ASCII folding). */
    ao.package_dir = NULL;
    ao.state_path = NULL;
    ao.library_dir = books;
    ao.state_dir = root;
    app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "typography library failed: %s", err)) return;
    lv_timer_handler();
    lv_obj_t *tl = ft_find_label_font(lv_screen_active(), "The Keeper\xE2\x80\x99s", RA_W_FONT_ROW);
    st_check(st, tl != NULL, "Library row title must keep the curly apostrophe, set in the row font (Inter 16)");
    /* The cover monogram keeps the apostrophe inside its word: "KL", not "KS". */
    st_check(st, ft_find_label(lv_screen_active(), "KL") != NULL && ft_find_label(lv_screen_active(), "KS") == NULL,
             "Library cover monogram of 'The Keeper\xE2\x80\x99s Lantern' must read KL");
    {
        static const struct { const char *t, *want; } mg[] = {
            { "The Keeper\xE2\x80\x99s Lantern", "KL" }, { "The Keeper's Lantern", "KL" },
            { "Thinking in Systems", "TS" }, { "The Art of Doing Science and Engineering", "AD" },
            { "War\xE2\x80\x94Peace", "WP" }, { "\xE2\x80\x98Tis the Season", "TS" }, { "The Lantern Keeper", "LK" },
        };
        for(unsigned k = 0; k < sizeof(mg) / sizeof(mg[0]); k++) {
            char m[8];
            ra_library_monogram(mg[k].t, "x", m, sizeof(m));
            st_check(st, strcmp(m, mg[k].want) == 0, "monogram of '%s' is %s (got %s)", mg[k].t, mg[k].want, m);
        }
    }
    ra_library_t *lib = (ra_library_t *)app_library(app);
    st_check(st, lib != NULL && ra_library_overflow_px(lib) == 0, "Library must not overflow with Vibes Mono metrics");
    st_shot(st, app, "30_fonts_library_typography");
    app_destroy(app);

    /* 5. Library rows: a second book whose title really wraps at 142 px. The
     * one-line row keeps y=18/h=18; the wrapped one gets two full 18 px lines. */
    static const char *LongT = "The Lighthouse Keeper\xE2\x80\x99s Almanac";
    char pkg2[1700];
    snprintf(pkg2, sizeof(pkg2), "%s/the-tide-almanac", books);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", pkg, pkg2);
    int staged2 = system(cmd) == 0;
    snprintf(tmp, sizeof(tmp), "%s/manifest.json", pkg2);
    staged2 = staged2 && st_replace_in_file(tmp, "the-lantern-keeper", "the-tide-almanac") == 0;
    staged2 = staged2 && st_replace_in_file(tmp, "\"The Keeper\xE2\x80\x99s Lantern\"", "\"The Lighthouse Keeper\xE2\x80\x99s Almanac\"") == 0;
    staged2 = staged2 && st_replace_in_file(tmp, "ReadAlong Fixture Authors", "Another Author") == 0;
    st_check(st, staged2, "could not stage the long-title book under %s", pkg2);
    app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "two-book typography library failed: %s", err)) return;
    lv_timer_handler();
    lib = (ra_library_t *)app_library(app);
    st_check(st, app_library_book_count(app) == 2, "typography library must list 2 books (got %d)", app_library_book_count(app));
    for(int i = 0; i < 2; i++) {
        lv_obj_t *row = app_library_row(app, i);
        if(row == NULL) { st_check(st, 0, "typography library row %d missing", i); continue; }
        if(lib_row_label_prefix(row, LongT, 12) != NULL) check_row_title(st, row, LongT, "Another Author", 2);
        else check_row_title(st, row, "The Keeper\xE2\x80\x99s Lantern", "ReadAlong Fixture Authors",
                             ra_font_family_get() == RA_FONT_INTER ? 1 : 2);
    }
    st_check(st, lib != NULL && ra_library_overflow_px(lib) == 0, "two-row Library must not overflow");
    st_shot(st, app, "31_fonts_library_rows_wrap");

    st_step_end(st, id, fb, app, "fonts: Inter body16/ui14/head20 + Vibes Mono 14/14/20b, %d glyphs checked per font; typography unfolded in reader, Contents, Library",
                (int)(0x7F - 0x20 + sizeof(book_cps) / sizeof(book_cps[0])));
    app_destroy(app);
}


/* ======================================================================== *
 *  Phase J: F2 figures (marker row, on-demand viewer, zoom/pinch, setting)  *
 * ======================================================================== */

static int fg_find_marker(app_t *app, int *out_slot)
{
    ra_loaded_chapter_t *lc = app_loaded(app);
    if(lc == NULL) return -1;
    for(int s = 0; s < lc->sentence_count; s++) {
        if(lc->figure_slot[s]) { if(out_slot) *out_slot = lc->figure_slot[s] - 1; return s; }
    }
    return -1;
}

/* Browse until sentence s is on the built page; returns its widget. */
static lv_obj_t *fg_show_sentence(st_t *st, app_t *app, int s)
{
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    if(ui == NULL || ch == NULL || s < 0) return NULL;
    for(int guard = 0; guard < 8 && ra_ui_sentence_widget(ui, s) == NULL; guard++) {
        int want = ch->sentence_page[s];
        ra_ui_browse(ui, want > ra_ui_built_page(ui) ? +1 : -1);
        advance_ms(st, app, 50);
    }
    /* F12: the whole row in view (a row partly under the view's edge has
     * only the part in view to hit). */
    if(ra_ui_sentence_widget(ui, s) != NULL && !ra_ui_row_in_view(ui, s)) {
        ra_ui_scroll_to_sentence(ui, s);
        advance_ms(st, app, 50);
    }
    return ra_ui_sentence_widget(ui, s);
}

/* Spec: readable text. A viewer note must fit its label (no clipped second
 * line): text height <= the label's content height, label inside the body. */
static void fg_msg_fits(st_t *st, ra_figure_t *fig, const char *what)
{
    lv_obj_t *m = fig ? ra_figure_message_label(fig) : NULL;
    if(m == NULL) { st_check(st, 0, "viewer message label (%s)", what); return; }
    lv_obj_update_layout(m);
    if(lv_obj_has_flag(m, LV_OBJ_FLAG_HIDDEN)) return;
    int32_t text_h = lv_obj_get_self_height(m), cont_h = lv_obj_get_content_height(m);
    int32_t y = lv_obj_get_y(m), h = lv_obj_get_height(m);
    st_check(st, text_h > 0 && text_h <= cont_h && y >= 0 && y + h <= RA_FIG_BODY_H,
             "viewer message '%s' fits its label (%s: text %d px, content %d px, y %d..%d of %d)", ra_figure_message(fig), what,
             (int)text_h, (int)cont_h, (int)y, (int)(y + h), RA_FIG_BODY_H);
}

static void fg_all_msgs_fit(st_t *st, ra_figure_t *fig, const char *what, const char *restore)
{
    static const char *const msgs[] = { "Loading figure\xE2\x80\xA6", "Not enough memory for this figure",
                                        "Not enough memory to enlarge", "Could not read this figure" };
    for(int k = 0; k < (int)(sizeof(msgs) / sizeof(msgs[0])); k++) {
        ra_figure_set_message(fig, msgs[k]);
        fg_msg_fits(st, fig, what);
    }
    ra_figure_set_message(fig, restore);
}

static int fg_wait_loaded(st_t *st, app_t *app, int max_ms)
{
    for(int t = 0; t < max_ms; t += 20) {
        if(!app_figure_loading(app)) return 1;
        advance_ms(st, app, 20);
    }
    return !app_figure_loading(app);
}

static int fg_open_marker(st_t *st, app_t *app, const char *what)
{
    int slot = -1;
    int s = fg_find_marker(app, &slot);
    lv_obj_t *w = fg_show_sentence(st, app, s);
    if(!st_check(st, w != NULL, "%s: marker sentence must be on a reachable page", what)) return -1;
    do_click(st, w, what);
    lv_timer_handler();
    return s;
}

static void *fg_refuse_view(void *ctx, uint32_t bytes) { (void)ctx; (void)bytes; return NULL; }
static void *s_fg_view_once;
static void *fg_view_once(void *ctx, uint32_t bytes)
{
    (void)ctx; (void)bytes;
    void *p = s_fg_view_once;
    s_fg_view_once = NULL;
    return p;
}

/* Back from the viewer: the swipe from the left edge (no Back button). */
static void fg_back(st_t *st, app_t *app)
{
    ra_figure_t *fig = app_figure(app);
    if(fig != NULL) ra_figure_back(fig);
    advance_ms(st, app, 40);
}

/* Open Settings over the Library through its gear. */
static ra_setpanel_t *fg_lib_settings(st_t *st, app_t *app)
{
    do_click(st, app_library_settings_button(app), "Library gear");
    lv_timer_handler();
    return app_library_setpanel(app);
}

static void pol_hit_scan(st_t *st, lv_obj_t *panel, const char *what);
static int pol_shown(lv_obj_t *o);
static void pol_targets(st_t *st, lv_obj_t *root, const char *what);

static void pol_column_scan(st_t *st, ra_ui_t *ui, const char *what);

/* Inline images: "[Image K]" rows of chapters/chNN.imgs (equations and
 * symbols set as pictures in the EPUB) sit in the text flow, are never a
 * sentence, load lazily after the page is built, are freed on a page change
 * and follow the theme ink. The fixture also has an uncaptioned
 * "Figure 1.1" (an F2 marker with a dotted number) in ch02. */
static void step_inline_images(st_t *st, const app_opts_t *base)
{
    const char *id = "26";
    int fb = st_step_begin(st, id, "Inline images (equation rows in the text flow, lazy load, freed on page change, never highlighted, light/dark)");
    if(st->o->inline_package_dir == NULL || access(st->o->inline_package_dir, F_OK) != 0) {
        st_check(st, 0, "inline fixture missing (%s): run fixture/make_inline_fixture.py",
                 st->o->inline_package_dir ? st->o->inline_package_dir : "(none)");
        return;
    }
    char root[1400], books[1500], statedir[1500], cmd[3400];
    snprintf(root, sizeof(root), "%s/inline-lib", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -RL '%s' '%s/'", st->o->inline_package_dir, books);
    st_check(st, system(cmd) == 0, "could not stage the inline package under %s", books);
    ra_theme_set(RA_THEME_LIGHT);
    const ra_palette_t *L = ra_theme_palette(RA_THEME_LIGHT);
    const ra_palette_t *D = ra_theme_palette(RA_THEME_DARK);

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_FILE;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "inline library app failed: %s", err)) return;
    lv_timer_handler();
    do_click(st, app_library_row(app, 0), "open the book with equations");
    lv_timer_handler();
    ra_ui_t *ui = ui_of(app);
    ra_loaded_chapter_t *lc = app_loaded(app);
    const ra_chapter_t *ch = ch_of(app);
    if(!st_check(st, ui != NULL && lc != NULL && ch != NULL, "reader open")) { app_destroy(app); return; }
    ra_inline_view_t *v = ra_ui_inline(ui);
    st_check(st, lc->inl.count == 2, "ch01 must list 2 inline images (got %d)", lc->inl.count);

    /* 1. Both rows are bound to their "[Image K]" lines, carry no cue and
     *    occupy a fixed-height row of the page. */
    int rows[2] = { -1, -1 }, nrow = 0;
    for(int s = 0; s < ch->sentence_count && nrow < 2; s++)
        if(ra_ui_inline_slot(ui, s) >= 0) rows[nrow++] = s;
    st_check(st, nrow == 2 && rows[0] >= 0 && rows[1] > rows[0], "two image rows mapped (%d, %d)", rows[0], rows[1]);
    for(int i = 0; i < nrow; i++) {
        int s = rows[i];
        st_check(st, strncmp(lc->texts[s], "[Image ", 7) == 0 && ch->sentence_cue[s] < 0,
                 "image line %d: '[Image K]' without a cue ('%s')", s, lc->texts[s]);
    }
    int eq = nrow ? rows[0] : 0;
    int before = app_inline_loads(app);
    lv_obj_t *w = fg_show_sentence(st, app, eq);
    st_check(st, w != NULL, "equation row must be on a page");
    st_check(st, ra_inline_page_rows(v) >= 1, "page lists its image rows (%d)", ra_inline_page_rows(v));
    advance_ms(st, app, 300);
    int loads = app_inline_loads(app) - before;
    st_check(st, ra_inline_page_loaded(v) == ra_inline_page_rows(v) && ra_inline_page_rows(v) >= 1,
             "every image row of the page loads lazily (%d of %d)", ra_inline_page_loaded(v), ra_inline_page_rows(v));
    st_check(st, loads >= 1 && loads <= ra_inline_page_rows(v), "one file read per image row (%d reads)", loads);
    int k0 = nrow ? ra_ui_inline_slot(ui, eq) : -1;
    lv_obj_t *img = ra_inline_row_image(v, k0);
    const ra_inline_img_t *im = k0 >= 0 ? &lc->inl.img[k0] : NULL;
    st_check(st, img != NULL && lv_obj_check_type(img, &lv_image_class), "equation row draws an lv_image");
    if(img && im && w) {
        lv_obj_update_layout(img);
        lv_area_t a, wa;
        lv_obj_get_coords(img, &a);
        lv_obj_get_coords(w, &wa);
        st_check(st, lv_area_get_width(&a) == im->w && lv_area_get_height(&a) == im->h,
                 "image at natural size %dx%d (got %dx%d)", im->w, im->h, (int)lv_area_get_width(&a), (int)lv_area_get_height(&a));
        st_check(st, a.x1 >= 0 && a.x2 < 240 && a.y1 >= wa.y1 && a.y2 <= wa.y2,
                 "image inside the screen and its row (%d,%d..%d,%d in row %d..%d)",
                 (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2, (int)wa.y1, (int)wa.y2);
        st_check(st, lv_color_eq(lv_obj_get_style_image_recolor(img, LV_PART_MAIN), lv_color_hex(L->ink_body)),
                 "light: image ink is the body ink");
    }
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page with image rows must not overflow (%d)", ra_ui_layout_overflow_px(ui));

    /* 2. Narration walks past the rows: never highlighted, never tappable. */
    ra_ui_on_play_pause(ui);
    int hit = 0;
    for(int t = 0; t < 40; t++) {
        advance_ms(st, app, 250);
        int h = ra_ui_highlighted_sentence(ui);
        for(int i = 0; i < nrow; i++) hit |= h == rows[i];
    }
    st_check(st, !hit, "an image row is never the highlighted sentence");
    if(ra_ui_state(ui)->playing) ra_ui_on_play_pause(ui);
    w = fg_show_sentence(st, app, eq);
    advance_ms(st, app, 300);
    st_shot(st, app, "70_inline_reader_light");

    /* 3. Dark: the same pixels, recoloured with the dark body ink. */
    ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_DARK);
    advance_ms(st, app, 200);
    w = fg_show_sentence(st, app, eq);
    advance_ms(st, app, 300);
    img = ra_inline_row_image(v, k0);
    st_check(st, img != NULL && lv_color_eq(lv_obj_get_style_image_recolor(img, LV_PART_MAIN), lv_color_hex(D->ink_body)),
             "dark: image ink follows the theme");
    st_check(st, ra_inline_page_loaded(v) == ra_inline_page_rows(v), "dark page shows its images");
    st_shot(st, app, "71_inline_reader_dark");
    ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_LIGHT);
    advance_ms(st, app, 100);

    /* 4. A page without image rows holds no pixels; coming back reloads. */
    int freed = 0;
    for(int g = 0; g < 8 && !freed; g++) {
        ra_ui_browse(ui, g < 4 ? +1 : -1);
        advance_ms(st, app, 80);
        freed = ra_inline_page_rows(v) == 0;
        st_out(st, "inline: browse -> page %d, %d image rows, %u bytes", ra_ui_built_page(ui), ra_inline_page_rows(v), (unsigned)ra_inline_live_bytes(v));
    }
    st_check(st, freed, "some page of ch01 has no image rows");
    if(freed) {
        st_check(st, ra_inline_live_bytes(v) == 0, "page change frees image pixels (%u bytes live)", (unsigned)ra_inline_live_bytes(v));
        int l0 = app_inline_loads(app);
        fg_show_sentence(st, app, eq);
        advance_ms(st, app, 300);
        st_check(st, app_inline_loads(app) > l0 && ra_inline_page_loaded(v) == ra_inline_page_rows(v),
                 "returning to the page reloads its images");
    }

    /* 5. ch02: the uncaptioned "Figure 1.1" is an F2 figure marker. */
    app_switch_chapter(app, 1);
    advance_ms(st, app, 100);
    lc = app_loaded(app);
    int fs = -1;
    for(int s = 0; lc && s < lc->ch.sentence_count; s++)
        if(strncmp(lc->texts[s], "[Figure 1.1]", 12) == 0) fs = s;
    st_check(st, lc != NULL && lc->fig_count == 1 && fs >= 0 && ra_ui_figure_slot(ui, fs) == 0,
             "ch02: '[Figure 1.1]' marker opens figure 1 (s=%d)", fs);
    {
        lv_obj_t *fw = fs >= 0 ? fg_show_sentence(st, app, fs) : NULL;
        const char *ft = fw ? lv_label_get_text(fw) : "";
        st_check(st, fw != NULL && strcmp(ft, "Figure 1.1") == 0,
                 "dotted marker row reads 'Figure 1.1' (got '%s')", ft);
    }
    st_check(st, lc != NULL && lc->inl.count == 0 && ra_inline_live_bytes(v) == 0, "ch02 has no inline images");
    st_step_end(st, id, fb, app, "2 image rows, %d lazy reads, pages free on change=%d, dotted figure marker", loads, freed);
    app_destroy(app);
    ra_theme_set(RA_THEME_LIGHT);
}

static void step_figures(st_t *st, const app_opts_t *base)
{
    const char *id = "20";
    int fb = st_step_begin(st, id, "F2 figures (marker row, on-demand viewer with heap guard, zoom/pinch/double tap/pan, free on close, Figures setting, dark viewer)");
    if(st->o->figures_package_dir == NULL || access(st->o->figures_package_dir, F_OK) != 0) {
        st_check(st, 0, "figures fixture missing (%s): run fixture/make_figures_fixture.py",
                 st->o->figures_package_dir ? st->o->figures_package_dir : "(none)");
        return;
    }
    char root[1400], books[1500], statedir[1500], settings[1600], cmd[3400], buf[128];
    snprintf(root, sizeof(root), "%s/figures-lib", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    snprintf(settings, sizeof(settings), "%s/settings.cfg", statedir);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -RL '%s' '%s/'", st->o->figures_package_dir, books);
    st_check(st, system(cmd) == 0, "could not stage the figures package under %s", books);
    ra_theme_set(RA_THEME_LIGHT);
    const ra_palette_t *L = ra_theme_palette(RA_THEME_LIGHT);
    const ra_palette_t *D = ra_theme_palette(RA_THEME_DARK);

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_FILE;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "figures library app failed: %s", err)) return;
    lv_timer_handler();

    /* 1. Figures lives in Settings (Library gear): "On" selected. */
    ra_library_t *lib = (ra_library_t *)app_library(app);
    ra_setpanel_t *fset = fg_lib_settings(st, app);
    lv_obj_t *figbtn = app_library_figures_button(app);
    st_check(st, fset != NULL && figbtn != NULL, "Library Settings must show the Figures setting");
    st_check(st, figbtn && lv_obj_has_state(figbtn, LV_STATE_CHECKED), "Figures 'On' selected by default");
    if(figbtn) lv_obj_update_layout(figbtn);
    st_check(st, figbtn != NULL && lv_obj_get_width(figbtn) >= 44 &&
                 lv_obj_get_height(figbtn) + 2 * (figbtn->spec_attr ? figbtn->spec_attr->ext_click_pad : 0) >= 44,
             "Figures segment must be a 44 px target");
    if(fset) do_click(st, ra_setpanel_back(fset), "Settings Back");
    st_check(st, ra_library_overflow_px(lib) == 0, "Library must not overflow (%d)", ra_library_overflow_px(lib));
    st_shot(st, app, "32_figures_library");

    /* 2. Reader: the marker is a paginated, tappable accent row. */
    do_click(st, app_library_row(app, 0), "open illustrated book");
    lv_timer_handler();
    ra_ui_t *ui = ui_of(app);
    ra_loaded_chapter_t *lc = app_loaded(app);
    int slot = -1;
    int ms = fg_find_marker(app, &slot);
    st_check(st, ui != NULL && lc != NULL && lc->fig_count == 1, "ch01 must load 1 figure (got %d)", lc ? lc->fig_count : -1);
    st_check(st, ms >= 0 && slot == 0 && strncmp(lc->texts[ms], "[Figure 1] ", 11) == 0,
             "marker line '[Figure 1] ...' must be sentence-mapped (s=%d)", ms);
    st_check(st, ms >= 0 && lc->ch.sentence_cue[ms] < 0, "marker must have no cue");
    st_check(st, ra_ui_figure_slot(ui, ms) == 0, "reader must know the marker's figure slot");
    lv_obj_t *mw = fg_show_sentence(st, app, ms);
    st_check(st, mw != NULL, "marker row must be on a page");
    st_check(st, th_text_is(mw, L->accent), "marker text must use the accent colour");
    st_check(st, mw != NULL && lv_obj_get_child_count(mw) == 2 && lv_obj_check_type(lv_obj_get_child(mw, 0), &lv_image_class) &&
             lv_obj_check_type(lv_obj_get_child(mw, 1), &lv_image_class) && strcmp(lv_label_get_text(mw), "Figure 1") == 0,
             "marker row: figure icon, 'Figure 1' and a chevron (is '%s')", mw ? lv_label_get_text(mw) : "?");
    st_check(st, mw != NULL && lv_obj_get_width(mw) >= RA_UI_TEXT_COL_W && lv_obj_get_height(mw) == RA_UI_FIG_ROW_H &&
             RA_UI_FIG_ROW_H >= 44,
             "marker is a full-width row %d px tall (>= 44; is %dx%d)", RA_UI_FIG_ROW_H, mw ? (int)lv_obj_get_width(mw) : 0,
             mw ? (int)lv_obj_get_height(mw) : 0);
    st_check(st, mw != NULL && lv_obj_get_style_bg_opa(mw, LV_PART_MAIN) == LV_OPA_COVER &&
             lv_obj_get_style_border_width(mw, LV_PART_MAIN) == 1 && th_bg_is(mw, L->surface),
             "marker row is filled (surface) with a 1 px rule, so it reads as a control");
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "page with a marker must not overflow (%d)", ra_ui_layout_overflow_px(ui));
    /* Browsing to the marker page turns the strip into Follow; play with
     * the physical-key path instead. */
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 600);
    st_check(st, ra_ui_highlighted_sentence(ui) != ms, "marker must never be highlighted");
    ra_ui_follow(ui);
    fg_show_sentence(st, app, ms);
    advance_ms(st, app, 200);
    st_shot(st, app, "33_figures_reader_marker");
    /* 7.3 on the illustrated book: the figure row and the preview under it
     * are both short; each keeps a 44 px band (they were 38 and 37 px), on
     * this page and on every page of the chapter. */
    pol_column_scan(st, ui, "column figures marker page");
    {
        const ra_chapter_t *fc = ch_of(app);
        int np = fc ? fc->page_count : 0;
        for(int k = 0; k < np + 2; k++) ra_ui_browse(ui, -1);
        for(int pg = 0; pg < np; pg++) {
            advance_ms(st, app, 20);
            char cw[64];
            snprintf(cw, sizeof(cw), "column figures ch1 p%d", pg + 1);
            pol_column_scan(st, ui, cw);
            ra_ui_browse(ui, +1);
        }
        ra_ui_follow(ui);
        fg_show_sentence(st, app, ms);
        advance_ms(st, app, 200);
    }

    /* 3. Tap the marker: viewer opens, loads in bounded chunks, then shows. */
    int32_t pos0 = mock_backend_position(app_backend(app));
    fg_open_marker(st, app, "marker tap");
    ra_figure_t *fig = app_figure(app);
    st_check(st, fig != NULL, "tapping the marker must open the viewer");
    st_check(st, strcmp(ra_ui_notice_text(ui), "Not narrated") != 0, "a marker tap must not report 'Not narrated'");
    st_check(st, fig != NULL && app_figure_loading(app) && strstr(ra_figure_message(fig), "Loading") != NULL,
             "viewer must show 'Loading figure' while the pixels stream in");
    fg_msg_fits(st, fig, "loading");
    st_check(st, fig != NULL && strncmp(ra_figure_title_text(fig), "Figure ", 7) == 0,
             "the viewer bar is titled 'Figure N' (is '%s')", fig ? ra_figure_title_text(fig) : "?");
    if(fig != NULL) {
        /* Rev 4: while the figure loads the viewer stays hidden behind the
         * reader (the zoom opens on the figure, never on 'Loading'). */
        st_check(st, ra_ui_figure_waiting(ui) && lv_obj_has_flag(ra_figure_root(fig), LV_OBJ_FLAG_HIDDEN) &&
                     !lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN),
                 "loading: the viewer waits hidden, the reader stays (no zoom onto 'Loading figure')");
        pol_targets(st, ra_figure_root(fig), "figure viewer loading");
    }
    /* Frame budget (ra_figure_pace, shared with the device): a frame that has
     * already spent more than RA_FIG_FRAME_US reads no chunk at all. */
    {
        size_t got0 = app_figure_got(app);
        uint32_t sb0 = app_figure_pace(app)->skip_budget, rd0 = app_figure_pace(app)->reads;
        app_set_frame_work_us(app, RA_FIG_FRAME_US + 2000u);
        advance_ms(st, app, 200);
        st_check(st, app_figure_loading(app) && app_figure_got(app) == got0 && app_figure_pace(app)->reads == rd0 &&
                 app_figure_pace(app)->skip_budget >= sb0 + 15,
                 "no chunk is read on a frame already over the %u us budget (%zu B read, %u skips)", RA_FIG_FRAME_US,
                 app_figure_got(app) - got0, (unsigned)(app_figure_pace(app)->skip_budget - sb0));
        app_set_frame_work_us(app, RA_FIG_FRAME_US);
        advance_ms(st, app, 30);
        st_check(st, app_figure_got(app) > got0, "a frame at the budget reads again");
        app_set_frame_work_us(app, 0);
    }
    st_check(st, fg_wait_loaded(st, app, 2000), "figure load must finish");
    int opens = 0, frees = 0, refused = 0, details = 0, maxread = 0;
    app_figure_stats(app, &opens, &frees, &refused, &details, &maxread);
    const lv_image_dsc_t *dsc = fig ? ra_figure_dsc(fig) : NULL;
    st_check(st, dsc != NULL && dsc->header.w == 240 && dsc->header.h == 320, "base figure 240x320 must be shown");
    st_check(st, app_figure_live_bytes(app) == 240u * 320u * 2u, "only the base pixels are held (%zu B)", app_figure_live_bytes(app));
    st_check(st, maxread > 0 && maxread <= 8192, "pixels must be read in <= 8 KiB chunks (max %d)", maxread);
    st_check(st, lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN), "reader is hidden under the opaque viewer");
    st_check(st, ra_figure_zoom(fig) == ra_figure_fit_zoom(fig) && ra_figure_fit_zoom(fig) == 256, "opens at Fit (1:1 for a fitted figure)");
    st_check(st, fig && th_bg_is(ra_figure_root(fig), L->paper), "light viewer background");
    st_check(st, fig && ra_figure_back_button(fig) != NULL && ra_figure_fit_button(fig) == NULL &&
                 ra_figure_zoom_in_button(fig) == NULL && ra_figure_zoom_out_button(fig) == NULL,
             "the viewer has a Back arrow and no Fit or zoom buttons (pinch, double tap)");
    {
        int targets = 0;
        lv_obj_t *fr = fig ? ra_figure_root(fig) : NULL;
        for(uint32_t i = 0; fr && i < lv_obj_get_child_count(fr); i++) {
            lv_obj_t *c = lv_obj_get_child(fr, (int32_t)i);
            if(c != ra_figure_body(fig) && lv_obj_has_flag(c, LV_OBJ_FLAG_CLICKABLE)) targets++;
        }
        st_check(st, fig && targets == 0, "no on-screen control in the viewer besides the figure itself (%d)", targets);
    }
    {
        /* One header system: the title is set like every screen title and
         * stands alone (no unexplained speaker beside it). */
        lv_obj_t *hd = fig ? lv_obj_get_parent(ra_figure_back_button(fig)) : NULL;
        lv_obj_t *tl = hd ? lib_row_label(hd, ra_figure_title_text(fig)) : NULL;
        int icons = 0;
        for(uint32_t i = 0; fig && i < lv_obj_get_child_count(ra_figure_root(fig)); i++) {
            lv_obj_t *c = lv_obj_get_child(ra_figure_root(fig), (int32_t)i);
            if(lv_obj_check_type(c, &lv_image_class) && pol_shown(c)) icons++;
        }
        st_check(st, tl != NULL && lv_obj_get_style_text_font(tl, LV_PART_MAIN) == RA_W_FONT_TITLE && lv_obj_get_x(tl) == 44 && icons == 0,
                 "viewer title '%s' is a header title right of the back arrow, no status icon (%d icons)", fig ? ra_figure_title_text(fig) : "?",
                 icons);
    }
    advance_ms(st, app, 400);
    st_check(st, mock_backend_position(app_backend(app)) > pos0 + 500, "narration keeps playing behind the viewer");
    /* S1: the viewer adds nothing to the idle poll (paused). */
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 200);
    ra_ui_reset_counters(ui);
    uint32_t applies0 = ra_figure_apply_count(fig);
    advance_ms(st, app, 1000);
    st_check(st, ra_ui_lv_set_count(ui) == 0 && ra_figure_apply_count(fig) == applies0,
             "idle polls with the viewer open must do 0 LVGL sets (got %u)", (unsigned)ra_ui_lv_set_count(ui));
    pol_hit_scan(st, ra_figure_root(fig), "figure viewer");
    pol_targets(st, ra_figure_root(fig), "figure viewer at Fit");
    st_shot(st, app, "34_figures_viewer_fit");

    /* 4. Zoom in: the viewer samples the base into its view buffer at once
     * (no LVGL scaling: the NanoApps LVGL cannot scale RGB565); the sharper
     * copy streams in and replaces the base. */
    ra_figure_zoom_step(fig, +1);       /* a pinch step: x1.5 */
    st_check(st, ra_figure_zoom(fig) == 384, "Zoom in = x1.5 (got %d)", ra_figure_zoom(fig));
    st_check(st, app_figure_loading(app), "first zoom past Fit must start the detail load");
    /* No chunk read while a pan is redrawing the view; the load resumes after. */
    {
        size_t got0 = app_figure_got(app);
        uint32_t sy0 = app_figure_pace(app)->skip_busy;
        ra_figure_drag(fig, RA_FIG_DRAG_BEGIN, 150, 250);
        ra_figure_drag(fig, RA_FIG_DRAG_MOVE, 120, 220);
        advance_ms(st, app, 100);
        st_check(st, app_figure_loading(app) && app_figure_got(app) == got0 && app_figure_pace(app)->skip_busy > sy0,
                 "no chunk is read while a pan is in progress (%zu B read)", app_figure_got(app) - got0);
        ra_figure_drag(fig, RA_FIG_DRAG_END, 150, 250);       /* back where it was */
    }
    fg_wait_loaded(st, app, 3000);
    dsc = ra_figure_dsc(fig);
    st_check(st, dsc != NULL && dsc->header.w == 313 && dsc->header.h == 418, "detail copy 313x418 must replace the base");
    st_check(st, ra_figure_view_buffer(fig) && app_figure_live_bytes(app) == 313u * 418u * 2u + RA_FIG_VIEW_BYTES,
             "base pixels freed after the swap; detail + one view buffer held (%zu B)", app_figure_live_bytes(app));
    lv_obj_t *img = ra_figure_image(fig);
    st_check(st, ra_figure_display_w(fig) == 360 && ra_figure_display_h(fig) == 480, "displayed size follows zoom (got %dx%d)",
             ra_figure_display_w(fig), ra_figure_display_h(fig));
    st_check(st, img && lv_obj_get_width(img) == RA_FIG_BODY_W && lv_obj_get_height(img) == RA_FIG_BODY_H,
             "zoomed view fills the body (sampled by the viewer, not LVGL scale)");
    {
        /* The view really holds figure pixels: not all one colour. */
        const lv_image_dsc_t *vd = (const lv_image_dsc_t *)lv_image_get_src(img);
        int varied = 0;
        if(vd && vd != ra_figure_dsc(fig) && vd->data) {
            const uint16_t *px = (const uint16_t *)vd->data;
            for(int k = 1; k < (int)(vd->header.w * vd->header.h); k++) if(px[k] != px[0]) { varied = 1; break; }
        }
        st_check(st, varied, "zoomed view buffer must contain the figure");
    }
    pol_targets(st, ra_figure_root(fig), "figure viewer zoomed");
    st_shot(st, app, "35_figures_viewer_zoom");

    /* 5. Pinch (two contacts spreading around the lamp room), rate-limited. */
    int z0 = ra_figure_zoom(fig);
    ra_figure_pinch(fig, RA_FIG_PINCH_BEGIN, 100, 150, 140, 150);
    int psx = ra_figure_scroll_x(fig);
    ra_figure_drag(fig, RA_FIG_DRAG_MOVE, 10, 10);
    st_check(st, ra_figure_pinch_active(fig) && ra_figure_scroll_x(fig) == psx, "pinch locks the pair; one-finger drag is ignored meanwhile");
    ra_figure_pinch(fig, RA_FIG_PINCH_MOVE, 90, 150, 150, 150);
    int zfast = ra_figure_zoom(fig);
    advance_ms(st, app, 80);
    ra_figure_pinch(fig, RA_FIG_PINCH_MOVE, 70, 150, 170, 150);
    advance_ms(st, app, 80);
    ra_figure_pinch(fig, RA_FIG_PINCH_END, 60, 150, 180, 150);
    int z1 = ra_figure_zoom(fig);
    st_check(st, zfast == z0, "a move within %d ms of the last apply is deferred (rate limit)", RA_FIG_PINCH_MS);
    st_check(st, z1 > z0 * 2, "spreading 40 -> 120 px must zoom in (%d -> %d)", z0, z1);
    st_check(st, z1 <= ra_figure_max_zoom(fig), "pinch zoom is clamped to max");
    st_check(st, !ra_figure_pinch_active(fig), "pinch end releases the pair");
    int sx0 = ra_figure_scroll_x(fig), sy0 = ra_figure_scroll_y(fig);
    st_check(st, sx0 > 0, "zooming around a point scrolls the figure under it (sx=%d)", sx0);
    /* A tap right after the pinch is swallowed (no accidental double tap). */
    ra_figure_tap(fig, 120, 200);
    ra_figure_tap(fig, 120, 200);
    st_check(st, ra_figure_zoom(fig) == z1, "taps right after a pinch are ignored");
    st_shot(st, app, "36_figures_viewer_pinch");

    /* 6. Drag pans: finger moves left/up by 40/60 px -> view moves right/down.
     * Pan redraws are throttled like pinch: first move at once, then at most
     * one per RA_FIG_PINCH_MS, and the release always lands. */
    uint32_t ap0 = ra_figure_apply_count(fig);
    ra_figure_drag(fig, RA_FIG_DRAG_BEGIN, 150, 250);
    ra_figure_drag(fig, RA_FIG_DRAG_MOVE, 147, 248);
    st_check(st, ra_figure_scroll_x(fig) == sx0, "a %d px wobble is not a pan", 3);
    ra_figure_drag(fig, RA_FIG_DRAG_MOVE, 130, 220);
    st_check(st, ra_figure_apply_count(fig) == ap0 + 1 && ra_figure_scroll_x(fig) == sx0 + 20 && ra_figure_scroll_y(fig) == sy0 + 30,
             "the first pan move redraws at once");
    ra_figure_drag(fig, RA_FIG_DRAG_MOVE, 120, 205);
    st_check(st, ra_figure_apply_count(fig) == ap0 + 1 && ra_figure_pan_pending(fig) && ra_figure_scroll_x(fig) == sx0 + 20,
             "a pan move within %d ms of the last redraw is deferred", RA_FIG_PINCH_MS);
    advance_ms(st, app, RA_FIG_PINCH_MS + 4);
    ra_figure_drag(fig, RA_FIG_DRAG_MOVE, 115, 197);
    st_check(st, ra_figure_apply_count(fig) == ap0 + 2 && !ra_figure_pan_pending(fig) && ra_figure_scroll_x(fig) == sx0 + 35 &&
             ra_figure_scroll_y(fig) == sy0 + 53, "after %d ms the next pan move redraws", RA_FIG_PINCH_MS);
    ra_figure_drag(fig, RA_FIG_DRAG_MOVE, 112, 193);
    ra_figure_drag(fig, RA_FIG_DRAG_END, 110, 190);
    lv_timer_handler();
    st_check(st, ra_figure_apply_count(fig) == ap0 + 3, "5 drag events, 3 redraws: throttled, release applied (got %u)",
             (unsigned)(ra_figure_apply_count(fig) - ap0));
    st_check(st, ra_figure_scroll_x(fig) == sx0 + 40 && ra_figure_scroll_y(fig) == sy0 + 60,
             "drag pans the zoomed figure (%d,%d -> %d,%d)", sx0, sy0, ra_figure_scroll_x(fig), ra_figure_scroll_y(fig));

    /* 7. Double tap toggles Fit <-> 2x; Fit returns to fit. */
    advance_ms(st, app, 400);
    ra_figure_tap(fig, 120, 200);
    advance_ms(st, app, 120);
    ra_figure_tap(fig, 124, 204);
    st_check(st, ra_figure_zoom(fig) == ra_figure_fit_zoom(fig), "double tap when zoomed returns to Fit");
    advance_ms(st, app, 400);
    ra_figure_tap(fig, 120, 120);
    advance_ms(st, app, 400);
    ra_figure_tap(fig, 120, 120);
    st_check(st, ra_figure_zoom(fig) == ra_figure_fit_zoom(fig), "two taps 400 ms apart are not a double tap");
    advance_ms(st, app, 100);
    ra_figure_tap(fig, 120, 120);
    st_check(st, ra_figure_zoom(fig) == 2 * ra_figure_fit_zoom(fig), "double tap at Fit zooms to 2x (got %d)", ra_figure_zoom(fig));
    ra_figure_fit(fig);
    st_check(st, ra_figure_zoom(fig) == ra_figure_fit_zoom(fig) && ra_figure_scroll_x(fig) == 0 && ra_figure_scroll_y(fig) == 0,
             "Fit shows the whole figure again");
    ra_figure_zoom_step(fig, -1);
    st_check(st, ra_figure_zoom(fig) == ra_figure_fit_zoom(fig), "Zoom out stops at Fit");

    /* 8. Back frees everything and returns to the same reader page. */
    int page_before = ra_ui_built_page(ui);
    fg_back(st, app);
    app_figure_stats(app, &opens, &frees, &refused, &details, &maxread);
    st_check(st, app_figure(app) == NULL, "Back must close the viewer");
    st_check(st, app_figure_live_bytes(app) == 0 && opens == 1 && frees == 1 && details == 1,
             "pixels freed on close (live %zu, opens %d, frees %d, detail loads %d)", app_figure_live_bytes(app), opens, frees, details);
    st_check(st, !lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN) && ra_ui_built_page(ui) == page_before,
             "reader is back on the same page");

    /* 9. Heap guard: not enough contiguous memory -> message, nothing allocated. */
    app_set_heap_largest(app, 200000);
    fg_open_marker(st, app, "marker tap (low memory)");
    fig = app_figure(app);
    st_check(st, fig && strstr(ra_figure_message(fig), "Not enough memory") != NULL && !app_figure_loading(app) &&
             app_figure_live_bytes(app) == 0, "low memory: viewer says so and allocates nothing");
    fg_msg_fits(st, fig, "low memory");
    st_check(st, fig && ra_figure_zoom_in_button(fig) == NULL && ra_figure_fit_button(fig) == NULL &&
                 strstr(lv_label_get_text(ra_figure_message_label(fig)), "Back returns") == NULL,
             "low memory: no zoom bar, no Fit, and the message does not repeat Back");
    if(fig != NULL) {
        pol_targets(st, ra_figure_root(fig), "figure viewer low memory");
        pol_hit_scan(st, ra_figure_root(fig), "figure viewer low memory");
    }
    st_shot(st, app, "37_figures_viewer_low_memory");
    fg_all_msgs_fit(st, fig, "empty body", "Not enough memory for this figure");
    fg_back(st, app);
    /* Base fits but the view buffer does not: zoom is refused, the viewer
     * stays at Fit and says so over the figure. */
    app_set_heap_largest(app, 240u * 320u * 2u + 128u * 1024u + 4096u);
    fg_open_marker(st, app, "marker tap (no room to zoom)");
    fig = app_figure(app);
    fg_wait_loaded(st, app, 2000);
    if(fig) ra_figure_zoom_step(fig, +1);
    st_check(st, fig && ra_figure_zoom(fig) == ra_figure_fit_zoom(fig) && strstr(ra_figure_message(fig), "Not enough memory to enlarge") &&
             ra_figure_dsc(fig) && ra_figure_dsc(fig)->header.w == 240, "no room for the view buffer: stays at Fit and says so");
    fg_msg_fits(st, fig, "no zoom");
    st_shot(st, app, "37b_figures_viewer_no_zoom");
    fg_all_msgs_fit(st, fig, "over a figure", "Not enough memory to enlarge");
    fg_back(st, app);
    app_set_heap_largest(app, 240u * 320u * 2u + RA_FIG_VIEW_BYTES + 128u * 1024u + 4096u);
    fg_open_marker(st, app, "marker tap (no room for detail)");
    fig = app_figure(app);
    fg_wait_loaded(st, app, 2000);
    if(fig) ra_figure_zoom_step(fig, +1);
    fg_wait_loaded(st, app, 1000);
    dsc = fig ? ra_figure_dsc(fig) : NULL;
    app_figure_stats(app, &opens, &frees, &refused, &details, &maxread);
    st_check(st, dsc && dsc->header.w == 240 && ra_figure_zoom(fig) == 384 && refused >= 2,
             "without room for the detail copy the viewer zooms the base (refused %d)", refused);
    fg_back(st, app);
    app_set_heap_largest(app, 0);
    st_check(st, app_figure_live_bytes(app) == 0, "all figure memory returned (%zu B)", app_figure_live_bytes(app));

    /* 9b. A small figure (Fit above 1:1) with no room for the view buffer is
     * shown 1:1 at once, with no note: nobody zoomed. With the buffer it
     * fits at up to 2x; a refused zoom later says "to enlarge". */
    {
        static uint16_t small_px[100 * 80];
        for(int k = 0; k < 100 * 80; k++) small_px[k] = (uint16_t)(k * 7);
        lv_image_dsc_t sd;
        memset(&sd, 0, sizeof sd);
        sd.header.magic = LV_IMAGE_HEADER_MAGIC;
        sd.header.cf = LV_COLOR_FORMAT_RGB565;
        sd.header.w = 100;
        sd.header.h = 80;
        sd.header.stride = 200;
        sd.data = (const uint8_t *)small_px;
        sd.data_size = sizeof small_px;
        ra_figure_cbs_t nc;
        memset(&nc, 0, sizeof nc);
        nc.view_alloc = fg_refuse_view;
        ra_figure_t *sf = ra_figure_create(lv_screen_active(), &nc, 100, 80);
        ra_figure_set_image(sf, &sd);
        lv_timer_handler();
        st_check(st, sf && ra_figure_zoom(sf) == 256 && ra_figure_fit_zoom(sf) == 256 &&
                 ra_figure_display_w(sf) == 100 && ra_figure_message(sf)[0] == 0,
                 "small figure, no view buffer: shown 1:1 without a note (zoom %d, w %d, '%s')",
                 sf ? ra_figure_zoom(sf) : -1, sf ? ra_figure_display_w(sf) : -1, sf ? ra_figure_message(sf) : "");
        ra_figure_zoom_step(sf, 1);
        st_check(st, sf && ra_figure_zoom(sf) == 256, "small figure, no view buffer: zoom stays 1:1");
        ra_figure_destroy(sf);
        static uint8_t view_once[RA_FIG_VIEW_BYTES];
        s_fg_view_once = view_once;
        nc.view_alloc = fg_view_once;
        sf = ra_figure_create(lv_screen_active(), &nc, 100, 80);
        ra_figure_set_image(sf, &sd);
        lv_timer_handler();
        st_check(st, sf && ra_figure_zoom(sf) == 512 && ra_figure_display_w(sf) == 200 && ra_figure_message(sf)[0] == 0,
                 "small figure with a view buffer fits at 2x (zoom %d)", sf ? ra_figure_zoom(sf) : -1);
        ra_figure_destroy(sf);
    }

    /* 10. Chapter 2: a landscape figure without figcaption (alt caption). */
    app_switch_chapter(app, 1);
    advance_ms(st, app, 100);
    lc = app_loaded(app);
    ms = fg_find_marker(app, &slot);
    st_check(st, lc && lc->fig_count == 1 && ms >= 0 && strcmp(lc->texts[ms], "[Figure 2] Wave height through the storm night") == 0,
             "ch02 marker from the alt text");
    fg_open_marker(st, app, "ch02 marker");
    fig = app_figure(app);
    fg_wait_loaded(st, app, 2000);
    dsc = fig ? ra_figure_dsc(fig) : NULL;
    st_check(st, dsc && dsc->header.w == 240 && dsc->header.h == 120 && ra_figure_fit_zoom(fig) == 256, "landscape figure fits the width");
    fg_back(st, app);

    /* 11. Dark theme: viewer and marker take the dark palette. */
    app_show_library(app);
    lv_timer_handler();
    do_click(st, app_library_settings_button(app), "Library gear");
    do_click(st, app_library_setpanel(app) ? ra_setpanel_segment(app_library_setpanel(app), 1) : NULL, "theme Dark");
    lv_timer_handler();
    do_click(st, app_library_row(app, 0), "reopen illustrated book");
    lv_timer_handler();
    ui = ui_of(app);
    if(app_chapter_index(app) != 0) app_switch_chapter(app, 0);
    ms = fg_find_marker(app, &slot);
    mw = fg_show_sentence(st, app, ms);
    st_check(st, th_text_is(mw, D->accent), "dark marker uses the dark accent");
    fg_open_marker(st, app, "marker tap (dark)");
    fig = app_figure(app);
    fg_wait_loaded(st, app, 2000);
    st_check(st, fig && th_bg_is(ra_figure_root(fig), D->paper) && th_bg_is(ra_figure_body(fig), D->paper),
             "dark viewer background");
    st_check(st, fig && ra_figure_back_button(fig) != NULL && ra_figure_zoom_in_button(fig) == NULL, "dark viewer: only the back arrow");
    st_shot(st, app, "38_figures_viewer_dark");
    /* 16.3 in the dark theme too: at Fit and zoomed. */
    if(fig != NULL) {
        pol_targets(st, ra_figure_root(fig), "figure viewer at Fit (dark)");
        pol_hit_scan(st, ra_figure_root(fig), "figure viewer (dark)");
        ra_figure_zoom_step(fig, +1);
        fg_wait_loaded(st, app, 2000);
        st_check(st, ra_figure_zoom(fig) > ra_figure_fit_zoom(fig), "dark viewer zooms in");
        pol_targets(st, ra_figure_root(fig), "figure viewer zoomed (dark)");
    }
    fg_back(st, app);
    app_show_library(app);
    lv_timer_handler();
    do_click(st, app_library_setpanel(app) ? ra_setpanel_segment(app_library_setpanel(app), 0) : NULL, "theme Light");
    lv_timer_handler();

    /* 12. Figures: Off is saved and leaves markers out of the next open. */
    fset = fg_lib_settings(st, app);
    do_click(st, fset ? ra_setpanel_segment(fset, RA_UI_BTN_SET_FIG_OFF - RA_UI_BTN_SET_LIGHT) : NULL, "Figures Off");
    lv_timer_handler();
    th_read_file(settings, buf, sizeof(buf));
    st_check(st, !app_figures_on(app) && lv_obj_has_state(ra_setpanel_segment(fset, RA_UI_BTN_SET_FIG_OFF - RA_UI_BTN_SET_LIGHT),
                                                          LV_STATE_CHECKED), "Figures 'Off' selected");
    st_check(st, strstr(buf, "theme=light\n") && strstr(buf, "figures=off\n"), "settings.cfg keeps theme and adds figures=off (got '%s')", buf);
    if(fset) do_click(st, ra_setpanel_back(fset), "Settings Back");
    do_click(st, app_library_row(app, 0), "open with figures off");
    lv_timer_handler();
    if(app_chapter_index(app) != 0) app_switch_chapter(app, 0);
    lc = app_loaded(app);
    int any_marker = 0;
    for(int s = 0; lc && s < lc->sentence_count; s++) if(strncmp(lc->texts[s], "[Figure", 7) == 0) any_marker = 1;
    st_check(st, lc && lc->fig_count == 0 && lc->fig_dropped == 1 && !any_marker && lc->sentence_count == 6,
             "Figures off: no marker line in the chapter (sentences %d)", lc ? lc->sentence_count : -1);
    st_check(st, ra_ui_layout_overflow_px(ui_of(app)) == 0, "Figures off pages fit");
    st_shot(st, app, "39_figures_off_reader");
    app_destroy(app);
    app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "figures relaunch failed: %s", err)) return;
    lv_timer_handler();
    fset = fg_lib_settings(st, app);
    figbtn = app_library_figures_button(app);
    st_check(st, !app_figures_on(app) && figbtn && !lv_obj_has_state(figbtn, LV_STATE_CHECKED), "relaunch keeps Figures: Off");
    do_click(st, figbtn, "Figures on");
    lv_timer_handler();
    th_read_file(settings, buf, sizeof(buf));
    st_check(st, app_figures_on(app) && strstr(buf, "figures=") == NULL, "back on: settings.cfg drops figures= (got '%s')", buf);

    st_step_end(st, id, fb, app, "figures: marker row, chunked on-demand load, detail swap, pinch/double tap/pan, heap guard, freed on Back, Figures setting persisted, dark viewer");
    app_destroy(app);
    ra_theme_set(RA_THEME_LIGHT);
}


/* ======================================================================== *
 *  Phase K: swipes, the status strip and the Settings panel                 *
 * ======================================================================== */

/* (step_rich_text follows the pointer helpers below) */
/* A real LVGL pointer device driven by the test (one finger, like
 * hb_lv_surface on the device), so swipes go through LVGL's own press,
 * gesture and release processing instead of synthetic events. */
static lv_indev_t *s_ptr;
static lv_point_t s_ptr_pt;
static int s_ptr_down;

static void ptr_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = s_ptr_pt;
    data->state = s_ptr_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void ptr_attach(void)
{
    s_ptr = lv_indev_create();
    lv_indev_set_type(s_ptr, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_ptr, ptr_read_cb);
    lv_indev_set_scroll_limit(s_ptr, 10);          /* as hb_lv_surface */
    lv_timer_pause(lv_indev_get_read_timer(s_ptr)); /* read only when told */
    s_ptr_down = 0;
}

static void ptr_detach(void)
{
    if(s_ptr) lv_indev_delete(s_ptr);
    s_ptr = NULL;
}

/* Tests give logical points. A turned display reads the panel point (as
 * the device's touch mailbox) and LVGL rotates it once, so send the panel
 * point: the inverse of lv_display_rotate_point. */
static void ptr_step(app_t *app, int x, int y, int down, int ms)
{
    lv_display_t *d = lv_display_get_default();
    lv_display_rotation_t r = d ? lv_display_get_rotation(d) : LV_DISPLAY_ROTATION_0;
    if(r == LV_DISPLAY_ROTATION_90) {
        int px = y, py = (int)lv_display_get_original_vertical_resolution(d) - 1 - x;
        x = px; y = py;
    }
    else if(r == LV_DISPLAY_ROTATION_270) {
        int px = (int)lv_display_get_original_horizontal_resolution(d) - 1 - y, py = x;
        x = px; y = py;
    }
    s_ptr_pt.x = x;
    s_ptr_pt.y = y;
    s_ptr_down = down;
    if(ms > 0) {
        lv_tick_inc((uint32_t)ms);
        app_tick(app, (uint32_t)ms);
    }
    lv_indev_read(s_ptr);
}

/* Press at (x0, y0), move to (x1, y1) in n reads ms apart, lift. */
static void ptr_swipe(app_t *app, int x0, int y0, int x1, int y1, int n, int ms)
{
    ptr_step(app, x0, y0, 1, 0);
    for(int i = 1; i <= n; i++) ptr_step(app, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, 1, ms);
    ptr_step(app, x1, y1, 0, ms);
    lv_timer_handler();
}
/* Press, move in n reads ms apart, hold still hold_ms (so the release
 * carries no speed: no fling), lift. */
static void ptr_drag_hold(app_t *app, int x0, int y0, int x1, int y1, int n, int ms, int hold_ms)
{
    ptr_step(app, x0, y0, 1, 0);
    lv_timer_handler();
    for(int i = 1; i <= n; i++) {
        ptr_step(app, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, 1, ms);
        lv_timer_handler();
    }
    for(int t = 0; t < hold_ms; t += 20) {
        ptr_step(app, x1, y1, 1, 20);
        lv_timer_handler();
    }
    ptr_step(app, x1, y1, 0, 10);
    lv_timer_handler();
}
/* Fast: 20 px per read, LVGL's gesture recogniser fires. */
#define SWIPE_FAST(app, x0, y0, x1, y1) ptr_swipe(app, x0, y0, x1, y1, 6, 16)
/* Slow: 2 px per read (below gesture_min_velocity), only the delta path. */
#define SWIPE_SLOW(app, x0, y0, x1, y1) ptr_swipe(app, x0, y0, x1, y1, 30, 10)

static void ptr_tap(app_t *app, int x, int y)
{
    ptr_step(app, x, y, 1, 0);
    ptr_step(app, x, y, 1, 30);
    ptr_step(app, x, y, 0, 30);
    lv_timer_handler();
}

/* Back from the figure viewer with a real pointer: the swipe from the left
 * edge (the viewer has no Back button). */
static void fg_swipe_back(app_t *app)
{
    SWIPE_FAST(app, 4, 230, 124, 230);
    lv_timer_handler();
}

/* F5 rich text: emphasis, small caps, superscripts, headings, lists, block
 * quotes and table cells from chapters/chNN.rich draw with synthetic styles
 * of the regular face (no new font data); a footnote marker opens the note
 * sheet on a real pointer tap without moving the page or seeking, and any
 * tap closes it. Fixture: fixture/make_rich_fixture.py. */
static uint32_t ep_pixel(const char *bmp, int x, int y);
static int ep_near(uint32_t a, uint32_t b, int tol);

static int rich_find(const ra_loaded_chapter_t *lc, const char *prefix)
{
    for(int s = 0; lc && s < lc->ch.sentence_count; s++)
        if(lc->texts[s] && strncmp(lc->texts[s], prefix, strlen(prefix)) == 0) return s;
    return -1;
}

static uint32_t rich_first_cp(const char *t)
{
    const unsigned char *u = (const unsigned char *)t;
    if((u[0] & 0xF8) == 0xF0) return (uint32_t)(u[0] & 7) << 18 | (uint32_t)(u[1] & 0x3F) << 12 | (uint32_t)(u[2] & 0x3F) << 6 | (u[3] & 0x3F);
    return u[0];
}

static uint32_t ep_pixel(const char *bmp, int x, int y);

static void step_rich_text(st_t *st, const app_opts_t *base)
{
    const char *id = "29";
    int fb = st_step_begin(st, id, "F5 rich text (italic/bold/small caps/sup, heading, list, quote, table, footnote sheet on tap, light/dark)");
    if(st->o->rich_package_dir == NULL || access(st->o->rich_package_dir, F_OK) != 0) {
        st_check(st, 0, "rich fixture missing (%s): run fixture/make_rich_fixture.py",
                 st->o->rich_package_dir ? st->o->rich_package_dir : "(none)");
        return;
    }
    char root[1400], books[1500], statedir[1500], cmd[3400];
    snprintf(root, sizeof(root), "%s/rich-lib", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -RL '%s' '%s/'", st->o->rich_package_dir, books);
    st_check(st, system(cmd) == 0, "could not stage the rich package under %s", books);
    ra_theme_set(RA_THEME_LIGHT);

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_FILE;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "rich library app failed: %s", err)) return;
    ptr_attach();
    lv_timer_handler();
    do_click(st, app_library_row(app, 0), "open the rich book");
    lv_timer_handler();
    ra_ui_t *ui = ui_of(app);
    ra_loaded_chapter_t *lc = app_loaded(app);
    if(!st_check(st, ui != NULL && lc != NULL, "reader open")) { ptr_detach(); app_destroy(app); return; }
    st_check(st, lc->rich.rows == 25 && lc->rich.notes == 1, "ch01 has 25 rich rows and 1 note (got %d, %d)",
             lc->rich.rows, lc->rich.notes);
    int s_em = rich_find(lc, "Every evening"), s_sc = rich_find(lc, "She carried"), s_fn = rich_find(lc, "Its warm golden");
    int s_h = rich_find(lc, "The Keeper"), s_li = rich_find(lc, "Trim the wick"), s_q = rich_find(lc, "A light that");
    int s_sup = rich_find(lc, "The stair had"), s_td = rich_find(lc, "Light the lamp");
    int s_dusk = rich_find(lc, "Dusk"), s_dawn = rich_find(lc, "Dawn"), s_out = rich_find(lc, "Put it out");
    int s_li2 = rich_find(lc, "Polish the glass"), s_log = rich_find(lc, "The Log");
    int s_season = rich_find(lc, "Season"), s_nw = rich_find(lc, "Northwesterly");
    int plain = rich_find(lc, "At the top of the tower");
    st_check(st, s_em >= 0 && s_sc >= 0 && s_fn >= 0 && s_h >= 0 && s_li >= 0 && s_q >= 0 && s_sup >= 0 && s_td >= 0 && plain >= 0,
             "fixture lines found");
    st_check(st, ra_rich_has(&lc->rich, s_em) && !ra_rich_has(&lc->rich, plain), "styled and plain lines told apart");

    /* 1. Synthetic faces: same metrics source, no new glyph data. */
    const lv_font_t *wf = ra_rich_font(ra_font_body);
    lv_font_glyph_dsc_t gp, gi, gb, gs, gc;
    int ok = lv_font_get_glyph_dsc(ra_font_body, &gp, 'E', 0) &&
             lv_font_get_glyph_dsc(wf, &gi, ra_rich_encode('E', RA_RICH_ITALIC), 0) &&
             lv_font_get_glyph_dsc(wf, &gb, ra_rich_encode('E', RA_RICH_BOLD), 0) &&
             lv_font_get_glyph_dsc(wf, &gs, ra_rich_encode('2', RA_RICH_SUP), 0) &&
             lv_font_get_glyph_dsc(wf, &gc, ra_rich_encode('e', RA_RICH_SMALLCAPS), 0);
    st_check(st, ok && gi.resolved_font == wf, "styled glyphs resolve in the wrapper face");
    st_check(st, ok && gi.box_w > gp.box_w && gi.adv_w == gp.adv_w, "italic leans (box %d > %d) on the same advance", gi.box_w, gp.box_w);
    st_check(st, ok && gb.box_w == gp.box_w + 1 && gb.adv_w == gp.adv_w + 1, "bold is one pixel heavier");
    st_check(st, ok && gs.box_h < gp.box_h && gs.ofs_y > gp.ofs_y, "superscript smaller and raised");
    st_check(st, ok && gc.box_h < gp.box_h && gc.box_h > gp.box_h / 2, "small cap below cap height (%d < %d)", gc.box_h, gp.box_h);
    st_check(st, lv_font_get_line_height(wf) == lv_font_get_line_height(ra_font_body), "wrapper keeps the body line height");
    st_check(st, ra_rich_encode(' ', RA_RICH_ITALIC) == ' ' && ra_rich_encode(',', RA_RICH_BOLD) == ',',
             "break characters stay plain (lines wrap like plain text)");

    /* 2. Rows: composed text, font, inset, rule; heights measured as drawn. */
    /* Paragraph flow: lines draw the composed pieces themselves; read them
     * back with ra_ui_sentence_shown / _look / _inset. */
    static char rt[RA_RICH_COMPOSE_CAP * 2];
    int tx = 0, rule = 0;
    lv_obj_t *w = fg_show_sentence(st, app, s_em);
    st_check(st, w && st_sentence_font(ui, s_em) == wf, "italic line uses the wrapper face");
    st_check(st, w && ra_ui_sentence_shown(ui, s_em, rt, (int)sizeof rt) > 0 && rich_first_cp(rt) >= 0xF0000,
             "'Every evening' drawn italic (private codepoints)");
    w = fg_show_sentence(st, app, plain);
    st_check(st, w && st_sentence_font(ui, plain) == ra_font_body && ra_ui_sentence_shown(ui, plain, rt, (int)sizeof rt) > 0 &&
                 strcmp(rt, lc->texts[plain]) == 0,
             "plain line keeps the body face and its text");
    st_shot(st, app, "90_rich_reader_light");
    /* Lists: a hanging indent. The bullet is drawn in a marker column left
     * of the text, so every line of the item (wrapped ones too) starts at
     * the same x, after the marker. */
    w = fg_show_sentence(st, app, s_li);
    int hang = lc->rich.list_hang < RA_RICH_INDENT_LIST ? RA_RICH_INDENT_LIST : lc->rich.list_hang;
    st_check(st, w && ra_ui_sentence_shown(ui, s_li, rt, (int)sizeof rt) > 0 && strncmp(rt, "Trim", 4) == 0,
             "list item text has no bullet in it (drawn in the hang)");
    st_check(st, w && ra_ui_sentence_inset(ui, s_li, &tx, &rule) && tx == RA_UI_SENT_PAD_H + hang && hang >= RA_RICH_INDENT_LIST,
             "list item hangs %d px (text x %d)", hang, tx);
    {
        /* paragraph flow: the wrapped line starts where the first line's
         * text starts (under the text, not under the bullet in the hang) */
        lv_obj_t *w2 = fg_show_sentence(st, app, s_li2);
        lv_area_t run[16];
        int nr = w2 ? ra_ui_sentence_runs(ui, s_li2, run, 16) : 0;
        st_check(st, nr >= 2, "the long list item wraps (%d lines)", nr);
        st_check(st, nr >= 2 && run[1].x1 == run[0].x1, "wrapped list line starts under the text, not the bullet (x %d vs %d)",
                 nr >= 2 ? (int)run[1].x1 : -1, nr >= 1 ? (int)run[0].x1 : -1);
    }
    w = fg_show_sentence(st, app, s_q);
    st_check(st, w && ra_ui_sentence_inset(ui, s_q, &tx, &rule) && tx == RA_UI_SENT_PAD_H + RA_RICH_INDENT_QUOTE + RA_RICH_RULE_W &&
                 rule > 0,
             "block quote inset with a left rule (x %d, rule %d px)", tx, rule);
    /* Tables: a table that fits sits side by side (columns sized by their
     * words), one band per table row; a five-column table too wide for
     * 208 px stays stacked and has a figure row of the whole table. */
    {
        lv_obj_t *wd = fg_show_sentence(st, app, s_dusk), *wl = fg_show_sentence(st, app, s_td);
        lv_obj_t *wa = fg_show_sentence(st, app, s_dawn), *wo = fg_show_sentence(st, app, s_out);
        st_check(st, s_dusk >= 0 && s_td >= 0 && s_dawn >= 0 && s_out >= 0 && wd && wl && wa && wo, "2x2 table rows bound");
        if(wd && wl && wa && wo) {
            lv_obj_update_layout(wl);
            st_check(st, ra_ui_row_top(ui, s_dusk) == ra_ui_row_top(ui, s_td) && ra_ui_row_top(ui, s_dawn) == ra_ui_row_top(ui, s_out),
                     "cells of one table row share a top (%d/%d, %d/%d)", (int)ra_ui_row_top(ui, s_dusk),
                     (int)ra_ui_row_top(ui, s_td), (int)ra_ui_row_top(ui, s_dawn), (int)ra_ui_row_top(ui, s_out));
            int xd = lv_obj_get_x(wd), xl = lv_obj_get_x(wl), wdw = lv_obj_get_width(wd), wlw = lv_obj_get_width(wl);
            st_check(st, xd == RA_UI_TEXT_COL_X && xl == xd + wdw && wdw + wlw == RA_UI_TEXT_COL_W && wdw < wlw,
                     "columns side by side, sized by content (x %d+%d, %d+%d)", xd, wdw, xl, wlw);
            st_check(st, lv_obj_get_x(wa) == xd && lv_obj_get_x(wo) == xl, "columns aligned across rows");
            st_check(st, ra_ui_row_top(ui, s_dawn) >= ra_ui_row_top(ui, s_td) + ra_ui_row_height(ui, s_td),
                     "next table row below the tallest cell of the first");
            st_check(st, lv_obj_get_style_border_side(wl, LV_PART_MAIN) == LV_BORDER_SIDE_LEFT, "cells keep the column rule");
            /* Real pointer: a press on each cell presses that cell. */
            lv_area_t ad, al;
            lv_obj_get_coords(wd, &ad);
            lv_obj_get_coords(wl, &al);
            ptr_step(app, (al.x1 + al.x2) / 2, (al.y1 + al.y2) / 2, 1, 0);
            for(int t = 0; t < RA_W_PRESS_DELAY_MS + 30; t += 30) ptr_step(app, (al.x1 + al.x2) / 2, (al.y1 + al.y2) / 2, 1, 30);
            st_check(st, ra_ui_pressed_sentence(ui) == s_td, "press on the right cell presses it (%d, want %d)",
                     ra_ui_pressed_sentence(ui), s_td);
            ptr_step(app, (al.x1 + al.x2) / 2, (al.y1 + al.y2) / 2, 0, 30);
            advance_ms(st, app, 50);
            ptr_step(app, (ad.x1 + ad.x2) / 2, (al.y1 + al.y2) / 2, 1, 0);
            for(int t = 0; t < RA_W_PRESS_DELAY_MS + 30; t += 30) ptr_step(app, (ad.x1 + ad.x2) / 2, (al.y1 + al.y2) / 2, 1, 30);
            st_check(st, ra_ui_pressed_sentence(ui) == s_dusk, "press beside 'Dusk' (same band, left column) presses it (%d, want %d)",
                     ra_ui_pressed_sentence(ui), s_dusk);
            ptr_step(app, (ad.x1 + ad.x2) / 2, (al.y1 + al.y2) / 2, 0, 30);
            advance_ms(st, app, 50);
            st_check(st, ra_ui_column_hit_xy(ui, al.x1 + 4, (al.y1 + al.y2) / 2) == s_td &&
                     ra_ui_column_hit_xy(ui, ad.x1 + 4, (al.y1 + al.y2) / 2) == s_dusk, "hit test picks the cell by x");
        }
        ra_ui_scroll_to_sentence(ui, s_dusk);
        advance_ms(st, app, 50);
        st_shot(st, app, "92_rich_table_light");
        lv_obj_t *ws = fg_show_sentence(st, app, s_season), *wn = fg_show_sentence(st, app, s_nw);
        st_check(st, ws && wn && lv_obj_get_width(ws) == RA_UI_TEXT_COL_W && lv_obj_get_x(ws) == RA_UI_TEXT_COL_X &&
                 ra_ui_row_top(ui, s_nw) > ra_ui_row_top(ui, s_season),
                 "too-wide table stays stacked (full width, one cell under the other)");
        st_check(st, wn && ra_ui_sentence_inset(ui, s_nw, &tx, &rule) && tx > RA_UI_SENT_PAD_H + RA_RICH_INDENT_QUOTE,
                 "stacked cell inset by its column");
        st_check(st, s_season > 0 && ra_ui_figure_slot(ui, s_season - 1) >= 0, "a figure row of the whole table before it");
        /* Scrolled to first: the column ends with the pill's field, so the
         * heading need not share a view with the stacked table. */
        ra_ui_scroll_to_sentence(ui, s_log);
        advance_ms(st, app, 50);
        const lv_font_t *lf = NULL;
        st_check(st, s_log >= 0 && ra_ui_sentence_widget(ui, s_log) != NULL && ra_ui_sentence_look(ui, s_log, NULL, NULL, &lf) &&
                 (lf == ra_font_head || lf == ra_rich_font(ra_font_head)),
                 "<h2> from the host packer drawn as a heading");
        st_shot(st, app, "92_rich_wide_table_light");
    }
    w = fg_show_sentence(st, app, s_h);
    st_check(st, w && ra_ui_sentence_shown(ui, s_h, rt, (int)sizeof rt) > 0 && rich_first_cp(rt) == ra_rich_encode('T', RA_RICH_BOLD),
             "bold-only paragraph is a bold heading");
    /* Every line's drawn text fits its measured box (ra_ui_layout_overflow_px
     * checks the lines in view). */
    int fits = 1;
    for(int s = 0; s < lc->ch.sentence_count; s++) {
        if(fg_show_sentence(st, app, s) == NULL) continue;
        int o = ra_ui_layout_overflow_px(ui);
        if(o > 0) { fits = 0; st_out(st, "rich: sentence %d overflows %d px", s, o); }
    }
    st_check(st, fits, "every row's drawn text fits its measured height");
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "no overflow (%d)", ra_ui_layout_overflow_px(ui));
    fg_show_sentence(st, app, s_q);
    ra_ui_scroll_to_sentence(ui, s_li);     /* the list's first line at the top: its bullet is on screen */
    advance_ms(st, app, 50);
    st_shot(st, app, "90_rich_blocks_light");
    {
        /* The bullet is ink in the hang, left of the text (not in the text). */
        lv_obj_t *wl = ra_ui_sentence_widget(ui, s_li);
        int ink = 0;
        lv_area_t lr[4];
        int nlr = wl ? ra_ui_sentence_runs(ui, s_li, lr, 4) : 0;
        if(wl && nlr > 0 && st->o->evidence_dir) {
            char bmp[1400];
            snprintf(bmp, sizeof bmp, "%s/90_rich_blocks_light.bmp", st->o->evidence_dir);
            /* paragraph flow: the text starts at the first run of its first line */
            lv_area_t c = lr[0];
            int lh = c.y2 - c.y1 + 1;
            uint32_t paper = ep_pixel(bmp, c.x1 - hang - 1, c.y1 + lh / 2);
            for(int y = c.y1; y < c.y1 + lh && y < RA_UI_H; y++)
                for(int x = c.x1 - hang; x < c.x1 - RA_RICH_HANG_GAP; x++)
                    if(y >= 0 && x >= 0 && !ep_near(ep_pixel(bmp, x, y), paper, 40)) ink++;
        }
        st_check(st, ink >= 4, "list bullet drawn in the hang (%d ink px)", ink);
    }

    /* 3. Footnote: a real pointer tap on the marker opens the sheet. */
    lv_obj_t *fw = fg_show_sentence(st, app, s_fn);
    advance_ms(st, app, 50);
    lv_point_t mp = { 0, 0 };
    int note = 0;
    int have = fw && ra_ui_note_marker_point(ui, s_fn, 0, &mp, &note);
    st_check(st, have && note == 1, "footnote marker on screen (%d,%d) for note %d", (int)mp.x, (int)mp.y, note);
    int32_t ms0 = ra_ui_state(ui)->media_ms;
    int32_t y0 = ra_ui_scroll_y(ui);
    uint32_t opens0 = ra_ui_note_opens(ui);
    if(have) ptr_tap(app, mp.x, mp.y);
    advance_ms(st, app, 100);
    st_check(st, ra_ui_note_open(ui) == 1 && ra_ui_note_opens(ui) == opens0 + 1, "tap on the marker opens note 1");
    st_check(st, ra_ui_state(ui)->media_ms == ms0 && ra_ui_scroll_y(ui) == y0, "no seek and no scroll (stays on the page)");
    const char *nl = NULL, *nt = NULL;
    st_check(st, ra_rich_note(&lc->rich, 1, &nl, &nt) && strstr(nt, "twelve boats") != NULL, "note text from notes.xhtml");
    st_shot(st, app, "91_rich_note_light");
    advance_ms(st, app, 2000);
    st_check(st, ra_ui_note_open(ui) == 1, "the sheet stays (no timer closes it)");
    ra_theme_set(RA_THEME_DARK);
    ra_ui_apply_theme(ui);
    advance_ms(st, app, 50);
    {
        lv_obj_t *nsh = ra_ui_note_sheet(ui);
        lv_area_t na;
        if(nsh) lv_obj_get_coords(nsh, &na);
        st_check(st, nsh && (mp.y < na.y1 || mp.y > na.y2), "the sheet leaves the marker's line visible (marker y %d, sheet %d..%d)",
                 (int)mp.y, nsh ? (int)na.y1 : -1, nsh ? (int)na.y2 : -1);
        st_check(st, ra_depth_set() == 1, "dark: the sheet draws the dark depth assets");
    }
    st_shot(st, app, "91_rich_note_dark");
    ptr_tap(app, 120, 120);
    advance_ms(st, app, 50);
    st_check(st, ra_ui_note_open(ui) == 0, "a tap on the dimmed page closes the sheet");
    st_check(st, ra_ui_state(ui)->media_ms == ms0, "closing tap does not seek");
    fg_show_sentence(st, app, s_em);
    st_shot(st, app, "90_rich_reader_dark");
    fg_show_sentence(st, app, s_q);
    ra_ui_scroll_to_sentence(ui, s_li);
    advance_ms(st, app, 50);
    st_shot(st, app, "90_rich_blocks_dark");
    ra_ui_scroll_to_sentence(ui, s_dusk);
    advance_ms(st, app, 50);
    st_shot(st, app, "92_rich_table_dark");
    ra_ui_scroll_to_sentence(ui, s_log);
    advance_ms(st, app, 50);
    st_shot(st, app, "92_rich_wide_table_dark");
    ra_theme_set(RA_THEME_LIGHT);
    ra_ui_apply_theme(ui);
    advance_ms(st, app, 50);

    /* 4. Elsewhere on the same sentence a tap still seeks to it. */
    fw = fg_show_sentence(st, app, s_fn);
    if(fw) {
        /* Its first letter (paragraph flow: other sentences share the line). */
        lv_area_t r[8];
        if(ra_ui_sentence_runs(ui, s_fn, r, 8) > 0) ptr_tap(app, r[0].x1 + 2, (r[0].y1 + r[0].y2) / 2);
        advance_ms(st, app, 100);
    }
    st_check(st, ra_ui_note_open(ui) == 0 && ra_ui_state(ui)->active_sentence == s_fn,
             "a tap away from the marker seeks the sentence (active %d)", (int)ra_ui_state(ui)->active_sentence);

    /* 5. ch02: italic CSS class, numbered list. */
    app_switch_chapter(app, 1);
    advance_ms(st, app, 100);
    lc = app_loaded(app);
    int s_it = rich_find(lc, "The gulls"), s_n1 = rich_find(lc, "First the bell"), s_n2 = rich_find(lc, "Then the lamp");
    lv_obj_t *a1 = s_n1 >= 0 ? fg_show_sentence(st, app, s_n1) : NULL;
    {
        ra_rich_row_t r1, r2;
        ra_rich_row(&lc->rich, s_n1, &r1);
        ra_rich_row(&lc->rich, s_n2, &r2);
        st_check(st, a1 && ra_ui_sentence_shown(ui, s_n1, rt, (int)sizeof rt) > 0 && strncmp(rt, "First", 5) == 0 &&
                 strcmp(r1.marker, "1.") == 0, "numbered list '1.' in the hang");
        lv_obj_t *a2 = s_n2 >= 0 ? fg_show_sentence(st, app, s_n2) : NULL;
        st_check(st, a2 && strcmp(r2.marker, "2.") == 0 && r1.hang == r2.hang && r1.indent == r2.indent,
                 "numbered list '2.': same hang, text aligned");
    }
    lv_obj_t *ai = s_it >= 0 ? fg_show_sentence(st, app, s_it) : NULL;
    st_check(st, ai && ra_ui_sentence_shown(ui, s_it, rt, (int)sizeof rt) > 0 && rich_first_cp(rt) == ra_rich_encode('T', RA_RICH_ITALIC),
             "CSS italic class");
    st_check(st, ra_ui_note_open(ui) == 0, "chapter change leaves no sheet");
    st_step_end(st, id, fb, app, "styles, blocks, footnote sheet opens on marker tap, closes on tap");
    ptr_detach();
    app_destroy(app);
    ra_theme_set(RA_THEME_LIGHT);
}

static int sw_gap(lv_obj_t *a, lv_obj_t *b)
{
    lv_area_t A, B;
    lv_obj_get_coords(a, &A);
    lv_obj_get_coords(b, &B);
    int gx = LV_MAX(A.x1 - B.x2, B.x1 - A.x2) - 1;
    int gy = LV_MAX(A.y1 - B.y2, B.y1 - A.y2) - 1;
    return LV_MAX(gx, gy);
}

/* Every pair of visible tappables at least 8 px apart and at least 44 x 44
 * (there are no page-turn margins any more). */
static void sw_check_targets(st_t *st, lv_obj_t **t, const char **names, int n, int unused)
{
    (void)unused;
    for(int i = 0; i < n; i++) {
        if(t[i] == NULL) { st_check(st, 0, "target %s missing", names[i]); continue; }
        if(lv_obj_has_flag(t[i], LV_OBJ_FLAG_HIDDEN)) continue;    /* not a target (Settings closes by a swipe) */
        lv_obj_update_layout(t[i]);
        /* the hit box: the body and its extended click area (a 32 px
         * segment in a 36 px track reaches 44) */
        int pad = t[i]->spec_attr ? t[i]->spec_attr->ext_click_pad : 0;
        int w = lv_obj_get_width(t[i]) + 2 * pad, h = lv_obj_get_height(t[i]) + 2 * pad;
        st_check(st, w >= 44 && h >= 44, "%s must be >= 44x44 (is %dx%d)", names[i], w, h);
        for(int j = 0; j < i; j++) {
            if(t[j] == NULL) continue;
            /* the segments of one segmented control abut by design */
            if(ra_comp_is_segment(t[i]) && ra_comp_is_segment(t[j]) && lv_obj_get_parent(t[i]) == lv_obj_get_parent(t[j]))
                continue;
            int g = sw_gap(t[i], t[j]);
            st_check(st, g >= RA_UI_TARGET_GAP, "%s and %s must be >= %d px apart (gap %d)", names[i], names[j],
                     RA_UI_TARGET_GAP, g);
        }
    }
}

static int sw_file_has(const char *path, const char *needle)
{
    char buf[256];
    if(th_read_file(path, buf, sizeof(buf)) < 0) return 0;
    return strstr(buf, needle) != NULL;
}

static app_t *sw_open_book(st_t *st, app_t *app)
{
    lv_obj_t *row = app_library_row(app, 0);
    if(row != NULL) do_click(st, row, "library row 0");
    lv_timer_handler();
    return app;
}

static void step_swipes(st_t *st, const app_opts_t *base)
{
    const char *id = "21";
    int fb = st_step_begin(st, id, "swipes (LVGL gesture + press/release fallback), edge navigation, status strip, Settings panel");

    char libdir[1400], statedir[1400], booksdir[1500], b1[1500], cmd[3200];
    snprintf(libdir, sizeof(libdir), "%s/swipe-lib", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/swipe-lib/state", st->sandbox);
    snprintf(booksdir, sizeof(booksdir), "%s/books", libdir);
    snprintf(b1, sizeof(b1), "%s/the-lantern-keeper", booksdir);
    st_rm_rf_sandbox(libdir);
    mkdir(libdir, 0755);
    mkdir(statedir, 0755);
    mkdir(booksdir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", st->o->package_dir, b1);
    st_check(st, system(cmd) == 0, "could not stage the swipe library");

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = booksdir;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "swipe app failed: %s", err)) {
        st_out(st, "  %s FAIL | seek: none | (no app)", id);
        return;
    }
    ptr_attach();
    lv_timer_handler();
    sw_open_book(st, app);
    ra_ui_t *ui = ui_of(app);
    if(!st_check(st, ui != NULL, "reader must open from the Library")) {
        ptr_detach();
        app_destroy(app);
        return;
    }
    const ra_chapter_t *ch = ch_of(app);
    st_check(st, ch != NULL && ch->page_count >= 2, "fixture chapter needs >= 2 pages (has %d)", ch ? ch->page_count : 0);

    /* 0. Pure classifier: the edge rule. F12: no sideways pages. */
    st_check(st, ra_ui_swipe_classify(120, 200, -60, 4) == RA_UI_SWIPE_NONE, "classify: left in the text does nothing (no pages)");
    st_check(st, ra_ui_swipe_classify(120, 200, 60, -4) == RA_UI_SWIPE_NONE, "classify: right in the text does nothing (no pages)");
    st_check(st, ra_ui_swipe_classify(5, 200, 60, 0) == RA_UI_SWIPE_LIBRARY, "classify: right from the left edge = Library");
    st_check(st, ra_ui_swipe_classify(15, 200, 60, 0) == RA_UI_SWIPE_LIBRARY, "classify: left edge is 16 px");
    st_check(st, ra_ui_swipe_classify(16, 200, 60, 0) == RA_UI_SWIPE_NONE, "classify: x=16 is the text, not the edge");
    st_check(st, ra_ui_swipe_classify(5, 200, 59, 0) == RA_UI_SWIPE_NONE,
             "classify: an edge swipe shorter than 60 px does nothing");
    st_check(st, ra_ui_swipe_classify(120, 200, -60, 70) == RA_UI_SWIPE_NONE, "classify: the dominant axis wins (down)");
    st_check(st, ra_ui_swipe_classify(120, RA_UI_H - 5, 0, -60) == RA_UI_SWIPE_SHEET, "classify: up from the bottom edge = the drawer");
    st_check(st, ra_ui_swipe_classify(120, 5, 0, 60) == RA_UI_SWIPE_SETTINGS, "classify: down from the top edge = Settings");
    st_check(st, ra_ui_swipe_classify(120, 200, 0, -60) == RA_UI_SWIPE_NONE, "classify: vertical in the page does nothing");
    st_check(st, ra_ui_swipe_classify(120, 200, 0, 60) == RA_UI_SWIPE_NONE, "classify: down in the page does nothing");

    /* 1. Layout (Rev 4): pure text 0..240 x 12..412 over the state bar
     * (touch 412..432, ledge 424..432); no top bar. Every control is in the
     * drawer, hidden at rest. */
    {
        lv_obj_t *bar = ra_ui_state_bar(ui);
        lv_area_t ba;
        if(st_check(st, bar != NULL, "state bar exists")) {
            lv_obj_update_layout(bar);
            lv_obj_get_coords(bar, &ba);
            st_check(st, ba.x1 == 0 && ba.x2 == RA_UI_W - 1 && ba.y1 == RA_UI_STRIP_Y && ba.y2 == RA_UI_H - 1 &&
                         RA_UI_STRIP_Y == 412 && RA_UI_BAR_Y == 424,
                     "state bar touch is 0..240 x 412..432 (got %d..%d x %d..%d)", (int)ba.x1, (int)ba.x2 + 1,
                     (int)ba.y1, (int)ba.y2 + 1);
        }
        /* feedback 4: Follow and the strip id are the floating pill (the
         * paper under it, 412..432, still opens the drawer) */
        lv_obj_t *pill = ra_ui_button(ui, RA_UI_BTN_STRIP);
        lv_area_t pa = { 0 };
        if(pill) {
            lv_obj_update_layout(pill);
            lv_obj_get_coords(pill, &pa);
        }
        st_check(st, pill != NULL && ra_ui_button(ui, RA_UI_BTN_FOLLOW) == pill && pill != bar &&
                     pa.y1 == RA_UI_PILL_Y && lv_area_get_height(&pa) == RA_PILL_H && LV_ABS(pa.x1 + pa.x2 - (RA_UI_W - 1)) <= 1 &&
                     ra_comp_pill_kind(pill) >= 0,
                 "Follow and the strip id are the floating status pill (centred, %d..%d)", (int)pa.y1, (int)pa.y2 + 1);
        lv_obj_t *sheet = ra_ui_sheet(ui);
        st_check(st, sheet && lv_obj_has_flag(sheet, LV_OBJ_FLAG_HIDDEN) && !ra_ui_sheet_open(ui), "the drawer is closed at rest");
        lv_obj_t *ctl[] = { ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE), ra_ui_button(ui, RA_UI_BTN_BOOKMARK_LIST),
                            ra_ui_button(ui, RA_UI_BTN_SEARCH) };
        for(int i = 0; i < 3; i++)
            st_check(st, ctl[i] && lv_obj_get_parent(ctl[i]) == sheet, "control %d lives in the drawer (no top bar, no strip)", i);
        int nsent = 0;
        for(int s = 0; s < ch->sentence_count; s++) {
            lv_obj_t *sl = ra_ui_sentence_widget(ui, s);
            if(sl == NULL || lv_obj_has_flag(sl, LV_OBJ_FLAG_HIDDEN)) continue;
            nsent++;
            st_check(st, !lv_obj_has_flag(sl, LV_OBJ_FLAG_CLICKABLE), "sentence %d row is not its own target", s);
            lv_area_t sa;
            lv_obj_get_coords(sl, &sa);
            if(nsent == 1) {
                lv_obj_t *colw = ra_ui_text_area(ui);   /* the target extends beyond the paint clip */
                lv_area_t ca;
                lv_obj_get_coords(colw, &ca);
                st_check(st, ca.x1 == 0 && ca.x2 == RA_UI_W - 1 && ca.y1 == 12 && ca.y2 == 411 &&
                             lv_obj_has_flag(colw, LV_OBJ_FLAG_CLICKABLE),
                         "text column target is 0..240 x 12..412 (got %d..%d x %d..%d)", (int)ca.x1, (int)ca.x2 + 1,
                         (int)ca.y1, (int)ca.y2 + 1);
                st_check(st, sa.x1 == 16 && sa.x2 == 223 && RA_UI_SENT_PAD_H == 4,
                         "sentence tint 16..224, text 20..220 (got %d..%d)", (int)sa.x1, (int)sa.x2 + 1);
            }
        }
        st_check(st, nsent > 0, "page shows sentences");
        const char *want_ch = "Ch 1 \xC2\xB7 ";
        st_check(st, strstr(ra_ui_position_text(ui), want_ch) == ra_ui_position_text(ui) &&
                     strstr(ra_ui_position_text(ui), "%") != NULL,
                 "position text reads '%sP%%' (is '%s')", want_ch, ra_ui_position_text(ui));
        st_check(st, strstr(ra_ui_strip_text(ui), "Paused") != NULL && strstr(ra_ui_strip_text(ui), "left") != NULL,
                 "paused state reads 'Paused · m:ss left' (is '%s')", ra_ui_strip_text(ui));
    }

    /* 2. The drawer, with real pointer input: a tap on the state bar opens
     * it; Play/Pause, a tap on the dimmed page, a drag up from the bottom
     * edge, a drag down on it and 6 s idle. */
    ptr_tap(app, 120, 428);
    advance_ms(st, app, 400);
    st_check(st, ra_ui_sheet_open(ui) && !lv_obj_has_flag(ra_ui_sheet(ui), LV_OBJ_FLAG_HIDDEN),
             "a tap on the state bar opens the drawer");
    st_check(st, app_state(app)->playing == 0, "the state bar never plays or pauses by itself");
    {
        lv_obj_t *rows[] = { ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE), ra_ui_button(ui, RA_UI_BTN_BOOKMARK_LIST),
                             ra_ui_button(ui, RA_UI_BTN_SEARCH), ra_ui_button(ui, RA_UI_BTN_LIBRARY),
                             ra_ui_button(ui, RA_UI_BTN_SETTINGS) };
        const char *nm[] = { "Contents", "Bookmarks", "Search", "Library", "Settings" };
        for(int i = 0; i < 5; i++) {
            if(!st_check(st, rows[i] != NULL && obj_shown(rows[i]), "the drawer has a %s row (feedback 6)", nm[i])) continue;
            lv_obj_update_layout(rows[i]);
            st_check(st, lv_obj_get_width(rows[i]) >= 44 && lv_obj_get_height(rows[i]) >= 44, "%s is >= 44x44", nm[i]);
            for(int j = 0; j < i; j++) st_check(st, sw_gap(rows[i], rows[j]) >= 0, "%s and %s never overlap", nm[i], nm[j]);
        }
        lv_area_t pa;
        lv_obj_get_coords(rows[2], &pa);
        st_check(st, pa.y1 == RA_UI_SHEET_ROW_Y + 2 * RA_UI_SHEET_ROW_H && pa.y2 == pa.y1 + RA_UI_SHEET_ROW_H - 1,
                 "Search row is the third 44 px row (got %d..%d)", (int)pa.y1, (int)pa.y2 + 1);
        if(rows[4]) {
            lv_obj_get_coords(rows[4], &pa);
            st_check(st, pa.y2 < RA_UI_H, "the Settings row ends on screen (%d)", (int)pa.y2 + 1);
        }
        st_check(st, ra_ui_button(ui, RA_UI_BTN_PLAY_PAUSE) == NULL, "no Play row in the drawer (the key does that)");
    }
    st_shot(st, app, "40_drawer_open");
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "the play/pause key with the drawer open");
    advance_ms(st, app, 200);
    st_check(st, app_state(app)->playing == 1 && ra_ui_sheet_open(ui), "the play/pause key plays with the drawer open");
    st_check(st, ra_ui_strip_a_icon(ui) == RA_ICON_PAUSE, "playing: the state bar shows pause");
    st_check(st, strstr(ra_ui_strip_text(ui), "Playing") != NULL, "playing state reads 'Playing' (is '%s')", ra_ui_strip_text(ui));
    ptr_tap(app, 120, 60);
    advance_ms(st, app, 400);
    st_check(st, !ra_ui_sheet_open(ui) && app_state(app)->playing == 1, "a tap on the dimmed page closes the drawer, no seek");
    ptr_drag_hold(app, 120, 428, 120, 180, 12, 16, 0);
    advance_ms(st, app, 400);
    st_check(st, ra_ui_sheet_open(ui), "a drag up from the bottom edge opens the drawer");
    ptr_drag_hold(app, 120, 200, 120, 420, 12, 16, 0);
    advance_ms(st, app, 400);
    st_check(st, !ra_ui_sheet_open(ui), "a drag down on the drawer closes it");
    ptr_tap(app, 120, 428);
    advance_ms(st, app, 400);
    st_check(st, ra_ui_sheet_open(ui), "the drawer opens again");
    advance_ms(st, app, RA_UI_SHEET_IDLE_MS + 500);
    st_check(st, !ra_ui_sheet_open(ui) && app_state(app)->playing == 1, "6 s without a touch closes the drawer");
    /* Feedback 6: the drawer's Settings row opens Settings (played), and its
     * Back returns to the page. */
    ptr_tap(app, 120, 428);
    advance_ms(st, app, 400);
    if(st_check(st, ra_ui_sheet_open(ui), "the drawer opens for its Settings row")) {
        lv_area_t ga;
        lv_obj_get_coords(ra_ui_button(ui, RA_UI_BTN_SETTINGS), &ga);
        ptr_tap(app, 120, (ga.y1 + ga.y2) / 2);
        advance_ms(st, app, 600);
        st_check(st, ra_ui_settings_open(ui) && !ra_ui_sheet_open(ui) && app_state(app)->playing == 1,
                 "the drawer's Settings row opens Settings and closes the drawer, play state kept");
        do_cmd(st, ui, RA_UI_BTN_SETTINGS_DONE, "Settings Back");
        advance_ms(st, app, 600);
        st_check(st, !ra_ui_settings_open(ui), "Settings Back returns to the page");
    }

    /* 3. F12: sideways swipes on the text do nothing while narration plays
     * (no pages, both recognisers), never seek and never leave the reader;
     * an up drag scrolls the column and pauses follow. */
    /* Paragraph flow: the fixture chapter nearly fits the 400 px view and
     * only its last sentence can leave it, so narrate that one for the
     * scroll-away cue below. */
    if(ra_ui_scroll_max(ui) < RA_UI_TEXT_COL_H / 2 && ch_of(app) != NULL) {
        ra_ui_on_tap_sentence(ui, ch_of(app)->sentence_count - 1);
        ui_settle(st, app);
    }
    int32_t seeks0 = mock_backend_seek_count(app_backend(app));
    int32_t y0s = ra_ui_scroll_y(ui);
    ra_ui_swipe_stats_t ss0, ss;
    ra_ui_swipe_stats(ui, &ss0);
    SWIPE_FAST(app, 180, 150, 60, 154);
    SWIPE_SLOW(app, 60, 150, 120, 152);
    SWIPE_FAST(app, 30, 200, 150, 200);
    ui_settle(st, app);
    ra_ui_swipe_stats(ui, &ss);
    st_check(st, ra_ui_scroll_y(ui) == y0s && ss.by_gesture + ss.by_delta == ss0.by_gesture + ss0.by_delta &&
                 app_state(app)->follow == 1,
             "F12: sideways swipes on the text do nothing (scroll %d -> %d, swipes %u -> %u)", (int)y0s,
             (int)ra_ui_scroll_y(ui), (unsigned)(ss0.by_gesture + ss0.by_delta), (unsigned)(ss.by_gesture + ss.by_delta));
    st_check(st, app_library_in_library(app) == 0, "a swipe from x=30 must not leave the reader");
    /* Rev 4: the 400 px view holds most of the fixture chapter, so start
     * from the top for a drag with room to move. */
    if(ra_ui_scroll_y(ui) > 0) {
        ptr_drag_hold(app, 120, 60, 120, 380, 12, 16, 120);
        ui_settle(st, app);
        y0s = ra_ui_scroll_y(ui);
    }
    ptr_drag_hold(app, 120, 330, 120, 90, 12, 16, 120);
    ui_settle(st, app);
    st_check(st, (ra_ui_scroll_y(ui) >= y0s + 200 || ra_ui_scroll_y(ui) == ra_ui_scroll_max(ui)) && ra_ui_scroll_y(ui) > y0s,
             "F12: an up drag scrolls the column with the finger (%d -> %d of %d)", (int)y0s, (int)ra_ui_scroll_y(ui),
             (int)ra_ui_scroll_max(ui));
    ui_settle(st, app);
    /* Rev 4: with the spoken sentence still in the 400 px view the drag
     * rejoins it (it never left); browse away explicitly for the cue. */
    if(!ra_ui_strip_follow(ui)) ra_ui_browse(ui, ra_ui_scroll_y(ui) > 0 ? -1 : 1);
    ui_settle(st, app);
    st_check(st, ra_ui_strip_follow(ui), "scrolling away turns the state bar into the way back");
    st_check(st, ra_ui_strip_state(ui) == RA_UI_STRIP_BROWSING && strstr(ra_ui_strip_text(ui), "Now reading") != NULL &&
             ra_ui_strip_icon(ui) == RA_ICON_NOW_READING && ra_ui_strip_a_icon(ui) == RA_ICON_PAUSE,
             "browsing: B reads 'Now reading', A still shows pause (is '%s')", ra_ui_strip_text(ui));
    st_shot(st, app, "41_scroll_follow_strip");
    ra_ui_follow(ui);
    ui_settle(st, app);
    st_check(st, mock_backend_seek_count(app_backend(app)) == seeks0, "swipes and drags must never seek (seeks %d -> %d)",
             (int)seeks0, (int)mock_backend_seek_count(app_backend(app)));
    st_check(st, app_state(app)->playing == 1 && mock_backend_playing(app_backend(app)), "narration keeps playing through swipes and drags");
    st_check(st, lv_anim_count_running() == 0, "no LVGL animation runs after swipes while audio plays (%d)", (int)lv_anim_count_running());

    /* 3b. Slow drags (>= 30 px, over RA_UI_SWIPE_MAX_MS, too slow for LVGL's gesture):
     * not a swipe, and never a tap on what they started on either. */
    {
        int pgd = ra_ui_built_page(ui);
        int pl0 = app_state(app)->playing;
        int32_t sk0 = mock_backend_seek_count(app_backend(app));
        lv_obj_t *s0 = NULL;
        for(int s = 0; s < ch->sentence_count && s0 == NULL; s++) s0 = ra_ui_sentence_widget(ui, s);
        int sx = 120, sy = 150;
        if(s0) { lv_area_t a; lv_obj_get_coords(s0, &a); sx = (a.x1 + a.x2) / 2; sy = (a.y1 + a.y2) / 2; }
        ptr_swipe(app, sx, sy, sx - 60, sy + 2, 40, 32);           /* 1.3 s on a sentence */
        st_check(st, mock_backend_seek_count(app_backend(app)) == sk0,
                 "a slow drag starting on a sentence must not seek (seeks %d -> %d)", (int)sk0,
                 (int)mock_backend_seek_count(app_backend(app)));
        st_check(st, ra_ui_built_page(ui) == pgd, "a slow sideways drag over RA_UI_SWIPE_MAX_MS scrolls nothing");
        ptr_swipe(app, 60, RA_UI_STRIP_Y + 10, 140, RA_UI_STRIP_Y + 10, 40, 32);   /* on the state bar */
        advance_ms(st, app, 100);
        st_check(st, app_state(app)->playing == pl0 && !ra_ui_sheet_open(ui),
                 "a slow drag along the state bar toggles nothing and opens nothing");
        ptr_swipe(app, 150, 22, 150, 90, 40, 32);                  /* on the Ch button */
        st_check(st, !ra_ui_drawer_open(ui) && !ra_ui_settings_open(ui), "a slow drag from the Ch button opens nothing");
        ptr_swipe(app, RA_UI_W - 22, 22, RA_UI_W - 90, 30, 40, 32); /* on the gear */
        st_check(st, !ra_ui_settings_open(ui) && !ra_ui_drawer_open(ui), "a slow drag from the gear opens nothing");
        ptr_swipe(app, 22, 22, 22, 100, 40, 32);                   /* on Library */
        st_check(st, app_library_in_library(app) == 0, "a slow drag from Library stays in the reader");
        /* A tap with a little jitter is still a tap. */
        ra_ui_follow(ui);                          /* browsing, a tap would glide back */
        ui_settle(st, app);
        ptr_step(app, 20, RA_UI_STRIP_Y + 6, 1, 0);
        ptr_step(app, 26, RA_UI_STRIP_Y + 9, 1, 30);
        ptr_step(app, 28, RA_UI_STRIP_Y + 10, 0, 30);
        lv_timer_handler();
        advance_ms(st, app, 400);
        st_check(st, ra_ui_sheet_open(ui), "a state bar tap with 8 px of jitter still opens the drawer");
        ptr_tap(app, 120, 60);
        advance_ms(st, app, 400);
        st_check(st, app_state(app)->playing == pl0 && !ra_ui_sheet_open(ui), "drawer closed, play state unchanged");
    }

    /* 4. No page-turn margins. The paper beside the text belongs to the
     * sentence at that height, so a tap at x 6 or x 234 seeks to that
     * sentence like a tap on its words (real pointer input). */
    {
        ui_settle(st, app);
        int xs[2] = { 6, RA_UI_W - 6 };
        int done = 0;
        for(int s = 0; s < ch->sentence_count && done < 2; s++) {
            lv_obj_t *sl = ra_ui_sentence_widget(ui, s);
            if(sl == NULL || lv_obj_has_flag(sl, LV_OBJ_FLAG_HIDDEN) || ch->sentence_cue[s] < 0 ||
               s == app_state(app)->active_sentence || ra_ui_figure_slot(ui, s) >= 0)
                continue;
            lv_area_t a;
            lv_obj_get_coords(sl, &a);
            int cy = (a.y1 + a.y2) / 2;
            if(ra_ui_column_hit(ui, cy) != s) continue;
            int32_t sk = mock_backend_seek_count(app_backend(app));
            ptr_tap(app, xs[done], cy);
            advance_ms(st, app, 200);
            ui_settle(st, app);
            st_check(st, ra_ui_row_in_view(ui, s), "a tap at x %d keeps its sentence %d in view", xs[done], s);
            st_check(st, mock_backend_seek_count(app_backend(app)) == sk + 1 && app_state(app)->active_sentence == s,
                     "a tap at x %d, y %d seeks to sentence %d beside it (active %d)", xs[done], cy, s,
                     (int)app_state(app)->active_sentence);
            done++;
        }
        st_check(st, done == 2, "two narrated sentences tapped from the side margins (%d)", done);
        /* Let "Back to where I was" (offered by the seek) time out. */
        advance_ms(st, app, RA_UI_BACK_TO_MS + 200);
        seeks0 = mock_backend_seek_count(app_backend(app));
    }

    /* 4b. F12: scrolled away and back so the spoken sentence is in full view
     * again: follow is on again, the strip shows state and time; its tap
     * toggles. */
    {
        ui_settle(st, app);
        ra_ui_follow(ui);
        ui_settle(st, app);
        int32_t yb = ra_ui_scroll_y(ui);
        /* Away by 120 px (down the column when there is room, else up),
         * then the same drag back. */
        int up = yb + 140 <= ra_ui_scroll_max(ui);
        int ya = up ? 300 : 140, yz = up ? 180 : 260;
        ptr_drag_hold(app, 120, ya, 120, yz, 12, 16, 120);
        ui_settle(st, app);
        st_check(st, app_state(app)->follow == 0 && ra_ui_strip_follow(ui), "dragged away: follow paused (scroll %d -> %d)", (int)yb,
                 (int)ra_ui_scroll_y(ui));
        ptr_drag_hold(app, 120, yz, 120, ya, 12, 16, 120);
        ui_settle(st, app);
        int sp = app_state(app)->active_sentence;
        /* sp < 0: between two cues (no spoken sentence to show). */
        if(st_check(st, ra_ui_scroll_y(ui) == yb && app_state(app)->follow == 1 && (sp < 0 || ra_ui_row_in_view(ui, sp)),
                    "dragged back over the spoken sentence: follows again (scroll %d -> %d, follow %d)", (int)yb,
                    (int)ra_ui_scroll_y(ui), app_state(app)->follow)) {
            const char *tx = ra_ui_strip_text(ui);
            st_check(st, !ra_ui_strip_follow(ui) && strstr(tx, "Playing") != NULL && strstr(tx, "left") != NULL,
                     "back over the narration: strip reads 'Playing · m:ss left' (is '%s')", tx);
            st_shot(st, app, "41b_strip_on_narrated_page");
            /* B is the status there, not a button: a tap on it right
             * after the drags can no longer pause by surprise. */
            ptr_tap(app, 120, RA_UI_H - 20);
            advance_ms(st, app, 100);
            st_check(st, app_state(app)->follow == 1 && app_state(app)->playing == 1,
                     "a tap on strip B over the narration does nothing (narration keeps playing)");
            do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "the play/pause key");
            advance_ms(st, app, 100);
            st_check(st, app_state(app)->playing == 0, "the play/pause key pauses there");
            do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "the play/pause key again");
            advance_ms(st, app, 100);
            st_check(st, app_state(app)->playing == 1, "the play/pause key plays again");
        }
    }

    /* 5. Follow through strip B (its whole slot is the target): a flick
     * flies the column away, the tap glides back. */
    ra_ui_follow(ui);
    ui_settle(st, app);
    int32_t yf0 = ra_ui_scroll_y(ui);
    if(yf0 * 2 > ra_ui_scroll_max(ui)) SWIPE_FAST(app, 120, 150, 120, 330);   /* at the end: flick back */
    else SWIPE_FAST(app, 120, 330, 120, 150);
    ui_settle(st, app);
    if(!ra_ui_strip_follow(ui)) ra_ui_browse(ui, ra_ui_scroll_y(ui) > 0 ? -1 : 1);   /* Rev 4: see above */
    ui_settle(st, app);
    if(st_check(st, ra_ui_strip_follow(ui), "a flick scrolls away from the narration (%d -> %d of %d, follow %d)", (int)yf0,
                (int)ra_ui_scroll_y(ui), (int)ra_ui_scroll_max(ui), app_state(app)->follow)) {
        ptr_tap(app, RA_UI_W - 4, RA_UI_H - 4);
        advance_ms(st, app, 100);
        st_check(st, app_state(app)->follow == 1 && !ra_ui_strip_follow(ui) && !ra_ui_sheet_open(ui),
                 "a state bar tap while browsing glides back to the narration (no drawer)");
        ui_settle(st, app);
        int sg = app_state(app)->active_sentence;
        st_check(st, sg < 0 || ra_ui_row_in_view(ui, sg), "the glide back shows the spoken sentence (%d)", sg);
    }

    /* 6. Edge: swipe up from the bottom edge opens the drawer (both paths);
     * nothing under the finger is clicked. Contents is its first row. */
    int playing0 = app_state(app)->playing;
    SWIPE_FAST(app, 120, RA_UI_H - 4, 120, 300);
    advance_ms(st, app, 220);   /* F11: the slide settles (<= 200 ms) */
    st_check(st, ra_ui_sheet_open(ui), "fast swipe up from the bottom edge opens the drawer");
    st_check(st, app_state(app)->playing == playing0, "nothing toggles at the start of a swipe");
    st_shot(st, app, "42_swipe_up_drawer");
    ptr_tap(app, 120, RA_UI_SHEET_ROW_Y + 22);                        /* the Contents row */
    advance_ms(st, app, 400);
    st_check(st, ra_ui_drawer_open(ui) && !ra_ui_sheet_open(ui), "the drawer's Contents row opens Contents");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), "Contents Back");
    advance_ms(st, app, 400);
    SWIPE_SLOW(app, 120, RA_UI_H - 6, 122, RA_UI_H - 70);
    advance_ms(st, app, 400);
    st_check(st, ra_ui_sheet_open(ui), "slow swipe up from the bottom edge opens the drawer (fallback)");
    ptr_tap(app, 120, 40);
    advance_ms(st, app, 400);
    st_check(st, !ra_ui_sheet_open(ui), "a tap on the dimmed page closes it");
    /* Up from the middle of the text: it scrolls, it opens nothing. */
    SWIPE_FAST(app, 120, 300, 120, 150);
    st_check(st, !ra_ui_drawer_open(ui) && !ra_ui_settings_open(ui), "a vertical swipe in the text opens nothing");
    ui_settle(st, app);
    ra_ui_follow(ui);
    ui_settle(st, app);

    /* 7. Edge: swipe down from the top edge opens Settings (both paths);
     * the Ch button under the finger is not clicked. */
    SWIPE_FAST(app, 130, 4, 130, 140);
    st_check(st, ra_ui_settings_open(ui), "fast swipe down from the top edge opens Settings");
    st_check(st, !ra_ui_drawer_open(ui), "the Ch button under the finger must not open Contents");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE), "Settings Back");
    SWIPE_SLOW(app, 60, 6, 61, 70);
    st_check(st, ra_ui_settings_open(ui), "slow swipe down from the top edge opens Settings (fallback)");
    st_check(st, app_library_in_library(app) == 0, "the Library button under the finger must not fire");
    st_check(st, app_state(app)->playing == 1 && mock_backend_seek_count(app_backend(app)) == seeks0,
             "Contents/Settings swipes keep narration playing, no seek");
    /* F11: the slide settles within 200 ms; the panel itself never animates. */
    advance_ms(st, app, 220);
    st_check(st, lv_anim_count_running() == 0 && !ra_trans_active(), "Settings opens with no animation once the slide settled");
    st_shot(st, app, "43_settings_light");

    /* 8. Settings: every choice persists in settings.cfg; speed reaches the
     * (mock) audio clock; the sleep timer pauses; theme restyles at once. */
    {
        lv_obj_t *t[11];
        const char *nm[11] = { "Light", "Dark", "1/2x", "1x", "2x", "Off", "15", "30", "60", "Fig on", "Fig off" };
        for(int i = 0; i < 11; i++) t[i] = ra_ui_button(ui, RA_UI_BTN_SET_LIGHT + i);
        sw_check_targets(st, t, nm, 11, 11);
        lv_obj_t *back[2] = { ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE), t[0] };
        const char *bn[2] = { "Settings Back", "Light" };
        sw_check_targets(st, back, bn, 2, 2);
        /* All 13 segments, Theme and Font sharing the first line (F8). */
        lv_obj_t *all[13];
        const char *an[13] = { "Light", "Dark", "1/2x", "1x", "2x", "Off", "15", "30", "60", "Fig on", "Fig off",
                               "Font Vibes", "Font Inter" };
        for(int i = 0; i < 13; i++) all[i] = ra_ui_button(ui, RA_UI_BTN_SET_LIGHT + i);
        sw_check_targets(st, all, an, 13, 13);
        for(int i = 0; i < 13; i++) {
            lv_area_t a;
            if(all[i] == NULL) continue;
            lv_obj_get_coords(all[i], &a);
            /* the rows scroll under the header: on screen within the scroll */
            st_check(st, a.x1 >= 0 && a.x2 < RA_UI_W && a.y2 < RA_UI_H + ra_setpanel_scroll_y(ra_ui_settings_panel(ui)) +
                         ra_setpanel_scroll_max(ra_ui_settings_panel(ui)), "%s must lie on screen", an[i]);
        }
    }
    const char *cfg = app_settings_path(app);
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_SPEED_2X), "speed 2x");
    st_check(st, sw_file_has(cfg, "speed=2\n"), "speed 2x must persist (speed=2)");
    st_check(st, mock_backend_speed(app_backend(app)) == 2000, "speed 2x must reach the audio clock");
    int32_t p0 = mock_backend_position(app_backend(app));
    advance_ms(st, app, 1000);
    int32_t adv = mock_backend_position(app_backend(app)) - p0;
    st_check(st, adv >= 1900 && adv <= 2100, "at 2x one second plays ~2 s (%d ms)", (int)adv);
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_SPEED_HALF), "speed 1/2x");
    st_check(st, sw_file_has(cfg, "speed=0.5\n") && mock_backend_speed(app_backend(app)) == 500, "speed 1/2x persists and applies");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_SPEED_1X), "speed 1x");
    st_check(st, !sw_file_has(cfg, "speed=") && mock_backend_speed(app_backend(app)) == 1000, "speed 1x is the default (no line)");

    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_SLEEP_15), "sleep 15");
    st_check(st, sw_file_has(cfg, "sleep=15\n") && ra_ui_settings(ui)->sleep_min == 15, "sleep 15 persists");
    advance_ms(st, app, 300);
    int32_t left = ra_ui_sleep_left_ms(ui);
    st_check(st, left > 14 * 60000 && left <= 15 * 60000, "sleep timer counts down from 15 min while playing (%d ms)", (int)left);
    ra_ui_set_sleep_test_ms(ui, 600);    /* stand-in for 15 minutes */
    advance_ms(st, app, 1000);
    st_check(st, app_state(app)->playing == 0 && !mock_backend_playing(app_backend(app)), "the sleep timer pauses narration");
    st_check(st, strstr(ra_ui_notice_text(ui), "Paused") != NULL && strstr(ra_ui_notice_text(ui), "Sleep timer") != NULL &&
                 strstr(ra_ui_strip_text(ui), "Paused") != NULL,
             "sleep timer pause: strip B reads 'Sleep timer · Paused' (is '%s')", ra_ui_strip_text(ui));
    ra_ui_set_sleep_test_ms(ui, 0);
    ra_ui_set_settings_open(ui, 0);
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "the play/pause key after the sleep timer");
    advance_ms(st, app, 100);
    st_check(st, app_state(app)->playing == 1, "the play/pause key after the sleep timer plays again");
    st_check(st, strstr(ra_ui_strip_text(ui), "Playing") != NULL, "after the sleep-timer resume the strip reads Playing (is '%s')",
             ra_ui_strip_text(ui));
    ra_ui_set_settings_open(ui, 1);
    ra_ui_set_sleep_test_ms(ui, 0);
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_SLEEP_OFF), "sleep off");
    st_check(st, !sw_file_has(cfg, "sleep="), "sleep off removes the line");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_FIG_OFF), "figures off");
    st_check(st, sw_file_has(cfg, "figures=off\n") && app_figures_on(app) == 0, "figures off persists and reaches the host");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_FIG_ON), "figures on");
    st_check(st, !sw_file_has(cfg, "figures=") && app_figures_on(app) == 1, "figures on is the default");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_DARK), "Dark");
    st_check(st, ra_theme_get() == RA_THEME_DARK && sw_file_has(cfg, "theme=dark\n"), "Dark applies and persists");
    st_check(st, th_bg_is(lv_obj_get_parent(lv_obj_get_parent(ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE))),
                          ra_theme_palette(RA_THEME_DARK)->paper),
             "Settings panel restyled dark at once");
    ra_ui_set_settings_open(ui, 0);
    st_check(st, th_bg_is(ra_ui_root(ui), ra_theme_palette(RA_THEME_DARK)->paper),
             "reader restyled dark when the panel closes (deferred under the opaque panel)");
    ra_ui_set_settings_open(ui, 1);
    st_shot(st, app, "44_settings_dark");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE), "Settings Back");
    st_shot(st, app, "45_reader_dark_after_settings");
    ra_ui_set_settings_open(ui, 1);
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_LIGHT), "Light");
    st_check(st, ra_theme_get() == RA_THEME_LIGHT && sw_file_has(cfg, "theme=light\n"), "Light applies and persists");
    ra_ui_set_settings_open(ui, 0);

    /* 9. Idle: a paused reader does no LVGL work per poll after all this. */
    if(app_state(app)->playing) ra_ui_on_play_pause(ui);
    advance_ms(st, app, 6500);          /* the 2 s "Sleep timer" notice, then the pill's 3 s */
    ra_ui_reset_counters(ui);
    advance_ms(st, app, 1000);
    st_check(st, ra_ui_lv_set_count(ui) == 0, "S1: paused idle polls do 0 LVGL sets after swipes (%u)", (unsigned)ra_ui_lv_set_count(ui));

    /* 10. Edge: swipe right from the left edge returns to the Library
     * (fast), then again through the fallback after reopening. */
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 200);
    st_check(st, app_state(app)->playing == 1, "narration plays before the Library swipe");
    SWIPE_FAST(app, 4, 200, 140, 204);
    st_check(st, app_library_in_library(app) == 1, "fast swipe right from the left edge returns to the Library");
    /* Spec: narration keeps playing in the Library ("Now reading"). */
    {
        ra_ui_t *ui_before = ui;
        int32_t lp0 = mock_backend_position(app_backend(app));
        int32_t lseeks = mock_backend_seek_count(app_backend(app));
        advance_ms(st, app, 1000);
        int32_t lp1 = mock_backend_position(app_backend(app));
        st_check(st, ui_of(app) == ui_before && mock_backend_playing(app_backend(app)) && lp1 - lp0 >= 900,
                 "narration keeps playing in the Library after the edge swipe (%d -> %d ms)", (int)lp0, (int)lp1);
        lv_obj_t *lroot = ra_library_root(app_library(app));
        st_check(st, lroot != NULL && ra_library_now_row(app_library(app)) != NULL &&
                     ft_find_label(lroot, "Playing") != NULL,
                 "the Library shows the Now reading row ('Ch N · Playing')");
        if(ra_trans_active()) advance_ms(st, app, 220);   /* F11: the slide settles */
        st_shot(st, app, "46_swipe_edge_library");
        sw_open_book(st, app);
        ui = ui_of(app);
        st_check(st, ui == ui_before && app_library_in_library(app) == 0,
                 "'Now reading' returns to the same reader, nothing reloads");
        st_check(st, app_state(app)->playing == 1 && mock_backend_playing(app_backend(app)) &&
                 mock_backend_seek_count(app_backend(app)) == lseeks,
                 "narration still playing after returning from the Library, no seek");
        st_check(st, ui != NULL && !lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN), "reader visible again");
        st_check(st, ui != NULL && !ra_ui_strip_follow(ui) && strstr(ra_ui_strip_text(ui), "Playing") != NULL,
                 "strip reads Playing on return (is '%s')", ui ? ra_ui_strip_text(ui) : "");
        st_shot(st, app, "47_back_from_library_playing");
    }
    if(ui != NULL) {
        SWIPE_SLOW(app, 8, 220, 76, 222);
        st_check(st, app_library_in_library(app) == 1, "slow swipe right from the left edge returns to the Library (fallback)");
    }

    /* 11. Edge swipes at real finger speeds: LVGL fires its gesture on the
     * read that crosses 50 px, so the Library decision must use that read's
     * point (and wait for the release when the travel is still short), never
     * the previous one. Every speed and travel >= 60 px opens the Library. */
    {
        static const int steps[] = { 12, 13, 15, 17, 20, 30 };
        static const int travel[] = { 70, 140 };
        int misfires = 0, runs = 0;
        for(unsigned a = 0; a < sizeof(steps) / sizeof(steps[0]); a++) {
            for(unsigned b = 0; b < sizeof(travel) / sizeof(travel[0]); b++) {
                sw_open_book(st, app);
                ui = ui_of(app);
                if(ui == NULL || app_library_in_library(app)) continue;
                int n = (travel[b] + steps[a] - 1) / steps[a];
                ptr_swipe(app, 4, 220, 4 + travel[b], 220, n, 16);
                advance_ms(st, app, 40);
                runs++;
                if(!app_library_in_library(app)) {
                    misfires++;
                    st_check(st, 0, "edge swipe 4 -> %d at %d px per read must open the Library", 4 + travel[b], steps[a]);
                }
            }
        }
        st_check(st, runs > 0 && misfires == 0, "edge swipes at 12..30 px per read: %d of %d opened the Library", runs - misfires, runs);
        st_out(st, "    edge swipes at 12..30 px per read: %d of %d opened the Library", runs - misfires, runs);

        /* The same for closing Contents: 100 px right from the edge at 15 px
         * per read. */
        sw_open_book(st, app);
        ui = ui_of(app);
        if(ui != NULL) {
            ra_ui_set_drawer_open(ui, 1);
            lv_timer_handler();
            ptr_swipe(app, 4, 240, 104, 240, 7, 16);
            advance_ms(st, app, 40);
            st_check(st, !ra_ui_drawer_open(ui), "a 100 px right swipe from the edge at 15 px per read closes Contents");
            ra_ui_set_drawer_open(ui, 0);

            /* F12: a horizontal swipe on the top bar does nothing. */
            for(int k = 0; k < 6; k++) ra_ui_browse(ui, -1);
            advance_ms(st, app, 40);
            int32_t p0 = ra_ui_scroll_y(ui);
            SWIPE_FAST(app, 200, 30, 80, 30);
            advance_ms(st, app, 40);
            SWIPE_SLOW(app, 80, 30, 200, 30);
            advance_ms(st, app, 40);
            st_check(st, ra_ui_scroll_y(ui) == p0 && !ra_ui_drawer_open(ui) && !ra_ui_settings_open(ui),
                     "sideways swipes on the top bar do nothing (scroll %d -> %d)", (int)p0, (int)ra_ui_scroll_y(ui));

            /* Browsing while narration crosses a gap between cues: the
             * strip keeps "Now reading" (no flicker to Playing and back). */
            const ra_chapter_t *bch = ch_of(app);
            ra_ui_follow(ui);
            if(app_state(app)->playing == 0) ra_ui_on_play_pause(ui);
            app_simulate_wake(app, bch ? (int32_t)bch->start_ms : 0);
            advance_ms(st, app, 200);
            ra_ui_browse(ui, +1);
            advance_ms(st, app, 40);
            int flicker = 0, gaps = 0, last_sp = -1;
            for(int k = 0; k < 400 && bch != NULL; k++) {
                advance_ms(st, app, 50);
                int act = app_state(app)->active_sentence;
                if(act >= 0) last_sp = act;
                if(last_sp >= 0 && ra_ui_row_in_view(ui, last_sp)) break;   /* narration reached the view */
                if(act < 0) gaps++;
                if(last_sp >= 0 && ra_ui_strip_state(ui) != RA_UI_STRIP_BROWSING) flicker++;
            }
            st_check(st, flicker == 0, "browsing cue holds through %d gap samples (%d samples left browsing)", gaps, flicker);
            st_out(st, "    browsing cue: %d gap samples, %d left browsing", gaps, flicker);

            /* A sentence tap that seeks offers "Back to where I was". */
            ra_ui_follow(ui);
            advance_ms(st, app, 100);
            int s0 = app_state(app)->active_sentence;
            int32_t ms0 = mock_backend_position(app_backend(app));
            int target = -1;
            for(int s = 0; bch && s < bch->sentence_count; s++)
                if(s != s0 && ra_ui_sentence_widget(ui, s) && !lv_obj_has_flag(ra_ui_sentence_widget(ui, s), LV_OBJ_FLAG_HIDDEN) &&
                   ra_ui_figure_slot(ui, s) < 0) { target = s; break; }
            if(target >= 0 && s0 >= 0) {
                ra_ui_on_tap_sentence(ui, target);
                advance_ms(st, app, 100);
                st_check(st, ra_ui_strip_state(ui) == RA_UI_STRIP_BACK_TO,
                         "a sentence tap that seeks shows Back to where I was (strip %d)", ra_ui_strip_state(ui));
                st_check(st, ra_ui_toast(ui) != NULL, "Back to where I was shows as the pill");
                ptr_tap(app, 120, RA_UI_TOAST_Y + 16);   /* the pill is its target */
                advance_ms(st, app, 100);
                int32_t ms1 = mock_backend_position(app_backend(app));
                st_check(st, ms1 >= ms0 - 300 && ms1 <= ms0 + 1500, "Back to where I was returns near %d ms (at %d)", (int)ms0, (int)ms1);
            }
        }
    }

    st_step_end(st, id, fb, NULL, "seek: none from swipes | gesture + delta paths for next/prev, Contents, Settings, Library; strip corners toggle; targets >= 44 px, gaps >= 8 px; settings persisted; speed 2x/0.5x reach the clock; sleep timer pauses");
    ptr_detach();
    app_destroy(app);
}

/* ======================================================================== *
 *  Shared helpers: invalidated areas, evidence pixels                       *
 * ======================================================================== */

/* Invalidated areas while counting. */
static struct {
    int on;
    int areas, left_areas, left_max_w, left_max_h, full;
    int bar;   /* areas inside the current-mark bar strip (x 12..15) */
    long left_px;
} s_inv;

static void ep_invalidate_cb(lv_event_t *e)
{
    if(!s_inv.on) return;
    const lv_area_t *a = lv_event_get_param(e);
    if(a == NULL) return;
    /* LVGL's get_max_row() sends a 1 px wide probe from (0, 0) to the
     * rounder while it splits a large redraw: not an invalidation. */
    if(a->x1 == 0 && a->x2 == 0 && a->y1 == 0) return;
    s_inv.areas++;
    if(getenv("RA_INV_DEBUG")) fprintf(stderr, "[inv] %d,%d..%d,%d\n", (int)a->x1, (int)a->y1, (int)a->x2, (int)a->y2);
    int w = lv_area_get_width(a), h = lv_area_get_height(a);
    if(w >= RA_UI_W && h >= RA_UI_H) s_inv.full++;
    if(a->x1 >= RA_UI_MARK_BAR_X && a->x2 < RA_UI_MARK_BAR_X + RA_UI_MARK_BAR_W) s_inv.bar++;
    /* Left of the text: the mark bar and the side margin (x < 16). */
    if(a->x2 >= RA_UI_TEXT_COL_X) return;
    s_inv.left_areas++;
    s_inv.left_px += (long)w * h;
    if(w > s_inv.left_max_w) s_inv.left_max_w = w;
    if(h > s_inv.left_max_h) s_inv.left_max_h = h;
}

/* One pixel of an evidence BMP (32-bit top-down, see app_screenshot). */
static uint32_t ep_pixel(const char *bmp, int x, int y)
{
    FILE *f = fopen(bmp, "rb");
    if(f == NULL) return 0xFFFFFFFFu;
    unsigned char p[4] = { 0, 0, 0, 0 };
    fseek(f, 54L + ((long)y * RA_UI_W + x) * 4L, SEEK_SET);
    size_t n = fread(p, 1, 4, f);
    fclose(f);
    if(n != 4) return 0xFFFFFFFFu;
    return ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

static int ep_near(uint32_t a, uint32_t b, int tol)
{
    for(int k = 0; k < 3; k++) {
        int x = (int)((a >> (8 * k)) & 0xFF), y = (int)((b >> (8 * k)) & 0xFF);
        if(x - y > tol || y - x > tol) return 0;
    }
    return 1;
}


/* ========================================================================
 * Step 22 (rc3.1 device feedback): figures are found from Contents, the
 * in-text figure row is an obvious 44 px control, pages turn by swipe only
 * (no tap margins) and the F7 key echo and its setting are gone. Real LVGL
 * pointer input throughout; goldens in light and dark.
 * ======================================================================== */

static lv_obj_t *cf_label_prefix(lv_obj_t *o, const char *prefix)
{
    if(o == NULL || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if(lv_obj_check_type(o, &lv_label_class) && strncmp(lv_label_get_text(o), prefix, strlen(prefix)) == 0) return o;
    for(uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
        lv_obj_t *r = cf_label_prefix(lv_obj_get_child(o, (int32_t)i), prefix);
        if(r) return r;
    }
    return NULL;
}

static void cf_tap_obj(app_t *app, lv_obj_t *o, int x_or_neg)
{
    lv_area_t a;
    lv_obj_update_layout(o);
    lv_obj_get_coords(o, &a);
    ptr_tap(app, x_or_neg >= 0 ? x_or_neg : (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
}

static void step_contents_figures(st_t *st, const app_opts_t *base)
{
    const char *id = "22";
    int fb = st_step_begin(st, id, "rc3.1 feedback: Contents Figures section, 44 px figure row, swipe-only pages, no key echo (real pointer, light + dark)");
    char root[1400], books[1500], statedir[1500], cmd[3400], spath[1500];
    char err[512];

    /* 1. A book with no figures: no Figures section; Settings has no key
     * echo row; the physical keys still act (no on-screen echo). */
    {
        snprintf(spath, sizeof(spath), "%s/contents-nofig.state", st->sandbox);
        remove(spath);
        app_opts_t ao = *base;
        ao.state_path = spath;
        ao.fresh = 1;
        ao.start_playing = 0;
        ao.headless = st->o->use_window ? 0 : 1;
        err[0] = '\0';
        app_t *app = app_create(&ao, err, sizeof(err));
        if(st_check(st, app != NULL, "plain book app failed: %s", err)) {
            lv_timer_handler();
            ptr_attach();
            ra_ui_t *ui = ui_of(app);
            SWIPE_FAST(app, 120, RA_UI_H - 6, 120, RA_UI_H - 120);
            advance_ms(st, app, 400);
            ptr_tap(app, 120, RA_UI_SHEET_ROW_Y + 22);                /* the drawer's Contents row */
            advance_ms(st, app, 400);
            st_check(st, ra_ui_drawer_open(ui), "swipe up, then Contents, opens Contents (plain book)");
            st_check(st, ra_ui_figure_row_count(ui) == 0 && cf_label_prefix(ra_ui_root(ui), "Figures") == NULL,
                     "a book without figures shows no Figures section (%d rows)", ra_ui_figure_row_count(ui));
            SWIPE_FAST(app, 4, 200, 140, 204);                      /* Rev 3: back is the left edge */
            advance_ms(st, app, 260);
            st_check(st, !ra_ui_drawer_open(ui), "a left-edge swipe closes Contents");
            /* F12: at the chapter's end the column stops with its last item
             * at the bottom: the rows there belong to it (or do nothing),
             * and a tap there never scrolls. */
            {
                const ra_chapter_t *zc = ch_of(app);
                ra_ui_scroll_to(ui, ra_ui_scroll_max(ui));
                advance_ms(st, app, 40);
                int32_t y0 = ra_ui_scroll_y(ui);
                int zy = RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H - 8;
                int zone = ra_ui_column_hit(ui, zy);
                ptr_tap(app, RA_UI_W - 6, zy);
                advance_ms(st, app, 60);
                st_check(st, zc && (zone == zc->sentence_count - 1 || zone == -2) && y0 == ra_ui_scroll_max(ui),
                         "at the column's end the bottom rows are the last item's (y %d, hit %d of %d)", zy, zone,
                         zc ? zc->sentence_count : 0);
                ra_ui_follow(ui);
                ui_settle(st, app);
            }
            ra_ui_set_settings_open(ui, 1);
            advance_ms(st, app, 40);
            int echo_rows = 0;
            for(int k = 0; k < RA_SETPANEL_SEGS; k++) {
                const char *t = th_button_text(ra_setpanel_segment(ra_ui_settings_panel(ui), k));
                if(strcmp(t, "Animated") == 0 || strcmp(t, "Still") == 0) echo_rows++;
            }
            st_check(st, echo_rows == 0 && cf_label_prefix(ra_ui_root(ui), "Play key") == NULL && RA_SETPANEL_SEGS == 24,
                     "Settings has no key-press-at-screen-edge row (%d segments, %d echo)", RA_SETPANEL_SEGS, echo_rows);
            ra_ui_set_settings_open(ui, 0);
            advance_ms(st, app, 40);
            int pl0 = app_state(app)->playing;
            int act = app_key_press(app, APP_KEY_TOGGLE, 0);
            advance_ms(st, app, 100);
            st_check(st, app_state(app)->playing != pl0 && act == (pl0 ? APP_KEY_ACT_PAUSE : APP_KEY_ACT_PLAY),
                     "the physical Play/Pause key still toggles narration (action %d)", act);
            if(app_state(app)->playing) app_key_press(app, APP_KEY_TOGGLE, 0);
            advance_ms(st, app, 40);
            ptr_detach();
            app_destroy(app);
        }
    }

    /* 2. The illustrated book (two figures, one per chapter). */
    if(st->o->figures_package_dir == NULL || access(st->o->figures_package_dir, F_OK) != 0) {
        st_check(st, 0, "figures fixture missing for the Contents Figures section");
        st_step_end(st, id, fb, NULL, "no figures fixture");
        return;
    }
    snprintf(root, sizeof(root), "%s/contents-figs", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -RL '%s' '%s/'", st->o->figures_package_dir, books);
    st_check(st, system(cmd) == 0, "could not stage the figures package under %s", books);
    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_LIGHT;
    ao.headless = st->o->use_window ? 0 : 1;
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "illustrated app failed: %s", err)) {
        st_step_end(st, id, fb, NULL, "no app");
        return;
    }
    lv_timer_handler();
    ptr_attach();
    do_click(st, app_library_row(app, 0), "open illustrated book");
    lv_timer_handler();
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    int opened = 0;
    if(ui != NULL && ch != NULL) {
        /* One bookmark, so the order chapters / Figures / Bookmarks shows. */
        for(int s = 0; s < ch->sentence_count && ra_ui_bookmark_count(ui) == 0; s++)
            if(ra_ui_figure_slot(ui, s) < 0) ra_ui_on_hold_sentence(ui, s);
        ra_ui_clear_notice(ui);
        advance_ms(st, app, 40);
    }
    for(int theme = 0; ui != NULL && theme < RA_THEME_COUNT; theme++) {
        const char *tn = ra_theme_name(theme);
        const ra_palette_t *P = ra_theme_palette(theme);
        ra_ui_choose_setting(ui, RA_UI_SET_THEME, theme);
        advance_ms(st, app, 40);
        char nm[96];

        /* Contents through the drawer's row (a real tap on the row). */
        ra_ui_set_sheet_open(ui, 1);
        advance_ms(st, app, 40);
        cf_tap_obj(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE), -1);
        advance_ms(st, app, 400);
        st_check(st, ra_ui_drawer_open(ui), "%s: the Contents button opens Contents", tn);
        st_check(st, ra_ui_figure_row_count(ui) == 2, "%s: Contents lists both figures of the book (%d rows)", tn,
                 ra_ui_figure_row_count(ui));
        lv_obj_t *r0 = ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0), *r1 = ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0 + 1);
        lv_obj_t *hdr = cf_label_prefix(ra_ui_root(ui), "Figures");
        lv_obj_t *bmh = cf_label_prefix(ra_ui_root(ui), "Bookmarks");
        lv_obj_t *lastch = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + ra_ui_chapter_button_count(ui) - 1);
        if(st_check(st, r0 && r1 && hdr && bmh && lastch, "%s: Figures header, rows, last chapter and Bookmarks found", tn)) {
            lv_obj_t *list = lv_obj_get_parent(r0);
            lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
            lv_obj_update_layout(list);
            int yc = lv_obj_get_y(lastch), yh = lv_obj_get_y(lv_obj_get_parent(hdr)), y0 = lv_obj_get_y(r0),
                y1 = lv_obj_get_y(r1), yb = lv_obj_get_y(lv_obj_get_parent(bmh));
            st_check(st, yc < yh && yh < y0 && y0 < y1 && y1 < yb,
                     "%s: order is chapters (%d) < Figures (%d) < figure rows (%d, %d) < Bookmarks (%d)", tn, yc, yh, y0, y1, yb);
            const char *t0 = lv_label_get_text(lv_obj_get_child(r0, 0)), *t1 = lv_label_get_text(lv_obj_get_child(r1, 0));
            const char *c0 = lv_label_get_text(lv_obj_get_child(r0, 1));
            st_check(st, strcmp(t0, "Figure 1 \xC2\xB7 Ch 1") == 0 && strcmp(t1, "Figure 2 \xC2\xB7 Ch 2") == 0,
                     "%s: rows read number and chapter ('%s', '%s')", tn, t0, t1);
            st_check(st, strncmp(c0, "The lighthouse on the", 21) == 0, "%s: row 1 shows its caption ('%s')", tn, c0);
            st_check(st, lv_obj_get_height(r0) >= 44 && lv_obj_get_width(r0) == RA_UI_W, "%s: figure rows are full-width >= 44 px (%dx%d)",
                     tn, (int)lv_obj_get_width(r0), (int)lv_obj_get_height(r0));
            st_check(st, th_text_is(lv_obj_get_child(r0, 0), P->ink), "%s: row title in ink", tn);
            /* Show the section, then shoot it. */
            lv_obj_scroll_to_y(list, yh - 60 > 0 ? yh - 60 : 0, LV_ANIM_OFF);
            advance_ms(st, app, 40);
            snprintf(nm, sizeof(nm), "81_contents_figures_%s", tn);
            st_shot(st, app, nm);
            /* Tap figure 2 (a real tap): the viewer opens on it. */
            lv_obj_scroll_to_view(r1, LV_ANIM_OFF);
            advance_ms(st, app, 40);
            cf_tap_obj(app, r1, -1);
            fg_wait_loaded(st, app, 2000);
            advance_ms(st, app, 40);
            ra_figure_t *fig = app_figure(app);
            const lv_image_dsc_t *d = fig ? ra_figure_dsc(fig) : NULL;
            st_check(st, fig != NULL && strcmp(ra_figure_title_text(fig), "Figure 2") == 0 && d && d->header.w == 240 &&
                         d->header.h == 120,
                     "%s: tapping 'Figure 2' in Contents opens the viewer on figure 2 (title '%s')", tn,
                     fig ? ra_figure_title_text(fig) : "-");
            if(fig) opened++;
            if(fig && theme == 0) st_shot(st, app, "83_contents_figure_viewer_light");
            if(fig) fg_swipe_back(app);
            advance_ms(st, app, 60);
            st_check(st, app_figure(app) == NULL && ra_ui_drawer_open(ui) &&
                         !lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN),
                     "%s: viewer Back returns to Contents", tn);
        }
        SWIPE_FAST(app, 4, 200, 140, 204);                          /* Rev 3: back is the left edge */
        advance_ms(st, app, 260);
        st_check(st, !ra_ui_drawer_open(ui), "%s: a left-edge swipe returns to the reader", tn);

        /* The in-text figure row: 44 px, icon + "Figure 1" + chevron; a real
         * tap anywhere across the screen width at its height opens it. */
        int slot = -1;
        int ms = fg_find_marker(app, &slot);
        lv_obj_t *mw = fg_show_sentence(st, app, ms);
        if(st_check(st, mw != NULL, "%s: figure row on a page", tn)) {
            lv_area_t a;
            lv_obj_update_layout(mw);
            lv_obj_get_coords(mw, &a);
            st_check(st, lv_area_get_height(&a) == RA_UI_FIG_ROW_H && a.x1 == RA_UI_TEXT_COL_X &&
                         lv_area_get_width(&a) == RA_UI_TEXT_COL_W && strcmp(lv_label_get_text(mw), "Figure 1") == 0,
                     "%s: figure row %dx%d at x %d reads '%s' (want 208x44 at 16, 'Figure 1')", tn, (int)lv_area_get_width(&a),
                     (int)lv_area_get_height(&a), (int)a.x1, lv_label_get_text(mw));
            st_check(st, th_bg_is(mw, P->surface) && th_text_is(mw, P->accent) &&
                         lv_color_eq(lv_obj_get_style_border_color(mw, LV_PART_MAIN), lv_color_hex(P->line)),
                     "%s: figure row is surface with a line rule and accent words", tn);
            int cy = (a.y1 + a.y2) / 2;
            int h1 = ra_ui_column_hit(ui, a.y1), h2 = ra_ui_column_hit(ui, a.y2);
            st_check(st, h1 == ms && h2 == ms, "%s: the whole 44 px row height (%d..%d) maps to the figure %d (got %d, %d)", tn,
                     (int)a.y1, (int)a.y2, ms, h1, h2);
            snprintf(nm, sizeof(nm), "82_reader_figure_row_%s", tn);
            st_shot(st, app, nm);
            static const int xs[3] = { 4, 120, RA_UI_W - 4 };
            for(int k = 0; k < 3; k++) {
                int pg = ra_ui_built_page(ui);
                ptr_tap(app, xs[k], cy);
                fg_wait_loaded(st, app, 2000);
                advance_ms(st, app, 40);
                ra_figure_t *fig = app_figure(app);
                st_check(st, fig != NULL && strcmp(ra_figure_title_text(fig), "Figure 1") == 0,
                         "%s: a real tap at x %d on the figure row opens Figure 1", tn, xs[k]);
                if(fig) fg_swipe_back(app);
                advance_ms(st, app, 60);
                st_check(st, app_figure(app) == NULL && ra_ui_built_page(ui) == pg,
                         "%s: Back returns to the same page (x %d)", tn, xs[k]);
            }
        }
    }
    if(ui != NULL) {
        ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_LIGHT);
        advance_ms(st, app, 40);
    }
    ptr_detach();
    app_destroy(app);
    st_step_end(st, id, fb, NULL, "figures section rows 2, %d opened from Contents, figure row 44 px, swipe-only pages", opened);
}

/* ======================================================================== *
 *  Phase M: F8 Vibes Mono (default family, Inter fallback, Font setting)    *
 * ======================================================================== */

/* A screen title: Inter SemiBold 20 in both families (one header system). */
static int f8_is_title(lv_obj_t *obj)
{
    if(!lv_obj_check_type(obj, &lv_label_class)) return 0;
    static const char *const titles[] = { "Library", "Contents", "Settings", "No books yet" };
    const char *t = lv_label_get_text(obj);
    for(unsigned i = 0; t && i < sizeof(titles) / sizeof(titles[0]); i++)
        if(strcmp(t, titles[i]) == 0) return 1;
    return 0;
}

/* Objects in the subtree whose local text_font is one of fonts[0..n),
 * screen titles aside. */
static int f8_count_fonts(lv_obj_t *obj, const lv_font_t *const *fonts, int n)
{
    if(obj == NULL) return 0;
    int hits = 0;
    lv_style_value_t v;
    if(!f8_is_title(obj) && lv_obj_get_local_style_prop(obj, LV_STYLE_TEXT_FONT, &v, 0) == LV_STYLE_RES_FOUND)
        for(int i = 0; i < n; i++) if(v.ptr == fonts[i]) hits++;
    uint32_t c = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < c; i++) hits += f8_count_fonts(lv_obj_get_child(obj, (int32_t)i), fonts, n);
    return hits;
}

static void step_vibes(st_t *st, const app_opts_t *base)
{
    const char *id = "23";
    int fb = st_step_begin(st, id, "F8 Vibes Mono (default family, Inter fallback glyphs, Font setting persisted, live switch repaginates; Library/reader/Contents/Settings light and dark)");
    /* Only the book text and the screen titles follow the family (polish
     * spec 4): chrome is Inter 14/16 in both, so the checks look at the
     * title font (the sentence font is checked on its own). */
    static const lv_font_t *const vibes[1] = { &ra_font_vibes20b };
    static const lv_font_t *const inter[1] = { &ra_font_head20 };

    /* 1. Fonts: monospaced, own glyphs first, Inter for the rest. */
    lv_font_glyph_dsc_t g;
    st_check(st, ra_font_family_get() == RA_FONT_VIBES && ra_font_body == &ra_font_vibes14 &&
                 ra_font_ui == &ra_font_ui14 && ra_font_head == &ra_font_vibes20b,
             "Vibes Mono is the default family (book text and titles; chrome stays Inter 14)");
    st_check(st, lv_font_get_glyph_width(&ra_font_vibes14, 'i', 0) == lv_font_get_glyph_width(&ra_font_vibes14, 'M', 0) &&
                 lv_font_get_glyph_width(&ra_font_vibes14, 0x2014, 0) == lv_font_get_glyph_width(&ra_font_vibes14, 'M', 0),
             "Vibes Mono 14 is monospaced (i, M, em dash all %d px)", (int)lv_font_get_glyph_width(&ra_font_vibes14, 'M', 0));
    st_check(st, ra_font_vibes14.line_height >= 14 && ra_font_vibes14.line_height <= 20, "Vibes 14 line height sane (%d)",
             (int)ra_font_vibes14.line_height);
    st_check(st, lv_font_get_glyph_dsc(&ra_font_vibes14, &g, 0x2014, 0) && g.resolved_font == &ra_font_vibes14,
             "Vibes 14 draws the em dash itself");
    st_check(st, lv_font_get_glyph_dsc(&ra_font_vibes14, &g, 0x2010, 0) && g.resolved_font == &ra_font_ui14,
             "U+2010 (not in Vibes) falls back to Inter 14");
    st_check(st, lv_font_get_glyph_dsc(&ra_font_vibes_ui14, &g, 0xF04B, 0) && g.resolved_font == &ra_font_ui14 &&
                 lv_font_get_glyph_dsc(&ra_font_vibes_ui14, &g, 0xF04C, 0) && g.resolved_font == &ra_font_ui14 &&
                 lv_font_get_glyph_dsc(&ra_font_vibes_ui14, &g, 0xF053, 0) && g.resolved_font == &ra_font_ui14,
             "LV_SYMBOL play/pause/left come from Inter 14 through the fallback");
    st_check(st, lv_font_get_glyph_dsc(&ra_font_vibes20b, &g, 0x2032, 0) && g.resolved_font == &ra_font_head20,
             "Vibes Bold 20 falls back to Inter SemiBold 20 (prime)");

    /* 2. settings.cfg: font=inter is written only for the non-default choice. */
    {
        ra_settings_t s;
        char buf[192];
        ra_settings_parse("theme=dark\nfont=inter\n", 22, &s);
        st_check(st, s.font == RA_FONT_INTER && s.theme == RA_THEME_DARK, "font=inter parses");
        ra_settings_write(&s, buf, (int)sizeof(buf));
        st_check(st, strstr(buf, "font=inter\n") != NULL, "font=inter is written back (%s)", buf);
        ra_settings_defaults(&s);
        ra_settings_write(&s, buf, (int)sizeof(buf));
        st_check(st, strstr(buf, "font=") == NULL && s.font == RA_FONT_VIBES, "the default (Vibes) writes no font line");
        ra_settings_parse("font=comic\n", 11, &s);
        st_check(st, s.font == RA_FONT_VIBES, "an unknown font value keeps the default");
    }

    char booksdir[1500], statedir[1400], settings[1600], err[512];
    snprintf(booksdir, sizeof(booksdir), "%s/library/books", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/f8-state", st->sandbox);
    snprintf(settings, sizeof(settings), "%s/settings.cfg", statedir);
    st_rm_rf_sandbox(statedir);
    mkdir(statedir, 0755);
    ra_theme_set(RA_THEME_LIGHT);
    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = booksdir;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_FILE;
    ao.headless = st->o->use_window ? 0 : 1;
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "F8 library app failed: %s", err)) return;
    lv_timer_handler();
    ra_library_t *lib = (ra_library_t *)app_library(app);
    lv_obj_t *lh = ft_find_label_font(lv_screen_active(), "Library", &ra_font_head20);
    st_check(st, lh != NULL, "Library header set in Inter SemiBold 20 (titles keep one face)");
    if(lh != NULL) {
        lv_point_t tsz;
        lv_text_get_size(&tsz, "Library", &ra_font_head20, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        st_check(st, tsz.x <= lv_obj_get_width(lh), "\"Library\" fits its label on one line (%d <= %d px)", (int)tsz.x,
                 (int)lv_obj_get_width(lh));
    }
    st_check(st, lib != NULL && ra_library_overflow_px(lib) == 0, "Vibes Library must not overflow (%d)", lib ? ra_library_overflow_px(lib) : -1);
    st_check(st, f8_count_fonts(lv_screen_active(), inter, 1) == 0, "no Library widget keeps an Inter font");
    st_shot(st, app, "59_f8_library_light");

    /* 3. Reader, Contents, Settings in Vibes (light). */
    sw_open_book(st, app);
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    if(!st_check(st, ui != NULL && ch != NULL, "F8 book must open")) { app_destroy(app); return; }
    st_check(st, st_sentence_font(ui, 0) == &ra_font_vibes14, "reader sentences use Vibes Mono 14");
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "Vibes reader page must not overflow (%d)", ra_ui_layout_overflow_px(ui));
    st_check(st, f8_count_fonts(ra_ui_root(ui), inter, 1) == 0, "no reader widget keeps an Inter font");
    st_shot(st, app, "60_f8_reader_light");
    open_drawer(st, app);
    st_shot(st, app, "61_f8_contents_light");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), "Contents Back");
    ra_ui_set_settings_open(ui, 1);
    lv_timer_handler();
    lv_obj_t *fv = ra_ui_button(ui, RA_UI_BTN_SET_FONT_VIBES), *fi = ra_ui_button(ui, RA_UI_BTN_SET_FONT_INTER);
    st_check(st, fv != NULL && fi != NULL && lv_obj_has_state(fv, LV_STATE_CHECKED) && !lv_obj_has_state(fi, LV_STATE_CHECKED),
             "Font: Vibes is the selected segment");
    st_shot(st, app, "62_f8_settings_light");

    /* 4. Inter: one restyle, one pagination, same text on screen, persisted. */
    int pages_v = ch->page_count;
    int page_v = app_state(app)->page;
    int follow_v = app_state(app)->follow;
    int active_v = app_state(app)->active_sentence;
    do_click(st, fi, "Font Inter");
    lv_timer_handler();
    st_check(st, sw_file_has(settings, "font=inter\n"), "Font Inter persists (font=inter)");
    st_check(st, ra_font_family_get() == RA_FONT_INTER && ra_ui_settings(ui)->font == RA_FONT_INTER, "Inter is the family");
    st_check(st, f8_count_fonts(ra_ui_root(ui), vibes, 1) == 0, "no reader widget keeps a Vibes font after the switch (%d)",
             f8_count_fonts(ra_ui_root(ui), vibes, 1));
    int pages_i = ch->page_count;
    const ra_state_t *s = app_state(app);
    st_check(st, s->follow == follow_v, "the switch keeps follow (%d)", (int)s->follow);
    st_check(st, ra_ui_highlighted_sentence(ui) == s->active_sentence, "the highlight survives the switch (%d, active %d)",
             ra_ui_highlighted_sentence(ui), (int)s->active_sentence);
    if(follow_v && active_v >= 0)
        st_check(st, s->page == ra_chapter_page_for_sentence(ch, active_v), "the playhead sentence %d stays on screen (page %d)",
                 active_v, (int)s->page + 1);
    st_check(st, ra_ui_layout_overflow_px(ui) == 0, "Inter reader page must not overflow (%d)", ra_ui_layout_overflow_px(ui));
    st_out(st, "  pages: Vibes 14 %d (on page %d), Inter 16 %d (on page %d)", pages_v, page_v + 1, pages_i, (int)s->page + 1);
    st_shot(st, app, "63_f8_settings_inter_light");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE), "Settings Back");
    st_check(st, st_sentence_font(ui, 0) == &ra_font_body16, "reader sentences use Inter 16 after the switch");
    st_shot(st, app, "64_f8_reader_inter_light");
    advance_ms(st, app, 300);
    ra_ui_reset_counters(ui);
    advance_ms(st, app, 1000);
    st_check(st, ra_ui_lv_set_count(ui) == 0, "S1: idle polls after a font switch do 0 LVGL sets (sets=%u)",
             (unsigned)ra_ui_lv_set_count(ui));

    /* 5. Back to Vibes: the default leaves no line, the pages come back. */
    ra_ui_set_settings_open(ui, 1);
    do_click(st, fv, "Font Vibes");
    lv_timer_handler();
    st_check(st, !sw_file_has(settings, "font=") && ra_font_family_get() == RA_FONT_VIBES, "Font Vibes is the default (no line)");
    st_check(st, ch->page_count == pages_v, "Vibes pagination comes back (%d pages, was %d)", ch->page_count, pages_v);
    st_check(st, f8_count_fonts(ra_ui_root(ui), inter, 1) == 0, "no reader widget keeps an Inter font after switching back");

    /* 5b. While narrating: the playhead sentence stays shown and highlighted. */
    ra_ui_set_settings_open(ui, 0);
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "F8 play");
    advance_ms(st, app, 9000);
    app_poll_now(app);
    for(int k = 0; k < 2; k++) {
        ra_ui_set_settings_open(ui, 1);
        do_click(st, k == 0 ? fi : fv, k == 0 ? "Font Inter (playing)" : "Font Vibes (playing)");
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 300);
        app_poll_now(app);
        s = app_state(app);
        st_check(st, s->playing && s->active_sentence >= 0 && ra_ui_highlighted_sentence(ui) == s->active_sentence &&
                     s->page == ra_chapter_page_for_sentence(ch, s->active_sentence),
                 "playing switch %d: sentence %d highlighted on its page (hi %d, page %d)", k, (int)s->active_sentence,
                 ra_ui_highlighted_sentence(ui), (int)s->page + 1);
    }
    do_cmd(st, ui, RA_UI_BTN_PLAY_PAUSE, "F8 pause");
    advance_ms(st, app, 100);
    ra_ui_set_settings_open(ui, 1);
    lv_timer_handler();

    /* 6. Dark: Settings, reader, Contents, Library. */
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SET_DARK), "Dark");
    lv_timer_handler();
    st_shot(st, app, "65_f8_settings_dark");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE), "Settings Back");
    st_shot(st, app, "66_f8_reader_dark");
    open_drawer(st, app);
    st_shot(st, app, "67_f8_contents_dark");
    do_click(st, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), "Contents Back");
    do_cmd(st, ui, RA_UI_BTN_LIBRARY, "Library (the left-edge swipe's command)");
    lv_timer_handler();
    lib = (ra_library_t *)app_library(app);
    st_check(st, app_library_in_library(app) == 1, "the Library command returns to the Library");
    st_check(st, lib != NULL && ra_library_overflow_px(lib) == 0, "dark Vibes Library must not overflow");
    st_shot(st, app, "68_f8_library_dark");
    app_destroy(app);

    /* 7. Relaunch with font=inter: the Library starts in Inter. */
    st_write_text(settings, "font=inter\n");
    app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "F8 relaunch failed: %s", err)) return;
    lv_timer_handler();
    lib = (ra_library_t *)app_library(app);
    st_check(st, ra_font_family_get() == RA_FONT_INTER, "settings.cfg font=inter is read at launch");
    st_check(st, ft_find_label_font(lv_screen_active(), "Library", &ra_font_head20) != NULL, "Library header set in Inter SemiBold 20");
    st_check(st, f8_count_fonts(lv_screen_active(), vibes, 1) == 0, "no Library widget keeps a Vibes font");
    st_check(st, lib != NULL && ra_library_overflow_px(lib) == 0, "Inter Library must not overflow");
    st_shot(st, app, "69_f8_library_inter_relaunch");
    /* The Library follows a family change on its next refresh (host switch). */
    ra_font_family_set(RA_FONT_VIBES);
    ra_library_refresh(lib);
    lv_timer_handler();
    st_check(st, ft_find_label_font(lv_screen_active(), "Library", &ra_font_head20) != NULL &&
                 f8_count_fonts(lv_screen_active(), inter, 1) == 0, "Library restyles to Vibes on refresh (title stays Inter)");
    st_check(st, ra_library_apply_fonts(lib) == 0, "a second Library font apply is a no-op");

    st_step_end(st, id, fb, app, "F8: Vibes Mono 14/20b default with Inter fallback; Font setting persisted; switch %d -> %d pages and back; 0 idle sets",
                pages_v, pages_i);
    app_destroy(app);
    remove(settings);
    ra_font_family_set(RA_FONT_VIBES);
    ra_theme_set(RA_THEME_LIGHT);
}

/* ======================================================================== *
 *  Phase N: polish spec 16 (hit-scan, probes, targets, glyphs, fit, idle)    *
 * ======================================================================== */

static int pol_shown(lv_obj_t *o)
{
    for(; o != NULL; o = lv_obj_get_parent(o))
        if(lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return 0;
    return 1;
}

static int pol_is_in(lv_obj_t *o, lv_obj_t *root)
{
    for(; o != NULL; o = lv_obj_get_parent(o))
        if(o == root) return 1;
    return 0;
}

/* The panel: the ancestor of w that sits directly on the reader root. */
static lv_obj_t *pol_panel_of(lv_obj_t *w, lv_obj_t *root)
{
    while(w != NULL && lv_obj_get_parent(w) != root) w = lv_obj_get_parent(w);
    return w;
}

/* 16.1: every pointer search on a 2 px grid lands inside the panel. */
static void pol_hit_scan(st_t *st, lv_obj_t *panel, const char *what)
{
    if(!st_check(st, panel != NULL, "%s: panel missing for the hit-scan", what)) return;
    lv_obj_update_layout(lv_screen_active());
    int outside = 0, fx = -1, fy = -1;
    for(int y = 0; y < RA_UI_H; y += 2) {
        for(int x = 0; x < RA_UI_W; x += 2) {
            lv_point_t p = { x, y };
            lv_obj_t *hit = lv_indev_search_obj(lv_screen_active(), &p);
            if(hit != NULL && !pol_is_in(hit, panel)) {
                if(outside++ == 0) { fx = x; fy = y; }
            }
        }
    }
    st_check(st, outside == 0, "%s: %d grid points reach an object under the panel (first at %d,%d)", what, outside, fx, fy);
}

/* 16.3: tappables (objects with an event handler) >= 44 x 44 and >= 8 px
 * apart, except rows (>= 180 px wide). There are no page margins. */
#define POL_MAX_T 256
static int s_pol_overflow;   /* clickables seen past POL_MAX_T (must stay 0) */
/* A list row: a child of a scrolling list (rule 2 exception a). */
static int pol_is_row(lv_obj_t *o)
{
    lv_obj_t *p = lv_obj_get_parent(o);
    return p != NULL && lv_obj_has_flag(p, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_get_width(o) >= 200;
}

/* Every clickable object, with or without a handler, at any width, except
 * full-screen panel roots (they swallow taps, rule 4) and scrolling list
 * containers (their rows are the targets). */

static int pol_collect(lv_obj_t *o, lv_obj_t **out, int n)
{
    if(lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return n;
    if(lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE)) {
        int w = lv_obj_get_width(o), h = lv_obj_get_height(o);
        int panel = w >= 240 && h >= 432;
        int list = lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_get_child_count(o) > 0 && h > 300;
        if(!panel && !list) {
            if(n < POL_MAX_T) out[n++] = o;
            else s_pol_overflow++;      /* never dropped silently: pol_targets fails */
        }
    }
    for(uint32_t i = 0; i < lv_obj_get_child_count(o); i++) n = pol_collect(lv_obj_get_child(o, (int32_t)i), out, n);
    return n;
}

/* The area that really takes touches: an ADV_HITTEST object (the figure
 * body) is probed through lv_obj_hit_test on a 1 px grid of its rows. */
static void pol_hit_area(lv_obj_t *o, lv_area_t *a)
{
    lv_obj_get_coords(o, a);
    /* the extended click area takes touches too (a 32 px segment in its
     * 36 px track, the 40 px pill: 44 and 48 px to the finger) */
    int32_t pad = o->spec_attr ? o->spec_attr->ext_click_pad : 0;
    if(pad > 0) lv_area_increase(a, pad, pad);
    if(!lv_obj_has_flag(o, LV_OBJ_FLAG_ADV_HITTEST)) return;
    lv_area_t c = *a;
    int32_t y1 = -1, y2 = -1;
    for(int32_t y = c.y1; y <= c.y2; y++) {
        lv_point_t pt = { (c.x1 + c.x2) / 2, y };
        if(lv_obj_hit_test(o, &pt)) { if(y1 < 0) y1 = y; y2 = y; }
    }
    if(y1 >= 0) { a->y1 = y1; a->y2 = y2; }
}

/* The text column shown or not: what floats over it, on bare paper. */
static void st_column(ra_ui_t *ui, int on)
{
    lv_obj_t *col = ui ? lv_obj_get_child(lv_obj_get_child(ra_ui_text_area(ui), 0), 0) : NULL;
    if(col == NULL) return;
    if(on) lv_obj_remove_flag(col, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(col, LV_OBJ_FLAG_HIDDEN);
}

static int pol_gap(const lv_area_t *A, const lv_area_t *B)
{
    int gx = LV_MAX(A->x1 - B->x2, B->x1 - A->x2) - 1;
    int gy = LV_MAX(A->y1 - B->y2, B->y1 - A->y2) - 1;
    return LV_MAX(gx, gy);
}

static int pol_is_canvas(const lv_area_t *a)
{
    return a->x1 == 0 && a->y1 == 44 && lv_area_get_width(a) == ra_layout()->w && lv_area_get_height(a) >= 180;
}

static void pol_targets(st_t *st, lv_obj_t *root, const char *what)
{
    lv_obj_t *t[POL_MAX_T];
    lv_obj_update_layout(lv_screen_active());
    s_pol_overflow = 0;
    int n = pol_collect(root, t, 0);
    int bad = 0;
    if(!st_check(st, s_pol_overflow == 0, "%s: %d clickables past the %d the scan holds (raise POL_MAX_T)", what, s_pol_overflow,
                 POL_MAX_T)) bad++;
    for(int i = 0; i < n; i++) {
        lv_area_t a;
        pol_hit_area(t[i], &a);
        int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
        /* Rev 4 edge zone: the state bar's touch strip 0..240 x 412..432 is
         * a full-width edge (like the screen edges), not a button. */
        int edge_i = a.x1 == 0 && a.x2 == RA_UI_W - 1 && a.y2 == RA_UI_H - 1 && h == RA_UI_STRIP_H;
        if(!edge_i && !st_check(st, w >= 44 && h >= 44, "%s: target at %d,%d is %dx%d (< 44x44)", what, (int)a.x1, (int)a.y1, w, h)) bad++;
        for(int j = 0; j < i; j++) {
            if(pol_is_in(t[i], t[j]) || pol_is_in(t[j], t[i])) continue;
            if(edge_i) continue;
            lv_area_t b;
            pol_hit_area(t[j], &b);
            if(b.x1 == 0 && b.x2 == RA_UI_W - 1 && b.y2 == RA_UI_H - 1 && lv_area_get_height(&b) == RA_UI_STRIP_H) continue;
            /* Rows stack with no gap (rule 2 exception a); a row and any
             * other control, the top bar's included, keep 8 px. */
            int ri = pol_is_row(t[i]), rj = pol_is_row(t[j]);
            if(ri && rj) continue;
            /* the segments of one control abut by design (components.md 3.5);
             * the floating pill lies over the text column it serves */
            if(ra_comp_is_segment(t[i]) && ra_comp_is_segment(t[j]) && lv_obj_get_parent(t[i]) == lv_obj_get_parent(t[j]))
                continue;
            if(ra_comp_pill_kind(t[i]) >= 0 || ra_comp_pill_kind(t[j]) >= 0) {
                lv_area_t x;
                if(lv_area_intersect(&x, &a, &b)) continue;
            }
            /* the figure's pan surface fills the screen under the header */
            if(pol_is_canvas(&a) || pol_is_canvas(&b)) continue;
            int g = pol_gap(&a, &b);
            if(!st_check(st, g >= RA_UI_TARGET_GAP, "%s: targets at %d,%d and %d,%d are %d px apart (< %d)", what,
                         (int)a.x1, (int)a.y1, (int)b.x1, (int)b.y1, g, RA_UI_TARGET_GAP)) bad++;
        }
    }
    st_out(st, "    %s: %d targets checked, %d problems", what, n, bad);
}

/* 7.3: every row of the text column picks an item, or (under the last
 * item's band, to the column end) does nothing. */
#define HIT_SEEN_MAX 64
static void pol_column_scan(st_t *st, ra_ui_t *ui, const char *what)
{
    int dead = 0, first_dead = -1, next = 0, first_next = -1;
    for(int y = RA_UI_TEXT_COL_Y; y < RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H; y++) {
        int r = ra_ui_column_hit(ui, y);
        if(r == -1) { dead++; if(first_dead < 0) first_dead = y; }
        if(r == -2) { next++; if(first_next < 0) first_next = y; }
    }
    st_check(st, dead == 0, "%s: 7.3 column has %d dead rows (first at y %d)", what, dead, first_dead);
    st_check(st, next == 0 || first_next + next == RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H,
             "%s: next-page zone is %d px from y %d and must run to the column end", what, next, first_next);
    /* 7.3 rule 3: the rows under the last item's band do nothing (pages
     * turn by swipe only). Pages fill to the strip (F10), so this zone can be
     * a few px or none at all; the item above it keeps a 44 px band. */
    if(first_next > RA_UI_TEXT_COL_Y) {
        int last = ra_ui_column_hit(ui, first_next - 1), run = 0;
        for(int y = first_next - 1; y >= RA_UI_TEXT_COL_Y && ra_ui_column_hit(ui, y) == last; y--) run++;
        st_check(st, last >= 0 && run >= 44, "%s: the last item above the zone (sentence %d) owns %d px (>= 44)", what, last, run);
    }
    /* 7.3 for every item, not only the last: each sentence (either part of
     * one split over pages) owns one contiguous band of at least 44 px. */
    {
        int seen[HIT_SEEN_MAX], ns = 0, items = 0;
        int end = first_next >= 0 ? first_next : RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H;
        for(int y = RA_UI_TEXT_COL_Y; y < end;) {
            int r = ra_ui_column_hit(ui, y), y0 = y;
            while(y < end && ra_ui_column_hit(ui, y) == r) y++;
            if(r < 0) continue;
            int dup = 0;
            for(int k = 0; k < ns; k++) dup |= seen[k] == r;
            if(!dup && ns < HIT_SEEN_MAX) seen[ns++] = r;
            items++;
            st_check(st, !dup, "%s: 7.3 sentence %d owns two separate bands (the second from y %d)", what, r, y0);
            /* F12: a row cut by the top or bottom of the view owns what
             * shows of it. */
            int edge = y0 == RA_UI_TEXT_COL_Y || y == RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H;
            st_check(st, edge || y - y0 >= 44, "%s: 7.3 sentence %d owns %d px from y %d (>= 44)", what, r, y - y0, y0);
        }
        st_out(st, "    %s: next-page zone %d px, %d item bands >= 44 px", what, next, items);
    }
}

/* 16.4: no placeholder glyph through the fallback chain in any label. */
static uint32_t pol_utf8(const char *s, int *i)
{
    const unsigned char *u = (const unsigned char *)s + *i;
    if(u[0] < 0x80) { *i += 1; return u[0]; }
    if((u[0] & 0xE0) == 0xC0 && u[1]) { *i += 2; return ((uint32_t)(u[0] & 0x1F) << 6) | (u[1] & 0x3F); }
    if((u[0] & 0xF0) == 0xE0 && u[1] && u[2]) {
        *i += 3;
        return ((uint32_t)(u[0] & 0x0F) << 12) | ((uint32_t)(u[1] & 0x3F) << 6) | (u[2] & 0x3F);
    }
    if((u[0] & 0xF8) == 0xF0 && u[1] && u[2] && u[3]) {
        *i += 4;
        return ((uint32_t)(u[0] & 0x07) << 18) | ((uint32_t)(u[1] & 0x3F) << 12) | ((uint32_t)(u[2] & 0x3F) << 6) | (u[3] & 0x3F);
    }
    *i += 1;
    return 0xFFFD;
}

static int pol_glyphs(st_t *st, lv_obj_t *o, const char *what, int *labels)
{
    int missing = 0;
    if(lv_obj_check_type(o, &lv_label_class)) {
        const char *txt = lv_label_get_text(o);
        const lv_font_t *f = lv_obj_get_style_text_font(o, LV_PART_MAIN);
        (*labels)++;
        for(int i = 0; txt && txt[i];) {
            uint32_t cp = pol_utf8(txt, &i);
            if(cp < 0x20 || cp == 0x200B) continue;
            lv_font_glyph_dsc_t g;
            if(!lv_font_get_glyph_dsc(f, &g, cp, 0) || g.is_placeholder) {
                if(missing++ == 0) st_check(st, 0, "%s: U+%04X in '%s' has no glyph", what, (unsigned)cp, txt);
            }
        }
    }
    for(uint32_t i = 0; i < lv_obj_get_child_count(o); i++) missing += pol_glyphs(st, lv_obj_get_child(o, (int32_t)i), what, labels);
    return missing;
}

/* 16.5: single-line labels in fixed slots fit (no dots, no clip). */
static int pol_fits(st_t *st, lv_obj_t *o, const char *what)
{
    int bad = 0;
    if(lv_obj_check_type(o, &lv_label_class) && pol_shown(o)) {
        lv_label_long_mode_t m = lv_label_get_long_mode(o);
        const char *txt = lv_label_get_text(o);
        /* WRAP and CLIP labels are page text laid out by height; a fixed
         * string sits in a DOTS / single-line slot. */
        if(txt && txt[0] && m != LV_LABEL_LONG_MODE_WRAP && m != LV_LABEL_LONG_MODE_CLIP && !strchr(txt, '\n')) {
            const lv_font_t *f = lv_obj_get_style_text_font(o, LV_PART_MAIN);
            lv_point_t sz;
            lv_text_get_size(&sz, txt, f, lv_obj_get_style_text_letter_space(o, LV_PART_MAIN), 0, LV_COORD_MAX,
                             LV_TEXT_FLAG_NONE);
            int cw = lv_obj_get_content_width(o);
            /* A two-line DOTS box (Contents chapter titles) is book text that
             * wraps, not a single-line chrome slot. */
            int multi = lv_obj_get_height(o) >= 2 * lv_font_get_line_height(f);
            if(!multi && lv_obj_get_style_width(o, LV_PART_MAIN) != LV_SIZE_CONTENT && sz.x > cw) {
                bad++;
                st_check(st, 0, "%s: '%s' is %d px in a %d px slot", what, txt, (int)sz.x, cw);
            }
        }
    }
    for(uint32_t i = 0; i < lv_obj_get_child_count(o); i++) bad += pol_fits(st, lv_obj_get_child(o, (int32_t)i), what);
    return bad;
}

/* The empty Library's book cover: the 44 x 62 accent_fill box. */
static lv_obj_t *pol_find_cover(lv_obj_t *o, uint32_t fill)
{
    if(o == NULL) return NULL;
    if(lv_obj_get_width(o) == 44 && lv_obj_get_height(o) == 62 && th_bg_is(o, fill) &&
       lv_obj_get_style_bg_opa(o, LV_PART_MAIN) == LV_OPA_COVER)
        return o;
    for(uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
        lv_obj_t *hit = pol_find_cover(lv_obj_get_child(o, (int32_t)i), fill);
        if(hit) return hit;
    }
    return NULL;
}

/* 16.7: invalidated areas over one idle second. */
static int pol_idle_areas(st_t *st, app_t *app, int ms)
{
    ui_settle(st, app);          /* F12: a follow glide is a change, then idle */
    /* the scroll thumb's 1 s hold and fade belong to the scroll before */
    ra_ui_t *iu = ui_of(app);
    for(int i = 0; i < 15 && iu && ra_comp_scroll_thumb_opa(ra_ui_scrollbar(iu)) > 0; i++) advance_ms(st, app, 100);
    lv_refr_now(NULL);
    memset(&s_inv, 0, sizeof(s_inv));
    s_inv.on = 1;
    advance_ms(st, app, ms);
    s_inv.on = 0;
    return s_inv.areas;
}

/* Section 15 goldens: press a target and shoot it held, then drop the press
 * without a click. */
static void pol_clear_pressed(lv_obj_t *o)
{
    if(lv_obj_has_state(o, LV_STATE_PRESSED)) lv_obj_remove_state(o, LV_STATE_PRESSED);
    for(uint32_t i = 0; i < lv_obj_get_child_count(o); i++) pol_clear_pressed(lv_obj_get_child(o, (int32_t)i));
}

static void pol_pressed_shot(st_t *st, app_t *app, int x, int y, const char *name)
{
    ptr_step(app, x, y, 1, 0);
    /* held still past the delayed-press threshold: the look shows */
    for(int t = 0; t < RA_W_PRESS_DELAY_MS + 30; t += 30) ptr_step(app, x, y, 1, 30);
    lv_timer_handler();
    st_shot(st, app, name);
    lv_indev_reset(s_ptr, NULL);
    pol_clear_pressed(lv_screen_active());
    ptr_step(app, x, y, 0, 30);
    lv_timer_handler();
}

/* Narration at the second sentence (still page 1): a real resume point. */
static void pol_seek_second_sentence(st_t *st, app_t *app)
{
    const ra_chapter_t *c = ch_of(app);
    int cue = (c && c->sentence_count > 1) ? c->sentence_cue[1] : -1;
    mock_backend_reanchor(app_backend(app), cue >= 0 ? (int32_t)c->cues[cue].start_ms : 4000);
    app_poll_now(app);
    ra_ui_follow(ui_of(app));
    advance_ms(st, app, 40);
}

static void pol_reader_matrix(st_t *st, app_t *app, const char *tn, const char *fn)
{
    ra_ui_t *ui = ui_of(app);
    char nm[96];
#define POL_SHOT(screen, state) do { \
        snprintf(nm, sizeof(nm), "%s_%s%s%s_%s", screen, state, fn[0] ? "_" : "", fn, tn); \
        st_shot(st, app, nm); \
    } while(0)
    ra_ui_follow(ui);
    advance_ms(st, app, 40);
    POL_SHOT("76_reader", "following_paused");
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 300);
    POL_SHOT("76_reader", "following_playing");
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 40);
    /* Browse later from the top, so the column really moves (following can
     * leave the view at the chapter's end already, where +1 does nothing). */
    mock_backend_reanchor(app_backend(app), 0);   /* narration on sentence 1 */
    app_poll_now(app);
    ra_ui_follow(ui);
    advance_ms(st, app, 400);
    int32_t by0 = ra_ui_scroll_y(ui);
    ra_ui_browse(ui, +1);
    advance_ms(st, app, 40);
    st_check(st, ra_ui_scroll_y(ui) > by0 && ra_ui_strip_follow(ui) && ra_ui_strip_state(ui) == RA_UI_STRIP_BROWSING &&
                 !app_state(app)->follow,
             "browsing_later (%s %s): the column scrolled (%d -> %d) and the bar shows browsing (strip %d follow %d)", tn, fn, (int)by0,
             (int)ra_ui_scroll_y(ui), ra_ui_strip_state(ui), app_state(app)->follow);
    POL_SHOT("76_reader", "browsing_later");
    snprintf(nm, sizeof(nm), "76_reader_pressed_b_browsing%s%s_%s", fn[0] ? "_" : "", fn, tn);
    pol_pressed_shot(st, app, 150, RA_UI_STRIP_Y + 24, nm);
    ra_ui_follow(ui);
    advance_ms(st, app, 40);
    ra_ui_mark_jump(ui, app_chapter_index(app), app_state(app)->media_ms);
    advance_ms(st, app, 40);
    if(st_check(st, ra_ui_strip_state(ui) == RA_UI_STRIP_BACK_TO, "a jump shows Back to where I was (strip %d)", ra_ui_strip_state(ui)))
        POL_SHOT("76_reader", "back_to");
    advance_ms(st, app, 5200);
    ra_ui_set_notice(ui, "Bookmark added");
    advance_ms(st, app, 40);
    st_column(ui, 0);                       /* notices float over the text: the shadow on paper */
    POL_SHOT("76_reader", "notice");
    st_column(ui, 1);
    if(st->o->evidence_dir != NULL) {
        /* The pill's shadow fades evenly under it: no darker seam where the
         * nine-patch tiles meet (rows 412..419 at the pill's middle). */
        char pth[1400];
        snprintf(pth, sizeof(pth), "%s/%s.bmp", st->o->evidence_dir, nm);
        int seam = 0, prev = -1, at = -1;
        for(int y = RA_UI_TOAST_Y + 32; y < RA_UI_TOAST_Y + 40; y++) {
            uint32_t c = ep_pixel(pth, RA_UI_W / 2, y);
            int lum = (int)((c >> 16) & 255) + (int)((c >> 8) & 255) + (int)(c & 255);
            if(prev >= 0 && lum < prev - 6 && at < 0) { seam++; at = y; }
            prev = lum;
        }
        /* Along the shadow's first row, no column darker than its middle
         * (the tiles' last cell drawn twice made a dark block). */
        lv_obj_t *pill = ra_ui_toast(ui);
        int px = pill ? (int)lv_obj_get_style_x(pill, 0) : 0, pw = pill ? (int)lv_obj_get_style_width(pill, 0) : 0;
        uint32_t cm = ep_pixel(pth, px + pw / 2, RA_UI_TOAST_Y + 32);
        int lm = (int)((cm >> 16) & 255) + (int)((cm >> 8) & 255) + (int)(cm & 255);
        for(int x = px + 16; pill && x < px + pw - 16; x++) {
            uint32_t c = ep_pixel(pth, x, RA_UI_TOAST_Y + 32);
            int lum = (int)((c >> 16) & 255) + (int)((c >> 8) & 255) + (int)(c & 255);
            if(lum < lm - 12) { if(at < 0) at = 1000 + x; seam++; }
        }
        st_check(st, pill && seam == 0, "pill shadow fades evenly, no seam (%s %s, first dark at %d)", tn, fn, at);
    }
    advance_ms(st, app, 3000);
    /* The one wording and icon for wrong audio everywhere (the strip error,
     * 11_wrong_audio_warning, notices): warning + "Audio doesn't match" /
     * "Text only, no sound", and A shows audio_off. */
    ra_ui_set_error(ui, RA_UI_ERR_WRONG_AUDIO, RA_UI_ERR_TEXT_ONLY);
    advance_ms(st, app, 40);
    st_check(st, ra_ui_strip_a_icon(ui) == RA_ICON_AUDIO_OFF && ra_ui_button(ui, RA_UI_BTN_PLAY_PAUSE) == NULL,
             "an error shows audio_off on A, no on-screen play control (%s %s, icon %d)", tn, fn, ra_ui_strip_a_icon(ui));
    POL_SHOT("76_reader", "error");
    ra_ui_set_error(ui, NULL, NULL);
    /* "Resumed" only for a real position: at 0:00 there is nothing to resume. */
    mock_backend_reanchor(app_backend(app), 0);
    app_poll_now(app);
    ra_ui_show_resumed(ui);
    advance_ms(st, app, 40);
    st_check(st, ra_ui_strip_state(ui) != RA_UI_STRIP_RESUMED, "no 'Resumed · 0:00' at the very start (%s %s)", tn, fn);
    pol_seek_second_sentence(st, app);
    ra_ui_show_resumed(ui);
    advance_ms(st, app, 40);
    POL_SHOT("76_reader", "resumed");
    advance_ms(st, app, 3200);
    mock_backend_reanchor(app_backend(app), 0);
    app_poll_now(app);
    ra_ui_follow(ui);
    advance_ms(st, app, 40);
    int px = 120, py = 120;
    if(st_sentence_xy(ui, 0, &px, &py)) {
        lv_area_t a = { 0, py, RA_UI_W - 1, py };
        {
            /* GAP (section 14): a press on the current sentence shows the
             * line fill with ink_body text behind its glyph run while the
             * finger is down (the highlight stays on it), then mark_tint
             * again on release. */
            const ra_palette_t *P = ra_theme_palette(ra_theme_get());
            int cy = py;
            int hi0 = ra_ui_highlighted_sentence(ui);
            int before = st_look_is(ui, 0, P->mark_tint, P->mark_ink);
            ptr_step(app, px, cy, 1, 0);
            /* still past the delayed-press threshold: the tint shows */
            for(int t = 0; t < RA_W_PRESS_DELAY_MS + 30; t += 30) ptr_step(app, px, cy, 1, 30);
            lv_timer_handler();
            uint32_t tint = 0, ink = 0;
            ra_ui_sentence_look(ui, 0, &tint, &ink, NULL);
            st_check(st, hi0 == 0 && before && tint == P->line && ink == P->ink_body && ra_ui_highlighted_sentence(ui) == 0,
                     "gap: pressing the current sentence shows the line fill (%s %s: hi %d, tint %06x, want %06x)", tn, fn,
                     hi0, (unsigned)tint, (unsigned)P->line);
            ptr_step(app, px, cy, 0, 30);          /* a tap: seeks to the sentence it is on */
            lv_timer_handler();
            st_check(st, st_look_is(ui, 0, P->mark_tint, P->mark_ink) && ra_ui_highlighted_sentence(ui) == 0,
                     "the current sentence is mark_tint again after the press (%s %s)", tn, fn);
            mock_backend_reanchor(app_backend(app), 0);
            app_poll_now(app);
            ra_ui_follow(ui);
            advance_ms(st, app, 40);
        }
        snprintf(nm, sizeof(nm), "76_reader_pressed_sentence%s%s_%s", fn[0] ? "_" : "", fn, tn);
        pol_pressed_shot(st, app, px, (a.y1 + a.y2) / 2, nm);
    }
    {
        /* Rev 4: the state bar is the one target at the bottom (an edge
         * zone, 0..240 x 412..432); a press on it has no look of its own,
         * the drawer's motion is the feedback. */
        lv_point_t bp = { 20, RA_UI_STRIP_Y + 14 };
        lv_obj_t *hb = lv_indev_search_obj(lv_screen_active(), &bp);
        st_check(st, hb == ra_ui_state_bar(ui), "the hit at the bottom edge is the state bar (%s %s)", tn, fn);
        lv_point_t pp = { RA_UI_W / 2, RA_UI_PILL_Y + RA_PILL_H / 2 };
        lv_obj_t *hp = lv_indev_search_obj(lv_screen_active(), &pp);
        st_check(st, hp != NULL && (hp == ra_ui_button(ui, RA_UI_BTN_FOLLOW) || lv_obj_get_parent(hp) == ra_ui_button(ui, RA_UI_BTN_FOLLOW) ||
                                    lv_obj_get_parent(lv_obj_get_parent(hp)) == ra_ui_button(ui, RA_UI_BTN_FOLLOW)),
                 "the hit on the floating pill is the pill (%s %s)", tn, fn);
    }
    /* The drawer open, then a press on its Contents row: the well. */
    ptr_tap(app, 120, 428);
    advance_ms(st, app, 400);
    snprintf(nm, sizeof(nm), "76_reader_drawer%s%s_%s", fn[0] ? "_" : "", fn, tn);
    st_shot(st, app, nm);
    snprintf(nm, sizeof(nm), "76_reader_pressed_contents%s%s_%s", fn[0] ? "_" : "", fn, tn);
    pol_pressed_shot(st, app, 120, RA_UI_SHEET_ROW_Y + 22, nm);
    snprintf(nm, sizeof(nm), "76_reader_pressed_play%s%s_%s", fn[0] ? "_" : "", fn, tn);
    pol_pressed_shot(st, app, 120, 398, nm);
    ra_ui_set_sheet_open(ui, 0);
    advance_ms(st, app, 40);

    ra_ui_set_drawer_open(ui, 1);
    advance_ms(st, app, 40);
    POL_SHOT("77_contents", "current");
    {
        /* Section 8: every chapter row has its time on the second line:
         * the duration on other rows, "m:ss left · N%" on the current one
         * (never the "Paused"/"Playing" fallback). */
        const ra_manifest_t *mf = app_manifest(app);
        int cur = app_chapter_index(app);
        for(int c = 0; mf && c < mf->chapter_count && c < 2; c++) {
            lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + c);
            int32_t d = (int32_t)(mf->chapters[c].end_ms - mf->chapters[c].start_ms);
            char want[24];
            snprintf(want, sizeof(want), "%d:%02d", (int)(d / 60000), (int)(d / 1000 % 60));
            if(c == cur)
                st_check(st, ft_find_label(row, " left \xC2\xB7 ") != NULL && ft_find_label(row, "%") != NULL &&
                             ft_find_label(row, "Paused") == NULL && ft_find_label(row, "Playing") == NULL,
                         "Contents %s %s: the current row %d reads 'm:ss left \xC2\xB7 N%%'", tn, fn, c + 1);
            else
                st_check(st, ft_find_label(row, want) != NULL, "Contents %s %s: row %d shows its duration '%s'", tn, fn,
                         c + 1, want);
        }
    }
    {
        /* Loading row (an asynchronous chapter switch) and the remove-
         * bookmark prompt: shot, strings fit, targets unchanged. */
        int other = app_chapter_index(app) == 0 ? 1 : 0;
        ra_ui_set_chapter_loading(ui, other);
        advance_ms(st, app, 40);
        POL_SHOT("77_contents", "loading");
        snprintf(nm, sizeof(nm), "Contents loading %s %s", tn, fn);
        pol_fits(st, ra_ui_root(ui), nm);
        pol_targets(st, pol_panel_of(ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), ra_ui_root(ui)), nm);
        ra_ui_set_chapter_loading(ui, -1);
        advance_ms(st, app, 40);
        lv_obj_t *bm = ra_ui_button(ui, RA_UI_BTN_BOOKMARK_ROW0);
        if(st_check(st, bm != NULL, "Contents lists a bookmark row (%s %s)", tn, fn)) {
            lv_area_t a;
            lv_obj_update_layout(bm);
            lv_obj_get_coords(bm, &a);
            int cy = (a.y1 + a.y2) / 2;
            if(st_check(st, cy > 52 && cy < RA_UI_H, "the bookmark row is on screen (y %d)", cy)) {
                ptr_step(app, 120, cy, 1, 0);
                for(int t = 0; t < 700; t += 35) ptr_step(app, 120, cy, 1, 35);
                ptr_step(app, 120, cy, 0, 10);
                lv_timer_handler();
                st_check(st, ra_ui_bookmark_count(ui) > 0 && ra_ui_drawer_open(ui),
                         "a 700 ms hold on a bookmark row asks first (no removal, panel stays)");
                POL_SHOT("77_contents", "remove_prompt");
                snprintf(nm, sizeof(nm), "Contents remove prompt %s %s", tn, fn);
                pol_fits(st, ra_ui_root(ui), nm);
                advance_ms(st, app, RA_UI_BM_REVEAL_MS + 200);
            }
        }
    }
    snprintf(nm, sizeof(nm), "77_contents_pressed_row%s%s_%s", fn[0] ? "_" : "", fn, tn);
    pol_pressed_shot(st, app, 120, 44 + RA_UI_CONTENTS_ROW_H + 29, nm);
    ra_ui_set_drawer_open(ui, 0);
    advance_ms(st, app, 40);
#undef POL_SHOT
}

/* Section 15 Library goldens: rows (new, reading with snippet, finished),
 * Now reading row, toast, empty, both themes, both fonts. */
static void pol_library_matrix(st_t *st, const app_opts_t *base)
{
    char root[1400], books[1500], statedir[1500], b1[1600], b2[1600], cmd[3400], tmp[1700];
    snprintf(root, sizeof(root), "%s/polish-lib", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    snprintf(b1, sizeof(b1), "%s/the-lantern-keeper", books);
    snprintf(b2, sizeof(b2), "%s/the-tide-almanac", books);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s' && cp -R '%s' '%s'", st->o->package_dir, b1, st->o->package_dir, b2);
    int ok = system(cmd) == 0;
    snprintf(tmp, sizeof(tmp), "%s/manifest.json", b2);
    ok = ok && st_replace_in_file(tmp, "the-lantern-keeper", "the-tide-almanac") == 0;
    ok = ok && st_replace_in_file(tmp, "\"The Lantern Keeper\"", "\"The Tide Almanac\"") == 0;
    ok = ok && st_replace_in_file(tmp, "ReadAlong Fixture Authors", "Another Author") == 0;
    st_check(st, ok, "could not stage the polish Library");

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 0;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "polish Library failed: %s", err)) return;
    lv_timer_handler();
    ptr_attach();
    /* Read a little of book 0 so it gets progress and a snippet. */
    app_open_library_book(app, 0);
    advance_ms(st, app, 100);
    ra_ui_t *ui = ui_of(app);
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 9000);
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 100);
    app_save_position(app, "polish");
    int32_t saved_ms = app_state(app)->media_ms;
    app_show_library(app);
    advance_ms(st, app, 100);
    char row_text[RA_THEME_COUNT][256];
    for(int t = 0; t < RA_THEME_COUNT; t++) row_text[t][0] = 0;
    for(int theme = 0; theme < RA_THEME_COUNT; theme++) {
        const char *tn = ra_theme_name(theme);
        for(int fam = 0; fam < 2; fam++) {
            ra_setpanel_t *sp = fg_lib_settings(st, app);
            if(sp != NULL) {
                do_click(st, ra_setpanel_segment(sp, theme),
                         "theme segment");
                do_click(st, ra_setpanel_segment(sp, (fam ? RA_UI_BTN_SET_FONT_INTER : RA_UI_BTN_SET_FONT_VIBES) - RA_UI_BTN_SET_LIGHT),
                         "font segment");
                do_click(st, ra_setpanel_back(sp), "Settings Back");
            }
            advance_ms(st, app, 100);
            char nm[96];
            snprintf(nm, sizeof(nm), "79_library_rows%s_%s", fam ? "_inter" : "", tn);
            st_shot(st, app, nm);
            if(fam == 0) {
                /* The same saved position reads the same in both themes. */
                lv_obj_t *r0 = app_library_row(app, 0);
                char *rt = row_text[theme];
                for(uint32_t i = 0; r0 && i < lv_obj_get_child_count(r0); i++) {
                    lv_obj_t *c = lv_obj_get_child(r0, (int32_t)i);
                    if(lv_obj_check_type(c, &lv_label_class) && pol_shown(c) &&
                       strlen(rt) + strlen(lv_label_get_text(c)) + 2 < sizeof(row_text[0])) {
                        strcat(rt, lv_label_get_text(c));
                        strcat(rt, "|");
                    }
                }
                if(theme >= 1)
                    st_check(st, strcmp(row_text[0], row_text[theme]) == 0, "Library row reads the same in light and %s ('%s' vs '%s')",
                             tn, row_text[0], row_text[theme]);
            }
            if(fam == 0 && theme == 0) {
                /* MISFIRES on a Library row (section 13: a press that
                 * travels 10..39 px does nothing, wherever it is released;
                 * a hold starts at 600 ms like everywhere else). */
                lv_obj_t *r0 = app_library_row(app, 0);
                lv_area_t a;
                lv_obj_get_coords(r0, &a);
                int cy = (a.y1 + a.y2) / 2;
                static const int out_back[] = { 165, 180, 165 };
                ptr_step(app, 150, cy, 1, 0);
                for(int k = 0; k < 3; k++) ptr_step(app, out_back[k], cy, 1, 20);
                ptr_step(app, 152, cy, 0, 20);
                lv_timer_handler();
                advance_ms(st, app, 100);
                st_check(st, app_library_in_library(app), "misfire: a 30 px out-and-back drift on a Library row opens nothing");
                ptr_step(app, 150, cy, 1, 0);
                ptr_step(app, 165, cy, 1, 20);
                ptr_step(app, 151, cy, 0, 20);
                lv_timer_handler();
                advance_ms(st, app, 100);
                st_check(st, app_library_in_library(app), "misfire: a 15 px out-and-back in three reads opens nothing");
                ptr_step(app, 150, cy, 1, 0);
                for(int t = 0; t < 700; t += 35) ptr_step(app, 150, cy, 1, 35);
                ptr_step(app, 150, cy, 0, 20);
                lv_timer_handler();
                advance_ms(st, app, 100);
                st_check(st, app_library_in_library(app), "a still 700 ms hold on a row is a hold (no open)");
                /* 460 ms is still a tap (the hold starts at 600 ms, as in the
                 * reader): it opens the book instead of being dropped. */
                ptr_step(app, 150, cy, 1, 0);
                for(int t = 0; t < 460; t += 46) ptr_step(app, 150, cy, 1, 46);
                ptr_step(app, 150, cy, 0, 10);
                lv_timer_handler();
                advance_ms(st, app, 100);
                st_check(st, !app_library_in_library(app), "a still 460 ms press on a row is a tap and opens the book");
                if(!app_library_in_library(app)) {
                    mock_backend_reanchor(app_backend(app), saved_ms);
                    app_poll_now(app);
                    app_show_library(app);
                    advance_ms(st, app, 100);
                }
            }
            if(fam == 0) {
                char w2[64];
                snprintf(w2, sizeof(w2), "Library %s", tn);
                pol_targets(st, ra_library_root((ra_library_t *)app_library(app)), w2);
                ra_setpanel_t *sp2 = fg_lib_settings(st, app);
                if(sp2 != NULL) {
                    snprintf(w2, sizeof(w2), "Library Settings %s", tn);
                    lv_timer_handler();
                    pol_hit_scan(st, ra_setpanel_root(sp2), w2);
                    pol_targets(st, ra_setpanel_root(sp2), w2);
                    lv_obj_t *r0 = app_library_row(app, 0);
                    st_check(st, ra_library_covered(app_library(app)) && r0 && !lv_obj_is_visible(r0) &&
                                 !lv_obj_is_visible(app_library_settings_button(app)),
                             "%s: the Library rows and gear are hidden under the panel (rule 4)", w2);
                    do_click(st, ra_setpanel_back(sp2), "Settings Back");
                    advance_ms(st, app, 100);
                }
            }
            lv_obj_t *row = app_library_row(app, 0);
            if(row != NULL && fam == 0) {
                lv_area_t a;
                lv_obj_get_coords(row, &a);
                snprintf(nm, sizeof(nm), "79_library_pressed_row_%s", tn);
                pol_pressed_shot(st, app, 120, (a.y1 + a.y2) / 2, nm);
            }
        }
        {
            /* A press on the empty paper below the rows finds the list, so
             * a drag there scrolls it (no dead zone). */
            lv_obj_t *r0 = app_library_row(app, 0);
            lv_obj_t *list = r0 ? lv_obj_get_parent(r0) : NULL;
            lv_obj_update_layout(lv_screen_active());
            lv_point_t p = { 120, RA_UI_H - 20 };
            st_check(st, list != NULL && lv_indev_search_obj(lv_screen_active(), &p) == list,
                     "Library %s: a press below the last row lands on the scrolling list", tn);
        }
        ra_library_set_notice((ra_library_t *)app_library(app), RA_LIB_BROKEN_NOTICE);
        advance_ms(st, app, 100);
        char nm[96];
        snprintf(nm, sizeof(nm), "79_library_toast_%s", tn);
        st_shot(st, app, nm);
        {
            /* The toast swallows nothing it covers: the list ends 8 px
             * above it while it shows, then grows back. */
            lv_obj_t *r0 = app_library_row(app, 0);
            lv_obj_t *list = r0 ? lv_obj_get_parent(r0) : NULL;
            lv_area_t la;
            if(list) { lv_obj_update_layout(list); lv_obj_get_coords(list, &la); }
            st_check(st, list != NULL && la.y2 + 1 <= 376 - RA_UI_TARGET_GAP,
                     "Library %s: rows end at y %d while the toast shows (<= 368)", tn, list ? (int)la.y2 + 1 : -1);
            lv_obj_t *lroot = ra_library_root((ra_library_t *)app_library(app));
            pol_fits(st, lroot, "Library toast");
        }
        advance_ms(st, app, 4000);
        /* Now reading: back into the book, play, then Library. */
        app_open_library_book(app, 0);
        advance_ms(st, app, 100);
        ra_ui_on_play_pause(ui_of(app));
        advance_ms(st, app, 300);
        app_show_library(app);
        advance_ms(st, app, 200);
        snprintf(nm, sizeof(nm), "79_library_now_reading_%s", tn);
        st_check(st, ra_library_now_row(app_library(app)) != NULL &&
                     !lv_obj_has_flag(ra_library_now_row(app_library(app)), LV_OBJ_FLAG_HIDDEN),
                 "the Now reading row shows over the narrating book (%s)", tn);
        st_shot(st, app, nm);
        {
            char w2[64];
            snprintf(w2, sizeof(w2), "Library now reading %s", tn);
            pol_targets(st, ra_library_root((ra_library_t *)app_library(app)), w2);
        }
        lv_obj_t *now = ra_library_now_row(app_library(app));
        if(now != NULL) do_click(st, now, "Now reading row");
        advance_ms(st, app, 100);
        st_check(st, !app_library_in_library(app), "the Now reading row returns to the reader (%s)", tn);
        ra_ui_on_play_pause(ui_of(app));
        advance_ms(st, app, 100);
        /* Back to the saved position, so the next theme shows the same row. */
        mock_backend_reanchor(app_backend(app), saved_ms);
        app_poll_now(app);
        app_save_position(app, "polish");
        app_show_library(app);
        advance_ms(st, app, 100);
    }
    ptr_detach();
    app_destroy(app);

    /* Empty Library, both themes. */
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s'", b1, b2);
    st_check(st, system(cmd) == 0, "could not empty the polish Library");
    for(int theme = 0; theme < RA_THEME_COUNT; theme++) {
        ao.theme = theme ? APP_THEME_DARK : APP_THEME_LIGHT;
        app = app_create(&ao, err, sizeof(err));
        if(!st_check(st, app != NULL, "empty Library failed: %s", err)) continue;
        lv_timer_handler();
        char nm[64];
        snprintf(nm, sizeof(nm), "79_library_empty_%s", ra_theme_name(theme));
        st_shot(st, app, nm);
        /* Section 3: accent_fill is never a graphic on paper by itself; the
         * cover's edge is line_strong (>= 3:1 on paper) in both themes. */
        {
            const ra_palette_t *p = ra_theme_palette(theme);
            lv_obj_t *cv = pol_find_cover(ra_library_root((ra_library_t *)app_library(app)), p->accent_fill);
            st_check(st, cv != NULL, "empty Library %s: the book cover is drawn", nm);
            if(cv != NULL && st->o->evidence_dir != NULL) {
                char b[1400];
                snprintf(b, sizeof(b), "%s/%s.bmp", st->o->evidence_dir, nm);
                lv_area_t a;
                lv_obj_get_coords(cv, &a);
                const int px[3][2] = { { (a.x1 + a.x2) / 2, a.y1 }, { a.x2, (a.y1 + a.y2) / 2 }, { a.x1, (a.y1 + a.y2) / 2 } };
                for(int k = 0; k < 3; k++) {
                    uint32_t c = ep_pixel(b, px[k][0], px[k][1]);
                    st_check(st, ep_near(c, p->line_strong, 8) && th_ratio(c, p->paper) >= 3.0,
                             "%s: cover edge at %d,%d is %06x (want line_strong %06x, %.2f:1 on paper)", nm, px[k][0],
                             px[k][1], (unsigned)c, (unsigned)p->line_strong, th_ratio(c, p->paper));
                }
            }
        }
        app_destroy(app);
    }
}

static void step_polish(st_t *st, const app_opts_t *base)
{
    const char *id = "24";
    int fb = st_step_begin(st, id, "polish spec 16: overlay hit-scan, probes, 44 px targets, glyphs, string fit, idle per strip state, short sentence");

    /* Stage the fixture with a one-line sentence between two others (16.8). */
    char root[1400], pkg[1500], cmd[3200];
    snprintf(root, sizeof(root), "%s/polish", st->sandbox);
    snprintf(pkg, sizeof(pkg), "%s/the-lantern-keeper", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", st->o->package_dir, pkg);
    int staged = system(cmd) == 0;
    static const char *S2o = "She carried a small brass lantern carefully in her right hand.";
    static const char *S2n = "\xE2\x80\x9CYes.\xE2\x80\x9D";
    staged = staged && ft_retext(pkg, "ch01", S2o, S2n) == 0;
    st_check(st, staged, "could not stage the short-sentence fixture under %s", pkg);

    app_opts_t ao = *base;
    ao.package_dir = pkg;
    ao.fresh = 1;
    ao.wrong_audio = 0;
    ao.start_playing = 0;
    snprintf(cmd, sizeof(cmd), "%s/state.pos", root);
    ao.state_path = cmd;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "polish app failed: %s", err)) return;
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    lv_timer_handler();
    ptr_attach();
    lv_display_add_event_cb(lv_display_get_default(), ep_invalidate_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    /* 16.8 short sentence (paragraph flow): a glyph run on a shared line;
     * a tap on its centre, its first and its last letter seeks to it. */
    int yes = -1;
    for(int i = 0; i < ch->sentence_count; i++) {
        char tb[512];
        if(ra_ui_sentence_shown(ui, i, tb, (int)sizeof tb) > 0 && strstr(tb, "Yes.") != NULL) { yes = i; break; }
    }
    if(st_check(st, yes > 0, "the one-line sentence must be on the first page")) {
        lv_area_t r[4];
        int nr = ra_ui_sentence_runs(ui, yes, r, 4);
        st_check(st, nr == 1 && lv_area_get_height(&r[0]) < 44, "the fixture sentence is one run on one line (%d runs)", nr);
        const char *nm[3] = { "centre", "first letter", "last letter" };
        int32_t start = (int32_t)ch->cues[ch->sentence_cue[yes]].start_ms;
        for(int k = 0; k < 3; k++) {
            /* F12: the seek's follow may glide the column: probe where the
             * sentence is now. */
            ui_settle(st, app);
            nr = ra_ui_sentence_runs(ui, yes, r, 4);
            if(!st_check(st, nr >= 1, "short sentence: in view for the %s tap", nm[k])) break;
            const int xk[3] = { (r[0].x1 + r[0].x2) / 2, r[0].x1 + 1, r[0].x2 - 1 };
            int x_k = xk[k], y_k = (r[0].y1 + r[0].y2) / 2;
            st_check(st, ra_ui_column_hit_xy(ui, x_k, y_k) == yes, "short sentence: column hit at its %s (%d, %d) is %d, want %d",
                     nm[k], x_k, y_k, ra_ui_column_hit_xy(ui, x_k, y_k), yes);
            int32_t seeks = mock_backend_seek_count(app_backend(app));
            ptr_tap(app, x_k, y_k);
            advance_ms(st, app, 40);
            st_check(st, mock_backend_seek_count(app_backend(app)) == seeks + 1 &&
                         mock_backend_last_seek_requested(app_backend(app)) == start,
                     "short sentence: a tap at its %s seeks to its start %d (got %d)", nm[k], (int)start,
                     (int)mock_backend_last_seek_requested(app_backend(app)));
        }
        st_shot(st, app, "74_short_sentence_light");
    }

    /* 16.2 probes. */
    {
        int32_t seeks = mock_backend_seek_count(app_backend(app));
        int bms = ra_ui_bookmark_count(ui);
        int cx = 120, cy = 120;
        st_sentence_xy(ui, ra_ui_highlighted_sentence(ui) >= 0 ? ra_ui_highlighted_sentence(ui) : 0, &cx, &cy);
        /* 900 ms hold: a bookmark, not a seek. */
        ptr_step(app, cx, cy, 1, 0);
        for(int t = 0; t < 900; t += 30) ptr_step(app, cx, cy, 1, 30);
        ptr_step(app, cx, cy, 0, 30);
        lv_timer_handler();
        st_check(st, ra_ui_bookmark_count(ui) == bms + 1 && mock_backend_seek_count(app_backend(app)) == seeks,
                 "probe: a 900 ms hold makes one bookmark and no seek (bookmarks %d -> %d, seeks %d -> %d)", bms,
                 ra_ui_bookmark_count(ui), (int)seeks, (int)mock_backend_seek_count(app_backend(app)));
        advance_ms(st, app, 3000);
        /* 12 and 25 px drifts: nothing. */
        const int drift[2] = { 12, 25 };
        for(int k = 0; k < 2; k++) {
            int page = app_state(app)->page;
            seeks = mock_backend_seek_count(app_backend(app));
            ptr_swipe(app, 120, cy, 120 + drift[k], cy, 4, 40);
            advance_ms(st, app, 40);
            st_check(st, mock_backend_seek_count(app_backend(app)) == seeks && app_state(app)->page == page &&
                         !ra_ui_drawer_open(ui) && !ra_ui_settings_open(ui),
                     "probe: a %d px drift does nothing", drift[k]);
        }
        /* Rev 4: no top bar; a tap on the paper above the text does nothing. */
        const int gx[2] = { 84, 192 };
        for(int k = 0; k < 2; k++) {
            seeks = mock_backend_seek_count(app_backend(app));
            ptr_tap(app, gx[k], 5);
            advance_ms(st, app, 40);
            st_check(st, mock_backend_seek_count(app_backend(app)) == seeks && !ra_ui_drawer_open(ui) &&
                         !ra_ui_settings_open(ui) && !app_quit_requested(app),
                     "probe: a tap on the paper above the text at x %d does nothing", gx[k]);
        }
        /* Strip gap 48..56: dead. */
        int playing = app_state(app)->playing;
        ptr_tap(app, 52, RA_UI_STRIP_Y + 24);
        advance_ms(st, app, 40);
        st_check(st, app_state(app)->playing == playing, "probe: the strip gap at x 52 does nothing");
        /* Diagonal swipe: the dominant axis wins (left 70, down 40 =
         * sideways: no scroll, no page, nothing opens). */
        ui_settle(st, app);
        int32_t sy0 = ra_ui_scroll_y(ui);
        SWIPE_FAST(app, 180, 200, 110, 240);
        advance_ms(st, app, 40);
        st_check(st, ra_ui_scroll_y(ui) == sy0 && !ra_ui_drawer_open(ui) && !ra_ui_settings_open(ui),
                 "probe: a diagonal swipe (dx -70, dy 40) is sideways: it scrolls nothing (%d -> %d)", (int)sy0,
                 (int)ra_ui_scroll_y(ui));
        ra_ui_follow(ui);
        advance_ms(st, app, 40);
    }

    /* Misfire probes: a hold has one meaning, a drag never bookmarks, a
     * still press past 600 ms on a control is not a tap, and a tap whose
     * page turned under the finger does nothing. */
    {
        ra_ui_swipe_stats_t s0, s1;
        int cx = 120, cy = 120;
        st_sentence_xy(ui, ra_ui_highlighted_sentence(ui) >= 0 ? ra_ui_highlighted_sentence(ui) : 0, &cx, &cy);
        /* A second hold on a bookmarked sentence removes it, with Undo. */
        int bms = ra_ui_bookmark_count(ui);
        ptr_step(app, cx, cy, 1, 0);
        for(int t = 0; t < 900; t += 30) ptr_step(app, cx, cy, 1, 30);
        ptr_step(app, cx, cy, 0, 30);
        lv_timer_handler();
        st_check(st, ra_ui_bookmark_count(ui) == bms - 1 && strcmp(ra_ui_notice_text(ui), RA_UI_BM_REMOVED) == 0 &&
                         ra_ui_undo_active(ui),
                 "probe: a second hold removes the bookmark, Undo offered (%d -> %d, notice '%s')", bms,
                 ra_ui_bookmark_count(ui), ra_ui_notice_text(ui));
        ra_ui_on_undo(ui);
        st_check(st, ra_ui_bookmark_count(ui) == bms, "probe: Undo puts it back (%d)", ra_ui_bookmark_count(ui));
        advance_ms(st, app, 3000);
        /* Hold 640 ms, then drag 80 px left in 64 ms: the hold acted, no swipe. */
        int page = app_state(app)->page;
        ra_ui_swipe_stats(ui, &s0);
        ptr_step(app, 150, cy, 1, 0);
        for(int t = 0; t < 640; t += 32) ptr_step(app, 150, cy, 1, 32);
        for(int k = 1; k <= 4; k++) ptr_step(app, 150 - 20 * k, cy, 1, 16);
        ptr_step(app, 70, cy, 0, 16);
        lv_timer_handler();
        ra_ui_swipe_stats(ui, &s1);
        st_check(st, s1.by_gesture == s0.by_gesture && s1.by_delta == s0.by_delta && app_state(app)->page == page,
                 "probe: hold then drag does not swipe (gesture %u -> %u, delta %u -> %u, page %d -> %d)",
                 (unsigned)s0.by_gesture, (unsigned)s1.by_gesture, (unsigned)s0.by_delta, (unsigned)s1.by_delta, page,
                 app_state(app)->page);
        advance_ms(st, app, 3000);
        ra_ui_follow(ui);
        advance_ms(st, app, 40);
        /* Still 580 ms, then a 70 px drag over 180 ms: never a bookmark. */
        bms = ra_ui_bookmark_count(ui);
        int y2 = RA_UI_TEXT_COL_Y + 40;
        ptr_step(app, 60, y2, 1, 0);
        for(int t = 0; t < 580; t += 29) ptr_step(app, 60, y2, 1, 29);
        for(int k = 1; k <= 6; k++) ptr_step(app, 60 + 70 * k / 6, y2, 1, 30);
        ptr_step(app, 130, y2, 0, 0);
        lv_timer_handler();
        st_check(st, ra_ui_bookmark_count(ui) == bms, "probe: a drag that starts still adds no bookmark (%d -> %d)", bms,
                 ra_ui_bookmark_count(ui));
        ra_ui_follow(ui);
        advance_ms(st, app, 40);
        /* 800 ms holds beside the text and on the strip: no page turn, no toggle. */
        static const struct { int x, y; const char *nm; } hold[4] = {
            { 10, 200, "the left side of the text" }, { RA_UI_W - 10, 200, "the right side of the text" },
            { 24, RA_UI_STRIP_Y + 24, "strip A" }, { 150, RA_UI_STRIP_Y + 24, "strip B" },
        };
        for(int k = 0; k < 4; k++) {
            int pg = ra_ui_built_page(ui), fl = app_state(app)->follow, pl = app_state(app)->playing;
            ptr_step(app, hold[k].x, hold[k].y, 1, 0);
            for(int t = 0; t < 800; t += 40) ptr_step(app, hold[k].x, hold[k].y, 1, 40);
            ptr_step(app, hold[k].x, hold[k].y, 0, 20);
            lv_timer_handler();
            st_check(st, ra_ui_built_page(ui) == pg && app_state(app)->follow == fl && app_state(app)->playing == pl,
                     "probe: an 800 ms hold on %s is not a tap (page %d -> %d, follow %d -> %d, playing %d -> %d)",
                     hold[k].nm, pg, ra_ui_built_page(ui), fl, app_state(app)->follow, pl, app_state(app)->playing);
        }
        /* A drag still scrolls right after the holds. */
        {
            ui_settle(st, app);
            int32_t y0 = ra_ui_scroll_y(ui);
            ptr_drag_hold(app, 120, 300, 120, 200, 5, 16, 120);
            ui_settle(st, app);
            st_check(st, ra_ui_scroll_y(ui) == (y0 + 100 < ra_ui_scroll_max(ui) ? y0 + 100 : ra_ui_scroll_max(ui)),
                     "probe: a drag after the holds scrolls with the finger (%d -> %d of %d)", (int)y0, (int)ra_ui_scroll_y(ui),
                     (int)ra_ui_scroll_max(ui));
            ra_ui_follow(ui);
            ui_settle(st, app);
        }
        /* Section 13: a hold has one meaning on every target. Still 700 ms,
         * then a fast drag (LVGL's gesture fires): never a swipe. */
        {
            static const struct { int x, y, dx, dy; const char *nm; } hd[4] = {
                { RA_UI_W - 10, 200, -150, 0, "the right side of the text, then left" },
                { 150, RA_UI_STRIP_Y + 36, 0, -150, "the strip, then up" },
                { 138, 20, 0, 150, "the top bar, then down" },
                { 4, 220, 100, 0, "the left edge, then right" },
            };
            for(int k = 0; k < 4; k++) {
                ra_ui_follow(ui);
                advance_ms(st, app, 40);
                ra_ui_swipe_stats(ui, &s0);
                int pg = ra_ui_built_page(ui);
                ptr_step(app, hd[k].x, hd[k].y, 1, 0);
                for(int t = 0; t < 700; t += 20) ptr_step(app, hd[k].x, hd[k].y, 1, 20);
                for(int i = 1; i <= 6; i++) ptr_step(app, hd[k].x + hd[k].dx * i / 6, hd[k].y + hd[k].dy * i / 6, 1, 16);
                ptr_step(app, hd[k].x + hd[k].dx, hd[k].y + hd[k].dy, 0, 16);
                lv_timer_handler();
                int lib = app_library_in_library(app);
                if(lib) { app_open_library_book(app, 0); advance_ms(st, app, 300); ui = ui_of(app); }
                ra_ui_swipe_stats(ui, &s1);
                st_check(st, !lib && s1.by_gesture == s0.by_gesture && s1.by_delta == s0.by_delta &&
                                 ra_ui_built_page(ui) == pg && !ra_ui_drawer_open(ui) && !ra_ui_settings_open(ui),
                         "probe: hold 700 ms on %s drag 150 px is not a swipe (gesture %u -> %u, delta %u -> %u, page %d -> %d, "
                         "library %d, contents %d, settings %d)",
                         hd[k].nm, (unsigned)s0.by_gesture, (unsigned)s1.by_gesture, (unsigned)s0.by_delta,
                         (unsigned)s1.by_delta, pg + 1, ra_ui_built_page(ui) + 1, lib, ra_ui_drawer_open(ui),
                         ra_ui_settings_open(ui));
                if(ra_ui_drawer_open(ui)) ra_ui_set_drawer_open(ui, 0);
                if(ra_ui_settings_open(ui)) ra_ui_set_settings_open(ui, 0);
                advance_ms(st, app, 40);
            }
            /* A 12 px drift (no hold), then a fast flick 1100 ms after the
             * press: past RA_UI_SWIPE_MAX_MS, so the gesture path drops it. */
            ra_ui_follow(ui);
            advance_ms(st, app, 40);
            ra_ui_swipe_stats(ui, &s0);
            int pg = ra_ui_built_page(ui);
            ptr_step(app, 200, 200, 1, 0);
            for(int i = 1; i <= 12; i++) ptr_step(app, 200, 200 + i, 1, 40);
            for(int t = 480; t < 1100; t += 40) ptr_step(app, 200, 212, 1, 40);
            for(int i = 1; i <= 6; i++) ptr_step(app, 200 - 25 * i, 212, 1, 16);
            ptr_step(app, 50, 212, 0, 16);
            lv_timer_handler();
            ra_ui_swipe_stats(ui, &s1);
            st_check(st, s1.by_gesture == s0.by_gesture && s1.by_delta == s0.by_delta && ra_ui_built_page(ui) == pg,
                     "probe: a flick 1100 ms after the press is not a swipe (gesture %u -> %u, page %d -> %d)",
                     (unsigned)s0.by_gesture, (unsigned)s1.by_gesture, pg + 1, ra_ui_built_page(ui) + 1);
            ra_ui_follow(ui);
            advance_ms(st, app, 40);
            /* Settings: hold Light 700 ms, then drag up: the panel stays. */
            ra_ui_set_settings_open(ui, 1);
            advance_ms(st, app, 40);
            int theme = ra_ui_settings(ui)->theme;
            ptr_step(app, 120, 74, 1, 0);
            for(int t = 0; t < 700; t += 20) ptr_step(app, 120, 74, 1, 20);
            for(int i = 1; i <= 6; i++) ptr_step(app, 120, 74 - 10 * i, 1, 16);
            ptr_step(app, 120, 14, 0, 16);
            lv_timer_handler();
            st_check(st, ra_ui_settings_open(ui) && ra_ui_settings(ui)->theme == theme,
                     "probe: hold a Settings segment, then drag up: the panel stays, no choice (open %d)",
                     ra_ui_settings_open(ui));
            if(ra_ui_settings_open(ui)) ra_ui_set_settings_open(ui, 0);
            advance_ms(st, app, 40);
            /* Contents: hold a chapter row 700 ms, then drag down: stays open. */
            ra_ui_set_drawer_open(ui, 1);
            advance_ms(st, app, 40);
            lv_obj_t *cr = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + 0);
            lv_area_t ca;
            if(cr) lv_obj_get_coords(cr, &ca);
            int cx = 120, cy2 = cr ? (ca.y1 + ca.y2) / 2 : 160;
            int chap = app_chapter_index(app);
            ptr_step(app, cx, cy2, 1, 0);
            for(int t = 0; t < 700; t += 20) ptr_step(app, cx, cy2, 1, 20);
            for(int i = 1; i <= 6; i++) ptr_step(app, cx, cy2 + 25 * i, 1, 16);
            ptr_step(app, cx, cy2 + 150, 0, 16);
            lv_timer_handler();
            st_check(st, ra_ui_drawer_open(ui) && app_chapter_index(app) == chap,
                     "probe: hold a Contents chapter row, then drag down: Contents stays (open %d, chapter %d -> %d)",
                     ra_ui_drawer_open(ui), chap + 1, app_chapter_index(app) + 1);
            if(ra_ui_drawer_open(ui)) ra_ui_set_drawer_open(ui, 0);
            ra_ui_follow(ui);
            advance_ms(st, app, 40);
        }
        /* Section 13: a still press released on the first read at or past
         * 600 ms is a hold (a bookmark), never nothing, at 20 and 33 ms reads. */
        {
            ra_ui_bookmark_t keep[RA_UI_MAX_BOOKMARKS];
            int n0 = ra_ui_bookmark_count(ui);
            memcpy(keep, ra_ui_bookmarks(ui), sizeof(ra_ui_bookmark_t) * (size_t)n0);
            static const int per[2] = { 20, 33 };
            for(int k = 0; k < 2; k++) {
                ra_ui_set_bookmarks(ui, NULL, 0);
                ra_ui_clear_notice(ui);
                ra_ui_follow(ui);
                advance_ms(st, app, 40);
                lv_obj_t *sw = ra_ui_sentence_widget(ui, ra_ui_highlighted_sentence(ui) >= 0 ? ra_ui_highlighted_sentence(ui) : 0);
                lv_area_t sa;
                if(sw) lv_obj_get_coords(sw, &sa);
                int sy = sw ? (sa.y1 + sa.y2) / 2 : 120;
                int32_t seeks = mock_backend_seek_count(app_backend(app));
                int t = 0;
                ptr_step(app, 120, sy, 1, 0);
                while(t + per[k] < RA_UI_LONG_PRESS_MS) { ptr_step(app, 120, sy, 1, per[k]); t += per[k]; }
                ptr_step(app, 120, sy, 0, per[k]);
                lv_timer_handler();
                st_check(st, ra_ui_bookmark_count(ui) == 1 && mock_backend_seek_count(app_backend(app)) == seeks,
                         "probe: a still press released at %d ms (%d ms reads) bookmarks (bookmarks %d, seeks %d -> %d)",
                         t + per[k], per[k], ra_ui_bookmark_count(ui), (int)seeks,
                         (int)mock_backend_seek_count(app_backend(app)));
            }
            /* The same on a Contents bookmark row: the remove prompt. */
            ra_ui_set_drawer_open(ui, 1);
            advance_ms(st, app, 40);
            lv_obj_t *br = ra_ui_button(ui, RA_UI_BTN_BOOKMARK_ROW0);
            if(st_check(st, br != NULL && ra_ui_bookmark_count(ui) == 1, "probe fixture: one bookmark row in Contents")) {
                lv_area_t ba;
                lv_obj_update_layout(br);
                lv_obj_get_coords(br, &ba);
                int by = (ba.y1 + ba.y2) / 2, t = 0;
                ptr_step(app, 120, by, 1, 0);
                while(t + 33 < RA_UI_LONG_PRESS_MS) { ptr_step(app, 120, by, 1, 33); t += 33; }
                ptr_step(app, 120, by, 0, 33);
                lv_timer_handler();
                st_check(st, ra_ui_bookmark_prompt(ui) == 0 && ra_ui_drawer_open(ui) && ra_ui_bookmark_count(ui) == 1,
                         "probe: a bookmark row released at %d ms asks to remove (prompt %d, open %d)", t + 33,
                         ra_ui_bookmark_prompt(ui), ra_ui_drawer_open(ui));
            }
            ra_ui_set_drawer_open(ui, 0);
            ra_ui_set_bookmarks(ui, keep, n0);
            ra_ui_clear_notice(ui);
            ra_ui_follow(ui);
            advance_ms(st, app, 40);
        }
        /* A full list refuses instead of dropping the oldest. */
        {
            ra_ui_bookmark_t full[RA_UI_MAX_BOOKMARKS], keep[RA_UI_MAX_BOOKMARKS];
            int n0 = ra_ui_bookmark_count(ui);
            memcpy(keep, ra_ui_bookmarks(ui), sizeof(ra_ui_bookmark_t) * (size_t)n0);
            for(int k = 0; k < RA_UI_MAX_BOOKMARKS; k++) {
                memset(&full[k], 0, sizeof(full[k]));
                full[k].chapter = 9; full[k].sentence = (int16_t)k; full[k].ms = 1000 * k;
                snprintf(full[k].snippet, sizeof(full[k].snippet), "mark %d", k);
            }
            ra_ui_set_bookmarks(ui, full, RA_UI_MAX_BOOKMARKS);
            ra_ui_on_hold_sentence(ui, 0);
            st_check(st, ra_ui_bookmark_count(ui) == RA_UI_MAX_BOOKMARKS && ra_ui_bookmarks(ui)[0].sentence == 0 &&
                         ra_ui_bookmarks(ui)[0].chapter == 9 && strcmp(ra_ui_notice_text(ui), "Bookmarks full") == 0,
                     "probe: a 17th bookmark is refused with 'Bookmarks full' (notice '%s')", ra_ui_notice_text(ui));
            ra_ui_set_bookmarks(ui, keep, n0);
            ra_ui_clear_notice(ui);
            advance_ms(st, app, 40);
        }
    }

    /* Settings (feedback 5, components.md 4): each setting is a heading on
     * its own line, then a full-width segmented control (16..224) under it;
     * segments split the track evenly, 32 tall in the 36 px track (44 to the
     * finger), groups 76 px apart. */
    {
        static const int groups[][5] = {
            { RA_UI_BTN_SET_LIGHT, RA_UI_BTN_SET_DARK, RA_UI_BTN_SET_AUTO, -1, -1 },
            { RA_UI_BTN_SET_ACCENT_BLUE, RA_UI_BTN_SET_ACCENT_TEAL, RA_UI_BTN_SET_ACCENT_INDIGO, -1, -1 },
            { RA_UI_BTN_SET_FONT_VIBES, RA_UI_BTN_SET_FONT_INTER, -1, -1, -1 },
            { RA_UI_BTN_SET_SPEED_HALF, RA_UI_BTN_SET_SPEED_1X, RA_UI_BTN_SET_SPEED_2X, -1, -1 },
            { RA_UI_BTN_SET_SLEEP_OFF, RA_UI_BTN_SET_SLEEP_15, RA_UI_BTN_SET_SLEEP_30, RA_UI_BTN_SET_SLEEP_60, -1 },
            { RA_UI_BTN_SET_FIG_ON, RA_UI_BTN_SET_FIG_OFF, -1, -1, -1 },
            { RA_UI_BTN_SET_TRANS_SLIDE, RA_UI_BTN_SET_TRANS_INSTANT, -1, -1, -1 },
            { RA_UI_BTN_SET_WORDS_ON, RA_UI_BTN_SET_WORDS_OFF, -1, -1, -1 },
        };
        ra_ui_set_settings_open(ui, 1);
        advance_ms(st, app, 40);
        lv_obj_update_layout(lv_screen_active());
        int bad = 0, want[sizeof(groups) / sizeof(groups[0])];
        (void)want;
        int32_t prev_y = -1000;
        int seg_prev_x2 = 18;
        for(unsigned g = 0; g < sizeof(groups) / sizeof(groups[0]); g++) {
            int n = 0;
            while(n < 5 && groups[g][n] >= 0) n++;
            int32_t gy = -1;
            for(int k = 0; k < n; k++) {
                lv_obj_t *b = ra_ui_button(ui, groups[g][k]);
                lv_area_t a = { 0 };
                if(b) lv_obj_get_coords(b, &a);
                /* Even split when every label fits its even share; else
                 * the segments are measured (F13: no clipped label). Either
                 * way they tile the track and each label fits whole. */
                int x1 = k == 0 ? 18 : seg_prev_x2, x2 = 18 + 204 * (k + 1) / n;
                int lw = 0;
                for(uint32_t c = 0; b && c < lv_obj_get_child_count(b); c++) {
                    lv_obj_t *ch = lv_obj_get_child(b, (int32_t)c);
                    if(lv_obj_check_type(ch, &lv_label_class))
                        lw = ra_w_text_w(lv_label_get_text(ch), lv_obj_get_style_text_font(ch, 0));
                }
                if(b && a.x2 + 1 != x2) x2 = a.x2 + 1;   /* measured: tiles and fits, checked below */
                if(k == n - 1) x2 = 222;
                seg_prev_x2 = x2;
                if(k == 0) gy = a.y1;
                if(!st_check(st, b && a.x1 == x1 && a.x2 + 1 == x2 && lv_area_get_height(&a) == 32 && a.y1 == gy &&
                                 lw <= lv_area_get_width(&a) - 4 && lv_area_get_width(&a) >= 32 &&
                                 ra_comp_is_segment(b) && b->spec_attr && b->spec_attr->ext_click_pad == 6,
                             "Settings group %u segment %d spans %d..%d x 32 under its heading (got %d..%d x %d at y %d)", g, k,
                             x1, x2, b ? (int)a.x1 : -1, b ? (int)a.x2 + 1 : -1, b ? (int)lv_area_get_height(&a) : 0,
                             b ? (int)a.y1 : -1)) bad++;
            }
            if(!st_check(st, g == 0 || gy - prev_y == RA_COMP_SEG_PITCH, "Settings groups %d px apart (got %d)",
                         RA_COMP_SEG_PITCH, (int)(gy - prev_y))) bad++;
            prev_y = gy;
        }
        st_out(st, "    Settings: 8 headed full-width groups, %d off the spec", bad);

        /* MISFIRE: a drift that goes out 30 px and comes back before the
         * release is a drift, not a tap: Dark is not chosen (no full-screen
         * restyle while narrating). */
        if(!app_state(app)->playing) ra_ui_on_play_pause(ui);
        advance_ms(st, app, 40);
        lv_obj_t *dk = ra_ui_button(ui, RA_UI_BTN_SET_DARK);
        lv_area_t a;
        lv_obj_get_coords(dk, &a);
        int cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
        int th0 = ra_ui_settings(ui)->theme;
        static const int path[] = { 10, 20, 30, 15, 2 };
        ptr_step(app, cx - 15, cy, 1, 0);
        for(int k = 0; k < 4; k++) ptr_step(app, cx - 15 + path[k], cy, 1, 20);
        ptr_step(app, cx - 15 + path[4], cy, 0, 20);
        lv_timer_handler();
        advance_ms(st, app, 40);
        st_check(st, ra_ui_settings(ui)->theme == th0 && ra_theme_get() == RA_THEME_LIGHT,
                 "misfire: an out-and-back drift on Dark (30 px out, released 2 px from the press) chooses nothing (theme %d -> %d)",
                 th0, ra_ui_settings(ui)->theme);
        /* A 15 px out-and-back in three reads: nothing either. */
        ptr_step(app, cx, cy, 1, 0);
        ptr_step(app, cx + 15, cy, 1, 20);
        ptr_step(app, cx + 1, cy, 0, 20);
        lv_timer_handler();
        advance_ms(st, app, 40);
        st_check(st, ra_ui_settings(ui)->theme == th0, "misfire: a 15 px out-and-back on Dark chooses nothing");
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 100);
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 40);
    }

    for(int theme = 0; theme < RA_THEME_COUNT; theme++) {
        const char *tn = ra_theme_name(theme);
        ra_ui_choose_setting(ui, RA_UI_SET_THEME, theme);
        lv_timer_handler();
        for(int fam = 0; fam < 2; fam++) {
            ra_ui_choose_setting(ui, RA_UI_SET_FONT, fam);
            advance_ms(st, app, 40);
            char what[64];
            int labels = 0, miss = 0;
            /* Reader, Contents, Settings: glyphs and fit (16.4, 16.5). */
            snprintf(what, sizeof(what), "reader %s %s", tn, fam ? "inter" : "vibes");
            miss += pol_glyphs(st, ra_ui_root(ui), what, &labels);
            pol_fits(st, ra_ui_root(ui), what);
            ra_ui_set_drawer_open(ui, 1);
            lv_timer_handler();
            snprintf(what, sizeof(what), "Contents %s %s", tn, fam ? "inter" : "vibes");
            pol_fits(st, ra_ui_root(ui), what);
            ra_ui_set_drawer_open(ui, 0);
            ra_ui_set_settings_open(ui, 1);
            lv_timer_handler();
            snprintf(what, sizeof(what), "Settings %s %s", tn, fam ? "inter" : "vibes");
            pol_fits(st, ra_ui_root(ui), what);
            ra_ui_set_settings_open(ui, 0);
            lv_timer_handler();
            st_check(st, miss == 0, "glyph coverage %s %s: %d labels, %d missing glyphs", tn, fam ? "inter" : "vibes", labels, miss);
            pol_reader_matrix(st, app, tn, fam ? "inter" : "");
        }
        ra_ui_choose_setting(ui, RA_UI_SET_FONT, RA_FONT_VIBES);
        advance_ms(st, app, 40);
        ra_ui_set_settings_open(ui, 1);
        advance_ms(st, app, 40);
        {
            char nm[96];
            snprintf(nm, sizeof(nm), "78_settings_open_%s", tn);
            st_shot(st, app, nm);
            lv_obj_t *seg = ra_ui_button(ui, RA_UI_BTN_SET_SPEED_2X);
            if(seg != NULL) {
                lv_area_t a;
                lv_obj_get_coords(seg, &a);
                snprintf(nm, sizeof(nm), "78_settings_pressed_segment_%s", tn);
                pol_pressed_shot(st, app, (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2, nm);
            }
        }
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 40);
        ra_ui_choose_setting(ui, RA_UI_SET_FONT, RA_FONT_VIBES);
        advance_ms(st, app, 40);

        /* 16.1 hit-scan and 16.3 targets per screen. */
        char what[64];
        snprintf(what, sizeof(what), "reader %s", tn);
        pol_targets(st, ra_ui_root(ui), what);
        /* Every page of every chapter, in both book fonts (Inter pages are
         * laid out differently and had the smallest next-page zones). */
        for(int fam = 0; fam < 2; fam++) {
            ra_ui_choose_setting(ui, RA_UI_SET_FONT, fam ? RA_FONT_INTER : RA_FONT_VIBES);
            advance_ms(st, app, 40);
            const ra_manifest_t *mf = app_manifest(app);
            int chs = mf ? mf->chapter_count : 1;
            for(int c = 0; c < chs; c++) {
                if(app_chapter_index(app) != c) { app_switch_chapter(app, c); ui = ui_of(app); advance_ms(st, app, 40); }
                const ra_chapter_t *cc = ch_of(app);
                int np = cc ? cc->page_count : 0;
                for(int k = 0; k < np + 2; k++) ra_ui_browse(ui, -1);
                int form0 = -1;
                for(int pg = 0; pg < np; pg++) {
                    advance_ms(st, app, 20);
                    /* F12: the top bar label keeps one form for the whole
                     * chapter and fits MENU_TEXT_W (80); one-digit chapters
                     * always read "Ch N · P%". */
                    {
                        const char *pt = ra_ui_position_text(ui);
                        int form = strncmp(pt, "Ch ", 3) == 0 ? 0 : strstr(pt, " \xC2\xB7 ") ? 1 : 2;
                        if(form0 < 0) form0 = form;
                        st_check(st, form == form0 && ra_w_text_w(pt, RA_W_FONT_UI) <= 80 && strchr(pt, '%') &&
                                     (c >= 9 || form <= 1),
                                 "%s %s ch%d p%d: top bar label '%s' keeps the chapter's form %d (is %d, %d px)", tn,
                                 fam ? "inter" : "vibes", c + 1, pg + 1, pt, form0, form, ra_w_text_w(pt, RA_W_FONT_UI));
                    }
                    char cw[64];
                    snprintf(cw, sizeof(cw), "column %s %s ch%d p%d", tn, fam ? "inter" : "vibes", c + 1, pg + 1);
                    pol_column_scan(st, ui, cw);
                    ra_ui_browse(ui, +1);
                }
            }
            if(app_chapter_index(app) != 0) { app_switch_chapter(app, 0); ui = ui_of(app); }
            mock_backend_reanchor(app_backend(app), 0);
            app_poll_now(app);
            ra_ui_follow(ui);
            advance_ms(st, app, 40);
        }
        ra_ui_choose_setting(ui, RA_UI_SET_FONT, RA_FONT_VIBES);
        advance_ms(st, app, 40);
        ra_ui_set_drawer_open(ui, 1);
        lv_timer_handler();
        snprintf(what, sizeof(what), "Contents %s", tn);
        pol_hit_scan(st, pol_panel_of(ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), ra_ui_root(ui)), what);
        pol_targets(st, pol_panel_of(ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE), ra_ui_root(ui)), what);
        ra_ui_set_drawer_open(ui, 0);
        ra_ui_set_settings_open(ui, 1);
        lv_timer_handler();
        snprintf(what, sizeof(what), "Settings %s", tn);
        pol_hit_scan(st, pol_panel_of(ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE), ra_ui_root(ui)), what);
        pol_targets(st, pol_panel_of(ra_ui_button(ui, RA_UI_BTN_SETTINGS_DONE), ra_ui_root(ui)), what);
        ra_ui_set_settings_open(ui, 0);
        lv_timer_handler();

        /* 16.5 + 16.7 per strip state: fits its slot, then no invalidation
         * over an idle paused second. */
        static const char *const sn[8] = { "", "error", "notice", "back_to", "browsing", "resumed", "book_end", "following" };
        static const int want_state[7] = { RA_UI_STRIP_ERROR, RA_UI_STRIP_NOTICE, RA_UI_STRIP_BROWSING,
                                           RA_UI_STRIP_BACK_TO, RA_UI_STRIP_RESUMED, RA_UI_STRIP_BOOK_END,
                                           RA_UI_STRIP_FOLLOWING };
        for(int k = 0; k < 7; k++) {
            ra_ui_follow(ui);
            advance_ms(st, app, 40);
            if(k == 0) ra_ui_set_error(ui, "Could not load", "Try it from Contents");
            if(k == 1) ra_ui_set_notice(ui, "Bookmark added");
            if(k == 2) { ra_ui_browse(ui, +1); advance_ms(st, app, 40); }
            if(k == 3) {
                /* Back to where I was: a jump (browse, then rejoin by a jump). */
                ra_ui_browse(ui, +1);
                advance_ms(st, app, 40);
                ra_ui_follow(ui);
                ra_ui_mark_jump(ui, app_chapter_index(app), app_state(app)->media_ms);
            }
            if(k == 4) {
                pol_seek_second_sentence(st, app);
                ra_ui_show_resumed(ui);
            }
            if(k == 5) {
                /* Book end: the last chapter, narrated through its last
                 * sentence (the page follows) to its end. */
                const ra_manifest_t *mf = app_manifest(app);
                int last = mf ? mf->chapter_count - 1 : 0;
                if(app_chapter_index(app) != last) app_switch_chapter(app, last);
                ui = ui_of(app);
                const ra_chapter_t *lc = ch_of(app);
                int lcue = -1;
                for(int s = lc ? lc->sentence_count - 1 : -1; s >= 0 && lcue < 0; s--) lcue = lc->sentence_cue[s];
                if(lcue >= 0) {
                    mock_backend_reanchor(app_backend(app), (int32_t)lc->cues[lcue].start_ms);
                    app_poll_now(app);
                    ra_ui_follow(ui);
                    advance_ms(st, app, 40);
                }
                mock_backend_reanchor(app_backend(app), mock_backend_duration(app_backend(app)));
                app_poll_now(app);
                ui_settle(st, app);
                st_check(st, lc && ra_ui_scroll_y(ui) == ra_ui_scroll_max(ui),
                         "book end: 'The end' shows over the column's end (scroll %d of %d)", (int)ra_ui_scroll_y(ui),
                         (int)ra_ui_scroll_max(ui));
            }
            advance_ms(st, app, 100);
            int s = ra_ui_strip_state(ui);
            st_check(st, s == want_state[k], "strip loop %d shows state %d (want %d)", k, s, want_state[k]);
            snprintf(what, sizeof(what), "strip %s %s", sn[s >= 0 && s < 8 ? s : 0], tn);
            pol_fits(st, ra_ui_root(ui), what);
            int areas = pol_idle_areas(st, app, 1000);
            st_check(st, areas == 0, "16.7 idle: %s invalidates %d areas over 1 s paused", what, areas);
            char shot[80];
            snprintf(shot, sizeof(shot), "75_strip_%d_%s_%s", s, sn[s >= 0 && s < 8 ? s : 0], tn);
            st_shot(st, app, shot);       /* before the error is cleared */
            if(k == 0) {
                ra_ui_clear_notice(ui);
                ra_ui_set_error(ui, NULL, NULL);
                advance_ms(st, app, 40);
            }
            if(k == 1 || k == 4) advance_ms(st, app, 3000);
            if(k == 3) advance_ms(st, app, 5200);
            if(k == 5) {
                app_switch_chapter(app, 0);
                ui = ui_of(app);
                mock_backend_reanchor(app_backend(app), 0);
                app_poll_now(app);
                ra_ui_follow(ui);
                advance_ms(st, app, 100);
            }
        }

        /* Playing: one strip label a second, no animation. */
        ra_ui_follow(ui);
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 300);
        st_check(st, lv_anim_count_running() == 0, "no lv_anim while playing (%s): %d", tn, (int)lv_anim_count_running());
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 100);
    }

    /* S1 (from the removed on-demand chrome step): 0 LVGL sets per idle
     * poll paused, with Contents open, and few while playing. */
    ra_ui_choose_setting(ui, RA_UI_SET_THEME, 0);
    ra_ui_follow(ui);
    advance_ms(st, app, 100);
    ra_ui_reset_counters(ui);
    advance_ms(st, app, 1000);
    uint32_t idle_refr = ra_ui_refresh_count(ui), idle_sets = ra_ui_lv_set_count(ui);
    st_check(st, idle_refr >= 9 && idle_sets == 0, "S1: paused idle polls must do 0 LVGL sets (sets=%u over %u refreshes)",
             (unsigned)idle_sets, (unsigned)idle_refr);
    ra_ui_set_drawer_open(ui, 1);
    advance_ms(st, app, 100);
    ra_ui_reset_counters(ui);
    advance_ms(st, app, 500);
    st_check(st, ra_ui_lv_set_count(ui) == 0, "S1: idle polls with Contents open must do 0 LVGL sets (sets=%u)",
             (unsigned)ra_ui_lv_set_count(ui));
    ra_ui_set_drawer_open(ui, 0);
    ra_ui_on_play_pause(ui);
    advance_ms(st, app, 300);
    ra_ui_reset_counters(ui);
    advance_ms(st, app, 1000);
    uint32_t play_refr = ra_ui_refresh_count(ui), play_sets = ra_ui_lv_set_count(ui);
    st_check(st, play_refr >= 9 && play_sets <= 2u * play_refr, "S1: playing polls must do few LVGL sets (sets=%u over %u refreshes)",
             (unsigned)play_sets, (unsigned)play_refr);
    ra_ui_on_play_pause(ui);
    lv_timer_handler();

    /* Rules 1 and 4: narration turning the page under Contents or Settings
     * redraws nothing beneath the panel; the current-mark bar stays hidden
     * (it was shown, moved and hidden again under the open panel). */
    for(int pn = 0; pn < 2; pn++) {
        const char *pname = pn ? "Settings" : "Contents";
        /* 1 s before the first narrated sentence of page 2. */
        const ra_chapter_t *pc = ch_of(app);
        int32_t turn_ms = 9000;
        if(pc && st_turn_ms(pc, 1) > 1000) turn_ms = st_turn_ms(pc, 1) - 1000;
        mock_backend_reanchor(app_backend(app), turn_ms);
        app_poll_now(app);
        ra_ui_follow(ui);
        advance_ms(st, app, 40);
        ui_settle(st, app);
        int page0 = app_state(app)->active_sentence, cpage0 = app_state(app)->page;
        if(pn) ra_ui_set_settings_open(ui, 1);
        else ra_ui_set_drawer_open(ui, 1);
        advance_ms(st, app, 100);
        ra_ui_on_play_pause(ui);
        lv_refr_now(NULL);
        memset(&s_inv, 0, sizeof(s_inv));
        s_inv.on = 1;
        advance_ms(st, app, 1200);    /* 200 ms past the turn: still narrating */
        s_inv.on = 0;
        ra_ui_on_play_pause(ui);
        int page1 = app_state(app)->active_sentence, cpage1 = app_state(app)->page;
        /* Paragraph flow: the turn can fall inside a sentence (its page
         * share), so the page or the sentence moves on. */
        st_check(st, (page1 != page0 || cpage1 != cpage0) && !ra_ui_scroll_moving(ui),
                 "rule 4: narration moves on under %s, nothing glides (sentence %d -> %d, page %d -> %d)", pname, page0, page1,
                 cpage0 + 1, cpage1 + 1);
        st_check(st, s_inv.bar == 0, "rule 4: a page turn under %s invalidates the mark bar %d times (want 0)", pname, s_inv.bar);
        if(pn) ra_ui_set_settings_open(ui, 0);
        else ra_ui_set_drawer_open(ui, 0);
        advance_ms(st, app, 100);
        st_check(st, ra_ui_highlighted_sentence(ui) >= 0, "closing %s shows the highlight again", pname);
    }
    mock_backend_reanchor(app_backend(app), 0);
    app_poll_now(app);
    ra_ui_follow(ui);
    advance_ms(st, app, 40);

    lv_display_remove_event_cb_with_user_data(lv_display_get_default(), ep_invalidate_cb, NULL);
    ptr_detach();
    st_step_end(st, id, fb, app, "hit-scan, probes, targets, glyphs, fit and idle checked in both themes; S1 paused sets=%u",
                (unsigned)idle_sets);
    app_destroy(app);
    pol_library_matrix(st, base);
}


/* ========================================================================
 * Step 25: section 13/14 press rules that the review found broken: column
 * taps beside the text and swipes across an auto-turn, holds and drifts on the Library gear
 * and the figure viewer's buttons, the viewer's edge swipe, and no animated
 * scroll back from a Library fling while narration plays.
 * ======================================================================== */

/* One finger, LVGL timers running between reads as on the device. With a
 * reader, returns 1 when its page changed while the finger was down. */
static int pr_drag_ui(app_t *app, ra_ui_t *ui, const int (*pts)[2], int n, int ms)
{
    int p0 = ui ? ra_ui_built_page(ui) : 0;
    for(int i = 0; i < n; i++) {
        ptr_step(app, pts[i][0], pts[i][1], 1, i ? ms : 0);
        lv_timer_handler();
    }
    int turned = ui ? ra_ui_built_page(ui) != p0 : 0;
    ptr_step(app, pts[n - 1][0], pts[n - 1][1], 0, ms);
    lv_timer_handler();
    return turned;
}

static void pr_drag(app_t *app, const int (*pts)[2], int n, int ms)
{
    pr_drag_ui(app, NULL, pts, n, ms);
}

static void pr_hold(app_t *app, int x, int y, int ms)
{
    ptr_step(app, x, y, 1, 0);
    lv_timer_handler();
    for(int t = 0; t < ms; t += 35) {
        ptr_step(app, x, y, 1, 35);
        lv_timer_handler();
    }
    ptr_step(app, x, y, 0, 10);
    lv_timer_handler();
}

/* Press at (x, y), go dx px out over three reads, come back 2 px from the
 * press, release: travel 30 px, released inside the slop. */
static void pr_drift(app_t *app, int x, int y, int dx, int dy)
{
    const int pts[5][2] = { { x, y }, { x + dx / 2, y + dy / 2 }, { x + dx, y + dy }, { x + dx / 2, y + dy / 2 }, { x + 2, y } };
    pr_drag(app, pts, 5, 20);
}

static void pr_auto_turn(st_t *st, const app_opts_t *base)
{
    char root[1400], cmd[3200];
    snprintf(root, sizeof(root), "%s/press-rules", st->sandbox);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    app_opts_t ao = *base;
    ao.fresh = 1;
    ao.start_playing = 0;
    snprintf(cmd, sizeof(cmd), "%s/state.pos", root);
    ao.state_path = cmd;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "press-rules app failed: %s", err)) return;
    lv_timer_handler();
    ptr_attach();
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    /* F12: narration moving on while a finger is on the text never moves the
     * text under it: follow waits for the release, the press acts on what
     * was under the finger (a tap seeks it, a sideways swipe does nothing),
     * then the column glides to the spoken sentence. */
    if(ui != NULL && ch != NULL) {
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 40);
        static const struct { const char *what; int pts[8][2]; int n, ms, tap; } g[] = {
            { "a 100 ms tap beside the text (x 230)", { { 230, 200 }, { 230, 200 }, { 230, 200 }, { 230, 200 } }, 4, 33, 1 },
            { "a 300 ms tap beside the text (x 8)", { { 8, 200 }, { 8, 200 }, { 8, 200 }, { 8, 200 } }, 4, 100, 1 },
            { "a 400 ms swipe left", { { 200, 200 }, { 186, 200 }, { 171, 200 }, { 157, 200 }, { 143, 200 }, { 129, 200 },
                                        { 114, 200 }, { 100, 200 } }, 8, 57, 0 },
        };
        int tested = 0;
        for(int k = 0; k < (int)(sizeof(g) / sizeof(g[0])); k++) {
            mock_backend_reanchor(app_backend(app), 0);
            app_poll_now(app);
            ra_ui_follow(ui);
            ui_settle(st, app);
            int32_t y0 = ra_ui_scroll_y(ui);
            /* A narrated sentence on screen below the upper third: when
             * narration reaches it, follow wants to move the column. */
            int target = -1;
            for(int s = 1; s < ch->sentence_count && target < 0; s++) {
                int32_t top = ra_ui_row_top(ui, s) - y0;
                if(ch->sentence_cue[s] >= 0 && top > RA_UI_FOLLOW_ZONE + 20 && top + ra_ui_row_height(ui, s) <= RA_UI_TEXT_COL_H)
                    target = s;
            }
            if(!st_check(st, target >= 0, "fixture: a narrated sentence low on the first screen")) break;
            int pressed = ra_ui_column_hit(ui, g[k].pts[0][1]);
            int32_t seeks = mock_backend_seek_count(app_backend(app));
            int moved = 0;
            ptr_step(app, g[k].pts[0][0], g[k].pts[0][1], 1, 0);
            lv_timer_handler();
            mock_backend_reanchor(app_backend(app), (int32_t)ch->cues[ch->sentence_cue[target]].start_ms + 20);
            app_poll_now(app);
            for(int i = 1; i < g[k].n; i++) {
                ptr_step(app, g[k].pts[i][0], g[k].pts[i][1], 1, g[k].ms);
                lv_timer_handler();
                if(ra_ui_scroll_y(ui) != y0) moved++;
            }
            int follow_under = app_state(app)->follow;
            ptr_step(app, g[k].pts[g[k].n - 1][0], g[k].pts[g[k].n - 1][1], 0, 10);
            lv_timer_handler();
            advance_ms(st, app, 300);         /* the next polls follow */
            ui_settle(st, app);
            const ra_state_t *s = app_state(app);
            tested++;
            st_check(st, moved == 0 && follow_under == 1, "misfire: %s while narration moves on: the text stays under the finger (%d reads moved)",
                     g[k].what, moved);
            if(g[k].tap)
                st_check(st, pressed >= 0 && mock_backend_seek_count(app_backend(app)) == seeks + 1 && s->active_sentence == pressed &&
                             ra_ui_row_in_view(ui, pressed),
                         "%s seeks the sentence that was under it (%d, active %d, seeks %d -> %d)", g[k].what, pressed,
                         (int)s->active_sentence, (int)seeks, (int)mock_backend_seek_count(app_backend(app)));
            else
                st_check(st, mock_backend_seek_count(app_backend(app)) == seeks && s->follow == 1 &&
                             (ra_ui_row_top(ui, s->active_sentence) - ra_ui_scroll_y(ui) <= RA_UI_FOLLOW_ZONE ||
                              ra_ui_scroll_y(ui) == ra_ui_scroll_max(ui)),
                         "%s does nothing, then the column follows narration (active %d top %d, view %d)", g[k].what,
                         (int)s->active_sentence, (int)ra_ui_row_top(ui, s->active_sentence), (int)ra_ui_scroll_y(ui));
        }
        st_check(st, tested == 3, "three presses while narration moved on (%d)", tested);
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 40);
    }
    ptr_detach();
    app_destroy(app);
}

/* At Fit on the viewer body: a still hold then a quick tap is no double tap,
 * and two taps that each wobble 8 px (inside the 10 px tap slop) are one. */
static void pr_figure_taps(st_t *st, app_t *app, ra_figure_t *fig, const char *mode)
{
    int fit = ra_figure_fit_zoom(fig);
    advance_ms(st, app, 400);
    pr_hold(app, 120, 200, 700);
    advance_ms(st, app, 60);
    ptr_tap(app, 120, 200);
    advance_ms(st, app, 40);
    st_check(st, ra_figure_zoom(fig) == fit, "misfire: a 700 ms hold then a quick tap zooms nothing (%s, %d -> %d)", mode, fit,
             ra_figure_zoom(fig));
    ra_figure_fit(fig);
    advance_ms(st, app, 400);
    for(int k = 0; k < 2; k++) {
        ptr_step(app, 120, 200, 1, 0);
        ptr_step(app, 124, 204, 1, 16);
        ptr_step(app, 128, 200, 1, 16);
        ptr_step(app, 128, 200, 0, 16);
        lv_timer_handler();
        if(k == 0) advance_ms(st, app, 60);
    }
    advance_ms(st, app, 40);
    st_check(st, ra_figure_zoom(fig) == 2 * fit, "a double tap with 8 px jitter zooms Fit to 2x (%s, got %d)", mode,
             ra_figure_zoom(fig));
    ra_figure_fit(fig);                 /* no Fit button: pinch out or double tap */
    advance_ms(st, app, 40);
    st_check(st, ra_figure_zoom(fig) == fit, "Fit after the jittery double tap (%s)", mode);
}

static void pr_figure(st_t *st, const app_opts_t *base)
{
    if(st->o->figures_package_dir == NULL || access(st->o->figures_package_dir, F_OK) != 0) {
        st_check(st, 0, "figures fixture missing for the viewer press rules");
        return;
    }
    char root[1400], books[1500], statedir[1500], cmd[3400];
    snprintf(root, sizeof(root), "%s/press-fig", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -RL '%s' '%s/'", st->o->figures_package_dir, books);
    st_check(st, system(cmd) == 0, "could not stage the figures package under %s", books);
    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_LIGHT;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "figures press app failed: %s", err)) return;
    lv_timer_handler();
    ptr_attach();
    do_click(st, app_library_row(app, 0), "open illustrated book");
    lv_timer_handler();
    ra_figure_t *fig = NULL;
#define PR_OPEN(what) do { \
        fg_open_marker(st, app, what); \
        fg_wait_loaded(st, app, 2000); \
        advance_ms(st, app, 40); \
        fig = app_figure(app); \
    } while(0)
    PR_OPEN("figure for the press rules");
    if(st_check(st, fig != NULL && ra_figure_dsc(fig) != NULL, "the viewer opens with its figure")) {
        int fit = ra_figure_fit_zoom(fig);
        /* Back: a hold and a drift are not taps. */
        pr_hold(app, 40, 22, 700);
        advance_ms(st, app, 40);
        st_check(st, app_figure(app) == fig, "misfire: a 700 ms hold on the viewer's Back closes nothing");
        if(app_figure(app) != fig) PR_OPEN("figure, after a hold on Back");
        pr_drift(app, 40, 22, 30, 0);
        advance_ms(st, app, 40);
        st_check(st, app_figure(app) == fig, "misfire: a 30 px out-and-back drift on Back closes nothing");
        if(app_figure(app) != fig) PR_OPEN("figure, after a drift on Back");
    }
    if(fig != NULL && ra_figure_dsc(fig) != NULL) {
        int fit = ra_figure_fit_zoom(fig);
        pr_figure_taps(st, app, fig, "paused");
        /* No zoom bar: a hold where Zoom in was zooms nothing; a zoom step
         * (pinch) zooms, and a hold or drift on the zoomed figure keeps it. */
        pr_hold(app, 182, 408, 700);
        advance_ms(st, app, 40);
        st_check(st, ra_figure_zoom(fig) == fit, "misfire: a 700 ms hold at the foot zooms nothing (%d -> %d)", fit,
                 ra_figure_zoom(fig));
        ra_figure_zoom_step(fig, +1);
        advance_ms(st, app, 40);
        int z1 = ra_figure_zoom(fig);
        st_check(st, z1 > fit, "a zoom step zooms (%d -> %d)", fit, z1);
        pr_hold(app, 218, 22, 700);
        advance_ms(st, app, 40);
        st_check(st, ra_figure_zoom(fig) == z1, "misfire: a 700 ms hold at the top right resets nothing (%d -> %d)", z1,
                 ra_figure_zoom(fig));
        /* Zoomed in, the edge drag pans: it never closes. */
        SWIPE_FAST(app, 4, 200, 104, 200);
        advance_ms(st, app, 40);
        st_check(st, app_figure(app) == fig, "zoomed in, a swipe right from the edge pans and closes nothing");
        ra_figure_fit(fig);
        advance_ms(st, app, 40);
        st_check(st, ra_figure_zoom(fig) == fit, "back to Fit (%d)", ra_figure_zoom(fig));
        /* At Fit, a hold then a drag from the edge is no swipe. */
        {
            ptr_step(app, 4, 200, 1, 0);
            for(int t = 0; t < 700; t += 35) ptr_step(app, 4, 200, 1, 35);
            for(int i = 1; i <= 5; i++) ptr_step(app, 4 + 20 * i, 200, 1, 16);
            ptr_step(app, 104, 200, 0, 16);
            lv_timer_handler();
            advance_ms(st, app, 40);
            st_check(st, app_figure(app) == fig, "a hold at the edge then a drag closes nothing");
        }
        /* GAP: at Fit, right from x < 16 with travel >= 60 goes back. */
        st_check(st, ra_figure_edge_swipe_closes(4, 100, 0, 1) && !ra_figure_edge_swipe_closes(4, 59, 0, 1) &&
                         !ra_figure_edge_swipe_closes(16, 100, 0, 1) && !ra_figure_edge_swipe_closes(4, 100, 0, 0) &&
                         !ra_figure_edge_swipe_closes(4, 60, 70, 1),
                 "viewer edge-swipe rule: x < 16, right, travel >= 60, dominant axis, at Fit only");
        SWIPE_FAST(app, 4, 200, 104, 200);
        advance_ms(st, app, 40);
        st_check(st, app_figure(app) == NULL, "gap: a fast swipe right from the edge at Fit closes the viewer (paused)");
    }
    PR_OPEN("figure, slow edge swipe");
    if(fig != NULL) {
        ptr_swipe(app, 4, 200, 104, 200, 40, 10);
        advance_ms(st, app, 40);
        st_check(st, app_figure(app) == NULL, "gap: a slow swipe right from the edge at Fit closes the viewer");
    }
    ra_ui_on_play_pause(ui_of(app));
    advance_ms(st, app, 100);
    PR_OPEN("figure while playing");
    if(fig != NULL) {
        pr_figure_taps(st, app, fig, "playing");
        SWIPE_FAST(app, 4, 200, 104, 200);
        advance_ms(st, app, 40);
        st_check(st, app_figure(app) == NULL && app_state(app)->playing,
                 "gap: the edge swipe closes the viewer while playing, narration continues");
    }
#undef PR_OPEN
    ptr_detach();
    app_destroy(app);
}

static void pr_library(st_t *st, const app_opts_t *base)
{
    char root[1400], books[1500], statedir[1500], cmd[3400], tmp[1800];
    snprintf(root, sizeof(root), "%s/press-lib", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    static const char *ids[4] = { "the-lantern-keeper", "book-two", "book-three", "book-four" };
    static const char *titles[4] = { "\"The Lantern Keeper\"", "\"Book Two\"", "\"Book Three\"", "\"Book Four\"" };
    int ok = 1;
    for(int i = 0; i < 4; i++) {
        snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s/%s'", st->o->package_dir, books, ids[i]);
        ok = ok && system(cmd) == 0;
        if(i == 0) continue;
        snprintf(tmp, sizeof(tmp), "%s/%s/manifest.json", books, ids[i]);
        ok = ok && st_replace_in_file(tmp, "the-lantern-keeper", ids[i]) == 0;
        ok = ok && st_replace_in_file(tmp, "\"The Lantern Keeper\"", titles[i]) == 0;
    }
    if(!st_check(st, ok, "could not stage the 4-book Library")) return;
    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "4-book Library failed: %s", err)) return;
    lv_timer_handler();
    ptr_attach();
    ra_library_t *lib = (ra_library_t *)app_library(app);
    /* Gear: a hold and a drift open nothing; a tap opens Settings. */
    pr_hold(app, 218, 22, 700);
    advance_ms(st, app, 40);
    st_check(st, app_library_in_library(app) && !ra_library_covered(lib), "misfire: a 700 ms hold on the Library gear opens nothing");
    pr_drift(app, 218, 22, -30, 0);
    advance_ms(st, app, 40);
    st_check(st, !ra_library_covered(lib), "misfire: a 30 px out-and-back drift on the Library gear opens nothing");
    /* Rev 3/4: no gear; a pull down from the header opens Settings. */
    ptr_tap(app, 218, 22);
    advance_ms(st, app, 40);
    st_check(st, !ra_library_covered(lib), "a tap where the gear was opens nothing");
    SWIPE_FAST(app, 120, 6, 120, 140);
    advance_ms(st, app, 260);
    ra_setpanel_t *sp = app_library_setpanel(app);
    st_check(st, ra_library_covered(lib) && sp != NULL, "a pull down from the Library header opens Settings");
    if(sp != NULL && ra_library_covered(lib)) do_click(st, ra_setpanel_back(sp), "Settings Back");
    advance_ms(st, app, 40);
    /* Narration playing, then the Library: a fast fling past the end. */
    app_open_library_book(app, 0);
    advance_ms(st, app, 100);
    ra_ui_on_play_pause(ui_of(app));
    advance_ms(st, app, 300);
    app_show_library(app);
    advance_ms(st, app, 200);
    lv_obj_t *r0 = app_library_row(app, 0);
    lv_obj_t *list = r0 ? lv_obj_get_parent(r0) : NULL;
    if(st_check(st, list != NULL && app_state(app)->playing, "Library open over playing narration")) {
        lv_obj_update_layout(list);
        int32_t max = lv_obj_get_scroll_y(list) + lv_obj_get_scroll_bottom(list);
        st_check(st, lv_obj_get_scroll_y(list) == 0 && max > 0, "the 4-book list scrolls (y %d, max %d)",
                 (int)lv_obj_get_scroll_y(list), (int)max);
        int over = 0, anims = 0;
        ptr_step(app, 120, 380, 1, 0);
        for(int i = 1; i <= 6; i++) {
            ptr_step(app, 120, 380 - 30 * i, 1, 16);
            int32_t y = lv_obj_get_scroll_y(list);
            if(y > max && y - max > over) over = y - max;
        }
        ptr_step(app, 120, 200, 0, 16);
        /* Only the shared motion timer may spring the list back. */
        for(int t = 0; t < RA_UI_BOUNCE_MS + 30; t += 10) {
            if(lv_anim_get(list, NULL) != NULL || (t >= 20 && lv_anim_count_running() > 0)) anims++;
            advance_ms(st, app, 10);
        }
        int32_t y = lv_obj_get_scroll_y(list);
        st_check(st, over > 0 && over <= RA_UI_OVERSCROLL_MAX && anims == 0 && y == max,
                 "misfire: a fast fling past the end of the Library stops at the end with no lv_anim while playing "
                 "(%d px past the end, %d ticks animating, y %d of %d)",
                 over, anims, (int)y, (int)max);
        /* And back up past the top. */
        over = anims = 0;
        ptr_step(app, 120, 150, 1, 0);
        for(int i = 1; i <= 6; i++) {
            ptr_step(app, 120, 150 + 40 * i, 1, 16);
            int32_t yy = lv_obj_get_scroll_y(list);
            if(yy < 0 && -yy > over) over = -yy;
        }
        ptr_step(app, 120, 390, 0, 16);
        /* Only the shared motion timer may spring the list back. */
        for(int t = 0; t < RA_UI_BOUNCE_MS + 30; t += 10) {
            if(lv_anim_get(list, NULL) != NULL || (t >= 20 && lv_anim_count_running() > 0)) anims++;
            advance_ms(st, app, 10);
        }
        st_check(st, over > 0 && over <= RA_UI_OVERSCROLL_MAX && anims == 0 && lv_obj_get_scroll_y(list) == 0,
                 "a fast fling past the top stops at the top with no lv_anim (%d px past, %d animating, y %d)", over, anims,
                 (int)lv_obj_get_scroll_y(list));
    }
    ptr_detach();
    app_destroy(app);
}

/* Contents closes on a downward drag only when the list was at its top when
 * the finger went down (section 13): a drag that scrolls the list back to
 * the top never closes it on release. Real LVGL pointer reads. */
static void pr_contents(st_t *st, const app_opts_t *base)
{
    char path[1400];
    snprintf(path, sizeof(path), "%s/press-contents.state", st->sandbox);
    remove(path);
    {
        /* and its bookmarks: a hold now toggles, so ones left by an earlier
         * run were removed here instead of added */
        char bmp[1420];
        snprintf(bmp, sizeof(bmp), "%s.bm", path);
        remove(bmp);
    }
    app_opts_t ao = *base;
    ao.state_path = path;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "contents press app failed: %s", err)) return;
    lv_timer_handler();
    ptr_attach();
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    /* The book's .bm survives app_destroy (and "fresh"): start from none, as a
     * hold on a bookmarked sentence now removes it. */
    if(ui) ra_ui_set_bookmarks(ui, NULL, 0);
    for(int s = 0; ui && ch && s < ch->sentence_count && ra_ui_bookmark_count(ui) < 12; s++) ra_ui_on_hold_sentence(ui, s);
    advance_ms(st, app, 40);
    for(int pass = 0; ui != NULL && pass < 2; pass++) {
        const char *mode = pass ? "playing" : "paused";
        if(pass == 1 && !app_state(app)->playing) ra_ui_on_play_pause(ui);
        advance_ms(st, app, 100);
        ra_ui_set_drawer_open(ui, 1);
        advance_ms(st, app, 40);
        lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE);
        lv_obj_t *list = row ? lv_obj_get_parent(row) : NULL;
        if(!st_check(st, list != NULL, "Contents list found (%s)", mode)) break;
        lv_obj_update_layout(list);
        st_check(st, lv_obj_get_scroll_bottom(list) > 60, "Contents list scrolls with %d bookmarks (%s, bottom %d)",
                 ra_ui_bookmark_count(ui), mode, (int)lv_obj_get_scroll_bottom(list));
        /* Fast and slow: a downward drag that scrolls the list to its top. */
        for(int speed = 0; speed < 2; speed++) {
            lv_obj_scroll_to_y(list, 60, LV_ANIM_OFF);
            lv_obj_update_layout(list);
            int y0 = (int)lv_obj_get_scroll_y(list);
            if(speed == 0) SWIPE_FAST(app, 120, 180, 120, 300);
            else ptr_swipe(app, 120, 180, 120, 300, 30, 8);
            advance_ms(st, app, 40);
            st_check(st, ra_ui_drawer_open(ui), "misfire: a %s downward drag that scrolls Contents %d -> %d px keeps it open (%s)",
                     speed ? "slow" : "fast", y0, (int)lv_obj_get_scroll_y(list), mode);
            if(!ra_ui_drawer_open(ui)) { ra_ui_set_drawer_open(ui, 1); advance_ms(st, app, 40); }
        }
        /* At the top when pressed: the same drag closes it. */
        lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
        advance_ms(st, app, 40);
        SWIPE_FAST(app, 120, 180, 120, 300);
        advance_ms(st, app, 40);
        st_check(st, !ra_ui_drawer_open(ui), "a downward swipe with Contents at its top closes it (%s)", mode);
        if(pass == 1) st_check(st, app_state(app)->playing, "narration continues through the Contents swipes");
        if(ra_ui_drawer_open(ui)) ra_ui_set_drawer_open(ui, 0);
        advance_ms(st, app, 40);
    }
    ptr_detach();
    app_destroy(app);
}

static void step_press_rules(st_t *st, const app_opts_t *base)
{
    const char *id = "25";
    int fb = st_step_begin(st, id, "press rules: auto-turn under the finger, gear and viewer holds/drifts, viewer edge swipe, no fling animation");
    pr_auto_turn(st, base);
    pr_library(st, base);
    pr_figure(st, base);
    pr_contents(st, base);
    st_step_end(st, id, fb, NULL, "seek: none");
}

/* ========================================================================
 *  Phase Q: F11 interactive transitions (ra_transition.c)
 *
 *  Real LVGL pointer drags for all three edges (Library, Contents,
 *  Settings): a partial drag that springs back, a release past 1/3 that
 *  completes, a fling, an allocation failure that falls back to the instant
 *  switch, a low audio lead that snaps (mid-drag and mid-settle) or refuses,
 *  the Slide / Instant setting, mid-drag goldens in light and dark checked
 *  pixel by pixel against the screens at rest, and the render cost per
 *  overlay frame on this machine.
 * ======================================================================== */

static int32_t s_tr_lead = -1;
static int32_t tr_test_lead(void) { return s_tr_lead; }
static void *tr_fail_alloc(uint32_t n) { (void)n; return NULL; }
static uint32_t tr_real_us(void) { return (uint32_t)mono_us(); }

typedef struct {
    int kind;
    const char *name;
    int x0, y0, dx, dy;    /* press point, unit direction toward the destination */
} tr_edge_t;

static const tr_edge_t k_tr_edges[3] = {
    { RA_TR_LIBRARY,  "library",  4,   200,         1,  0 },
    { RA_TR_SHEET,    "drawer",   120, RA_UI_H - 6, 0, -1 },
    { RA_TR_SETTINGS, "settings", 130, 6,           0,  1 },
};

/* Press and move travel px toward the destination in n reads ms apart,
 * LVGL timers running between reads as on the device (the finger stays
 * down). */
static void tr_press_move(app_t *app, const tr_edge_t *e, int travel, int n, int ms)
{
    ptr_step(app, e->x0, e->y0, 1, 0);
    lv_timer_handler();
    for(int i = 1; i <= n; i++) {
        int t = travel * i / n;
        ptr_step(app, e->x0 + e->dx * t, e->y0 + e->dy * t, 1, ms);
        lv_timer_handler();
    }
}

/* Hold still for ms (reads every 16 ms), then lift. */
static void tr_hold_release(app_t *app, const tr_edge_t *e, int travel, int hold_ms)
{
    int x = e->x0 + e->dx * travel, y = e->y0 + e->dy * travel;
    for(int t = 0; t < hold_ms; t += 16) {
        ptr_step(app, x, y, 1, 16);
        lv_timer_handler();
    }
    ptr_step(app, x, y, 0, 16);
    lv_timer_handler();
}

static int tr_dest_open(app_t *app, int kind)
{
    ra_ui_t *ui = ui_of(app);
    if(kind == RA_TR_LIBRARY) return app_library_in_library(app) && (ui == NULL || lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN));
    if(ui == NULL) return 0;
    if(kind == RA_TR_SHEET) return ra_ui_sheet_open(ui);
    return kind == RA_TR_CONTENTS ? ra_ui_drawer_open(ui) : ra_ui_settings_open(ui);
}

/* Back to the reader with nothing open. */
static ra_ui_t *tr_back_to_reader(st_t *st, app_t *app)
{
    advance_ms(st, app, 260);
    ra_ui_t *ui = ui_of(app);
    if(app_library_in_library(app) && (ui == NULL || lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN))) {
        sw_open_book(st, app);
        advance_ms(st, app, 260);   /* F11b: the open slide settles */
        ui = ui_of(app);
    }
    if(ui && ra_ui_drawer_open(ui)) ra_ui_set_drawer_open(ui, 0);
    if(ui && ra_ui_settings_open(ui)) ra_ui_set_settings_open(ui, 0);
    if(ui && ra_ui_sheet_open(ui)) ra_ui_set_sheet_open(ui, 0);
    advance_ms(st, app, 60);
    return ui_of(app);
}

static int tr_timer_count(void)
{
    int n = 0;
    for(lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) n++;
    return n;
}

static int tr_lum(uint32_t c) { return (int)(((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 6 + (c & 255)) / 10; }

/* The mid-drag frame against the two screens at rest: the moving screen is
 * the reader shifted by d, the destination is shifted by its parallax and
 * dimmed, the shadow darkens next to the edge. Returns failures. */
static int tr_check_frame(st_t *st, const char *mid, const char *rest, const char *dest, int kind, int d,
                          const char *what)
{
    int D = ra_trans_distance(kind), lag = (D - d) / RA_TR_PARALLAX_DIV;
    int dim = RA_TR_DIM_MAX_OPA * (D - d) / D;
    int bad = 0, n_mov = 0, n_dst = 0;
    if(kind == RA_TR_SHEET) {
        /* Rev 4 drawer: the page stays put and dims as the sheet rises; the
         * sheet shows its rows from its rest top (pixel-exact in
         * test-transition; here against the screens at rest, away from the
         * profile and the rounded corners). */
        int top = ra_trans_sheet_top(), T = RA_UI_H - d, dm = RA_TR_DIM_MAX_OPA * d / D;
        for(int i = 0; i < 7; i++) for(int j = 0; j < 9; j++) {
            int x = 8 + i * 37, y = 10 + j * 51;
            if(x >= RA_UI_W) x = RA_UI_W - 1;
            if(y >= RA_UI_H) y = RA_UI_H - 1;
            if(y >= T - RA_TR_SHADOW_PX - 2 && y < T + 14) continue;
            uint32_t got = ep_pixel(mid, x, y), want;
            if(y >= T) { want = ep_pixel(dest, x, y - T + top); n_mov++; }
            else {
                uint32_t c = ep_pixel(rest, x, y);
                want = 0;
                for(int k = 0; k < 3; k++) want |= ((((c >> (8 * k)) & 255) * (uint32_t)(255 - dm) / 255) << (8 * k));
                n_dst++;
            }
            if(!ep_near(got, want, 14)) {
                if(bad < 3) st_out(st, "    %s: (%d,%d) got %06x want %06x", what, x, y, (unsigned)got, (unsigned)want);
                bad++;
            }
        }
        st_check(st, bad == 0 && n_dst > 0 && (n_mov > 0 || d < 60),
                 "%s: the dimmed page and the rising drawer match the rest screens (%d off of %d/%d)", what, bad, n_mov, n_dst);
        return bad;
    }
    for(int i = 0; i < 7; i++) {
        for(int j = 0; j < 9; j++) {
            int x = 8 + i * 37, y = 10 + j * 51;
            if(x >= RA_UI_W) x = RA_UI_W - 1;
            if(y >= RA_UI_H) y = RA_UI_H - 1;
            int a = kind == RA_TR_LIBRARY ? x : y;     /* along the axis */
            int sx = x, sy = y, moving, near_edge;
            if(kind == RA_TR_CONTENTS) {
                moving = a < D - d;
                near_edge = a >= D - d && a < D - d + RA_TR_SHADOW_PX + 2;
            }
            else {
                moving = a >= d;
                near_edge = a < d && a >= d - RA_TR_SHADOW_PX - 2;
            }
            if(near_edge) continue;
            uint32_t got = ep_pixel(mid, x, y), want;
            if(moving) {
                int src = kind == RA_TR_CONTENTS ? a + d : a - d;
                if(kind == RA_TR_LIBRARY) sx = src; else sy = src;
                want = ep_pixel(rest, sx, sy);
                n_mov++;
            }
            else {
                int src = kind == RA_TR_CONTENTS ? a - lag : a + lag;
                if(kind == RA_TR_LIBRARY) sx = src; else sy = src;
                uint32_t c = ep_pixel(dest, sx, sy);
                want = 0;
                for(int k = 0; k < 3; k++) {
                    uint32_t v = (c >> (8 * k)) & 255;
                    want |= (v * (uint32_t)(255 - dim) / 255) << (8 * k);
                }
                n_dst++;
            }
            /* A glyph's anti-aliased edge in the moving snapshot (paragraph
             * flow and F12's free scroll put text under more sample points):
             * only ever darker, by at most 18 per channel. */
            if(!ep_near(got, want, 14) && moving) {
                int edge_ok = 1;
                for(int k = 0; k < 3; k++) {
                    int g8 = (int)((got >> (8 * k)) & 255), w8 = (int)((want >> (8 * k)) & 255);
                    if(g8 > w8 + 14 || w8 - g8 > 18) edge_ok = 0;
                }
                if(edge_ok) continue;
            }
            if(!ep_near(got, want, 14)) {
                if(bad < 3) st_out(st, "    %s: (%d,%d) %s got %06x want %06x", what, x, y, moving ? "moving" : "dest",
                                   (unsigned)got, (unsigned)want);
                bad++;
            }
        }
    }
    st_check(st, bad == 0 && n_mov > 0 && n_dst > 0, "%s: moving screen and dimmed parallax destination match the rest screens (%d off of %d/%d)",
             what, bad, n_mov, n_dst);
    /* The shadow: darker right next to the edge than a little further in. */
    if(d > RA_TR_SHADOW_PX + 4 && d < D - RA_TR_SHADOW_PX - 4) {
        int y = 100, x = 120, k_near, k_far;
        uint32_t pn, pf;
        if(kind == RA_TR_LIBRARY) { k_near = d - 1; k_far = d - RA_TR_SHADOW_PX - 1; pn = ep_pixel(mid, k_near, y); pf = ep_pixel(mid, k_far, y); }
        else if(kind == RA_TR_CONTENTS) { k_near = D - d; k_far = D - d + RA_TR_SHADOW_PX + 1; pn = ep_pixel(mid, x, k_near); pf = ep_pixel(mid, x, k_far); }
        else { k_near = d - 1; k_far = d - RA_TR_SHADOW_PX - 1; pn = ep_pixel(mid, x, k_near); pf = ep_pixel(mid, x, k_far); }
        uint32_t base_n = kind == RA_TR_LIBRARY ? ep_pixel(dest, k_near + lag, y) :
                          ep_pixel(dest, x, kind == RA_TR_CONTENTS ? k_near - lag : k_near + lag);
        uint32_t base_f = kind == RA_TR_LIBRARY ? ep_pixel(dest, k_far + lag, y) :
                          ep_pixel(dest, x, kind == RA_TR_CONTENTS ? k_far - lag : k_far + lag);
        /* Against the dimmed destination it covers: next to the edge the
         * shadow takes >= 20 % more off, RA_TR_SHADOW_PX + 1 px in nothing.
         * (On a dark destination there is too little light to measure.) */
        uint32_t en = 0, ef = 0;
        for(int c = 0; c < 3; c++) {
            en |= ((((base_n >> (8 * c)) & 255) * (uint32_t)(255 - dim) / 255) << (8 * c));
            ef |= ((((base_f >> (8 * c)) & 255) * (uint32_t)(255 - dim) / 255) << (8 * c));
        }
        if(tr_lum(en) >= 60)
            /* components.md E3: the edge shadow is softer than rev 2's (Light
             * at 116/255 of the Dark strength): >= 6 % off next to the edge */
            st_check(st, tr_lum(pn) * 100 <= tr_lum(en) * 94 && tr_lum(pf) + 8 >= tr_lum(ef),
                     "%s: shadow strip next to the edge (lum %d of %d) and gone %d px in (lum %d of %d)",
                     what, tr_lum(pn), tr_lum(en), RA_TR_SHADOW_PX + 1, tr_lum(pf), tr_lum(ef));
    }
    return bad;
}

static void tr_shot_path(st_t *st, char *out, size_t cap, const char *name)
{
    snprintf(out, cap, "%s/%s.bmp", st->sandbox, name);
}

static void step_transitions(st_t *st, const app_opts_t *base)
{
    const char *id = "27";
    int fb = st_step_begin(st, id, "F11 interactive transitions: three edges, spring back, 1/3 release, fling, alloc failure, low-lead snap, Slide/Instant, mid-drag goldens light + dark, frame cost");

    /* 0. settings.cfg: transitions=instant only for the non-default choice. */
    {
        ra_settings_t s;
        ra_settings_defaults(&s);
        st_check(st, s.transitions == RA_TRANS_SLIDE, "Slide is the default");
        char buf[192];
        ra_settings_write(&s, buf, (int)sizeof(buf));
        st_check(st, strstr(buf, "transitions=") == NULL, "Slide writes no line (got '%s')", buf);
        s.transitions = RA_TRANS_INSTANT;
        ra_settings_write(&s, buf, (int)sizeof(buf));
        st_check(st, strstr(buf, "transitions=instant\n") != NULL, "Instant writes transitions=instant (got '%s')", buf);
        ra_settings_t p;
        ra_settings_parse(buf, (int)strlen(buf), &p);
        st_check(st, p.transitions == RA_TRANS_INSTANT && p.theme == s.theme, "transitions=instant parses back");
        ra_settings_parse("theme=dark\ntransitions=slide\n", 31, &p);
        st_check(st, p.transitions == RA_TRANS_SLIDE && p.theme == RA_THEME_DARK, "transitions=slide parses");
        st_check(st, ra_trans_commits(RA_TR_LIBRARY, 80, 0) && !ra_trans_commits(RA_TR_LIBRARY, 79, 0) &&
                     ra_trans_commits(RA_TR_CONTENTS, 144, 0) && !ra_trans_commits(RA_TR_SETTINGS, 143, 0),
                 "release completes at 1/3 of the distance (80 px across, 144 px down/up)");
        st_check(st, ra_trans_commits(RA_TR_SETTINGS, 40, RA_TR_FLING_PX_S) && !ra_trans_commits(RA_TR_SETTINGS, 39, 5000) &&
                     !ra_trans_commits(RA_TR_LIBRARY, 60, RA_TR_FLING_PX_S - 1),
                 "a fling completes from 40 px at >= %d px/s", RA_TR_FLING_PX_S);
    }

    char libdir[1400], statedir[1400], booksdir[1500], b1[1500], cmd[3200];
    snprintf(libdir, sizeof(libdir), "%s/trans-lib", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/trans-lib/state", st->sandbox);
    snprintf(booksdir, sizeof(booksdir), "%s/books", libdir);
    snprintf(b1, sizeof(b1), "%s/the-lantern-keeper", booksdir);
    st_rm_rf_sandbox(libdir);
    mkdir(libdir, 0755);
    mkdir(statedir, 0755);
    mkdir(booksdir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", st->o->package_dir, b1);
    st_check(st, system(cmd) == 0, "could not stage the transitions library");

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = booksdir;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "transitions app failed: %s", err)) {
        st_out(st, "  %s FAIL | (no app)", id);
        return;
    }
    const ra_trans_env_t env0 = *ra_trans_env();
    ptr_attach();
    lv_timer_handler();
    sw_open_book(st, app);
    advance_ms(st, app, 100);
    ra_ui_t *ui = ui_of(app);
    if(!st_check(st, ui != NULL, "reader must open from the Library")) {
        ptr_detach();
        app_destroy(app);
        return;
    }
    st_check(st, ra_ui_settings(ui)->transitions == RA_TRANS_SLIDE, "the reader starts with Slide");

    /* 1. Settings row: Transitions, Slide | Instant, Slide checked. */
    {
        ra_ui_set_settings_open(ui, 1);
        advance_ms(st, app, 40);
        ra_setpanel_t *sp = ra_ui_settings_panel(ui);
        lv_obj_t *sl = ra_setpanel_segment(sp, RA_UI_BTN_SET_TRANS_SLIDE - RA_UI_BTN_SET_LIGHT);
        lv_obj_t *in = ra_setpanel_segment(sp, RA_UI_BTN_SET_TRANS_INSTANT - RA_UI_BTN_SET_LIGHT);
        st_check(st, sl && in && strcmp(th_button_text(sl), "Slide") == 0 && strcmp(th_button_text(in), "Instant") == 0,
                 "Settings has Slide | Instant segments");
        st_check(st, sl && lv_obj_has_state(sl, LV_STATE_CHECKED) && in && !lv_obj_has_state(in, LV_STATE_CHECKED),
                 "Slide is selected");
        if(sl && in) {
            lv_area_t a, b;
            lv_obj_update_layout(sl);
            lv_obj_get_coords(sl, &a);
            lv_obj_get_coords(in, &b);
            st_check(st, a.y1 == b.y1 && a.x1 == 18 && b.x1 == 120 && lv_area_get_width(&a) == 102 && lv_area_get_height(&a) == 32,
                     "Transitions row is 18..120 | 120..222 x 32 (got %d..%d x %d..%d)", (int)a.x1, (int)a.x2 + 1,
                     (int)a.y1, (int)a.y2 + 1);
        }
        lv_obj_t *lab = cf_label_prefix(ra_setpanel_root(sp), "Motion");
        st_check(st, lab != NULL, "the row is labelled Motion");
        lv_obj_t *ref = cf_label_prefix(ra_setpanel_root(sp), "Theme");
        static const char *const rowl[] = { "Theme", "Font", "Figures", "Sleep", "Motion", "Words" };
        for(int i = 0; i < 6 && ref; i++) {
            lv_obj_t *l = cf_label_prefix(ra_setpanel_root(sp), rowl[i]);
            if(!st_check(st, l != NULL, "Settings row label '%s'", rowl[i])) continue;
            lv_point_t sz;
            lv_text_get_size(&sz, lv_label_get_text(l), lv_obj_get_style_text_font(l, 0),
                             lv_obj_get_style_text_letter_space(l, 0), 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            lv_obj_update_layout(l);
            st_check(st, sz.x <= lv_obj_get_width(l) && lv_obj_get_style_text_letter_space(l, 0) == lv_obj_get_style_text_letter_space(ref, 0) &&
                         lv_obj_get_style_text_font(l, 0) == lv_obj_get_style_text_font(ref, 0) &&
                         lv_obj_get_height(l) <= lv_font_get_line_height(lv_obj_get_style_text_font(l, 0)) + 2,
                     "Settings label '%s' on one line in the row style (%d px in %d, h %d)", rowl[i], (int)sz.x,
                     (int)lv_obj_get_width(l), (int)lv_obj_get_height(l));
        }
        st_shot(st, app, "90_f11_transitions_setting_light");
        /* Instant persists; the slide then never starts. */
        do_click(st, in, "Instant");
        advance_ms(st, app, 40);
        st_check(st, ra_ui_settings(ui)->transitions == RA_TRANS_INSTANT && sw_file_has(app_settings_path(app), "transitions=instant\n"),
                 "Instant applies and persists (transitions=instant)");
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 40);
        const tr_edge_t *e = &k_tr_edges[2];
        tr_press_move(app, e, 150, 8, 16);
        st_check(st, !ra_trans_active(), "Instant: an edge drag shows no overlay");
        tr_hold_release(app, e, 150, 0);
        st_check(st, ra_ui_settings_open(ui) && !ra_trans_active(), "Instant: the release opens Settings at once");
        do_click(st, ra_setpanel_segment(sp, RA_UI_BTN_SET_TRANS_SLIDE - RA_UI_BTN_SET_LIGHT), "Slide");
        advance_ms(st, app, 40);
        st_check(st, ra_ui_settings(ui)->transitions == RA_TRANS_SLIDE && !sw_file_has(app_settings_path(app), "transitions="),
                 "Slide applies and drops the line");
        ui = tr_back_to_reader(st, app);
    }

    /* 2. Each edge: partial (spring back), past 1/3 (completes), fling. */
    char rest[1600], mid[1600], dest[1600];
    tr_shot_path(st, rest, sizeof(rest), "f11_rest_reader");
    int timers0 = tr_timer_count();
    for(int t = 0; t < 2; t++) {
        const char *tn = t ? "dark" : "light";
        if(t) {
            ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_DARK);
            advance_ms(st, app, 60);
            st_check(st, ra_theme_get() == RA_THEME_DARK, "F11 edges: %s theme on", tn);
        }
        for(int k = 0; k < 3; k++) {
            const tr_edge_t *e = &k_tr_edges[k];
            int D = ra_trans_distance(e->kind);
            char what[96];
            ui = tr_back_to_reader(st, app);
            if(!st_check(st, ui != NULL, "reader back for %s", e->name)) break;
            app_screenshot(app, rest);
            ra_ui_swipe_stats_t s0;
            ra_ui_swipe_stats(ui, &s0);

            /* a. partial drag, still, release: springs back. */
            int part = D / 5;
            tr_press_move(app, e, part, 6, 16);
            snprintf(what, sizeof(what), "%s %s partial", e->name, tn);
            st_check(st, ra_trans_dragging() && ra_trans_kind() == e->kind && ra_ui_sliding(ui),
                     "%s: the drag runs a transition", what);
            st_check(st, ra_trans_offset() == part, "%s: the screen follows the finger (%d px, want %d)", what, ra_trans_offset(), part);
            st_check(st, ra_trans_bytes_held() == 2u * RA_TR_SLOT_BYTES,
                     "%s: two RGB565 snapshots held, the shadow profile is .rodata (%u bytes)", what, (unsigned)ra_trans_bytes_held());
            st_check(st, !tr_dest_open(app, e->kind), "%s: nothing switched while dragging", what);
            tr_hold_release(app, e, part, 120);
            st_check(st, ra_trans_active() && !ra_trans_dragging(), "%s: released, the screen settles back", what);
            advance_ms(st, app, 220);
            const ra_trans_stats_t *ls = ra_trans_last();
            st_check(st, !ra_trans_active() && ls->outcome == RA_TR_OUT_SPRING && !tr_dest_open(app, e->kind),
                     "%s: sprang back within 200 ms, nothing opened (outcome %d)", what, ls->outcome);
            st_check(st, ra_trans_bytes_held() == 0 && lv_anim_count_running() == 0 && tr_timer_count() == timers0,
                     "%s: idle again: no bytes, no animation, no extra timer (%d timers, %d before)", what, tr_timer_count(), timers0);
            st_check(st, ls->frames >= 3 && ls->settle_frames >= 2 && ls->max_offset == part,
                     "%s: frames drawn while dragging and settling (%u, %u settle)", what, (unsigned)ls->frames, (unsigned)ls->settle_frames);
            st_check(st, ls->heap_before >= ls->heap_during + ls->bytes && ls->heap_after + 4096 >= ls->heap_during + ls->bytes,
                     "%s: heap %u before, %u during, %u after (snapshots %u bytes returned)", what, (unsigned)ls->heap_before,
                     (unsigned)ls->heap_during, (unsigned)ls->heap_after, (unsigned)ls->bytes);
            ui = ui_of(app);
            ra_ui_swipe_stats_t s1;
            ra_ui_swipe_stats(ui, &s1);
            st_check(st, s1.slide_back == s0.slide_back + 1 && s1.by_slide == s0.by_slide, "%s: counted as a slide back", what);

            /* b. past 1/3, still, release: completes; mid-drag golden. */
            int far = D * 45 / 100;
            tr_press_move(app, e, far, 10, 16);
            snprintf(what, sizeof(what), "%s %s mid-drag", e->name, tn);
            tr_shot_path(st, mid, sizeof(mid), "f11_mid");
            app_screenshot(app, mid);
            char gname[96];
            snprintf(gname, sizeof(gname), "9%d_f11_slide_%s_mid_%s", 1 + k, e->name, tn);
            st_shot(st, app, gname);
            /* The LVGL draw path (any non-32-bit layer) gives the same frame. */
            {
                lv_draw_buf_t *b16 = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
                int off = 0, n16 = 0;
                if(b16) {
                    for(int y = 6; y < RA_UI_H; y += 47) {
                        for(int x = 3; x < RA_UI_W; x += 29) {
                            uint16_t c = ((const uint16_t *)(b16->data + y * b16->header.stride))[x];
                            uint32_t rgb = (((uint32_t)(c >> 11) * 255 / 31) << 16) | (((uint32_t)((c >> 5) & 63) * 255 / 63) << 8) |
                                           ((uint32_t)(c & 31) * 255 / 31);
                            n16++;
                            if(!ep_near(rgb, ep_pixel(mid, x, y), 16)) off++;
                        }
                    }
                    lv_draw_buf_destroy(b16);
                }
                st_check(st, b16 != NULL && n16 > 0 && off == 0, "%s: LVGL draw path (16-bit layer) matches the direct blit (%d of %d off)",
                         what, off, n16);
            }
            tr_hold_release(app, e, far, 120);
            st_check(st, tr_dest_open(app, e->kind), "%s: released past 1/3: the destination is open at once", what);
            st_check(st, ra_trans_active(), "%s: ... while the overlay settles above it", what);
            advance_ms(st, app, 220);
            ls = ra_trans_last();
            st_check(st, !ra_trans_active() && ls->outcome == RA_TR_OUT_DONE && ls->committed && ra_trans_bytes_held() == 0,
                     "%s: completed within 200 ms and freed (outcome %d)", what, ls->outcome);
            st_check(st, ls->direct_parts > 0 && ls->direct_parts * 4 >= ls->blit_parts * 3,
                     "%s: frames take the direct 32-bit blit (%u of %u draws)", what, (unsigned)ls->direct_parts, (unsigned)ls->blit_parts);
            if(e->kind != RA_TR_LIBRARY)   /* the Library has timers of its own */
                st_check(st, lv_anim_count_running() == 0 && tr_timer_count() == timers0, "%s: nothing runs after the gesture", what);
            tr_shot_path(st, dest, sizeof(dest), "f11_dest");
            app_screenshot(app, dest);
            tr_check_frame(st, mid, rest, dest, e->kind, far, what);
            if(app_ui(app)) {
                ra_ui_swipe_stats_t s2;
                ra_ui_swipe_stats(ui_of(app), &s2);
                if(e->kind != RA_TR_LIBRARY)
                    st_check(st, s2.by_slide == s1.by_slide + 1 && s2.last_path == RA_UI_SWIPE_PATH_SLIDE,
                             "%s: acted as a slide swipe", what);
            }

            /* c. fling: 60 px in three quick reads. */
            ui = tr_back_to_reader(st, app);
            if(!st_check(st, ui != NULL, "reader back after %s", what)) break;
            tr_press_move(app, e, 60, 3, 16);
            snprintf(what, sizeof(what), "%s %s fling", e->name, tn);
            st_check(st, ra_trans_dragging(), "%s: the drag runs a transition", what);
            ptr_step(app, e->x0 + e->dx * 60, e->y0 + e->dy * 60, 0, 16);
            lv_timer_handler();
            st_check(st, tr_dest_open(app, e->kind), "%s: a 60 px fling completes", what);
            advance_ms(st, app, 220);
            ls = ra_trans_last();
            st_check(st, ls->outcome == RA_TR_OUT_DONE && !ra_trans_active() && ra_trans_bytes_held() == 0,
                     "%s: settled and freed (outcome %d)", what, ls->outcome);
        }
    }
    ui = tr_back_to_reader(st, app);
    ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_LIGHT);
    advance_ms(st, app, 60);

    /* 3. Allocation failure: the instant switch, as before F11. */
    for(int k = 0; k < 3; k++) {
        const tr_edge_t *e = &k_tr_edges[k];
        ui = tr_back_to_reader(st, app);
        if(ui == NULL) break;
        ra_trans_env_t env = env0;
        env.alloc = tr_fail_alloc;
        ra_trans_set_env(&env);
        uint32_t no_mem0 = ra_trans_count(RA_TR_OUT_NO_MEM);
        uint32_t why_mem0 = ra_trans_why_count(RA_TR_WHY_NO_MEM);
        int travel = e->kind == RA_TR_LIBRARY ? 100 : 150;
        tr_press_move(app, e, travel, 8, 16);
        st_check(st, !ra_trans_active() && ra_trans_count(RA_TR_OUT_NO_MEM) == no_mem0 + 1 && ra_trans_bytes_held() == 0,
                 "%s alloc failure: no overlay, nothing held (outcome %d)", e->name, ra_trans_last()->outcome);
        st_check(st, ra_trans_why_count(RA_TR_WHY_NO_MEM) == why_mem0 + 1, "%s alloc failure names itself once: RATRANS reason=no_mem (%u)",
                 e->name, (unsigned)(ra_trans_why_count(RA_TR_WHY_NO_MEM) - why_mem0));
        tr_hold_release(app, e, travel, 0);
        st_check(st, tr_dest_open(app, e->kind), "%s alloc failure: the release still switches instantly", e->name);
        ra_trans_set_env(&env0);
    }

    /* 4. Audio lead guard. */
    {
        const tr_edge_t *e = &k_tr_edges[2];
        ui = tr_back_to_reader(st, app);
        ra_trans_env_t env = env0;
        env.lead_ms = tr_test_lead;
        ra_trans_set_env(&env);
        /* a. low at the start: refused, instant. */
        s_tr_lead = RA_TR_MIN_LEAD_MS - 1;
        tr_press_move(app, e, 150, 8, 16);
        st_check(st, !ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_LOW_LEAD,
                 "low lead at the start: no overlay (outcome %d)", ra_trans_last()->outcome);
        st_check(st, ra_trans_last_why() == RA_TR_WHY_LEAD, "low lead names itself: RATRANS reason=%s",
                 ra_trans_why_name(ra_trans_last_why()));
        tr_hold_release(app, e, 150, 0);
        st_check(st, ra_ui_settings_open(ui), "low lead at the start: Settings opens instantly");
        /* b. drops mid-drag: snapped at once, the release decides instantly. */
        ui = tr_back_to_reader(st, app);
        s_tr_lead = 1500;
        tr_press_move(app, e, 60, 4, 16);
        st_check(st, ra_trans_dragging(), "healthy lead: the drag animates");
        s_tr_lead = 120;
        ptr_step(app, e->x0, e->y0 + 80, 1, 16);
        lv_timer_handler();
        const ra_trans_stats_t *ls = ra_trans_last();
        st_check(st, !ra_trans_active() && ls->outcome == RA_TR_OUT_SNAP_LEAD && ls->min_lead_ms == 120 && ra_trans_bytes_held() == 0,
                 "lead drops mid-drag: torn down at once (outcome %d, min lead %d)", ls->outcome, (int)ls->min_lead_ms);
        ptr_step(app, e->x0, e->y0 + 150, 1, 16);
        lv_timer_handler();
        st_check(st, !ra_trans_active(), "no overlay comes back in the same press");
        ptr_step(app, e->x0, e->y0 + 150, 0, 16);
        lv_timer_handler();
        st_check(st, ra_ui_settings_open(ui), "after the snap the release opens Settings instantly");
        /* c. drops while settling: jumps to the end. */
        ui = tr_back_to_reader(st, app);
        s_tr_lead = 1500;
        tr_press_move(app, e, 200, 8, 16);
        tr_hold_release(app, e, 200, 48);
        st_check(st, ra_ui_settings_open(ui) && ra_trans_active(), "healthy lead: completes and settles");
        s_tr_lead = 90;
        advance_ms(st, app, 20);
        ls = ra_trans_last();
        st_check(st, !ra_trans_active() && ls->outcome == RA_TR_OUT_SNAP_LEAD && ls->committed && ra_ui_settings_open(ui),
                 "lead drops while settling: snapped to the end (outcome %d)", ls->outcome);
        s_tr_lead = -1;
        ra_trans_set_env(&env0);
    }

    /* 5. During (mock) narration: Library slide keeps narration playing. */
    {
        const tr_edge_t *e = &k_tr_edges[0];
        ui = tr_back_to_reader(st, app);
        if(!app_state(app)->playing) ra_ui_on_play_pause(ui);
        advance_ms(st, app, 400);
        int playing0 = app_state(app)->playing;
        int32_t ms0 = app_state(app)->media_ms;
        tr_press_move(app, e, 140, 10, 16);
        tr_hold_release(app, e, 140, 32);
        advance_ms(st, app, 260);
        st_check(st, playing0 && app_state(app)->playing && app_library_in_library(app) && ra_trans_last()->outcome == RA_TR_OUT_DONE,
                 "a Library slide during narration completes and narration keeps playing");
        st_check(st, app_state(app)->media_ms > ms0, "narration advanced through the slide (%d -> %d ms)", (int)ms0, (int)app_state(app)->media_ms);
        ui = tr_back_to_reader(st, app);
        if(ui && app_state(app)->playing) ra_ui_on_play_pause(ui);
        advance_ms(st, app, 60);
    }

    /* 6. Cost on this machine: snapshots and one overlay frame, real clock. */
    {
        const tr_edge_t *e = &k_tr_edges[0];
        ui = tr_back_to_reader(st, app);
        ra_trans_env_t env = env0;
        env.now_us = tr_real_us;
        ra_trans_set_env(&env);
        ptr_step(app, e->x0, e->y0, 1, 0);
        lv_timer_handler();
        ptr_step(app, e->x0 + 12, e->y0, 1, 16);
        uint64_t worst = 0, sum = 0;
        int n = 0;
        for(int i = 1; i <= 40; i++) {
            ptr_step(app, e->x0 + 12 + i * 5, e->y0, 1, 16);
            uint64_t t0 = mono_us();
            lv_refr_now(NULL);
            uint64_t dt = mono_us() - t0;
            sum += dt;
            if(dt > worst) worst = dt;
            n++;
        }
        ptr_step(app, e->x0 + 212, e->y0, 0, 16);
        lv_timer_handler();
        advance_ms(st, app, 260);
        const ra_trans_stats_t *ls = ra_trans_last();
        double avg = n ? (double)sum / n / 1000.0 : 0;
        st_out(st, "    F11 mock cost: snapshots %.2f ms (both), overlay frame avg %.3f ms, worst %.3f ms (%d frames) -> %.0f fps renderable; blit avg %u us, worst %u us; %u bytes held",
               ls->snap_us / 1000.0, avg, worst / 1000.0, n, avg > 0 ? 1000.0 / avg : 0.0,
               (unsigned)(ls->blit_parts ? ls->blit_us_sum / ls->blit_parts : 0), (unsigned)ls->blit_us_max, (unsigned)ls->bytes);
        st_check(st, n == 40 && avg > 0 && worst < 16000, "an overlay frame renders in < 16 ms here (worst %.3f ms)", worst / 1000.0);
        ra_trans_set_env(&env0);
    }

    ptr_detach();
    app_destroy(app);
    st_check(st, !ra_trans_active() && ra_trans_bytes_held() == 0, "nothing held after the app is gone");
    st_step_end(st, id, fb, NULL, "slides: %u done, %u back, %u snapped, %u refused (mem), %u refused (lead)",
                (unsigned)ra_trans_count(RA_TR_OUT_DONE), (unsigned)ra_trans_count(RA_TR_OUT_SPRING),
                (unsigned)ra_trans_count(RA_TR_OUT_SNAP_LEAD), (unsigned)ra_trans_count(RA_TR_OUT_NO_MEM),
                (unsigned)ra_trans_count(RA_TR_OUT_LOW_LEAD));
}

/* ========================================================================
 *  Phase T: F11c swipe out to Home (ra_library.c + ra_transition.c)
 *
 *  Real LVGL pointer drags from the Library's left edge over the launch
 *  Home picture (fixture/home/launch.rgb565, the RC5.2 replay dump): a
 *  partial drag springs back, a release past 1/3 and a fling request Home
 *  once and park on the Home picture (taps swallowed) until the mock's
 *  missing RetailOS hands the Library back, a refused request springs
 *  back, Instant and a low lead request Home without an overlay, the plain
 *  wallpaper colour without a picture, nothing offered off the edge, on a
 *  vertical drag or in landscape; mid-drag goldens light + dark checked
 *  pixel by pixel; nothing held, animated or timed afterwards.
 * ======================================================================== */

static uint16_t *hs_load(const char *path)
{
    if(path == NULL) return NULL;
    FILE *f = fopen(path, "rb");
    if(f == NULL) return NULL;
    uint16_t *px = malloc(RA_TR_SNAP_BYTES);
    size_t n = px ? fread(px, 1, RA_TR_SNAP_BYTES, f) : 0;
    fclose(f);
    if(n != RA_TR_SNAP_BYTES) { free(px); return NULL; }
    return px;
}

static uint32_t hs_rgb(uint16_t c, int dim)
{
    uint32_t r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    uint32_t k = 255u - (uint32_t)dim;
    return ((r * k / 255u) << 16) | ((g * k / 255u) << 8) | (b * k / 255u);
}

static int hs_library_shows(app_t *app)
{
    const ra_ui_t *ui = app_ui(app);
    const ra_library_t *lib = app_library(app);
    return app_library_in_library(app) && lib && !lv_obj_has_flag(ra_library_root(lib), LV_OBJ_FLAG_HIDDEN) &&
           (ui == NULL || lv_obj_has_flag(ra_ui_root((ra_ui_t *)ui), LV_OBJ_FLAG_HIDDEN));
}

/* The frame at offset d: Library rest shot moved right by d, Home (or the
 * fill) under it with 1/3 parallax and the dim. Returns failures. */
static int hs_check_frame(st_t *st, const char *mid, const char *rest, const uint16_t *home, int d, const char *what)
{
    int D = RA_TR_W, lag = (D - d) / RA_TR_PARALLAX_DIV;
    int dim = RA_TR_DIM_MAX_OPA * (D - d) / D;
    int bad = 0, n_mov = 0, n_dst = 0;
    for(int x = 3; x < RA_UI_W; x += 13) {
        for(int y = 5; y < RA_UI_H; y += 31) {
            uint32_t got = ep_pixel(mid, x, y), want;
            int moving = x >= d;
            if(!moving && x >= d - RA_TR_SHADOW_PX - 2) continue;    /* the shadow strip */
            if(moving) {
                /* The moving Library is its RGB565 snapshot: compare with
                 * the rest pixel as 565 stores it. */
                uint32_t r = ep_pixel(rest, x - d, y);
                want = hs_rgb((uint16_t)(((r >> 8) & 0xF800) | ((r >> 5) & 0x07E0) | ((r & 0xFF) >> 3)), 0);
                n_mov++;
            }
            else { want = hs_rgb(home ? home[y * RA_TR_W + x + lag] : RA_TR_HOME_FILL, dim); n_dst++; }
            if(!ep_near(got, want, 10)) {
                if(bad < 3) st_out(st, "    %s: (%d,%d) %s got %06x want %06x", what, x, y, moving ? "library" : "home",
                                   (unsigned)got, (unsigned)want);
                bad++;
            }
        }
    }
    st_check(st, bad == 0 && n_mov > 0 && n_dst > 0,
             "%s: Library moved by %d px, Home under it with 1/3 parallax and dim %d (%d off of %d/%d)", what, d, dim, bad,
             n_mov, n_dst);
    if(d > RA_TR_SHADOW_PX + 4) {
        int y = 214;
        uint32_t pn = ep_pixel(mid, d - 1, y), pf = ep_pixel(mid, d - RA_TR_SHADOW_PX - 1, y);
        uint32_t en = hs_rgb(home ? home[y * RA_TR_W + d - 1 + lag] : RA_TR_HOME_FILL, dim);
        uint32_t ef = hs_rgb(home ? home[y * RA_TR_W + d - RA_TR_SHADOW_PX - 1 + lag] : RA_TR_HOME_FILL, dim);
        st_check(st, tr_lum(pn) < tr_lum(en) && ep_near(pf, ef, 10),
                 "%s: shadow on Home at the Library's edge (lum %d under %d), gone %d px in", what, tr_lum(pn), tr_lum(en),
                 RA_TR_SHADOW_PX + 1);
    }
    return bad;
}

static void step_home_swipe(st_t *st, const app_opts_t *base)
{
    const char *id = "42";
    int fb = st_step_begin(st, id, "F11c swipe out to Home: left-edge drag over the launch Home picture, 1/3 + fling request Home once, park, spring back, refused, Instant, low lead, wallpaper fallback, off-edge/vertical/landscape not offered, goldens light + dark");
    uint16_t *home = hs_load(st->o->home_snapshot);
    st_check(st, home != NULL, "Home picture fixture %s is 240x432 RGB565", st->o->home_snapshot ? st->o->home_snapshot : "(none)");

    char libdir[1400], statedir[1400], booksdir[1500], b1[1500], cmd[3200];
    snprintf(libdir, sizeof(libdir), "%s/home-lib", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/home-lib/state", st->sandbox);
    snprintf(booksdir, sizeof(booksdir), "%s/books", libdir);
    snprintf(b1, sizeof(b1), "%s/the-lantern-keeper", booksdir);
    st_rm_rf_sandbox(libdir);
    mkdir(libdir, 0755);
    mkdir(statedir, 0755);
    mkdir(booksdir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", st->o->package_dir, b1);
    st_check(st, system(cmd) == 0, "could not stage the Home library");

    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = booksdir;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    ao.home_snapshot = home ? st->o->home_snapshot : NULL;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "Home app failed: %s", err)) {
        free(home);
        st_out(st, "  %s FAIL | (no app)", id);
        return;
    }
    const ra_trans_env_t env0 = *ra_trans_env();
    ra_trans_set_enabled(1);
    ptr_attach();
    advance_ms(st, app, 100);
    st_check(st, hs_library_shows(app), "the app starts on the Library");
    st_check(st, app_home_loaded(app) == (home != NULL) && (ra_trans_home() != NULL) == (home != NULL),
             "the launch picture is held for the session and lent to the transition");

    static const tr_edge_t edge = { RA_TR_HOME, "home", 4, 214, 1, 0 };
    const uint32_t held_home = RA_TR_SLOT_BYTES;   /* one reserved slot; the shadow is a const profile */
    char rest[1600], mid[1600], what[96], g[96];
    int timers0 = tr_timer_count();
    uint32_t done0 = ra_trans_count(RA_TR_OUT_DONE);

    for(int t = 0; t < 2; t++) {
        const char *tn = t ? "dark" : "light";
        int gi = t;   /* b1/b3 light, b2/b4 dark */
        if(t) {
            ra_library_t *lib = (ra_library_t *)app_library(app);
            ra_theme_set(RA_THEME_DARK);
            ra_library_apply_theme(lib);
            advance_ms(st, app, 60);
        }
        tr_shot_path(st, rest, sizeof(rest), "f11c_rest_library");
        app_screenshot(app, rest);
        int req0 = app_home_requests(app);

        /* a. partial drag, still, release: springs back, no request. */
        int part = 48;
        tr_press_move(app, &edge, part, 6, 16);
        snprintf(what, sizeof(what), "home %s partial", tn);
        st_check(st, ra_trans_dragging() && ra_trans_kind() == RA_TR_HOME && ra_trans_offset() == part,
                 "%s: the Library follows the finger (%d px, want %d)", what, ra_trans_offset(), part);
        st_check(st, ra_trans_bytes_held() == held_home,
                 "%s: one Library snapshot held, the Home picture borrowed (%u bytes)", what, (unsigned)ra_trans_bytes_held());
        tr_hold_release(app, &edge, part, 120);
        advance_ms(st, app, 220);
        const ra_trans_stats_t *ls = ra_trans_last();
        st_check(st, !ra_trans_active() && ls->kind == RA_TR_HOME && ls->outcome == RA_TR_OUT_SPRING &&
                     app_home_requests(app) == req0 && hs_library_shows(app),
                 "%s: sprang back, no Home request (outcome %d, %d requests)", what, ls->outcome, app_home_requests(app) - req0);
        st_check(st, ra_trans_bytes_held() == 0 && lv_anim_count_running() == 0 && tr_timer_count() == timers0,
                 "%s: idle again: no bytes, no animation, no extra timer", what);
        st_check(st, app_ui(app) == NULL, "%s: no book opened by the drag", what);

        /* b. past 1/3: mid-drag golden, then release: one request, park. */
        int far = RA_TR_W * 45 / 100;
        tr_press_move(app, &edge, far, 10, 16);
        snprintf(what, sizeof(what), "home %s mid-drag", tn);
        tr_shot_path(st, mid, sizeof(mid), "f11c_mid");
        app_screenshot(app, mid);
        snprintf(g, sizeof(g), "b%d_f11c_home_mid_%s", 1 + gi, tn);
        st_shot(st, app, g);
        hs_check_frame(st, mid, rest, home, far, what);
        tr_hold_release(app, &edge, far, 120);
        st_check(st, app_home_requests(app) == req0 + 1, "%s: released past 1/3: Home requested once at the release", what);
        advance_ms(st, app, 220);
        ls = ra_trans_last();
        st_check(st, ls->outcome == RA_TR_OUT_DONE && ls->committed && ra_trans_parked(),
                 "%s: the Library left within 200 ms and Home stays on screen (outcome %d, parked %d)", what, ls->outcome,
                 ra_trans_parked());
        st_check(st, ls->frames >= 4 && ls->settle_frames >= 2, "%s: frames while dragging and settling (%u, %u settle)", what,
                 (unsigned)ls->frames, (unsigned)ls->settle_frames);
        tr_shot_path(st, mid, sizeof(mid), "f11c_parked");
        app_screenshot(app, mid);
        snprintf(g, sizeof(g), "b%d_f11c_home_parked_%s", 3 + gi, tn);
        st_shot(st, app, g);
        {
            int off = 0, n = 0;
            for(int y = 3; y < RA_UI_H; y += 17)
                for(int x = 1; x < RA_UI_W; x += 11, n++)
                    if(!ep_near(ep_pixel(mid, x, y), hs_rgb(home ? home[y * RA_TR_W + x] : RA_TR_HOME_FILL, 0), 8)) off++;
            st_check(st, off == 0, "%s: parked on the exact Home picture, no dim (%d of %d off)", what, off, n);
        }
        ptr_tap(app, 120, 120);       /* on a row under the parked picture */
        advance_ms(st, app, 40);
        st_check(st, app_ui(app) == NULL && ra_trans_parked() && app_home_requests(app) == req0 + 1,
                 "%s: a tap on the parked Home picture reaches nothing", what);
        advance_ms(st, app, RA_TR_HOME_PARK_MS + 50);
        st_check(st, !ra_trans_active() && hs_library_shows(app) && ra_trans_bytes_held() == 0 &&
                     lv_anim_count_running() == 0 && tr_timer_count() == timers0,
                 "%s: still in front after %d ms: the Library returns, nothing held, no timer left", what, RA_TR_HOME_PARK_MS);

        /* c. fling: 60 px in three quick reads. */
        tr_press_move(app, &edge, 60, 3, 16);
        snprintf(what, sizeof(what), "home %s fling", tn);
        st_check(st, ra_trans_dragging() && ra_trans_kind() == RA_TR_HOME, "%s: the drag runs the Home slide", what);
        ptr_step(app, edge.x0 + 60, edge.y0, 0, 16);
        lv_timer_handler();
        st_check(st, app_home_requests(app) == req0 + 2, "%s: a 60 px fling requests Home", what);
        advance_ms(st, app, 220 + RA_TR_HOME_PARK_MS + 50);
        st_check(st, !ra_trans_active() && ra_trans_bytes_held() == 0 && hs_library_shows(app), "%s: parked, then idle", what);
    }
    ra_theme_set(RA_THEME_LIGHT);
    ra_library_apply_theme((ra_library_t *)app_library(app));
    advance_ms(st, app, 60);
    tr_shot_path(st, rest, sizeof(rest), "f11c_rest_library");
    app_screenshot(app, rest);

    /* d. not offered: off the edge, a vertical drag at the edge. */
    {
        int req0 = app_home_requests(app);
        tr_edge_t off = edge;
        off.x0 = RA_LIB_EDGE_PX + 4;
        tr_press_move(app, &off, 150, 8, 16);
        st_check(st, !ra_trans_active(), "a right drag from x %d (off the edge) shows no Home slide", off.x0);
        tr_hold_release(app, &off, 150, 0);
        advance_ms(st, app, 60);
        st_check(st, app_home_requests(app) == req0 && app_ui(app) == NULL && hs_library_shows(app),
                 "... requests nothing and opens nothing");
        tr_edge_t down = { RA_TR_HOME, "down", 4, 300, 0, -1 };
        tr_press_move(app, &down, 120, 8, 16);
        st_check(st, !ra_trans_active(), "a vertical drag at the edge is no Home slide");
        tr_hold_release(app, &down, 120, 0);
        advance_ms(st, app, 60);
        st_check(st, app_home_requests(app) == req0 && hs_library_shows(app), "... and requests nothing");
    }

    /* e. refused (an older resident): springs back, Library stays. */
    {
        app_set_home_refuse(app, 1);
        int req0 = app_home_requests(app);
        tr_press_move(app, &edge, 130, 8, 16);
        tr_hold_release(app, &edge, 130, 120);
        advance_ms(st, app, 220);
        const ra_trans_stats_t *ls = ra_trans_last();
        st_check(st, app_home_requests(app) == req0 + 1 && ls->outcome == RA_TR_OUT_HOME_REFUSED && !ls->committed &&
                     !ra_trans_active() && !ra_trans_parked() && hs_library_shows(app) && ra_trans_bytes_held() == 0,
                 "a refused Home request springs back to the Library (outcome %d)", ls->outcome);
        app_set_home_refuse(app, 0);
    }

    /* f. Instant: no overlay, the release past 1/3 requests Home. */
    {
        int req0 = app_home_requests(app);
        ra_trans_set_enabled(0);
        tr_press_move(app, &edge, 120, 8, 16);
        st_check(st, !ra_trans_active(), "Instant: the edge drag shows no overlay");
        tr_hold_release(app, &edge, 120, 0);
        st_check(st, app_home_requests(app) == req0 + 1, "Instant: the release past 1/3 requests Home");
        tr_press_move(app, &edge, 60, 8, 16);
        tr_hold_release(app, &edge, 60, 120);
        st_check(st, app_home_requests(app) == req0 + 1, "Instant: a still release short of 1/3 requests nothing");
        /* The spec's "1/3 or fling" holds without the overlay too. */
        tr_press_move(app, &edge, 60, 3, 16);
        ptr_step(app, edge.x0 + 60, edge.y0, 0, 16);
        lv_timer_handler();
        st_check(st, !ra_trans_active() && app_home_requests(app) == req0 + 2, "Instant: a 60 px fling requests Home");
        tr_press_move(app, &edge, RA_TR_FLING_MIN_PX - 8, 2, 16);
        ptr_step(app, edge.x0 + RA_TR_FLING_MIN_PX - 8, edge.y0, 0, 16);
        lv_timer_handler();
        st_check(st, app_home_requests(app) == req0 + 2, "Instant: a flick shorter than %d px requests nothing", RA_TR_FLING_MIN_PX);
        ra_trans_set_enabled(1);
        advance_ms(st, app, 60);
    }

    /* g. Low lead: refused at the start, instant rules at the release. */
    {
        int req0 = app_home_requests(app);
        ra_trans_env_t env = env0;
        env.lead_ms = tr_test_lead;
        ra_trans_set_env(&env);
        s_tr_lead = RA_TR_MIN_LEAD_MS - 1;
        tr_press_move(app, &edge, 120, 8, 16);
        st_check(st, !ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_LOW_LEAD,
                 "lead %d ms: no Home slide (outcome %d)", (int)s_tr_lead, ra_trans_last()->outcome);
        tr_hold_release(app, &edge, 120, 0);
        st_check(st, app_home_requests(app) == req0 + 1, "low lead: the release past 1/3 still requests Home");
        tr_press_move(app, &edge, 60, 3, 16);
        ptr_step(app, edge.x0 + 60, edge.y0, 0, 16);
        lv_timer_handler();
        st_check(st, !ra_trans_active() && app_home_requests(app) == req0 + 2, "low lead: a 60 px fling still requests Home");
        tr_press_move(app, &edge, 60, 8, 16);
        tr_hold_release(app, &edge, 60, 120);
        st_check(st, app_home_requests(app) == req0 + 2, "low lead: a still release short of 1/3 requests nothing");
        req0 += 1;
        /* The lead drops mid-drag: torn down at once, the release decides. */
        s_tr_lead = 2000;
        tr_press_move(app, &edge, 40, 4, 16);
        st_check(st, ra_trans_dragging(), "lead 2000 ms: the Home slide runs");
        s_tr_lead = 100;
        ptr_step(app, edge.x0 + 120, edge.y0, 1, 16);
        lv_timer_handler();
        st_check(st, !ra_trans_active() && ra_trans_bytes_held() == 0, "lead 100 ms mid-drag: overlay gone at once");
        ptr_step(app, edge.x0 + 120, edge.y0, 0, 16);
        lv_timer_handler();
        st_check(st, app_home_requests(app) == req0 + 2, "... and the release past 1/3 requests Home");
        /* The lead drops mid-drag on a short fast flick: the fling still counts. */
        s_tr_lead = 2000;
        tr_press_move(app, &edge, 20, 2, 16);
        st_check(st, ra_trans_dragging(), "lead 2000 ms: the Home slide runs (flick)");
        s_tr_lead = 100;
        ptr_step(app, edge.x0 + 60, edge.y0, 1, 16);
        lv_timer_handler();
        st_check(st, !ra_trans_active(), "lead 100 ms mid-flick: overlay gone at once");
        ptr_step(app, edge.x0 + 60, edge.y0, 0, 16);
        lv_timer_handler();
        st_check(st, app_home_requests(app) == req0 + 3, "... and the 60 px fling requests Home");
        s_tr_lead = -1;
        ra_trans_set_env(&env0);
        advance_ms(st, app, 60);
    }

    /* h. No Home picture (older resident, failed copy): wallpaper colour. */
    {
        const void *pic = ra_trans_home();
        ra_trans_set_home(NULL);
        int d = 72;                   /* short of 1/3: springs back */
        tr_press_move(app, &edge, d, 8, 16);
        snprintf(what, sizeof(what), "home fallback mid-drag");
        st_check(st, ra_trans_dragging() && ra_trans_bytes_held() == held_home + RA_TR_SLOT_BYTES,
                 "%s: a wallpaper buffer is held only during the gesture (%u bytes)", what, (unsigned)ra_trans_bytes_held());
        tr_shot_path(st, mid, sizeof(mid), "f11c_fallback");
        app_screenshot(app, mid);
        st_shot(st, app, "b5_f11c_home_fallback_mid_light");
        hs_check_frame(st, mid, rest, NULL, d, what);
        tr_hold_release(app, &edge, d, 120);
        advance_ms(st, app, 220);
        st_check(st, !ra_trans_active() && ra_trans_bytes_held() == 0, "%s: sprang back and freed", what);
        ra_trans_set_home(pic);
    }

    /* i. Landscape (F13): the Library has a landscape layout and the swipe
     *    to Home works there too; the slide uncovers the wallpaper (the
     *    Home picture is portrait). */
    {
        int req0 = app_home_requests(app);
        lv_display_t *disp = lv_display_get_default();
        app_set_tilt(app, 270);
        advance_ms(st, app, 1600);
        tr_press_move(app, &edge, 150, 8, 16);
        st_check(st, ra_trans_dragging() && ra_trans_kind() == RA_TR_HOME,
                 "landscape (%d x %d): the Library follows the finger to Home", (int)lv_display_get_horizontal_resolution(disp),
                 (int)lv_display_get_vertical_resolution(disp));
        tr_hold_release(app, &edge, 150, 0);
        advance_ms(st, app, 220);
        st_check(st, app_home_requests(app) == req0 + 1, "landscape: past 1/3 it requests Home (%d requests)",
                 app_home_requests(app) - req0);
        app_set_tilt(app, 0);
        advance_ms(st, app, 1600);
    }

    ptr_detach();
    app_destroy(app);
    free(home);
    st_check(st, !ra_trans_active() && ra_trans_bytes_held() == 0 && ra_trans_home() == NULL,
             "nothing held or lent after the app is gone");
    st_step_end(st, id, fb, NULL, "home slides parked: %u; Home pictures in light and dark",
                (unsigned)(ra_trans_count(RA_TR_OUT_DONE) - done0));
}

/* ========================================================================
 *  Phase S: F11b slides everywhere (played transitions)
 *
 *  Real taps (LVGL pointer reads) on: a Library row (the reader slides in
 *  from the right), the reader's Back (it slides off to the right), the
 *  Contents button and its Back, a chapter row, the gear and Settings
 *  Back, the Library gear and its Back, a Contents figure row (the viewer
 *  in from the right) and its Back, and the in-text figure row (the viewer
 *  zooms out of the row and back into it). Each one is caught mid-flight,
 *  checked pixel by pixel against the two screens at rest (moving screen,
 *  parallax + dim under it, or the zoom rect over the dimmed reader), kept
 *  as a golden in light and dark, and must settle within 200 ms with
 *  nothing held. Instant and a low lead switch at once.
 * ======================================================================== */

typedef struct {
    int kind, push;
    char before[1600], mid[1600], after[1600];
    lv_area_t row;           /* zoom: the row */
    int d;                   /* offset when mid was shot */
} sb_shot_t;

static void sb_path(st_t *st, char *out, size_t cap, const char *name)
{
    snprintf(out, cap, "%s/f11b_%s.bmp", st->sandbox, name);
}

/* After a tap that should play: catch it mid-flight, shoot, let it settle. */
static int sb_catch(st_t *st, app_t *app, sb_shot_t *s, const char *gname, const char *what)
{
    int ok = st_check(st, ra_trans_active() && !ra_trans_dragging() && ra_trans_kind() == s->kind,
                      "%s: the tap plays a transition (kind %d, want %d)", what, ra_trans_kind(), s->kind);
    if(!ok) {
        advance_ms(st, app, 260);
        return 0;
    }
    int D = ra_trans_distance(s->kind);
    int d0 = ra_trans_offset();
    st_check(st, d0 == (s->push ? D : 0), "%s: starts with the %s screen in place (offset %d)", what,
             s->push ? "old" : "moving", d0);
    advance_ms(st, app, 40);
    s->d = ra_trans_offset();
    st_check(st, s->d > 0 && s->d < D, "%s: mid-flight at %d of %d px", what, s->d, D);
    st_check(st, ra_trans_bytes_held() > 0, "%s: snapshots held only while it plays (%u bytes)", what,
             (unsigned)ra_trans_bytes_held());
    app_screenshot(app, s->mid);
    st->shot_mid = 1;
    st_shot(st, app, gname);
    st->shot_mid = 0;
    advance_ms(st, app, 180);
    const ra_trans_stats_t *ls = ra_trans_last();
    st_check(st, !ra_trans_active() && ls->outcome == RA_TR_OUT_DONE && ls->play == (s->push ? 2 : 1) &&
                 ls->kind == s->kind && ra_trans_bytes_held() == 0,
             "%s: settled within 220 ms and freed (outcome %d, play %d)", what, ls->outcome, ls->play);
    st_check(st, ls->frames >= 3 && ls->settle_frames == ls->frames,
             "%s: %u frames, all played (no finger)", what, (unsigned)ls->frames);
    /* Every theme takes the direct blit: a draw task left queued under the
     * overlay once sent each frame down the unscaled LVGL path. */
    st_check(st, ls->blit_parts > 0 && ls->direct_parts == ls->blit_parts,
             "%s: every overlay draw took the direct blit (%u of %u)", what, (unsigned)ls->direct_parts,
             (unsigned)ls->blit_parts);
    st_check(st, lv_anim_count_running() == 0 || s->kind == RA_TR_LIBRARY, "%s: no animation left", what);
    app_screenshot(app, s->after);
    return 1;
}

/* A played slide frame: the moving screen (after for PUSH, before for BACK)
 * displaced by d, the other one under it with parallax and dim. Rows
 * y >= ymax of the moving screen are not compared (the viewer's figure
 * streams in after its snapshot). */
static void sb_check_slide(st_t *st, const sb_shot_t *s, int ymax, const char *what)
{
    const char *moving = s->push ? s->after : s->before;
    const char *under = s->push ? s->before : s->after;
    int kind = s->kind, d = s->d;
    int D = ra_trans_distance(kind), lag = (D - d) / RA_TR_PARALLAX_DIV;
    int dim = RA_TR_DIM_MAX_OPA * (D - d) / D;
    int bad = 0, n_mov = 0, n_dst = 0;
    for(int y = 6; y < RA_UI_H; y += 23) {
        for(int x = 5; x < RA_UI_W; x += 19) {
            int a = kind == RA_TR_LIBRARY ? x : y;
            int sx = x, sy = y, mov, near_edge;
            if(kind == RA_TR_CONTENTS) {
                mov = a < D - d;
                near_edge = a >= D - d && a < D - d + RA_TR_SHADOW_PX + 2;
            }
            else {
                mov = a >= d;
                near_edge = a < d && a >= d - RA_TR_SHADOW_PX - 2;
            }
            if(near_edge) continue;
            uint32_t got = ep_pixel(s->mid, x, y), want;
            if(mov) {
                int src = kind == RA_TR_CONTENTS ? a + d : a - d;
                if(kind == RA_TR_LIBRARY) sx = src; else sy = src;
                if(sy >= ymax) continue;
                /* The state bar's contact shadow (6 px above its ledge) is
                 * an alpha edge: on dark paper the 16-bit snapshot's blend
                 * floors it up to 18 per channel darker than the 32-bit
                 * rest screen. The ledge itself is still compared. */
                if(kind != RA_TR_LIBRARY && sy >= RA_UI_BAR_Y - 6 && sy < RA_UI_BAR_Y) continue;
                /* The same for the open drawer's 10 px edge above its top
                 * (Settings opens from the drawer's gear). */
                if(kind != RA_TR_LIBRARY && sy >= RA_UI_SHEET_Y - 10 && sy < RA_UI_SHEET_Y) continue;
                want = ep_pixel(moving, sx, sy);
                n_mov++;
            }
            else {
                int src = kind == RA_TR_CONTENTS ? a - lag : a + lag;
                if(kind == RA_TR_LIBRARY) sx = src; else sy = src;
                uint32_t c = ep_pixel(under, sx, sy);
                want = 0;
                for(int k = 0; k < 3; k++)
                    want |= ((((c >> (8 * k)) & 255) * (uint32_t)(255 - dim) / 255) << (8 * k));
                n_dst++;
            }
            /* The same 16-bit floor under an L2 shadow corner of the page
             * beneath (a Settings segment's drop shadow, F6 moved the Theme
             * segments), and on a glyph's anti-aliased edge of the moving
             * screen (paragraph flow puts text under more sample points):
             * only ever darker, by at most 18 per channel. */
            if(!ep_near(got, want, 14)) {
                int floor_ok = 1;
                for(int k = 0; k < 3; k++) {
                    int g8 = (int)((got >> (8 * k)) & 255), w8 = (int)((want >> (8 * k)) & 255);
                    if(g8 > w8 + 14 || w8 - g8 > 18) floor_ok = 0;
                }
                if(floor_ok) continue;
            }
            /* RGB565 quantization in the transition snapshots. */
            if(!ep_near(got, want, 14)) {
                if(bad < 3) st_out(st, "    %s: (%d,%d) %s got %06x want %06x", what, x, y, mov ? "moving" : "under",
                                   (unsigned)got, (unsigned)want);
                bad++;
            }
        }
    }
    st_check(st, bad == 0 && n_mov > 0 && n_dst > 0,
             "%s: %s screen at %d px and the dimmed parallax one under it match the screens at rest (%d off of %d/%d)", what,
             s->push ? "incoming" : "outgoing", d, bad, n_mov, n_dst);
}

/* A zoom frame: inside the rect between the row and the full screen, the
 * viewer scaled (nearest); outside it, the reader dimmed by the progress. */
static void sb_check_zoom(st_t *st, const sb_shot_t *s, int viewer_ymax, const char *what)
{
    const char *viewer = s->push ? s->after : s->before;
    const char *reader = s->push ? s->before : s->after;
    /* e: how far the viewer has grown out of its row (0 .. D = full);
     * offset 0 is the top screen in full, as for a slide. */
    int D = ra_trans_distance(RA_TR_ZOOM), e = D - s->d;
    lv_area_t z = s->row, r;
    r.x1 = z.x1 - z.x1 * e / D;
    r.y1 = z.y1 - z.y1 * e / D;
    r.x2 = z.x2 + (RA_UI_W - 1 - z.x2) * e / D;
    r.y2 = z.y2 + (RA_UI_H - 1 - z.y2) * e / D;
    int rw = r.x2 - r.x1 + 1, rh = r.y2 - r.y1 + 1;
    int dim = RA_TR_DIM_MAX_OPA * e / D;
    int bad = 0, n_in = 0, n_out = 0;
    for(int y = 3; y < RA_UI_H; y += 13) {
        for(int x = 2; x < RA_UI_W; x += 11) {
            uint32_t got = ep_pixel(s->mid, x, y), want;
            int in = x >= r.x1 && x <= r.x2 && y >= r.y1 && y <= r.y2;
            if(in) {
                int sx = (x - r.x1) * RA_UI_W / rw, sy = (y - r.y1) * RA_UI_H / rh;
                if(sy >= viewer_ymax) continue;
                want = ep_pixel(viewer, sx, sy);
                n_in++;
            }
            else {
                uint32_t c = ep_pixel(reader, x, y);
                want = 0;
                for(int k = 0; k < 3; k++)
                    want |= ((((c >> (8 * k)) & 255) * (uint32_t)(255 - dim) / 255) << (8 * k));
                n_out++;
            }
            if(!ep_near(got, want, 14)) {
                if(bad < 3) st_out(st, "    %s: (%d,%d) %s got %06x want %06x", what, x, y, in ? "viewer" : "reader",
                                   (unsigned)got, (unsigned)want);
                bad++;
            }
        }
    }
    st_check(st, bad == 0 && n_in > 0 && n_out > 0,
             "%s: rect %d,%d..%d,%d holds the scaled viewer, the reader dimmed %d around it (%d off of %d/%d)", what,
             (int)r.x1, (int)r.y1, (int)r.x2, (int)r.y2, dim, bad, n_in, n_out);
}

/* Rev 4: a hidden control (Contents Back, now a swipe) gets a synthetic
 * click; a real tap needs it on screen. */
static void sb_tap(app_t *app, lv_obj_t *o)
{
    if(o == NULL) return;
    if(lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_send_event(o, LV_EVENT_CLICKED, NULL);
        lv_timer_handler();
        return;
    }
    cf_tap_obj(app, o, -1);
}
/* The drawer's controls are on screen only with the drawer open: open it
 * at once (no slide) before the screen at rest is shot. */
#define SB_SHEET(st, app, ui) do { if((ui) && !ra_ui_sheet_open(ui)) { ra_ui_set_sheet_open((ui), 1); advance_ms((st), (app), 40); } } while(0)

static void step_slides_everywhere(st_t *st, const app_opts_t *base)
{
    const char *id = "29";
    int fb = st_step_begin(st, id, "F11b slides everywhere: Library open, Back, Contents, chapter, Settings, Library Settings, Contents figure, figure zoom (real taps, mid-flight goldens light + dark, every frame on the direct blit, Instant, low lead)");
    if(st->o->figures_package_dir == NULL || access(st->o->figures_package_dir, F_OK) != 0) {
        st_check(st, 0, "figures fixture missing for F11b");
        st_step_end(st, id, fb, NULL, "no figures fixture");
        return;
    }
    char root[1400], books[1500], statedir[1500], cmd[3400];
    snprintf(root, sizeof(root), "%s/f11b", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -RL '%s' '%s/'", st->o->figures_package_dir, books);
    st_check(st, system(cmd) == 0, "could not stage the F11b library");
    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.theme = APP_THEME_LIGHT;
    ao.headless = st->o->use_window ? 0 : 1;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "F11b app failed: %s", err)) {
        st_step_end(st, id, fb, NULL, "no app");
        return;
    }
    const ra_trans_env_t env0 = *ra_trans_env();
    lv_timer_handler();
    ptr_attach();
    advance_ms(st, app, 40);
    sb_shot_t s;
    char what[96], g[96];
    int timers0 = -1;
    int kinds_done[5] = { 0 };
    ra_trans_set_enabled(1);
    int timers_round[2] = { -1, -1 };

    for(int t = 0; t < 2; t++) {
        const char *tn = t ? "dark" : "light";
        ra_ui_t *ui;

        /* 1. Library -> reader: the reader comes in from the right. */
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_LIBRARY;
        s.push = 1;
        sb_path(st, s.before, sizeof(s.before), "lib_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        app_screenshot(app, s.before);
        sb_tap(app, app_library_row(app, 0));
        snprintf(what, sizeof(what), "%s Library -> reader", tn);
        snprintf(g, sizeof(g), "a1_f11b_open_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) { sb_check_slide(st, &s, RA_UI_H, what); kinds_done[1]++; }
        ui = ui_of(app);
        if(!st_check(st, ui != NULL && !app_library_in_library(app), "%s: the reader is open", what)) break;
        if(t == 0) timers0 = tr_timer_count();
        if(t == 1 && ra_ui_settings(ui)->theme != RA_THEME_DARK) {
            ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_DARK);
            advance_ms(st, app, 40);
        }

        /* 2. Contents button: the reader slides up off Contents. */
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_CONTENTS;
        s.push = 0;
        sb_path(st, s.before, sizeof(s.before), "reader_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        SB_SHEET(st, app, ui);
        app_screenshot(app, s.before);
        sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE));
        snprintf(what, sizeof(what), "%s Contents open", tn);
        st_check(st, ra_ui_drawer_open(ui), "%s: Contents is open at once (state), pixels settle", what);
        snprintf(g, sizeof(g), "a2_f11b_contents_open_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) { sb_check_slide(st, &s, RA_UI_H, what); kinds_done[2]++; }

        /* 3. Contents Back: the reader comes back down. */
        char contents_rest[1600];
        sb_path(st, contents_rest, sizeof(contents_rest), "contents_rest");
        app_screenshot(app, contents_rest);
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_CONTENTS;
        s.push = 1;
        snprintf(s.before, sizeof(s.before), "%s", contents_rest);
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE));
        snprintf(what, sizeof(what), "%s Contents Back", tn);
        st_check(st, !ra_ui_drawer_open(ui), "%s: Contents closed at once", what);
        snprintf(g, sizeof(g), "a3_f11b_contents_back_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_UI_H, what);

        /* 4. A chapter row: the reader comes down on the new chapter. */
        SB_SHEET(st, app, ui);
        sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE));
        advance_ms(st, app, 260);
        int ch0 = app_chapter_index(app);
        int want_ch = ch0 == 0 ? 1 : 0;
        lv_obj_t *crow = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + want_ch);
        if(crow) {
            lv_obj_scroll_to_view(crow, LV_ANIM_OFF);
            advance_ms(st, app, 20);
        }
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_CONTENTS;
        s.push = 1;
        sb_path(st, s.before, sizeof(s.before), "contents_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        app_screenshot(app, s.before);
        sb_tap(app, crow);
        snprintf(what, sizeof(what), "%s chapter %d from Contents", tn, want_ch + 1);
        st_check(st, app_chapter_index(app) == want_ch && !ra_ui_drawer_open(ui), "%s: the chapter switched and Contents closed at once", what);
        snprintf(g, sizeof(g), "a4_f11b_chapter_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_UI_H, what);

        /* 5. Gear: the reader slides down off Settings; Settings Back. */
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_SETTINGS;
        s.push = 0;
        sb_path(st, s.before, sizeof(s.before), "reader_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        SB_SHEET(st, app, ui);
        app_screenshot(app, s.before);
        do_cmd(st, ui, RA_UI_BTN_SETTINGS, "Settings (no gear: the command a host key maps)");
        snprintf(what, sizeof(what), "%s Settings open", tn);
        st_check(st, ra_ui_settings_open(ui), "%s: Settings open at once", what);
        snprintf(g, sizeof(g), "a5_f11b_settings_open_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) { sb_check_slide(st, &s, RA_UI_H, what); kinds_done[3]++; }
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_SETTINGS;
        s.push = 1;
        sb_path(st, s.before, sizeof(s.before), "settings_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        app_screenshot(app, s.before);
        sb_tap(app, ra_setpanel_back(ra_ui_settings_panel(ui)));
        snprintf(what, sizeof(what), "%s Settings Back", tn);
        st_check(st, !ra_ui_settings_open(ui), "%s: Settings closed at once", what);
        snprintf(g, sizeof(g), "a6_f11b_settings_back_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_UI_H, what);

        /* 6. In-text figure row: the viewer zooms out of it; Back zooms in. */
        int slot = -1;
        int ms = fg_find_marker(app, &slot);
        if(ms >= 0) {
            ra_ui_scroll_to_sentence(ui, ms);
            advance_ms(st, app, 400);
        }
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_ZOOM;
        s.push = 1;
        sb_path(st, s.before, sizeof(s.before), "reader_fig_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "viewer_rest");
        snprintf(what, sizeof(what), "%s figure zoom from its row", tn);
        if(st_check(st, ms >= 0 && ra_ui_figure_row_area(ui, ms, &s.row), "%s: the figure row is on screen", what)) {
            app_screenshot(app, s.before);
            ptr_tap(app, 120, (s.row.y1 + s.row.y2) / 2);
            st_check(st, app_figure(app) != NULL && ra_ui_figure_waiting(ui) && !ra_trans_active() &&
                         !lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN) &&
                         lv_obj_has_flag(ra_figure_root(app_figure(app)), LV_OBJ_FLAG_HIDDEN),
                     "%s: the viewer loads hidden; the reader stays until the figure is in", what);
            int waited = 0;
            while(waited < RA_UI_FIG_WAIT_MS && ra_ui_figure_waiting(ui) && !ra_trans_active()) {
                advance_ms(st, app, 10);
                waited += 10;
            }
            st_check(st, ra_trans_active() && app_figure(app) && ra_figure_dsc(app_figure(app)) != NULL &&
                         waited < RA_UI_FIG_WAIT_MS,
                     "%s: the zoom starts once the figure is in (%d ms), never over 'Loading figure'", what, waited);
            snprintf(g, sizeof(g), "a7_f11b_figure_zoom_mid_%s", tn);
            /* The whole viewer is compared: the figure is in the snapshot. */
            if(sb_catch(st, app, &s, g, what)) { sb_check_zoom(st, &s, RA_UI_H, what); kinds_done[4]++; }
            fg_wait_loaded(st, app, 2000);
            advance_ms(st, app, 40);
            lv_area_t row = s.row;
            memset(&s, 0, sizeof(s));
            s.kind = RA_TR_ZOOM;
            s.push = 0;
            s.row = row;
            sb_path(st, s.before, sizeof(s.before), "viewer_rest");
            sb_path(st, s.mid, sizeof(s.mid), "mid");
            sb_path(st, s.after, sizeof(s.after), "after");
            app_screenshot(app, s.before);
            ra_figure_t *fig = app_figure(app);
            if(fig) fg_swipe_back(app);
            lv_timer_handler();      /* the host closes on its async call */
            snprintf(what, sizeof(what), "%s figure Back zooms into its row", tn);
            st_check(st, app_figure(app) == NULL && !lv_obj_has_flag(ra_ui_root(ui), LV_OBJ_FLAG_HIDDEN), "%s: the viewer is closed at once", what);
            snprintf(g, sizeof(g), "a8_f11b_figure_back_mid_%s", tn);
            if(sb_catch(st, app, &s, g, what)) sb_check_zoom(st, &s, RA_UI_H, what);
        }

        /* 7. A Contents figure row: the viewer comes in from the right; its
         * Back slides it off over Contents. */
        SB_SHEET(st, app, ui);
        sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE));
        advance_ms(st, app, 260);
        lv_obj_t *frow = ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0);
        if(frow) {
            lv_obj_scroll_to_view(frow, LV_ANIM_OFF);
            advance_ms(st, app, 20);
        }
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_LIBRARY;
        s.push = 1;
        sb_path(st, s.before, sizeof(s.before), "contents_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "viewer_rest");
        app_screenshot(app, s.before);
        sb_tap(app, frow);
        snprintf(what, sizeof(what), "%s Contents figure", tn);
        snprintf(g, sizeof(g), "a9_f11b_contents_figure_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_W_BAR_H - 2, what);
        fg_wait_loaded(st, app, 2000);
        advance_ms(st, app, 40);
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_LIBRARY;
        s.push = 0;
        sb_path(st, s.before, sizeof(s.before), "viewer_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        app_screenshot(app, s.before);
        {
            ra_figure_t *fig = app_figure(app);
            if(fig) fg_swipe_back(app);
            lv_timer_handler();
        }
        snprintf(what, sizeof(what), "%s Contents figure Back", tn);
        st_check(st, app_figure(app) == NULL && ra_ui_drawer_open(ui), "%s: back on Contents at once", what);
        snprintf(g, sizeof(g), "aa_f11b_contents_figure_back_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_UI_H, what);
        sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE));
        advance_ms(st, app, 260);

        /* 8. Reader Back: it slides off to the right over the Library. */
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_LIBRARY;
        s.push = 0;
        sb_path(st, s.before, sizeof(s.before), "reader_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "lib_rest");
        SB_SHEET(st, app, ui);
        app_screenshot(app, s.before);
        do_cmd(st, ui, RA_UI_BTN_LIBRARY, "reader Back (no button: the command a host key maps)");
        snprintf(what, sizeof(what), "%s reader Back", tn);
        st_check(st, app_library_in_library(app), "%s: the Library is back at once", what);
        snprintf(g, sizeof(g), "ab_f11b_back_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_UI_H, what);

        /* 9. Library gear and its Back. */
        lv_obj_t *gear = app_library_settings_button(app);
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_SETTINGS;
        s.push = 0;
        sb_path(st, s.before, sizeof(s.before), "lib_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "libset_rest");
        app_screenshot(app, s.before);
        sb_tap(app, gear);
        snprintf(what, sizeof(what), "%s Library Settings", tn);
        snprintf(g, sizeof(g), "ac_f11b_library_settings_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_UI_H, what);
        lv_obj_t *lsb = app_library_setpanel(app) ? ra_setpanel_back(app_library_setpanel(app)) : NULL;
        memset(&s, 0, sizeof(s));
        s.kind = RA_TR_SETTINGS;
        s.push = 1;
        sb_path(st, s.before, sizeof(s.before), "libset_rest");
        sb_path(st, s.mid, sizeof(s.mid), "mid");
        sb_path(st, s.after, sizeof(s.after), "after");
        app_screenshot(app, s.before);
        sb_tap(app, lsb);
        snprintf(what, sizeof(what), "%s Library Settings Back", tn);
        snprintf(g, sizeof(g), "ad_f11b_library_settings_back_mid_%s", tn);
        if(sb_catch(st, app, &s, g, what)) sb_check_slide(st, &s, RA_UI_H, what);
        if(t == 0 && gear) {
            /* The dark pass: Dark chosen on the Library's own panel with real
             * taps (Instant for this one round trip). */
            ra_trans_set_enabled(0);
            sb_tap(app, gear);
            lv_obj_t *dk = app_library_setpanel(app) ?
                ra_setpanel_segment(app_library_setpanel(app), RA_UI_BTN_SET_DARK - RA_UI_BTN_SET_LIGHT) : NULL;
            sb_tap(app, dk);
            sb_tap(app, lsb);
            ra_trans_set_enabled(1);
            advance_ms(st, app, 40);
            st_check(st, ra_theme_get() == RA_THEME_DARK && !ra_trans_active(), "Dark chosen on the Library's panel");
        }
        advance_ms(st, app, 40);
        timers_round[t] = tr_timer_count();
    }
    st_check(st, kinds_done[1] == 2 && kinds_done[2] == 2 && kinds_done[3] == 2 && kinds_done[4] == 2,
             "every kind played in both themes (Library %d, Contents %d, Settings %d, Zoom %d)", kinds_done[1], kinds_done[2],
             kinds_done[3], kinds_done[4]);
    if(timers0 >= 0) st_out(st, "    timers: %d at the first open, %d now", timers0, tr_timer_count());
    st_check(st, app_library_in_library(app) && timers_round[0] > 0 && timers_round[1] == timers_round[0] &&
                     lv_anim_count_running() == 0,
             "back in the Library after each full round: %d then %d timers, no animation left (%d)",
             timers_round[0], timers_round[1], (int)lv_anim_count_running());

    /* 10. Instant: no overlay anywhere, the same switches. */
    {
        ra_trans_set_enabled(0);
        sb_tap(app, app_library_row(app, 0));
        st_check(st, !ra_trans_active() && !app_library_in_library(app), "Instant: the Library row opens the reader with no overlay");
        ra_ui_t *ui = ui_of(app);
        if(ui) {
            ra_ui_choose_setting(ui, RA_UI_SET_TRANS, RA_TRANS_INSTANT);
            SB_SHEET(st, app, ui);
            sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE));
            st_check(st, !ra_trans_active() && ra_ui_drawer_open(ui), "Instant: Contents opens with no overlay");
            sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE));
            st_check(st, !ra_trans_active() && !ra_ui_drawer_open(ui), "Instant: Contents Back with no overlay");
            ra_ui_choose_setting(ui, RA_UI_SET_TRANS, RA_TRANS_SLIDE);
            st_check(st, ra_trans_enabled(), "Slide again enables played transitions");
        }
    }

    /* 11. The lead guard: refused at a low lead, snapped when it drops. */
    {
        ra_ui_t *ui = ui_of(app);
        ra_trans_env_t env = env0;
        env.lead_ms = tr_test_lead;
        ra_trans_set_env(&env);
        s_tr_lead = 120;
        uint32_t low0 = ra_trans_count(RA_TR_OUT_LOW_LEAD);
        SB_SHEET(st, app, ui);
        if(ui) ra_ui_command(ui, RA_UI_BTN_SETTINGS);
        st_check(st, ui && !ra_trans_active() && ra_ui_settings_open(ui) && ra_trans_count(RA_TR_OUT_LOW_LEAD) == low0 + 1,
                 "low lead: the gear opens Settings at once, no overlay (refused)");
        s_tr_lead = 2000;
        if(ui) sb_tap(app, ra_setpanel_back(ra_ui_settings_panel(ui)));
        st_check(st, ra_trans_active(), "healthy lead: Settings Back plays");
        advance_ms(st, app, 40);
        s_tr_lead = 150;
        advance_ms(st, app, 20);
        st_check(st, !ra_trans_active() && ra_trans_last()->outcome == RA_TR_OUT_SNAP_LEAD && ra_trans_bytes_held() == 0 &&
                     ui && !ra_ui_settings_open(ui),
                 "lead drop mid-flight: snapped to the end, freed (outcome %d)", ra_trans_last()->outcome);
        ra_trans_set_env(&env0);
        s_tr_lead = -1;
    }

    /* 12. Cost per kind on this machine (one of each, real clock). */
    {
        ra_ui_t *ui = ui_of(app);
        ra_trans_env_t env = env0;
        env.now_us = tr_real_us;
        ra_trans_set_env(&env);
        struct { const char *name; int btn; int back; } k[3] = {
            { "contents", RA_UI_BTN_DRAWER_TOGGLE, RA_UI_BTN_DRAWER_DONE },
            { "settings", RA_UI_BTN_SETTINGS, -1 },
            { "library", RA_UI_BTN_LIBRARY, -1 },
        };
        for(int i = 0; ui && i < 3; i++) {
            SB_SHEET(st, app, ui);
            ra_ui_command(ui, k[i].btn);
            advance_ms(st, app, 260);
            const ra_trans_stats_t *ls = ra_trans_last();
            st_out(st, "    F11b mock cost %s: snapshots %.2f ms, %u frames, blit avg %u us worst %u us", k[i].name,
                   ls->snap_us / 1000.0, (unsigned)ls->frames, ls->blit_parts ? (unsigned)(ls->blit_us_sum / ls->blit_parts) : 0,
                   (unsigned)ls->blit_us_max);
            if(k[i].back >= 0) sb_tap(app, ra_ui_button(ui, k[i].back));
            else if(k[i].btn == RA_UI_BTN_SETTINGS) sb_tap(app, ra_setpanel_back(ra_ui_settings_panel(ui)));
            advance_ms(st, app, 260);
        }
        ra_trans_set_env(&env0);
    }
    ra_theme_set(RA_THEME_LIGHT);
    ptr_detach();
    app_destroy(app);
    st_check(st, !ra_trans_active() && ra_trans_bytes_held() == 0, "nothing held after the app is gone");
    st_step_end(st, id, fb, NULL, "played: %u done, %u snapped, %u refused (lead)", (unsigned)ra_trans_count(RA_TR_OUT_DONE),
                (unsigned)ra_trans_count(RA_TR_OUT_SNAP_LEAD), (unsigned)ra_trans_count(RA_TR_OUT_LOW_LEAD));
}

/* ---- F12: the vertical scrolling reader -------------------------------- */

static int32_t s_sc_lead = -1;
static int32_t sc_test_lead(void) { return s_sc_lead; }

/* Advance the virtual clock with the pool bound checked at every frame. */
static int sc_advance(st_t *st, app_t *app, int ms, int *live_max)
{
    int bad = 0;
    for(int t = 0; t < ms; t += 10) {
        advance_ms(st, app, 10);
        ra_ui_t *ui = ui_of(app);
        if(ui == NULL) continue;
        int lr = ra_ui_live_rows(ui);
        if(lr > *live_max) *live_max = lr;
        if(ra_ui_row_objects(ui) > RA_UI_MAX_LIVE_ROWS) bad++;
    }
    return bad;
}


/* ======================================================================== *
 *  F13 landscape (docs/ux/landscape-spec.md Rev 3/4, section 9)            *
 * ======================================================================== */

/* A point in logical landscape pixels through the real LVGL pointer: the
 * panel is still 240 x 432, LVGL rotates the reading once (as hb_lv_surface
 * on the device), so the test sends the physical point. */
static void land_step(app_t *app, int lx, int ly, int down, int ms)
{
    ptr_step(app, lx, ly, down, ms);   /* ptr_step sends the panel point */
}
static void land_tap(st_t *st, app_t *app, int lx, int ly)
{
    land_step(app, lx, ly, 1, 0);
    lv_timer_handler();
    land_step(app, lx, ly, 1, 30);
    lv_timer_handler();
    land_step(app, lx, ly, 0, 10);
    lv_timer_handler();
    advance_ms(st, app, 20);
}
static void land_drag(st_t *st, app_t *app, int x0, int y0, int x1, int y1, int n, int hold_ms)
{
    land_step(app, x0, y0, 1, 0);
    lv_timer_handler();
    for(int i = 1; i <= n; i++) {
        land_step(app, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, 1, 20);
        lv_timer_handler();
    }
    for(int t = 0; t < hold_ms; t += 20) { land_step(app, x1, y1, 1, 20); lv_timer_handler(); }
    land_step(app, x1, y1, 0, 10);
    lv_timer_handler();
    advance_ms(st, app, 20);
}
static int obj_shown(lv_obj_t *o) { return o && lv_obj_is_visible(o); }

static void step_landscape(st_t *st, const app_opts_t *base)
{
    const char *id = "30";
    int fb = st_step_begin(st, id, "F13 landscape (Orientation setting, debounce and lockout, never mid-gesture, reader 432x240 with the state pill, every panel in landscape, anchor kept, round trip exact, no audio calls; real pointer; goldens light + dark)");
    char root[1400], statep[1500];
    snprintf(root, sizeof(root), "%s/f13", st->sandbox);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    snprintf(statep, sizeof(statep), "%s/f13.state", root);
    app_opts_t ao = *base;
    ao.state_path = statep;
    ao.fresh = 1;
    ao.start_playing = 1;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "F13 app failed: %s", err)) return;
    lv_timer_handler();
    ptr_attach();
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    mock_backend_t *be = app_backend(app);
    if(!st_check(st, ui && ch && be, "F13 reader open")) goto done;
    advance_ms(st, app, 9000);                  /* narration a few sentences in */
    st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT && app_rotations(app) == 0, "starts in portrait without a sample");

    /* 1. Debounce: 270 must hold 300 ms on top of the platform's 200. A
     *    wobble that turns back in time commits nothing. */
    int32_t seeks0 = mock_backend_seek_count(be);
    int32_t pos0 = mock_backend_position(be);
    app_set_tilt(app, 90);                      /* the other landscape: no vote */
    advance_ms(st, app, 600);
    st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "90 (Home on the right) is no vote: stays portrait");
    app_set_tilt(app, 270);
    advance_ms(st, app, 150);
    app_set_tilt(app, 0);
    advance_ms(st, app, 200);
    st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT && app_orient(app)->cancelled >= 1,
             "a wobble that turns back within 300 ms commits nothing (cancelled %u)", (unsigned)app_orient(app)->cancelled);
    int sp_before = ra_ui_state(ui)->active_sentence;
    int32_t rel_before = ra_ui_row_top(ui, sp_before) - ra_ui_scroll_y(ui);
    app_set_tilt(app, 270);
    advance_ms(st, app, 250);
    st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "not yet after 250 ms");
    advance_ms(st, app, 100);
    st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE && app_rotations(app) == 1, "landscape after the 300 ms settle (rotations %u)",
             (unsigned)app_rotations(app));
    lv_obj_update_layout(lv_screen_active());

    /* 2. Geometry: 432 x 240, the text page full width, the state pill
     *    from the layout table (bottom centre, as in portrait), no bars. */
    {
        lv_display_t *d = lv_display_get_default();
        st_check(st, lv_display_get_horizontal_resolution(d) == 432 && lv_display_get_vertical_resolution(d) == 240,
                 "logical screen 432 x 240 (%d x %d)", (int)lv_display_get_horizontal_resolution(d),
                 (int)lv_display_get_vertical_resolution(d));
        lv_area_t p, t;
        lv_obj_get_coords(ra_ui_pill(ui), &p);
        lv_obj_get_coords(ra_ui_text_area(ui), &t);
        st_check(st, obj_shown(ra_ui_pill(ui)) && p.x2 + 1 == 432 - RA_COMP_FLOAT_RIGHT && p.y1 == ra_layout()->pill_y && p.y2 < 240,
                 "the state pill is at the bottom right (%d..%d x %d..%d)", (int)p.x1, (int)p.x2 + 1, (int)p.y1, (int)p.y2 + 1);
        st_check(st, lv_area_get_height(&p) + 8 >= 44 && lv_area_get_width(&p) >= 44, "the pill is a 44 px target (%d x %d + 4 px)",
                 (int)lv_area_get_width(&p), (int)lv_area_get_height(&p));
        st_check(st, t.x1 == 0 && t.x2 == 431 && t.y1 == 0 && t.y2 == 239, "the text page is 0..432 x 0..240 (%d..%d x %d..%d)",
                 (int)t.x1, (int)t.x2 + 1, (int)t.y1, (int)t.y2 + 1);
        st_check(st, !obj_shown(ra_ui_button(ui, RA_UI_BTN_SETTINGS)), "no top bar in landscape (Rev 4)");
        st_check(st, ra_ui_pill_kind(ui) == RA_PILL_PLAYING, "the pill shows the play state (kind %d)", ra_ui_pill_kind(ui));
    }
    /* 3. The spoken sentence keeps its place: same relative height within
     *    one line pitch, no seek, the clock ran on. */
    {
        int sp = ra_ui_state(ui)->active_sentence;
        int32_t rel = ra_ui_row_top(ui, sp) - ra_ui_scroll_y(ui);
        int pitch = lv_font_get_line_height(ra_font_body) + RA_UI_TEXT_LINE_SPACE;
        int32_t want = rel_before * 240 / RA_UI_TEXT_COL_H;   /* the portrait view is 400 px (Rev 4) */
        st_check(st, sp == sp_before || sp == sp_before + 1, "same spoken sentence (%d -> %d)", sp_before, sp);
        int at_end = ra_ui_scroll_y(ui) == 0 || ra_ui_scroll_y(ui) == ra_ui_scroll_max(ui);   /* no further to go */
        st_check(st, sp != sp_before || at_end || (rel - want <= pitch && want - rel <= pitch),
                 "the spoken line stays at the same relative height (%d px of 400 -> %d px of 240, want %d +- %d)",
                 (int)rel_before, (int)rel, (int)want, pitch);
        st_check(st, mock_backend_seek_count(be) == seeks0 && mock_backend_playing(be) && mock_backend_position(be) > pos0,
                 "rotating made no audio call: no seek, still playing, the clock ran on (%d -> %d ms)", (int)pos0,
                 (int)mock_backend_position(be));
        st_out(st, "    rotate: re-measure %u ms, anchor %d", (unsigned)ra_ui_layout_stats(ui)->last_measure_ms,
               (int)ra_ui_layout_stats(ui)->last_anchor);
    }
    st_shot(st, app, "9x_land_reader_playing_light");

    /* 4. Real pointer: a tap on a sentence seeks to it. */
    {
        int32_t s0 = mock_backend_seek_count(be);
        int target = ra_ui_state(ui)->active_sentence + 1;
        int32_t y = ra_ui_row_top(ui, target) - ra_ui_scroll_y(ui) + 6;
        if(y > 0 && y < 230) {
            land_tap(st, app, 200, (int)y);
            advance_ms(st, app, 150);
            st_check(st, mock_backend_seek_count(be) == s0 + 1 && ra_ui_state(ui)->active_sentence == target,
                     "a real tap on a landscape sentence seeks to it (sentence %d, active %d)", target,
                     ra_ui_state(ui)->active_sentence);
        }
        else st_check(st, 0, "next sentence not on screen (y %d)", (int)y);
    }
    /* 5. Real pointer: a drag on the text browses away; the pill shows the
     *    now-reading glyph; a tap on the pill glides back to the voice. */
    {
        int32_t smax = ra_ui_scroll_max(ui), sy = ra_ui_scroll_y(ui);
        st_out(st, "    landscape column: scroll %d of %d", (int)sy, (int)smax);
        if(sy > smax / 2) land_drag(st, app, 200, 40, 200, 220, 14, 120);    /* toward the start */
        else land_drag(st, app, 200, 200, 200, 40, 14, 120);   /* above the bottom pull zone */
        advance_ms(st, app, 400);
        st_check(st, !ra_ui_state(ui)->follow && ra_ui_pill_kind(ui) == RA_PILL_BROWSING,
                 "a drag browses away; the pill shows the now-reading glyph (follow %d, kind %d)", ra_ui_state(ui)->follow,
                 ra_ui_pill_kind(ui));
        st_shot(st, app, "9x_land_reader_browsing_light");
        land_tap(st, app, 400, ra_layout()->pill_y + 20);
        advance_ms(st, app, 400);
        st_check(st, ra_ui_state(ui)->follow && ra_ui_pill_kind(ui) == RA_PILL_PLAYING && app_layout(app) == RA_LAYOUT_LANDSCAPE,
                 "a tap on the pill glides back to the voice (follow %d)", ra_ui_state(ui)->follow);
    }
    /* 6. Never mid-gesture: a turn while a finger is down waits for the
     *    release; then it commits in that frame. */
    {
        uint32_t r0 = app_rotations(app);
        advance_ms(st, app, 1100);              /* past the lockout */
        land_step(app, 200, 120, 1, 0);
        lv_timer_handler();
        app_set_tilt(app, 0);
        for(int t = 0; t < 700; t += 20) { land_step(app, 200, 120, 1, 20); lv_timer_handler(); }
        st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE && app_rotations(app) == r0,
                 "a turn under a held finger waits (deferred %u)", (unsigned)app_orient(app)->deferred);
        land_step(app, 200, 120, 0, 10);
        lv_timer_handler();
        advance_ms(st, app, 30);
        st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT && app_rotations(app) == r0 + 1,
                 "it commits right after the release");
        /* Lockout: turning back at once waits 1000 ms after the commit. */
        app_set_tilt(app, 270);
        advance_ms(st, app, 500);
        st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "a second turn within the 1000 ms lockout waits");
        advance_ms(st, app, 700);
        st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE, "then commits");
    }
    /* 7. Round trip while paused and browsing: the exact offset comes back. */
    {
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 200);
        ra_ui_scroll_to(ui, ra_ui_scroll_y(ui) + 37);
        advance_ms(st, app, 400);
        int32_t y_land = ra_ui_scroll_y(ui);
        int top = ra_ui_column_hit(ui, 10);
        ra_ui_set_settings(ui, ra_ui_settings(ui));
        app_set_tilt(app, 0);
        advance_ms(st, app, 1400);
        st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "back to portrait");
        app_set_tilt(app, 270);
        advance_ms(st, app, 1400);
        st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE && ra_ui_scroll_y(ui) == y_land,
                 "a round trip restores the exact scroll offset (%d -> %d)", (int)y_land, (int)ra_ui_scroll_y(ui));
        (void)top;
        /* S1: idle in landscape does no LVGL writes. */
        advance_ms(st, app, 200);
        ra_ui_reset_counters(ui);
        advance_ms(st, app, 1000);
        st_check(st, ra_ui_refresh_count(ui) >= 9 && ra_ui_lv_set_count(ui) == 0,
                 "S1: paused idle polls in landscape do 0 LVGL sets (sets=%u over %u refreshes)",
                 (unsigned)ra_ui_lv_set_count(ui), (unsigned)ra_ui_refresh_count(ui));
        st_shot(st, app, "9x_land_reader_paused_light");
        ra_ui_follow(ui);
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 300);
    }
    /* 8. The drawer and Settings have landscape layouts (F13): the pill tap
     *    and the pull up from the bottom open the drawer, the top-edge drag
     *    Settings, all in landscape. Settings Orientation locks the layout. */
    {
        land_tap(st, app, 400, ra_layout()->pill_y + 20);
        advance_ms(st, app, 400);
        lv_area_t sa;
        lv_obj_get_coords(ra_ui_sheet(ui), &sa);
        st_check(st, ra_ui_sheet_open(ui) && app_layout(app) == RA_LAYOUT_LANDSCAPE && sa.x2 == 431 && sa.y2 == 239,
                 "a tap on the pill opens the drawer, in landscape (%d..%d x %d..%d)", (int)sa.x1, (int)sa.x2 + 1, (int)sa.y1,
                 (int)sa.y2 + 1);
        st_shot(st, app, "9x_land_drawer_light");
        ra_ui_set_sheet_open(ui, 0);
        advance_ms(st, app, 40);
        land_drag(st, app, 200, 236, 200, 120, 8, 0);     /* up from the bottom edge */
        advance_ms(st, app, 400);
        st_check(st, ra_ui_sheet_open(ui) && app_layout(app) == RA_LAYOUT_LANDSCAPE, "a pull up from the bottom opens the drawer");
        ra_ui_set_sheet_open(ui, 0);
        advance_ms(st, app, 40);
        land_drag(st, app, 200, 6, 200, 120, 8, 0);        /* down from the top edge */
        advance_ms(st, app, 400);
        st_check(st, ra_ui_settings_open(ui) && app_layout(app) == RA_LAYOUT_LANDSCAPE,
                 "a drag down from the top edge opens Settings (in landscape)");
        /* Orientation is the last row: scroll the rows to their end. */
        ra_setpanel_scroll_to(ra_ui_settings_panel(ui), 10000);
        lv_obj_update_layout(lv_screen_active());
        lv_obj_t *seg = ra_ui_button(ui, RA_UI_BTN_SET_ORIENT_PORTRAIT);
        lv_area_t a;
        lv_obj_get_coords(seg, &a);
        st_check(st, a.x1 > 18 && a.x2 < 414 && lv_area_get_width(&a) >= 60 && a.y1 >= RA_COMP_HEADER_H && a.y2 < 240,
                 "Orientation Portrait segment in the full-width track, on screen at the end of the rows (%d,%d..%d)", (int)a.x1,
                 (int)a.y1, (int)a.y2);
        st_shot(st, app, "9x_settings_orientation_light");
        land_tap(st, app, (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
        seg = ra_ui_button(ui, RA_UI_BTN_SET_ORIENT_PORTRAIT);   /* the turn built the panel again */
        st_check(st, ra_ui_settings(ui)->orientation == RA_ORIENT_PORTRAIT && lv_obj_has_state(seg, LV_STATE_CHECKED),
                 "a real tap picks Portrait (orientation %d)", ra_ui_settings(ui)->orientation);
        char cfg[192];
        int n = ra_settings_write(ra_ui_settings(ui), cfg, (int)sizeof(cfg));
        st_check(st, n > 0 && strstr(cfg, "orientation=portrait\n") != NULL, "settings.cfg gets orientation=portrait");
        ra_settings_t back;
        ra_settings_parse(cfg, n, &back);
        st_check(st, back.orientation == RA_ORIENT_PORTRAIT, "and parses back");
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 1500);
        st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "the Portrait lock holds while the device is sideways");
        ra_ui_set_settings_open(ui, 1);
        advance_ms(st, app, 40);
        app_set_tilt(app, 0);
        ra_setpanel_scroll_to(ra_ui_settings_panel(ui), 10000);
        lv_obj_update_layout(lv_screen_active());
        lv_obj_t *land = ra_ui_button(ui, RA_UI_BTN_SET_ORIENT_LANDSCAPE);
        lv_obj_get_coords(land, &a);
        land_tap(st, app, (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 40);
        st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE, "the Landscape lock holds while the device is upright");
        ra_ui_choose_setting(ui, RA_UI_SET_ORIENT, RA_ORIENT_AUTO);
        advance_ms(st, app, 1400);    /* settle + the lockout after the lock's commit */
        st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "Auto follows the device again");
        app_set_tilt(app, 270);
        advance_ms(st, app, 1400);
        st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE, "and turns with it");
    }
    /* 9. Dark, and 50 turns while playing make no audio call. */
    {
        ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_DARK);
        advance_ms(st, app, 100);
        st_shot(st, app, "9x_land_reader_playing_dark");
        int32_t s0 = mock_backend_seek_count(be);
        int32_t p0 = mock_backend_position(be);
        uint32_t r0 = app_rotations(app);
        int32_t dur = mock_backend_duration(be);
        int paused = 0;
        for(int i = 0; i < 50; i++) {
            app_set_tilt(app, (i & 1) ? 270 : 0);
            advance_ms(st, app, 1400);
            if(!mock_backend_playing(be) && mock_backend_position(be) < dur - 2000) paused++;
        }
        st_check(st, app_rotations(app) == r0 + 50, "50 turns, 50 rotations (%u)", (unsigned)(app_rotations(app) - r0));
        st_check(st, mock_backend_seek_count(be) == s0 && paused == 0 && mock_backend_position(be) > p0,
                 "50 turns while playing: no seek, never paused before the chapter end, the clock ran on (%d ms, %d paused)",
                 (int)(mock_backend_position(be) - p0), paused);
        ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_LIGHT);
        advance_ms(st, app, 40);
    }
    app_set_tilt(app, 0);
    advance_ms(st, app, 1400);

done:
    ptr_detach();
    if(app) app_destroy(app);
    ra_theme_set(RA_THEME_LIGHT);
    st_step_end(st, id, fb, NULL, "debounce, lockout, deferral, pill, panels in landscape, anchor, round trip, locks, 50 turns without audio calls");
}

static void step_scroll(st_t *st, const app_opts_t *base)
{
    const char *id = "28";
    int fb = st_step_begin(st, id, "F12 vertical scrolling reader (real pointer drags: slow drag, fling, catch, overscroll bounce, low-lead guard, auto-follow, Now reading, glide back, edge drags; pool bound; goldens light + dark)");
    char root[1400], statep[1500];
    snprintf(root, sizeof(root), "%s/f12", st->sandbox);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    snprintf(statep, sizeof(statep), "%s/f12.state", root);
    app_opts_t ao = *base;
    ao.state_path = statep;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "F12 app failed: %s", err)) return;
    lv_timer_handler();
    ptr_attach();
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    const ra_trans_env_t env0 = *ra_trans_env();
    int live_max = 0, pool_bad = 0;
    ra_ui_scroll_stats_t s0, s1;
    if(!st_check(st, ui && ch, "F12 reader open")) goto done;
    ra_font_family_set(RA_FONT_INTER);       /* the longer column of the two fonts */
    ra_ui_refresh(ui);
    advance_ms(st, app, 40);
    int32_t max = ra_ui_scroll_max(ui);
    st_out(st, "    column: %d rows, %d px, scroll max %d, %d row labels", ch->sentence_count, (int)ra_ui_column_h(ui), (int)max,
           ra_ui_row_objects(ui));
    /* Paragraph flow packs the fixture chapter tighter: about 75 px past
     * the 400 px view in Inter. */
    st_check(st, max >= 60, "the fixture chapter scrolls (max %d; Rev 4 shows 400 px of it)", (int)max);
    st_check(st, !lv_obj_is_visible(ra_ui_scrollbar(ui)), "the scroll thumb hides at rest");

    /* 1. Slow drag: the column tracks the finger read by read; the release
     *    carries no speed, so it stops where the finger left it. */
    ra_ui_scroll_stats(ui, &s0);
    int32_t seeks = mock_backend_seek_count(app_backend(app));
    {
        int track_bad = 0;
        int32_t y0 = ra_ui_scroll_y(ui), anchor = -1;
        int y_end = 220;
        ptr_step(app, 120, 320, 1, 0);
        lv_timer_handler();
        for(int i = 1; i <= 20; i++) {
            int y = 320 - 5 * i;
            if(anchor >= 0 && y0 + (anchor - y) > max) { y_end = y + 5; break; }   /* Rev 4: a short column, stay inside it */
            ptr_step(app, 120, y, 1, 20);
            lv_timer_handler();
            if(ra_ui_scroll_dragging(ui)) {
                if(anchor < 0) anchor = y + (int)(ra_ui_scroll_y(ui) - y0);
                if(ra_ui_scroll_y(ui) != y0 + (anchor - y)) track_bad++;
            }
        }
        for(int t = 0; t < 120; t += 20) { ptr_step(app, 120, y_end, 1, 20); lv_timer_handler(); }
        ptr_step(app, 120, y_end, 0, 10);
        lv_timer_handler();
        st_check(st, anchor >= 0 && track_bad == 0, "slow drag: the column moves with the finger on every read (%d off)", track_bad);
        st_check(st, ((ra_ui_scroll_y(ui) >= y0 + 80 && ra_ui_scroll_y(ui) <= y0 + 100) || max < 150) && !ra_ui_scroll_moving(ui),
                 "slow drag: 100 px up scrolls %d px and stops there", (int)(ra_ui_scroll_y(ui) - y0));
        st_check(st, mock_backend_seek_count(app_backend(app)) == seeks, "a drag never seeks");
        st_shot(st, app, "95_scroll_dragged_light");
        /* the scroll thumb shows under the finger, holds 1 s, fades out by
         * 1.2 s; fixed fades over the moving text (real pointer) */
        {
            lv_obj_t *th = ra_ui_scrollbar(ui);
            lv_area_t ta;
            lv_obj_update_layout(th);
            lv_obj_get_coords(th, &ta);
            int opa0 = ra_comp_scroll_thumb_opa(th);
            st_check(st, lv_obj_is_visible(th) && opa0 > 0 && lv_area_get_width(&ta) == 4 && ta.x1 == RA_UI_SCROLLBAR_X &&
                         ta.y1 >= RA_UI_TEXT_COL_Y + RA_UI_FADE_TOP &&
                         ta.y2 < RA_UI_TEXT_COL_Y + RA_UI_TEXT_COL_H - RA_UI_FADE_BOTTOM,
                     "scroll thumb: shown after a drag (opa %d, %d..%d x %d..%d)", opa0, (int)ta.x1, (int)ta.x2 + 1,
                     (int)ta.y1, (int)ta.y2 + 1);
            advance_ms(st, app, 900);
            st_check(st, ra_comp_scroll_thumb_opa(th) == opa0, "scroll thumb: held for 1 s");
            advance_ms(st, app, 400);
            st_check(st, !lv_obj_is_visible(th) && ra_comp_scroll_thumb_opa(th) == 0, "scroll thumb: faded out after 1.2 s");
            lv_area_t top, bottom;
            st_check(st, ra_comp_edges_fades(ra_ui_edges(ui), &top, &bottom) &&
                         lv_area_get_height(&top) == RA_UI_FADE_TOP && lv_area_get_height(&bottom) == ra_layout()->away_fade,
                     "the fixed edge gradients cover both sides of the moving text");
        }
    }

    /* 2. Fling: a quick flick keeps going, slows and stops by itself. */
    ra_ui_scroll_to(ui, 0);
    advance_ms(st, app, 40);
    {
        SWIPE_FAST(app, 120, 300, 120, 240);
        int mv = ra_ui_scroll_moving(ui);
        int32_t at_release = ra_ui_scroll_y(ui);
        pool_bad += sc_advance(st, app, 2000, &live_max);
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, mv == 1 || (mv == 2 && ra_ui_scroll_y(ui) == max), "fling: the column keeps moving after the release (%d)", mv);
        st_check(st, s1.flings > s0.flings && ra_ui_scroll_y(ui) > at_release && !ra_ui_scroll_moving(ui),
                 "fling: momentum carries it on and stops (%d -> %d, flings %u)", (int)at_release, (int)ra_ui_scroll_y(ui),
                 (unsigned)s1.flings);
        st_check(st, ra_ui_scroll_y(ui) >= 0 && ra_ui_scroll_y(ui) <= max, "fling: stops inside the column (%d of %d)",
                 (int)ra_ui_scroll_y(ui), (int)max);
        st_out(st, "    fling: %d frames, %u ms, worst frame %u ms", (int)s1.frames, (unsigned)s1.ms, (unsigned)s1.worst_ms);
    }

    /* 3. Momentum stop: a finger on the moving column stops it, and that
     *    press is no tap (no seek). */
    ra_ui_scroll_to(ui, 0);
    advance_ms(st, app, 40);
    {
        ra_ui_scroll_stats(ui, &s0);
        SWIPE_FAST(app, 120, 300, 120, 240);
        advance_ms(st, app, 20);
        int mv = ra_ui_scroll_moving(ui);
        seeks = mock_backend_seek_count(app_backend(app));
        ptr_step(app, 120, 200, 1, 0);
        lv_timer_handler();
        int32_t caught = ra_ui_scroll_y(ui);
        int still = !ra_ui_scroll_moving(ui);
        ptr_step(app, 120, 200, 1, 40);
        lv_timer_handler();
        ptr_step(app, 120, 200, 0, 10);
        lv_timer_handler();
        advance_ms(st, app, 200);
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, mv != 0 && still && ra_ui_scroll_y(ui) == caught && s1.catches == s0.catches + 1,
                 "momentum stop: a press catches the moving column where it is (%d, catches %u -> %u)", (int)caught,
                 (unsigned)s0.catches, (unsigned)s1.catches);
        st_check(st, mock_backend_seek_count(app_backend(app)) == seeks,
                 "a tap that stopped the column seeks nothing (seeks %d -> %d)", (int)seeks,
                 (int)mock_backend_seek_count(app_backend(app)));
        /* Positive control: the next tap seeks. */
        int s = ra_ui_first_visible(ui) + 1;
        if(s < ch->sentence_count && ch->sentence_cue[s] >= 0 && ra_ui_row_in_view(ui, s)) {
            int y = RA_UI_TEXT_COL_Y + (int)(ra_ui_row_top(ui, s) - ra_ui_scroll_y(ui)) + ra_ui_row_height(ui, s) / 2;
            ptr_tap(app, 120, y);
            advance_ms(st, app, 60);
            st_check(st, mock_backend_seek_count(app_backend(app)) == seeks + 1,
                     "the next tap on a still column seeks its sentence (%d)", s);
        }
        ui_settle(st, app);
    }

    /* 4. Overscroll: past the top the column follows the finger with
     *    resistance (at most RA_UI_OVERSCROLL_MAX) and bounces back. */
    ra_ui_scroll_to(ui, 0);
    advance_ms(st, app, 40);
    {
        ra_ui_scroll_stats(ui, &s0);
        int32_t lowest = 0;
        ptr_step(app, 120, 120, 1, 0);
        lv_timer_handler();
        for(int i = 1; i <= 10; i++) {
            ptr_step(app, 120, 120 + 15 * i, 1, 30);
            lv_timer_handler();
            if(ra_ui_scroll_y(ui) < lowest) lowest = ra_ui_scroll_y(ui);
        }
        st_shot(st, app, "96_overscroll_light");
        ptr_step(app, 120, 270, 0, 30);
        lv_timer_handler();
        int mv = ra_ui_scroll_moving(ui);
        pool_bad += sc_advance(st, app, 600, &live_max);
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, lowest < -10 && lowest >= -RA_UI_OVERSCROLL_MAX, "overscroll: 150 px past the top shows %d px (resisted)", (int)-lowest);
        st_check(st, mv == 2 && ra_ui_scroll_y(ui) == 0 && s1.bounces == s0.bounces + 1 && s1.max_overscroll <= RA_UI_OVERSCROLL_MAX,
                 "overscroll: the release bounces back to the top (moving %d, y %d, bounces %u)", mv, (int)ra_ui_scroll_y(ui),
                 (unsigned)s1.bounces);
        /* And past the end. */
        ra_ui_scroll_to(ui, max);
        advance_ms(st, app, 40);
        ptr_drag_hold(app, 120, 300, 120, 180, 8, 30, 0);
        pool_bad += sc_advance(st, app, 600, &live_max);
        st_check(st, ra_ui_scroll_y(ui) == max, "overscroll past the end bounces back to the end (%d of %d)", (int)ra_ui_scroll_y(ui),
                 (int)max);
    }

    /* 5. Low audio lead: no rubber band and no bounce, a glide jumps. */
    {
        ra_trans_env_t env = env0;
        env.lead_ms = sc_test_lead;
        ra_trans_set_env(&env);
        s_sc_lead = RA_TR_MIN_LEAD_MS - 1;
        ra_ui_scroll_to(ui, 0);
        advance_ms(st, app, 40);
        ra_ui_scroll_stats(ui, &s0);
        int32_t lowest = 0;
        ptr_step(app, 120, 120, 1, 0);
        lv_timer_handler();
        for(int i = 1; i <= 10; i++) {
            ptr_step(app, 120, 120 + 15 * i, 1, 30);
            lv_timer_handler();
            if(ra_ui_scroll_y(ui) < lowest) lowest = ra_ui_scroll_y(ui);
        }
        ptr_step(app, 120, 270, 0, 30);
        lv_timer_handler();
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, lowest == 0 && !ra_ui_scroll_moving(ui) && s1.bounces == s0.bounces,
                 "low lead: no overscroll and no bounce (lowest %d, moving %d)", (int)lowest, ra_ui_scroll_moving(ui));
        ra_ui_scroll_to(ui, max);
        advance_ms(st, app, 40);
        int hs = ra_ui_highlighted_sentence(ui) >= 0 ? ra_ui_highlighted_sentence(ui) : 0;
        int was_in = ra_ui_row_in_view(ui, hs);   /* Rev 4: a 400 px view may still hold it */
        ra_ui_follow(ui);
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, !ra_ui_scroll_moving(ui) && (s1.jumps > s0.jumps || was_in) && ra_ui_row_in_view(ui, ra_ui_highlighted_sentence(ui) >= 0 ? ra_ui_highlighted_sentence(ui) : 0),
                 "low lead: Follow jumps instead of gliding (moving %d, jumps %u -> %u)", ra_ui_scroll_moving(ui),
                 (unsigned)s0.jumps, (unsigned)s1.jumps);
        s_sc_lead = -1;
        ra_trans_set_env(&env0);
    }

    /* 6. Auto-follow while narration plays: the spoken sentence stays in
     *    view (glides keep it in the upper third). */
    {
        ra_ui_follow(ui);
        ui_settle(st, app);
        ra_ui_scroll_stats(ui, &s0);
        if(!app_state(app)->playing) ra_ui_on_play_pause(ui);
        int out_of_view = 0, checks = 0;
        int32_t end = (int32_t)ch->end_ms;
        for(int t = 0; t < 120000 && app_state(app)->media_ms < end - 500 && !app_state(app)->chapter_ended; t += 100) {
            pool_bad += sc_advance(st, app, 100, &live_max);
            const ra_state_t *s = app_state(app);
            if(s->active_sentence >= 0 && !ra_ui_scroll_moving(ui)) {
                checks++;
                if(!ra_ui_row_in_view(ui, s->active_sentence)) out_of_view++;
            }
        }
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, checks > 20 && out_of_view == 0, "auto-follow: the spoken sentence was in view at %d of %d still frames",
                 checks - out_of_view, checks);
        st_check(st, (s1.glides > s0.glides && ra_ui_scroll_y(ui) > 0) || max < 150, "auto-follow glided the column on (%u glides, y %d)",
                 (unsigned)(s1.glides - s0.glides), (int)ra_ui_scroll_y(ui));
        st_check(st, s1.min_lead_ever_ms != 0, "RASCRLD: the glides recorded the audio lead (%d)", (int)s1.min_lead_ever_ms);
        st_out(st, "    auto-follow: %u glides, %u frames total, worst frame %u ms", (unsigned)(s1.glides - s0.glides),
               (unsigned)s1.total_frames, (unsigned)s1.worst_ever_ms);
    }

    /* 7. A manual scroll during playback pauses follow: narration goes on,
     *    the text stays where the reader put it, strip B reads "Now
     *    reading" with a chevron; its tap glides back. */
    {
        mock_backend_reanchor(app_backend(app), 0);
        app_poll_now(app);
        if(!app_state(app)->playing) ra_ui_on_play_pause(ui);
        ra_ui_follow(ui);
        ui_settle(st, app);
        pool_bad += sc_advance(st, app, 1000, &live_max);
        ui_settle(st, app);
        seeks = mock_backend_seek_count(app_backend(app));
        ptr_drag_hold(app, 120, 340, 120, 220, 12, 16, 120);
        ui_settle(st, app);
        int32_t placed = ra_ui_scroll_y(ui);
        st_check(st, app_state(app)->follow == 0 && ra_ui_strip_state(ui) == RA_UI_STRIP_BROWSING &&
                     strstr(ra_ui_strip_text(ui), "Now reading") != NULL,
                 "a drag while playing pauses follow; strip B reads 'Now reading' (is '%s')", ra_ui_strip_text(ui));
        st_shot(st, app, "97_now_reading_light");
        int a0 = app_state(app)->active_sentence;
        pool_bad += sc_advance(st, app, 2500, &live_max);
        st_check(st, ra_ui_scroll_y(ui) == placed && app_state(app)->playing && app_state(app)->follow == 0,
                 "follow paused: narration goes on (sentence %d -> %d), the text stays put (%d -> %d)", a0,
                 (int)app_state(app)->active_sentence, (int)placed, (int)ra_ui_scroll_y(ui));
        ra_ui_scroll_stats(ui, &s0);
        ptr_tap(app, RA_UI_W - 40, RA_UI_H - 20);
        lv_timer_handler();
        int mv = ra_ui_scroll_moving(ui);
        ui_settle(st, app);
        ra_ui_scroll_stats(ui, &s1);
        int sp = app_state(app)->active_sentence;
        st_check(st, app_state(app)->follow == 1 && (mv == 2 || s1.jumps > s0.jumps) && ra_ui_row_in_view(ui, sp) &&
                     mock_backend_seek_count(app_backend(app)) == seeks,
                 "strip tap: glides back to the spoken sentence %d (moving %d), no seek", sp, mv);
        st_check(st, ra_ui_strip_state(ui) != RA_UI_STRIP_BROWSING, "back on the narration: the strip shows its status");
    }

    /* 8. Edge drags from the bars still open Contents and Settings; the
     *    left edge still goes to the Library. The column never moves. */
    {
        ui_settle(st, app);
        int32_t y0 = ra_ui_scroll_y(ui);
        SWIPE_FAST(app, 120, RA_UI_H - 4, 120, 300);
        advance_ms(st, app, 260);
        st_check(st, ra_ui_sheet_open(ui), "edge drag up from the state bar opens the drawer");
        ra_ui_set_sheet_open(ui, 0);
        advance_ms(st, app, 260);
        SWIPE_FAST(app, 130, 4, 130, 140);
        advance_ms(st, app, 260);
        st_check(st, ra_ui_settings_open(ui), "edge drag down from the top edge opens Settings");
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 260);
        st_check(st, app_state(app)->follow == 1, "edge drags never pause follow");
        /* A vertical drag that starts in the text opens neither. */
        ptr_drag_hold(app, 120, 100, 120, 300, 10, 16, 60);
        ui_settle(st, app);
        st_check(st, !ra_ui_drawer_open(ui) && !ra_ui_settings_open(ui), "a drag inside the text opens nothing");
        ra_ui_follow(ui);
        ui_settle(st, app);
        (void)y0;
        /* The left edge still means the Library (this app opened a lone
         * package, so it has none to go to: the swipe is what is checked). */
        ra_ui_swipe_stats_t sw0, sw1;
        ra_ui_swipe_stats(ui, &sw0);
        int32_t ye = ra_ui_scroll_y(ui);
        SWIPE_FAST(app, 4, 200, 140, 204);
        ra_ui_swipe_stats(ui, &sw1);
        st_check(st, sw1.last_action == RA_UI_SWIPE_LIBRARY && sw1.by_gesture + sw1.by_delta + sw1.by_slide >
                     sw0.by_gesture + sw0.by_delta + sw0.by_slide && ra_ui_scroll_y(ui) == ye,
                 "the left-edge swipe still means the Library and scrolls nothing (action %d)", sw1.last_action);
        advance_ms(st, app, 300);
    }
    if(ui == NULL) goto done;

    /* 9. Pool bound across a full scroll of the column; goldens. */
    {
        ra_ui_on_play_pause(ui);
        advance_ms(st, app, 40);
        if(app_state(app)->playing) ra_ui_on_play_pause(ui);
        for(int32_t y = 0; y <= ra_ui_scroll_max(ui); y += 37) {
            ra_ui_scroll_to(ui, y);
            lv_timer_handler();
            if(ra_ui_live_rows(ui) > live_max) live_max = ra_ui_live_rows(ui);
            if(ra_ui_row_objects(ui) > RA_UI_MAX_LIVE_ROWS) pool_bad++;
        }
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, pool_bad == 0 && ra_ui_row_objects(ui) <= RA_UI_MAX_LIVE_ROWS && ra_ui_live_rows_max(ui) <= RA_UI_MAX_LIVE_ROWS &&
                     s1.pool_full == 0,
                 "memory: at most %d row labels (made %d, most bound at once %d, pool full %u)", RA_UI_MAX_LIVE_ROWS,
                 ra_ui_row_objects(ui), ra_ui_live_rows_max(ui), (unsigned)s1.pool_full);
        st_check(st, s1.episodes > 0 && s1.total_frames > 0 && s1.worst_ever_ms <= 40,
                 "RASCROLL: %u episodes, %u frames, worst frame %u ms (<= 40 on the virtual clock)", (unsigned)s1.episodes,
                 (unsigned)s1.total_frames, (unsigned)s1.worst_ever_ms);
        st_out(st, "    pool: %d labels, %d bound at most (frames seen %d)", ra_ui_row_objects(ui), ra_ui_live_rows_max(ui), live_max);
        for(int th = 0; th < RA_THEME_COUNT; th++) {
            char nm[64];
            ra_theme_set(th);
            ra_ui_refresh(ui);
            ra_ui_scroll_to(ui, ra_ui_scroll_max(ui) / 2);
            advance_ms(st, app, 40);
            snprintf(nm, sizeof(nm), "98_scroll_mid_%s", ra_theme_name(th));
            st_shot(st, app, nm);
            ra_ui_follow(ui);
            ui_settle(st, app);
            snprintf(nm, sizeof(nm), "99_follow_%s", ra_theme_name(th));
            st_shot(st, app, nm);
        }
        ra_theme_set(RA_THEME_LIGHT);
        ra_ui_refresh(ui);
        advance_ms(st, app, 40);
    }

    /* 10. Device review regressions (Inter, the longer column). */
    {
        if(app_state(app)->playing) ra_ui_on_play_pause(ui);
        mock_backend_reanchor(app_backend(app), 0);
        app_poll_now(app);
        ra_ui_follow(ui);
        ui_settle(st, app);
        int32_t mx = ra_ui_scroll_max(ui);

        /* a. A tap during a follow glide seeks the sentence under the
         *    finger, not one the glide was about to bring there. */
        ra_ui_scroll_to(ui, mx);
        advance_ms(st, app, 40);
        ra_ui_follow(ui);
        lv_timer_handler();
        advance_ms(st, app, 60);
        int gl = ra_ui_scroll_moving(ui);
        int ts = -1, ty = 0;
        for(int s = 0; s < ch->sentence_count && gl; s++) {
            if(ch->sentence_cue[s] < 0 || !ra_ui_row_in_view(ui, s) || s == app_state(app)->active_sentence) continue;
            ts = s;
            ty = RA_UI_TEXT_COL_Y + (int)(ra_ui_row_top(ui, s) - ra_ui_scroll_y(ui)) + ra_ui_row_height(ui, s) / 2;
            break;
        }
        if(st_check(st, gl && ts >= 0, "glide tap: a glide runs with a narrated sentence in view (moving %d, s %d)", gl, ts)) {
            ptr_step(app, 120, ty, 1, 0);
            lv_timer_handler();
            int32_t at = ra_ui_scroll_y(ui);
            ptr_step(app, 120, ty, 1, 30);
            ptr_step(app, 120, ty, 0, 30);
            lv_timer_handler();
            advance_ms(st, app, 60);
            int want = -1;
            for(int s = 0; s < ch->sentence_count; s++) {
                int32_t cy = at + (ty - RA_UI_TEXT_COL_Y);
                if(cy >= ra_ui_row_top(ui, s) && cy < ra_ui_row_top(ui, s) + ra_ui_row_height(ui, s)) want = s;
            }
            st_check(st, want >= 0 && app_state(app)->active_sentence == want,
                     "glide tap: a tap during the glide seeks the sentence under the finger at the press (%d, got %d)", want,
                     (int)app_state(app)->active_sentence);
        }
        ui_settle(st, app);

        /* b. A press on the state bar catches a fling (the column never
         *    moves under the drawer or a slide). */
        ra_ui_scroll_to(ui, 0);
        advance_ms(st, app, 40);
        ra_ui_scroll_stats(ui, &s0);
        SWIPE_FAST(app, 120, 300, 120, 240);
        advance_ms(st, app, 20);
        int fl = ra_ui_scroll_moving(ui);
        ptr_step(app, 120, RA_UI_H - 6, 1, 0);
        lv_timer_handler();
        int32_t caught = ra_ui_scroll_y(ui);
        int still = !ra_ui_scroll_moving(ui);
        ptr_step(app, 120, RA_UI_H - 6, 0, 30);
        lv_timer_handler();
        advance_ms(st, app, 300);
        ra_ui_scroll_stats(ui, &s1);
        st_check(st, fl == 1 && still && s1.catches > s0.catches && (ra_ui_scroll_y(ui) == caught || ra_ui_sheet_open(ui)),
                 "a press on the state bar catches the fling (moving %d, caught at %d, catches %u -> %u)", fl, (int)caught,
                 (unsigned)s0.catches, (unsigned)s1.catches);
        st_check(st, ra_ui_scroll_y(ui) == caught, "the column stays put under the drawer (%d -> %d)", (int)caught,
                 (int)ra_ui_scroll_y(ui));
        ra_ui_set_sheet_open(ui, 0);
        advance_ms(st, app, 300);
        ra_ui_scroll_to(ui, 0);
        advance_ms(st, app, 40);
        SWIPE_FAST(app, 120, 300, 120, 240);
        advance_ms(st, app, 20);
        fl = ra_ui_scroll_moving(ui);
        SWIPE_FAST(app, 130, 4, 130, 160);
        int32_t at_open = ra_ui_scroll_y(ui);
        advance_ms(st, app, 400);
        st_check(st, fl == 1 && ra_ui_settings_open(ui) && ra_ui_scroll_y(ui) == at_open && !ra_ui_scroll_moving(ui),
                 "a fling caught by the edge drag to Settings: the column under the panel stays put (%d -> %d)",
                 (int)at_open, (int)ra_ui_scroll_y(ui));
        ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 300);

        /* c. No line cut at the top after follow or browse; none half
         *    shown at the foot at rest. */
        ra_ui_follow(ui);
        ui_settle(st, app);
        int cut_bad = 0;
        for(int k = 0; k < 6; k++) {
            if(k < 3) ra_ui_browse(ui, +1);
            else ra_ui_browse(ui, -1);
            ui_settle(st, app);
            if(ra_ui_view_cut_px(ui, 0) || ra_ui_view_cut_px(ui, 1)) {
                if(cut_bad++ < 3) st_out(st, "    browse %d: y %d, top cut %d, foot shows %d px of a line (veil %d)", k, (int)ra_ui_scroll_y(ui),
                                        ra_ui_view_cut_px(ui, 0), ra_ui_view_cut_px(ui, 1), ra_ui_veil(ui) ? (int)lv_obj_get_style_y(ra_ui_veil(ui), 0) : -1);
            }
        }
        for(int s = 0; s < ch->sentence_count; s += 3) {
            const ra_cue_t *cue = ch->sentence_cue[s] >= 0 ? &ch->cues[ch->sentence_cue[s]] : NULL;
            if(cue == NULL) continue;
            mock_backend_reanchor(app_backend(app), (int32_t)cue->start_ms + 50);
            app_poll_now(app);
            ra_ui_follow(ui);
            ui_settle(st, app);
            if(ra_ui_view_cut_px(ui, 0) || ra_ui_view_cut_px(ui, 1)) {
                if(cut_bad++ < 3) st_out(st, "    follow %d: y %d, top cut %d, foot shows %d px of a line", s, (int)ra_ui_scroll_y(ui),
                                        ra_ui_view_cut_px(ui, 0), ra_ui_view_cut_px(ui, 1));
            }
        }
        st_check(st, cut_bad == 0, "follow and browse leave no line cut at the top or half shown at the foot (%d)", cut_bad);

        /* c2. A drag let go with no speed and its top line cut by the edge
         *     eases onto a whole line (depth-system rule 7); the press that
         *     catches a moving column (3. above) stays where it is. */
        {
            ra_ui_scroll_to(ui, 0);
            ra_ui_browse(ui, +1);
            ui_settle(st, app);
            ra_ui_scroll_stats(ui, &s0);
            int snap_bad = 0;
            static const int offs[] = { 11, 23, 37 };
            for(int k = 0; k < 3; k++) {
                /* Toward the chapter's start: the browse above may sit at
                 * the end, where a drag the other way only bounces. */
                ptr_drag_hold(app, 120, 200, 120, 200 + offs[k], 6, 16, 200);
                ui_settle(st, app);
                st_out(st, "    drag %d px: rests at y %d of %d", offs[k], (int)ra_ui_scroll_y(ui), (int)ra_ui_scroll_max(ui));
                if(ra_ui_scroll_moving(ui) || ra_ui_view_cut_px(ui, 0)) {
                    if(snap_bad++ < 3) st_out(st, "    drag %d px: y %d, top cut %d", offs[k], (int)ra_ui_scroll_y(ui),
                                              ra_ui_view_cut_px(ui, 0));
                }
            }
            ra_ui_scroll_stats(ui, &s1);
            st_check(st, snap_bad == 0 && s1.snaps > s0.snaps,
                     "a drag let go mid-line comes to rest on a whole top line (%d cut, snaps %u -> %u)", snap_bad,
                     (unsigned)s0.snaps, (unsigned)s1.snaps);
        }

        /* d. The notice pill floats: the text goes on under it, and no line
         *    is cut at the foot of the screen. */
        ra_ui_set_notice(ui, "Bookmark added");
        advance_ms(st, app, 40);
        lv_obj_t *veil = ra_ui_veil(ui);
        int vy = veil ? (int)lv_obj_get_style_y(veil, 0) : RA_UI_H;
        st_check(st, ra_ui_toast(ui) && vy > RA_UI_TOAST_Y + 32 && ra_ui_view_cut_px(ui, 1) == 0,
                 "notice: the text goes on under it to %d (notice at %d), no line half shown", vy, RA_UI_TOAST_Y);
        st_shot(st, app, "99b_notice_veil_light");
        advance_ms(st, app, 3200);

        /* e. A bookmark mark sits left of the scroll bar, never under it. */
        ra_ui_follow(ui);
        ui_settle(st, app);
        int bs = app_state(app)->active_sentence >= 0 ? app_state(app)->active_sentence : 0;
        ra_ui_on_hold_sentence(ui, bs);
        advance_ms(st, app, 40);
        lv_obj_t *bmk = ra_ui_bookmark_mark(ui, 0);
        if(st_check(st, bmk != NULL, "a bookmark shows its mark (sentence %d)", bs)) {
            lv_area_t ma, sa;
            lv_obj_update_layout(bmk);
            lv_obj_get_coords(bmk, &ma);
            lv_obj_get_coords(ra_ui_scrollbar(ui), &sa);
            st_check(st, ma.x2 < RA_UI_SCROLLBAR_X && ma.x2 < sa.x1,
                     "the bookmark mark ends at %d, left of the scroll bar (%d)", (int)ma.x2 + 1, (int)sa.x1);
        }
    }
    ra_font_family_set(RA_FONT_VIBES);
    ra_ui_refresh(ui);
    advance_ms(st, app, 40);

done:
    ptr_detach();
    if(app) app_destroy(app);
    st_step_end(st, id, fb, NULL, "drag, fling, catch, bounce, low-lead guard, follow and its pause, edge drags; row pool bounded");
}


/* ======================================================================== *
 *  Search inside the book, bookmark notes and the Mac export                *
 * ======================================================================== */

static lv_obj_t *se_key(app_t *app, char c)
{
    struct ra_search *s = ra_ui_search(app_ui(app));
    return s ? ra_search_key(s, c) : NULL;
}

/* Type with real pointer taps on the on-screen keys. */
static void se_type(app_t *app, const char *text)
{
    for(const char *p = text; *p; p++) {
        lv_obj_t *k = se_key(app, *p);
        if(k) cf_tap_obj(app, k, -1);
    }
}

static size_t se_lv_used(void)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    return m.total_size - m.free_size;
}

static int se_file_has(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    if(f == NULL) return 0;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, needle) != NULL;
}

/* The C query on the package's own index (what the panel must show). */
static int se_index_total(const char *pkg, const char *q)
{
    char path[1400];
    snprintf(path, sizeof(path), "%s/search.idx", pkg);
    FILE *f = fopen(path, "rb");
    if(f == NULL) return -1;
    static uint8_t buf[1 << 20];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    ra_sx_t x;
    if(ra_sx_open(&x, buf, (uint32_t)n) != 0) return -1;
    static uint8_t work[1 << 16];
    return ra_sx_query(&x, q, work, sizeof(work), NULL, 0, NULL);
}

/* The drawer (Rev 4): a tap on the state bar opens it (real pointer). */
static void se_open_sheet(st_t *st, app_t *app)
{
    ra_ui_t *ui = app_ui_mut(app);
    lv_obj_t *bar = ra_ui_state_bar(ui);
    if(bar && !ra_ui_sheet_open(ui)) cf_tap_obj(app, bar, -1);
    advance_ms(st, app, 400);
    st_check(st, ra_ui_sheet_open(ui), "a tap on the state bar opens the drawer");
}

static void se_open_contents(st_t *st, app_t *app)
{
    ra_ui_t *ui = app_ui_mut(app);
    se_open_sheet(st, app);
    lv_obj_t *c = ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE);
    if(c) cf_tap_obj(app, c, -1);
    advance_ms(st, app, 400);
    st_check(st, ra_ui_drawer_open(ui), "the drawer's Contents row opens Contents");
}

static void se_open_search(st_t *st, app_t *app)
{
    ra_ui_t *ui = app_ui_mut(app);
    se_open_sheet(st, app);
    lv_obj_t *sb = ra_ui_button(ui, RA_UI_BTN_SEARCH);
    st_check(st, sb != NULL && lv_obj_get_parent(sb) == ra_ui_sheet(ui), "the drawer has a Search row");
    static int shots;   /* one golden per theme */
    int bit = ra_theme_get() == RA_THEME_DARK ? 2 : 1;
    if(!(shots & bit)) st_shot(st, app, bit == 2 ? "40_drawer_search_row_dark" : "40_drawer_search_row_light");
    shots |= bit;
    if(sb) {
        lv_area_t a;
        lv_obj_get_coords(sb, &a);
        st_check(st, lv_area_get_width(&a) >= 44 && lv_area_get_height(&a) >= 43,
                 "Search target %dx%d >= 44 px", (int)lv_area_get_width(&a), (int)lv_area_get_height(&a));
        cf_tap_obj(app, sb, -1);
    }
    advance_ms(st, app, 50);
    st_check(st, ra_ui_search(ui) != NULL, "a tap on Search opens the panel");
}

static void step_search(st_t *st, const app_opts_t *base)
{
    const char *id = "40";
    int fb = st_step_begin(st, id, "search inside the book (on-screen keyboard, offline index, rows with chapter, jump + glide), bookmark notes, bookmarks.txt on Library close (real pointer, light + dark)");
    for(int dark = 0; dark <= 1; dark++) {
        app_opts_t ao = *base;
        ao.fresh = 1;
        ao.start_playing = 0;
        ao.theme = dark ? APP_THEME_DARK : APP_THEME_LIGHT;
        char err[512] = "";
        app_t *app = app_create(&ao, err, sizeof(err));
        if(!st_check(st, app != NULL, "app: %s", err)) break;
        ptr_attach();
        advance_ms(st, app, 100);
        ra_ui_t *ui = app_ui_mut(app);
        size_t used0 = se_lv_used();
        int acq0, rel0, rd0, held0;
        app_search_counts(app, &acq0, &rel0, &rd0, &held0);
        st_check(st, held0 == 0, "nothing of search is held before it opens (%d)", held0);

        se_open_search(st, app);
        struct ra_search *s = ra_ui_search(ui);
        if(s == NULL) { app_destroy(app); continue; }
        st_shot(st, app, dark ? "40_search_empty_dark" : "40_search_empty_light");
        st_check(st, ra_search_keyboard_shown(s), "the keyboard shows on open");
        /* Every key is a 34 x 40 target, and the layout is a b c ... */
        lv_obj_t *ka = ra_search_key(s, 'a'), *kh = ra_search_key(s, 'h'), *kbs = ra_search_key(s, RA_SEARCH_KEY_BS);
        if(ka && kh && kbs) {
            lv_area_t a, h, bs;
            lv_obj_get_coords(ka, &a);
            lv_obj_get_coords(kh, &h);
            lv_obj_get_coords(kbs, &bs);
            st_check(st, lv_area_get_width(&a) == RA_SEARCH_KEY_W && lv_area_get_height(&a) == RA_SEARCH_KEY_H &&
                         h.y1 == a.y1 + RA_SEARCH_KEY_H && h.x1 == a.x1 && bs.y2 == RA_SEARCH_H - 1,
                     "keys: a at %d,%d 34x40, h below it, delete bottom right", (int)a.x1, (int)a.y1);
        }

        /* One letter: nothing runs. */
        se_type(app, "l");
        advance_ms(st, app, RA_SEARCH_DEBOUNCE_MS + 50);
        st_check(st, lv_strcmp(ra_search_query(s), "l") == 0, "typed 'l' (query '%s')", ra_search_query(s));
        st_check(st, strstr(ra_search_status(s), "2 letters") != NULL, "one letter asks for two ('%s')", ra_search_status(s));
        /* Keys within the debounce run no query. */
        ra_search_stats_t ss0, ss1;
        ra_search_stats(s, &ss0);
        se_type(app, "antern");
        ra_search_stats(s, &ss1);
        st_check(st, ss1.queries == ss0.queries, "no query per key (%u -> %u)", ss0.queries, ss1.queries);
        advance_ms(st, app, RA_SEARCH_DEBOUNCE_MS + 100);
        ra_search_stats(s, &ss1);
        int want = se_index_total(base->package_dir, "lantern");
        st_check(st, ss1.queries == ss0.queries + 1 && ss1.total == want && want == 2,
                 "'lantern': one query, %d hits (index says %d)", ss1.total, want);
        st_check(st, strstr(ra_search_status(s), "2 matches") != NULL, "status '%s'", ra_search_status(s));
        int ch = -1, line = -1;
        ra_search_row_at(s, 0, &ch, &line);
        st_check(st, ch == 0 && line == 1, "first row is Ch 1 line 1 (got %d/%d)", ch, line);
        advance_ms(st, app, 100);
        st_check(st, strstr(ra_search_row_text(s, 0), "lantern") != NULL, "row 0 shows the sentence: '%s'",
                 ra_search_row_text(s, 0));
        st_check(st, ss1.index_bytes > 0 && ss1.work_bytes == 2 * ((10 + 7) / 8), "index %u bytes, work %u bytes",
                 ss1.index_bytes, ss1.work_bytes);
        st_shot(st, app, dark ? "40_search_results_dark" : "40_search_results_light");

        /* Delete, retype a two-word query (both words must match). */
        lv_obj_t *bs = ra_search_key(s, RA_SEARCH_KEY_BS);
        for(int i = 0; i < 7 && bs; i++) cf_tap_obj(app, bs, -1);
        st_check(st, ra_search_query(s)[0] == 0, "delete x7 empties the field ('%s')", ra_search_query(s));
        se_type(app, "golden beam");
        advance_ms(st, app, RA_SEARCH_DEBOUNCE_MS + 100);
        ra_search_stats(s, &ss1);
        st_check(st, ss1.total == 2, "'golden beam' finds the two beam lines (%d)", ss1.total);
        /* Hold delete: clears. */
        if(bs) {
            lv_area_t a;
            lv_obj_get_coords(bs, &a);
            ptr_drag_hold(app, (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2, (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2, 1, 10, 700);
        }
        st_check(st, ra_search_query(s)[0] == 0, "holding delete clears the query ('%s')", ra_search_query(s));

        /* A word in chapter 2 only, then the result row: real tap. */
        se_type(app, "dawn");
        advance_ms(st, app, RA_SEARCH_DEBOUNCE_MS + 100);
        ra_search_stats(s, &ss1);
        ra_search_row_at(s, 0, &ch, &line);
        st_check(st, ss1.total == 1 && ch == 1 && line == 3, "'dawn': one hit, Ch 2 line 3 (%d, %d/%d)", ss1.total, ch, line);
        if(!dark) st_shot(st, app, "40_search_dawn_light");
        lv_obj_t *row = ra_search_row(s, 0);
        int from_ch = app_chapter_index(app);
        if(row) cf_tap_obj(app, row, -1);
        advance_ms(st, app, 400);
        st_check(st, ra_ui_search(ui) == NULL && !ra_ui_drawer_open(ui) && !ra_ui_sheet_open(ui), "the result closes search and the drawer");
        st_check(st, from_ch == 0 && app_chapter_index(app) == 1, "chapter 1 -> 2 (now %d)", app_chapter_index(app));
        st_check(st, ra_ui_search_last_hit(ui) == 3 && app_state(app)->active_sentence == 3,
                 "the reader went to sentence 3 (hit %d, active %d)", ra_ui_search_last_hit(ui),
                 (int)app_state(app)->active_sentence);
        st_check(st, ra_ui_strip_state(ui) == RA_UI_STRIP_BACK_TO, "'Back to where I was' is offered (strip %d)",
                 ra_ui_strip_state(ui));
        int acq, rel, rd, held;
        app_search_counts(app, &acq, &rel, &rd, &held);
        st_check(st, acq == acq0 + 1 && rel == rel0 + 1 && held == 0, "index loaded once, released on close, nothing held (%d/%d/%d)",
                 acq - acq0, rel - rel0, held);
        st_shot(st, app, dark ? "40_search_jumped_dark" : "40_search_jumped_light");

        /* Same chapter: glide (narrated, near). */
        se_open_search(st, app);
        s = ra_ui_search(ui);
        if(s) {
            se_type(app, "mara smiled");
            advance_ms(st, app, RA_SEARCH_DEBOUNCE_MS + 100);
            row = ra_search_row(s, 0);
            ra_ui_scroll_stats_t sc0, sc1;
            ra_ui_scroll_stats(ui, &sc0);
            if(row) cf_tap_obj(app, row, -1);
            advance_ms(st, app, 600);
            ra_ui_scroll_stats(ui, &sc1);
            st_check(st, app_state(app)->active_sentence == 4, "same-chapter result: sentence 4 (active %d)",
                     (int)app_state(app)->active_sentence);
            st_check(st, ra_ui_highlighted_sentence(ui) == 4, "highlight on the result (%d)", ra_ui_highlighted_sentence(ui));
            st_check(st, sc1.glides + sc1.jumps >= sc0.glides + sc0.jumps, "follow moved to it (glides %u->%u, jumps %u->%u)",
                     sc0.glides, sc1.glides, sc0.jumps, sc1.jumps);
        }

        /* Drag the results: the keyboard gives way; field tap brings it back;
         * the left-edge swipe closes. */
        se_open_search(st, app);
        s = ra_ui_search(ui);
        if(s) {
            se_type(app, "the");
            advance_ms(st, app, RA_SEARCH_DEBOUNCE_MS + 100);
            ptr_drag_hold(app, 120, 220, 120, 120, 10, 16, 60);
            advance_ms(st, app, 100);
            st_check(st, !ra_search_keyboard_shown(s), "dragging the results hides the keyboard");
            if(!dark) st_shot(st, app, "40_search_no_keyboard_light");
            cf_tap_obj(app, ra_search_field(s), -1);
            st_check(st, ra_search_keyboard_shown(s), "a tap on the field shows it again");
            SWIPE_FAST(app, 4, 200, 120, 200);
            advance_ms(st, app, 100);
            st_check(st, ra_ui_search(ui) == NULL, "left-edge swipe closes search");
        }
        /* Rev 4: the edge swipe is the only way out and the keyboard fills
         * the bottom of the panel. A tap on a left-column key types; a
         * left-edge swipe that starts on that key closes without typing. */
        se_open_search(st, app);
        s = ra_ui_search(ui);
        if(s) {
            se_type(app, "the");
            advance_ms(st, app, RA_SEARCH_DEBOUNCE_MS + 100);
            cf_tap_obj(app, ra_search_field(s), -1);
            st_check(st, ra_search_keyboard_shown(s), "keyboard shown for the edge test");
            const char rows[] = "aho";
            for(int r = 0; r < 3 && ra_ui_search(ui); r++) {
                lv_obj_t *k = ra_search_key(s, rows[r]);
                lv_area_t ka;
                lv_obj_get_coords(k, &ka);
                int ky = (ka.y1 + ka.y2) / 2;
                char want[16];
                snprintf(want, sizeof(want), "%s%c", ra_search_query(s), rows[r]);
                ptr_tap(app, 6, ky);
                advance_ms(st, app, 50);
                st_check(st, ra_ui_search(ui) && strcmp(ra_search_query(s), want) == 0,
                         "a tap at x=6 on '%c' types it ('%s')", rows[r], ra_ui_search(ui) ? ra_search_query(s) : "-");
                if(r < 2) continue;
                char before[16];
                snprintf(before, sizeof(before), "%s", ra_search_query(s));
                SWIPE_FAST(app, 4, ky, 120, ky);
                advance_ms(st, app, 100);
                st_check(st, ra_ui_search(ui) == NULL, "left-edge swipe from the keyboard (y=%d) closes search (query was '%s')",
                         ky, ra_ui_search(ui) ? ra_search_query(s) : before);
            }
            if(ra_ui_search(ui)) ra_ui_close_search(ui);
        }
        /* Idle: closed search leaves nothing behind and draws nothing. */
        advance_ms(st, app, 400);
        size_t used1 = se_lv_used();
        st_check(st, used1 <= used0 + 2048, "LVGL heap back to where it was (%zu -> %zu)", used0, used1);
        app_search_counts(app, &acq, &rel, &rd, &held);
        st_check(st, held == 0 && acq == rel, "index and chapter cache freed (%d held, %d/%d)", held, acq, rel);
        ptr_detach();
        app_destroy(app);
    }

    /* ---- Bookmark notes + export (library mode) ---- */
    char libdir[1400], statedir[1400], book[1500], cmd[3200];
    snprintf(libdir, sizeof(libdir), "%s/search-lib", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/search-lib-state", st->sandbox);
    snprintf(book, sizeof(book), "%s/the-lantern-keeper", libdir);
    st_rm_rf_sandbox(libdir);
    st_rm_rf_sandbox(statedir);
    mkdir(libdir, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", base->package_dir, book);
    st_check(st, system(cmd) == 0, "stage library");
    app_opts_t lo = *base;
    lo.package_dir = NULL;
    lo.library_dir = libdir;
    lo.state_dir = statedir;
    lo.state_path = NULL;
    lo.fresh = 1;
    lo.theme = APP_THEME_LIGHT;
    char err[512] = "";
    app_t *app = app_create(&lo, err, sizeof(err));
    if(st_check(st, app != NULL, "library app: %s", err)) {
        ptr_attach();
        lv_timer_handler();
        lv_obj_t *r0 = app_library_row(app, 0);
        if(r0) cf_tap_obj(app, r0, -1);
        advance_ms(st, app, 400);
        ra_ui_t *ui = app_ui_mut(app);
        st_check(st, ui != NULL, "book opened");
        if(ui) {
            /* Hold sentence 1 (real pointer, 700 ms): a bookmark. */
            int y = -1;
            lv_obj_t *w = ra_ui_sentence_widget(ui, 1);
            if(w) {
                lv_area_t a;
                lv_obj_get_coords(w, &a);
                y = (a.y1 + a.y2) / 2;
                ptr_drag_hold(app, 120, y, 120, y, 1, 10, 700);
            }
            st_check(st, ra_ui_bookmark_count(ui) == 1, "hold adds a bookmark (%d)", ra_ui_bookmark_count(ui));
            se_open_contents(st, app);
            lv_obj_t *chip = ra_ui_button(ui, RA_UI_BTN_BOOKMARK_TAG0);
            st_check(st, chip != NULL, "the bookmark row has a note chip");
            if(chip) {
                lv_obj_t *list = lv_obj_get_parent(lv_obj_get_parent(chip));
                lv_obj_scroll_to_view_recursive(chip, LV_ANIM_OFF);
                (void)list;
                lv_area_t a;
                lv_obj_get_coords(chip, &a);
                st_check(st, lv_area_get_width(&a) >= 44 && lv_area_get_height(&a) >= 44, "chip target %dx%d",
                         (int)lv_area_get_width(&a), (int)lv_area_get_height(&a));
                cf_tap_obj(app, chip, -1);
                st_check(st, ra_ui_bookmarks(ui)[0].tag == RA_UI_TAG_QUOTE, "tap: Quote (%d)", ra_ui_bookmarks(ui)[0].tag);
                cf_tap_obj(app, chip, -1);
                st_check(st, ra_ui_bookmarks(ui)[0].tag == RA_UI_TAG_IDEA, "tap again: Idea (%d)", ra_ui_bookmarks(ui)[0].tag);
                st_check(st, ra_ui_drawer_open(ui), "the chip does not jump (Contents stays)");
                st_shot(st, app, "40_bookmark_note_light");
            }
            char bm[1600], exp[1600];
            snprintf(bm, sizeof(bm), "%s/the-lantern-keeper.bm", statedir);
            snprintf(exp, sizeof(exp), "%s/%s", book, RA_UI_EXPORT_FILE);
            st_check(st, se_file_has(bm, "RABM2") && se_file_has(bm, " 2 She carried"), "state .bm keeps the tag (RABM2)");
            /* Paused: each change writes bookmarks.txt at once (no
             * narration to protect, nothing left to a later close). */
            st_check(st, !app_export_pending(app) && app_exports_written(app) >= 1 && se_file_has(exp, "[Idea] She carried"),
                     "not narrating: the change is written at once (%d written, pending %d)", app_exports_written(app),
                     app_export_pending(app));
            st_check(st, se_file_has(exp, "The Lantern Keeper") && se_file_has(exp, "Ch 1 \xC2\xB7 The Light on the Point"),
                     "bookmarks.txt reads title, chapter and the note");
            /* Narrating: the write waits; leaving the reader writes it. */
            int w0 = app_exports_written(app);
            mock_backend_set_playing(app_backend(app), 1);
            app_poll_now(app);
            ra_ui_set_bookmark_tag(ui, 0, RA_UI_TAG_QUOTE);
            st_check(st, app_export_pending(app) && app_exports_written(app) == w0 && se_file_has(exp, "[Idea] She carried"),
                     "narrating: the change waits (pending %d, written %d)", app_export_pending(app), app_exports_written(app) - w0);
            app_show_library(app);
            advance_ms(st, app, 100);
            st_check(st, !app_export_pending(app) && app_exports_written(app) == w0 + 1 && se_file_has(exp, "[Quote] She carried"),
                     "the reader closes to the Library (narration on): written (%d)", app_exports_written(app) - w0);
            /* Back to the narrating book (no reload), change, quit from
             * the reader: the quit writes it. */
            r0 = app_library_row(app, 0);
            if(r0) cf_tap_obj(app, r0, -1);
            advance_ms(st, app, 200);
            ui = app_ui_mut(app);
            st_check(st, ui && !app_library_in_library(app), "back to the narrating book");
            if(ui) ra_ui_set_bookmark_tag(ui, 0, RA_UI_TAG_IDEA);
            st_check(st, app_export_pending(app), "narrating again: staged (%d)", app_export_pending(app));
            app_request_quit(app);
            st_check(st, !app_export_pending(app) && se_file_has(exp, "[Idea] She carried"),
                     "quit from the reader writes the staged export (pending %d)", app_export_pending(app));
        }
        ptr_detach();
        app_destroy(app);
    }
    /* A relaunch loses the in-RAM flag (device): opening the book rewrites
     * a missing or stale bookmarks.txt from the .bm. */
    {
        char exp[1600];
        snprintf(exp, sizeof(exp), "%s/%s", book, RA_UI_EXPORT_FILE);
        unlink(exp);
        app = app_create(&lo, err, sizeof(err));
        if(st_check(st, app != NULL, "library app (relaunch): %s", err)) {
            ptr_attach();
            lv_timer_handler();
            st_check(st, access(exp, F_OK) != 0, "relaunch: the export is missing");
            lv_obj_t *r0 = app_library_row(app, 0);
            if(r0) cf_tap_obj(app, r0, -1);
            advance_ms(st, app, 400);
            ra_ui_t *ui = app_ui_mut(app);
            st_check(st, ui && ra_ui_bookmarks(ui)[0].tag == RA_UI_TAG_IDEA, "the note survives a reopen");
            st_check(st, se_file_has(exp, "[Idea] She carried") && !app_export_pending(app),
                     "book open rewrites the missing bookmarks.txt from the .bm");
            int w1 = app_exports_written(app);
            app_show_library(app);
            r0 = app_library_row(app, 0);
            if(r0) cf_tap_obj(app, r0, -1);
            advance_ms(st, app, 400);
            st_check(st, app_exports_written(app) == w1, "an up-to-date export is not rewritten (%d)", app_exports_written(app) - w1);
            ptr_detach();
            app_destroy(app);
        }
    }
    st_step_end(st, id, fb, NULL, "search: keys, debounce, index hits, rows, jump, glide, keyboard hide, edge close, free on close; notes + export");
}

/* ========================================================================
 * Step 30: the word underline. The spoken word of the highlighted sentence
 * is underlined from the audio clock: from the package's word times when
 * chapters/chNN.words has the cue, else the cue shared by word length. A
 * word change moves one 2 px bar (two small strips redrawn), an idle reader
 * redraws nothing, Settings' new row scrolls into view under a real finger
 * and turns it off. Goldens light + dark.
 * ======================================================================== */

static struct { int on, areas; lv_area_t view, rect[2]; } s_wd;

static void wd_invalidate_cb(lv_event_t *e)
{
    if(!s_wd.on) return;
    const lv_area_t *a = lv_event_get_param(e);
    if(a == NULL || (a->x1 == 0 && a->x2 == 0 && a->y1 == 0)) return;
    if(!lv_area_is_on(a, &s_wd.view)) return;  /* the clock below the text updates independently */
    if(s_wd.areas < 2) s_wd.rect[s_wd.areas] = *a;
    s_wd.areas++;
}

/* Frame rate with and without the underline (step 30, 5b): rendered frames
 * (a refresh that flushed) and their host cost, while s_fr.on. */
static struct {
    int on, flushed;
    uint32_t frames;
    uint64_t t0, us, worst;
} s_fr;

static void fr_display_cb(lv_event_t *e)
{
    if(!s_fr.on) return;
    lv_event_code_t code = lv_event_get_code(e);
    if(code == LV_EVENT_REFR_START) {
        s_fr.t0 = mono_us();
        s_fr.flushed = 0;
    }
    else if(code == LV_EVENT_FLUSH_START) s_fr.flushed = 1;
    else if(code == LV_EVENT_REFR_READY && s_fr.flushed) {
        uint64_t us = mono_us() - s_fr.t0;
        s_fr.frames++;
        s_fr.us += us;
        if(us > s_fr.worst) s_fr.worst = us;
    }
}

typedef struct {
    uint32_t frames, moves, glides, glide_frames, glide_ms, glide_worst_ms;
    uint64_t render_us, worst_us;
} wd_fps_t;

/* The same 3 s of playback with the underline on or off: a real finger drag
 * moves the column away from the narration, a real tap on the state bar
 * glides it back, then the reader plays on. */
static void wd_fps_run(st_t *st, app_t *app, mock_backend_t *mb, int on, wd_fps_t *out)
{
    ra_ui_t *ui = ui_of(app);
    ra_ui_choose_setting(ui, RA_UI_SET_WORDS, on);
    mock_backend_reanchor(mb, 0);
    mock_backend_set_playing(mb, 1);
    advance_ms(st, app, 300);
    ui_settle(st, app);
    ra_ui_word_stats_t w0, w1;
    ra_ui_scroll_stats_t s0, s1;
    ra_ui_word_stats(ui, &w0);
    ra_ui_scroll_stats(ui, &s0);
    memset(&s_fr, 0, sizeof(s_fr));
    s_fr.on = 1;
    ptr_drag_hold(app, 120, 330, 120, 190, 14, 16, 0);
    advance_ms(st, app, 700);
    ptr_tap(app, 120, RA_UI_H - 20);
    advance_ms(st, app, 10);
    ui_settle(st, app);
    advance_ms(st, app, 2000);
    s_fr.on = 0;
    ra_ui_word_stats(ui, &w1);
    ra_ui_scroll_stats(ui, &s1);
    if(ra_ui_sheet_open(ui)) ra_ui_set_sheet_open(ui, 0);
    mock_backend_set_playing(mb, 0);
    advance_ms(st, app, 60);
    out->frames = s_fr.frames;
    out->render_us = s_fr.us;
    out->worst_us = s_fr.worst;
    out->moves = w1.moves - w0.moves;
    out->glides = s1.glides - s0.glides;
    out->glide_frames = s1.frames;
    out->glide_ms = s1.ms;
    out->glide_worst_ms = s1.worst_ms;
}

/* The bar sits under word w of the label: from its first letter, the word's
 * width, just under the baseline of that letter's line. */
static int wd_bar_matches(ra_ui_t *ui, int s, const char *txt, int w, char *why, size_t cap)
{
    uint32_t b0 = 0, b1 = 0;
    if(!ra_word_span(txt, w, &b0, &b1)) { snprintf(why, cap, "no word %d", w); return 0; }
    while(b1 > b0 + 1 && strchr("\"'()].,;:!?", txt[b1 - 1])) b1--;   /* the letters only */
    lv_obj_update_layout(lv_screen_active());
    lv_area_t ba;
    if(!ra_ui_word_area(ui, &ba)) { snprintf(why, cap, "no underline"); return 0; }
    /* Paragraph flow: the word's letters where its line draws them. */
    int x = 0, base = 0;
    if(!ra_ui_sentence_byte_xy(ui, s, b0, &x, &base)) { snprintf(why, cap, "word %d not on a line in view", w); return 0; }
    snprintf(why, cap, "bar x %d..%d y %d..%d, word %d '%.*s' at x %d, baseline %d", (int)ba.x1, (int)ba.x2, (int)ba.y1,
             (int)ba.y2, w, (int)(b1 - b0), txt + b0, x, base);
    return ba.x1 == x && lv_area_get_width(&ba) >= 2 && ba.x2 < RA_UI_TEXT_COL_X + RA_UI_TEXT_COL_W &&
           ba.y1 >= base && ba.y1 <= base + 3 && lv_area_get_height(&ba) == RA_UI_WORD_BAR_H;
}

static void step_words(st_t *st, const app_opts_t *base)
{
    const char *id = "30";
    int fb = st_step_begin(st, id, "word underline: spoken word from package word times or by length, real taps, change-driven (two strips, idle nothing), Settings row scrolls in and turns it off, cost < 1 ms, goldens light + dark");

    /* 1. settings.cfg: words=off only for the non-default choice. */
    {
        ra_settings_t s;
        char buf[192];
        ra_settings_parse("words=off\n", 10, &s);
        st_check(st, s.words == 0, "words=off parses");
        ra_settings_write(&s, buf, (int)sizeof(buf));
        st_check(st, strstr(buf, "words=off\n") != NULL, "words=off is written back (%s)", buf);
        ra_settings_defaults(&s);
        ra_settings_write(&s, buf, (int)sizeof(buf));
        st_check(st, s.words == 1 && strstr(buf, "words=") == NULL, "the default (on) writes no words line");
    }

    /* 2. Stage the fixture with word times for chapter 1's first cue: every
     *    word 300 ms after the one before (20 words, cue 0..6888). */
    char root[1400], books[1500], pkg[1600], tmp[1700], cmd[3400], cfgdir[1500];
    snprintf(root, sizeof(root), "%s/words", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(pkg, sizeof(pkg), "%s/the-lantern-keeper", books);
    snprintf(cfgdir, sizeof(cfgdir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(cfgdir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", st->o->package_dir, pkg);
    int staged = system(cmd) == 0;
    if(staged) {
        snprintf(tmp, sizeof(tmp), "%s/chapters/ch01.words", pkg);
        FILE *wf = fopen(tmp, "wb");
        staged = wf != NULL;
        if(wf) {
            fputs("# word times, 20 ms units\n0\t00", wf);
            for(int k = 1; k < 20; k++) fputs("0f", wf);
            fputs("\n7488\tzz\n", wf);   /* a bad row: skipped, the cue falls back */
            fclose(wf);
        }
        snprintf(tmp, sizeof(tmp), "%s/manifest.json", pkg);
        staged = staged && st_replace_in_file(tmp, "\"cues\": \"chapters/ch01.cues\"",
                                              "\"words\": \"chapters/ch01.words\", \"cues\": \"chapters/ch01.cues\"") == 0;
    }
    st_check(st, staged, "could not stage the word-times package under %s", root);

    ra_theme_set(RA_THEME_LIGHT);
    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = cfgdir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = st->o->use_window ? 0 : 1;
    ao.theme = APP_THEME_FILE;
    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "word underline app failed: %s", err)) {
        st_step_end(st, id, fb, NULL, "no app");
        return;
    }
    lv_timer_handler();
    ptr_attach();
    sw_open_book(st, app);
    advance_ms(st, app, 300);
    const ra_trans_env_t env0 = *ra_trans_env();
    ra_trans_env_t envr = env0;
    envr.now_us = tr_real_us;           /* the underline's own cost on the host clock */
    ra_trans_set_env(&envr);
    lv_display_add_event_cb(lv_display_get_default(), wd_invalidate_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    ra_ui_t *ui = ui_of(app);
    const ra_chapter_t *ch = ch_of(app);
    mock_backend_t *mb = app_backend(app);
    if(!st_check(st, ui && ch && ch->cue_count > 2, "word underline reader open")) goto done;
    st_check(st, ch->cue_word[0] == 1 && ch->word_used == 20 && ch->cue_word[1] == 0,
             "the package's word times load for cue 0 only (cue_word %u, %u words; the bad row is skipped)",
             (unsigned)ch->cue_word[0], (unsigned)ch->word_used);

    /* 3. Play from 0: the bar walks the words of sentence 0 with the clock,
     *    word k from k * 300 ms (package times), one move per word. */
    {
        const char *t0 = app_loaded(app)->texts[0] ? app_loaded(app)->texts[0] : "";
        mock_backend_reanchor(mb, 0);
        mock_backend_set_playing(mb, 1);
        advance_ms(st, app, 120);
        ra_ui_word_stats_t w0, w1;
        ra_ui_word_stats(ui, &w0);
        int bad = 0, seen = 0, mism = 0, first = ra_ui_word_index(ui), last = first;
        char why[256] = "";
        for(int t = 0; t < 6000; t += 100) {
            advance_ms(st, app, 100);
            int32_t ms = mock_backend_position(mb);
            int w = ra_ui_word_index(ui);
            int want = ra_word_at(ch, 0, t0, ui ? ra_ui_state(ui)->media_ms : ms);
            if(w != want) bad++;
            if(w != last && w >= 0) {
                seen++;
                if(!wd_bar_matches(ui, 0, t0, w, why, sizeof(why))) mism++;
                if(seen == 4) st_out(st, "    word %d: %s", w, why);
            }
            if(w < last) bad++;
            last = w;
        }
        ra_ui_word_stats(ui, &w1);
        st_check(st, bad == 0, "the underlined word is ra_word_at of the clock and never goes back (%d misses)", bad);
        st_check(st, first == 0 && seen == 19 && last == 19,
                 "package times: the bar walked from word %d through %d changes to word %d (want 0, 19, 19)", first, seen, last);
        st_check(st, mism == 0, "the bar sits under its word's letters, just below the baseline (%d off; %s)", mism, why);
        st_check(st, w1.moves - w0.moves == (uint32_t)seen, "one bar move per word change (%u moves, %d changes, %u polls)",
                 (unsigned)(w1.moves - w0.moves), seen, (unsigned)(w1.polls - w0.polls));
        st_shot(st, app, "70_words_light");
        lv_area_t la;
        if(st->o->evidence_dir && ra_ui_word_area(ui, &la)) {
            char bmp[1500];
            snprintf(bmp, sizeof(bmp), "%s/70_words_light.bmp", st->o->evidence_dir);
            uint32_t px = ep_pixel(bmp, (la.x1 + la.x2) / 2, la.y2), above = ep_pixel(bmp, (la.x1 + la.x2) / 2, la.y1 - 1);
            st_check(st, ep_near(px, ra_theme()->mark_bar, 6) && !ep_near(above, ra_theme()->mark_bar, 6),
                     "light golden: a 2 px mark_bar strip under the word (%06x, above it %06x)", (unsigned)px, (unsigned)above);
        }
    }

    /* 4. Sentence 1 has no package times: its cue is shared by word length,
     *    the bar still walks, and longer words hold it longer. */
    {
        int cue1 = 1;
        int s1 = ch->cues[cue1].sentence;
        const char *t1 = app_loaded(app)->texts[s1] ? app_loaded(app)->texts[s1] : "";
        mock_backend_reanchor(mb, (int32_t)ch->cues[cue1].start_ms);
        advance_ms(st, app, 120);
        int seen = 0, last = -1, bad = 0, mism = 0;
        char why[256] = "";
        int n = ra_word_count(t1);
        while(mock_backend_position(mb) < (int32_t)ch->cues[cue1].end_ms - 120) {
            advance_ms(st, app, 50);
            int w = ra_ui_word_index(ui);
            if(w != ra_word_at(ch, cue1, t1, ra_ui_state(ui)->media_ms)) bad++;
            if(w != last && w >= 0) {
                seen++;
                if(!wd_bar_matches(ui, s1, t1, w, why, sizeof(why))) mism++;
            }
            last = w;
        }
        st_check(st, bad == 0 && seen >= n - 1 && last == n - 1 && mism == 0,
                 "by length: %d of %d words underlined in order (misses %d, misplaced %d; %s)", seen, n, bad, mism, why);
    }

    /* 5. Change-driven: one word change invalidates only the two underline
     *    strips; a paused reader mid-word invalidates nothing for 1 s. */
    {
        mock_backend_reanchor(mb, 5 * 300 - 150);
        advance_ms(st, app, 120);
        ui_settle(st, app);
        mock_backend_reanchor(mb, 5 * 300 - 150);
        advance_ms(st, app, 100);
        lv_refr_now(NULL);
        lv_area_t a0 = {0}, a1 = {0}, top = {0}, bottom = {0};
        ra_ui_word_area(ui, &a0);
        int w_before = ra_ui_word_index(ui);
        st_check(st, ra_comp_edges_fades(ra_ui_edges(ui), &top, &bottom), "reader fade bounds");
        s_wd.view = (lv_area_t){top.x1, top.y1, bottom.x2, bottom.y2};
        s_wd.areas = 0;
        s_wd.on = 1;
        uint64_t r0 = mono_us();
        advance_ms(st, app, 200);
        s_wd.on = 0;
        lv_refr_now(NULL);
        uint64_t r1 = mono_us();
        ra_ui_word_area(ui, &a1);
        int w_after = ra_ui_word_index(ui);
        int first = lv_area_is_equal(&a0, &s_wd.rect[0]) ? 0 : 1;
        st_check(st, w_before == 4 && w_after == 5 && s_wd.areas == 2 &&
                     lv_area_is_equal(&a0, &s_wd.rect[first]) && lv_area_is_equal(&a1, &s_wd.rect[1 - first]),
                 "a word change (%d -> %d) invalidates exactly the old and new underline strips (%d areas)",
                 w_before, w_after, s_wd.areas);
        st_out(st, "    word change frame: %.2f ms host (advance + redraw)", (double)(r1 - r0) / 1000.0);
        mock_backend_set_playing(mb, 0);
        advance_ms(st, app, 150);
        /* the scroll thumb's hold and fade belong to the scroll before */
        for(int i = 0; i < 15 && ra_comp_scroll_thumb_opa(ra_ui_scrollbar(ui)) > 0; i++) advance_ms(st, app, 100);
        lv_refr_now(NULL);
        ra_ui_word_stats_t i0, i1;
        ra_ui_word_stats(ui, &i0);
        s_wd.areas = 0;
        s_wd.on = 1;
        advance_ms(st, app, 1000);
        s_wd.on = 0;
        ra_ui_word_stats(ui, &i1);
        st_check(st, s_wd.areas == 0 && i1.moves == i0.moves && ra_ui_word_index(ui) == 5,
                 "paused mid-sentence: the underline stays on word %d, 0 areas and 0 moves over 1 s (%d areas, %u polls)",
                 ra_ui_word_index(ui), s_wd.areas, (unsigned)(i1.polls - i0.polls));
        ra_ui_word_stats_t ws;
        ra_ui_word_stats(ui, &ws);
        st_out(st, "    underline cost: worst %u us, mean %u us over %u moves, %u clock reads", (unsigned)ws.us_max,
               (unsigned)(ws.us_total / (ws.moves ? ws.moves : 1)), (unsigned)ws.moves, (unsigned)ws.polls);
        st_check(st, ws.moves > 0 && ws.us_max < 1000, "a word change costs < 1 ms: worst %u us, mean %u us over %u moves",
                 (unsigned)ws.us_max, (unsigned)(ws.us_total / (ws.moves ? ws.moves : 1)), (unsigned)ws.moves);
    }

    /* 5b. Frame rate unchanged by the underline: the same playback with a
     *     real drag away and a real tap that glides back, with the underline
     *     off and on (twice each, the cheaper run kept). The glide has the
     *     same frames and pacing, the reader renders only the underline
     *     moves more, and a rendered frame costs the host no more. */
    {
        lv_display_add_event_cb(lv_display_get_default(), fr_display_cb, LV_EVENT_ALL, NULL);
        wd_fps_t r[2], t;
        memset(r, 0, sizeof(r));
        for(int rep = 0; rep < 2; rep++) {
            for(int on = 0; on < 2; on++) {
                wd_fps_run(st, app, mb, on, &t);
                if(rep == 0 || t.render_us < r[on].render_us) r[on] = t;
            }
        }
        lv_display_remove_event_cb_with_user_data(lv_display_get_default(), fr_display_cb, NULL);
        double mean[2], fps[2];
        for(int k = 0; k < 2; k++) {
            mean[k] = r[k].frames ? (double)r[k].render_us / r[k].frames / 1000.0 : 0;
            fps[k] = r[k].glide_ms ? (r[k].glide_frames - 1) * 1000.0 / r[k].glide_ms : 0;
            st_out(st, "    underline %s: glide %u frames in %u ms = %.1f fps (worst gap %u ms); %u frames rendered, "
                   "mean %.3f ms, worst %.3f ms host; %u underline moves",
                   k ? "on " : "off", (unsigned)r[k].glide_frames, (unsigned)r[k].glide_ms, fps[k],
                   (unsigned)r[k].glide_worst_ms, (unsigned)r[k].frames, mean[k], (double)r[k].worst_us / 1000.0,
                   (unsigned)r[k].moves);
        }
        st_check(st, r[0].glides == 1 && r[1].glides == 1 && r[0].moves == 0 && r[1].moves > 3,
                 "both runs glide back once (off %u, on %u); the underline moves only when on (%u, %u)",
                 (unsigned)r[0].glides, (unsigned)r[1].glides, (unsigned)r[0].moves, (unsigned)r[1].moves);
        st_check(st, r[0].glide_frames == r[1].glide_frames && r[0].glide_ms == r[1].glide_ms &&
                     r[0].glide_worst_ms == r[1].glide_worst_ms,
                 "the glide's fps is unchanged: %.1f fps off, %.1f fps on (%u / %u frames, worst gap %u / %u ms)",
                 fps[0], fps[1], (unsigned)r[0].glide_frames, (unsigned)r[1].glide_frames,
                 (unsigned)r[0].glide_worst_ms, (unsigned)r[1].glide_worst_ms);
        st_check(st, r[1].frames <= r[0].frames + r[1].moves,
                 "rendered frames: %u off, %u on, at most one more per underline move (%u)",
                 (unsigned)r[0].frames, (unsigned)r[1].frames, (unsigned)r[1].moves);
        st_check(st, mean[1] <= mean[0] * 1.25 + 0.2,
                 "a rendered frame costs the same with the underline on: mean %.3f ms off, %.3f ms on",
                 mean[0], mean[1]);
    }

    /* 6. Dark golden, then Settings with a real finger: the new row is below
     *    the fold, a drag up on the rows scrolls it in, a tap on Off turns the
     *    underline off (persisted), Back closes. */
    {
        ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_DARK);
        advance_ms(st, app, 60);
        lv_area_t ba;
        int shown = ra_ui_word_area(ui, &ba);
        st_shot(st, app, "71_words_dark");
        if(st->o->evidence_dir) {
            char bmp[1500];
            snprintf(bmp, sizeof(bmp), "%s/71_words_dark.bmp", st->o->evidence_dir);
            uint32_t px = shown ? ep_pixel(bmp, (ba.x1 + ba.x2) / 2, ba.y1) : 0;
            st_check(st, shown && ep_near(px, ra_theme()->mark_bar, 6),
                     "dark golden: the underline pixels are dark mark_bar (%06x, want %06x)", (unsigned)px,
                     (unsigned)ra_theme()->mark_bar);
        }
        ra_ui_choose_setting(ui, RA_UI_SET_THEME, RA_THEME_LIGHT);
        advance_ms(st, app, 60);

        SWIPE_FAST(app, 130, 4, 130, 140);
        advance_ms(st, app, 260);
        ra_setpanel_t *sp = ra_ui_settings_panel(ui);
        lv_obj_t *off = ra_ui_button(ui, RA_UI_BTN_SET_WORDS_OFF), *on = ra_ui_button(ui, RA_UI_BTN_SET_WORDS_ON);
        st_check(st, ra_ui_settings_open(ui) && sp && off && on, "a real swipe down opens Settings");
        if(!sp || !off || !on) goto done;
        lv_obj_update_layout(lv_screen_active());
        lv_area_t oa;
        lv_obj_get_coords(off, &oa);
        st_check(st, lv_obj_has_state(on, LV_STATE_CHECKED) && !lv_obj_has_state(off, LV_STATE_CHECKED),
                 "Word underline: On is the selected segment");
        st_check(st, oa.y2 >= RA_UI_H && ra_setpanel_scroll_max(sp) > 0 && ra_setpanel_scroll_y(sp) == 0,
                 "the row starts below the fold (y %d, scroll max %d)", (int)oa.y1, (int)ra_setpanel_scroll_max(sp));
        /* Drag up on the rows (slow, past the slop): they follow the finger. */
        for(int d = 0; d < 8; d++) {                /* until the row is clear of the bottom fade */
            lv_obj_update_layout(lv_screen_active());
            lv_obj_get_coords(off, &oa);
            if(oa.y2 < RA_UI_H - 40) break;
            ptr_drag_hold(app, 200, 330, 200, 230, 20, 16, 80);
            advance_ms(st, app, 40);
        }
        lv_obj_update_layout(lv_screen_active());
        lv_obj_get_coords(off, &oa);
        /* F13 appended Orientation below this row, so 100 px need not be the end. */
        st_check(st, ra_ui_settings_open(ui) && ra_setpanel_scroll_y(sp) > 0 &&
                     ra_setpanel_scroll_y(sp) < ra_setpanel_scroll_max(sp) && oa.y2 < RA_UI_H && oa.y1 >= RA_COMP_HEADER_H,
                 "a drag up on the rows scrolls the row into view and keeps the panel open (scroll %d, Off y %d..%d)",
                 (int)ra_setpanel_scroll_y(sp), (int)oa.y1, (int)oa.y2);
        lv_obj_t *back = ra_setpanel_back(sp);
        lv_area_t bka;
        lv_obj_get_coords(back, &bka);
        st_check(st, bka.y1 == 0, "the top bar stays put while the rows scroll");
        st_shot(st, app, "72_words_settings");
        ptr_tap(app, (oa.x1 + oa.x2) / 2, (oa.y1 + oa.y2) / 2);
        advance_ms(st, app, 60);
        st_check(st, ra_ui_settings(ui)->words == 0 && lv_obj_has_state(off, LV_STATE_CHECKED),
                 "a real tap on Off turns the underline off");
        char cfg[1700], buf[512];
        snprintf(cfg, sizeof(cfg), "%s", app_settings_path(app) ? app_settings_path(app) : "");
        FILE *cf = cfg[0] ? fopen(cfg, "rb") : NULL;
        size_t nn = cf ? fread(buf, 1, sizeof(buf) - 1, cf) : 0;
        if(cf) fclose(cf);
        buf[nn] = 0;
        st_check(st, strstr(buf, "words=off") != NULL, "words=off persisted in %s (%s)", cfg, buf);
        /* A swipe up from the rows now at their end closes the panel (a
         * second slow drag takes them to the end first). */
        ptr_drag_hold(app, 200, 330, 200, 130, 20, 16, 80);
        advance_ms(st, app, RA_UI_BOUNCE_MS + 40);
        st_check(st, ra_ui_settings_open(ui) && ra_setpanel_scroll_y(sp) == ra_setpanel_scroll_max(sp),
                 "a second drag takes the rows to their end (scroll %d of %d)", (int)ra_setpanel_scroll_y(sp),
                 (int)ra_setpanel_scroll_max(sp));
        SWIPE_FAST(app, 130, 300, 130, 150);
        advance_ms(st, app, 260);
        st_check(st, !ra_ui_settings_open(ui), "a swipe up with the rows at their end closes Settings");
        if(ra_ui_settings_open(ui)) ra_ui_set_settings_open(ui, 0);
        advance_ms(st, app, 60);
        mock_backend_reanchor(mb, 0);
        mock_backend_set_playing(mb, 1);
        ra_ui_word_stats_t o0, o1;
        ra_ui_word_stats(ui, &o0);
        advance_ms(st, app, 2000);
        ra_ui_word_stats(ui, &o1);
        lv_area_t na;
        st_check(st, !ra_ui_word_area(ui, &na) && ra_ui_word_index(ui) == -1 && o1.moves == o0.moves &&
                     ra_ui_highlighted_sentence(ui) >= 0,
                 "off: no underline and no moves while the sentence highlight carries on");
        ra_ui_choose_setting(ui, RA_UI_SET_WORDS, 1);
        advance_ms(st, app, 150);
        st_check(st, ra_ui_word_area(ui, &na) && ra_ui_word_index(ui) >= 0, "on again: the underline returns at once");
        mock_backend_set_playing(mb, 0);
    }

done:
    lv_display_remove_event_cb_with_user_data(lv_display_get_default(), wd_invalidate_cb, NULL);
    ra_trans_set_env(&env0);
    ra_theme_set(RA_THEME_LIGHT);
    if(app) app_destroy(app);
    st_step_end(st, id, fb, NULL, "word underline: package times + by length, two strips per change, idle nothing, Settings row scrolls, off persisted");
}

/* ---- Vocalizer books: the iPod voice reads a text-only edition --------------
 * A "narration": "vocalizer" package (NanoApps-platform tools/vocalizer_book.py)
 * next to a recorded book in one Library. Every input below is real LVGL
 * pointer input (press, move, release through the indev), except the
 * physical Play/Pause clicks, which use the device key codes. */
static void voc_tap_obj(app_t *app, lv_obj_t *o)
{
    if(o == NULL) return;
    lv_area_t a;
    lv_obj_update_layout(o);
    lv_obj_get_coords(o, &a);
    ptr_tap(app, (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
}

#define VOC_EXTRA 30
/* Rev 4: the drawer is the only control surface. A tap on the state bar
 * opens it; a tap on the dimmed page closes it. */
static void voc_drawer_tap(st_t *st, app_t *app, int button)
{
    ra_ui_t *ui = ui_of(app);
    if(!ra_ui_sheet_open(ui)) ptr_tap(app, 120, RA_UI_H - 8);
    advance_ms(st, app, 400);
    st_check(st, ra_ui_sheet_open(ui), "a tap on the state bar opens the drawer");
    voc_tap_obj(app, ra_ui_button(ui, button));
    advance_ms(st, app, 50);
}
static void voc_drawer_close(st_t *st, app_t *app)
{
    ra_ui_t *ui = ui_of(app);
    if(ui && ra_ui_sheet_open(ui)) ptr_tap(app, 120, 60);
    advance_ms(st, app, 400);
    st_check(st, ui == NULL || !ra_ui_sheet_open(ui), "a tap on the dimmed page closes the drawer");
}

static int voc_stage(st_t *st, const char *dir, const char *id)
{
    ra_manifest_t m;
    char err[256];
    if(ra_manifest_load(st->o->package_dir, &m, err, sizeof(err)) != 0) return -1;
    char cmd[3200], path[1600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s/chapters'", dir, dir);
    if(system(cmd) != 0) return -1;
    FILE *f;
    snprintf(path, sizeof(path), "%s/manifest.json", dir);
    if((f = fopen(path, "w")) == NULL) return -1;
    fprintf(f, "{\n  \"format\": \"ipod-readalong\",\n  \"version\": 1,\n  \"narration\": \"vocalizer\",\n"
               "  \"book\": {\"id\": \"%s\", \"title\": \"The Lantern Keeper (voice)\", "
               "\"author\": \"ReadAlong Fixture Authors\", \"language\": \"en\"},\n  \"chapters\": [", id);
    for(int i = 0; i < m.chapter_count; i++) {
        fprintf(f, "%s\n    {\"id\": \"ch%02d\", \"title\": \"%s\", \"text\": \"chapters/ch%02d.txt\"}",
                i ? "," : "", i + 1, m.chapters[i].title, i + 1);
        snprintf(cmd, sizeof(cmd), "cp '%s/%s' '%s/chapters/ch%02d.txt'", st->o->package_dir, m.chapters[i].text, dir, i + 1);
        if(system(cmd) != 0) { fclose(f); return -1; }
        if(i == 0) {
            /* A chapter taller than the view, so the column scrolls. */
            snprintf(path, sizeof(path), "%s/chapters/ch01.txt", dir);
            FILE *t = fopen(path, "a");
            if(t == NULL) { fclose(f); return -1; }
            for(int k = 1; k <= VOC_EXTRA; k++)
                fprintf(t, "%sThe keeper counted wave number %d, and the lamp turned on through the night.\n",
                        k % 4 == 1 ? "\n" : "", k);
            fclose(t);
        }
    }
    fprintf(f, "\n  ]\n}\n");
    fclose(f);
    return m.chapter_count;
}

static void step_vocalizer(st_t *st, const app_opts_t *base)
{
    const char *id = "41";
    int fb = st_step_begin(st, id, "Vocalizer: a text-only book read by the iPod voice, voice badge, same reader (light, dark)");

    char libdir[1400], statedir[1400], booksdir[1500], rec[1600], voc[1600], cmd[3400];
    snprintf(libdir, sizeof(libdir), "%s/voclib", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/voclib-state", st->sandbox);
    snprintf(booksdir, sizeof(booksdir), "%s/books", libdir);
    snprintf(rec, sizeof(rec), "%s/the-lantern-keeper", booksdir);
    snprintf(voc, sizeof(voc), "%s/lantern-voice", booksdir);
    st_rm_rf_sandbox(libdir);
    st_rm_rf_sandbox(statedir);
    ensure_dir(booksdir);
    ensure_dir(statedir);
    snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", st->o->package_dir, rec);
    st_check(st, system(cmd) == 0, "could not stage the recorded book");
    int chapters = voc_stage(st, voc, "lantern-voice");
    st_check(st, chapters >= 2, "could not stage the voice edition (%d chapters)", chapters);
    {
        ra_manifest_t m;
        char err[256] = "";
        int rc = ra_manifest_load(voc, &m, err, sizeof(err));
        st_check(st, rc == 0 && m.vocalizer == 1 && m.audio_count == 0 && m.chapter_count == chapters &&
                         m.chapters[0].cues[0] == '\0' && m.chapters[0].audio_id[0] == '\0',
                 "voice manifest must parse as vocalizer with no audio or cues (%s)", err);
    }

    static const int voc_themes[2] = { APP_THEME_LIGHT, APP_THEME_DARK };
    for(int vt = 0; vt < 2; vt++) {
        int theme = voc_themes[vt];
        const char *tn = theme == APP_THEME_DARK ? "dark" : "light";
        st_rm_rf_sandbox(statedir);       /* each theme starts unread */
        ensure_dir(statedir);
        app_opts_t ao = *base;
        ao.package_dir = NULL;
        ao.library_dir = booksdir;
        ao.state_dir = statedir;
        ao.state_path = NULL;
        ao.fresh = 1;
        ao.start_playing = 0;
        ao.theme = theme;
        ao.headless = st->o->use_window ? 0 : 1;
        char err[512] = "";
        app_t *app = app_create(&ao, err, sizeof(err));
        if(!st_check(st, app != NULL, "voice library app failed: %s", err)) continue;
        lv_timer_handler();
        ptr_attach();
        st_check(st, app_library_book_count(app) == 2, "library must list both editions (got %d)",
                 app_library_book_count(app));
        /* Title sort: "The Lantern Keeper" < "The Lantern Keeper (voice)". */
        lv_obj_t *vrow = app_library_row(app, 1);
        lv_obj_t *rrow = app_library_row(app, 0);
        st_check(st, vrow && lib_row_label(vrow, "iPod voice") != NULL, "voice row must say \"iPod voice\"");
        st_check(st, rrow && lib_row_label(rrow, "iPod voice") == NULL, "recorded row must not carry the voice badge");
        char shot[64];
        snprintf(shot, sizeof(shot), "41_voice_library_%s", tn);
        st_shot(st, app, shot);

        /* Open the voice book with a real tap on its row. */
        voc_tap_obj(app, vrow);
        advance_ms(st, app, 400);
        ra_ui_t *ui = ui_of(app);
        if(!st_check(st, ui != NULL && !app_library_in_library(app) && app_is_vocalizer(app),
                     "tapping the voice row must open it in the same reader")) { ptr_detach(); app_destroy(app); continue; }
        int vs = -1, vi = -1, starts = 0, joins = 0;
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, vs == APP_SAY_IDLE && ra_ui_highlighted_sentence(ui) < 0 && !app_state(app)->playing,
                 "an opened voice book waits for Play (state %d)", vs);

        /* Play (the physical key: no Play row on screen): preparing, then
         * the first sentence lights. */
        st_check(st, app_key_press(app, APP_KEY_TOGGLE, 0) == APP_KEY_ACT_PLAY, "the play/pause key plays the voice book");
        advance_ms(st, app, 50);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, vs == APP_SAY_PREPARING && app_state(app)->playing,
                 "Play starts the voice (preparing, state %d)", vs);
        st_check(st, strstr(ra_ui_strip_text(ui), "Preparing") != NULL,
                 "the state bar says the voice is preparing (is '%s')", ra_ui_strip_text(ui));
        snprintf(shot, sizeof(shot), "41_voice_drawer_%s", tn);
        ptr_tap(app, 120, RA_UI_H - 8);
        advance_ms(st, app, 400);
        st_check(st, ra_ui_sheet_open(ui), "a tap on the state bar opens the drawer");
        st_shot(st, app, shot);
        voc_drawer_close(st, app);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, vs == APP_SAY_PLAYING && vi == 0 && ra_ui_highlighted_sentence(ui) == 0,
                 "first sentence spoken and highlighted (state %d sentence %d hl %d)", vs, vi,
                 ra_ui_highlighted_sentence(ui));
        snprintf(shot, sizeof(shot), "41_voice_reading_%s", tn);
        st_shot(st, app, shot);

        /* The highlight follows the voice sentence by sentence, in view. */
        int moved = 0, wrong = 0, out = 0;
        for(int t = 0; t < 40000 && moved < 3; t += 50) {
            int before = vi;
            advance_ms(st, app, 50);
            app_voice(app, &vs, &vi, &starts, &joins);
            if(vi != before) {
                moved++;
                ui_settle(st, app);
                if(ra_ui_highlighted_sentence(ui) != vi) wrong++;
                if(!ra_ui_row_in_view(ui, vi)) out++;
            }
        }
        st_check(st, moved == 3 && wrong == 0 && out == 0,
                 "highlight follows three sentence changes (moved %d, wrong %d, out of view %d)", moved, wrong, out);

        /* Tap a later sentence: the voice restarts there. */
        int target = -1;
        /* Paragraph flow: a later sentence whose first lines show clear of the
         * bottom fade (it may run on below it); tapped on its first line. */
        for(int s = vi + 2; s < ch_of(app)->sentence_count; s++) {
            int32_t rel = ra_ui_row_top(ui, s) - ra_ui_scroll_y(ui);
            if(ra_ui_row_in_view(ui, s) || (rel >= 0 && rel + 40 <= RA_UI_TEXT_COL_H - RA_UI_FADE_BOTTOM)) { target = s; break; }
        }
        if(st_check(st, target > vi, "a later sentence must be in view (voice at %d)", vi)) {
            int y = RA_UI_TEXT_COL_Y + ra_ui_row_top(ui, target) - ra_ui_scroll_y(ui) + 20;
            ptr_tap(app, 120, y);
            advance_ms(st, app, 450);
            app_voice(app, &vs, &vi, &starts, &joins);
            st_check(st, vi == target && vs == APP_SAY_PLAYING && ra_ui_highlighted_sentence(ui) == target,
                     "tap on sentence %d speaks it (voice %d state %d hl %d)", target, vi, vs, ra_ui_highlighted_sentence(ui));
        }

        /* Physical keys: double = next sentence, triple = back one. */
        int at = vi;
        st_check(st, app_key_press(app, APP_KEY_NEXT, 0) == APP_KEY_ACT_NEXT, "double click must move ahead");
        advance_ms(st, app, 450);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, vi == at + 1 && ra_ui_highlighted_sentence(ui) == at + 1, "next sentence (%d -> %d)", at, vi);
        st_check(st, app_key_press(app, APP_KEY_BACK, 0) == APP_KEY_ACT_PREV, "triple click must move back");
        advance_ms(st, app, 450);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, vi == at, "back a sentence (%d)", vi);

        /* Scroll away with a finger: follow pauses, "Now reading" returns. */
        ptr_drag_hold(app, 120, 300, 120, 80, 11, 20, 200);
        ui_settle(st, app);
        st_check(st, !app_state(app)->follow, "a drag while the voice reads pauses follow");
        lv_obj_t *follow = ra_ui_button(ui, RA_UI_BTN_FOLLOW);
        st_check(st, follow && ra_ui_strip_follow(ui), "the state bar must offer the way back (Now reading)");
        voc_tap_obj(app, follow);
        ui_settle(st, app);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, app_state(app)->follow && ra_ui_row_in_view(ui, vi), "Now reading glides back to the spoken sentence");

        /* Pause (the key): held, highlight kept, nothing repaints. */
        app_key_press(app, APP_KEY_TOGGLE, 0);
        advance_ms(st, app, 50);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, vs == APP_SAY_HELD && !app_state(app)->playing && ra_ui_highlighted_sentence(ui) == vi,
                 "Pause holds the voice and keeps the highlight (state %d)", vs);
        advance_ms(st, app, 3400);          /* the pill says Paused and leaves */
        lv_display_add_event_cb(lv_display_get_default(), ep_invalidate_cb, LV_EVENT_INVALIDATE_AREA, NULL);
        int idle = pol_idle_areas(st, app, 3000);
        lv_display_remove_event_cb_with_user_data(lv_display_get_default(), ep_invalidate_cb, NULL);
        st_check(st, idle == 0, "a held voice book never redraws (%d areas in 3 s)", idle);
        int held_at = vi;
        app_key_press(app, APP_KEY_TOGGLE, 0);
        advance_ms(st, app, 50);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, vs == APP_SAY_PLAYING && vi == held_at, "Play resumes the held sentence (%d)", vi);

        /* Last sentence (scrolled to, tapped), then the voice reads on into
         * the next chapter by itself. */
        int last = ch_of(app)->sentence_count - 1;
        ra_ui_scroll_to_sentence(ui, last);
        ui_settle(st, app);
        {
            int y = RA_UI_TEXT_COL_Y + ra_ui_row_top(ui, last) - ra_ui_scroll_y(ui) + ra_ui_row_height(ui, last) / 2;
            ptr_tap(app, 120, y);
            advance_ms(st, app, 450);
            app_voice(app, &vs, &vi, &starts, &joins);
            st_check(st, vi == last && ra_ui_highlighted_sentence(ui) == last, "tap on the last sentence (%d) speaks it (%d)",
                     last, vi);
        }
        int ch0 = app_chapter_index(app);
        for(int t = 0; t < 180000 && app_chapter_index(app) == ch0; t += 100) advance_ms(st, app, 100);
        advance_ms(st, app, 100);
        ui_settle(st, app);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, app_chapter_index(app) == ch0 + 1 && joins == 1 && vs == APP_SAY_PLAYING &&
                     ra_ui_highlighted_sentence(ui) == vi && ra_ui_row_in_view(ui, vi),
                 "chapter end reads on into chapter %d (now %d, joins %d, state %d)", ch0 + 2,
                 app_chapter_index(app) + 1, joins, vs);
        snprintf(shot, sizeof(shot), "41_voice_next_chapter_%s", tn);
        st_shot(st, app, shot);

        /* A chapter chosen in Contents while the voice speaks: the voice
         * reads on from the top of that chapter (it used to stop). Real taps:
         * state bar, the drawer's Contents row, the chapter row. */
        int jump = app_chapter_index(app) + 1 < chapters ? app_chapter_index(app) + 1 : 0;
        int starts_before = starts;
        voc_drawer_tap(st, app, RA_UI_BTN_DRAWER_TOGGLE);
        advance_ms(st, app, 400);
        st_check(st, ra_ui_drawer_open(ui), "the drawer's Contents row opens Contents while the voice speaks");
        voc_tap_obj(app, ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + jump));
        advance_ms(st, app, 50);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, app_chapter_index(app) == jump && starts == starts_before + 1 && vi == 0 &&
                     (vs == APP_SAY_PREPARING || vs == APP_SAY_PLAYING) && app_state(app)->playing,
                 "Contents jump to chapter %d keeps the voice going from its top (chapter %d, starts %d->%d, "
                 "sentence %d, state %d)", jump + 1, app_chapter_index(app) + 1, starts_before, starts, vi, vs);
        advance_ms(st, app, 600);
        st_check(st, !ra_ui_drawer_open(ui), "Contents closes once the chosen chapter is ready");
        for(int t = 0; t < 30000 && vi < 2; t += 100) {
            advance_ms(st, app, 100);
            app_voice(app, &vs, &vi, &starts, &joins);
        }
        ui_settle(st, app);
        st_check(st, vs == APP_SAY_PLAYING && vi >= 2 && ra_ui_highlighted_sentence(ui) == vi,
                 "the voice reads the chosen chapter (sentence %d, state %d, hl %d)", vi, vs,
                 ra_ui_highlighted_sentence(ui));
        snprintf(shot, sizeof(shot), "41_voice_contents_jump_%s", tn);
        st_shot(st, app, shot);
        int left_ch = app_chapter_index(app), left_at = vi;

        /* Library (the left-edge swipe) stops the voice (as the device's Library does). */
        SWIPE_FAST(app, 4, 200, 140, 204);
        advance_ms(st, app, 600);
        app_voice(app, &vs, &vi, &starts, &joins);
        st_check(st, app_library_in_library(app) && app_ui(app) == NULL && vs == APP_SAY_IDLE,
                 "Library closes the voice book and stops speech (state %d)", vs);

        /* Spec: tapping a book opens it where you left it. The voice book
         * reopens at the chapter and sentence it stopped on, waits for Play,
         * and Play speaks that sentence. */
        vrow = app_library_row(app, 1);
        st_check(st, vrow && lib_row_label_prefix(vrow, "iPod voice \xC2\xB7 ", 14) != NULL,
                 "the voice row shows its progress after reading");
        voc_tap_obj(app, vrow);
        advance_ms(st, app, 400);
        ui = ui_of(app);
        if(st_check(st, ui != NULL && app_is_vocalizer(app), "the voice row reopens the reader")) {
            ui_settle(st, app);
            app_voice(app, &vs, &vi, &starts, &joins);
            st_check(st, app_chapter_index(app) == left_ch && vs == APP_SAY_IDLE &&
                         ra_ui_highlighted_sentence(ui) == left_at && ra_ui_row_in_view(ui, left_at),
                     "reopened at chapter %d sentence %d (chapter %d, state %d, hl %d)", left_ch + 1, left_at,
                     app_chapter_index(app) + 1, vs, ra_ui_highlighted_sentence(ui));
            snprintf(shot, sizeof(shot), "41_voice_reopened_%s", tn);
            st_shot(st, app, shot);
            st_check(st, app_key_press(app, APP_KEY_TOGGLE, 0) == APP_KEY_ACT_PLAY, "the play/pause key plays the reopened voice book");
            advance_ms(st, app, 450);
            app_voice(app, &vs, &vi, &starts, &joins);
            st_check(st, vs == APP_SAY_PLAYING && vi == left_at && ra_ui_highlighted_sentence(ui) == left_at,
                     "Play speaks the saved sentence %d (sentence %d, state %d)", left_at, vi, vs);
            SWIPE_FAST(app, 4, 200, 140, 204);
            advance_ms(st, app, 600);
        }
        ptr_detach();
        app_destroy(app);
    }
    st_step_end(st, id, fb, NULL, "voice book: library badge, play, follow, tap, keys, scroll, pause, read on, Contents jump, reopen where left");
}


/* ==========================================================================
 *  Toast pixels and bookmark removal (bmfix)                                 *
 *  RC6 device: a hold on a sentence showed an empty grey box with a shadow
 *  under the "Bookmark added" / "Already bookmarked" notice. The device
 *  renders DIRECT into one framebuffer (hb_lv_surface): only invalidated
 *  areas are redrawn. opts.direct does the same here and app_fb_stale
 *  compares that framebuffer with a fresh render, so a pixel the UI forgot
 *  to invalidate (a shadow left behind, a label not redrawn) fails; the
 *  pixel checks read what the panel shows: text in every pill, a shadow
 *  that falls off evenly under it (the grey box was the E4 9-slice's
 *  bottom edge cells anchored at the top of a shrunk cell, ui/ra_depth.c).
 *  Real pointer throughout.                                                  *
 * ========================================================================== */
static int s_bf_fail_shots;

static void bf_stale_shot(st_t *st, app_t *app, const char *tag)
{
    if(st->o->evidence_dir == NULL || s_bf_fail_shots >= 6) return;
    char p[1400];
    snprintf(p, sizeof(p), "%s/zz_stale_%s.bmp", st->o->evidence_dir, tag);
    app_fb_shot(app, p);
    snprintf(p, sizeof(p), "%s/zz_fresh_%s.bmp", st->o->evidence_dir, tag);
    app_screenshot(app, p);
    s_bf_fail_shots++;
}

/* Advance ms in 10 ms ticks; every 30 ms the framebuffer must equal a
 * fresh render. The first stale frame is reported and saved. */
static int bf_watch(st_t *st, app_t *app, int ms, const char *tag)
{
    int bad = 0;
    for(int t = 0; t < ms; t += 10) {
        advance_ms(st, app, 10);
        if((t / 10) % 3 != 2 && t + 10 < ms) continue;
        lv_area_t b = {0};
        int n = app_fb_stale(app, &b);
        if(n != 0 && !bad) {
            bad = 1;
            st_check(st, 0, "%s: %d stale pixels at +%d ms in %d,%d..%d,%d (framebuffer != fresh render)", tag, n, t + 10,
                     (int)b.x1, (int)b.y1, (int)b.x2, (int)b.y2);
            bf_stale_shot(st, app, tag);
        }
    }
    if(!bad) st_check(st, 1, "%s: framebuffer == fresh render for %d ms", tag, ms);
    return !bad;
}

/* A still press on (x, y) for hold_ms, the framebuffer checked every read. */
static void bf_hold(st_t *st, app_t *app, int x, int y, int hold_ms, const char *tag)
{
    int bad = 0;
    ptr_step(app, x, y, 1, 0);
    lv_timer_handler();
    for(int t = 0; t < hold_ms; t += 30) {
        ptr_step(app, x, y, 1, 30);
        lv_timer_handler();
        lv_area_t b = {0};
        int n = app_fb_stale(app, &b);
        if(n != 0 && !bad) {
            bad = 1;
            st_check(st, 0, "%s: %d stale pixels at %d ms of the hold in %d,%d..%d,%d", tag, n, t + 30, (int)b.x1,
                     (int)b.y1, (int)b.x2, (int)b.y2);
            bf_stale_shot(st, app, tag);
        }
    }
    ptr_step(app, x, y, 0, 10);
    lv_timer_handler();
}

/* F13 device parity: the panel (as scanned out) holds the logical canvas
 * turned for Home on the left, logical (x, y) at panel (y, 431 - x).
 * Returns the pixels that differ, -1 when there is no landscape canvas. */
static int land_panel_bad(app_t *app)
{
    int w = 0, h = 0, sp = 0, bad = 0;
    const uint32_t *c = app_fb_pixels(app, &w, &h, &sp);
    const uint32_t *p = app_panel_pixels(app);
    if(!c || !p || w != RA_UI_H || h != RA_UI_W || c == p) return -1;
    for(int y = 0; y < h; y++)
        for(int x = 0; x < w; x++)
            if((p[(RA_UI_H - 1 - x) * RA_UI_W + y] & 0xffffffu) != (c[y * sp + x] & 0xffffffu)) bad++;
    return bad;
}

static void bf_tap(app_t *app, int x, int y)
{
    ptr_step(app, x, y, 1, 0);
    lv_timer_handler();
    ptr_step(app, x, y, 1, 40);
    lv_timer_handler();
    ptr_step(app, x, y, 0, 40);
    lv_timer_handler();
}

static void bf_center(lv_obj_t *o, int *x, int *y)
{
    lv_area_t a;
    lv_obj_update_layout(o);
    lv_obj_get_coords(o, &a);
    *x = (a.x1 + a.x2) / 2;
    *y = (a.y1 + a.y2) / 2;
}

static void bf_fb_shot(st_t *st, app_t *app, const char *name)
{
    if(st->o->evidence_dir == NULL) return;
    char p[1400];
    snprintf(p, sizeof(p), "%s/%s.bmp", st->o->evidence_dir, name);
    if(app_fb_shot(app, p) == 0) {
        st->evidence_count++;
        st_out(st, "    evidence (framebuffer): %s", p);
    }
}

static int bf_luma(uint32_t c) { return (int)(((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 6 + (c & 255)) / 10; }
static int bf_dist(uint32_t a, uint32_t b)
{
    int d = 0;
    for(int s = 0; s < 24; s += 8) {
        int x = (int)((a >> s) & 255) - (int)((b >> s) & 255);
        d += x < 0 ? -x : x;
    }
    return d;
}

/* Pixels of the framebuffer inside o's box that stand off fill by more
 * than 60 (sum of channels): the glyphs of a label. */
static int bf_ink_px(app_t *app, lv_obj_t *o, uint32_t fill)
{
    int w, h, sp;
    const uint32_t *px = app_fb_pixels(app, &w, &h, &sp);
    if(px == NULL || o == NULL) return -1;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int n = 0;
    for(int y = a.y1; y <= a.y2; y++)
        for(int x = a.x1; x <= a.x2; x++)
            if(x >= 0 && y >= 0 && x < w && y < h && bf_dist(px[y * sp + x], fill) > 60) n++;
    return n;
}

/* A floating body (pill, toast, band) as the panel shows it: its face is
 * one colour, its label has glyphs, and the shadow under it falls off the
 * same along the whole straight bottom edge (no box below the middle). */
static void bf_body_ok(st_t *st, app_t *app, lv_obj_t *body, lv_obj_t *label, const char *what, int even)
{
    int w, h, sp;
    const uint32_t *px = app_fb_pixels(app, &w, &h, &sp);
    if(!st_check(st, px != NULL && body != NULL, "%s: shown", what)) return;
    lv_area_t a;
    lv_obj_get_coords(body, &a);
    int my = (a.y1 + a.y2) / 2;
    uint32_t face = px[my * sp + a.x1 + 6];
    int ink = bf_ink_px(app, label, face);
    st_check(st, ink > 20, "%s: the label shows on the face (%d glyph px, face %06x)", what, ink, (unsigned)(face & 0xffffff));
    /* The first rows under it, before the status pill's own shadow: as
     * dark under the middle as under the straight edge near the corner. */
    if(!even) return;               /* over the status pill (the band): bf_shadow_cells covers it */
    st_column(app_ui_mut(app), 0);  /* on paper: the text shows through a shadow */
    lv_refr_now(NULL);
    app_frame_done(app);
    int worst = 0, wk = 0;
    int cx = (a.x1 + a.x2) / 2, ex = a.x1 + 24;
    for(int k = 2; k <= 8; k++) {
        int y = a.y2 + k;
        if(y >= h) break;
        int d = bf_luma(px[y * sp + cx]) - bf_luma(px[y * sp + ex]);
        if(d < 0) d = -d;
        if(d > worst) { worst = d; wk = k; }
    }
    st_column(app_ui_mut(app), 1);
    lv_refr_now(NULL);
    app_frame_done(app);
    st_check(st, worst <= 6, "%s: the shadow under it is even (centre vs edge luma off by %d at +%d px; a box shows as > 6)",
             what, worst, wk);
}

/* Every E-level 9-slice on a body shorter / narrower than its two corner
 * cells (where the cells shrink), alone on flat paper: the shadow is
 * left-right symmetric and even along the straight bottom edge. The RC6
 * grey box was the bottom edge cell anchored at the top of its shrunk
 * slot (its under-the-body rows showed below the pill). */
static void bf_shadow_cells(st_t *st, app_t *app, const char *tn)
{
    static const struct { int e, r, w, h; uint8_t corners; const char *nm; } k_b[] = {
        { RA_E4, 16, 150, 32, RA_CORNERS_ALL, "toast E4 r16 32" },
        { RA_E4, 20, 150, RA_PILL_H, RA_CORNERS_ALL, "pill E4 r20 40" },
        { RA_E4, 12, 200, 60, RA_CORNERS_ALL, "band E4 r12 60" },
        { RA_E4, 12, 60, 32, RA_CORNERS_ALL, "narrow E4 r12 60x32" },
        { RA_E3, 16, 200, 60, RA_CORNERS_ALL, "sheet E3 r16 60" },
        { RA_E2, 12, 120, 30, RA_CORNERS_ALL, "card E2 r12 30" },
        { RA_E1, 8, 80, 20, RA_CORNERS_ALL, "thumb E1 r8 20" },
        { RA_E1, 4, 60, 12, RA_CORNERS_ALL, "E1 r4 12" },
    };
    lv_obj_t *ground = ra_w_box(lv_layer_top(), 0, 0, RA_UI_W, RA_UI_H, ra_theme_palette(ra_theme_get())->paper, LV_OPA_COVER);
    for(unsigned i = 0; i < sizeof(k_b) / sizeof(k_b[0]); i++) {
        int x = (RA_UI_W - k_b[i].w) / 2, y = 120;
        lv_obj_t *b = ra_comp_body(ground, x, y, k_b[i].w, k_b[i].h, (ra_elev_t)k_b[i].e, k_b[i].r, RA_C_FLOAT,
                                   k_b[i].corners, 0);
        advance_ms(st, app, 20);
        int w, h, sp;
        const uint32_t *px = app_fb_pixels(app, &w, &h, &sp);
        lv_area_t a;
        lv_obj_get_coords(b, &a);
        int sym = 0, even = 0, sk = 0, ek = 0;
        for(int k = 1; k <= 24; k++) {
            for(int j = 0; j < lv_area_get_width(&a) / 2; j += 3) {      /* under it: left vs right */
                int d = bf_luma(px[(a.y2 + k) * sp + a.x1 + j]) - bf_luma(px[(a.y2 + k) * sp + a.x2 - j]);
                if(d < 0) d = -d;
                if(d > sym) { sym = d; sk = k; }
            }
            for(int yy = a.y1; yy <= a.y2 + k && yy < h; yy += 3) {       /* beside it: left vs right */
                int d = bf_luma(px[yy * sp + a.x1 - k]) - bf_luma(px[yy * sp + a.x2 + k]);
                if(d < 0) d = -d;
                if(d > sym) { sym = d; sk = k; }
            }
            if(lv_area_get_width(&a) >= 2 * k_b[i].r + 16) {
                int d = bf_luma(px[(a.y2 + k) * sp + (a.x1 + a.x2) / 2]) - bf_luma(px[(a.y2 + k) * sp + a.x1 + k_b[i].r + 4]);
                if(d < 0) d = -d;
                if(d > even) { even = d; ek = k; }
            }
        }
        st_check(st, sym <= 3 && even <= 4, "%s %s: shadow symmetric (%d at +%d) and even under the edge (%d at +%d)", tn,
                 k_b[i].nm, sym, sk, even, ek);
        lv_obj_delete(b);
    }
    lv_obj_delete(ground);
    advance_ms(st, app, 20);
}

static int bf_file_has(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    if(f == NULL) return 0;
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

/* The bookmarks of the book, as the .bm on disk counts them. */
static int bf_bm_lines(const char *path)
{
    FILE *f = fopen(path, "rb");
    if(f == NULL) return -1;
    char line[512];
    int n = -1;                           /* the RABM header */
    while(fgets(line, sizeof(line), f)) n++;
    fclose(f);
    return n;
}

static void step_toast_pixels(st_t *st, const app_opts_t *base)
{
    const char *id = "31";
    int fb = st_step_begin(st, id, "toasts on the device framebuffer (DIRECT, == fresh render every frame, text in every pill, even shadow) + bookmark removal (hold toggles, Undo 4 s, Contents swipe / hold -> Delete, .bm + bookmarks.txt in sync); light + dark, 3 accents, portrait + landscape; real pointer");
    char libdir[1400], statedir[1400], book[1500], cmd[3200], bm[1600], exp[1600];
    snprintf(libdir, sizeof(libdir), "%s/bmfix-lib", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/bmfix-state", st->sandbox);
    snprintf(book, sizeof(book), "%s/the-lantern-keeper", libdir);
    snprintf(bm, sizeof(bm), "%s/the-lantern-keeper.bm", statedir);
    snprintf(exp, sizeof(exp), "%s/%s", book, RA_UI_EXPORT_FILE);
    for(int dark = 0; dark < 2; dark++) {
        const char *tn = dark ? "dark" : "light";
        char tag[96];
        st_rm_rf_sandbox(libdir);
        st_rm_rf_sandbox(statedir);
        mkdir(libdir, 0755);
        mkdir(statedir, 0755);
        snprintf(cmd, sizeof(cmd), "cp -R '%s' '%s'", base->package_dir, book);
        st_check(st, system(cmd) == 0, "stage library (%s)", tn);
        app_opts_t ao = *base;
        ao.package_dir = NULL;
        ao.library_dir = libdir;
        ao.state_dir = statedir;
        ao.state_path = NULL;
        ao.fresh = 1;
        ao.start_playing = 0;
        ao.headless = 1;
        ao.direct = 1;
        ao.theme = dark ? APP_THEME_DARK : APP_THEME_LIGHT;
        char err[512] = "";
        app_t *app = app_create(&ao, err, sizeof(err));
        if(!st_check(st, app != NULL, "bmfix app (%s): %s", tn, err)) continue;
        ptr_attach();
        lv_timer_handler();
        lv_obj_t *r0 = app_library_row(app, 0);
        if(r0) cf_tap_obj(app, r0, -1);
        advance_ms(st, app, 500);
        ra_ui_t *ui = app_ui_mut(app);
        if(!st_check(st, ui != NULL, "book opened (%s)", tn)) { ptr_detach(); app_destroy(app); continue; }
        snprintf(tag, sizeof(tag), "rest_%s", tn);
        bf_watch(st, app, 90, tag);
        bf_shadow_cells(st, app, tn);
        bf_watch(st, app, 60, "after_shadow_cells");

        /* 1. Hold: added. The pill has its text and an even shadow; every
         *    frame of the hold, the pill and its hide is the fresh render. */
        int cx = 120, cy = 120, s = 1;
        st_sentence_xy(ui, s, &cx, &cy);
        snprintf(tag, sizeof(tag), "hold_add_%s", tn);
        bf_hold(st, app, cx, cy, 900, tag);
        st_check(st, ra_ui_bookmark_count(ui) == 1 && strcmp(ra_ui_notice_text(ui), "Bookmark added") == 0,
                 "%s: a hold adds a bookmark (%d, notice '%s')", tn, ra_ui_bookmark_count(ui), ra_ui_notice_text(ui));
        st_check(st, bf_bm_lines(bm) == 1 && bf_file_has(exp, "1. Ch 1"), "%s: .bm and bookmarks.txt list it (%d)", tn,
                 bf_bm_lines(bm));
        snprintf(tag, sizeof(tag), "toast_added_%s", tn);
        bf_watch(st, app, 120, tag);
        bf_body_ok(st, app, ra_ui_toast(ui), lv_obj_get_child(ra_ui_toast(ui), 0), tag, 1);
        snprintf(tag, sizeof(tag), "bmfix_toast_added_%s", tn);
        bf_fb_shot(st, app, tag);
        snprintf(tag, sizeof(tag), "toast_added_hide_%s", tn);
        bf_watch(st, app, RA_UI_NOTICE_MS + 300, tag);
        st_check(st, ra_ui_toast(ui) == NULL, "%s: the notice is gone after %d ms", tn, RA_UI_NOTICE_MS);

        /* 2. Hold again: removed, the notice offers Undo for 4 s. */
        snprintf(tag, sizeof(tag), "hold_remove_%s", tn);
        bf_hold(st, app, cx, cy, 900, tag);
        st_check(st, ra_ui_bookmark_count(ui) == 0 && strcmp(ra_ui_notice_text(ui), RA_UI_BM_REMOVED) == 0 &&
                         ra_ui_undo_active(ui) && ra_ui_bookmark_mark(ui, 0) == NULL,
                 "%s: a hold on a bookmarked sentence removes it, mark gone, Undo offered (%d, '%s')", tn,
                 ra_ui_bookmark_count(ui), ra_ui_notice_text(ui));
        st_check(st, bf_bm_lines(bm) == 0 && bf_file_has(exp, "No bookmarks."), "%s: .bm and bookmarks.txt follow (%d)", tn,
                 bf_bm_lines(bm));
        snprintf(tag, sizeof(tag), "toast_removed_%s", tn);
        bf_watch(st, app, 120, tag);
        lv_obj_t *undo = ra_ui_toast_undo(ui);
        st_check(st, undo != NULL, "%s: the removal notice shows Undo", tn);
        bf_body_ok(st, app, ra_ui_toast(ui), lv_obj_get_child(ra_ui_toast(ui), 0), tag, 1);
        if(undo) {
            lv_area_t ta, ua;
            lv_obj_get_coords(ra_ui_toast(ui), &ta);
            lv_obj_get_coords(undo, &ua);
            const uint32_t *px = app_fb_pixels(app, NULL, NULL, NULL);
            int w, h, sp;
            px = app_fb_pixels(app, &w, &h, &sp);
            uint32_t face = px[((ta.y1 + ta.y2) / 2) * sp + ta.x1 + 6];
            st_check(st, bf_ink_px(app, undo, face) > 10 && ua.x1 >= ta.x1 && ua.x2 <= ta.x2,
                     "%s: Undo has glyphs and sits inside the pill (%d px)", tn, bf_ink_px(app, undo, face));
            st_check(st, lv_area_get_height(&ta) + 12 >= 44, "%s: the Undo pill is a 44 px target (%d + 12)", tn,
                     (int)lv_area_get_height(&ta));
        }
        snprintf(tag, sizeof(tag), "bmfix_toast_removed_undo_%s", tn);
        bf_fb_shot(st, app, tag);
        /* Undo (a real tap on it): back, with the files. */
        if(undo) {
            int ux, uy;
            bf_center(undo, &ux, &uy);
            bf_tap(app, ux, uy);
        }
        st_check(st, ra_ui_bookmark_count(ui) == 1 && ra_ui_bookmarks(ui)[0].sentence == s &&
                         strcmp(ra_ui_notice_text(ui), RA_UI_BM_RESTORED) == 0 && !ra_ui_undo_active(ui),
                 "%s: a tap on Undo restores it (%d, '%s')", tn, ra_ui_bookmark_count(ui), ra_ui_notice_text(ui));
        st_check(st, bf_bm_lines(bm) == 1 && bf_file_has(exp, "1. Ch 1"), "%s: Undo writes .bm and bookmarks.txt (%d)", tn,
                 bf_bm_lines(bm));
        snprintf(tag, sizeof(tag), "toast_restored_%s", tn);
        bf_watch(st, app, RA_UI_NOTICE_MS + 300, tag);
        /* Removed again and left alone: Undo ends with the notice at 4 s. */
        bf_hold(st, app, cx, cy, 900, "hold_remove2");
        snprintf(tag, sizeof(tag), "toast_undo_expiry_%s", tn);
        bf_watch(st, app, RA_UI_UNDO_MS - 600, tag);     /* the removal was 300 ms before the release */
        st_check(st, ra_ui_toast(ui) != NULL && ra_ui_undo_active(ui), "%s: Undo still offered at %d ms", tn, RA_UI_UNDO_MS - 300);
        bf_watch(st, app, 500, tag);
        st_check(st, ra_ui_toast(ui) == NULL && !ra_ui_undo_active(ui) && ra_ui_bookmark_count(ui) == 0,
                 "%s: at %d ms the notice and its Undo are gone, the removal stands", tn, RA_UI_UNDO_MS);

        /* 3. Every accent: Undo and its pill on the panel. */
        for(int ac = 0; ac < RA_ACCENT_COUNT; ac++) {
            ra_ui_choose_setting(ui, RA_UI_SET_ACCENT, ac);
            advance_ms(st, app, 60);
            bf_hold(st, app, cx, cy, 900, "accent_add");
            advance_ms(st, app, RA_UI_NOTICE_MS + 100);
            bf_hold(st, app, cx, cy, 900, "accent_remove");
            snprintf(tag, sizeof(tag), "toast_undo_%s_%s", ra_accent_name(ac), tn);
            bf_watch(st, app, 90, tag);
            undo = ra_ui_toast_undo(ui);
            if(st_check(st, undo != NULL, "%s: Undo shown", tag)) {
                bf_body_ok(st, app, ra_ui_toast(ui), undo, tag, 1);
                const ra_palette_t *P = ra_theme_palette_ex(dark ? RA_THEME_DARK : RA_THEME_LIGHT, ac);
                double cr = th_ratio(P->accent, P->float_);
                st_check(st, cr >= 4.5, "%s: Undo (accent %06x) on the pill (float %06x) %.2f:1 >= 4.5", tag,
                         (unsigned)P->accent, (unsigned)P->float_, cr);
            }
            snprintf(tag, sizeof(tag), "toast_undo_%s_%s_hide", ra_accent_name(ac), tn);
            bf_watch(st, app, RA_UI_UNDO_MS + 200, tag);
        }
        ra_ui_choose_setting(ui, RA_UI_SET_ACCENT, RA_ACCENT_BLUE);
        advance_ms(st, app, 60);

        /* 4. Every other notice and one-shot pill, and the band. */
        static const char *k_notices[] = { "Position saved", "Sleep timer \xC2\xB7 Paused", "Not narrated",
                                           "Seek unavailable", "Bookmarks full", "Tap a sentence to hear it",
                                           "Could not load chapter" };
        for(unsigned i = 0; i < sizeof(k_notices) / sizeof(k_notices[0]); i++) {
            ra_ui_set_notice(ui, k_notices[i]);
            snprintf(tag, sizeof(tag), "notice%u_%s", i, tn);
            bf_watch(st, app, 60, tag);
            bf_body_ok(st, app, ra_ui_toast(ui), lv_obj_get_child(ra_ui_toast(ui), 0), tag, 1);
            bf_watch(st, app, RA_UI_NOTICE_MS + 200, tag);
            st_check(st, ra_ui_toast(ui) == NULL, "%s: gone", tag);
        }
        ra_ui_show_resumed(ui);
        snprintf(tag, sizeof(tag), "resumed_%s", tn);
        bf_watch(st, app, 60, tag);
        if(ra_ui_toast(ui)) bf_body_ok(st, app, ra_ui_toast(ui), lv_obj_get_child(ra_ui_toast(ui), 0), tag, 1);
        bf_watch(st, app, RA_UI_RESUMED_MS + 300, tag);
        ra_ui_set_error(ui, "Could not load", "Try it from Contents");
        snprintf(tag, sizeof(tag), "band_%s", tn);
        bf_watch(st, app, 60, tag);
        lv_obj_t *band = ra_ui_band(ui);
        if(st_check(st, band != NULL, "%s: the error band shows", tag)) {
            bf_body_ok(st, app, band, lv_obj_get_child(band, 1), tag, 0);
            snprintf(tag, sizeof(tag), "bmfix_band_%s", tn);
            bf_fb_shot(st, app, tag);
        }
        snprintf(tag, sizeof(tag), "band_hide_%s", tn);
        bf_watch(st, app, 4300, tag);
        ra_ui_set_error(ui, NULL, NULL);
        bf_watch(st, app, 90, tag);

        /* 5. Contents: two bookmarks; a swipe left reveals Delete, a tap
         *    beside it keeps the bookmark, a hold reveals it too, a tap on
         *    it removes. Opened from the drawer's Bookmarks row. */
        bf_hold(st, app, cx, cy, 900, "contents_add1");
        int cx2 = cx, cy2 = cy;
        st_sentence_xy(ui, s + 1, &cx2, &cy2);
        advance_ms(st, app, 200);
        bf_hold(st, app, cx2, cy2, 900, "contents_add2");
        st_check(st, ra_ui_bookmark_count(ui) == 2, "%s: two bookmarks for Contents (%d)", tn, ra_ui_bookmark_count(ui));
        advance_ms(st, app, RA_UI_NOTICE_MS + 100);
        se_open_sheet(st, app);
        lv_obj_t *bl = ra_ui_button(ui, RA_UI_BTN_BOOKMARK_LIST);
        if(bl) {
            int bx, by;
            bf_center(bl, &bx, &by);
            bf_tap(app, bx, by);
        }
        advance_ms(st, app, 500);
        st_check(st, ra_ui_drawer_open(ui), "%s: the drawer's Bookmarks row opens Contents at Bookmarks", tn);
        lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_BOOKMARK_ROW0);
        if(st_check(st, row != NULL, "%s: a bookmark row", tn)) {
            int rx, ry;
            bf_center(row, &rx, &ry);
            st_check(st, ry > 60 && ry < RA_UI_H - 30, "%s: the row is on screen (y %d)", tn, ry);
            SWIPE_FAST(app, 200, ry, 90, ry);
            advance_ms(st, app, 60);
            st_check(st, ra_ui_bookmark_prompt(ui) == 0 && ra_ui_bookmark_delete(ui, 0) != NULL && ra_ui_drawer_open(ui) &&
                             ra_ui_bookmark_count(ui) == 2,
                     "%s: a swipe left on the row reveals Delete (prompt %d), Contents stays", tn, ra_ui_bookmark_prompt(ui));
            snprintf(tag, sizeof(tag), "contents_delete_%s", tn);
            bf_watch(st, app, 60, tag);
            lv_obj_t *del = ra_ui_bookmark_delete(ui, 0);
            if(del) {
                lv_area_t da;
                lv_obj_get_coords(del, &da);
                st_check(st, lv_area_get_width(&da) >= 44 && lv_area_get_height(&da) >= 44, "%s: Delete target %dx%d", tn,
                         (int)lv_area_get_width(&da), (int)lv_area_get_height(&da));
                const ra_palette_t *P = ra_theme_palette_ex(dark ? RA_THEME_DARK : RA_THEME_LIGHT, RA_ACCENT_BLUE);
                double cr = th_ratio(P->paper, P->warn);
                st_check(st, cr >= 4.5, "%s: Delete (paper on warn) %.2f:1 >= 4.5", tn, cr);
                lv_obj_t *pill = lv_obj_get_child(del, 0);
                int ink = bf_ink_px(app, lv_obj_get_child(pill, 0), P->warn);
                st_check(st, ink > 20, "%s: Delete's label shows on its pill (%d px)", tn, ink);
            }
            snprintf(tag, sizeof(tag), "bmfix_contents_delete_%s", tn);
            bf_fb_shot(st, app, tag);
            /* swipe right hides it */
            SWIPE_FAST(app, 90, ry, 200, ry);
            advance_ms(st, app, 60);
            st_check(st, ra_ui_bookmark_prompt(ui) < 0 && ra_ui_drawer_open(ui), "%s: a swipe right hides Delete", tn);
            /* reveal, then a tap beside Delete keeps the bookmark */
            SWIPE_FAST(app, 200, ry, 90, ry);
            advance_ms(st, app, 60);
            bf_tap(app, 60, ry);
            advance_ms(st, app, 60);
            st_check(st, ra_ui_bookmark_prompt(ui) < 0 && ra_ui_bookmark_count(ui) == 2 && ra_ui_drawer_open(ui),
                     "%s: a tap beside Delete keeps the bookmark (%d)", tn, ra_ui_bookmark_count(ui));
            /* left alone, Delete hides after RA_UI_BM_REVEAL_MS */
            SWIPE_FAST(app, 200, ry, 90, ry);
            snprintf(tag, sizeof(tag), "contents_reveal_timeout_%s", tn);
            bf_watch(st, app, RA_UI_BM_REVEAL_MS + 100, tag);
            st_check(st, ra_ui_bookmark_prompt(ui) < 0 && ra_ui_bookmark_count(ui) == 2, "%s: Delete hides by itself", tn);
            /* a hold reveals it; a tap on it removes */
            bf_hold(st, app, 100, ry, 700, "contents_hold");
            st_check(st, ra_ui_bookmark_prompt(ui) == 0 && ra_ui_bookmark_delete(ui, 0) != NULL,
                     "%s: a hold on the row reveals Delete (prompt %d)", tn, ra_ui_bookmark_prompt(ui));
            del = ra_ui_bookmark_delete(ui, 0);
            int remaining = ra_ui_bookmarks(ui)[1].sentence;
            if(del) {
                int dx, dy;
                bf_center(del, &dx, &dy);
                bf_tap(app, dx, dy);
            }
            advance_ms(st, app, 60);
            st_check(st, ra_ui_bookmark_count(ui) == 1 && ra_ui_bookmarks(ui)[0].sentence == remaining && ra_ui_drawer_open(ui) &&
                             strcmp(ra_ui_notice_text(ui), RA_UI_BM_REMOVED) == 0,
                     "%s: a tap on Delete removes that bookmark, Contents stays (%d left)", tn, ra_ui_bookmark_count(ui));
            st_check(st, bf_bm_lines(bm) == 1 && bf_file_has(exp, "1. Ch 1") && !bf_file_has(exp, "2. Ch"),
                     "%s: .bm and bookmarks.txt list the one left (%d)", tn, bf_bm_lines(bm));
            snprintf(tag, sizeof(tag), "contents_deleted_%s", tn);
            bf_watch(st, app, 90, tag);
            snprintf(tag, sizeof(tag), "bmfix_contents_deleted_%s", tn);
            bf_fb_shot(st, app, tag);
            /* and the last one: the section goes, the export says so */
            row = ra_ui_button(ui, RA_UI_BTN_BOOKMARK_ROW0);
            if(row) {
                bf_center(row, &rx, &ry);
                SWIPE_FAST(app, 200, ry, 90, ry);
                advance_ms(st, app, 60);
                del = ra_ui_bookmark_delete(ui, 0);
                if(del) {
                    int dx, dy;
                    bf_center(del, &dx, &dy);
                    bf_tap(app, dx, dy);
                }
                advance_ms(st, app, 60);
            }
            st_check(st, ra_ui_bookmark_count(ui) == 0 && ra_ui_button(ui, RA_UI_BTN_BOOKMARK_ROW0) == NULL &&
                             bf_bm_lines(bm) == 0 && bf_file_has(exp, "No bookmarks."),
                     "%s: the last removal empties the list, the .bm and bookmarks.txt", tn);
        }
        /* Back to the reader within 4 s: the removal notice and its Undo. */
        ra_ui_set_drawer_open(ui, 0);
        advance_ms(st, app, 400);
        snprintf(tag, sizeof(tag), "after_contents_%s", tn);
        bf_watch(st, app, 90, tag);
        if(ra_ui_toast_undo(ui)) {
            int ux, uy;
            bf_center(ra_ui_toast_undo(ui), &ux, &uy);
            bf_tap(app, ux, uy);
            st_check(st, ra_ui_bookmark_count(ui) == 1 && bf_bm_lines(bm) == 1,
                     "%s: Undo after a Contents Delete restores it (%d)", tn, ra_ui_bookmark_count(ui));
        }
        else st_check(st, 0, "%s: the Contents removal's Undo is on the reader after the panel closes", tn);
        bf_watch(st, app, RA_UI_NOTICE_MS + 300, tag);

        /* 6. Landscape: the pill on the 432 x 240 page, removal + Undo. */
        app_set_tilt(app, 270);
        advance_ms(st, app, 700);
        if(st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE, "%s: landscape", tn)) {
            int pb = land_panel_bad(app);
            st_check(st, pb == 0, "%s landscape: the panel is the canvas turned for Home on the left (%d pixels differ)", tn, pb);
            snprintf(tag, sizeof(tag), "land_rest_%s", tn);
            bf_watch(st, app, 90, tag);
            int lx = 200, ly = 100;
            int k = ra_ui_bookmarks(ui)[0].sentence;
            if(!st_sentence_xy(ui, k, &lx, &ly)) st_sentence_xy(ui, ra_ui_highlighted_sentence(ui) >= 0 ? ra_ui_highlighted_sentence(ui) : 0, &lx, &ly);
            int n0 = ra_ui_bookmark_count(ui);
            snprintf(tag, sizeof(tag), "land_hold_%s", tn);
            bf_hold(st, app, lx, ly, 900, tag);
            st_check(st, ra_ui_bookmark_count(ui) != n0, "%s landscape: a hold toggles the bookmark (%d -> %d)", tn, n0,
                     ra_ui_bookmark_count(ui));
            if(ra_ui_bookmark_count(ui) > n0) {
                advance_ms(st, app, RA_UI_NOTICE_MS + 100);
                bf_hold(st, app, lx, ly, 900, tag);
            }
            snprintf(tag, sizeof(tag), "land_toast_%s", tn);
            bf_watch(st, app, 90, tag);
            st_check(st, ra_ui_toast_undo(ui) != NULL, "%s landscape: removal notice with Undo", tn);
            if(ra_ui_toast(ui)) bf_body_ok(st, app, ra_ui_toast(ui), lv_obj_get_child(ra_ui_toast(ui), 0), tag, 1);
            snprintf(tag, sizeof(tag), "bmfix_toast_removed_undo_land_%s", tn);
            bf_fb_shot(st, app, tag);
            snprintf(tag, sizeof(tag), "land_toast_hide_%s", tn);
            bf_watch(st, app, RA_UI_UNDO_MS + 300, tag);
            pb = land_panel_bad(app);
            st_check(st, pb == 0, "%s landscape: the panel still matches after the hold and the toast (%d differ)", tn, pb);
            app_set_tilt(app, 0);
            advance_ms(st, app, 1600);
            /* a heap too short for the canvas: the turn is refused, the
             * reader stays portrait and usable, and turns once it fits */
            uint32_t r0 = app_rotations(app);
            app_set_heap_largest(app, RA_ROTATE_CANVAS);
            app_set_tilt(app, 270);
            advance_ms(st, app, 1600);
            st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT && app_rotations(app) == r0,
                     "%s: no canvas memory refuses the turn and stays portrait", tn);
            app_set_heap_largest(app, 0);
            advance_ms(st, app, 2100);           /* a refused turn asks again in 2 s */
            st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE && land_panel_bad(app) == 0,
                     "%s: and turns once the canvas fits", tn);
            app_set_tilt(app, 0);
            advance_ms(st, app, 1600);
            /* the device report: Settings > Orientation > Landscape with the
             * device upright, by a real tap, turns the panel */
            ra_ui_set_settings_open(ui, 1);
            advance_ms(st, app, 400);
            ra_setpanel_scroll_to(ra_ui_settings_panel(ui), 10000);
            lv_obj_update_layout(lv_screen_active());
            lv_obj_t *land = ra_ui_button(ui, RA_UI_BTN_SET_ORIENT_LANDSCAPE);
            if(st_check(st, land != NULL, "%s: the Landscape choice", tn)) {
                lv_area_t la;
                lv_obj_get_coords(land, &la);
                bf_tap(app, (la.x1 + la.x2) / 2, (la.y1 + la.y2) / 2);
                ra_ui_set_settings_open(ui, 0);
                advance_ms(st, app, 600);
                pb = land_panel_bad(app);
                st_check(st, ra_ui_settings(ui)->orientation == RA_ORIENT_LANDSCAPE && app_layout(app) == RA_LAYOUT_LANDSCAPE && pb == 0,
                         "%s: the Landscape lock turns the panel while upright (orientation %d, %d differ)", tn,
                         ra_ui_settings(ui)->orientation, pb);
                ra_ui_choose_setting(ui, RA_UI_SET_ORIENT, RA_ORIENT_AUTO);
                advance_ms(st, app, 1600);
                st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "%s: Auto upright is portrait again", tn);
            }
        }
        ptr_detach();
        app_destroy(app);
    }
    st_step_end(st, id, fb, NULL, "toast pixels + bookmark remove");
}

/* Step 43: the permutation sweep (mock/st_perm.c). Every theme x accent x
 * font x orientation, every screen, every live switch, drawn as the nano
 * draws (direct surface), each state against a full clean redraw (stale
 * pixels, seams) and the same screen built fresh (colours left behind). */
static st_t *s_perm_st;
static void perm_log(const char *line) { st_out(s_perm_st, "%s", line); }
static void step_perm(st_t *st)
{
    const char *id = "43";
    int fb = st_step_begin(st, id, "permutation sweep: theme x accent x font x orientation x screen x live switch, "
                                   "direct surface vs clean redraw and fresh build");
    if(st->o->figures_package_dir == NULL || access(st->o->figures_package_dir, F_OK) != 0) {
        st_check(st, 0, "figures fixture missing for the permutation sweep");
        st_step_end(st, id, fb, NULL, "no figures fixture");
        return;
    }
    const char *full = getenv("RA_PERM_FULL");
    perm_opts_t po = { st->o->figures_package_dir, st->sandbox, st->o->evidence_dir, full != NULL && full[0] == '1', perm_log };
    perm_result_t pr;
    s_perm_st = st;
    uint64_t t0 = mono_us();
    perm_sweep(&po, &pr);
    st_check(st, pr.setup_fail == 0, "sweep: every screen reached in every combination (%d misses)", pr.setup_fail);
    st_check(st, pr.dirty == 0, "sweep: no stale pixel against a full redraw (%d of %d states differ, worst %ld px)", pr.dirty,
             pr.cases, pr.worst_px);
    st_check(st, pr.stale_style == 0, "sweep: a live switch draws what a fresh build draws (%d states differ)", pr.stale_style);
    st_step_end(st, id, fb, NULL, "%d states, %d stale, %d wrong after a switch, %.1f s", pr.cases, pr.dirty, pr.stale_style,
                (double)(mono_us() - t0) / 1e6);
}

/* Step 44: the press sweep (mock/st_perm.c perm_press_sweep): every
 * pressable control, Light / Dark x accent x orientation, on the device
 * frame loop. A drag from a control never draws its pressed look (the
 * delayed press), a still press draws it in its own shape, a quick tap
 * draws it at the release. */
static void step_press(st_t *st)
{
    const char *id = "44";
    int fb = st_step_begin(st, id, "press sweep: drag never shows the pressed look, still press shows it in its "
                                   "shape (theme x accent x orientation x screen x control)");
    if(st->o->figures_package_dir == NULL || access(st->o->figures_package_dir, F_OK) != 0) {
        st_check(st, 0, "figures fixture missing for the press sweep");
        st_step_end(st, id, fb, NULL, "no figures fixture");
        return;
    }
    perm_opts_t po = { st->o->figures_package_dir, st->sandbox, st->o->evidence_dir, 0, perm_log };
    perm_press_result_t pr;
    s_perm_st = st;
    uint64_t t0 = mono_us();
    perm_press_sweep(&po, &pr);
    st_check(st, pr.setup_fail == 0, "press sweep: every screen reached (%d misses)", pr.setup_fail);
    st_check(st, pr.presses > 100 && pr.shapes > 50, "press sweep: controls pressed %d, shapes checked %d", pr.presses,
             pr.shapes);
    st_check(st, pr.flashes == 0, "press sweep: a drag from a control never shows its pressed look (%d of %d)", pr.flashes,
             pr.presses);
    st_check(st, pr.noshow == 0, "press sweep: a still press shows the look after %d ms (%d without)", RA_W_PRESS_DELAY_MS,
             pr.noshow);
    st_check(st, pr.stale == 0, "press sweep: the pressed frame equals a clean redraw (%d differ)", pr.stale);
    st_check(st, pr.outside == 0, "press sweep: nothing changes outside the control's reach (%d)", pr.outside);
    st_check(st, pr.wedge == 0, "press sweep: nothing drawn outside the pressed rounded shape (%d of %d)", pr.wedge,
             pr.shapes);
    st_check(st, pr.taps > 0 && pr.tapfail == 0, "press sweep: a quick tap shows the look at the release (%d of %d fail)",
             pr.tapfail, pr.taps);
    st_step_end(st, id, fb, NULL, "%d presses, %d shapes, %d taps: %d flashes, %d no look, %d stale, %d outside, %d wedge, "
                "%.1f s", pr.presses, pr.shapes, pr.taps, pr.flashes, pr.noshow, pr.stale, pr.outside, pr.wedge,
                (double)(mono_us() - t0) / 1e6);
}

/* ==========================================================================
 *  Scroll frames on the device framebuffer (scrollfix)                       *
 *  The nano renders DIRECT into one framebuffer and a scroll frame copies
 *  the moving rows by dy (ra_present), then draws only what changed. Every
 *  frame of a drag, a fling and its rest in the reader, Settings, Contents
 *  and the Library must equal a fresh render of the screen pixel for pixel
 *  (tolerance 0): an overlay copied with the rows, a band not redrawn or a
 *  fade drawn from stale rows all show here. Light + dark, the reader in
 *  portrait + landscape. Real pointer, 8 ms reads as on the device.          *
 * ========================================================================== */
#include "ra_present.h"

typedef struct {
    const char *tag;
    int frames, bad, worst;
    lv_area_t box;
    int shots;
    int32_t (*pos)(const void *ctx);
    const void *ctx;
    int32_t lo, hi;      /* the positions seen */
    int change_hour;     /* cross a theme boundary during a drag */
    int check_library, revealed, stale_library;
} sp_run_t;

/* A fresh draw of the transition overlay alone would trust its saved
 * destination. Draw the hidden Library independently as RGB565 and check
 * every exposed pixel through parallax, dimming and the moving shadow. */
static int sp_library_diff(app_t *app, int d)
{
    lv_obj_t *row = app_library_row(app, 0);
    if(!row) return -1;
    lv_obj_t *list = lv_obj_get_parent(row), *root = lv_obj_get_parent(list);
    if(!th_bg_is(root, ra_theme()->paper) || !th_bg_is(list, ra_theme()->paper)) return -1;
    lv_draw_buf_t *image = lv_snapshot_take(root, LV_COLOR_FORMAT_RGB565);
    if(!image) return -1;
    lv_draw_buf_t *shown = lv_display_get_buf_active(lv_display_get_default());
    int plen, bad = 0;
    const uint8_t *shadow = ra_depth_profile(RA_DEPTH_LEFT, ra_depth_set(), &plen);
    int lag = (RA_UI_W - d) / RA_TR_PARALLAX_DIV;
    int dim = RA_TR_DIM_MAX_OPA * (RA_UI_W - d) / RA_UI_W;
    if(image->header.w != RA_UI_W || image->header.h != RA_UI_H || d > RA_UI_W) bad = -1;
    else for(int x = 0; x < d; x++) {
        int k = 256 - dim * 256 / 255;
        int edge = d - 1 - x;
        if(edge < plen && edge < RA_TR_SHADOW_PX) k = k * (255 - shadow[edge]) / 255;
        for(int y = 0; y < RA_UI_H; y++) {
            uint16_t c = ((const uint16_t *)(image->data + y * image->header.stride))[x + lag];
            int red = c >> 11, green = (c >> 5) & 63, blue = c & 31;
            uint32_t want = ((8 * red + red / 4) * k / 256) << 16 |
                            ((4 * green + green / 16) * k / 256) << 8 |
                            ((8 * blue + blue / 4) * k / 256);
            uint32_t got = ((const uint32_t *)(shown->data + y * shown->header.stride))[x];
            if((got & 0xffffffu) != want) bad++;
        }
    }
    lv_draw_buf_destroy(image);
    return bad;
}

static void sp_frame(st_t *st, app_t *app, sp_run_t *r)
{
    lv_timer_handler();
    app_frame_done(app);
    r->frames++;
    if(r->pos) {
        int32_t y = r->pos(r->ctx);
        if(r->frames == 1 || y < r->lo) r->lo = y;
        if(r->frames == 1 || y > r->hi) r->hi = y;
    }
    lv_area_t b = {0};
    int n = app_fb_diff(app, &b);
    if(r->check_library && ra_trans_kind() == RA_TR_LIBRARY && ra_trans_offset() > 0) {
        r->revealed++;
        int bad = sp_library_diff(app, ra_trans_offset());
        if(bad) {
            if(!r->stale_library)
                st_out(st, "    %s: Library slide mismatch at frame %d, %d pixels", r->tag, r->frames, bad);
            r->stale_library++;
        }
    }
    if(n == 0) return;
    r->bad++;
    if(n > r->worst) { r->worst = n; r->box = b; }
    if(r->shots < 1 && st->o->evidence_dir) {
        char path[1400];
        snprintf(path, sizeof(path), "%s/zz_scroll_fb_%s.bmp", st->o->evidence_dir, r->tag);
        app_fb_shot(app, path);
        snprintf(path, sizeof(path), "%s/zz_scroll_fresh_%s.bmp", st->o->evidence_dir, r->tag);
        app_screenshot(app, path);
        r->shots++;
        st_out(st, "    first stale frame %d of %s: %d px in %d,%d..%d,%d", r->frames, r->tag, n, (int)b.x1, (int)b.y1,
               (int)b.x2, (int)b.y2);
    }
}

/* Press, move in n reads ms apart, hold still hold_ms, lift, then frames
 * every 16 ms for settle_ms (a fling, a bounce, a snap). */
static void sp_drag(st_t *st, app_t *app, sp_run_t *r, int x0, int y0, int x1, int y1, int n, int ms, int hold_ms,
                    int settle_ms)
{
    ptr_step(app, x0, y0, 1, 0);
    sp_frame(st, app, r);
    for(int i = 1; i <= n; i++) {
        ptr_step(app, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, 1, ms);
        if(r->change_hour && (ra_trans_dragging() || (r->pos && r->hi - r->lo > 12))) {
            int before = ra_theme_get();
            app_set_clock_hour(app, r->change_hour);
            st_check(st, ra_theme_get() == before, "%s: Auto waits for the gesture", r->tag);
            r->change_hour = 0;
        }
        sp_frame(st, app, r);
    }
    for(int t = 0; t < hold_ms; t += 16) {
        ptr_step(app, x1, y1, 1, 16);
        sp_frame(st, app, r);
    }
    ptr_step(app, x1, y1, 0, ms);
    sp_frame(st, app, r);
    for(int t = 0; t < settle_ms; t += 16) {
        ptr_step(app, x1, y1, 0, 16);
        sp_frame(st, app, r);
    }
}

/* One screen: a slow drag that holds before the lift, a fling, and a drag
 * back past the start (rubber band), every frame checked. */
static int32_t sp_pos_reader(const void *c) { return ra_ui_scroll_y((const ra_ui_t *)c); }
static int32_t sp_pos_settings(const void *c) { return ra_setpanel_scroll_y((const ra_setpanel_t *)c); }
static int32_t sp_pos_list(const void *c) { return lv_obj_get_scroll_y((lv_obj_t *)c); }

static void sp_screen(st_t *st, app_t *app, const char *what, const char *tn, int x, int ytop, int ybot,
                      int32_t (*pos)(const void *), const void *ctx)
{
    char tag[96];
    snprintf(tag, sizeof(tag), "%s_%s", what, tn);
    sp_run_t r;
    memset(&r, 0, sizeof(r));
    r.tag = tag;
    r.pos = pos;
    r.ctx = ctx;
    int theme = ra_theme_get();
    app_set_clock_hour(app, theme == RA_THEME_DARK ? 22 : 12);
    app_choose_setting(app, RA_UI_SET_THEME, RA_THEME_AUTO);
    sp_frame(st, app, &r);
    r.change_hour = theme == RA_THEME_DARK ? 12 : 22;
    ra_present_stats_t s0 = *ra_present_stats();
    int mid = (ytop + ybot) / 2;
    sp_drag(st, app, &r, x, ybot, x, mid, 16, 8, 200, 400);              /* slow drag, held: no fling */
    st_check(st, !r.change_hour && ra_theme_get() != theme, "%s: Auto applied after release", tag);
    app_choose_setting(app, RA_UI_SET_THEME, theme);
    app_set_clock_hour(app, -1);
    sp_frame(st, app, &r);
    sp_drag(st, app, &r, x, ybot, x, ytop, 6, 8, 0, 1600);               /* fling toward the end */
    sp_drag(st, app, &r, x, ytop, x, ybot, 12, 8, 0, 1600);              /* back, a fling to the start */
    sp_drag(st, app, &r, x, ytop + 20, x, ybot, 20, 8, 100, 900);        /* past the start: rubber band */
    const ra_present_stats_t *s1 = ra_present_stats();
    unsigned copies = (unsigned)(s1->moves - s0.moves + s1->scrolled - s0.scrolled);
    unsigned refused = (unsigned)(s1->refused - s0.refused);
    st_check(st, r.bad == 0, "%s: every scroll frame == a fresh render (%d of %d frames differ, worst %d px in %d,%d..%d,%d)",
             tag, r.bad, r.frames, r.worst, (int)r.box.x1, (int)r.box.y1, (int)r.box.x2, (int)r.box.y2);
    st_check(st, copies > 0 && refused == 0, "%s: scroll frames copy rows (%u copies, %u refused)", tag, copies, refused);
    /* 100 px, or the whole extent of a shorter column (the landscape page is
     * wider, so a short chapter has less to scroll). */
    int need = 100;
    if(pos == sp_pos_reader && ra_ui_scroll_max((const ra_ui_t *)ctx) + 20 < need) need = ra_ui_scroll_max((const ra_ui_t *)ctx) + 20;
    st_check(st, r.hi - r.lo >= need, "%s: the gestures scroll it (positions %d..%d, want %d)", tag, (int)r.lo, (int)r.hi, need);
    st_out(st, "    %s: %d frames, %u copies, %u refused, positions %d..%d", tag, r.frames, copies, refused, (int)r.lo, (int)r.hi);
}

static void sp_wait(st_t *st, app_t *app, sp_run_t *r, int ms)
{
    for(int t = 0; t < ms; t += 8) {
        lv_tick_inc(8);
        app_tick(app, 8);
        sp_frame(st, app, r);
    }
}

static void sp_check(st_t *st, const sp_run_t *r)
{
    st_check(st, r->frames && !r->bad, "%s: %d of %d frames differ, worst %d pixels at %d,%d..%d,%d",
             r->tag, r->bad, r->frames, r->worst, (int)r->box.x1, (int)r->box.y1, (int)r->box.x2, (int)r->box.y2);
    st_out(st, "    %s: %d frames, %d different", r->tag, r->frames, r->bad);
}

static void sp_tap(st_t *st, app_t *app, sp_run_t *r, lv_obj_t *obj)
{
    lv_area_t a;
    lv_obj_update_layout(obj);
    lv_obj_get_coords(obj, &a);
    int x = (a.x1 + a.x2) / 2, y = (a.y1 + a.y2) / 2;
    sp_drag(st, app, r, x, y, x, y, 3, 16, 0, 160);
}

static void sp_segments(st_t *st, app_t *app, ra_setpanel_t *panel, int theme)
{
    sp_run_t r = { .tag = "palette_taps" };
    ra_setpanel_scroll_to(panel, 0);
    sp_wait(st, app, &r, 32);
    app_set_clock_hour(app, 12);
    for(int accent = 0; accent < RA_ACCENT_COUNT; accent++) {
        sp_tap(st, app, &r, ra_setpanel_segment(panel, RA_SETPANEL_SEG_ACCENT0 + accent));
        st_check(st, ra_theme_accent() == accent, "Settings tap selected accent %d", accent);
        sp_tap(st, app, &r, ra_setpanel_segment(panel, 0));
        st_check(st, ra_theme_get() == RA_THEME_LIGHT, "Settings tap selected Light");
        sp_tap(st, app, &r, ra_setpanel_segment(panel, 1));
        st_check(st, ra_theme_get() == RA_THEME_DARK, "Settings tap selected Dark");
        sp_tap(st, app, &r, ra_setpanel_segment(panel, RA_SETPANEL_SEG_AUTO));
        st_check(st, ra_theme_get() == RA_THEME_LIGHT, "Settings tap selected Auto by day");
        app_set_clock_hour(app, 22);
        sp_wait(st, app, &r, 64);
        st_check(st, ra_theme_get() == RA_THEME_DARK, "Auto crossed night in the live panel");
        app_set_clock_hour(app, 12);
        sp_wait(st, app, &r, 64);
    }
    app_choose_setting(app, RA_UI_SET_THEME, theme);
    app_choose_setting(app, RA_UI_SET_ACCENT, RA_ACCENT_BLUE);
    app_set_clock_hour(app, -1);
    sp_wait(st, app, &r, 48);
    sp_check(st, &r);
}

/* Switch every accent and resolve both sides of Auto in the same live
 * trees. A fresh snapshot is rendered into different memory every tick. */
static void sp_palette(st_t *st, app_t *app, const char *tag, int restore)
{
    sp_run_t r = { .tag = tag };
    int ok = 1;
    int modes[] = {RA_THEME_LIGHT, RA_THEME_DARK, RA_THEME_AUTO, RA_THEME_AUTO};
    for(int accent = 0; accent < RA_ACCENT_COUNT; accent++) {
        app_choose_setting(app, RA_UI_SET_ACCENT, accent);
        sp_wait(st, app, &r, 32);
        for(unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
            int h = i == 3 ? 22 : 12;
            app_set_clock_hour(app, h);
            app_choose_setting(app, RA_UI_SET_THEME, modes[i]);
            sp_wait(st, app, &r, 32);
            if(ra_theme_get() != ra_theme_resolve(modes[i], h) || ra_theme_accent() != accent) ok = 0;
        }
    }
    app_set_clock_hour(app, -1);
    app_choose_setting(app, RA_UI_SET_THEME, restore);
    sp_wait(st, app, &r, 32);
    app_choose_setting(app, RA_UI_SET_ACCENT, RA_ACCENT_BLUE);
    sp_wait(st, app, &r, 32);
    st_check(st, ok, "%s: all themes and accents actually applied", tag);
    sp_check(st, &r);
}

static void sp_play(st_t *st, app_t *app, const char *name)
{
    ra_ui_t *ui = app_ui_mut(app);
    if(!st_check(st, ui && app_backend(app), "%s: playback available", name)) return;
    sp_run_t r = { .tag = name, .pos = sp_pos_reader, .ctx = ui };
    mock_backend_reanchor(app_backend(app), 0);
    if(!mock_backend_playing(app_backend(app))) ra_ui_on_play_pause(ui);
    ra_ui_follow(ui);
    sp_wait(st, app, &r, 400);
    ra_ui_word_stats_t w0, w1;
    ra_present_stats_t before_drag = *ra_present_stats();
    ra_ui_word_stats(ui, &w0);
    int x = app_layout(app) == RA_LAYOUT_LANDSCAPE ? 210 : 120;
    int y = app_layout(app) == RA_LAYOUT_LANDSCAPE ? 145 : 250;
    /* A slow, held drag through several word boundaries, then a reversal.
     * Keep the spoken line in view so an implementation that hides the
     * highlight during the drag cannot pass. */
    ptr_step(app, x, y, 1, 8);
    sp_frame(st, app, &r);
    int changes = 0, before = ra_ui_word_index(ui), followed = 0;
    for(int i = 1; i <= 240; i++) {
        int dy = (i < 120 ? i : 240 - i) / 3;
        ptr_step(app, x, y - dy, 1, 8);
        sp_frame(st, app, &r);
        if(ra_ui_scroll_dragging(ui)) {
            if(app_state(app)->follow) followed++;
            int w = ra_ui_word_index(ui);
            if(w >= 0 && w != before) changes++;
            before = w;
        }
    }
    ptr_step(app, x, y, 0, 8);
    sp_frame(st, app, &r);
    ra_ui_word_stats(ui, &w1);
    st_check(st, ra_present_stats()->moves > before_drag.moves && ra_present_stats()->refused == before_drag.refused,
             "%s: no playing drag fell back to a full repaint", name);
    st_check(st, changes && !followed && w1.moves > w0.moves, "%s: %d word updates while dragging, %d follow ticks",
             name, changes, followed);
    sp_wait(st, app, &r, 800);
    ra_ui_follow(ui);
    ra_ui_scroll_stats_t a, b;
    ra_ui_scroll_stats(ui, &a);
    ra_present_stats_t before_follow = *ra_present_stats();
    const ra_chapter_t *ch = ch_of(app);
    int end = (int)ch->end_ms;
    for(int t = 0; t < 40000 && app_state(app)->media_ms < end - 500; t += 16) {
        sp_wait(st, app, &r, 16);
        ra_ui_scroll_stats(ui, &b);
        if(b.glides > a.glides && !ra_ui_scroll_moving(ui)) break;
    }
    ra_ui_scroll_stats(ui, &b);
    st_check(st, ra_present_stats()->moves > before_follow.moves && ra_present_stats()->refused == before_follow.refused,
             "%s: no automatic glide fell back to a full repaint", name);
    st_check(st, b.glides > a.glides && r.hi > r.lo, "%s: auto-follow played a complete glide", name);
    if(mock_backend_playing(app_backend(app))) ra_ui_on_play_pause(ui);
    sp_wait(st, app, &r, 320);
    sp_check(st, &r);
}

/* The direct-surface presenter and a new full draw of the transition
 * overlay must agree through release, spring-back, teardown and relaunch. */
static void sp_returns(st_t *st, app_t *app, const char *tag)
{
    sp_run_t r = { .tag = tag, .check_library = 1 };
    int original = ra_theme_get();
    /* The hidden Library still has the previous palette when the swipe
     * starts. Exercise both a cancelled and committed destination. */
    app_choose_setting(app, RA_UI_SET_THEME, original == RA_THEME_DARK ? RA_THEME_LIGHT : RA_THEME_DARK);
    app_choose_setting(app, RA_UI_SET_ACCENT, RA_ACCENT_COUNT - 1);
    sp_wait(st, app, &r, 64);
    sp_drag(st, app, &r, 2, 198, 43, 198, 35, 8, 100, 400);
    st_check(st, r.revealed && !app_library_in_library(app), "%s: short swipe sprang back", tag);
    int previous = r.revealed;
    sp_drag(st, app, &r, 2, 218, 228, 218, 36, 8, 0, 640);
    r.check_library = 0;
    if(!st_check(st, r.revealed > previous && app_library_in_library(app), "%s: edge swipe returned to Library", tag)) return;
    previous = r.revealed;
    st_check(st, app_open_library_book(app, 0) == 0, "%s: reopened", tag);
    sp_wait(st, app, &r, 440);
    ra_ui_t *ui = app_ui_mut(app);
    if(!ui) return;
    app_set_clock_hour(app, original == RA_THEME_DARK ? 12 : 22);
    app_choose_setting(app, RA_UI_SET_THEME, RA_THEME_AUTO);
    r.change_hour = original == RA_THEME_DARK ? 22 : 12;
    if(!mock_backend_playing(app_backend(app))) ra_ui_on_play_pause(ui);
    sp_wait(st, app, &r, 320);
    st_check(st, ra_theme_get() != original, "%s: Auto starts on the other side of the boundary", tag);
    r.check_library = 1;
    sp_drag(st, app, &r, 2, 200, 225, 200, 30, 8, 0, 640);
    r.check_library = 0;
    st_check(st, r.revealed > previous && !r.stale_library, "%s: %d stale destination frames in %d reveals",
             tag, r.stale_library, r.revealed);
    st_out(st, "    %s: %d Library reveals, %d different from live destination", tag, r.revealed, r.stale_library);
    if(!st_check(st, app_library_in_library(app) && mock_backend_playing(app_backend(app)),
                 "%s: narration survived the edge swipe", tag)) return;
    st_check(st, !r.change_hour && ra_theme_get() == original, "%s: Auto reached the live Library", tag);
    app_choose_setting(app, RA_UI_SET_THEME, original);
    app_set_clock_hour(app, -1);
    app_choose_setting(app, RA_UI_SET_ACCENT, RA_ACCENT_BLUE);
    sp_wait(st, app, &r, 80);
    if(!st_check(st, app_open_library_book(app, 0) == 0 && app_ui_mut(app) == ui,
                 "%s: reopened the live reader", tag)) return;
    sp_wait(st, app, &r, 240);
    ra_ui_on_play_pause(ui);
    sp_wait(st, app, &r, 80);
    app_set_tilt(app, 270);
    sp_wait(st, app, &r, 700);
    st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE, "%s: close from landscape", tag);
    ra_ui_command(ui, RA_UI_BTN_LIBRARY);
    sp_wait(st, app, &r, 640);
    st_check(st, app_library_in_library(app) && app_layout(app) == RA_LAYOUT_LANDSCAPE,
             "%s: landscape reader returned to the Library, in landscape (F13)", tag);
    app_set_tilt(app, 0);
    sp_wait(st, app, &r, 700);
    st_check(st, app_open_library_book(app, 0) == 0, "%s: reopened after rotation", tag);
    sp_wait(st, app, &r, 440);
    st_check(st, app_show_library(app) == 0 && app_library_in_library(app), "%s: close returned to Library", tag);
    sp_wait(st, app, &r, 440);
    if(st_check(st, app_home_loaded(app), "%s: Home snapshot loaded", tag)) {
        sp_drag(st, app, &r, 2, 177, 216, 177, 32, 8, 0, 500);
        st_check(st, app_home_requests(app) == 1, "%s: Home was requested", tag);
    }
    sp_check(st, &r);
}

/* Optional parity run with an unmodified package. A copy of book.pos in
 * the test sandbox selects the saved chapter. All writes stay in the
 * sandbox, including the chapter position during the four playback runs. */
static void step_scroll_book(st_t *st, const app_opts_t *base)
{
    const char *id = "scrollbook";
    int fb = st_step_begin(st, id, "book playback in DIRECT mode, both themes and orientations");
    char source[1400];
    snprintf(source, sizeof(source), "%s/book.pos", st->sandbox);
    for(int land = 0; land < 2; land++) for(int dark = 0; dark < 2; dark++) {
        app_opts_t ao = *base;
        ao.direct = ao.headless = 1;
        ao.theme = dark ? APP_THEME_DARK : APP_THEME_LIGHT;
        ao.state_dir = st->sandbox;
        ao.state_path = st->path_a;
        FILE *f = fopen(source, "rb");
        if(f) {
            char pos[1024];
            size_t n = fread(pos, 1, sizeof pos, f);
            fclose(f);
            f = fopen(ao.state_path, "wb");
            if(!st_check(st, f != NULL, "can stage the position")) break;
            int ok = n > 0 && n < sizeof pos && fwrite(pos, 1, n, f) == n;
            fclose(f);
            if(!st_check(st, ok, "copied the saved position")) break;
            ao.fresh = 0;
        }
        char err[512] = "", tag[64];
        snprintf(tag, sizeof(tag), "book_%s_%s", land ? "land" : "portrait", dark ? "dark" : "light");
        app_t *app = app_create(&ao, err, sizeof err);
        if(!st_check(st, app != NULL, "%s: open book: %s", tag, err)) continue;
        st_check(st, ao.fresh || app_restored_from_state(app), "%s: restored requested chapter", tag);
        ptr_attach();
        sp_run_t r = { .tag = tag };
        if(land) app_set_tilt(app, 270);
        sp_wait(st, app, &r, 960);
        st_check(st, app_layout(app) == (land ? RA_LAYOUT_LANDSCAPE : RA_LAYOUT_PORTRAIT) &&
                 ra_theme_get() == (dark ? RA_THEME_DARK : RA_THEME_LIGHT), "%s: appearance and layout", tag);
        ra_ui_t *ui = app_ui_mut(app);
        if(ui && app_backend(app)) {
            if(!mock_backend_playing(app_backend(app))) ra_ui_on_play_pause(ui);
            ra_ui_follow(ui);
            ra_ui_word_stats_t begin, end;
            ra_ui_word_stats(ui, &begin);
            for(int i = 0; i < 1440; i++) sp_wait(st, app, &r, 16);
            int x = land ? 216 : 120, lo = land ? 50 : 100, hi = land ? 190 : 315;
            sp_drag(st, app, &r, x, hi, x, lo, 55, 16, 0, 1300);
            sp_drag(st, app, &r, x, lo, x, hi, 55, 16, 0, 1300);
            ra_ui_word_stats(ui, &end);
            st_check(st, end.moves > begin.moves, "%s: timed words changed (%u)", tag, (unsigned)(end.moves - begin.moves));
            if(mock_backend_playing(app_backend(app))) ra_ui_on_play_pause(ui);
            sp_wait(st, app, &r, 320);
            sp_drag(st, app, &r, x, hi, x, lo, 15, 16, 0, 2100);
            if(!land) {
                /* Sweep the real captions in both directions. A short
                 * gesture at the current chapter might never reach them. */
                ra_ui_set_drawer_open(ui, 1);
                sp_wait(st, app, &r, 160);
                int count = ra_ui_figure_row_count(ui);
                lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0);
                if(count && st_check(st, row != NULL, "%s: first figure bound", tag)) {
                    lv_obj_t *list = lv_obj_get_parent(row);
                    int top = lv_obj_get_y(row), pitch = RA_UI_BOOKMARK_ROW_H;
                    lv_obj_scroll_to_y(list, top - pitch, LV_ANIM_OFF);
                    sp_wait(st, app, &r, 32);
                    ra_present_stats_t before = *ra_present_stats();
                    int shown = 0;
                    for(int j = 0; j < 2 * count; j++) {
                        int i = j < count ? j : 2 * count - 1 - j;
                        lv_obj_scroll_to_y(list, top + (i - 1) * pitch, LV_ANIM_OFF);
                        sp_wait(st, app, &r, 16);
                        row = ra_ui_button(ui, RA_UI_BTN_FIGURE_ROW0 + i);
                        if(row && lv_obj_is_visible(row) && lv_obj_get_y(row) == top + i * pitch) shown++;
                    }
                    st_check(st, shown == 2 * count && ra_present_stats()->refused == before.refused,
                             "%s: %d of %d figure visits visible without fallback", tag, shown, 2 * count);
                }
                st_out(st, "    %s: %d book figures", tag, count);
            }
        }
        else st_check(st, 0, "%s: reader and clock", tag);
        sp_check(st, &r);
        ptr_detach();
        app_destroy(app);
    }
    st_step_end(st, id, fb, NULL, "package frames and device panel match a fresh render");
}

static void step_scroll_px(st_t *st, const app_opts_t *base)
{
    const char *id = "scrollpx";
    int fb = st_step_begin(st, id, "scroll frames on the device framebuffer (DIRECT, every frame == fresh render exactly): reader portrait + landscape, Settings, Contents, Library; light + dark; real pointer");
    char libdir[1400], statedir[1400], cmd[4000];
    snprintf(libdir, sizeof(libdir), "%s/scrollpx-lib", st->sandbox);
    snprintf(statedir, sizeof(statedir), "%s/scrollpx-state", st->sandbox);
    for(int dark = 0; dark < 2; dark++) {
        const char *tn = dark ? "dark" : "light";
        st_rm_rf_sandbox(libdir);
        st_rm_rf_sandbox(statedir);
        mkdir(libdir, 0755);
        mkdir(statedir, 0755);
        /* Twelve books (the Library scrolls), the first with 24 chapters
         * (Contents scrolls). */
        snprintf(cmd, sizeof(cmd),
                 "python3 -I -c \"import json,shutil,sys\n"
                 "src,lib=sys.argv[1],sys.argv[2]\n"
                 "for i in range(12):\n"
                 "  d='%%s/book%%02d'%%(lib,i); shutil.copytree(src,d)\n"
                 "  m=json.load(open(d+'/manifest.json'))\n"
                 "  m['book']['id']='scroll-book-%%02d'%%i; m['book']['title']='Scroll Book %%d'%%(i+1)\n"
                 "  if i==0:\n"
                 "    b=m['chapters'][-1]; t=b['end_ms']+10; n=len(m['chapters'])\n"
                 "    st=(m['audio']['files'][0]['duration_ms']-b['end_ms']-20)//(24-n)\n"
                 "    for k in range(n+1,25):\n"
                 "      m['chapters'].append(dict(b,id='ch%%02d'%%k,order=k,title='Chapter %%d'%%k,start_ms=t,end_ms=t+st-1,narrated_sentences=0)); t+=st\n"
                 "  json.dump(m,open(d+'/manifest.json','w'))\n"
                 "\" '%s' '%s'",
                 base->package_dir, libdir);
        if(!st_check(st, system(cmd) == 0, "stage the scroll library (%s)", tn)) continue;
        app_opts_t ao = *base;
        ao.package_dir = NULL;
        ao.library_dir = libdir;
        ao.state_dir = statedir;
        ao.state_path = NULL;
        ao.fresh = 1;
        ao.start_playing = 0;
        ao.headless = 1;
        ao.direct = 1;
        ao.home_snapshot = st->o->home_snapshot;
        ao.theme = dark ? APP_THEME_DARK : APP_THEME_LIGHT;
        char err[512] = "";
        app_t *app = app_create(&ao, err, sizeof(err));
        if(!st_check(st, app != NULL, "scroll app (%s): %s", tn, err)) continue;
        ptr_attach();
        lv_timer_handler();
        advance_ms(st, app, 200);

        int theme = dark ? RA_THEME_DARK : RA_THEME_LIGHT;
        sp_palette(st, app, "library palette", theme);
        /* Before a book opens on the device the slide pair isn't reserved.
         * Check the same frames with neither cache available. */
        ra_trans_unload();
        sp_run_t cold = { .tag = "library_settings" };
        sp_drag(st, app, &cold, 120, 14, 120, 224, 18, 16, 0, 480);
        ra_setpanel_t *p = app_library_setpanel(app);
        if(st_check(st, p && ra_setpanel_is_open(p), "%s: pull opened Library Settings", tn)) {
            sp_segments(st, app, p, theme);
            sp_screen(st, app, "library_settings", tn, 195, 88, 391, sp_pos_settings, p);
            sp_drag(st, app, &cold, 2, 210, 229, 210, 20, 16, 0, 480);
            st_check(st, !ra_setpanel_is_open(p), "%s: back closed Library Settings", tn);
        }
        sp_check(st, &cold);
        st_check(st, ra_trans_reserve(), "%s: reserved the slide pair for reader checks", tn);
        /* 1. Library */
        lv_obj_t *row0 = app_library_row(app, 0);
        if(st_check(st, row0 != NULL, "%s: Library rows", tn)) {
            lv_area_t la;
            lv_obj_t *list = lv_obj_get_parent(row0);
            lv_obj_get_coords(list, &la);
            sp_screen(st, app, "library", tn, 120, la.y1 + 40, la.y2 - 30, sp_pos_list, list);
            lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
            advance_ms(st, app, 100);
            sp_run_t open = { .tag = "row_after_scroll" };
            sp_tap(st, app, &open, app_library_row(app, 0));
            sp_wait(st, app, &open, 640);
            sp_check(st, &open);
        }
        ra_ui_t *ui = app_ui_mut(app);
        if(!st_check(st, ui != NULL, "%s: the book opened", tn)) { ptr_detach(); app_destroy(app); continue; }

        /* 2. Reader, portrait */
        sp_palette(st, app, "reader palette", theme);
        sp_screen(st, app, "reader", tn, 120, 80, 330, sp_pos_reader, ui);

        sp_play(st, app, dark ? "playing_dark" : "playing_light");
        /* 3. Settings */
        do_cmd(st, ui, RA_UI_BTN_SETTINGS, "Settings");
        advance_ms(st, app, 600);
        if(st_check(st, ra_ui_settings_open(ui), "%s: Settings open", tn)) {
            sp_palette(st, app, "settings palette", theme);
            sp_segments(st, app, ra_ui_settings_panel(ui), theme);
            sp_screen(st, app, "settings", tn, 200, 90, 400, sp_pos_settings, ra_ui_settings_panel(ui));
            sb_tap(app, ra_setpanel_back(ra_ui_settings_panel(ui)));
            advance_ms(st, app, 600);
        }

        /* 4. Contents */
        se_open_contents(st, app);
        lv_obj_t *crow = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + 0);
        if(st_check(st, ra_ui_drawer_open(ui) && crow != NULL, "%s: Contents open", tn)) {
            lv_area_t ca;
            lv_obj_get_coords(lv_obj_get_parent(crow), &ca);
            sp_palette(st, app, "contents palette", theme);
            sp_screen(st, app, "contents", tn, 120, ca.y1 + 40, ca.y2 - 30, sp_pos_list, lv_obj_get_parent(crow));
            sb_tap(app, ra_ui_button(ui, RA_UI_BTN_DRAWER_DONE));
            advance_ms(st, app, 600);
        }

        /* 5. Reader, landscape */
        app_set_tilt(app, 270);
        advance_ms(st, app, 700);
        if(st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE, "%s: landscape", tn)) {
            advance_ms(st, app, 300);
            ra_ui_scroll_to(ui, 0);
            sp_wait(st, app, &(sp_run_t){ .tag = "land_top" }, 400);
            sp_screen(st, app, "reader_land", tn, 60, 30, 180, sp_pos_reader, ui);   /* clear of the pill and the notice */
            sp_palette(st, app, "landscape palette", theme);
            sp_play(st, app, dark ? "playing_land_dark" : "playing_land_light");
            app_set_tilt(app, 0);
            advance_ms(st, app, 700);
        }
        sp_returns(st, app, dark ? "return_dark" : "return_light");
        ptr_detach();
        app_destroy(app);
        ao.fresh = 0;
        app = app_create(&ao, err, sizeof(err));
        if(st_check(st, app != NULL && app_library_in_library(app), "%s: relaunch opened Library", tn)) {
            sp_run_t launch = { .tag = dark ? "relaunch_dark" : "relaunch_light" };
            sp_wait(st, app, &launch, 320);
            sp_check(st, &launch);
        }
        app_destroy(app);
    }
    st_rm_rf_sandbox(libdir);
    st_rm_rf_sandbox(statedir);
    ra_theme_set(RA_THEME_LIGHT);
    st_step_end(st, id, fb, NULL, "scroll frames == fresh render on the device framebuffer");
}


/* ======================================================================== *
 *  landtour: every reader state, menu and mid-slide frame, shot as the     *
 *  user sees the panel (RA_SELFTEST_ONLY=landtour). Two poses: portrait,   *
 *  and the device held at 270 (Home on the left) through ui/ra_rotate.c    *
 *  in device render mode, the panel turned into the user's view whatever   *
 *  layout the app chose. Evidence only: land_<state>_<theme>.bmp and       *
 *  port_<state>_<theme>.bmp.                                               *
 * ======================================================================== */
static int lt_land;
static const char *lt_tn = "light";
static int lt_shots;

static void lt_tick(st_t *st, app_t *app, int ms)
{
    (void)st;
    for(int t = 0; t < ms; t += 5) {
        lv_tick_inc(5);
        app_tick(app, 5);
        lv_timer_handler();
        app_frame_done(app);
    }
}

static int lt_w(void) { return (int)lv_display_get_horizontal_resolution(lv_display_get_default()); }
static int lt_h(void) { return (int)lv_display_get_vertical_resolution(lv_display_get_default()); }

static void lt_snap(st_t *st, app_t *app, const char *state, int mid)
{
    if(st->o->evidence_dir == NULL || app == NULL) return;
    if(!mid) {
        for(int i = 0; i < 80 && ra_trans_active() && !ra_trans_dragging(); i++) lt_tick(st, app, 10);
        lv_refr_now(NULL);
        app_frame_done(app);
    }
    const uint32_t *p = app_panel_raw(app);
    if(p == NULL) { st_check(st, 0, "landtour: no panel for %s", state); return; }
    int W = lt_land ? RA_UI_H : RA_UI_W, H = lt_land ? RA_UI_W : RA_UI_H;
    static uint32_t out[RA_UI_W * RA_UI_H];
    for(int y = 0; y < H; y++)
        for(int x = 0; x < W; x++)
            /* held at 270: what the user sees at (x, y) is panel (y, 431 - x) */
            out[y * W + x] = lt_land ? p[(RA_UI_H - 1 - x) * RA_UI_W + y] : p[y * RA_UI_W + x];
    char path[1400];
    snprintf(path, sizeof(path), "%s/%s_%s_%s.bmp", st->o->evidence_dir, lt_land ? "land" : "port", state, lt_tn);
    FILE *f = fopen(path, "wb");
    if(f == NULL) { st_check(st, 0, "landtour: cannot write %s", path); return; }
    uint32_t bytes = (uint32_t)W * (uint32_t)H * 4u;
    unsigned char hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    uint32_t v[6] = { 54u + bytes, 54u, 40u, (uint32_t)W, (uint32_t)(-(int32_t)H), bytes };
    int at[6] = { 2, 10, 14, 18, 22, 34 };
    for(int k = 0; k < 6; k++) for(int b = 0; b < 4; b++) hdr[at[k] + b] = (unsigned char)(v[k] >> (8 * b));
    hdr[26] = 1; hdr[28] = 32;
    fwrite(hdr, 1, 54, f);
    fwrite(out, 4, (size_t)W * H, f);
    fclose(f);
    lt_shots++;
    st->evidence_count++;
    ra_ui_t *ui = app_ui_mut(app);
    st_out(st, "    landtour %-34s layout=%s trans=%d notice='%s'", path + strlen(st->o->evidence_dir) + 1,
           app_layout(app) == RA_LAYOUT_LANDSCAPE ? "landscape" : "portrait", ra_trans_active(),
           ui && !app_library_in_library(app) ? ra_ui_notice_text(ui) : "-");
}

/* A finger drag in the current layout's logical points; mid frames at 25,
 * 50 and 75 % of the travel while the finger is still down. */
static void lt_drag(st_t *st, app_t *app, int x0, int y0, int x1, int y1, const char *mid, int hold_ms)
{
    ptr_step(app, x0, y0, 1, 0);
    lv_timer_handler();
    app_frame_done(app);
    const int n = 24;
    for(int i = 1; i <= n; i++) {
        ptr_step(app, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, 1, 16);
        lv_timer_handler();
        app_frame_done(app);
        if(mid && (i == 6 || i == 12 || i == 18)) {
            char s[96];
            snprintf(s, sizeof(s), "%s_mid%d", mid, i * 100 / n);
            lt_snap(st, app, s, 1);
        }
    }
    for(int t = 0; t < hold_ms; t += 20) {
        ptr_step(app, x1, y1, 1, 20);
        lv_timer_handler();
        app_frame_done(app);
    }
    ptr_step(app, x1, y1, 0, 10);
    lv_timer_handler();
    app_frame_done(app);
}

/* After a tap that plays a slide: frames at 25 / 50 / 75 % of its travel. */
static void lt_catch(st_t *st, app_t *app, const char *state)
{
    int shots = 0, start = -1;
    for(int t = 0; t < 800 && ra_trans_active(); t += 2) {
        int D = ra_trans_distance(ra_trans_kind());
        int off = ra_trans_offset();
        if(start < 0) start = off;
        int prog = D > 0 ? (off > start ? off - start : start - off) * 100 / D : 0;
        while(shots < 3 && prog >= 25 * (shots + 1)) {
            char s[96];
            snprintf(s, sizeof(s), "%s_mid%d", state, 25 * (shots + 1));
            lt_snap(st, app, s, 1);
            shots++;
        }
        lt_tick(st, app, 2);
    }
    if(shots == 0) st_out(st, "    landtour %s: no slide played (cut or instant)", state);
}

static void lt_tap(st_t *st, app_t *app, int x, int y)
{
    ptr_step(app, x, y, 1, 0);
    lv_timer_handler();
    ptr_step(app, x, y, 1, 40);
    lv_timer_handler();
    ptr_step(app, x, y, 0, 40);
    lv_timer_handler();
    app_frame_done(app);
    (void)st;
}

static void lt_tap_obj(st_t *st, app_t *app, lv_obj_t *o, const char *what)
{
    if(!st_check(st, o != NULL, "landtour: %s not found", what)) return;
    lv_area_t a;
    lv_obj_update_layout(o);
    lv_obj_get_coords(o, &a);
    lt_tap(st, app, (a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
}

/* The state pill (from the layout table; bottom right in landscape). */
static void lt_tap_bar(st_t *st, app_t *app)
{
    ra_ui_show_pill(app_ui_mut(app));       /* it leaves while playing in landscape */
    lt_tick(st, app, 20);
    lt_tap_obj(st, app, ra_ui_pill(app_ui_mut(app)), "status pill");
}

static void lt_hold(st_t *st, app_t *app, int x, int y)
{
    ptr_step(app, x, y, 1, 0);
    lv_timer_handler();
    for(int t = 0; t < 900; t += 20) { ptr_step(app, x, y, 1, 20); lv_timer_handler(); app_frame_done(app); }
    ptr_step(app, x, y, 0, 10);
    lv_timer_handler();
    app_frame_done(app);
    (void)st;
}

/* Back to the reader with the device's pose applied. */
static void lt_settle(st_t *st, app_t *app) { lt_tick(st, app, 1600); }

static int lt_open_fig_book(st_t *st, app_t *app)
{
    for(int i = 0; i < app_library_book_count(app); i++) {
        if(i > 0) { app_show_library(app); lt_tick(st, app, 300); app_open_library_book(app, i); lt_tick(st, app, 600); }
        if(fg_find_marker(app, NULL) >= 0) return i;
    }
    return -1;
}

static void lt_scroll_settings_to(st_t *st, app_t *app, ra_setpanel_t *p, lv_obj_t *o)
{
    if(p == NULL || o == NULL) return;
    for(int y = 0; y < 2000; y += 20) {
        ra_setpanel_scroll_to(p, y);
        lt_tick(st, app, 20);
        lv_obj_update_layout(lv_screen_active());
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        if(a.y1 >= lt_h() / 3 || a.y2 < 0) { if(a.y1 >= 0 && a.y2 < lt_h()) return; }
        if(a.y1 >= 60 && a.y2 < lt_h() - 20) return;
    }
}


/* What the user's four edge gestures do, held at 270, on each screen: the
 * finger moves in the user's frame; on a screen shown in portrait the panel
 * reads it turned (user (x, y) is panel (y, 431 - x)). */
static const char *lt_screen(app_t *app)
{
    if(app_library_in_library(app)) return "Library";
    if(app_figure(app)) return "Figure";
    ra_ui_t *ui = app_ui_mut(app);
    if(ui == NULL) return "?";
    if(ra_ui_search(ui)) return "Search";
    if(ra_ui_settings_open(ui)) return "Settings";
    if(ra_ui_drawer_open(ui)) return "Contents";
    if(ra_ui_sheet_open(ui)) return "Drawer";
    return "Reader";
}
static void lt_user_drag(st_t *st, app_t *app, int x0, int y0, int x1, int y1)
{
    /* held at 270 with a portrait layout: the panel reads the finger turned */
    int port = lt_land && app_layout(app) != RA_LAYOUT_LANDSCAPE;
    int ax = port ? y0 : x0, ay = port ? RA_UI_H - 1 - x0 : y0;
    int bx = port ? y1 : x1, by = port ? RA_UI_H - 1 - x1 : y1;
    lt_drag(st, app, ax, ay, bx, by, NULL, 0);
    lt_tick(st, app, 700);
}
static void lt_reset(st_t *st, app_t *app)
{
    if(app_figure(app)) app_close_figure(app);
    if(app_library_in_library(app)) { app_open_library_book(app, 0); lt_tick(st, app, 400); }
    ra_ui_t *ui = app_ui_mut(app);
    if(ui) {
        if(ra_ui_search(ui)) ra_ui_close_search(ui);
        ra_ui_set_settings_open(ui, 0);
        ra_ui_set_drawer_open(ui, 0);
        ra_ui_set_sheet_open(ui, 0);
    }
    lt_tick(st, app, 1600);
}
static void lt_open(st_t *st, app_t *app, const char *what)
{
    lt_reset(st, app);
    ra_ui_t *ui = app_ui_mut(app);
    if(!ui) return;
    if(!strcmp(what, "Drawer")) ra_ui_set_sheet_open(ui, 1);
    else if(!strcmp(what, "Settings")) ra_ui_set_settings_open(ui, 1);
    else if(!strcmp(what, "Contents")) ra_ui_set_drawer_open(ui, 1);
    else if(!strcmp(what, "Search")) ra_ui_open_search(ui);
    else if(!strcmp(what, "Library")) app_show_library(app);
    else if(!strcmp(what, "Figure")) { fg_open_marker(st, app, "probe figure"); fg_wait_loaded(st, app, 3000); }
    lt_tick(st, app, 500);
}
static void lt_probe(st_t *st, app_t *app)
{
    static const char *screens[] = { "Reader", "Drawer", "Settings", "Contents", "Search", "Library" };
    /* In the user's frame (per mille of the width / height the user sees),
     * so the same four gestures run upright and held at 270. */
    static const struct { const char *name; int x0, y0, x1, y1; } g[] = {
        { "swipe right from the left edge", 4, 500, 700, 500 },
        { "pull down from the top edge", 500, 4, 500, 830 },
        { "drag left from the right edge", 996, 500, 350, 500 },
        { "drag up from the bottom edge", 500, 994, 500, 170 },
    };
    int uw = lt_land ? RA_UI_H : RA_UI_W, uh = lt_land ? RA_UI_W : RA_UI_H;
    for(int s = 0; s < 6; s++)
        for(int k = 0; k < 4; k++) {
            lt_open(st, app, screens[s]);
            const char *before = lt_screen(app);
            const char *lay = app_layout(app) == RA_LAYOUT_LANDSCAPE ? "landscape" : "portrait";
            lt_user_drag(st, app, g[k].x0 * uw / 1000, g[k].y0 * uh / 1000, g[k].x1 * uw / 1000, g[k].y1 * uh / 1000);
            st_out(st, "    PROBE %-9s on %-8s (%s layout): %-32s -> %s", lt_land ? "held-270" : "upright", before, lay, g[k].name,
                   lt_screen(app));
        }
    lt_reset(st, app);
}

static void lt_run(st_t *st, const app_opts_t *base, int land, int dark)
{
    lt_land = land;
    lt_tn = dark ? "dark" : "light";
    char root[1400], books[1500], statedir[1500], cmd[3400];
    snprintf(root, sizeof(root), "%s/landtour", st->sandbox);
    snprintf(books, sizeof(books), "%s/books", root);
    snprintf(statedir, sizeof(statedir), "%s/state", root);
    st_rm_rf_sandbox(root);
    mkdir(root, 0755);
    mkdir(books, 0755);
    mkdir(statedir, 0755);
    snprintf(cmd, sizeof(cmd), "cp -RL '%s' '%s/' && cp -RL '%s' '%s/'", st->o->figures_package_dir, books,
             base->package_dir, books);
    if(!st_check(st, system(cmd) == 0, "landtour: stage the library")) return;
    app_opts_t ao = *base;
    ao.package_dir = NULL;
    ao.library_dir = books;
    ao.state_dir = statedir;
    ao.state_path = NULL;
    ao.fresh = 1;
    ao.start_playing = 0;
    ao.headless = 1;
    ao.direct = 1;
    ao.hints = 1;
    ao.home_snapshot = st->o->home_snapshot;
    ao.theme = dark ? APP_THEME_DARK : APP_THEME_LIGHT;
    char err[512] = "";
    app_t *app = app_create(&ao, err, sizeof(err));
    if(!st_check(st, app != NULL, "landtour app: %s", err)) return;
    ptr_attach();
    lv_timer_handler();
    if(land) app_set_tilt(app, 270);
    lt_settle(st, app);
    ra_ui_t *ui = NULL;
    int W, H;

    /* 1. Library, then a book opens (the first-launch hints) */
    lt_snap(st, app, "library", 0);
    lt_tap_obj(st, app, app_library_row(app, 0), "Library row 0");
    lt_catch(st, app, "library_open_book");
    lt_tick(st, app, 600);
    if(lt_open_fig_book(st, app) < 0) st_check(st, 0, "landtour: no illustrated book");
    ui = app_ui_mut(app);
    if(!st_check(st, ui != NULL, "landtour: a book opened")) goto done;
    lt_tick(st, app, 400);
    lt_snap(st, app, "hint_overlay", 0);
    lt_settle(st, app);
    lt_snap(st, app, "hint_overlay_settled", 0);
    W = lt_w(); H = lt_h();
    lt_tap(st, app, W / 2, H / 2);              /* any touch dismisses the hints */
    lt_settle(st, app);
    lt_snap(st, app, "reader_paused", 0);
    /* the hint toast: a tap where no sentence is (the top margin) */
    lt_tap(st, app, lt_w() / 2, 30);
    lt_tick(st, app, 300);
    lt_snap(st, app, "hint_toast", 0);
    lt_tick(st, app, 3000);

    /* 2. Play with the key, browse away, glide back */
    app_key_press(app, APP_KEY_TOGGLE, 0);
    lt_tick(st, app, 300);
    lt_snap(st, app, "reader_just_played", 0);
    lt_tick(st, app, 4000);
    lt_snap(st, app, "reader_playing", 0);
    ra_ui_show_pill(ui);
    lt_tick(st, app, 100);
    lt_snap(st, app, "reader_playing_touched", 0);
    lt_tick(st, app, 3200);
    W = lt_w(); H = lt_h();
    lt_drag(st, app, W / 2, H * 3 / 4, W / 2, H / 5, NULL, 200);
    lt_tick(st, app, 600);
    lt_snap(st, app, "reader_browsing", 0);
    lt_tap_bar(st, app);
    lt_tick(st, app, 120);
    lt_snap(st, app, "reader_glide_mid", 1);
    lt_tick(st, app, 800);
    lt_snap(st, app, "reader_glided_back", 0);

    /* 3. The drawer: first touch on the bar / rail, then a drag */
    lt_tick(st, app, 1200);
    lt_tap_bar(st, app);
    lt_catch(st, app, "drawer_tap");
    lt_tick(st, app, 300);
    lt_snap(st, app, "drawer", 0);
    W = lt_w(); H = lt_h();
    lt_tap(st, app, W / 2, ra_layout()->sheet_y / 2);   /* the dimmed page above it closes it */
    lt_catch(st, app, "drawer_close");
    lt_settle(st, app);
    lt_snap(st, app, "drawer_closed", 0);
    W = lt_w(); H = lt_h();
    lt_drag(st, app, W / 2, H - 4, W / 2, H / 4, "drawer_drag", 120);   /* up from the bottom, both layouts */
    lt_tick(st, app, 400);
    lt_snap(st, app, "drawer_dragged", 0);
    lt_tick(st, app, 6800);                     /* idle close */
    lt_snap(st, app, "drawer_idle_closed", 0);
    lt_settle(st, app);

    /* 4. Settings: pull down from the top, scroll, Orientation, Diagnostics */
    W = lt_w(); H = lt_h();
    lt_drag(st, app, W / 2, 4, W / 2, H - 20, "settings_pull", 120);
    lt_tick(st, app, 500);
    lt_snap(st, app, "settings", 0);
    {
        ra_setpanel_t *p = ra_ui_settings_panel(ui);
        lt_scroll_settings_to(st, app, p, ra_ui_button(ui, RA_UI_BTN_SET_ORIENT_AUTO));
        lt_snap(st, app, "settings_orientation", 0);
        if(p) { ra_setpanel_scroll_to(p, 10000); lt_tick(st, app, 100); }
        lt_snap(st, app, "settings_end_diagnostics", 0);
    }
    W = lt_w(); H = lt_h();
    lt_drag(st, app, 2, H / 2, W - 20, H / 2, "settings_close_edge", 120);
    lt_settle(st, app);
    lt_snap(st, app, "settings_closed", 0);

    /* 5. Settings from the drawer */
    lt_tap_bar(st, app);
    lt_tick(st, app, 400);
    lt_tap_obj(st, app, ra_ui_button(ui, RA_UI_BTN_SETTINGS), "drawer Settings row");
    lt_catch(st, app, "settings_from_drawer");
    lt_snap(st, app, "settings_from_drawer", 0);
    ra_ui_set_settings_open(ui, 0);
    lt_settle(st, app);

    /* 6. Library from the left edge, then back to the book */
    W = lt_w(); H = lt_h();
    lt_drag(st, app, 2, H / 2, W * 2 / 3, H / 2, "library_edge", 120);
    lt_tick(st, app, 600);
    lt_snap(st, app, "library_from_reader", 0);
    if(app_library_in_library(app)) {
        int idx = -1;
        for(int i = 0; i < app_library_book_count(app) && idx < 0; i++) {
            app_open_library_book(app, i);
            lt_tick(st, app, 400);
            if(fg_find_marker(app, NULL) >= 0) idx = i;
            else { app_show_library(app); lt_tick(st, app, 200); }
        }
    }
    ui = app_ui_mut(app);
    if(!st_check(st, ui != NULL, "landtour: back in the book")) goto done;
    lt_tick(st, app, 100);
    lt_snap(st, app, "reader_reopened_resumed", 0);
    lt_settle(st, app);
    lt_snap(st, app, "reader_reopened_settled", 0);
    if(!mock_backend_playing(app_backend(app))) app_key_press(app, APP_KEY_TOGGLE, 0);
    lt_tick(st, app, 3000);

    /* 7. Contents from the drawer */
    lt_tap_bar(st, app);
    lt_tick(st, app, 400);
    lt_tap_obj(st, app, ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE), "drawer Contents row");
    lt_catch(st, app, "contents");
    lt_snap(st, app, "contents", 0);
    ra_ui_set_drawer_open(ui, 0);
    lt_settle(st, app);

    /* 8. Bookmarks: hold adds, hold removes (Undo), Undo; the list */
    {
        int s = ra_ui_highlighted_sentence(ui), x = lt_w() / 2, y = lt_h() / 2;
        if(s < 0) s = ra_ui_first_visible(ui);
        st_sentence_xy(ui, s, &x, &y);
        lt_hold(st, app, x, y);
        lt_tick(st, app, 100);
        lt_snap(st, app, "toast_bookmark_added", 0);
        lt_tick(st, app, RA_UI_NOTICE_MS + 300);
        st_sentence_xy(ui, s, &x, &y);
        lt_hold(st, app, x, y);
        lt_tick(st, app, 100);
        lt_snap(st, app, "toast_bookmark_removed_undo", 0);
        lv_obj_t *u = ra_ui_toast_undo(ui);
        if(u) lt_tap_obj(st, app, u, "Undo");
        lt_tick(st, app, 100);
        lt_snap(st, app, "toast_after_undo", 0);
        lt_tick(st, app, RA_UI_UNDO_MS + 300);
    }
    lt_tap_bar(st, app);
    lt_tick(st, app, 400);
    lt_tap_obj(st, app, ra_ui_button(ui, RA_UI_BTN_BOOKMARK_LIST), "drawer Bookmarks row");
    lt_catch(st, app, "bookmarks");
    lt_snap(st, app, "bookmarks", 0);
    ra_ui_set_drawer_open(ui, 0);
    lt_settle(st, app);

    /* 9. Search: empty, typing, results */
    lt_tap_bar(st, app);
    lt_tick(st, app, 400);
    lt_tap_obj(st, app, ra_ui_button(ui, RA_UI_BTN_SEARCH), "drawer Search row");
    lt_catch(st, app, "search");
    lt_tick(st, app, 300);
    lt_snap(st, app, "search_empty", 0);
    {
        ra_search_t *s = ra_ui_search(ui);
        const char *q = "lamp";
        for(int i = 0; s && q[i]; i++) {
            lt_tap_obj(st, app, ra_search_key(s, q[i]), "search key");
            lt_tick(st, app, 80);
            if(i == 1) lt_snap(st, app, "search_typing", 0);
        }
        if(s) { ra_search_flush(s); lt_tick(st, app, 600); }
        lt_snap(st, app, "search_results", 0);
        if(s) { ra_search_show_keyboard(s, 0); lt_tick(st, app, 200); }
        lt_snap(st, app, "search_results_nokeyboard", 0);
    }
    ra_ui_close_search(ui);
    lt_settle(st, app);

    /* 10. A figure: tap its row, then the edge swipe back */
    {
        int ms = fg_find_marker(app, NULL);
        lv_obj_t *w = ms >= 0 ? fg_show_sentence(st, app, ms) : NULL;
        lt_tick(st, app, 200);
        lt_snap(st, app, "reader_figure_row", 0);
        if(w) {
            lt_tap_obj(st, app, w, "figure row");
            lt_catch(st, app, "figure_open");
            fg_wait_loaded(st, app, 3000);
            lt_tick(st, app, 600);
            lt_snap(st, app, "figure", 0);
            W = lt_w(); H = lt_h();
            lt_drag(st, app, 2, H / 2, W - 20, H / 2, "figure_back", 120);
            lt_tick(st, app, 600);
            if(app_figure(app)) app_close_figure(app);
            lt_settle(st, app);
        }
        ra_ui_follow(ui);
        lt_tick(st, app, 800);
    }

    /* 11. Back to where I was: a chapter jump from Contents */
    lt_tap_bar(st, app);
    lt_tick(st, app, 400);
    lt_tap_obj(st, app, ra_ui_button(ui, RA_UI_BTN_DRAWER_TOGGLE), "drawer Contents row");
    lt_tick(st, app, 500);
    {
        lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_CHAPTER_BASE + 1);
        if(row) lt_tap_obj(st, app, row, "chapter 2 row");
        lt_tick(st, app, 900);
        ui = app_ui_mut(app);
        lt_snap(st, app, "toast_back_to", 0);
        lt_settle(st, app);
        lt_snap(st, app, "toast_back_to_settled", 0);
    }
    /* 12. Resumed */
    ra_ui_show_resumed(ui);
    lt_tick(st, app, 60);
    lt_snap(st, app, "toast_resumed", 0);
    lt_tick(st, app, 3000);

    /* 13. Sleep timer: the pause notice */
    ra_ui_choose_setting(ui, RA_UI_SET_SLEEP, 15);
    ra_ui_set_sleep_test_ms(ui, 1500);
    if(!mock_backend_playing(app_backend(app))) app_key_press(app, APP_KEY_TOGGLE, 0);
    lt_tick(st, app, 2600);
    lt_snap(st, app, "toast_sleep_timer", 0);
    ra_ui_choose_setting(ui, RA_UI_SET_SLEEP, 0);
    lt_tick(st, app, 3000);

    /* 14. The error band, then the error state */
    ra_ui_set_error(ui, "Audio doesn't match", "Text only, no sound");
    lt_tick(st, app, 100);
    lt_snap(st, app, "error_band", 0);
    lt_tick(st, app, 4500);
    lt_snap(st, app, "error_state", 0);
    ra_ui_set_error(ui, NULL, NULL);
    lt_tick(st, app, 300);
    if(!dark && getenv("RA_LANDTOUR_PROBE")) lt_probe(st, app);

done:
    ptr_detach();
    app_destroy(app);
    ra_theme_set(RA_THEME_LIGHT);
}

static void step_landtour(st_t *st, const app_opts_t *base)
{
    const char *id = "landtour";
    int fb = st_step_begin(st, id, "landscape tour: every state and mid-slide frame, portrait and held at 270, light + dark (evidence only)");
    if(st->o->figures_package_dir == NULL || access(st->o->figures_package_dir, F_OK) != 0) {
        st_check(st, 0, "landtour: figures fixture missing");
        return;
    }
    lt_shots = 0;
    for(int land = 0; land < 2; land++)
        for(int dark = 0; dark < 2; dark++) lt_run(st, base, land, dark);
    st_step_end(st, id, fb, NULL, "%d shots", lt_shots);
}

/* ---- landfix: the status pill leaves while playing in landscape, the
 *      hints' tap acts on nothing, Bookmarks, and the learned tilt sign --- */
static app_t *lf_app(st_t *st, const app_opts_t *base, const char *dir, int fresh, int hints, int play)
{
    char path[1500];
    snprintf(path, sizeof(path), "%s/%s.state", st->sandbox, dir);
    char books[1400], state[1400];
    app_opts_t ao = *base;
    ao.state_path = path;
    if(strcmp(dir, "lf_tilt") == 0) {       /* a Library: it has a settings.cfg */
        snprintf(books, sizeof(books), "%s/lf_tilt/books", st->sandbox);
        snprintf(state, sizeof(state), "%s/lf_tilt/state", st->sandbox);
        ao.package_dir = NULL;
        ao.state_path = NULL;
        ao.library_dir = books;
        ao.state_dir = state;
    }
    if(fresh) {                             /* bookmarks of an earlier run too */
        char bm[1520];
        snprintf(bm, sizeof(bm), "%s.bm", path);
        remove(bm);
    }
    ao.fresh = fresh;
    ao.hints = hints;
    ao.start_playing = play;
    ao.headless = 1;
    ao.direct = 1;
    ao.theme = APP_THEME_LIGHT;
    char err[512] = "";
    app_t *app = app_create(&ao, err, sizeof(err));
    if(st_check(st, app != NULL, "landfix app: %s", err)) ptr_attach();
    return app;
}

/* The pointer goes with its display. */
static void lf_close(app_t *app)
{
    ptr_detach();
    app_destroy(app);
}

static int lf_file_has(app_t *app, const char *line)
{
    char buf[256] = "";
    FILE *f = fopen(app_settings_path(app), "rb");
    size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
    if(f) fclose(f);
    buf[n] = 0;
    return strstr(buf, line) != NULL;
}

static int lf_shown_bottom(ra_ui_t *ui)     /* where the reader's text ends, view px */
{
    lv_area_t a;
    lv_obj_update_layout(lv_screen_active());
    if(ra_ui_veil(ui)) { lv_obj_get_coords(ra_ui_veil(ui), &a); return a.y1; }
    lv_obj_get_coords(lv_obj_get_child(ra_ui_text_area(ui), 0), &a);
    return a.y2 + 1;
}

static void step_landfix(st_t *st, const app_opts_t *base)
{
    const char *id = "landfix";
    int fb = st_step_begin(st, id, "landscape: the pill leaves while playing and never moves the text, the hints' tap acts on nothing, Bookmarks opens at its section, the tilt sign is learned (both signs)");
    for(int land = 0; land < 2; land++) {
        const char *ln = land ? "landscape" : "portrait";
        /* 1. The hints' tap and hold: gone, and nothing else. */
        app_t *app = lf_app(st, base, "lf", 1, 1, 0);
        if(app == NULL) return;
        if(land) app_set_tilt(app, 270);
        lt_tick(st, app, 1200);
        ra_ui_t *ui = app_ui_mut(app);
        mock_backend_t *be = app_backend(app);
        int W = lt_w(), H = lt_h(), sk = mock_backend_seek_count(be), pos = mock_backend_position(be);
        st_check(st, ra_ui_hints(ui) != NULL && ra_ui_layout(ui) == land, "%s: the hints show", ln);
        lt_tap(st, app, W / 2, H / 3);
        lt_tick(st, app, 300);
        st_check(st, ra_ui_hints(ui) == NULL && mock_backend_seek_count(be) == sk && mock_backend_position(be) == pos &&
                     !mock_backend_playing(be), "%s: the tap that dismisses the hints neither seeks nor plays", ln);
        lt_tap(st, app, W / 2, H / 3);
        lt_tick(st, app, 300);
        st_check(st, mock_backend_seek_count(be) == sk + 1, "%s: the next tap seeks", ln);
        lf_close(app);
        app = lf_app(st, base, "lf", 1, 1, 0);
        if(app == NULL) return;
        if(land) app_set_tilt(app, 270);
        lt_tick(st, app, 1200);
        ui = app_ui_mut(app);
        lt_hold(st, app, W / 2, H / 3);
        st_check(st, ra_ui_hints(ui) == NULL && ra_ui_bookmark_count(ui) == 0, "%s: a hold on the hints adds no bookmark", ln);
        lf_close(app);

        /* 2. The pill while playing. */
        app = lf_app(st, base, "lf", 1, 0, 1);
        if(app == NULL) return;
        if(land) app_set_tilt(app, 270);
        lt_tick(st, app, 900);
        ui = app_ui_mut(app);
        be = app_backend(app);
        ra_ui_show_pill(ui);
        lt_tick(st, app, 2800);
        int bot0 = lf_shown_bottom(ui);
        st_check(st, obj_shown(ra_ui_pill(ui)), "%s: the pill still shows 2.8 s after the last touch", ln);
        int moved = 0;
        int32_t y = ra_ui_scroll_y(ui);
        for(int t = 0; t < 1200 && land && !ra_ui_pill_away(ui); t += 5) {
            y = ra_ui_scroll_y(ui);
            lt_tick(st, app, 5);
        }
        moved = ra_ui_scroll_y(ui) != y;
        if(!land) {
            lt_tick(st, app, 3000);
            st_check(st, !obj_shown(ra_ui_pill(ui)) && ra_ui_pill_away(ui), "portrait: the pill leaves too");
            lf_close(app);
            continue;
        }
        int bot1 = lf_shown_bottom(ui);
        st_check(st, ra_ui_pill_away(ui) && !obj_shown(ra_ui_pill(ui)) && !moved, "playing: the pill leaves, the text stays (moved %d)", moved);
        st_check(st, bot1 == bot0 && ra_ui_view_cut_px(ui, 1) == 0, "the text always runs to the foot (%d -> %d px, cut %d)", bot0,
                 bot1, ra_ui_view_cut_px(ui, 1));
        /* The device's framebuffer after it: nothing left behind. */
        lt_tick(st, app, 60);
        int sw = 0, sh = 0;
        uint32_t *px = app_surface(app, &sw, &sh);
        static uint32_t was[432 * 240];
        if(px) {
            memcpy(was, px, sizeof(was));
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(NULL);
            int bad = 0;
            for(int i = 0; i < 432 * 240; i++) bad += ((was[i] ^ px[i]) & 0xffffffu) != 0;
            st_check(st, bad == 0, "the framebuffer equals a fresh render (%d px differ)", bad);
        }
        /* Follow over the whole chapter: with the pill away no line is cut. */
        /* Each thing that brings it back, at the same scroll. */
        static const char *how[] = { "a pause", "a touch", "an error" };
        for(int k = 0; k < 3; k++) {
            for(int t = 0; t < 8000 && !ra_ui_pill_away(ui); t += 50) lt_tick(st, app, 50);
            for(int t = 0; t < 3000 && ra_ui_scroll_moving(ui); t += 5) lt_tick(st, app, 5);
            st_check(st, ra_ui_pill_away(ui), "away before %s", how[k]);
            y = ra_ui_scroll_y(ui);
            if(k == 0) app_key_press(app, APP_KEY_TOGGLE, 0);
            else if(k == 1) { ptr_step(app, 200, 8, 1, 0); lv_timer_handler(); }
            else ra_ui_set_error(ui, "Audio doesn't match", "Text only, no sound");
            lt_tick(st, app, k ? 20 : 200);
            st_check(st, obj_shown(ra_ui_pill(ui)) && ra_ui_scroll_y(ui) == y && ra_ui_view_cut_px(ui, 1) == 0,
                     "%s brings the pill back; the text stays (%d -> %d, cut %d)", how[k], (int)y, (int)ra_ui_scroll_y(ui),
                     ra_ui_view_cut_px(ui, 1));
            if(k == 0) {
                lt_tick(st, app, 5000);
                st_check(st, !obj_shown(ra_ui_pill(ui)) && ra_ui_scroll_y(ui) == y, "paused: it leaves after 3 s, the text stays");
                app_key_press(app, APP_KEY_TOGGLE, 0);
            }
            else if(k == 1) {
                for(int t = 0; t < 400; t += 20) { ptr_step(app, 200, 8, 1, 20); lv_timer_handler(); }
                ptr_step(app, 200, 30, 1, 20);
                lv_timer_handler();
                ptr_step(app, 200, 30, 0, 20);
                lv_timer_handler();
            }
            else ra_ui_set_error(ui, NULL, NULL);
            lt_tick(st, app, 200);
        }
        /* 3. The drawer's Bookmarks row. */
        ra_ui_on_hold_sentence(ui, 0);
        lt_tick(st, app, 100);
        ra_ui_command(ui, RA_UI_BTN_BOOKMARK_LIST);
        lt_tick(st, app, 800);
        lv_obj_t *row = ra_ui_button(ui, RA_UI_BTN_BOOKMARK_ROW0);
        lv_area_t ra = { 0 };
        if(row) lv_obj_get_coords(row, &ra);
        st_check(st, row && ra.y1 >= 80 && ra.y1 <= 92, "Bookmarks starts at its section (first row at y %d)", (int)ra.y1);
        lf_close(app);
    }

    /* 4. The tilt sign, learned while Landscape is locked. */
    char cmd[4600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s/lf_tilt' && mkdir -p '%s/lf_tilt/books' '%s/lf_tilt/state' && cp -RL '%s' '%s/lf_tilt/books/'",
             st->sandbox, st->sandbox, st->sandbox, base->package_dir, st->sandbox);
    if(!st_check(st, system(cmd) == 0, "landfix: stage a Library")) return;
    for(int sign = -1; sign <= 1; sign++) {
        app_t *app = lf_app(st, base, "lf_tilt", 1, 0, 0);
        if(app == NULL) return;
        remove(app_settings_path(app));
        lf_close(app);
        app = lf_app(st, base, "lf_tilt", 1, 0, 0);
        if(app == NULL) return;
        app_set_accel(app, 0, 950, 300);
        lt_tick(st, app, 400);
        int left = sign ? sign : -1;            /* never learned: the default */
        if(sign) {
            app_choose_setting(app, RA_UI_SET_ORIENT, RA_ORIENT_LANDSCAPE);
            lt_tick(st, app, 400);
            app_set_accel(app, sign * 500, 100, 840);
            lt_tick(st, app, 2500);
            st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE && !lf_file_has(app, "home_x="), "sign %+d: 0.5 g teaches nothing", sign);
            app_set_accel(app, sign * 900, 100, 300);
            lt_tick(st, app, 1300);
            st_check(st, lf_file_has(app, sign > 0 ? "home_x=1\n" : "home_x=-1\n"), "sign %+d: held upright in Landscape: saved", sign);
            /* another choice keeps it, a relaunch reads it */
            app_choose_setting(app, RA_UI_SET_ORIENT, RA_ORIENT_AUTO);
            st_check(st, lf_file_has(app, "home_x="), "sign %+d: a Settings choice keeps it", sign);
            lf_close(app);
            app = lf_app(st, base, "lf_tilt", 0, 0, 0);
            if(app == NULL) return;
        }
        app_set_accel(app, 0, 950, 300);
        lt_tick(st, app, 1500);
        st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "sign %+d: Auto, upright: portrait", sign);
        app_set_accel(app, -left * 900, 100, 300);
        lt_tick(st, app, 1500);
        st_check(st, app_layout(app) == RA_LAYOUT_PORTRAIT, "sign %+d: Auto, Home on the right: stays", sign);
        app_set_accel(app, left * 900, 100, 300);
        lt_tick(st, app, 1500);
        st_check(st, app_layout(app) == RA_LAYOUT_LANDSCAPE, "sign %+d: Auto, Home on the left: landscape", sign);
        remove(app_settings_path(app));
        lf_close(app);
    }
    ra_theme_set(RA_THEME_LIGHT);
    st_step_end(st, id, fb, NULL, "pill, hints, Bookmarks and tilt sign");
}

int selftest_run(const selftest_opts_t *opts)
{
    if(opts == NULL || opts->package_dir == NULL) {
        fprintf(stderr, "[selftest] no package given\n");
        return 2;
    }

    st_t st;
    memset(&st, 0, sizeof(st));
    st.o = opts;

    if(opts->sandbox_dir != NULL && opts->sandbox_dir[0] != '\0') {
        snprintf(st.sandbox, sizeof(st.sandbox), "%s", opts->sandbox_dir);
    }
    else {
        const char *tmp = getenv("TMPDIR");
        if(tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
        size_t tl = strlen(tmp);
        snprintf(st.sandbox, sizeof(st.sandbox), "%s%sreadalong-mock-selftest", tmp, tmp[tl - 1] == '/' ? "" : "/");
    }
    ensure_dir(st.sandbox);
    if(opts->evidence_dir != NULL) ensure_dir(opts->evidence_dir);
    snprintf(st.path_a, sizeof(st.path_a), "%s/phaseA.state", st.sandbox);
    snprintf(st.path_c, sizeof(st.path_c), "%s/phaseC.state", st.sandbox);
    snprintf(st.path_d, sizeof(st.path_d), "%s/phaseD.state", st.sandbox);
    remove(st.path_a);
    remove(st.path_c);
    remove(st.path_d);

    st_out(&st, "ReadAlong mock frontend selftest");
    st_out(&st, "package : %s", opts->package_dir);
    st_out(&st, "sandbox : %s", st.sandbox);
    st_out(&st, "mode    : %s", opts->use_window ? "SDL window + real clock (synthetic LVGL clicks)"
                                                 : "headless LVGL display + virtual clock (synthetic LVGL clicks)");
    st_out(&st, "backend : MOCK in-memory clock (ra_player_t, RA_CAP_ALL); evidence: %s",
           opts->evidence_dir ? opts->evidence_dir : "(disabled)");

    /* ---------------- Phase A ---------------- */
    app_opts_t base;
    memset(&base, 0, sizeof(base));
    base.package_dir = opts->package_dir;
    base.state_path = st.path_a;
    base.fresh = 1;
    base.wrong_audio = 0;
    base.start_playing = 0;
    base.afplay = 0;
    base.headless = opts->use_window ? 0 : 1;
    base.create_ui = 1;
    base.quiet = 0;

    /* RA_SELFTEST_ONLY=perm: just the permutation sweep (RA_PERM_FULL=1: every combination). */
    const char *only = getenv("RA_SELFTEST_ONLY");
    if(only != NULL && strcmp(only, "press") == 0) {
        step_press(&st);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    if(only != NULL && strcmp(only, "perm") == 0) {
        step_perm(&st);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=search|slides|home: just that phase (quick iteration). */
    if(only != NULL && (strcmp(only, "search") == 0 || strcmp(only, "slides") == 0 || strcmp(only, "home") == 0)) {
        if(strcmp(only, "slides") == 0) step_slides_everywhere(&st, &base);
        else if(strcmp(only, "home") == 0) step_home_swipe(&st, &base);
        else step_search(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps)", st.failures ? "FAIL" : "PASS", st.checks, st.failures, st.steps);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=scrollpx runs just the scroll frame pixels step. */
    if(only != NULL && (!strcmp(only, "scrollpx") || !strcmp(only, "scrollbook"))) {
        if(!strcmp(only, "scrollbook")) step_scroll_book(&st, &base);
        else step_scroll_px(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=toast runs just the toast pixels + bookmark removal step. */
    if(only != NULL && strcmp(only, "toast") == 0) {
        step_toast_pixels(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=voice runs just the Vocalizer step (iteration). */
    if(only != NULL && strcmp(only, "voice") == 0) {
        step_vocalizer(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=vibes: just the F8 font family step (iteration). */
    if(only != NULL && strcmp(only, "vibes") == 0) {
        step_vibes(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=landscape: just the F13 landscape step (iteration). */
    if(only != NULL && strcmp(only, "landscape") == 0) {
        step_landscape(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    if(only != NULL && strcmp(only, "landfix") == 0) {
        step_landfix(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=landtour: the landscape tour shots (evidence only). */
    if(only != NULL && strcmp(only, "landtour") == 0) {
        step_landtour(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }
    /* RA_SELFTEST_ONLY=words runs just the word underline step (iteration). */
    if(only != NULL && strcmp(only, "words") == 0) {
        step_words(&st, &base);
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps, only %s)", st.failures ? "FAIL" : "PASS", st.checks,
               st.failures, st.steps, only);
        return st.failures ? 1 : 0;
    }

    char err[512];
    err[0] = '\0';
    app_t *app = app_create(&base, err, sizeof(err));
    if(app == NULL) {
        st_out(&st, "FAIL: cannot start app: %s", err);
        return 1;
    }
    {
        const ra_chapter_t *ch = ch_of(app);
        st_out(&st, "chapter : %s '%s' sentences=%d pages=%d (tallest page %d/%d px)",
               ch->id, ch->title, ch->sentence_count, ch->page_count,
               app_loaded(app)->max_page_used_px, RA_UI_PAGE_BUDGET);
    }

    if(getenv("RA_SELFTEST_ONLY") && strcmp(getenv("RA_SELFTEST_ONLY"), "rich") == 0) {
        step_rich_text(&st, &base);
        int ok1 = st.failures == 0;
        st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps)", ok1 ? "PASS" : "FAIL", st.checks, st.failures, st.steps);
        return ok1 ? 0 : 1;
    }
    st_shot(&st, app, "00_initial_paused");
    step_start_narration(&st, app);
    step_page_boundary(&st, app);
    step_pause_1s(&st, app);
    step_resume(&st, app);
    step_wake_reanchor(&st, app);
    step_tap_sentence(&st, app);
    step_browse_ahead(&st, app);
    step_follow_again(&st, app);
    step_rewind15(&st, app);
    step_bookmark(&st, app);

    ra_saved_pos_t saved;
    memset(&saved, 0, sizeof(saved));
    step_quit(&st, app, &saved);
    app = NULL;

    /* ---------------- Phase B: relaunch ---------------- */
    if(saved.chapter_id[0] != '\0') {
        step_relaunch_resume(&st, &base, &saved);
    }
    else {
        st_check(&st, 0, "no saved state from phase A; relaunch step skipped");
    }

    /* ---------------- Phase C: wrong audio ---------------- */
    step_wrong_audio(&st, &base);

    /* ---------------- Phase D: chapters + unmatched sentence ---------------- */
    step_chapter_switch_unmatched(&st, &base);

    /* ---------------- Phase E: state validation ---------------- */
    step_state_rejected(&st, &base);

    /* ---------------- Phase G: multi-book library ---------------- */
    step_library(&st, &base);

    /* ---------------- Phase H: F4 Light/Dark theme ---------------- */
    step_theme(&st, &base);

    /* ---------------- Phase I: F1 book fonts ---------------- */
    step_fonts(&st, &base);

    /* ---------------- Phase J: F2 figures ---------------- */
    step_figures(&st, &base);

    /* ---------------- Phase K: swipes, strip, Settings ---------------- */
    step_swipes(&st, &base);

    /* ---------------- Phase L: rc3.1 feedback (figures in Contents) ---------------- */
    step_contents_figures(&st, &base);

    /* ---------------- Phase M: F8 Vibes Mono ---------------- */
    step_vibes(&st, &base);

    /* ---------------- Phase N: polish spec 16 ---------------- */
    step_polish(&st, &base);

    /* ---------------- Phase O: press rules (section 13) ---------------- */
    step_press_rules(&st, &base);

    /* ---------------- Phase P: inline images ---------------- */
    step_inline_images(&st, &base);
    /* ---------------- Phase P2: F5 rich text ---------------- */
    step_rich_text(&st, &base);
    /* ---------------- Phase Q: F11 interactive transitions ---------------- */
    step_transitions(&st, &base);

    /* ---------------- Phase R: F12 vertical scrolling reader ---------------- */
    step_scroll(&st, &base);

    /* ---------------- Phase S: F11b slides everywhere ---------------- */
    step_slides_everywhere(&st, &base);

    /* ---------------- Phase T: search, bookmark notes, export ---------------- */
    step_search(&st, &base);
    /* ---------------- Phase T: word underline ---------------- */
    step_words(&st, &base);
    /* ---------------- Phase T: Vocalizer books (iPod voice) ---------------- */
    step_vocalizer(&st, &base);
    /* ---------------- Phase U: F11c swipe out to Home ---------------- */
    step_home_swipe(&st, &base);
    /* ---------------- Phase T: F13 landscape ---------------- */
    step_landscape(&st, &base);
    step_landfix(&st, &base);
    /* ---------------- Phase T: toasts on the device framebuffer, bookmark removal ---------------- */
    step_toast_pixels(&st, &base);
    /* ---------------- Phase V: permutation sweep (artifacts) ---------------- */
    step_perm(&st);
    step_press(&st);

    step_scroll_px(&st, &base);

    /* ---------------- Summary ---------------- */
    if(opts->evidence_dir != NULL) st_out(&st, "evidence screenshots written (BMP): %d", st.evidence_count);
    int ok = (st.failures == 0);
    st_out(&st, "RESULT: %s (%d checks, %d failures, %d steps)", ok ? "PASS" : "FAIL", st.checks, st.failures, st.steps);
    return ok ? 0 : 1;
}
