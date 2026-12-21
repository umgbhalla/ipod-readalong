/*
 * app.h — ReadAlong macOS mock application controller.
 *
 * Ties together: package loader (manifest + one chapter), mock audio backend
 * (ra_player_t, MOCK clock), shared LVGL UI (ui/ra_ui.c), the 10 Hz snapshot
 * poll timer, chapter switching, persistence and framebuffer screenshots.
 *
 * Both the interactive SDL window frontend (main.c) and the scripted selftest
 * (selftest.c) drive this same controller; the selftest additionally sends
 * synthetic LV_EVENT_CLICKED events to the real LVGL widgets.
 */
#ifndef APP_H
#define APP_H

#include "lvgl.h"
#include "mock_backend.h"
#include "ra_package.h"
#include "ra_ui.h"
#include "ra_figure.h"
#include "readalong.h"
#include "readalong_player.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct app app_t;

typedef struct {
    const char *package_dir;   /* ReadAlong v1 package folder (required unless library_dir) */
    const char *library_dir;   /* --library DIR: multi-book folder containing book packages */
    const char *state_dir;     /* per-book state folder for --library (NULL => $TMPDIR) */
    const char *state_path;    /* --state FILE; NULL => $TMPDIR/readalong-mock-<book>.pos */
    int fresh;                 /* --fresh: ignore any saved state on launch */
    int wrong_audio;           /* --wrong-audio: mock reports audio_id "other" */
    int start_playing;         /* 1 = mock clock runs immediately on launch */
    int afplay;                /* --afplay: optional best-effort real audio with afplay */
    int headless;              /* 1 = plain LVGL display (no SDL window); used by selftest */
    int create_ui;             /* 1 = create the UI (default); 0 = internal only (tests) */
    int quiet;                 /* 1 = suppress app_log output */
    int theme;                 /* --theme: APP_THEME_FILE (settings file / light), _LIGHT or _DARK */
    int hints;                 /* headless: 1 = keep the first-launch hints (Rev 4); 0 = seen */
    /* F11c: the Home picture hb_launch_snapshot would copy (240 x 432 RGB565,
     * 207,360 bytes; --home-snapshot, else $RA_HOME_SNAPSHOT). NULL / "" /
     * unreadable: the plain wallpaper colour, like an older resident. */
    const char *home_snapshot;
    int home_refuse;           /* 1: the Home request is refused (an older resident) */
    /* headless: 1 = render as the device does (hb_lv_surface): DIRECT mode
     * into one persistent XRGB8888 framebuffer, which is also the pixel
     * shift's surface. Only invalidated areas are redrawn, so a stale pixel
     * (a shadow left behind, an unrefreshed label) stays in it, where
     * app_screenshot's fresh snapshot would hide it: see app_fb_shot and
     * app_fb_stale. Landscape gives the buffer a 432 x 240 logical size, as
     * the SDK's rotation does. */
    int direct;
} app_opts_t;

#define APP_THEME_FILE  0
#define APP_THEME_LIGHT 1
#define APP_THEME_DARK  2

/* Create controller, LVGL display (SDL window unless headless), load manifest,
 * restore saved position when valid, load the first/restored chapter, build
 * the UI and start the 10 Hz snapshot poll timer. Returns NULL on failure. */
app_t *app_create(const app_opts_t *opts, char *err, size_t err_cap);
void app_destroy(app_t *app);

/* Advance the MOCK backend clock by real elapsed milliseconds. Call once per
 * main-loop iteration with the measured wall-clock delta. The backend only
 * advances position_ms inside tick() while playing. */
void app_tick(app_t *app, uint32_t elapsed_ms);

/* 10 Hz poll (also called by the LVGL timer): snapshot() -> ra_ui_update(). */
int app_poll_now(app_t *app);
/* Returns 1 if the LVGL display is still alive. */
int app_display_alive(const app_t *app);

/* Save listening position (book/chapter/text/audio/media_ms) to state file. */
int app_save_position(app_t *app, const char *reason);

/* Simulate wake / external re-anchor: jump MOCK clock, bump seek_serial,
 * snapshot + ra_ui_update (same path as a 10 Hz poll). */
void app_simulate_wake(app_t *app, int32_t new_position_ms);

/* Switch chapter through the same path as the drawer chapter list: saves the
 * old position, loads the new chapter, seeks to its in-session resume point
 * (or chapter start), seeks + snapshots, rebinds the UI, saves again. */
int app_switch_chapter(app_t *app, int index);

/* Quit path: saves position ("quit") once. */
void app_request_quit(app_t *app);
int app_quit_requested(const app_t *app);

/* Dump the real LVGL framebuffer (240x432, XRGB8888 snapshot) to a 32-bit
 * top-down BMP file. Returns 0 on success. */
int app_screenshot(app_t *app, const char *path);
/* opts.direct: the framebuffer as it is (what the panel shows), as a BMP. */
int app_fb_shot(app_t *app, const char *path);
/* opts.direct: refresh, then compare the framebuffer with a fresh render of
 * the screen. Returns the count of differing pixels (0: no stale pixel),
 * -1 when not direct; *box gets their bounding box. */
int app_fb_stale(app_t *app, lv_area_t *box);
/* Compare the presented canvas and opaque panel to a fresh render without flushing. */
int app_fb_diff(app_t *app, lv_area_t *box);
/* opts.direct: the framebuffer's XRGB8888 pixels after a refresh (NULL when
 * not direct); *w, *h its logical size, *stride in pixels. */
const uint32_t *app_fb_pixels(app_t *app, int *w, int *h, int *stride);
/* opts.direct (headless): the framebuffer LVGL draws into, without a
 * refresh; *w, *h its logical size now (432 x 240 in landscape), stride w. */
uint32_t *app_surface(const app_t *app, int *w, int *h);
/* Pin the clock hour Theme Auto reads (-1: the host clock / RA_MOCK_HOUR)
 * and apply a crossing now, as the 30 s clock look would. */
void app_set_clock_hour(app_t *app, int hour);
/* A Settings choice from wherever the user is: the reader's path when a
 * reader is shown, else the Library's. */
void app_choose_setting(app_t *app, int what, int value);
/* What the device does after every LVGL pump (app/readalong.c after_frame):
 * finish a scroll-by-copy band and draw a pending slide frame. */
void app_frame_done(app_t *app);

/* F11c: Home requests the Library swipe made, and whether a Home picture
 * was loaded. */
int app_home_requests(const app_t *app);
int app_home_loaded(const app_t *app);
void app_set_home_refuse(app_t *app, int refuse);

/* ---- read-only accessors (selftest/logging) ------------------------------ */
const ra_manifest_t *app_manifest(const app_t *app);
const ra_ui_t *app_ui(const app_t *app);
const ra_state_t *app_state(const app_t *app);
ra_loaded_chapter_t *app_loaded(app_t *app);
mock_backend_t *app_backend(app_t *app);
int app_chapter_index(const app_t *app);
const char *app_state_path(const app_t *app);
int app_restored_from_state(const app_t *app);
const ra_media_t *app_last_media(const app_t *app);
uint32_t app_last_change(const app_t *app);
int app_poll_count(const app_t *app);
int app_ui_enabled(const app_t *app);
/* Multi-book library mode (--library): returns library widget, book count, and
 * opens a book by index through the same path as a row tap. */
int app_library_book_count(const app_t *app);
lv_obj_t *app_library_row(const app_t *app, int index);
int app_library_in_library(const app_t *app);
int app_open_library_book(app_t *app, int index);
int app_show_library(app_t *app);
/* Global settings file (library mode: <state_dir>/settings.cfg, else
 * $TMPDIR/readalong-settings.cfg) and the Library theme toggle. */
const char *app_settings_path(const app_t *app);
lv_obj_t *app_library_settings_button(const app_t *app);
/* The Settings panel the Library's gear opened (NULL before the first open). */
struct ra_setpanel;
struct ra_setpanel *app_library_setpanel(const app_t *app);
struct ra_library;
const struct ra_library *app_library(const app_t *app);

/* ---- F2 figures ----------------------------------------------------------- */
struct ra_figure;
/* Open figure viewer (NULL when none), its chunked load in flight, and the
 * pixel bytes the mock holds for figures (0 once a viewer is closed). */
struct ra_figure *app_figure(const app_t *app);
int app_figure_loading(const app_t *app);
size_t app_figure_live_bytes(const app_t *app);
/* Stand-in for hb_os_heap_largest() used by the figure heap guard (0 resets
 * to the 4 MiB default). */
void app_set_heap_largest(app_t *app, uint32_t bytes);
int app_figures_on(const app_t *app);
void app_figure_stats(const app_t *app, int *opens, int *frees, int *refused, int *detail_loads, int *max_read);
lv_obj_t *app_library_figures_button(const app_t *app);
void app_close_figure(app_t *app);
/* Inline image files delivered to the reader so far. */
int app_inline_loads(const app_t *app);
/* Load pacing: pretend the frame already spent us before the chunk read
 * (0 = none); the pacing counters of the current/last load; bytes read so far. */
void app_set_frame_work_us(app_t *app, uint32_t us);
const ra_figure_pace_t *app_figure_pace(const app_t *app);
size_t app_figure_got(const app_t *app);

/* ---- Physical keys -------------------------------------------------------- */
/* Synthetic physical Play/Pause events, the same codes the device mailbox
 * carries (app/ra_keys.h RA_KEY_*): 1 click toggles, 2 clicks = next
 * sentence, 3 clicks = previous sentence (restart after 2 s). Returns the
 * APP_KEY_ACT_* action taken (the device key_feedback codes), or -1 with
 * no book open. low_lead is ignored (kept for callers). In the window:
 * P/space, ], [. There is no on-screen echo (F7 was dropped). */
/* ---- Vocalizer books (MOCK of the RC6 speech service) ---------------------- */
/* States mirror hb_speech.h HB_SAY_*. */
#define APP_SAY_IDLE      0
#define APP_SAY_PREPARING 1
#define APP_SAY_PLAYING   2
#define APP_SAY_HELD      3
#define APP_SAY_ENDED     4
#define APP_SAY_FAILED    5
int app_is_vocalizer(const app_t *app);
/* state, current sentence; starts and voice-made chapter joins so far. */
void app_voice(const app_t *app, int *state, int *sentence, int *starts, int *joins);

#define APP_KEY_TOGGLE 1
#define APP_KEY_NEXT   2
#define APP_KEY_BACK   3
#define APP_KEY_ACT_UNAVAILABLE 0
#define APP_KEY_ACT_PLAY        1
#define APP_KEY_ACT_PAUSE       2
#define APP_KEY_ACT_NEXT        3
#define APP_KEY_ACT_PREV        4
int app_key_press(app_t *app, int code, int low_lead);

/* ---- Search and bookmarks export --------------------------------------- */
/* search.idx loads (panel opens) and releases, chapter files read for result
 * rows, and buffers still held (0 while the panel is closed). */
void app_search_counts(const app_t *app, int *acquires, int *releases, int *reads, int *held);
/* bookmarks.txt writes (Library closes), whether one is staged, its path. */
int app_exports_written(const app_t *app);
int app_export_pending(const app_t *app);
const char *app_export_path(const app_t *app);
ra_ui_t *app_ui_mut(app_t *app);

/* Logging helper: prints "[readalong-mock] ..." to stdout unless quiet. */
void app_log(app_t *app, const char *fmt, ...);

/* F13 orientation: the simulated platform angle (hb_orientation(): 0, 90,
 * 180, 270; -1 none), the applied layout (RA_LAYOUT_*), the controller and
 * the number of display rotations. */
void app_set_tilt(app_t *app, int angle);
/* Instead of an angle: a raw accelerometer sample (milli-g, held until the
 * next call) through the app's own vote and sign learning (ra_orient.h). */
void app_set_accel(app_t *app, int x_mg, int y_mg, int z_mg);
int app_layout(const app_t *app);
uint32_t app_rotations(const app_t *app);
/* opts.direct: app_set_heap_largest also gates the landscape canvas: a
 * canvas that does not fit is refused, as on the device. */
/* opts.direct: the 240 x 432 panel as scanned out (landscape turned). */
const uint32_t *app_panel_pixels(app_t *app);
const ra_orient_t *app_orient(const app_t *app);
/* opts.direct: the 240 x 432 panel without a refresh (mid-slide frames). */
const uint32_t *app_panel_raw(app_t *app);

#ifdef __cplusplus
}
#endif
#endif /* APP_H */
