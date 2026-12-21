/*
 * app.c — ReadAlong macOS mock application controller.
 */
#define _POSIX_C_SOURCE 200809L

#include "app.h"
#include "ra_search_idx.h"
#include "ra_widgets.h"

#include <SDL2/SDL.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ra_library.h"
#include "ra_setpanel.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_figure.h"
#include "ra_inline.h"
#include "ra_transition.h"
#include "ra_rotate.h"
#include "ra_present.h"
#include "ra_layout.h"

/* F2 figure loading in the mock mirrors the device: at most one bounded read
 * per timer tick, gated by the device's ra_figure_pace() (frame budget, no
 * read while a pinch/pan redraws), into a buffer allocated only after a
 * largest-block check. The mock has no OS heap, so "largest free block" is a
 * settable stand-in, and the work a frame has already done before the read
 * is a settable stand-in too (app_set_frame_work_us). */
#define MOCK_FIG_CHUNK        8192
#define MOCK_FIG_RESERVE      (128u * 1024u)
#define MOCK_FIG_HEAP_DEFAULT (4u * 1024u * 1024u)

#define APP_MAX_BOOKS 12

typedef struct {
    char package_dir[RA_PKG_PATH_CAP];
    char state_path[RA_PKG_PATH_CAP];
    char book_id[RA_BOOK_ID_CAP];
    char title[RA_TITLE_CAP];
    char author[RA_AUTHOR_CAP];
    int broken;
    int chapter_count;
    int32_t duration_ms;
    int progress;       /* -1 = new */
    int finished;
    int chapter;        /* saved 0-based chapter, -1 none */
    int32_t pos_ms;     /* saved media position */
    long saved_mtime;   /* state file mtime: the last-read book is the newest */
    char snippet[RA_SNIPPET_CAP];
    char meta[48];      /* "Ch 3 · 12:04 · 41%" */
    int vocalizer;      /* text-only edition read by the iPod voice */
    int has_cover_thumb;
    int has_cover_hero;
    uint8_t *cover_thumb_px;
    uint8_t *cover_hero_px;
    lv_image_dsc_t cover_thumb_dsc;
    lv_image_dsc_t cover_hero_dsc;
} mock_book_t;

struct app {
    app_opts_t opts;
    uint16_t *home;            /* F11c: the launch Home picture (RA_TR_HOME_BYTES) */
    int home_requests;

    ra_manifest_t manifest;
    char state_path[1024];
    ra_saved_pos_t saved;
    int saved_loaded;
    int restored;
    char current_package_dir[RA_PKG_PATH_CAP];

    int library_mode;
    char library_dir[RA_PKG_PATH_CAP];
    char state_dir[RA_PKG_PATH_CAP];
    char settings_path[RA_PKG_PATH_CAP + 32];
    ra_library_t *lib;
    ra_setpanel_t *lib_set;     /* Settings over the Library (gear) */
    mock_book_t books[APP_MAX_BOOKS];
    int book_count;
    int current_book;
    int in_library;
    int lib_narrating;          /* Library shown while the hidden reader keeps narrating */

    int chapter_index;
    int32_t chapter_pos[RA_PKG_MAX_CHAPTERS];

    ra_loaded_chapter_t *loaded;
    mock_backend_t *backend;
    ra_player_t player;

    ra_ui_t *ui;
    lv_display_t *disp;
    lv_timer_t *poll_timer;
    void *draw_buf;
    size_t draw_buf_size;
    uint32_t clock_acc;        /* ms since Theme Auto last read the clock */
    int auto_pending;          /* a Theme Auto crossing waits for a quiet screen */
    int sdl_watch_installed;

    ra_media_t last_media;
    uint32_t last_change;
    int poll_count;
    int quit;
    int quit_saved;

    /* F2 figures */
    int figures_on;                /* global setting (settings.cfg figures=) */
    int speed;                     /* global setting (settings.cfg speed=), RA_SPEED_* */
    int sleep_min;                 /* global setting (settings.cfg sleep=) */
    ra_settings_t cfg;             /* the rest of settings.cfg (font=) */
    volatile int key_pending;      /* window: pending simulated physical key (RA key code) */
    ra_book_figure_t book_figs[RA_UI_MAX_FIGURES];   /* Contents Figures section */
    /* Search: search.idx held only while the panel is open; one chapter's
     * text cached for result rows (one file read per tick, like the device) */
    uint8_t *sx_buf;
    uint32_t sx_len;
    int sx_acquires, sx_releases;
    int lt_ch;
    char *lt_text;
    int lt_reads;
    uint32_t lt_read_tick;
    /* bookmarks.txt: formatted when bookmarks change, written when the
     * Library closes (library mode), never from the reader */
    char export_path[RA_PKG_PATH_CAP + 32];
    char export_buf[RA_UI_EXPORT_CAP];
    int export_len, export_pending, exports_written;
    int book_fig_count;
    ra_figure_t *fig;
    int fig_slot;
    ra_figure_meta_t fig_meta;     /* copy: survives a chapter change */
    char fig_pkg[RA_PKG_PATH_CAP];
    uint8_t *fig_px;               /* shown pixels */
    size_t fig_px_bytes;
    lv_image_dsc_t fig_dsc;
    uint8_t *fig_load_px;          /* buffer being filled */
    FILE *fig_f;
    size_t fig_need, fig_got;
    int fig_load_detail;           /* the load in flight is the -2x copy */
    lv_image_dsc_t fig_detail_dsc;
    lv_timer_t *fig_timer;
    lv_timer_t *inl_timer;         /* inline image loads (one file per tick) */
    int inl_loads;
    uint32_t fig_heap_largest;     /* stand-in for hb_os_heap_largest() */
    size_t fig_live_bytes;
    uint32_t fig_view_bytes;
    volatile int fig_key_pinch;    /* window: pending simulated pinch (+1/-1) */
    int fig_key_x, fig_key_y;
    int fig_opens, fig_frees, fig_refused, fig_detail_loads, fig_max_read;
    ra_figure_pace_t fig_pace;     /* same pacing decision as the device */
    uint32_t fig_frame_work_us;    /* selftest: simulated earlier work this frame */

    /* Vocalizer books: a MOCK of the RC6 speech service (hb_speech.h
     * HB_SAY_BOOK). Same states and sentence-indexed position; each
     * sentence "speaks" for a time derived from its length. */
    int voc_state;                 /* APP_SAY_* */
    int voc_index;                 /* current sentence in the current chapter */
    uint32_t voc_ms;               /* time in the current state / sentence */
    int voc_shown_state, voc_shown_index;
    int voc_following;             /* chapter change made by the voice itself */
    int voc_at;                    /* sentence the voice is on or stopped at (saved) */
    int voc_starts, voc_chapter_joins;
    /* F13 orientation: the simulated platform angle (hb_orientation(): 0,
     * 90, 180 or 270; -1 = no sample), the choice and the applied layout */
    int tilt;
    int accel_on;                  /* a raw sample stands in for tilt (app_set_accel) */
    int32_t accel[3];
    ra_orient_sense_t sense;       /* the app's vote and learned sign, as the device's */
    ra_orient_t orient;
    int layout;                    /* RA_LAYOUT_* the display is rotated to */
    uint32_t rot_count;
    uint32_t rot_last_us;
    uint32_t rot_retry_ms;         /* direct: a refused turn asks again then */
};

static void set_err(char *err, size_t cap, const char *fmt, ...)
{
    if(err == NULL || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    if(cap == 0) return;
    if(src == NULL) src = "";
    size_t n = strlen(src);
    if(n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void app_log(app_t *app, const char *fmt, ...)
{
    if(app != NULL && app->opts.quiet) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("[readalong-mock] ", stdout);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    va_end(ap);
}

/* ---- Headless display (plain LVGL display, no SDL window) ---------------- */

static void headless_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)area;
    (void)px_map;
    lv_display_flush_ready(disp);
}

/* opts.direct: the buffer is the framebuffer; the flush only sets opaque
 * alpha in the area, as hb_lv_surface's does. */
static void direct_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)px_map;
    lv_draw_buf_t *b = lv_display_get_buf_active(disp);
    if(b && b->data) {
        for(int32_t y = area->y1; y <= area->y2; y++) {
            uint32_t *row = (uint32_t *)(b->data + (size_t)y * b->header.stride);
            for(int32_t x = area->x1; x <= area->x2; x++) row[x] |= 0xff000000u;
        }
    }
    lv_display_flush_ready(disp);
}

/* opts.direct turns like the device (ui/ra_rotate.c): a malloc'd canvas
 * stands for the OS heap block, refused when the hb_os_heap_largest()
 * stand-in (app_set_heap_largest, shared with the figures) is short. */
static app_t *s_rot_app;
static void *mock_rot_alloc(uint32_t n) { return malloc(n); }
static void mock_rot_free(void *p) { free(p); }
static uint32_t mock_rot_largest(void)
{
    const app_t *a = s_rot_app;
    if(a == NULL) return 0xffffffffu;
    return a->fig_heap_largest > a->fig_live_bytes ? a->fig_heap_largest - (uint32_t)a->fig_live_bytes : 0;
}

/* ---- SDL window teardown / quit hooks (windowed mode only) --------------- */

static void display_delete_event_cb(lv_event_t *e)
{
    app_t *a = (app_t *)lv_event_get_user_data(e);
    lv_display_t *disp = (lv_display_t *)lv_event_get_current_target(e);
    if(a != NULL && a->disp == disp) a->disp = NULL;
}

static int SDLCALL sdl_quit_watch(void *userdata, SDL_Event *ev)
{
    app_t *a = (app_t *)userdata;
    if(a == NULL) return 1;
    int closing = (ev->type == SDL_QUIT) ||
                  (ev->type == SDL_WINDOWEVENT && ev->window.event == SDL_WINDOWEVENT_CLOSE);
    /* F2: in the window, '+'/'=' and '-' simulate a two-finger pinch
     * (spread / squeeze by 1.5x) around the mouse pointer; a plain mouse drag
     * pans. Applied from app_tick, outside SDL's event pump. */
    if(ev->type == SDL_KEYDOWN && a->fig != NULL) {
        SDL_Keycode k = ev->key.keysym.sym;
        if(k == SDLK_PLUS || k == SDLK_EQUALS || k == SDLK_KP_PLUS) a->fig_key_pinch = +1;
        else if(k == SDLK_MINUS || k == SDLK_KP_MINUS) a->fig_key_pinch = -1;
        if(a->fig_key_pinch) SDL_GetMouseState(&a->fig_key_x, &a->fig_key_y);
    }
    /* F7: P = physical Play/Pause click, ] = double click (next sentence),
     * [ = triple click (previous sentence). Applied from app_tick. */
    if(ev->type == SDL_KEYDOWN && a->fig == NULL) {
        SDL_Keycode k = ev->key.keysym.sym;
        if(k == SDLK_p || k == SDLK_SPACE) a->key_pending = APP_KEY_TOGGLE;
        else if(k == SDLK_RIGHTBRACKET) a->key_pending = APP_KEY_NEXT;
        else if(k == SDLK_LEFTBRACKET) a->key_pending = APP_KEY_BACK;
    }
    if(closing && !a->quit_saved && a->ui != NULL && lv_is_initialized()) {
        a->quit_saved = 1;          /* save once, before LVGL tears the UI down */
        app_save_position(a, "quit");
        a->quit = 1;
    }
    return 1;
}

/* ---- UI callbacks (the UI calls these; they are the only path to backend) - */

/* ---- Vocalizer (MOCK speech service) --------------------------------------- */

#define VOC_PREPARE_MS 400u

static int voc_on(const app_t *a) { return a != NULL && a->manifest.vocalizer && a->ui != NULL && a->loaded != NULL; }

/* Spoken length of one sentence: about 15 characters a second. */
static uint32_t voc_sentence_ms(const app_t *a, int i)
{
    const char *t = (a->loaded && i >= 0 && i < a->loaded->sentence_count) ? a->loaded->texts[i] : NULL;
    uint32_t n = 0;
    for(; t && *t; t++) n += ((unsigned char)*t & 0xC0) != 0x80;
    uint32_t ms = n * 66u;
    return ms < 700u ? 700u : ms > 12000u ? 12000u : ms;
}

/* Push the service state to the reader only when it changed (the device's
 * speech_show): an idle or steadily speaking reader is not repainted. */
static void voc_show(app_t *a)
{
    if(!voc_on(a)) return;
    if(a->voc_state == a->voc_shown_state && a->voc_index == a->voc_shown_index) return;
    a->voc_shown_state = a->voc_state;
    a->voc_shown_index = a->voc_index;
    if(a->voc_state != APP_SAY_IDLE) a->voc_at = a->voc_index;
    int speaking = a->voc_state == APP_SAY_PLAYING;
    int preparing = a->voc_state == APP_SAY_PREPARING;
    int visible = speaking || a->voc_state == APP_SAY_HELD;
    ra_ui_speech(a->ui, visible ? a->voc_index : -1, speaking || preparing, preparing,
                 a->voc_state == APP_SAY_ENDED);
    const ra_state_t *st = ra_ui_state(a->ui);
    app_log(a, "voice: state=%d chapter=%d sentence=%d highlighted=%d page=%d",
            a->voc_state, a->chapter_index, a->voc_index,
            ra_ui_highlighted_sentence(a->ui), st ? (int)st->page : -1);
}

static void voc_stop(app_t *a)
{
    a->voc_state = APP_SAY_IDLE;
    a->voc_index = 0;
    a->voc_ms = 0;
    a->voc_shown_state = a->voc_shown_index = -1;
}

static void voc_start(app_t *a, int sentence)
{
    if(!voc_on(a) || sentence < 0 || sentence >= a->loaded->sentence_count) return;
    a->voc_state = APP_SAY_PREPARING;
    a->voc_index = sentence;
    a->voc_at = sentence;
    a->voc_ms = 0;
    a->voc_starts++;
    app_log(a, "voice: start chapter=%d sentence=%d", a->chapter_index, sentence);
    voc_show(a);
}

static void cb_speak(void *ctx, int sentence) { voc_start((app_t *)ctx, sentence); }

static void voc_set_playing(app_t *a, int playing)
{
    /* Like the device: Play starts where the voice was in this chapter (a
     * reopened book at its saved sentence); after the book ended, the top. */
    if(playing && a->voc_state != APP_SAY_HELD) voc_start(a, a->voc_state == APP_SAY_ENDED ? 0 : a->voc_at);
    else if(playing) { a->voc_state = APP_SAY_PLAYING; voc_show(a); }
    else if(a->voc_state == APP_SAY_PLAYING || a->voc_state == APP_SAY_PREPARING) {
        a->voc_state = APP_SAY_HELD;
        voc_show(a);
        app_save_position(a, "pause");
    }
}

static void voc_tick(app_t *a, uint32_t elapsed)
{
    if(!voc_on(a)) return;
    if(a->voc_state == APP_SAY_PREPARING) {
        a->voc_ms += elapsed;
        if(a->voc_ms < VOC_PREPARE_MS) return;
        elapsed = a->voc_ms - VOC_PREPARE_MS;
        a->voc_ms = 0;
        a->voc_state = APP_SAY_PLAYING;
    }
    if(a->voc_state != APP_SAY_PLAYING) { voc_show(a); return; }
    a->voc_ms += elapsed;
    while(a->voc_state == APP_SAY_PLAYING && a->voc_ms >= voc_sentence_ms(a, a->voc_index)) {
        a->voc_ms -= voc_sentence_ms(a, a->voc_index);
        if(a->voc_index + 1 < a->loaded->sentence_count) { a->voc_index++; continue; }
        /* Chapter end: the service reads on into the next file. */
        if(a->chapter_index + 1 >= a->manifest.chapter_count) {
            a->voc_state = APP_SAY_ENDED;
            break;
        }
        a->voc_following = 1;
        int ok = app_switch_chapter(a, a->chapter_index + 1) == 0;
        a->voc_following = 0;
        if(!ok) { voc_stop(a); ra_ui_set_notice(a->ui, "Could not load chapter"); return; }
        a->voc_chapter_joins++;
        a->voc_state = APP_SAY_PLAYING;
        a->voc_index = 0;
        a->voc_shown_state = -1;      /* repaint even for an equal index */
    }
    voc_show(a);
}

static void cb_seek(void *ctx, int32_t target_ms)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || a->backend == NULL) return;
    if(a->manifest.vocalizer) return;   /* sentence-indexed voice: no clock */

    int32_t serial_before = mock_backend_seek_serial(a->backend);
    ra_player_result_t r = a->player.seek_ms(a->player.ctx, target_ms);
    if(r != RA_PLAYER_OK) {
        app_log(a, "seek FAILED rc=%d target=%dms", (int)r, (int)target_ms);
        ra_ui_set_notice(a->ui, "Seek unavailable");
        return;
    }
    app_log(a, "seek requested=%dms actual=%dms (clamped to 0..%d, seek_serial %d->%d, MOCK clock)",
            (int)target_ms, (int)mock_backend_last_seek_actual(a->backend),
            (int)mock_backend_duration(a->backend), (int)serial_before,
            (int)mock_backend_seek_serial(a->backend));
    /* Read back through snapshot + ra_ui_update; never assume the seek landed. */
    app_poll_now(a);
}

static void mock_flush_export(app_t *a, const char *why);

static void cb_set_playing(void *ctx, int playing)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || a->backend == NULL) return;
    if(a->manifest.vocalizer) { voc_set_playing(a, playing); return; }
    int now = mock_backend_set_playing(a->backend, playing);
    app_log(a, "transport: %s (MOCK clock, audio_id=%s)", now ? "play" : "pause",
            mock_backend_audio_id(a->backend));
    if(!now) mock_flush_export(a, "pause");
    app_poll_now(a);
}

static void cb_save_position(void *ctx, const char *reason)
{
    app_t *a = (app_t *)ctx;
    if(a != NULL) app_save_position(a, reason);
}

static int cb_chapter_count(void *ctx)
{
    app_t *a = (app_t *)ctx;
    return a ? a->manifest.chapter_count : 0;
}

static const char *cb_chapter_title(void *ctx, int index)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || index < 0 || index >= a->manifest.chapter_count) return "";
    return a->manifest.chapters[index].title;
}

/* Contents second line: the chapter's span in its audio file. */
static int32_t cb_chapter_duration_ms(void *ctx, int index)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || index < 0 || index >= a->manifest.chapter_count) return -1;
    const ra_chapter_meta_t *cm = &a->manifest.chapters[index];
    return cm->end_ms > cm->start_ms ? (int32_t)(cm->end_ms - cm->start_ms) : -1;
}

static int cb_current_chapter(void *ctx)
{
    app_t *a = (app_t *)ctx;
    return a ? a->chapter_index : -1;
}

static void cb_switch_chapter(void *ctx, int index)
{
    app_t *a = (app_t *)ctx;
    if(a != NULL) app_switch_chapter(a, index);
}

static void cb_status(void *ctx, const char *text)
{
    app_t *a = (app_t *)ctx;
    if(a != NULL) app_log(a, "ui: %s", text);
}

static void cb_exit_to_library(void *ctx)
{
    app_t *a = (app_t *)ctx;
    if(a != NULL) app_show_library(a);
}

/* ---- F13 orientation (landscape-spec 9) -------------------------------------
 * The device build polls hb_orientation() each UI frame; the mock reads the
 * simulated angle (app_set_tilt). The display rotates first, then the
 * reader, the Library, its Settings panel and the figure viewer lay out
 * again from the layout table (ui/ra_layout.h): every screen has both. */
static void mock_current_settings(const app_t *a, ra_settings_t *s);
static int mock_save_settings(app_t *a);

static void mock_apply_layout(app_t *a, int layout)
{
    if(a == NULL || a->disp == NULL || a->layout == layout) return;
    uint64_t t0 = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    t0 = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
    int angle = layout == RA_LAYOUT_LANDSCAPE ? RA_ORIENT_LAND_ANGLE : 0;
    if(a->opts.direct && a->opts.headless) {
        /* as the device: the app's own canvas, copied turned onto the panel */
        /* as the device: after a refusal, ask again in 2 s, not every frame */
        uint32_t now = lv_tick_get();
        if(angle && a->rot_retry_ms && (int32_t)(now - a->rot_retry_ms) < 0) return;
        s_rot_app = a;
        int r = ra_rotate_set(angle);
        app_log(a, "RAORIENT apply angle=%d result=%d setting=%s", angle, r, ra_orient_name(a->orient.setting));
        if(r != RA_ROTATE_OK) { a->rot_retry_ms = (now + 2000u) ? now + 2000u : 1u; return; }
        a->rot_retry_ms = 0;
    }
    else lv_display_set_rotation(a->disp, ra_rotate_lv(angle));
    a->layout = layout;
    ra_layout_set(layout == RA_LAYOUT_LANDSCAPE);
    if(a->ui) ra_ui_set_layout(a->ui, layout);
    else ra_trans_set_size(ra_layout()->w, ra_layout()->h);
    if(a->lib) ra_library_set_layout(a->lib);
    if(ra_setpanel_layout(a->lib_set)) {
        ra_settings_t s;
        mock_current_settings(a, &s);
        ra_setpanel_sync(a->lib_set, &s);
    }
    if(a->fig) ra_figure_set_layout(a->fig);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    a->rot_last_us = (uint32_t)((uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u - t0);
    a->rot_count++;
    app_log(a, "RAROT %d %u us", layout == RA_LAYOUT_LANDSCAPE ? RA_ORIENT_LAND_ANGLE : 0, a->rot_last_us);
}

/* The layout the screen shows: the committed orientation, on every screen. */
static int mock_layout_target(const app_t *a)
{
    return a->orient.layout == RA_LAYOUT_LANDSCAPE ? RA_LAYOUT_LANDSCAPE : RA_LAYOUT_PORTRAIT;
}

static int motion_busy(const app_t *a)
{
    return ra_trans_active() || ra_ui_busy(a->ui) || ra_library_busy(a->lib) || ra_setpanel_busy(a->lib_set);
}

static void mock_orient_frame(app_t *a)
{
    uint32_t now = lv_tick_get();
    int busy = motion_busy(a);
    int angle = a->tilt;
    if(a->accel_on) {
        if(ra_orient_learning(&a->orient, a->layout) && ra_orient_learn(&a->sense, a->accel, now * 1000u)) {
            app_log(a, "RAORIENT home_x=%d", a->sense.home_x);
            mock_save_settings(a);
        }
        if(ra_orient_wants_sensor(&a->orient)) angle = ra_orient_sense(&a->sense, a->accel, now * 1000u);
    }
    int c = ra_orient_poll(&a->orient, ra_orient_wants_sensor(&a->orient) ? angle : -1, now, busy);
    if(c >= 0) ra_orient_committed(&a->orient, c, now);
    int want = mock_layout_target(a);
    if(want != a->layout && !busy) mock_apply_layout(a, want);
}

static void mock_orient_setting(app_t *a, int value)
{
    int c = ra_orient_set_setting(&a->orient, value, a->tilt);
    a->rot_retry_ms = 0;                     /* a new choice tries at once */
    app_log(a, "RAORIENT setting=%s commit=%d", ra_orient_name(a->orient.setting), c);
    if(c >= 0) ra_orient_committed(&a->orient, c, lv_tick_get());
}

void app_set_tilt(app_t *app, int angle)
{
    if(app == NULL) return;
    app->tilt = angle;
    app->accel_on = 0;
}
void app_set_accel(app_t *app, int x_mg, int y_mg, int z_mg)
{
    if(app == NULL) return;
    app->accel[0] = x_mg * 65536 / 1000;
    app->accel[1] = y_mg * 65536 / 1000;
    app->accel[2] = z_mg * 65536 / 1000;
    app->accel_on = 1;
}
const uint32_t *app_panel_pixels(app_t *app)
{
    if(app == NULL || !app->opts.direct || app->disp == NULL) return NULL;
    lv_refr_now(app->disp);
    return (const uint32_t *)app->draw_buf;
}

static void mock_theme_clock(app_t *a);
static void lib_set_chose(void *ctx, int what, int value);
static int s_hour_override;

/* The panel as it is now, without a refresh (a slide frame stays). */
const uint32_t *app_panel_raw(app_t *app)
{
    if(app == NULL || !app->opts.direct || app->disp == NULL) return NULL;
    return (const uint32_t *)app->draw_buf;
}

void app_set_clock_hour(app_t *app, int hour)
{
    s_hour_override = hour;
    if(app) mock_theme_clock(app);
}

void app_choose_setting(app_t *app, int what, int value)
{
    if(app == NULL) return;
    if(app->ui != NULL && !app->in_library) ra_ui_choose_setting(app->ui, what, value);
    else lib_set_chose(app, what, value);
}

uint32_t *app_surface(const app_t *app, int *w, int *h)
{
    if(app == NULL || !app->opts.direct || !app->opts.headless || app->disp == NULL) return NULL;
    if(w) *w = (int)lv_display_get_horizontal_resolution(app->disp);
    if(h) *h = (int)lv_display_get_vertical_resolution(app->disp);
    /* What LVGL draws into: turned, the logical canvas (the panel holds a
     * rotated copy of it, in panel rows). */
    uint32_t *c = ra_rotate_canvas();
    return c ? c : (uint32_t *)app->draw_buf;
}

void app_frame_done(app_t *app)
{
    (void)app;
    ra_present_finish();
    ra_trans_present();
}
int app_layout(const app_t *app) { return app ? app->layout : 0; }
const ra_orient_t *app_orient(const app_t *app) { return app ? &app->orient : NULL; }
uint32_t app_rotations(const app_t *app) { return app ? app->rot_count : 0; }

/* F11 transitions: LVGL heap snapshots (the device uses the OS heap),
 * heap readings for RATRHEAP, the trace on stdout. No audio lead: the
 * selftest installs its own to test the guard. */
static uint32_t mock_tr_heap_free(void)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    return (uint32_t)m.free_size;
}

static int s_mock_tr_quiet;
static void mock_tr_trace(const char *tag, uint32_t a, uint32_t b)
{
    if(s_mock_tr_quiet) return;
    if(strcmp(tag, "RATRANS") == 0 && (a & 0xff000000u) == RA_TR_WHY_MARK)
        printf("[trace] RATRANS reason=%s kind=%u detail=0x%08x\n", ra_trans_why_name((int)((a >> 8) & 0xffu)),
               (unsigned)(a & 0xffu), (unsigned)b);
    else printf("[trace] %-8s 0x%08x 0x%08x\n", tag, (unsigned)a, (unsigned)b);
}

static void mock_transitions_env(const app_t *a)
{
    s_mock_tr_quiet = a->opts.quiet;
    ra_trans_env_t env;
    memset(&env, 0, sizeof(env));
    env.heap_free = mock_tr_heap_free;
    env.trace = mock_tr_trace;
    env.at_rest = ra_w_clear_held;
    ra_trans_set_env(&env);
    ra_w_set_trace(mock_tr_trace);
}

/* F11c: what hb_launch_snapshot gives the device, read from a file once,
 * held for the session and lent to the transition. */
static void mock_load_home(app_t *a)
{
    const char *path = a->opts.home_snapshot;
    if(path == NULL) path = getenv("RA_HOME_SNAPSHOT");
    ra_trans_set_home(NULL);
    if(path == NULL || path[0] == '\0') return;
    FILE *f = fopen(path, "rb");
    if(f == NULL) return;
    uint16_t *px = calloc(1, RA_TR_HOME_BYTES);
    size_t n = px ? fread(px, 1, RA_TR_SNAP_BYTES + 1, f) : 0;
    fclose(f);
    if(n != RA_TR_SNAP_BYTES) {
        free(px);
        app_log(a, "home: %s is not a 240x432 RGB565 picture: wallpaper colour", path);
        return;
    }
    a->home = px;
    ra_trans_set_home(px);
    app_log(a, "home: picture from %s", path);
}

/* F11c: hb_app_request_home. The mock has no RetailOS to go to: the
 * transition parks on Home and gives the Library back after
 * RA_TR_HOME_PARK_MS, as when the stock path declines. */
static int lib_cb_go_home(void *ctx)
{
    app_t *a = (app_t *)ctx;
    a->home_requests++;
    app_log(a, "home: requested (%s)", a->opts.home_refuse ? "refused" : "queued");
    printf("[trace] %-8s 0x%08x 0x%08x\n", "RAHOME", (unsigned)a->home_requests, a->opts.home_refuse ? 0u : 1u);
    return a->opts.home_refuse ? 0 : 1;
}

int app_home_requests(const app_t *app) { return app ? app->home_requests : 0; }
int app_home_loaded(const app_t *app) { return app && app->home != NULL; }
void app_set_home_refuse(app_t *app, int refuse) { if(app) app->opts.home_refuse = refuse ? 1 : 0; }

/* F11: the Library under a left-edge slide (library mode only). */
static lv_obj_t *cb_library_root(void *ctx)
{
    app_t *a = ctx;
    ra_library_t *lib = a && a->library_mode ? a->lib : NULL;
    /* A back swipe snapshots the hidden destination before show(). */
    if (!lib) return NULL;
    ra_library_apply_theme(lib);
    ra_library_apply_fonts(lib);
    return ra_library_root(lib);
}

/* Bookmarks (goals F9): state/<book>.bm next to the .pos file, written
 * whole on each change (a hold or a Contents removal), never per poll. */
static void mock_bookmark_path(const app_t *a, char *out, size_t cap)
{
    copy_str(out, cap, a->state_path);
    size_t n = strlen(out);
    if(n >= 4 && strcmp(out + n - 4, ".pos") == 0) out[n - 4] = '\0';
    n = strlen(out);
    if(n + 4 < cap) memcpy(out + n, ".bm", 4);
}

static void mock_stage_export(app_t *a);

static void cb_bookmarks_changed(void *ctx)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || a->ui == NULL || a->state_path[0] == '\0') return;
    char path[1100], buf[RA_UI_BOOKMARK_FILE_CAP];
    mock_bookmark_path(a, path, sizeof(path));
    int n = ra_ui_bookmarks_format(a->ui, buf, (int)sizeof(buf));
    FILE *f = n > 0 ? fopen(path, "wb") : NULL;
    int ok = 0;
    if(f != NULL) {
        ok = fwrite(buf, 1, (size_t)n, f) == (size_t)n;
        ok = (fclose(f) == 0) && ok;
    }
    app_log(a, "bookmarks: %d saved -> %s %s", ra_ui_bookmark_count(a->ui), path, ok ? "ok" : "FAILED");
    mock_stage_export(a);
    /* Device policy: written at once unless our narration is playing. */
    if(a->backend == NULL || !mock_backend_playing(a->backend)) mock_flush_export(a, "change");
}

/* ---- Search -------------------------------------------------------------- */

static const void *cb_search_index(void *ctx, uint32_t *len)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || a->current_package_dir[0] == '\0') return NULL;
    if(a->sx_buf == NULL) {
        char path[RA_PKG_PATH_CAP + 32];
        snprintf(path, sizeof(path), "%s/search.idx", a->current_package_dir);
        FILE *f = fopen(path, "rb");
        if(f == NULL) return NULL;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if(n > 0 && n <= 1024 * 1024) {
            a->sx_buf = malloc((size_t)n);
            if(a->sx_buf && fread(a->sx_buf, 1, (size_t)n, f) == (size_t)n) a->sx_len = (uint32_t)n;
            else { free(a->sx_buf); a->sx_buf = NULL; }
        }
        fclose(f);
        if(a->sx_buf == NULL) return NULL;
    }
    a->sx_acquires++;
    if(len) *len = a->sx_len;
    return a->sx_buf;
}

static void cb_search_release(void *ctx)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL) return;
    free(a->sx_buf);
    a->sx_buf = NULL;
    a->sx_len = 0;
    free(a->lt_text);
    a->lt_text = NULL;
    a->lt_ch = -1;
    a->sx_releases++;
}

/* Line `line` among chapter ch's non-empty lines. A chapter not cached is
 * read whole (the device has no random access), at most one per tick. */
static int cb_line_text(void *ctx, int ch, int line, char *buf, int cap)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || ch < 0 || ch >= a->manifest.chapter_count || cap <= 0) return -1;
    if(a->lt_text == NULL || a->lt_ch != ch) {
        if(a->lt_reads > 0 && a->lt_read_tick == lv_tick_get()) return 1;   /* one file a tick */
        char path[RA_PKG_PATH_CAP * 2];
        snprintf(path, sizeof(path), "%s/%s", a->current_package_dir, a->manifest.chapters[ch].text);
        FILE *f = fopen(path, "rb");
        if(f == NULL) return -1;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *t = n >= 0 ? malloc((size_t)n + 1) : NULL;
        if(t == NULL || fread(t, 1, (size_t)n, f) != (size_t)n) { free(t); fclose(f); return -1; }
        fclose(f);
        t[n] = '\0';
        free(a->lt_text);
        a->lt_text = t;
        a->lt_ch = ch;
        a->lt_reads++;
        a->lt_read_tick = lv_tick_get();
    }
    return ra_sx_line_of(a->lt_text, line, buf, cap);
}

/* Format the Mac export now (cheap, no I/O). Written at once when nothing
 * plays, else at the next pause, reader close, book open or quit. */
static void mock_stage_export(app_t *a)
{
    if(a == NULL || a->ui == NULL || !a->library_mode) return;
    int n = ra_ui_bookmarks_export(a->ui, a->export_buf, (int)sizeof(a->export_buf));
    if(n <= 0) return;
    snprintf(a->export_path, sizeof(a->export_path), "%s/%s", a->current_package_dir, RA_UI_EXPORT_FILE);
    a->export_len = n;
    a->export_pending = 1;
}

/* Write the staged export (tmp + rename). */
static void mock_flush_export(app_t *a, const char *why)
{
    if(a == NULL || !a->export_pending) return;
    a->export_pending = 0;
    char tmp[RA_PKG_PATH_CAP + 40];
    snprintf(tmp, sizeof(tmp), "%s.tmp", a->export_path);
    FILE *f = fopen(tmp, "wb");
    int ok = 0;
    if(f != NULL) {
        ok = fwrite(a->export_buf, 1, (size_t)a->export_len, f) == (size_t)a->export_len;
        ok = (fclose(f) == 0) && ok;
    }
    ok = ok && rename(tmp, a->export_path) == 0;
    if(ok) a->exports_written++;
    app_log(a, "bookmarks export (%s): %d bytes -> %s %s", why, a->export_len, a->export_path, ok ? "ok" : "FAILED");
}

static void mock_load_bookmarks(app_t *a)
{
    if(a == NULL || a->ui == NULL || a->state_path[0] == '\0') return;
    char path[1100], buf[RA_UI_BOOKMARK_FILE_CAP];
    mock_bookmark_path(a, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if(f == NULL) return;
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    int k = ra_ui_bookmarks_parse(a->ui, buf, (int)n);
    app_log(a, "bookmarks: %d loaded from %s", k, path);
}

/* Book open: bookmarks.txt must match the .bm just loaded (the pending flag
 * does not survive a relaunch on the device). Rewrite it when it differs. */
static void mock_reconcile_export(app_t *a)
{
    if(a == NULL || a->ui == NULL || !a->library_mode) return;
    char path[RA_PKG_PATH_CAP + 32];
    snprintf(path, sizeof(path), "%s/%s", a->current_package_dir, RA_UI_EXPORT_FILE);
    FILE *f = fopen(path, "rb");
    if(f == NULL && ra_ui_bookmark_count(a->ui) == 0) return;
    mock_stage_export(a);
    int same = 0;
    if(f != NULL) {
        char old[RA_UI_EXPORT_CAP + 1];
        size_t n = fread(old, 1, sizeof(old), f);
        fclose(f);
        same = a->export_pending && n == (size_t)a->export_len && memcmp(old, a->export_buf, n) == 0;
    }
    if(same) a->export_pending = 0;
    else mock_flush_export(a, "reconcile on open");
}

/* The local hour for Theme Auto: RA_MOCK_HOUR pins it (goldens), else
 * the host clock. */
static int s_hour_override = -1;   /* app_set_clock_hour */
static int mock_hour(void)
{
    if(s_hour_override >= 0 && s_hour_override <= 23) return s_hour_override;
    const char *e = getenv("RA_MOCK_HOUR");
    if(e && *e) return atoi(e);
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    return tmv.tm_hour;
}

static int cb_clock_hour(void *ctx)
{
    (void)ctx;
    return mock_hour();
}

static void mock_current_settings(const app_t *a, ra_settings_t *s)
{
    *s = a->cfg;
    if(s->theme != RA_THEME_AUTO) s->theme = ra_theme_get();   /* Auto stays the setting */
    s->accent = ra_theme_accent();
    s->figures_on = a->figures_on;
    s->speed = a->speed;
    s->sleep_min = a->sleep_min;
    s->font = ra_font_family_get();
    s->home_x = a->sense.home_x;
}

/* One small write of the whole settings.cfg, only on a user choice. */
static int mock_save_settings(app_t *a)
{
    ra_settings_t s;
    mock_current_settings(a, &s);
    char buf[192];
    int n = ra_settings_write(&s, buf, (int)sizeof(buf));
    FILE *f = n > 0 ? fopen(a->settings_path, "wb") : NULL;
    int ok = 0;
    if(f != NULL) {
        ok = (fwrite(buf, 1, (size_t)n, f) == (size_t)n);
        ok = (fclose(f) == 0) && ok;
    }
    return ok;
}

/* Reader Settings panel: persist, then apply what the host owns. */
static void cb_settings_changed(void *ctx, const ra_settings_t *s, int what)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || s == NULL) return;
    a->cfg = *s;
    a->figures_on = s->figures_on ? 1 : 0;
    a->speed = s->speed;
    a->sleep_min = s->sleep_min;
    if(a->backend) mock_backend_set_speed(a->backend, ra_speed_permille(a->speed));
    if((what == RA_UI_SET_THEME || what == RA_UI_SET_ACCENT) && a->lib_narrating && a->lib) ra_library_apply_theme(a->lib);
    if(what == RA_UI_SET_THEME || what == RA_UI_SET_ACCENT) ra_figure_apply_theme(a->fig);    /* no Settings over a figure: the sweep only */
    if(what == RA_UI_SET_FONT && a->lib_narrating) ra_library_apply_fonts(a->lib);
    if(what == RA_UI_SET_ORIENT) mock_orient_setting(a, s->orientation);
    int ok = mock_save_settings(a);
    app_log(a, "settings: theme=%s figures=%s speed=%d%% sleep=%d (what=%d) -> %s %s",
            ra_theme_name(ra_theme_get()), a->figures_on ? "on" : "off", ra_speed_permille(a->speed) / 10,
            a->sleep_min, what, a->settings_path, ok ? "saved" : "SAVE FAILED");
}

/* ---- Snapshot polling at 10 Hz ------------------------------------------- */

static const char *change_str(uint32_t ch, char *buf, size_t cap)
{
    buf[0] = '\0';
    struct { uint32_t bit; const char *name; } map[] = {
        { RA_CHANGE_CUE, "CUE" }, { RA_CHANGE_HIGHLIGHT, "HIGHLIGHT" },
        { RA_CHANGE_PAGE, "PAGE" }, { RA_CHANGE_FOLLOW, "FOLLOW" },
        { RA_CHANGE_AUDIO, "AUDIO" }, { RA_CHANGE_ENDED, "ENDED" },
    };
    for(size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if(ch & map[i].bit) {
            if(buf[0]) strncat(buf, "|", cap - strlen(buf) - 1);
            strncat(buf, map[i].name, cap - strlen(buf) - 1);
        }
    }
    return buf[0] ? buf : "-";
}

static void book_set_position(mock_book_t *b, int chapter, int32_t ms)
{
    if(ms < 0) ms = 0;
    int pct = b->duration_ms > 0 ? (int)((int64_t)ms * 1000 / b->duration_ms) : 0;
    if(pct > 1000) pct = 1000;
    b->progress = pct;
    b->finished = pct >= 1000;
    b->chapter = chapter;
    b->pos_ms = ms;
    int s = (int)(ms / 1000);
    char tm[16];
    if(s >= 3600) snprintf(tm, sizeof(tm), "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else snprintf(tm, sizeof(tm), "%d:%02d", s / 60, s % 60);
    snprintf(b->meta, sizeof(b->meta), "Ch %d \xC2\xB7 %s \xC2\xB7 %d%%", chapter + 1, tm, (pct + 5) / 10);
}

/* Voice book row: progress over chapters (and declared sentences). */
static void book_set_voice_position(mock_book_t *b, const ra_manifest_t *m, int chapter, int32_t sentence)
{
    if(chapter < 0 || m->chapter_count <= 0) return;
    int n = m->chapters[chapter].sentences;
    if(n <= 0) {
        /* Undeclared: one sentence per non-empty line, as the reader loads it. */
        char path[1400];
        snprintf(path, sizeof(path), "%s/%s", b->package_dir, m->chapters[chapter].text);
        FILE *f = fopen(path, "r");
        char line[1024];
        n = 0;
        while(f && fgets(line, sizeof(line), f))
            if(line[0] != '\n' && line[0] != '\r' && line[0] != '\0') n++;
        if(f) fclose(f);
    }
    int64_t p = (int64_t)chapter * 1000 + (n > 0 && sentence > 0 ? (int64_t)sentence * 1000 / n : 0);
    int pct = (int)(p / m->chapter_count);
    b->progress = pct > 999 ? 999 : pct;
    b->finished = 0;
    b->chapter = chapter;
    b->pos_ms = sentence;
    b->meta[0] = '\0';                  /* the row says "iPod voice · N%" */
}

int app_poll_now(app_t *app)
{
    if(app == NULL || app->ui == NULL || app->backend == NULL) return -1;
    if(app->manifest.vocalizer) return 0;   /* voc_tick pushes speech state */

    ra_media_t m;
    memset(&m, 0, sizeof(m));
    if(app->player.snapshot(app->player.ctx, &m) != RA_PLAYER_OK) return -1;
    app->last_media = m;

    uint32_t ch = ra_ui_update(app->ui, m.audio_id, m.position_ms, m.playing);
    app->last_change = ch;
    app->poll_count++;
    if(app->lib_narrating && app->current_book >= 0 && app->current_book < app->book_count) {
        mock_book_t *b = &app->books[app->current_book];
        int end = b->duration_ms > 0 && m.position_ms >= b->duration_ms;
        if((end && !b->finished) || m.position_ms < b->pos_ms ||
           m.position_ms - b->pos_ms >= 5000 || b->chapter != app->chapter_index) {
            book_set_position(b, app->chapter_index, m.position_ms);
            app_save_position(app, end ? "end" : "auto");
        }
        ra_library_update_playback(app->lib);
    }

    /* Log state transitions (not every tick): useful in the interactive log. */
    if(ch & RA_CHANGE_AUDIO) {
        const ra_state_t *st = app_state(app);
        if(!st->audio_ok) {
            app_log(app, "WARNING wrong audio: MOCK reports audio_id='%s' but chapter '%s' expects '%s' -> follow off, highlight cleared",
                    m.audio_id, st->chapter ? st->chapter->id : "?",
                    st->chapter ? st->chapter->audio_id : "?");
        }
        else {
            app_log(app, "audio identity matches again: audio_id='%s'", m.audio_id);
        }
    }
    if(ch & (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW | RA_CHANGE_ENDED)) {
        const ra_state_t *st = app_state(app);
        char bits[96];
        app_log(app, "state change [%s]: page=%d/%d follow=%d active_sentence=%d media_ms=%d%s",
                change_str(ch, bits, sizeof(bits)), (int)st->page + 1,
                st->chapter ? st->chapter->page_count : 0, (int)st->follow,
                (int)st->active_sentence, (int)st->media_ms,
                st->chapter_ended ? " (chapter ended)" : "");
    }
    return 0;
}

static void poll_timer_cb(lv_timer_t *t)
{
    app_t *app = (app_t *)lv_timer_get_user_data(t);
    if(app != NULL) app_poll_now(app);
}

/* ---- F7 physical keys (synthetic) ------------------------------------------- */

/* Text cue start nearest after (dir > 0) or before (dir < 0) the active one;
 * back restarts the current sentence after 2 s (device ra_key_step rule). */
static int32_t key_target(const ra_chapter_t *ch, int32_t pos, int dir)
{
    int active = ra_cue_at(ch, pos);
    if(active >= 0 && ch->cues[active].kind != RA_CUE_TEXT) active = -1;
    if(dir < 0 && active >= 0 && pos - (int32_t)ch->cues[active].start_ms > 2000)
        return (int32_t)ch->cues[active].start_ms;
    int i = active >= 0 ? active + dir : (dir > 0 ? 0 : ch->cue_count - 1);
    for(; i >= 0 && i < ch->cue_count; i += dir) {
        const ra_cue_t *q = ch->cues + i;
        if(q->kind != RA_CUE_TEXT) continue;
        if(active < 0 && (dir > 0 ? (int32_t)q->start_ms <= pos : (int32_t)q->start_ms >= pos)) continue;
        return (int32_t)q->start_ms;
    }
    return -1;
}

int app_key_press(app_t *app, int code, int low_lead)
{
    if(app == NULL || app->ui == NULL || app->backend == NULL) return -1;
    const ra_state_t *s = ra_ui_state(app->ui);
    (void)low_lead;
    if(s == NULL || s->chapter == NULL) return -1;
    if(app->manifest.vocalizer) {
        /* The device's key_frame for a voice book: toggle, or move one
         * sentence in this chapter. */
        if(code == APP_KEY_TOGGLE) {
            int speaking = app->voc_state == APP_SAY_PLAYING || app->voc_state == APP_SAY_PREPARING;
            voc_set_playing(app, !speaking);
            app_log(app, "key: play/pause -> %s (voice)", speaking ? "pause" : "play");
            return speaking ? APP_KEY_ACT_PAUSE : APP_KEY_ACT_PLAY;
        }
        int target = app->voc_index + (code == APP_KEY_NEXT ? 1 : -1);
        if(target < 0 || target >= app->loaded->sentence_count) {
            ra_ui_set_notice(app->ui, target < 0 ? "First sentence" : "Last sentence");
            return APP_KEY_ACT_UNAVAILABLE;
        }
        voc_start(app, target);
        return code == APP_KEY_NEXT ? APP_KEY_ACT_NEXT : APP_KEY_ACT_PREV;
    }
    if(!s->audio_ok) {
        ra_ui_set_notice(app->ui, s->has_audio ? RA_UI_ERR_WRONG_AUDIO : "Audio not linked");
        return APP_KEY_ACT_UNAVAILABLE;
    }
    if(code == APP_KEY_TOGGLE) {
        int playing = mock_backend_playing(app->backend);
        int action = playing ? APP_KEY_ACT_PAUSE : APP_KEY_ACT_PLAY;
        cb_set_playing(app, !playing);
        if(playing) cb_save_position(app, "pause");
        app_log(app, "key: play/pause -> %s", playing ? "pause" : "play");
        return action;
    }
    int dir = code == APP_KEY_NEXT ? 1 : -1;
    int32_t target = app->loaded ? key_target(&app->loaded->ch, mock_backend_position(app->backend), dir) : -1;
    if(target < 0) {
        ra_ui_set_notice(app->ui, dir > 0 ? "The end" : "Start of book");
        return APP_KEY_ACT_UNAVAILABLE;
    }
    int action = dir > 0 ? APP_KEY_ACT_NEXT : APP_KEY_ACT_PREV;
    cb_seek(app, target);
    ra_ui_follow(app->ui);
    app_log(app, "key: %s sentence -> %d ms", dir > 0 ? "next" : "previous", (int)target);
    return action;
}

/* Restyle every live tree for the current palette (a Theme Auto crossing,
 * app_choose_setting from a screen without its own path). */
static void mock_apply_theme_all(app_t *a)
{
    if(a->lib_set) ra_setpanel_apply_theme(a->lib_set);
    if(a->lib) ra_library_apply_theme(a->lib);
    if(a->ui) ra_ui_apply_theme(a->ui);
    if(a->fig) ra_figure_apply_theme(a->fig);
}

/* Theme Auto: Dark from 20:00 to 07:00 by the clock (ra_theme_resolve).
 * A crossing waits for a screen that restyles in place: not over Search
 * or a figure (built in one palette), not during a slide or under a
 * finger; app_tick tries again every frame until it lands. */
static void mock_theme_clock(app_t *a)
{
    if(a == NULL) return;
    a->auto_pending = 0;
    if(a->cfg.theme != RA_THEME_AUTO) return;
    int shown = ra_theme_resolve(RA_THEME_AUTO, mock_hour());
    if(shown == ra_theme_get()) return;
    if(a->fig != NULL || motion_busy(a) || (a->ui && ra_ui_search(a->ui))) {
        a->auto_pending = 1;
        return;
    }
    ra_theme_set(shown);
    mock_apply_theme_all(a);
    app_log(a, "theme auto: %s at %02d:00", ra_theme_name(shown), mock_hour());
}

void app_tick(app_t *app, uint32_t elapsed_ms)
{
    if(app != NULL && app->key_pending) {
        int code = app->key_pending;
        app->key_pending = 0;
        app_key_press(app, code, 0);
    }
    if(app != NULL && app->fig != NULL && app->fig_key_pinch != 0) {
        /* Simulated pinch: two contacts 60 px apart around the pointer
         * spread to 90 px (or squeeze to 40 px). */
        int dir = app->fig_key_pinch;
        app->fig_key_pinch = 0;
        int cx = app->fig_key_x, cy = app->fig_key_y;
        if(cx < 40 || cx > 200 || cy < 60 || cy > 360) { cx = 120; cy = 212; }
        int d1 = dir > 0 ? 45 : 20;
        ra_figure_pinch(app->fig, RA_FIG_PINCH_BEGIN, cx - 30, cy, cx + 30, cy);
        ra_figure_pinch(app->fig, RA_FIG_PINCH_END, cx - d1, cy, cx + d1, cy);
        app_log(app, "figure: simulated pinch %s at (%d,%d) -> zoom %d", dir > 0 ? "out" : "in", cx, cy,
                ra_figure_zoom(app->fig));
    }
    if(app != NULL && app->disp != NULL) mock_orient_frame(app);
    if(app != NULL) {
        /* Theme Auto follows the clock while the app runs: a look every 30 s
         * (as the device's frame hook), a restyle only when it crosses. */
        app->clock_acc += elapsed_ms;
        if(app->clock_acc >= 30000u || app->auto_pending) {
            app->clock_acc = 0;
            mock_theme_clock(app);
        }
    }
    if(app == NULL || app->backend == NULL) return;
    if(app->manifest.vocalizer) { voc_tick(app, elapsed_ms); return; }
    if(app->player.tick) app->player.tick(app->player.ctx, elapsed_ms);
}

/* ---- Persistence ---------------------------------------------------------- */

int app_save_position(app_t *app, const char *reason)
{
    if(app == NULL || app->ui == NULL) return -1;
    if(reason == NULL) reason = "save";
    if(app->manifest.vocalizer) {
        /* Like the device (save_voice_position): the sentence index where
         * media time would be, no text id; the chapter's own audio id ("")
         * so the restore check accepts it. */
        if(app->chapter_index < 0 || app->chapter_index >= app->manifest.chapter_count) return -1;
        ra_saved_pos_t vp;
        memset(&vp, 0, sizeof(vp));
        copy_str(vp.book_id, sizeof(vp.book_id), app->manifest.book_id);
        copy_str(vp.chapter_id, sizeof(vp.chapter_id), app->manifest.chapters[app->chapter_index].id);
        copy_str(vp.audio_id, sizeof(vp.audio_id), app->manifest.chapters[app->chapter_index].audio_id);
        int n = app->loaded ? app->loaded->sentence_count : 0;
        vp.media_ms = app->voc_at < 0 ? 0 : (n > 0 && app->voc_at >= n ? n - 1 : app->voc_at);
        int vrc = ra_state_save(app->state_path, &vp);
        app->saved = vp;
        app->saved_loaded = (vrc == 0);
        app_log(app, "state save [%s] %s: voice book=%s chapter=%s sentence=%d -> %s", reason,
                vrc == 0 ? "ok" : "FAILED", vp.book_id, vp.chapter_id, (int)vp.media_ms, app->state_path);
        return vrc;
    }

    ra_position_t pos;
    memset(&pos, 0, sizeof(pos));
    if(ra_state_position(ra_ui_state(app->ui), &pos) != 0) return -1;

    ra_saved_pos_t sp;
    memset(&sp, 0, sizeof(sp));
    copy_str(sp.book_id, sizeof(sp.book_id), app->manifest.book_id);
    copy_str(sp.chapter_id, sizeof(sp.chapter_id), pos.chapter_id);
    copy_str(sp.text_id, sizeof(sp.text_id), pos.has_text ? pos.text_id : "");
    /* Record the audio id the MOCK backend was actually reporting; restore
     * only accepts the file when it equals the chapter's manifest audio id. */
    copy_str(sp.audio_id, sizeof(sp.audio_id),
             app->last_media.audio_id[0] ? app->last_media.audio_id : "");
    if(sp.audio_id[0] == '\0' && app->chapter_index >= 0 &&
       app->chapter_index < app->manifest.chapter_count) {
        copy_str(sp.audio_id, sizeof(sp.audio_id),
                 app->manifest.chapters[app->chapter_index].audio_id);
    }
    sp.media_ms = pos.media_ms;
    if(pos.has_text && app->loaded != NULL) {
        int si = ra_chapter_find_sentence(&app->loaded->ch, pos.text_id);
        const char *t = (si >= 0 && si < app->loaded->ch.sentence_count) ? app->loaded->texts[si] : NULL;
        if(t != NULL) {
            size_t n = 0, cap = sizeof(sp.snippet) - 4;    /* 64 bytes, on a UTF-8 boundary */
            while(t[n] && n < cap && t[n] != '\n') n++;
            while(n > 0 && t[n] && ((unsigned char)t[n] & 0xC0) == 0x80) n--;
            memcpy(sp.snippet, t, n);
            sp.snippet[n] = '\0';
        }
    }

    int rc = ra_state_save(app->state_path, &sp);
    app->saved = sp;
    app->saved_loaded = (rc == 0);
    if(app->chapter_index >= 0 && app->chapter_index < RA_PKG_MAX_CHAPTERS) {
        app->chapter_pos[app->chapter_index] = pos.media_ms;
    }
    app_log(app, "state save [%s] %s: book=%s chapter=%s text=%s audio=%s media_ms=%d -> %s",
            reason, rc == 0 ? "ok" : "FAILED", sp.book_id, sp.chapter_id,
            sp.text_id[0] ? sp.text_id : "(gap)", sp.audio_id, (int)sp.media_ms,
            app->state_path);
    return rc;
}

/* ---- Creation / reader lifecycle ---------------------------------------- */

static void fig_close_now(app_t *a);

static void mock_destroy_reader(app_t *a)
{
    if(a == NULL) return;
    voc_stop(a);
    if(a->fig != NULL && lv_is_initialized()) fig_close_now(a);
    if(a->poll_timer == NULL) {
        /* keep poll timer; it is owned by the app */
    }
    if(a->ui != NULL) {
        ra_ui_destroy(a->ui);
        a->ui = NULL;
    }
    if(a->backend != NULL) {
        mock_backend_destroy(a->backend);
        a->backend = NULL;
    }
    if(a->loaded != NULL) {
        ra_chapter_unload(a->loaded);
        free(a->loaded);
        a->loaded = NULL;
    }
    memset(&a->player, 0, sizeof(a->player));
    memset(&a->last_media, 0, sizeof(a->last_media));
    a->last_change = 0;
}

static int mock_title_cmp(const char *x, const char *y)
{
    for(;; x++, y++) {
        int cx = *x, cy = *y;
        if(cx >= 'A' && cx <= 'Z') cx += 32;
        if(cy >= 'A' && cy <= 'Z') cy += 32;
        if(cx != cy) return cx - cy;
        if(!cx) return 0;
    }
}

static void mock_free_book_covers(app_t *a)
{
    for(int i = 0; i < APP_MAX_BOOKS; i++) {
        if(a->books[i].cover_thumb_px) { free(a->books[i].cover_thumb_px); a->books[i].cover_thumb_px = NULL; }
        if(a->books[i].cover_hero_px) { free(a->books[i].cover_hero_px); a->books[i].cover_hero_px = NULL; }
        a->books[i].has_cover_thumb = 0;
        a->books[i].has_cover_hero = 0;
    }
}

static int mock_load_cover_img(const char *pkg, const char *rel, int w, int h,
                               lv_image_dsc_t *dsc, uint8_t **px_out)
{
    if(!pkg || !rel || !rel[0] || w <= 0 || h <= 0) return 0;
    char path[RA_PKG_PATH_CAP * 2];
    snprintf(path, sizeof(path), "%s/%s", pkg, rel);
    FILE *f = fopen(path, "rb");
    if(f == NULL) return 0;
    size_t need = (size_t)w * (size_t)h * 2u;
    uint8_t *px = (uint8_t *)malloc(need);
    if(px == NULL) { fclose(f); return 0; }
    size_t got = fread(px, 1, need, f);
    fclose(f);
    if(got != need) { free(px); return 0; }
    memset(dsc, 0, sizeof(*dsc));
    dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc->header.cf = LV_COLOR_FORMAT_RGB565;
    dsc->header.flags = 0;
    dsc->header.w = (uint32_t)w;
    dsc->header.h = (uint32_t)h;
    dsc->header.stride = (uint32_t)(w * 2);
    dsc->data_size = (uint32_t)need;
    dsc->data = px;
    *px_out = px;
    return 1;
}

static void mock_scan_library(app_t *a)
{
    mock_free_book_covers(a);
    a->book_count = 0;
    DIR *d = opendir(a->library_dir);
    if(d == NULL) return;
    struct dirent *de;
    while((de = readdir(d)) != NULL && a->book_count < APP_MAX_BOOKS) {
        const char *name = de->d_name;
        if(name[0] == '.') continue;
        char pkg[RA_PKG_PATH_CAP];
        snprintf(pkg, sizeof(pkg), "%s/%s", a->library_dir, name);
        struct stat st;
        if(stat(pkg, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        char mp[RA_PKG_PATH_CAP + 32];
        snprintf(mp, sizeof(mp), "%s/manifest.json", pkg);
        if(access(mp, R_OK) != 0) continue;
        mock_book_t *b = &a->books[a->book_count];
        memset(b, 0, sizeof(*b));
        copy_str(b->package_dir, sizeof(b->package_dir), pkg);
        ra_manifest_t m;
        char e[256];
        if(ra_manifest_load(pkg, &m, e, sizeof(e)) == 0) {
            copy_str(b->book_id, sizeof(b->book_id), m.book_id);
            copy_str(b->title, sizeof(b->title), m.title);
            copy_str(b->author, sizeof(b->author), m.author);
            b->chapter_count = m.chapter_count;
            b->vocalizer = m.vocalizer;
            b->duration_ms = 0;
            for(int i = 0; i < m.audio_count; i++)
                if(m.audios[i].duration_ms) { b->duration_ms = (int32_t)m.audios[i].duration_ms; break; }
            if(b->duration_ms <= 0 && m.chapter_count > 0)
                b->duration_ms = (int32_t)m.chapters[m.chapter_count - 1].end_ms;
            if(a->state_dir[0])
                snprintf(b->state_path, sizeof(b->state_path), "%s/%s.pos", a->state_dir, b->book_id);
            else
                ra_state_default_path(&m, NULL, b->state_path, sizeof(b->state_path));
            b->progress = -1;
            b->chapter = -1;
            if(m.cover.present) {
                b->has_cover_thumb = mock_load_cover_img(pkg, m.cover.thumb, m.cover.thumb_width,
                                                         m.cover.thumb_height, &b->cover_thumb_dsc,
                                                         &b->cover_thumb_px);
                b->has_cover_hero = mock_load_cover_img(pkg, m.cover.hero, m.cover.width,
                                                        m.cover.height, &b->cover_hero_dsc,
                                                        &b->cover_hero_px);
            }
            ra_saved_pos_t sp;
            if(ra_state_load(b->state_path, &sp) == 0 && strcmp(sp.book_id, b->book_id) == 0) {
                int sci = ra_manifest_find_chapter(&m, sp.chapter_id);
                if(m.vocalizer) book_set_voice_position(b, &m, sci, sp.media_ms);
                else book_set_position(b, sci, sp.media_ms);
                copy_str(b->snippet, sizeof(b->snippet), sp.snippet);
                struct stat stt;
                if(stat(b->state_path, &stt) == 0) b->saved_mtime = (long)stt.st_mtime;
            }
        }
        else {
            b->broken = 1;
            copy_str(b->book_id, sizeof(b->book_id), name);
            copy_str(b->title, sizeof(b->title), name);
            copy_str(b->author, sizeof(b->author), "Can't open");
            b->progress = -1;
        }
        a->book_count++;
    }
    closedir(d);
    for(int i = 1; i < a->book_count; i++) {
        mock_book_t k = a->books[i];
        int j = i - 1;
        while(j >= 0 && mock_title_cmp(a->books[j].title, k.title) > 0) {
            a->books[j + 1] = a->books[j];
            j--;
        }
        a->books[j + 1] = k;
    }
}

static int lib_cb_count(void *ctx) { return ((app_t *)ctx)->book_count; }
static const char *lib_cb_id(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    return (a && i >= 0 && i < a->book_count) ? a->books[i].book_id : "";
}
static const char *lib_cb_title(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    return (a && i >= 0 && i < a->book_count) ? a->books[i].title : "";
}
static const char *lib_cb_author(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    return (a && i >= 0 && i < a->book_count) ? a->books[i].author : "";
}
static int lib_cb_progress(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    return (a && i >= 0 && i < a->book_count) ? a->books[i].progress : -1;
}
static int lib_cb_state(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    if(!a || i < 0 || i >= a->book_count) return RA_LIB_STATE_BROKEN;
    if(a->books[i].broken) return RA_LIB_STATE_BROKEN;
    if(a->books[i].finished) return RA_LIB_STATE_FINISHED;
    if(a->books[i].pos_ms > 0 || a->books[i].progress > 0) return RA_LIB_STATE_READING;
    return RA_LIB_STATE_NEW;
}
static const char *lib_cb_meta(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    if(!a || i < 0 || i >= a->book_count) return NULL;
    mock_book_t *b = &a->books[i];
    return (!b->broken && !b->finished && b->pos_ms > 0 && b->meta[0]) ? b->meta : NULL;
}
static int lib_cb_voice(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    return a && i >= 0 && i < a->book_count && a->books[i].vocalizer;
}
static const char *lib_cb_snippet(void *ctx, int i)
{
    app_t *a = (app_t *)ctx;
    return (a && i >= 0 && i < a->book_count) ? a->books[i].snippet : NULL;
}
/* The newest state file is the last-read book (F9). */
static int lib_cb_last_read(void *ctx)
{
    app_t *a = (app_t *)ctx;
    int best = -1;
    long t = 0;
    for(int i = 0; a && i < a->book_count; i++)
        if(a->books[i].saved_mtime > t) { t = a->books[i].saved_mtime; best = i; }
    return best;
}
/* Now reading: the hidden reader keeps the book loaded (narrating). */
static int lib_cb_now_reading(void *ctx, int *chapter, int *playing)
{
    app_t *a = (app_t *)ctx;
    if(!a || !a->lib_narrating || a->ui == NULL || a->current_book < 0 ||
       a->current_book >= a->book_count || a->books[a->current_book].finished) return -1;
    if(chapter) *chapter = a->chapter_index;
    if(playing) *playing = a->backend ? mock_backend_playing(a->backend) : 0;
    return a->current_book;
}
static void lib_cb_resume(void *ctx)
{
    app_t *a = (app_t *)ctx;
    if(a && a->current_book >= 0) app_open_library_book(a, a->current_book);
}
static const lv_image_dsc_t *lib_cb_cover(void *ctx, int i, int hero)
{
    app_t *a = (app_t *)ctx;
    if(!a || i < 0 || i >= a->book_count) return NULL;
    if(hero) return a->books[i].has_cover_hero ? &a->books[i].cover_hero_dsc : NULL;
    return a->books[i].has_cover_thumb ? &a->books[i].cover_thumb_dsc : NULL;
}
static void lib_cb_open(void *ctx, int i) { app_open_library_book((app_t *)ctx, i); }
static void lib_cb_status(void *ctx, const char *text)
{
    app_t *a = (app_t *)ctx;
    if(a) app_log(a, "library: %s", text);
}

/* ---- F2 figure viewer (on-demand load, heap guard, free on close) ------- */

static void fig_free_buf(app_t *a, uint8_t **p, size_t bytes)
{
    if(*p != NULL) {
        free(*p);
        *p = NULL;
        a->fig_live_bytes -= bytes;
    }
}

static void fig_stop_load(app_t *a)
{
    if(a->fig_timer) lv_timer_pause(a->fig_timer);
    if(a->fig_f) { fclose(a->fig_f); a->fig_f = NULL; }
    fig_free_buf(a, &a->fig_load_px, a->fig_need);
    a->fig_need = a->fig_got = 0;
}

static void fig_timer_cb(lv_timer_t *t)
{
    app_t *a = (app_t *)lv_timer_get_user_data(t);
    if(a == NULL || a->fig_f == NULL || a->fig_load_px == NULL) return;
    if(!ra_figure_pace(&a->fig_pace, a->fig, a->fig_frame_work_us, 0)) return;
    size_t want = a->fig_need - a->fig_got;
    if(want > MOCK_FIG_CHUNK) want = MOCK_FIG_CHUNK;
    size_t got = fread(a->fig_load_px + a->fig_got, 1, want, a->fig_f);
    if((int)got > a->fig_max_read) a->fig_max_read = (int)got;
    a->fig_got += got;
    if(got == 0 && a->fig_got < a->fig_need) {
        app_log(a, "figure: short read %zu/%zu", a->fig_got, a->fig_need);
        int detail = a->fig_load_detail;
        fig_stop_load(a);
        if(!detail && a->fig) ra_figure_set_message(a->fig, "Could not read this figure");
        if(!detail && a->ui) ra_ui_figure_ready(a->ui);
        return;
    }
    if(a->fig_got < a->fig_need) return;
    fclose(a->fig_f);
    a->fig_f = NULL;
    lv_timer_pause(a->fig_timer);
    if(a->fig_load_detail) {
        /* Swap to the detail copy, then free the base pixels. */
        lv_image_dsc_t *d = &a->fig_detail_dsc;
        memset(d, 0, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_RGB565;
        d->header.w = (uint32_t)a->fig_meta.w2;
        d->header.h = (uint32_t)a->fig_meta.h2;
        d->header.stride = (uint32_t)a->fig_meta.w2 * 2u;
        d->data = a->fig_load_px;
        d->data_size = (uint32_t)a->fig_need;
        ra_figure_set_image(a->fig, d);       /* viewer drops the base image first */
        fig_free_buf(a, &a->fig_px, a->fig_px_bytes);
        a->fig_px = a->fig_load_px;
        a->fig_px_bytes = a->fig_need;
        a->fig_load_px = NULL;
        a->fig_detail_loads++;
        app_log(a, "figure: detail %dx%d loaded (%zu B, live %zu B)", a->fig_meta.w2, a->fig_meta.h2,
                a->fig_need, a->fig_live_bytes);
    }
    else {
        lv_image_dsc_t *d = &a->fig_dsc;
        memset(d, 0, sizeof(*d));
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_RGB565;
        d->header.w = (uint32_t)a->fig_meta.w;
        d->header.h = (uint32_t)a->fig_meta.h;
        d->header.stride = (uint32_t)a->fig_meta.w * 2u;
        d->data = a->fig_load_px;
        d->data_size = (uint32_t)a->fig_need;
        a->fig_px = a->fig_load_px;
        a->fig_px_bytes = a->fig_need;
        a->fig_load_px = NULL;
        ra_figure_set_image(a->fig, d);
        if(a->ui) ra_ui_figure_ready(a->ui);     /* a zoom from the row plays now, figure and all */
        app_log(a, "figure: %s %dx%d loaded (%zu B in %d-byte reads, live %zu B)", a->fig_meta.file,
                a->fig_meta.w, a->fig_meta.h, a->fig_need, MOCK_FIG_CHUNK, a->fig_live_bytes);
    }
    a->fig_need = a->fig_got = 0;
}

/* Inline images (ui/ra_inline.h): one small file per timer tick, never while
 * a figure is streaming, the way the device pumps them through its paced
 * figure reader. */
static void inl_timer_cb(lv_timer_t *t)
{
    app_t *a = (app_t *)lv_timer_get_user_data(t);
    if(a == NULL || a->ui == NULL || a->loaded == NULL || a->fig_f != NULL) return;
    ra_inline_view_t *v = ra_ui_inline(a->ui);
    const ra_inline_img_t *im = NULL;
    int k = ra_inline_wanted(v, &im);
    if(k < 0 || im == NULL) return;
    char path[RA_PKG_PATH_CAP + 512];
    snprintf(path, sizeof(path), "%s/%s", a->current_package_dir, im->file);
    static uint8_t buf[RA_INLINE_MAX_BYTES];
    uint32_t want = ra_inline_packed_bytes(im);
    FILE *f = want <= sizeof(buf) ? fopen(path, "rb") : NULL;
    size_t got = f ? fread(buf, 1, want, f) : 0;
    if(f) fclose(f);
    if(ra_inline_deliver(v, k, buf, (uint32_t)got) != 0) {
        ra_inline_fail(v, k);
        app_log(a, "inline: %s could not be loaded (%zu/%u bytes)", im->file, got, (unsigned)want);
        return;
    }
    a->inl_loads++;
}

/* Start a chunked load of rel (w x h RGB565). 0 = started, -1 = refused. */
static int fig_start_load(app_t *a, const char *rel, int w, int h, int detail)
{
    size_t need = (size_t)w * (size_t)h * 2u;
    /* Stand-in for hb_os_heap_largest(): the configured block minus what
     * the figure path already holds. */
    uint32_t largest = a->fig_heap_largest > a->fig_live_bytes ? a->fig_heap_largest - (uint32_t)a->fig_live_bytes : 0;
    if(largest < need + MOCK_FIG_RESERVE) {
        a->fig_refused++;
        app_log(a, "figure: refused %s (%zu B + reserve > largest %u B)", rel, need, largest);
        return -1;
    }
    char path[RA_PKG_PATH_CAP * 2 + 8];
    snprintf(path, sizeof(path), "%s/%s", a->fig_pkg, rel);
    FILE *f = fopen(path, "rb");
    if(f == NULL) {
        app_log(a, "figure: cannot open %s", path);
        return -2;
    }
    a->fig_load_px = (uint8_t *)malloc(need);
    if(a->fig_load_px == NULL) { fclose(f); return -1; }
    a->fig_live_bytes += need;
    a->fig_f = f;
    a->fig_need = need;
    a->fig_got = 0;
    a->fig_load_detail = detail;
    ra_figure_pace_reset(&a->fig_pace, a->fig);
    if(a->fig_timer == NULL) a->fig_timer = lv_timer_create(fig_timer_cb, 10, a);
    lv_timer_resume(a->fig_timer);
    return 0;
}

static void fig_close_now(app_t *a)
{
    if(a->fig == NULL) return;
    if(a->ui) ra_ui_figure_cancel(a->ui);
    fig_stop_load(a);
    ra_figure_destroy(a->fig);          /* drops the image before its pixels go */
    a->fig = NULL;
    fig_free_buf(a, &a->fig_px, a->fig_px_bytes);
    a->fig_px_bytes = 0;
    memset(&a->fig_dsc, 0, sizeof(a->fig_dsc));
    memset(&a->fig_detail_dsc, 0, sizeof(a->fig_detail_dsc));
    a->fig_frees++;
    if(a->ui) lv_obj_remove_flag(ra_ui_root(a->ui), LV_OBJ_FLAG_HIDDEN);
    app_log(a, "figure: closed, pixels freed (live %zu B)", a->fig_live_bytes);
}

static int fig_close_sw(void *p)
{
    app_t *a = (app_t *)p;
    int had = a->fig != NULL;
    fig_close_now(a);
    return had;
}

/* F11b: Back zooms the viewer into its row (or slides it off). */
static void fig_close_async(void *p)
{
    app_t *a = (app_t *)p;
    if(a->fig == NULL) return;
    ra_ui_close_figure(a->ui, fig_close_sw, a);
}

static void fig_cb_close(void *ctx)
{
    /* Called from the Back button's own event: delete the viewer later. */
    lv_async_call(fig_close_async, ctx);
}

static void fig_cb_want_detail(void *ctx)
{
    app_t *a = (app_t *)ctx;
    if(a->fig == NULL || a->fig_meta.file2x[0] == '\0' || a->fig_f != NULL) return;
    if(fig_start_load(a, a->fig_meta.file2x, a->fig_meta.w2, a->fig_meta.h2, 1) != 0)
        app_log(a, "figure: keeping the base copy (LVGL scales it)");
}

/* Body-sized view buffer for zoomed drawing, behind the same heap guard. */
static void *fig_cb_view_alloc(void *ctx, uint32_t bytes)
{
    app_t *a = (app_t *)ctx;
    uint32_t largest = a->fig_heap_largest > a->fig_live_bytes ? a->fig_heap_largest - (uint32_t)a->fig_live_bytes : 0;
    if(largest < bytes + MOCK_FIG_RESERVE) {
        a->fig_refused++;
        app_log(a, "figure: refused view buffer (%u B + reserve > largest %u B)", bytes, largest);
        return NULL;
    }
    void *p = malloc(bytes);
    if(p != NULL) {
        a->fig_live_bytes += bytes;
        a->fig_view_bytes = bytes;
    }
    return p;
}

static void fig_cb_view_free(void *ctx, void *p)
{
    app_t *a = (app_t *)ctx;
    if(p == NULL) return;
    free(p);
    a->fig_live_bytes -= a->fig_view_bytes;
    a->fig_view_bytes = 0;
}

static void fig_cb_status(void *ctx, const char *text)
{
    app_log((app_t *)ctx, "figure ui: %s", text);
}

/* Open the viewer on meta, titled "Figure number". */
static void open_figure_meta(app_t *a, const ra_figure_meta_t *meta, int number, int slot, int sentence)
{
    mock_apply_layout(a, RA_LAYOUT_PORTRAIT);   /* F13: the viewer is portrait only */
    if(a->fig != NULL) fig_close_now(a);
    a->fig_slot = slot;
    a->fig_meta = *meta;
    copy_str(a->fig_pkg, sizeof(a->fig_pkg), a->current_package_dir);
    ra_figure_cbs_t fc;
    memset(&fc, 0, sizeof(fc));
    fc.ctx = a;
    fc.close = fig_cb_close;
    fc.want_detail = fig_cb_want_detail;
    fc.status = fig_cb_status;
    fc.view_alloc = fig_cb_view_alloc;
    fc.view_free = fig_cb_view_free;
    a->fig = ra_figure_create(lv_screen_active(), &fc, a->fig_meta.w, a->fig_meta.h);
    if(a->fig == NULL) return;
    a->fig_opens++;
    {
        char ft[24];
        snprintf(ft, sizeof(ft), "Figure %d", number > 0 ? number : slot + 1);
        ra_figure_set_title(a->fig, ft, a->ui ? ra_ui_state(a->ui)->playing : 0);
    }
    /* The opaque viewer covers the reader; hiding the reader keeps its 10 Hz
     * label updates from invalidating (and redrawing) the figure. A zoom
     * from a figure row keeps the viewer hidden until the figure is in
     * (ra_ui_figure_ready below), then the zoom hides the reader. */
    if(a->ui && !ra_ui_figure_defer(a->ui, ra_figure_root(a->fig))) lv_obj_add_flag(ra_ui_root(a->ui), LV_OBJ_FLAG_HIDDEN);
    app_log(a, "figure: open slot %d (sentence %d) %s %dx%d%s", slot, sentence, a->fig_meta.file,
            a->fig_meta.w, a->fig_meta.h, a->fig_meta.file2x[0] ? " (+detail)" : "");
    int rc = fig_start_load(a, a->fig_meta.file, a->fig_meta.w, a->fig_meta.h, 0);
    if(rc == -1) ra_figure_set_message(a->fig, "Not enough memory for this figure");
    else if(rc != 0) ra_figure_set_message(a->fig, "Could not read this figure");
    if(rc != 0 && a->ui) ra_ui_figure_ready(a->ui);      /* the message is what it shows */
}

static void cb_open_figure(void *ctx, int slot, int sentence)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || a->loaded == NULL || slot < 0 || slot >= a->loaded->fig_count) return;
    const char *t = sentence >= 0 && sentence < a->loaded->sentence_count ? a->loaded->texts[sentence] : NULL;
    int number = (t && strncmp(t, "[Figure ", 8) == 0) ? atoi(t + 8) : 0;
    open_figure_meta(a, &a->loaded->figs[slot], number, slot, sentence);
}

/* Contents Figures section: the whole book's list. */
static int cb_figure_count(void *ctx)
{
    app_t *a = (app_t *)ctx;
    return a ? a->book_fig_count : 0;
}

static int cb_figure_info(void *ctx, int index, ra_ui_figure_info_t *out)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || out == NULL || index < 0 || index >= a->book_fig_count) return -1;
    const ra_book_figure_t *bf = &a->book_figs[index];
    out->chapter = bf->chapter;
    out->number = bf->number;
    copy_str(out->caption, sizeof(out->caption), bf->caption);
    return 0;
}

static void cb_open_book_figure(void *ctx, int index)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL || index < 0 || index >= a->book_fig_count) return;
    const ra_book_figure_t *bf = &a->book_figs[index];
    app_log(a, "figure: from Contents, figure %d (chapter %d)", bf->number, bf->chapter + 1);
    open_figure_meta(a, &bf->meta, bf->number, index, -1);
}

static ra_ui_callbacks_t make_callbacks(app_t *a)
{
    ra_ui_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.ctx = a;
    cbs.seek = cb_seek;
    cbs.clock_hour = cb_clock_hour;
    cbs.set_playing = cb_set_playing;
    cbs.save_position = cb_save_position;
    cbs.chapter_count = cb_chapter_count;
    cbs.chapter_title = cb_chapter_title;
    cbs.chapter_duration_ms = cb_chapter_duration_ms;
    cbs.current_chapter = cb_current_chapter;
    cbs.switch_chapter = cb_switch_chapter;
    cbs.status = cb_status;
    cbs.exit_to_library = cb_exit_to_library;
    cbs.open_figure = cb_open_figure;
    cbs.figure_count = cb_figure_count;
    cbs.figure_info = cb_figure_info;
    cbs.open_book_figure = cb_open_book_figure;
    cbs.settings_changed = cb_settings_changed;
    cbs.bookmarks_changed = cb_bookmarks_changed;
    cbs.library_root = cb_library_root;
    cbs.search_index = cb_search_index;
    cbs.search_release = cb_search_release;
    cbs.line_text = cb_line_text;
    if(a->manifest.vocalizer) cbs.speak = cb_speak;
    return cbs;
}

static int load_book_into_reader(app_t *a, const char *pkg_dir, const char *state_override,
                                 int fresh, char *err, size_t err_cap)
{
    mock_destroy_reader(a);

    if(ra_manifest_load(pkg_dir, &a->manifest, err, err_cap) != 0) return -1;
    copy_str(a->current_package_dir, sizeof(a->current_package_dir), pkg_dir);
    a->book_fig_count = ra_book_figures(pkg_dir, &a->manifest, a->book_figs, RA_UI_MAX_FIGURES);

    if(state_override != NULL && state_override[0] != '\0')
        copy_str(a->state_path, sizeof(a->state_path), state_override);
    else
        ra_state_default_path(&a->manifest, a->opts.state_path, a->state_path, sizeof(a->state_path));

    int start_index = 0;
    int32_t saved_ms = -1;
    a->restored = 0;
    a->voc_at = 0;
    if(fresh) {
        app_log(a, "state: --fresh given, ignoring any saved position");
    }
    else if(ra_state_load(a->state_path, &a->saved) == 0) {
        int ci = ra_manifest_find_chapter(&a->manifest, a->saved.chapter_id);
        if(strcmp(a->saved.book_id, a->manifest.book_id) != 0) {
            app_log(a, "state: ignoring %s (book id '%s' != '%s')", a->state_path,
                    a->saved.book_id, a->manifest.book_id);
        }
        else if(ci < 0) {
            app_log(a, "state: ignoring %s (unknown chapter id '%s')", a->state_path, a->saved.chapter_id);
        }
        else if(strcmp(a->saved.audio_id, a->manifest.chapters[ci].audio_id) != 0) {
            app_log(a, "state: ignoring %s (saved audio '%s' != chapter audio '%s')", a->state_path,
                    a->saved.audio_id, a->manifest.chapters[ci].audio_id);
        }
        else {
            start_index = ci;
            saved_ms = a->saved.media_ms;
            a->restored = 1;
        }
    }
    else {
        app_log(a, "state: no saved position at %s", a->state_path);
    }

    a->chapter_index = start_index;
    const ra_chapter_meta_t *cm = &a->manifest.chapters[start_index];

    a->loaded = (ra_loaded_chapter_t *)calloc(1, sizeof(*a->loaded));
    if(a->loaded == NULL) { set_err(err, err_cap, "out of memory"); return -1; }
    if(ra_chapter_load_ex(pkg_dir, cm, a->figures_on, a->loaded, err, err_cap) != 0) {
        ra_loaded_chapter_t *tmp = a->loaded; a->loaded = NULL;
        ra_chapter_unload(tmp); free(tmp);
        return -1;
    }
    int rc = ra_ui_paginate_rich(&a->loaded->ch, (const char *const *)a->loaded->texts,
                                 a->loaded->para_start, a->loaded->figure_slot,
                                 a->loaded->inl.count ? &a->loaded->inl : NULL,
                                 a->loaded->rich.rows ? &a->loaded->rich : NULL,
                                 &a->loaded->max_page_used_px);
    if(rc != 0) {
        set_err(err, err_cap, "chapter %s: pagination failed (%d pages?)", cm->id, rc);
        return -1;
    }

    int32_t start_pos;
    if(a->restored && a->manifest.vocalizer) {
        /* Voice book: the saved number is a sentence index (no clock). */
        int n = a->loaded->sentence_count;
        a->voc_at = saved_ms < 0 ? 0 : saved_ms >= n ? (n > 0 ? n - 1 : 0) : (int)saved_ms;
        start_pos = (int32_t)cm->start_ms;
        app_log(a, "state: restored voice book %s -> chapter=%s sentence=%d", a->state_path, cm->id, a->voc_at);
    }
    else if(a->restored) {
        start_pos = ra_chapter_resume_ms(&a->loaded->ch, saved_ms);
        app_log(a, "state: restored %s -> chapter=%s media_ms=%d (saved %d, clamped into [%u,%u)) text=%s",
                a->state_path, cm->id, (int)start_pos, (int)saved_ms,
                cm->start_ms, cm->end_ms, a->saved.text_id[0] ? a->saved.text_id : "(gap)");
    }
    else {
        start_pos = (int32_t)cm->start_ms;
    }

    mock_backend_opts_t bo;
    memset(&bo, 0, sizeof(bo));
    bo.duration_ms = a->manifest.vocalizer ? 1 : (int32_t)cm->audio_duration_ms;
    bo.audio_id = cm->audio_id;
    bo.wrong_audio_id = "other";
    bo.wrong_audio = a->opts.wrong_audio ? 1 : 0;
    bo.start_ms = start_pos;
    bo.playing = a->opts.start_playing && !a->manifest.vocalizer ? 1 : 0;

    char audio_path[1400];
    audio_path[0] = '\0';
    if(a->opts.afplay) {
        const ra_audio_meta_t *am = ra_manifest_audio(&a->manifest, cm->audio_id);
        if(am != NULL && am->file[0] != '\0') {
            snprintf(audio_path, sizeof(audio_path), "%s/%s", pkg_dir, am->file);
            if(access(audio_path, R_OK) == 0) {
                bo.audio_path = audio_path;
                bo.enable_afplay = 1;
            }
        }
        if(!bo.enable_afplay) app_log(a, "--afplay: no readable audio file declared in manifest; using silent MOCK clock");
    }
    a->backend = mock_backend_create(&bo);
    if(a->backend == NULL) { set_err(err, err_cap, "cannot create mock backend"); return -1; }
    a->player = mock_backend_player(a->backend);

    ra_ui_callbacks_t cbs = make_callbacks(a);
    mock_apply_layout(a, RA_LAYOUT_PORTRAIT);    /* F13: a new reader is built in portrait */
    a->ui = ra_ui_create(lv_screen_active(), &cbs);
    if(a->ui == NULL) { set_err(err, err_cap, "cannot create UI"); return -1; }
    if(a->inl_timer == NULL) a->inl_timer = lv_timer_create(inl_timer_cb, 10, a);
    {
        ra_settings_t s;
        mock_current_settings(a, &s);
        ra_ui_set_settings(a->ui, &s);
        mock_backend_set_speed(a->backend, ra_speed_permille(a->speed));
    }

    ra_media_t m;
    memset(&m, 0, sizeof(m));
    if(a->player.snapshot(a->player.ctx, &m) != RA_PLAYER_OK) {
        set_err(err, err_cap, "mock snapshot failed");
        return -1;
    }
    a->last_media = m;
    ra_ui_open_opts_t uo;
    memset(&uo, 0, sizeof(uo));
    uo.book_title = a->manifest.title;
    uo.chapter_id = cm->id;
    uo.audio_id = m.audio_id;
    uo.media_ms = m.position_ms;
    uo.playing = m.playing;
    uo.start_following = 1;
    uo.figure_slot = a->loaded->fig_count > 0 ? a->loaded->figure_slot : NULL;
    uo.inline_map = a->loaded->inl.count ? &a->loaded->inl : NULL;
    uo.rich = a->loaded->rich.rows ? &a->loaded->rich : NULL;
    ra_ui_open_chapter(a->ui, &a->loaded->ch, (const char *const *)a->loaded->texts,
                       a->loaded->para_start, &uo);

    app_log(a, "MOCK backend ready: audio_id='%s'%s, duration=%dms, clock=%dms, %s",
            m.audio_id, a->opts.wrong_audio ? " (--wrong-audio)" : "",
            (int)m.duration_ms, (int)m.position_ms, m.playing ? "playing" : "paused");
    app_log(a, "book='%s' id=%s chapters=%d | chapter=%s '%s' sentences=%d pages=%d (tallest page %d/%d px)",
            a->manifest.title, a->manifest.book_id, a->manifest.chapter_count,
            cm->id, cm->title, a->loaded->ch.sentence_count, a->loaded->ch.page_count,
            a->loaded->max_page_used_px, RA_UI_PAGE_BUDGET);
    app_log(a, "state file: %s", a->state_path);
    mock_load_bookmarks(a);
    mock_reconcile_export(a);
    /* Opened at a saved position: say where for 3 s (goals F9, strip 5). */
    if(a->restored && start_pos > (int32_t)cm->start_ms) {
        ra_ui_show_resumed(a->ui);
        app_log(a, "ui: Resumed pill shown (restored %d ms past the chapter start)", (int)(start_pos - (int32_t)cm->start_ms));
    }
    if(a->manifest.vocalizer && a->voc_at > 0) {
        ra_ui_speech(a->ui, a->voc_at, 0, 0, 0);   /* the page it stopped on */
        a->voc_shown_state = a->voc_state;          /* like the device: idle, no repaint */
        a->voc_shown_index = a->voc_index;
    }
    if(a->manifest.vocalizer && a->opts.start_playing) voc_start(a, a->voc_at);
    return 0;
}

/* ---- Global settings (theme) ---------------------------------------------- */

static void mock_settings_path(app_t *a)
{
    if(a->state_dir[0]) {
        snprintf(a->settings_path, sizeof(a->settings_path), "%s/settings.cfg", a->state_dir);
    }
    else {
        const char *tmp = getenv("TMPDIR");
        if(tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
        size_t tl = strlen(tmp);
        snprintf(a->settings_path, sizeof(a->settings_path), "%s%sreadalong-settings.cfg",
                 tmp, tmp[tl - 1] == '/' ? "" : "/");
    }
}

/* Missing or unreadable file: light. --theme overrides the file (not saved). */
static void mock_load_theme(app_t *a)
{
    int theme = RA_THEME_LIGHT;
    int font = RA_FONT_VIBES;
    FILE *f = fopen(a->settings_path, "rb");
    if(f != NULL) {
        char buf[256];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = '\0';
        ra_settings_t s;
        ra_settings_parse(buf, (int)n, &s);
        a->cfg = s;
        a->sense.home_x = s.home_x;
        theme = ra_theme_resolve(s.theme, mock_hour());
        ra_theme_set_accent(s.accent);
        font = s.font;
        a->figures_on = s.figures_on;
        a->speed = s.speed;
        a->sleep_min = s.sleep_min;
        ra_trans_set_enabled(s.transitions == RA_TRANS_SLIDE);
        ra_orient_init(&a->orient, s.orientation, a->tilt);   /* F13: launch sample */
    }
    /* Headless runs (selftest) start with the hints seen unless a test asks
     * for them, so every other check sees the plain reader. */
    if(a->opts.headless && !a->opts.hints) a->cfg.hints = 0;
    if(a->opts.theme == APP_THEME_DARK) theme = RA_THEME_DARK;
    else if(a->opts.theme == APP_THEME_LIGHT) theme = RA_THEME_LIGHT;
    ra_theme_set(theme);
    ra_font_family_set(font);
    app_log(a, "theme: %s font: %s (settings %s%s)", ra_theme_name(theme),
            font == RA_FONT_INTER ? "inter" : "vibes", a->settings_path, f != NULL ? "" : ", missing");
}

/* Settings over the Library (gear): the same panel as the reader's. A
 * choice applies here, persists, and restyles a live (hidden) reader. */
static void lib_set_chose(void *ctx, int what, int value)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL) return;
    ra_settings_t s;
    mock_current_settings(a, &s);
    switch(what) {
        case RA_UI_SET_THEME: s.theme = value; ra_theme_set(ra_theme_resolve(value, mock_hour())); break;
        case RA_UI_SET_ACCENT: s.accent = value; ra_theme_set_accent(value); break;
        case RA_UI_SET_SPEED: s.speed = value; break;
        case RA_UI_SET_SLEEP: s.sleep_min = value; break;
        case RA_UI_SET_FIGURES: s.figures_on = value ? 1 : 0; break;
        case RA_UI_SET_FONT: s.font = value; ra_font_family_set(value); break;
        case RA_UI_SET_TRANS: s.transitions = value; ra_trans_set_enabled(value == RA_TRANS_SLIDE); break;
        case RA_UI_SET_WORDS: s.words = value ? 1 : 0; break;
        case RA_UI_SET_ORIENT: s.orientation = value; mock_orient_setting(a, value); break;
        default: return;
    }
    a->cfg = s;
    a->figures_on = s.figures_on;
    a->speed = s.speed;
    a->sleep_min = s.sleep_min;
    if(a->backend) mock_backend_set_speed(a->backend, ra_speed_permille(a->speed));
    if(a->lib_set) {
        if(what == RA_UI_SET_THEME || what == RA_UI_SET_ACCENT) ra_setpanel_apply_theme(a->lib_set);
        if(what == RA_UI_SET_FONT) ra_setpanel_apply_fonts(a->lib_set);
        ra_setpanel_sync(a->lib_set, &s);
    }
    if(a->lib) {
        ra_library_apply_theme(a->lib);
        ra_library_apply_fonts(a->lib);
    }
    if(a->ui != NULL) {
        ra_ui_set_settings(a->ui, &s);
        ra_ui_apply_theme(a->ui);
    }
    int ok = mock_save_settings(a);
    app_log(a, "library settings: what=%d value=%d theme=%s -> %s %s", what, value, ra_theme_name(ra_theme_get()),
            a->settings_path, ok ? "saved" : "SAVE FAILED");
}

static int lib_set_close_now(void *ctx)
{
    app_t *a = (app_t *)ctx;
    if(a && a->lib_set) ra_setpanel_show(a->lib_set, 0);
    if(a && a->lib) ra_library_set_covered(a->lib, 0);
    if(a) app_log(a, "library settings closed");
    return 1;
}

/* F11b: the Library comes back up over the panel (a played slide). */
static void lib_set_close(void *ctx)
{
    ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_PUSH, lv_screen_active(), lib_set_close_now, ctx);
}

static void lib_cb_open_settings(void *ctx)
{
    app_t *a = (app_t *)ctx;
    if(a == NULL) return;
    if(a->lib_narrating && a->ui) {
        ra_ui_show_library_settings(a->ui);
        return;
    }
    if(a->lib_set == NULL) {
        ra_setpanel_cbs_t pc;
        memset(&pc, 0, sizeof(pc));
        pc.ctx = a;
        pc.chose = lib_set_chose;
        pc.close = lib_set_close;
        a->lib_set = ra_setpanel_create(lv_screen_active(), &pc);
        if(a->lib_set == NULL) return;
    }
    ra_settings_t s;
    mock_current_settings(a, &s);
    ra_setpanel_apply_theme(a->lib_set);
    ra_setpanel_apply_fonts(a->lib_set);
    ra_setpanel_sync(a->lib_set, &s);
    lv_obj_move_to_index(ra_setpanel_root(a->lib_set), -1);
    ra_setpanel_show(a->lib_set, 1);
    /* Rule 4: the Library under the opaque panel is hidden (no hits, no
     * redraws from a cover load or a progress save beneath it). */
    if(a->lib) ra_library_set_covered(a->lib, 1);
    app_log(a, "library settings open");
}

const char *app_settings_path(const app_t *app)
{
    return app ? app->settings_path : "";
}

lv_obj_t *app_library_settings_button(const app_t *app)
{
    return (app && app->lib) ? ra_library_settings_button(app->lib) : NULL;
}

ra_setpanel_t *app_library_setpanel(const app_t *app)
{
    if(!app) return NULL;
    return app->lib_narrating && ra_ui_settings_open(app->ui) ? ra_ui_settings_panel(app->ui) : app->lib_set;
}

const ra_library_t *app_library(const app_t *app)
{
    return app ? app->lib : NULL;
}

app_t *app_create(const app_opts_t *opts, char *err, size_t err_cap)
{
    if(err && err_cap) err[0] = '\0';
    if(opts == NULL || (opts->package_dir == NULL && opts->library_dir == NULL)) {
        set_err(err, err_cap, "no package directory or library given");
        return NULL;
    }

    app_t *a = (app_t *)calloc(1, sizeof(*a));
    if(a == NULL) { set_err(err, err_cap, "out of memory"); return NULL; }
    /* Every launch starts portrait (the display does); the layout table and
     * the slide size follow the first turn. */
    ra_layout_set(0);
    ra_trans_set_size(RA_TR_W, RA_TR_H);
    a->opts = *opts;
    a->current_book = -1;
    a->figures_on = 1;
    a->speed = RA_SPEED_1X;
    a->sleep_min = 0;
    ra_settings_defaults(&a->cfg);
    if(a->opts.headless && !a->opts.hints) a->cfg.hints = 0;   /* see mock_load_theme */
    a->tilt = -1;
    ra_orient_init(&a->orient, RA_ORIENT_AUTO, -1);
    a->fig_heap_largest = MOCK_FIG_HEAP_DEFAULT;
    for(int i = 0; i < RA_PKG_MAX_CHAPTERS; i++) a->chapter_pos[i] = -1;

    /* 1. LVGL + display. */
    lv_init();
    mock_transitions_env(a);
    if(a->opts.headless && a->opts.direct) {
        a->disp = lv_display_create(RA_UI_W, RA_UI_H);
        if(a->disp == NULL) { set_err(err, err_cap, "lv_display_create failed"); app_destroy(a); return NULL; }
        a->draw_buf_size = (size_t)RA_UI_W * RA_UI_H * 4;
        a->draw_buf = malloc(a->draw_buf_size);
        if(a->draw_buf == NULL) { set_err(err, err_cap, "out of memory"); app_destroy(a); return NULL; }
        memset(a->draw_buf, 0, a->draw_buf_size);
        lv_display_set_color_format(a->disp, LV_COLOR_FORMAT_XRGB8888);
        lv_display_set_buffers(a->disp, a->draw_buf, NULL, (uint32_t)a->draw_buf_size, LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_flush_cb(a->disp, direct_flush_cb);
        /* the panel, as hb_lv_surface keeps it in the display's user data */
        lv_display_set_user_data(a->disp, a->draw_buf);
        ra_rotate_env_t renv = { mock_rot_alloc, mock_rot_free, mock_rot_largest, NULL, NULL };
        s_rot_app = a;
        if(!ra_rotate_attach(a->disp, (uint32_t *)a->draw_buf, &renv)) {
            set_err(err, err_cap, "ra_rotate_attach failed"); app_destroy(a); return NULL;
        }
        ra_trans_env_t env = *ra_trans_env();
        env.surface = a->draw_buf;           /* the pixel shift moves these pixels */
        ra_trans_set_env(&env);
        ra_trans_reserve();
    }
    else if(a->opts.headless) {
        a->disp = lv_display_create(RA_UI_W, RA_UI_H);
        if(a->disp == NULL) { set_err(err, err_cap, "lv_display_create failed"); app_destroy(a); return NULL; }
        {
            a->draw_buf_size = (size_t)RA_UI_W * 48 * 4;
            a->draw_buf = malloc(a->draw_buf_size);
            if(a->draw_buf == NULL) { set_err(err, err_cap, "out of memory"); app_destroy(a); return NULL; }
            lv_display_set_buffers(a->disp, a->draw_buf, NULL, (uint32_t)a->draw_buf_size,
                                   LV_DISPLAY_RENDER_MODE_PARTIAL);
            lv_display_set_flush_cb(a->disp, headless_flush_cb);
        }
    }
    else {
        a->disp = lv_sdl_window_create(RA_UI_W, RA_UI_H);
        if(a->disp == NULL) {
            set_err(err, err_cap, "cannot create SDL window (is a display available? try SDL_VIDEODRIVER=dummy SDLRENDER=software for headless)");
            app_destroy(a); return NULL;
        }
        lv_sdl_window_set_title(a->disp, "ReadAlong - MOCK frontend (240x432)");
        lv_display_add_event_cb(a->disp, display_delete_event_cb, LV_EVENT_DELETE, a);
        SDL_AddEventWatch(sdl_quit_watch, a);
        a->sdl_watch_installed = 1;
    }

    a->library_mode = (opts->library_dir != NULL && opts->library_dir[0] != '\0') ? 1 : 0;
    if(a->library_mode) {
        copy_str(a->library_dir, sizeof(a->library_dir), opts->library_dir);
        if(opts->state_dir) copy_str(a->state_dir, sizeof(a->state_dir), opts->state_dir);
        /* Global settings (theme) live next to the per-book state files and
         * are read before any widget is built. */
        mock_settings_path(a);
        mock_load_theme(a);
        mock_scan_library(a);
        ra_library_cbs_t lcbs;
        memset(&lcbs, 0, sizeof(lcbs));
        lcbs.ctx = a;
        lcbs.book_count = lib_cb_count;
        lcbs.book_id = lib_cb_id;
        lcbs.book_title = lib_cb_title;
        lcbs.book_author = lib_cb_author;
        lcbs.book_progress = lib_cb_progress;
        lcbs.book_state = lib_cb_state;
        lcbs.book_meta = lib_cb_meta;
        lcbs.book_voice = lib_cb_voice;
        lcbs.book_cover = lib_cb_cover;
        lcbs.open_book = lib_cb_open;
        lcbs.status = lib_cb_status;
        lcbs.book_snippet = lib_cb_snippet;
        lcbs.book_last_read = lib_cb_last_read;
        lcbs.now_reading = lib_cb_now_reading;
        lcbs.resume_reader = lib_cb_resume;
        lcbs.open_settings = lib_cb_open_settings;
        lcbs.go_home = lib_cb_go_home;
        mock_load_home(a);
        a->lib = ra_library_create(lv_screen_active(), &lcbs);
        if(a->lib == NULL) { set_err(err, err_cap, "cannot create library UI"); app_destroy(a); return NULL; }
        a->in_library = 1;
        app_log(a, "library mode: %d book(s) from %s", a->book_count, a->library_dir);
    }
    else {
        if(a->opts.theme == APP_THEME_DARK) ra_theme_set(RA_THEME_DARK);
        else if(a->opts.theme == APP_THEME_LIGHT) ra_theme_set(RA_THEME_LIGHT);
        if(load_book_into_reader(a, opts->package_dir, opts->state_path, opts->fresh, err, err_cap) != 0) {
            app_destroy(a);
            return NULL;
        }
        a->in_library = 0;
    }
    a->poll_timer = lv_timer_create(poll_timer_cb, 100, a);
    return a;
}

int app_library_book_count(const app_t *app) { return app ? app->book_count : 0; }
lv_obj_t *app_library_row(const app_t *app, int index)
{
    return (app && app->lib) ? ra_library_row(app->lib, index) : NULL;
}
int app_library_in_library(const app_t *app) { return app ? app->in_library : 0; }

int app_open_library_book(app_t *app, int index)
{
    if(app == NULL || !app->library_mode || index < 0 || index >= app->book_count) return -1;
    mock_book_t *b = &app->books[index];
    if(b->broken) {
        if(app->lib) ra_library_set_notice(app->lib, RA_LIB_BROKEN_NOTICE);
        return -1;
    }
    mock_flush_export(app, "library closes");
    if(app->lib_narrating && app->ui != NULL && index == app->current_book) {
        /* "Now reading": back to the narrating reader as it is, nothing
         * reloads (device: RAOPEN b=0x80000000). */
        app->lib_narrating = 0;
        if(app->lib) ra_library_show(app->lib, 0);
        lv_obj_remove_flag(ra_ui_root(app->ui), LV_OBJ_FLAG_HIDDEN);
        app->in_library = 0;
        app_log(app, "library: back to the narrating book %d", index);
        return 0;
    }
    app->lib_narrating = 0;
    if(app->lib_set) ra_setpanel_show(app->lib_set, 0);
    if(app->ui != NULL) app_save_position(app, "switch");
    if(app->lib) ra_library_show(app->lib, 0);
    char err[512];
    err[0] = '\0';
    if(load_book_into_reader(app, b->package_dir, b->state_path, 0, err, sizeof(err)) != 0) {
        app_log(app, "open book %s failed: %s", b->title, err[0] ? err : "unknown");
        if(app->lib) {
            ra_library_show(app->lib, 1);
            ra_library_set_notice(app->lib, RA_LIB_BROKEN_NOTICE);
        }
        app->in_library = 1;
        return -1;
    }
    app->current_book = index;
    app->in_library = 0;
    return 0;
}

int app_show_library(app_t *app)
{
    if(app == NULL || !app->library_mode || app->lib == NULL) return -1;
    mock_flush_export(app, "reader closes");
    mock_apply_layout(app, RA_LAYOUT_PORTRAIT);   /* F13: the Library is portrait only */
    if(app->ui != NULL && app->backend != NULL && mock_backend_playing(app->backend) &&
       app->current_book >= 0) {
        /* Spec: narration keeps playing in the Library, which shows the book
         * as "Now reading". The reader stays built (hidden); the poll keeps
         * following and autosaving (device: RALIBX b=1). */
        app_save_position(app, "library");
        if(app->fig) fig_close_now(app);
        lv_obj_add_flag(ra_ui_root(app->ui), LV_OBJ_FLAG_HIDDEN);
        app->lib_narrating = 1;
        mock_scan_library(app);
        ra_library_show(app->lib, 1);
        ra_library_refresh(app->lib);
        app->in_library = 1;
        app_log(app, "library: narration keeps playing (book %d)", app->current_book);
        return 0;
    }
    app->lib_narrating = 0;
    if(app->ui != NULL) {
        app_save_position(app, "library");
        mock_destroy_reader(app);
    }
    mock_scan_library(app);
    ra_library_show(app->lib, 1);
    ra_library_refresh(app->lib);
    app->in_library = 1;
    app->current_book = -1;
    return 0;
}

void app_destroy(app_t *app)
{
    if(app == NULL) return;

    int lv_ok = lv_is_initialized() ? 1 : 0;

    /* If our display is still alive, tear the UI down in order. If LVGL was
     * already deinitialized (SDL window closed), LVGL has freed its objects and
     * timers for us: only free our own host memory. */
    if(app->opts.direct && app->opts.headless) {
        /* the canvas back to the allocator, the panel forgotten */
        if(lv_ok && app->disp != NULL) ra_rotate_detach();
        if(s_rot_app == app) s_rot_app = NULL;
    }
    if(lv_ok && app->disp != NULL) {
        if(app->poll_timer) {
            lv_timer_delete(app->poll_timer);
            app->poll_timer = NULL;
        }
        if(app->fig) fig_close_now(app);
        if(app->fig_timer) { lv_timer_delete(app->fig_timer); app->fig_timer = NULL; }
        if(app->inl_timer) { lv_timer_delete(app->inl_timer); app->inl_timer = NULL; }
        if(app->ui) {
            ra_ui_destroy(app->ui);
            app->ui = NULL;
        }
        if(app->lib_set) {
            ra_setpanel_destroy(app->lib_set);
            app->lib_set = NULL;
        }
        if(app->lib) {
            ra_library_destroy(app->lib);
            app->lib = NULL;
        }
        ra_trans_abort();
        ra_trans_unload();
        mock_free_book_covers(app);
        lv_display_t *d = app->disp;
        app->disp = NULL;
        ra_present_forget(d);
        lv_display_delete(d);
    }
    else if(lv_ok && app->poll_timer) {
        lv_timer_delete(app->poll_timer);
        app->poll_timer = NULL;
    }

    if(app->sdl_watch_installed) {
        if(SDL_WasInit(SDL_INIT_VIDEO)) SDL_DelEventWatch(sdl_quit_watch, app);
        app->sdl_watch_installed = 0;
    }
    if(app->draw_buf) {
        const ra_trans_env_t *te = ra_trans_env();
        if(te && te->surface == app->draw_buf) {
            ra_trans_env_t env = *te;
            env.surface = NULL;
            ra_trans_set_env(&env);
        }
        free(app->draw_buf);
        app->draw_buf = NULL;
    }
    free(app->sx_buf);
    free(app->lt_text);
    if(app->home) {
        if(ra_trans_home() == app->home) ra_trans_set_home(NULL);
        free(app->home);
        app->home = NULL;
    }
    if(app->fig_f) { fclose(app->fig_f); app->fig_f = NULL; }
    free(app->fig_px);
    free(app->fig_load_px);
    if(app->backend) { mock_backend_destroy(app->backend); app->backend = NULL; }
    if(app->loaded) {
        ra_chapter_unload(app->loaded);
        free(app->loaded);
        app->loaded = NULL;
    }
    free(app);
}

/* ---- Chapter switching ----------------------------------------------------- */

int app_switch_chapter(app_t *app, int index)
{
    if(app == NULL || app->ui == NULL || app->loaded == NULL) return -1;
    if(index < 0 || index >= app->manifest.chapter_count) return -1;
    if(index == app->chapter_index) return 0;

    int old = app->chapter_index;

    /* Like the device: a chapter chosen while the voice speaks reads on from
     * its top; held or idle, the old chapter's voice is dropped. */
    int voice_on = app->manifest.vocalizer && !app->voc_following &&
                   (app->voc_state == APP_SAY_PLAYING || app->voc_state == APP_SAY_PREPARING);
    if(app->manifest.vocalizer && !app->voc_following && !voice_on) voc_stop(app);

    /* Remember where we were in the old chapter, then persist it. */
    ra_position_t pos;
    if(ra_state_position(ra_ui_state(app->ui), &pos) == 0) app->chapter_pos[old] = pos.media_ms;
    app_save_position(app, "chapter_change");

    const ra_chapter_meta_t *cm = &app->manifest.chapters[index];
    ra_loaded_chapter_t *next = (ra_loaded_chapter_t *)calloc(1, sizeof(*next));
    char e[RA_PKG_ERR_CAP];
    e[0] = '\0';
    int ok = 0;
    if(next != NULL) {
        if(ra_chapter_load_ex(app->current_package_dir, cm, app->figures_on, next, e, sizeof(e)) == 0) {
            int rc = ra_ui_paginate_rich(&next->ch, (const char *const *)next->texts,
                                         next->para_start, next->figure_slot,
                                         next->inl.count ? &next->inl : NULL,
                                         next->rich.rows ? &next->rich : NULL,
                                         &next->max_page_used_px);
            if(rc == 0) ok = 1;
            else snprintf(e, sizeof(e), "pagination failed (%d)", rc);
        }
    }
    else {
        snprintf(e, sizeof(e), "out of memory");
    }
    if(!ok) {
        app_log(app, "chapter switch to %s failed: %s", cm->id, e);
        if(next) { ra_chapter_unload(next); free(next); }
        ra_ui_set_notice(app->ui, "Could not load chapter");
        return -1;
    }

    /* Swap in the new chapter (a figure viewer keeps its own copy of the
     * figure row, but close it: it belongs to the old chapter). */
    if(app->fig != NULL) fig_close_now(app);
    ra_chapter_unload(app->loaded);
    free(app->loaded);
    app->loaded = next;
    app->chapter_index = index;

    if(app->manifest.vocalizer) {
        /* No clock to seek: bind the text; the voice state follows. */
        ra_ui_open_opts_t vo;
        memset(&vo, 0, sizeof(vo));
        vo.book_title = app->manifest.title;
        vo.chapter_id = cm->id;
        vo.start_following = 1;
        ra_ui_open_chapter(app->ui, &next->ch, (const char *const *)next->texts, next->para_start, &vo);
        app->voc_shown_state = app->voc_shown_index = -1;
        app_log(app, "chapter switch %s -> %s ('%s') (voice%s)", app->manifest.chapters[old].id, cm->id,
                cm->title, app->voc_following ? ", read on" : voice_on ? ", reads on from the top" : "");
        app->voc_at = 0;                 /* a new chapter starts at its top */
        if(voice_on) voc_start(app, 0);
        app_save_position(app, "chapter_change");
        return 0;
    }

    /* Resume point: in-session position for a revisited chapter, else start. */
    int32_t want = app->chapter_pos[index] >= 0 ? app->chapter_pos[index]
                                                : (int32_t)next->ch.start_ms;
    want = ra_chapter_resume_ms(&next->ch, want);

    int32_t serial_before = mock_backend_seek_serial(app->backend);
    ra_player_result_t sr = app->player.seek_ms(app->player.ctx, want);
    if(sr != RA_PLAYER_OK) {
        app_log(app, "chapter switch seek FAILED rc=%d", (int)sr);
    }
    app_log(app, "chapter switch %s -> %s ('%s'): resume=%dms, seek requested=%dms actual=%dms (seek_serial %d->%d)",
            app->manifest.chapters[old].id, cm->id, cm->title, (int)want, (int)want,
            (int)mock_backend_last_seek_actual(app->backend), (int)serial_before,
            (int)mock_backend_seek_serial(app->backend));

    ra_media_t m;
    memset(&m, 0, sizeof(m));
    if(app->player.snapshot(app->player.ctx, &m) != RA_PLAYER_OK) return -1;
    app->last_media = m;

    ra_ui_open_opts_t uo;
    memset(&uo, 0, sizeof(uo));
    uo.book_title = app->manifest.title;
    uo.chapter_id = cm->id;
    uo.audio_id = m.audio_id;
    uo.media_ms = m.position_ms;
    uo.playing = m.playing;
    uo.start_following = 1;
    uo.figure_slot = next->fig_count > 0 ? next->figure_slot : NULL;
    uo.inline_map = next->inl.count ? &next->inl : NULL;
    uo.rich = next->rich.rows ? &next->rich : NULL;
    ra_ui_open_chapter(app->ui, &next->ch, (const char *const *)next->texts,
                       next->para_start, &uo);
    app->chapter_pos[index] = m.position_ms;

    /* Persist the new current chapter + position (state file follows playhead). */
    app_save_position(app, "chapter_change");
    return 0;
}

/* ---- Quit / wake hooks ------------------------------------------------------ */

void app_simulate_wake(app_t *app, int32_t new_position_ms)
{
    if(app == NULL || app->backend == NULL) return;
    mock_backend_reanchor(app->backend, new_position_ms);
    app_log(app, "wake/re-anchor: MOCK clock jumps to %dms without seek_ms (seek_serial -> %d)",
            (int)mock_backend_position(app->backend),
            (int)mock_backend_seek_serial(app->backend));
    app_poll_now(app);
}

void app_request_quit(app_t *app)
{
    if(app == NULL) return;
    if(!app->quit_saved && app->ui != NULL) {
        app->quit_saved = 1;
        app_save_position(app, "quit");
    }
    mock_flush_export(app, "quit");
    app->quit = 1;
}

int app_quit_requested(const app_t *app)
{
    return app ? app->quit : 1;
}

/* ---- Framebuffer screenshot (BMP) ------------------------------------------ */

static void put_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

int app_screenshot(app_t *app, const char *path)
{
    if(app == NULL || path == NULL) return -1;
    lv_obj_t *scr = lv_screen_active();
    if(scr == NULL) return -1;

    lv_obj_update_layout(scr);
    lv_draw_buf_t *snap = lv_snapshot_take(scr, LV_COLOR_FORMAT_XRGB8888);
    if(snap == NULL) {
        app_log(app, "screenshot: lv_snapshot_take failed");
        return -1;
    }

    int w = (int)snap->header.w;
    int h = (int)snap->header.h;
    uint32_t stride = snap->header.stride;
    uint32_t data_bytes = (uint32_t)w * (uint32_t)h * 4u;

    FILE *f = fopen(path, "wb");
    if(f == NULL) {
        app_log(app, "screenshot: cannot write %s", path);
        lv_draw_buf_destroy(snap);
        return -1;
    }
    unsigned char hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B';
    hdr[1] = 'M';
    put_le32(hdr + 2, 54u + data_bytes);
    put_le32(hdr + 10, 54u);
    put_le32(hdr + 14, 40u);                 /* BITMAPINFOHEADER */
    put_le32(hdr + 18, (uint32_t)w);
    put_le32(hdr + 22, (uint32_t)(-(int32_t)h)); /* negative height: top-down rows */
    hdr[26] = 1;                             /* planes */
    hdr[28] = 32;                            /* bpp: BGRA (alpha ignored) */
    put_le32(hdr + 34, data_bytes);
    fwrite(hdr, 1, 54, f);
    for(int y = 0; y < h; y++) {
        fwrite(snap->data + (size_t)y * stride, 1, (size_t)w * 4u, f);
    }
    fclose(f);
    lv_draw_buf_destroy(snap);
    return 0;
}

static int write_bmp32(const char *path, const uint8_t *px, int w, int h, uint32_t stride)
{
    FILE *f = fopen(path, "wb");
    if(f == NULL) return -1;
    uint32_t data_bytes = (uint32_t)w * (uint32_t)h * 4u;
    unsigned char hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B';
    hdr[1] = 'M';
    put_le32(hdr + 2, 54u + data_bytes);
    put_le32(hdr + 10, 54u);
    put_le32(hdr + 14, 40u);
    put_le32(hdr + 18, (uint32_t)w);
    put_le32(hdr + 22, (uint32_t)(-(int32_t)h));
    hdr[26] = 1;
    hdr[28] = 32;
    put_le32(hdr + 34, data_bytes);
    fwrite(hdr, 1, 54, f);
    for(int y = 0; y < h; y++) fwrite(px + (size_t)y * stride, 1, (size_t)w * 4u, f);
    fclose(f);
    return 0;
}

int app_fb_shot(app_t *app, const char *path)
{
    if(app == NULL || path == NULL || !app->opts.direct || app->disp == NULL) return -1;
    lv_refr_now(app->disp);
    lv_draw_buf_t *b = lv_display_get_buf_active(app->disp);
    if(b == NULL || b->data == NULL) return -1;
    return write_bmp32(path, b->data, (int)b->header.w, (int)b->header.h, b->header.stride);
}

const uint32_t *app_fb_pixels(app_t *app, int *w, int *h, int *stride)
{
    if(app == NULL || !app->opts.direct || app->disp == NULL) return NULL;
    lv_refr_now(app->disp);
    lv_draw_buf_t *b = lv_display_get_buf_active(app->disp);
    if(b == NULL || b->data == NULL) return NULL;
    if(w) *w = (int)b->header.w;
    if(h) *h = (int)b->header.h;
    if(stride) *stride = (int)(b->header.stride / 4);
    return (const uint32_t *)b->data;
}

int app_fb_stale(app_t *app, lv_area_t *box)
{
    if(!app || !app->disp || !app->opts.direct) return -1;
    lv_refr_now(app->disp);
    return app_fb_diff(app, box);
}

int app_fb_diff(app_t *app, lv_area_t *box)
{
    if(app == NULL || !app->opts.direct || app->disp == NULL) return -1;
    /* Read the already presented frame. A second refresh could hide a late invalidation. */
    lv_draw_buf_t *b = lv_display_get_buf_active(app->disp);
    lv_obj_t *scr = lv_screen_active();
    if(b == NULL || b->data == NULL || scr == NULL) return -1;
    lv_obj_update_layout(scr);
    lv_draw_buf_t *snap = lv_snapshot_take(scr, LV_COLOR_FORMAT_XRGB8888);
    if(snap == NULL) return -1;
    int w = (int)b->header.w, h = (int)b->header.h, n = 0;
    if((int)snap->header.w != w || (int)snap->header.h != h) {
        lv_draw_buf_destroy(snap);
        return -1;
    }
    lv_area_t bb = { 0x7fff, 0x7fff, -1, -1 };
    for(int y = 0; y < h; y++) {
        const uint32_t *p = (const uint32_t *)(b->data + (size_t)y * b->header.stride);
        const uint32_t *q = (const uint32_t *)(snap->data + (size_t)y * snap->header.stride);
        for(int x = 0; x < w; x++) {
            /* The logical X byte is padding. The physical panel needs
             * opaque alpha, including pixels moved without an SDK flush. */
            const uint32_t *panel = (const uint32_t *)app->draw_buf;
            uint32_t shown = app->layout == RA_LAYOUT_LANDSCAPE ?
                             panel[(RA_UI_H - 1 - x) * RA_UI_W + y] : panel[y * RA_UI_W + x];
            uint32_t expected = q[x] | 0xff000000u;
            if((p[x] | 0xff000000u) != expected || shown != expected) {
                n++;
                if(x < bb.x1) bb.x1 = x;
                if(y < bb.y1) bb.y1 = y;
                if(x > bb.x2) bb.x2 = x;
                if(y > bb.y2) bb.y2 = y;
            }
        }
    }
    lv_draw_buf_destroy(snap);
    if(box) *box = bb;
    return n;
}

/* ---- Accessors -------------------------------------------------------------- */

const ra_manifest_t *app_manifest(const app_t *app) { return app ? &app->manifest : NULL; }
const ra_ui_t *app_ui(const app_t *app) { return app ? app->ui : NULL; }
const ra_state_t *app_state(const app_t *app) { return (app && app->ui) ? ra_ui_state(app->ui) : NULL; }
ra_loaded_chapter_t *app_loaded(app_t *app) { return app ? app->loaded : NULL; }
mock_backend_t *app_backend(app_t *app) { return app ? app->backend : NULL; }
int app_chapter_index(const app_t *app) { return app ? app->chapter_index : -1; }
const char *app_state_path(const app_t *app) { return app ? app->state_path : ""; }
int app_restored_from_state(const app_t *app) { return app ? app->restored : 0; }
const ra_media_t *app_last_media(const app_t *app) { return app ? &app->last_media : NULL; }
uint32_t app_last_change(const app_t *app) { return app ? app->last_change : 0; }
int app_poll_count(const app_t *app) { return app ? app->poll_count : 0; }
int app_ui_enabled(const app_t *app) { return app && app->ui ? 1 : 0; }

int app_display_alive(const app_t *app)
{
    if(app == NULL) return 0;
    if(!lv_is_initialized()) return 0;
    return app->disp != NULL ? 1 : 0;
}

/* ---- F2 accessors (selftest) ----------------------------------------------- */
ra_figure_t *app_figure(const app_t *app) { return app ? app->fig : NULL; }
int app_figure_loading(const app_t *app) { return (app && app->fig_f) ? 1 : 0; }
size_t app_figure_live_bytes(const app_t *app) { return app ? app->fig_live_bytes : 0; }
void app_set_heap_largest(app_t *app, uint32_t bytes) { if(app) app->fig_heap_largest = bytes ? bytes : MOCK_FIG_HEAP_DEFAULT; }
int app_figures_on(const app_t *app) { return app ? app->figures_on : 0; }
void app_figure_stats(const app_t *app, int *opens, int *frees, int *refused, int *detail_loads, int *max_read)
{
    if(app == NULL) return;
    if(opens) *opens = app->fig_opens;
    if(frees) *frees = app->fig_frees;
    if(refused) *refused = app->fig_refused;
    if(detail_loads) *detail_loads = app->fig_detail_loads;
    if(max_read) *max_read = app->fig_max_read;
}
lv_obj_t *app_library_figures_button(const app_t *app)
{
    /* The Figures "On" segment of the Library's Settings panel (k 9). */
    return (app && app->lib_set) ? ra_setpanel_segment(app->lib_set, RA_UI_BTN_SET_FIG_ON - RA_UI_BTN_SET_LIGHT)
                                 : NULL;
}
void app_close_figure(app_t *app) { if(app) fig_close_now(app); }
int app_inline_loads(const app_t *app) { return app ? app->inl_loads : 0; }
void app_set_frame_work_us(app_t *app, uint32_t us) { if(app) app->fig_frame_work_us = us; }
const ra_figure_pace_t *app_figure_pace(const app_t *app) { return app ? &app->fig_pace : NULL; }
size_t app_figure_got(const app_t *app) { return app ? app->fig_got : 0; }

/* ---- Search / export (selftest) ------------------------------------------- */
void app_search_counts(const app_t *app, int *acquires, int *releases, int *reads, int *held)
{
    if(acquires) *acquires = app ? app->sx_acquires : 0;
    if(releases) *releases = app ? app->sx_releases : 0;
    if(reads) *reads = app ? app->lt_reads : 0;
    if(held) *held = app ? (app->sx_buf != NULL) + (app->lt_text != NULL) : 0;
}
int app_exports_written(const app_t *app) { return app ? app->exports_written : 0; }
int app_export_pending(const app_t *app) { return app ? app->export_pending : 0; }
const char *app_export_path(const app_t *app) { return app ? app->export_path : ""; }
ra_ui_t *app_ui_mut(app_t *app) { return app ? app->ui : NULL; }
int app_is_vocalizer(const app_t *app) { return app ? app->manifest.vocalizer : 0; }
void app_voice(const app_t *app, int *state, int *sentence, int *starts, int *joins)
{
    if(state) *state = app ? app->voc_state : APP_SAY_IDLE;
    if(sentence) *sentence = app ? app->voc_index : -1;
    if(starts) *starts = app ? app->voc_starts : 0;
    if(joins) *joins = app ? app->voc_chapter_joins : 0;
}
