/*
 * ReadAlong — native NanoApps reader for iPod nano 7 (240x432 LVGL surface).
 *
 * It loads a ReadAlong v1 package from /Data/ReadAlong (manifest.json, chapter
 * text and cue tables under chapters/), renders it with the shared ra_ui LVGL
 * frontend, and talks to audio through core/readalong_player.h.
 *
 * Audio policy:
 *   - Use the P8 audio service for eligible books or our local refill
 *     worker. Both report the position at the mixer. Only the service
 *     continues after Home. Neither controls the stock Music player.
 *   - Demo clock backend (/Data/ReadAlong/.mock_clock present, for NanoEmu or
 *     UI review only): an in-app simulated media clock implementing the full
 *     player contract. It plays no sound and is labelled as a demo clock.
 */
#include "hb_sdk.h"
#include "hb_lv_surface.h"
#include "hb_prefs.h"
#include "hb_shared.h"
#include "ra_key_nav.h"
#include "hb_heap.h"
#include "ra_chapter.h"
#include "ra_manifest.h"
/* RC6 speech service (NanoApps-platform sdk/hb_speech.h). One build: an
 * SDK without it still compiles, and a voice book then says the voice is
 * unavailable instead of speaking. */
#if defined(__has_include)
#if __has_include("hb_speech.h")
#include "hb_speech.h"
#define RA_HAVE_SPEECH 1
#endif
#endif
#ifndef RA_HAVE_SPEECH
enum { HB_SAY_STATUS, HB_SAY_START, HB_SAY_PAUSE, HB_SAY_RESUME, HB_SAY_STOP,
       HB_SAY_BOOK, HB_SAY_BOOK_STATUS, HB_SAY_ATTACH, HB_SAY_LEAVE };
enum { HB_SAY_IDLE, HB_SAY_PREPARING, HB_SAY_PLAYING, HB_SAY_HELD,
       HB_SAY_ENDED, HB_SAY_FAILED };
typedef struct {
    uint32_t op;
    const char *const *lines;
    uint32_t count, index;
    uint32_t state, elapsed_ms, error;
} hb_speech_t;
typedef struct { hb_speech_t voice; uint32_t chapter; char book[64]; } hb_speech_book_t;
static inline int hb_speech(hb_speech_t *m) { (void)m; return 0; }
static inline int hb_speech_book(hb_speech_book_t *m) { (void)m; return 0; }
#endif
#include "lvgl/lvgl.h"
#include <string.h>
#include "readalong.h"
#include "readalong_player.h"
#include "ra_ui.h"
#include "ra_search_idx.h"
#include "ra_library.h"
#include "ra_setpanel.h"
#include "ra_widgets.h"
#include "ra_refill.h"
#include "ra_background.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_audio_out.h"
#include "ra_figure.h"
#include "ra_inline.h"
#include "ra_transition.h"
#include "ra_present.h"
#include "ra_orient.h"
#include "ra_rotate.h"
#include "ra_shot.h"
#include "ra_lv_pool.h"
#include "ra_layout.h"
#include "hb_heap.h"
#if defined(__has_include)
#if __has_include("hb_home.h")
#include "hb_home.h"
#define RA_HAVE_HOME 1
#endif
#endif
#ifndef RA_HAVE_HOME
#define RA_HAVE_HOME 0
#endif

#define PKG_ROOT       "/Data/ReadAlong"
#define BOOKS_DIR      PKG_ROOT "/books"
#define STATE_DIR      PKG_ROOT "/state"
#define MAX_BOOKS      12
#define MOCK_FLAG      PKG_ROOT "/.mock_clock"
#define SETTINGS_FILE  STATE_DIR "/settings.cfg"   /* global: theme=light|dark, figures=off */

/* Both chapter views live in the OS heap, not in .bss. The resident loads
 * the image only when the largest free block holds its whole span (code,
 * data and .bss) plus 256 KB, and the device reports a 2 MiB largest block
 * (rc1/rc2a traces: HEAPMAX 0x00200000), so .bss must stay small: a 230 KB
 * view in it pushed 7593ae6 past the gate (HEAVYNO, the app never opened).
 * s_primary is taken at the first book open and freed at unload. */
static chapter_view_t *s_primary;
static chapter_view_t *s_view, *s_extra;
/* The big app state lives in OS heap blocks taken at launch and freed at
 * unload (big_alloc / big_free), not in .bss: see app/ra_lv_conf.h. */
static chapter_load_t *s_loading_p;
#define s_loading (*s_loading_p)
static int s_preparing = -1;
static int s_failed_follow = -1;
static uint32_t s_stage_max_us;
static package_t *s_pkg_p;
#define s_pkg (*s_pkg_p)
static int s_chapter_index = -1;
/* Voice books: the sentence of s_chapter_index the iPod voice is on, or was
 * on when it stopped. Saved as the book's position (no media clock). */
static int s_voice_at;
#define RA_VOICE_POLL_MS 125u
static char s_root[96] = PKG_ROOT;
static ra_ui_t *s_ui;
static ra_library_t *s_lib;

/* ---- F11c: the Home picture behind the Library swipe ----------------------
 * hb_launch_snapshot copies the Home screen RetailOS still shows before our
 * first frame (RC6 resident, hb_home.h). It is held in the OS heap for the
 * session and lent to ra_transition; it is given up (plain wallpaper colour
 * from then on) when a figure needs the room, and freed at unload. Without
 * it, an older resident or a failed copy, the slide uses the wallpaper
 * colour in a buffer held only during the gesture. */
#define RA_HOME_HEAP_MARGIN (256u * 1024u)
static uint16_t *s_home_px;

static void home_snapshot_take(void)
{
#if RA_HAVE_HOME
    uint32_t largest = hb_os_heap_largest();
    if (largest < RA_TR_HOME_BYTES + RA_HOME_HEAP_MARGIN) {
        hb_trace_log("RAHOMESN", 0x0E000000u, largest);
        return;
    }
    s_home_px = (uint16_t *)hb_os_alloc(RA_TR_HOME_BYTES);
    if (!s_home_px) return;
    uint32_t t0 = hb_time_uptime_us();
    int ok = hb_launch_snapshot(s_home_px, HB_LAUNCH_PIXELS);
    hb_trace_log("RAHOMESN", ok ? 1u : 0u, hb_time_uptime_us() - t0);
    if (!ok) {
        hb_os_free(s_home_px);
        s_home_px = NULL;
    }
    ra_trans_set_home(s_home_px);
#endif
}

static void home_snapshot_free(void)
{
    ra_trans_set_home(NULL);
    if (s_home_px) hb_os_free(s_home_px);
    s_home_px = NULL;
}

/* A figure needs need bytes more than the heap has: the Home picture goes
 * (only while no transition borrows it). */
static void home_make_room(uint32_t need)
{
    if (!s_home_px || ra_trans_active() || hb_os_heap_largest() >= need) return;
    home_snapshot_free();
    hb_trace_log("RAHOMESN", 0x0F000000u, hb_os_heap_largest());
}

static int home_supported(void)
{
#if RA_HAVE_HOME
    return hb_shared && hb_shared->platform == HB_PLATFORM && (hb_shared->services & HB_SERVICE_HOME);
#else
    return 0;
#endif
}

/* Library swipe released past 1/3: RetailOS's own Home action, queued. The
 * P8 service keeps narrating in the background; the normal exit callback
 * saves the position. */
static int lib_go_home(void *ctx)
{
    (void)ctx;
#if RA_HAVE_HOME
    int ok = hb_app_request_home();
    hb_trace_log("RAHOME", ok ? 1u : 0u, s_home_px ? 1u : 0u);
    return ok;
#else
    return 0;
#endif
}
static uint32_t s_last_poll_ms;
static uint32_t s_last_autosave_ms;
static uint32_t s_last_pos_trace_ms;
static uint32_t s_ra_media_seq;
static ra_key_nav_t s_key_nav;

typedef struct {
    int broken;
    char id[RA_BOOK_ID_CAP];
    char title[RA_TITLE_CAP];
    char author[RA_AUTHOR_CAP];
    char rel_dir[48];
    int chapter_count;
    int32_t duration_ms;
    int has_stream, vocalizer;
    uint32_t recording;
    int32_t saved_ms;
    int progress;          /* 0..1000, -1 = never opened */
    int finished;
    int cover_ok;
    char cover_hero[64];
    uint8_t cover_px[52 * 72 * 2];
    lv_image_dsc_t cover_dsc;
} book_entry_t;

static book_entry_t *s_books;          /* MAX_BOOKS, big_alloc */
static int s_book_count;
static int s_current_book = -1;
static int s_lib_narrating;        /* Library shown while the current book narrates */
static int s_lib_ended;            /* EOF of this pass, independent of saved completion */
static int s_audio_active;      /* real PCM engine owns the book audio */
static int s_retry_book = -1;
static int s_was_playing;
static int32_t s_lead_rate;         /* sample rate of the open stream, for the F11 lead guard */
static int s_reattaching;
static void open_book_index(int i, int auto_start);
static void tr_pool_step(void);
static void tr_pool_arm(void);

static void playback_checkpoint(void)
{
    if (s_reattaching || ra_playback_background()) ra_refill_service_checkpoint();
    else ra_refill_checkpoint();
}
#define RA_HERO_BYTES (120u * 168u * 2u)
static uint8_t *s_hero_px;             /* RA_HERO_BYTES, big_alloc */
static lv_image_dsc_t s_hero_dsc;
static int s_hero_loaded_idx = -1;

/* ---- package files ------------------------------------------------------- */

static int safe_rel(const char *rel)
{
    if (!rel || !rel[0] || rel[0] == '/') return 0;
    for (const char *p = rel; *p; p++)
        if (p[0] == '.' && p[1] == '.' && (p == rel || p[-1] == '/') && (p[2] == '/' || p[2] == 0)) return 0;
    return 1;
}

static int make_path(const char *rel, char *out, int cap)
{
    if (!safe_rel(rel)) return 0;
    int n = 0;
    for (const char *p = s_root; *p && n < cap - 1; p++) out[n++] = *p;
    if (n >= cap - 2) return 0;
    out[n++] = '/';
    for (const char *p = rel; *p && n < cap - 1; p++) out[n++] = *p;
    out[n] = 0;
    return 1;
}

static int read_pkg_file(const char *rel, char *buf, int cap)
{
    char path[192];
    if (!make_path(rel, path, sizeof path)) return -1;
    uint32_t n = hb_fs_read(path, buf, (uint32_t)cap);
    if (!n || n >= (uint32_t)cap) return -1;
    buf[n] = 0;
    return (int)n;
}

static int load_manifest(void)
{
    /* Called only for a Library scan or a cold open with no live stream.
     * Cancel any abandoned preparation. The UI never borrows cue scratch. */
    s_preparing = -1;
    s_pkg.too_many_chapters = 0;
    char path[192];
    if (!make_path("manifest.json", path, sizeof path)) return 0;
    char *buf = s_loading.cues;
    uint32_t n = hb_fs_read(path, buf, sizeof s_loading.cues);
    if (n >= sizeof s_loading.cues) {
        /* One extra byte distinguishes an exact fit from a truncated file. */
        uint32_t cap = RA_MANIFEST_BYTES + 1u;
        if (hb_os_heap_largest() < cap + 128u * 1024u) return 0;
        buf = hb_os_alloc(cap);
        if (!buf) return 0;
        n = hb_fs_read(path, buf, cap);
    }
    int ok = n && n <= RA_MANIFEST_BYTES && ra_manifest_parse(&s_pkg, buf, (int)n);
    if (buf != s_loading.cues) hb_os_free(buf);
    if (!ok) hb_trace_log("RAMANERR", n, s_pkg.too_many_chapters ? RA_MAX_CHAPTERS : 0);
    return ok;
}

/* (F2 figure code below needs draw.frame_start: declared ahead.) */
static struct {
    uint32_t refresh_start, frame_start, window_start;
    uint32_t full, part, max_full, max_part, frames, sum_us, max_us;
    uint32_t last_us;              /* previous frame, hook to post, always kept */
    int flushed, full_area;
} draw;

/* ---- F2 figures: on-demand viewer ----------------------------------------
 * Pixels stay on disk until a marker is tapped. Then one heap-checked OS block
 * holds the RGB565 file, filled by a private sequential reader at most one
 * 8 KiB read per frame. fig_pump runs at the end of on_frame, after
 * ra_audio_tick and the 10 Hz poll, and reads only when ra_figure_pace()
 * allows it: the frame so far has spent <= RA_FIG_FRAME_US (4 ms), no pinch
 * or pan is redrawing the view, and neither the previous frame (> 25 ms) nor
 * a view redraw asks for a pause (soft, at most 4 frames in a row). Skips are
 * counted in the RAFIGK trace. Each read also holds the refill engine
 * (ra_refill_try_hold), so with the pump-thread refill it never overlaps a
 * segment read; RAFIGK 4 counts frames skipped for that. The zoomed view (one
 * body-sized buffer) and the sharper -2x copy are allocated only when the
 * reader zooms past Fit, each behind hb_os_heap_largest(). Back frees all. */
#define FIG_RESERVE     (128u * 1024u)
#define FIG_CHUNK       8192u
#define FIG_SLOW_FRAME_US 25000u  /* previous frame this long: pause a read */

static int s_figures_on = 1;
static int s_speed = RA_SPEED_1X;   /* settings.cfg speed= (RA_SPEED_*) */
static int s_sleep_min = 0;         /* settings.cfg sleep= (minutes, 0 = off) */
static ra_settings_t s_cfg = {       /* the rest of settings.cfg (font=) */
    .figures_on = 1, .speed = RA_SPEED_1X, .hints = RA_HINTS_ALL,
};

/* ---- F13 orientation (docs/ux/landscape-spec.md 9) -------------------------
 * The app turns the display itself (ui/ra_rotate.c: a 432 x 240 canvas from
 * the OS heap while landscape, copied turned onto the panel) and votes the
 * accelerometer itself (ra_orient_sense over hb_accel_read_raw), so it
 * works on any SDK: the device SDK has neither hb_orientation nor
 * hb_display_set_rotation, which left F13 compiled out on the nano.
 * Each UI frame reads the sensor vote (only in Auto), the
 * pure controller (ui/ra_orient.c) adds the 300 ms settle, the 1000 ms
 * lockout and the never-mid-gesture rule, and the reader re-lays out on its
 * existing objects. Screens with a portrait layout only (Library, Contents,
 * Settings, figure viewer) are shown in portrait. No audio API is called. */
static ra_orient_t s_orient;
static int s_layout;                /* RA_LAYOUT_* the display shows */
static int s_rot_draw;              /* 1: trace the next frame's draw time */
static ra_orient_sense_t s_sense;   /* the app's accelerometer vote */
static int s_home_learned;          /* s_sense.home_x is new: save it when nothing moves */
static uint32_t s_sense_log_ms;     /* last RAORIENT sample line */
static uint32_t s_rot_retry_ms;     /* after a refused turn: not before this */
static int s_rot_noticed;           /* the refusal notice was shown */
static void apply_layout(int layout);

static ra_figure_t *s_fig;
static fig_meta_t s_fig_cur;
static uint8_t *s_fig_px;           /* shown pixels (OS heap) */
static uint32_t s_fig_px_bytes;
static lv_image_dsc_t s_fig_dsc;
static uint8_t *s_fig_load;         /* being filled */
static uint32_t s_fig_need, s_fig_got;
static int s_fig_load_detail;
static void *s_fig_view;
static lv_timer_t *s_fig_touch_timer;
static uint32_t s_fig_touch_seq;
static int s_fig_pinching;
static int s_fig_pxy[4];
static uint32_t s_fig_max_us;
static ra_figure_pace_t s_fig_pace;
static int s_fig_pace_logged;      /* first skip of each kind traced per load */
static uint32_t s_fig_refill_skips; /* frames skipped while the refill pump held the engine */
static int s_fig_wait;              /* F11b: the first load waits for the slide's snapshots */

typedef void (*fig_fobj_open_fn) (void *o, const char *path, int a2, int a3,
                                  uint32_t a4, uint32_t a5, void *a6);
typedef void (*fig_fobj_close_fn)(void *o);
typedef int  (*fig_fobj_ready_fn)(void *o);
typedef int  (*fig_fobj_read_fn) (void *o, uint32_t n, void *buf, uint32_t *got);
/* Same OS file-object calls as ra_audio.c's prefetch reader, on a separate
 * static object + cache so the two never share state. */
#define FIG_FOBJ_OPEN  ((fig_fobj_open_fn) (0x084137a8u | 1u))
#define FIG_FOBJ_CLOSE ((fig_fobj_close_fn)(0x08423be0u | 1u))
#define FIG_FOBJ_READY ((fig_fobj_ready_fn)(0x08417e18u | 1u))
#define FIG_FOBJ_READ  ((fig_fobj_read_fn) (0x0841cddcu | 1u))
static uint8_t s_fig_rd_obj[0x400] __attribute__((aligned(8)));
static uint8_t s_fig_rd_cache[0x1010] __attribute__((aligned(32)));
static int s_fig_rd_live;

static void fig_rd_close(void)
{
    if (!s_fig_rd_live) return;
    FIG_FOBJ_CLOSE(s_fig_rd_obj);
    s_fig_rd_live = 0;
}

static int fig_rd_open(const char *path)
{
    fig_rd_close();
    memset(s_fig_rd_cache, 0, sizeof s_fig_rd_cache);
    FIG_FOBJ_OPEN(s_fig_rd_obj, path, 1, 0, 0x1000, 1, s_fig_rd_cache);
    if (FIG_FOBJ_READY(s_fig_rd_obj)) { s_fig_rd_live = 1; return 1; }
    FIG_FOBJ_CLOSE(s_fig_rd_obj);
    return 0;
}

static int32_t fig_rd_read(void *buf, uint32_t n)
{
    if (!s_fig_rd_live) return -1;
    uint64_t got64 = 0;
    if (FIG_FOBJ_READ(s_fig_rd_obj, n, buf, (uint32_t *)&got64) != 0) return -1;
    uint32_t got = (uint32_t)got64;
    return got > n ? -1 : (int32_t)got;
}

static uint32_t fig_kb(uint32_t bytes) { return (bytes + 1023u) / 1024u; }

static void fig_free_block(uint8_t **p, uint32_t *bytes)
{
    if (*p) {
        hb_os_free(*p);
        *p = 0;
    }
    if (bytes) *bytes = 0;
}

static void fig_stop_load(void)
{
    fig_rd_close();
    if (s_fig_load) { hb_os_free(s_fig_load); s_fig_load = 0; }
    s_fig_need = s_fig_got = 0;
}

/* Unload hook (also called on close): every OS block the figure path holds. */
static void fig_free_all(void)
{
    fig_stop_load();
    fig_free_block(&s_fig_px, &s_fig_px_bytes);
    if (s_fig_view) { hb_os_free(s_fig_view); s_fig_view = 0; }
}

static int fig_start_load(const char *rel, uint32_t w, uint32_t h, int detail)
{
    uint32_t need = w * h * 2u;
    home_make_room(need + FIG_RESERVE);
    uint32_t largest = hb_os_heap_largest();
    if (largest < need + FIG_RESERVE) {
        hb_trace_log("RAFIG", 0x04000000u | fig_kb(need), largest);
        return -1;
    }
    char path[192];
    if (!make_path(rel, path, sizeof path) || !fig_rd_open(path)) {
        hb_trace_log("RAFIG", 0x0E000000u, 0);
        return -2;
    }
    s_fig_load = (uint8_t *)hb_os_alloc(need);
    if (!s_fig_load) {
        fig_rd_close();
        hb_trace_log("RAFIG", 0x04000000u | fig_kb(need), hb_os_heap_largest());
        return -1;
    }
    s_fig_need = need;
    s_fig_got = 0;
    s_fig_load_detail = detail;
    ra_figure_pace_reset(&s_fig_pace, s_fig);
    s_fig_pace_logged = 0;
    s_fig_refill_skips = 0;
    return 0;
}

static void fig_set_dsc(lv_image_dsc_t *d, uint8_t *px, uint32_t w, uint32_t h)
{
    memset(d, 0, sizeof *d);
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = w;
    d->header.h = h;
    d->header.stride = w * 2u;
    d->data = px;
    d->data_size = w * h * 2u;
}

/* At most one bounded read per frame, called last in on_frame (after the
 * audio tick and the poll), so frame_start really measures this frame. */
static void fig_pump(void)
{
    if (!s_fig || !s_fig_load || !s_fig_rd_live) return;
    uint32_t t0 = hb_time_uptime_us();
    uint32_t spent = t0 - draw.frame_start;
    uint32_t sb = s_fig_pace.skip_budget, sy = s_fig_pace.skip_busy;
    if (!ra_figure_pace(&s_fig_pace, s_fig, spent, draw.last_us > FIG_SLOW_FRAME_US)) {
        /* RAFIGK 1 = over budget (b = us spent), 2 = busy (b = prev frame us). */
        if (s_fig_pace.skip_budget != sb && !(s_fig_pace_logged & 1)) {
            s_fig_pace_logged |= 1;
            hb_trace_log("RAFIGK", 1u, spent);
        } else if (s_fig_pace.skip_busy != sy && !(s_fig_pace_logged & 2)) {
            s_fig_pace_logged |= 2;
            hb_trace_log("RAFIGK", 2u, draw.last_us);
        }
        return;
    }
    /* The refill runs on its own pump thread (RA_REFILL_WORKER), not in this
     * frame, so the frame budget above no longer covers it. Hold the engine
     * for the one read so it never overlaps a refill's segment read; while the
     * pump owns it, skip this frame (it retries in 10 ms, we in one frame). */
    if (!ra_refill_try_hold()) {
        s_fig_refill_skips++;
        if (!(s_fig_pace_logged & 4)) {
            s_fig_pace_logged |= 4;
            hb_trace_log("RAFIGK", 4u, s_fig_got);
        }
        return;
    }
    uint32_t want = s_fig_need - s_fig_got;
    if (want > FIG_CHUNK) want = FIG_CHUNK;
    int32_t got = fig_rd_read(s_fig_load + s_fig_got, want);
    ra_refill_release();
    uint32_t us = hb_time_uptime_us() - t0;
    if (us > s_fig_max_us) s_fig_max_us = us;
    if (got <= 0) {
        int detail = s_fig_load_detail;
        hb_trace_log("RAFIG", 0x0E000000u | s_fig_got, (uint32_t)got);
        fig_stop_load();
        if (!detail) ra_figure_set_message(s_fig, "Could not read this figure");
        if (!detail && s_ui) ra_ui_figure_ready(s_ui);
        return;
    }
    s_fig_got += (uint32_t)got;
    if (s_fig_got < s_fig_need) return;
    fig_rd_close();
    /* RAFIGK 3: a = 0x03000000 | reads, b = over-budget skips << 16 | busy skips. */
    hb_trace_log("RAFIGK", 0x03000000u | (s_fig_pace.reads & 0xffffffu),
                 (s_fig_pace.skip_budget << 16) | (s_fig_pace.skip_busy & 0xffffu));
    if (s_fig_refill_skips) hb_trace_log("RAFIGK", 0x04000000u | s_fig_refill_skips, s_fig_got);
    lv_image_dsc_t d;
    if (s_fig_load_detail) {
        fig_set_dsc(&d, s_fig_load, s_fig_cur.w2, s_fig_cur.h2);
        static lv_image_dsc_t detail_dsc;
        detail_dsc = d;
        ra_figure_set_image(s_fig, &detail_dsc);      /* detaches the base first */
        fig_free_block(&s_fig_px, &s_fig_px_bytes);
        s_fig_dsc = detail_dsc;
        ra_figure_set_image(s_fig, &s_fig_dsc);
        hb_trace_log("RAFIG", 0x03000000u | fig_kb(s_fig_need), s_fig_max_us);
    } else {
        fig_set_dsc(&s_fig_dsc, s_fig_load, s_fig_cur.w, s_fig_cur.h);
        ra_figure_set_image(s_fig, &s_fig_dsc);
        if (s_ui) ra_ui_figure_ready(s_ui);   /* a zoom from the row plays now, figure and all */
        hb_trace_log("RAFIG", 0x02000000u | fig_kb(s_fig_need), s_fig_max_us);
    }
    s_fig_px = s_fig_load;
    s_fig_px_bytes = s_fig_need;
    s_fig_load = 0;
    s_fig_need = s_fig_got = 0;
}

/* Two-finger input: the resident copies every OS finger queue into
 * hb_shared->touch_snap at each touch event. Read it at ~30 Hz only while
 * the viewer is open; a torn copy (seq moved) is skipped. */
static void fig_touch_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_fig || !hb_shared || hb_shared->touch_snap.magic != HB_TOUCH_SNAP_MAGIC) return;
    volatile hb_touch_snap_t *ts = &hb_shared->touch_snap;
    uint32_t seq = ts->seq;
    if (seq == s_fig_touch_seq) return;
    int32_t f[8][4];
    for (int q = 0; q < 8; q++)
        for (int k = 0; k < 4; k++) f[q][k] = ts->finger[q][k];
    if (ts->seq != seq) return;
    s_fig_touch_seq = seq;
    int n = 0, xy[4] = { 0, 0, 0, 0 };
    for (int q = 0; q < 8; q++) {
        int32_t st = f[q][1];
        if (st != 0 && st != 2) continue;          /* down or move */
        if (n < 2) { xy[n * 2] = f[q][2]; xy[n * 2 + 1] = f[q][3]; }
        n++;
    }
    if (n >= 2) {
        int phase = s_fig_pinching ? RA_FIG_PINCH_MOVE : RA_FIG_PINCH_BEGIN;
        if (!s_fig_pinching) hb_trace_log("RAFIGT", 1u, (uint32_t)ra_figure_zoom(s_fig));
        s_fig_pinching = 1;
        memcpy(s_fig_pxy, xy, sizeof xy);
        ra_figure_pinch(s_fig, phase, xy[0], xy[1], xy[2], xy[3]);
    } else if (s_fig_pinching) {
        s_fig_pinching = 0;
        ra_figure_pinch(s_fig, RA_FIG_PINCH_END, s_fig_pxy[0], s_fig_pxy[1], s_fig_pxy[2], s_fig_pxy[3]);
        hb_trace_log("RAFIGT", 2u, (uint32_t)ra_figure_zoom(s_fig) | (ra_figure_apply_count(s_fig) << 16));
    }
}

static void fig_close_now(void)
{
    if (!s_fig) return;
    if (s_ui) ra_ui_figure_cancel(s_ui);
    if (s_fig_touch_timer) { lv_timer_delete(s_fig_touch_timer); s_fig_touch_timer = 0; }
    uint32_t held = s_fig_px_bytes + s_fig_need + (s_fig_view ? (uint32_t)RA_FIG_VIEW_BYTES : 0u);
    ra_figure_destroy(s_fig);            /* the image goes before its pixels */
    s_fig = 0;
    s_fig_wait = 0;
    fig_free_all();
    s_fig_pinching = 0;
    memset(&s_fig_dsc, 0, sizeof s_fig_dsc);
    if (s_ui) lv_obj_remove_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
    hb_trace_log("RAFIG", 0x05000000u | fig_kb(held), hb_os_heap_largest());
}

static int fig_close_sw(void *p) { (void)p; int had = s_fig != 0; fig_close_now(); return had; }
/* F11b: Back zooms the viewer into its row (or slides it off). */
static void fig_close_async(void *p) { (void)p; if (s_fig) ra_ui_close_figure(s_ui, fig_close_sw, NULL); }
static void fig_cb_close(void *ctx) { (void)ctx; lv_async_call(fig_close_async, NULL); }

static void fig_cb_want_detail(void *ctx)
{
    (void)ctx;
    if (!s_fig || !s_fig_cur.file2x[0] || s_fig_load || s_fig_wait) return;
    fig_start_load(s_fig_cur.file2x, s_fig_cur.w2, s_fig_cur.h2, 1);
}

static void *fig_cb_view_alloc(void *ctx, uint32_t bytes)
{
    (void)ctx;
    home_make_room(bytes + FIG_RESERVE);
    uint32_t largest = hb_os_heap_largest();
    if (largest < bytes + FIG_RESERVE) {
        hb_trace_log("RAFIG", 0x04000000u | fig_kb(bytes), largest);
        return 0;
    }
    s_fig_view = hb_os_alloc(bytes);
    hb_trace_log("RAFIG", 0x06000000u | fig_kb(bytes), hb_os_heap_largest());
    return s_fig_view;
}

static void fig_cb_view_free(void *ctx, void *p)
{
    (void)ctx;
    if (p && p == s_fig_view) { hb_os_free(p); s_fig_view = 0; }
}

static void fig_cb_status(void *ctx, const char *text) { (void)ctx; (void)text; }

/* N of a "[Figure N]" marker line, 0 otherwise. */
static int marker_number(const char *t)
{
    if (!t || strncmp(t, "[Figure ", 8)) return 0;
    int n = 0;
    for (t += 8; *t >= '0' && *t <= '9' && n < 100000; t++) n = n * 10 + (*t - '0');
    return n;
}

static void open_fig_meta(const fig_meta_t *meta, int number, int slot, int sentence);

/* ---- Inline images (ui/ra_inline.h) --------------------------------------
 * The page's equation/symbol rows get their pixels after the page is built:
 * inl_pump asks the reader for a missing image and streams its small packed
 * file (at most RA_INLINE_MAX_BYTES, usually 1-4 KiB) through the figure
 * reader, one FIG_CHUNK read per frame under the same ra_figure_pace budget
 * and refill hold as fig_pump, only while no figure viewer is open. Both the
 * file buffer and the A8 pixels live in the LVGL heap (released with the app)
 * behind a free-space reserve (ra_inline.c); a page change frees what the new
 * page does not show. */
static uint8_t *s_inl_buf;
static uint32_t s_inl_need, s_inl_got;
static int s_inl_k = -1;
static const ra_inline_map_t *s_inl_map;
static const ra_inline_img_t *s_inl_img;
static ra_figure_pace_t s_inl_pace;
static uint32_t s_inl_loads, s_inl_fails;

static void inl_abort(void)
{
    if (s_inl_k >= 0 && !s_fig_load) fig_rd_close();
    if (s_inl_buf) { lv_free(s_inl_buf); s_inl_buf = 0; }
    s_inl_k = -1;
    s_inl_need = s_inl_got = 0;
}

static void inl_pump(void)
{
    if (!s_ui) return;
    ra_inline_view_t *v = ra_ui_inline(s_ui);
    if (s_inl_k < 0) {
        const ra_inline_img_t *im = 0;
        int k = ra_inline_wanted(v, &im);
        if (k < 0 || !im) return;
        char path[192];
        uint32_t need = ra_inline_packed_bytes(im);
        if (!need || need > RA_INLINE_MAX_BYTES || !make_path(im->file, path, sizeof path) ||
            !fig_rd_open(path)) {
            ra_inline_fail(v, k);
            s_inl_fails++;
            hb_trace_log("RAINL", 0x0E000000u | (uint32_t)k, need);
            return;
        }
        s_inl_buf = (uint8_t *)ra_inline_alloc(v, need);
        if (!s_inl_buf) { fig_rd_close(); ra_inline_fail(v, k); s_inl_fails++; return; }
        s_inl_k = k;
        s_inl_img = im;
        s_inl_map = ra_inline_view_map(v);
        s_inl_need = need;
        s_inl_got = 0;
        ra_figure_pace_reset(&s_inl_pace, 0);
        return;                            /* opening was this frame's file work */
    }
    if (ra_inline_view_map(v) != s_inl_map) { inl_abort(); return; }   /* chapter changed */
    uint32_t spent = hb_time_uptime_us() - draw.frame_start;
    if (!ra_figure_pace(&s_inl_pace, 0, spent, draw.last_us > FIG_SLOW_FRAME_US)) return;
    if (!ra_refill_try_hold()) return;
    uint32_t want = s_inl_need - s_inl_got;
    if (want > FIG_CHUNK) want = FIG_CHUNK;
    int32_t got = fig_rd_read(s_inl_buf + s_inl_got, want);
    ra_refill_release();
    if (got <= 0) {
        ra_inline_fail(v, s_inl_k);
        s_inl_fails++;
        hb_trace_log("RAINL", 0x0E000000u | (uint32_t)s_inl_k, s_inl_got);
        inl_abort();
        return;
    }
    s_inl_got += (uint32_t)got;
    if (s_inl_got < s_inl_need) return;
    fig_rd_close();
    /* Still the same image on the page? deliver() checks the row, the size
     * and the heap; a page turned meanwhile just drops the bytes. */
    if (ra_inline_deliver(v, s_inl_k, s_inl_buf, s_inl_need) == 0) s_inl_loads++;
    else s_inl_fails++;
    lv_free(s_inl_buf);
    s_inl_buf = 0;
    s_inl_k = -1;
    s_inl_need = s_inl_got = 0;
}

static void cb_open_figure(void *ctx, int slot, int sentence)
{
    (void)ctx;
    if (!s_view || slot < 0 || slot >= s_view->fig_count) return;
    int number = sentence >= 0 && sentence < s_view->chapter.sentence_count ? marker_number(s_view->lines[sentence]) : 0;
    open_fig_meta(&s_view->figs[slot], number, slot, sentence);
}

/* ---- Contents Figures section ----------------------------------------------
 * Every figure of the book in reading order, found after the book opens one
 * chapter per frame (only chapters whose manifest names a .figs file), never
 * while a chapter is being prepared or a figure is open. A step reads that
 * chapter's .figs into the idle cue scratch and its text into the idle
 * second view (or, with none, a short-lived OS heap block), then keeps each
 * listed marker: chapter, N, a caption and the .figs row. */
typedef struct {
    uint8_t chapter;
    uint16_t number;
    char caption[64];
    fig_meta_t meta;
} book_fig_t;
static book_fig_t *s_bfig;             /* RA_UI_MAX_FIGURES, big_alloc */
static fig_meta_t *s_bfig_rows;        /* RA_FIG_MAX, big_alloc */
static int s_bfig_count;
static int s_bfig_next = -1;        /* next chapter to look at, -1 when done */

/* Caption: the next line "Figure N. text" when it is this figure's own
 * caption, else the marker's words after "[Figure N] ". Cut at a UTF-8
 * character boundary. */
static void bfig_caption(book_fig_t *b, const char *marker, const char *next)
{
    const char *c = strchr(marker, ']');
    c = c ? c + 1 : marker;
    if (next && !strncmp(next, "Figure ", 7)) {
        const char *p = next + 7;
        int n = 0, digits = 0;
        for (; *p >= '0' && *p <= '9' && digits < 6; p++, digits++) n = n * 10 + (*p - '0');
        if (digits && n == b->number && (*p == '.' || *p == ':')) c = p + 1;
    }
    while (*c == ' ') c++;
    int n = 0;
    while (c[n] && n < (int)sizeof b->caption - 1) n++;
    if (c[n]) while (n > 0 && ((unsigned char)c[n] & 0xc0) == 0x80) n--;
    memcpy(b->caption, c, (size_t)n);
    b->caption[n] = 0;
}

static void bfig_scan_chapter(int ci)
{
    const chapter_meta_t *m = &s_pkg.chapters[ci];
    chapter_view_t *spare = s_view == s_primary ? s_extra : s_primary;
    /* The .figs rows of this chapter, parsed by the loader's own rules. */
    fig_meta_t *rows = s_bfig_rows;
    int nrows = 0;
    char *fbuf = s_loading.cues;           /* idle: s_preparing < 0 */
    if (read_pkg_file(m->figs, fbuf, sizeof s_loading.cues) <= 0) return;
    for (char *cur = fbuf; *cur && nrows < RA_FIG_MAX;) {
        char *line = cur;
        while (*cur && *cur != '\n') cur++;
        if (*cur) *cur++ = 0;
        int len = (int)strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = 0;
        if (!*line || *line == '#') continue;
        if (fig_parse_row(&rows[nrows], line)) nrows++;
    }
    if (!nrows) return;
    char *text = spare ? spare->text : 0;
    uint32_t cap = spare ? sizeof spare->text : 0;
    void *heap = 0;
    if (!text) {
        cap = sizeof s_primary->text;
        if (hb_os_heap_largest() < cap + 128u * 1024u) return;
        heap = hb_os_alloc(cap);
        if (!heap) return;
        text = heap;
    }
    if (read_pkg_file(m->text, text, (int)cap) > 0) {
        int pending = -1;
        const char *prev = 0;
        for (char *cur = text; *cur;) {
            char *line = cur;
            while (*cur && *cur != '\n') cur++;
            if (*cur) *cur++ = 0;
            int len = (int)strlen(line);
            while (len && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t')) line[--len] = 0;
            if (!*line) continue;
            if (pending >= 0) { bfig_caption(&s_bfig[pending], prev, line); pending = -1; }
            if (s_bfig_count >= RA_UI_MAX_FIGURES || strncmp(line, "[Figure ", 8)) continue;
            char tid[RA_TEXT_ID_CAP];
            if (ra_make_text_id(m->id, line, tid) != 0) continue;
            for (int k = 0; k < nrows; k++) {
                if (strcmp(rows[k].id, tid)) continue;
                book_fig_t *b = &s_bfig[s_bfig_count];
                b->chapter = (uint8_t)ci;
                b->number = (uint16_t)marker_number(line);
                b->meta = rows[k];
                bfig_caption(b, line, 0);
                prev = line;
                pending = s_bfig_count++;
                break;
            }
        }
    }
    if (heap) hb_os_free(heap);
}

/* One chapter with figures per frame; Contents rebuilds when it is done. */
static void book_figures_step(void)
{
    if (s_bfig_next < 0 || !s_ui || s_preparing >= 0 || s_fig || s_bfig_count >= RA_UI_MAX_FIGURES) return;
    while (s_bfig_next < s_pkg.chapter_count && !(s_pkg.chapters[s_bfig_next].figs &&
                                                  s_pkg.chapters[s_bfig_next].figs[0]))
        s_bfig_next++;
    if (s_bfig_next < s_pkg.chapter_count) {
        uint32_t t0 = hb_time_uptime_us();
        bfig_scan_chapter(s_bfig_next++);
        playback_checkpoint();
        hb_trace_log("RAFIGIX", (uint32_t)s_bfig_count, hb_time_uptime_us() - t0);
        return;
    }
    s_bfig_next = -1;
    hb_trace_log("RAFIGIX", (uint32_t)s_bfig_count | 0x10000u, 0);
    ra_ui_figures_changed(s_ui);
}

static int cb_figure_count(void *ctx)
{
    (void)ctx;
    return s_bfig_count;
}

static int cb_figure_info(void *ctx, int index, ra_ui_figure_info_t *out)
{
    (void)ctx;
    if (!out || index < 0 || index >= s_bfig_count) return -1;
    out->chapter = s_bfig[index].chapter;
    out->number = s_bfig[index].number;
    memcpy(out->caption, s_bfig[index].caption, sizeof out->caption);
    return 0;
}

static void cb_open_book_figure(void *ctx, int index)
{
    (void)ctx;
    if (index < 0 || index >= s_bfig_count) return;
    open_fig_meta(&s_bfig[index].meta, s_bfig[index].number, index, -1);
}

/* The viewer's first (Fit) load; a failure shows in the viewer. */
static void fig_load_first(void)
{
    int rc = fig_start_load(s_fig_cur.file, s_fig_cur.w, s_fig_cur.h, 0);
    if (rc == -1) ra_figure_set_message(s_fig, "Not enough memory for this figure");
    else if (rc != 0) ra_figure_set_message(s_fig, "Could not read this figure");
    if (rc != 0 && s_ui) ra_ui_figure_ready(s_ui);
}

static void open_fig_meta(const fig_meta_t *meta, int number, int slot, int sentence)
{
    apply_layout(RA_LAYOUT_PORTRAIT);     /* F13: the viewer is portrait only */
    if (s_fig) fig_close_now();
    inl_abort();                          /* the viewer takes the paced reader */
    s_fig_cur = *meta;
    ra_figure_cbs_t fc;
    memset(&fc, 0, sizeof fc);
    fc.close = fig_cb_close;
    fc.want_detail = fig_cb_want_detail;
    fc.status = fig_cb_status;
    fc.view_alloc = fig_cb_view_alloc;
    fc.view_free = fig_cb_view_free;
    s_fig = ra_figure_create(lv_screen_active(), &fc, s_fig_cur.w, s_fig_cur.h);
    if (!s_fig) return;
    s_fig_max_us = 0;
    {
        char ft[24];
        lv_snprintf(ft, sizeof ft, "Figure %d", number > 0 ? number : slot + 1);
        ra_figure_set_title(s_fig, ft, s_ui ? ra_ui_state(s_ui)->playing : 0);
    }
    /* A zoom from a figure row keeps the viewer hidden until the figure is
     * in (ra_ui_figure_ready), then the zoom hides the reader. */
    if (s_ui && !ra_ui_figure_defer(s_ui, ra_figure_root(s_fig))) lv_obj_add_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
    hb_trace_log("RAFIG", 0x01000000u | ((uint32_t)slot << 16) | (uint32_t)(sentence & 0xffff), hb_os_heap_largest());
    /* F11b: opened inside a slide or zoom, its two snapshots are still
     * held: the figure's block is taken (and its heap checked) once they
     * are freed, and nothing streams under the moving frames. */
    s_fig_wait = ra_trans_bytes_held() != 0;
    if (!s_fig_wait) fig_load_first();
    s_fig_touch_seq = (hb_shared && hb_shared->touch_snap.magic == HB_TOUCH_SNAP_MAGIC) ? hb_shared->touch_snap.seq : 0;
    s_fig_pinching = 0;
    s_fig_touch_timer = lv_timer_create(fig_touch_cb, 33, NULL);
}


/* Reserve only after audio has had first use of the OS heap. Keep a
 * stable second view for the lifetime of the UI. The resident owns its
 * release on Home or unload, including cached relaunch. */
/* The first view, at the first book open; kept until unload. */
static void reserve_primary(void)
{
    if (s_primary) return;
    uint32_t largest = hb_os_heap_largest();
    if (largest >= sizeof *s_primary + 128u * 1024u)
        s_primary = hb_os_alloc(sizeof *s_primary);
    if (s_primary) memset(s_primary, 0, sizeof *s_primary);
    hb_trace_log("RAVIEW", s_primary ? (uint32_t)sizeof *s_primary : 0u, largest);
}

static void release_primary(void)
{
    if (!s_primary) return;
    if (s_view == s_primary) s_view = NULL;
    hb_os_free(s_primary);
    s_primary = NULL;
}

static void reserve_chapter(void)
{
    if (s_extra || s_pkg.chapter_count < 2 || !hb_shared || HB_APP_AUX_BLOCK) return;
    if (hb_os_heap_largest() < sizeof *s_extra + 128u * 1024u) return;
    s_extra = hb_os_alloc(sizeof *s_extra);
    if (s_extra) HB_APP_AUX_BLOCK = s_extra;
}

/* Cold open and explicit navigation can complete synchronously. Normal
 * playback advances one step at a time, always in the non-visible view.
 * A malformed chapter must not destroy the text the UI is borrowing. */
static int prepare_chapter(int index, int synchronous)
{
    if (index < 0 || index >= s_pkg.chapter_count) return -1;
    if (index != s_preparing || (synchronous && s_loading.phase == CH_FAILED)) {
        reserve_primary();
        chapter_view_t *target = s_primary;
        if (s_primary && s_view == s_primary) {
            reserve_chapter();
            target = s_extra;
        }
        if (!target) {
            s_preparing = index;
            s_loading.phase = CH_FAILED;
            hb_trace_log("RACHERR", index, 0);
            return -1;
        }
        chapter_begin(&s_loading, target, &s_pkg.chapters[index]);
        s_loading.figures_on = s_figures_on;
        s_preparing = index;
        s_stage_max_us = 0;
    }
    if (s_loading.phase == CH_READY) return 1;
    if (s_loading.phase == CH_FAILED) return -1;
    int status;
    do {
        uint32_t start = hb_time_uptime_us();
        status = chapter_step(&s_loading, read_pkg_file, ra_ui_paginate_step);
        uint32_t cost = hb_time_uptime_us() - start;
        if (cost > s_stage_max_us) s_stage_max_us = cost;
        if (synchronous && !status && s_loading.phase == CH_PAGES)
            playback_checkpoint();
    } while (synchronous && status == 0);
    if (status) hb_trace_log(status < 0 ? "RACHERR" : "RACHRDY", index, s_stage_max_us);
    return status;
}

static void use_prepared_chapter(void)
{
    s_view = s_loading.view;
    s_chapter_index = s_preparing;
    s_preparing = s_failed_follow = -1;
    if (s_view->fig_count || s_view->fig_dropped)
        hb_trace_log("RAFIGS", (uint32_t)s_view->fig_count, (uint32_t)s_view->fig_dropped);
}

/* ---- persistence --------------------------------------------------------- */

static void state_path_for(const char *book_id, char *out, int cap)
{
    int n = 0;
    const char *pre = STATE_DIR "/";
    for (const char *p = pre; *p && n < cap - 1; p++) out[n++] = *p;
    for (const char *p = book_id; *p && n < cap - 8; p++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) c = '_';
        out[n++] = c;
    }
    const char *suf = ".pos";
    for (const char *p = suf; *p && n < cap - 1; p++) out[n++] = *p;
    out[n] = 0;
}

static int parse_i32_line(const char *s, int32_t *out)
{
    long v = 0;
    int any = 0;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    for (; *s >= '0' && *s <= '9'; s++) { v = v * 10 + (*s - '0'); any = 1; if (v > 0x7fffffffL) return 0; }
    if (!any) return 0;
    *out = (int32_t)(neg ? -v : v);
    return 1;
}

/* Bookmarks (goals F9): STATE_DIR/<book>.bm beside the .pos file. Written
 * whole from the UI callback on a hold or a Contents removal (a user
 * action, never the refill path), read once when the book opens. */
static void bookmark_path_for(const char *book_id, char *out, int cap)
{
    state_path_for(book_id, out, cap);
    int n = (int)strlen(out);
    if (n >= 4 && n + 0 < cap) { out[n - 3] = 'b'; out[n - 2] = 'm'; out[n - 1] = 0; }
}

static char s_bm_buf[RA_UI_BOOKMARK_FILE_CAP];
static void stage_export(void);
static void flush_export(void);
static int narrating_now(void);
static int32_t tr_lead_ms(void);

static void cb_bookmarks_changed(void *ctx)
{
    (void)ctx;
    if (!s_ui || s_current_book < 0 || s_current_book >= s_book_count) return;
    char path[128];
    bookmark_path_for(s_books[s_current_book].id, path, sizeof path);
    int n = ra_ui_bookmarks_format(s_ui, s_bm_buf, (int)sizeof s_bm_buf);
    if (n > 0) hb_fs_write(path, s_bm_buf, (uint32_t)n);
    hb_trace_log("RABM", (uint32_t)ra_ui_bookmark_count(s_ui), (uint32_t)(n > 0 ? n : 0));
    stage_export();
    if (!narrating_now()) flush_export();
}

/* Search (ui/ra_search.h): search.idx in one OS heap block while the panel
 * is open, and one chapter's text for the result rows in another, read at
 * most once a frame and never while the lead is low. Both are freed on
 * close: nothing is held while reading. */
static uint8_t *s_sx_buf;
static char *s_lt_text;
static int s_lt_ch = -1;
static uint32_t s_lt_ms;

static const void *cb_search_index(void *ctx, uint32_t *len)
{
    (void)ctx;
    char path[192];
    if (s_sx_buf || !make_path("search.idx", path, sizeof path)) return NULL;
    uint32_t size = hb_fs_size(path);
    if (size < 32 || size > 1024u * 1024u) return NULL;
    uint32_t largest = hb_os_heap_largest();
    if (largest < size + 128u * 1024u) {
        hb_trace_log("RASX", 0x80000000u | (size >> 10), largest);
        return NULL;
    }
    s_sx_buf = hb_os_alloc(size);
    if (!s_sx_buf) return NULL;
    uint32_t t0 = hb_time_uptime_us();
    if (hb_fs_read(path, s_sx_buf, size) != size) {
        hb_os_free(s_sx_buf);
        s_sx_buf = 0;
        return NULL;
    }
    /* RASX a = bytes, b = read us */
    hb_trace_log("RASX", size, hb_time_uptime_us() - t0);
    *len = size;
    return s_sx_buf;
}

static void cb_search_release(void *ctx)
{
    (void)ctx;
    if (s_sx_buf) hb_os_free(s_sx_buf);
    if (s_lt_text) hb_os_free(s_lt_text);
    s_sx_buf = 0;
    s_lt_text = 0;
    s_lt_ch = -1;
}

static int cb_line_text(void *ctx, int ch, int line, char *buf, int cap)
{
    (void)ctx;
    if (ch < 0 || ch >= s_pkg.chapter_count) return -1;
    if (!s_lt_text || s_lt_ch != ch) {
        int32_t lead = tr_lead_ms();
        uint32_t now = hb_time_uptime_ms();
        if ((lead >= 0 && lead < RA_TR_MIN_LEAD_MS) || (s_lt_ch >= 0 && now - s_lt_ms < 30u)) return 1;
        uint32_t cap_text = sizeof s_primary->text;
        if (!s_lt_text) {
            if (hb_os_heap_largest() < cap_text + 128u * 1024u) return -1;
            s_lt_text = hb_os_alloc(cap_text);
            if (!s_lt_text) return -1;
        }
        s_lt_ch = -1;
        if (read_pkg_file(s_pkg.chapters[ch].text, s_lt_text, (int)cap_text) <= 0) return -1;
        s_lt_ch = ch;
        s_lt_ms = now;
    }
    return ra_sx_line_of(s_lt_text, line, buf, cap);
}

/* Bookmarks + notes for the Mac: <package>/bookmarks.txt. Formatted here
 * (no I/O) on each change and written at once when our narration is not
 * playing. While it plays the write waits for the next pause, the reader
 * closing (Library or Home/unload) or a book opening, and even then only
 * with a healthy lead. The flag lives in RAM, so opening a book also
 * reconciles the file with its .bm (the source of truth): an export lost
 * to an unload with a low lead is rewritten on the next open. */
static char s_export_buf[RA_UI_EXPORT_CAP];
static char s_export_path[192];
static int s_export_len, s_export_pending;

static void stage_export(void)
{
    if (!s_ui) return;
    int n = ra_ui_bookmarks_export(s_ui, s_export_buf, (int)sizeof s_export_buf);
    if (n <= 0 || !make_path(RA_UI_EXPORT_FILE, s_export_path, sizeof s_export_path)) return;
    s_export_len = n;
    s_export_pending = 1;
}

static int narrating_now(void)
{
    return s_audio_active && s_was_playing && !ra_playback_background();
}

static void flush_export(void)
{
    if (!s_export_pending) return;
    int32_t lead = tr_lead_ms();
    if (lead >= 0 && lead < RA_TR_MIN_LEAD_MS) {           /* try again at the next close */
        hb_trace_log("RAEXP", 0xffffffffu, (uint32_t)lead);
        return;
    }
    s_export_pending = 0;
    int ok = hb_fs_write(s_export_path, s_export_buf, (uint32_t)s_export_len);
    hb_trace_log("RAEXP", (uint32_t)s_export_len, (uint32_t)ok);
}

/* Book open (before narration starts): rewrite bookmarks.txt when it does
 * not match the bookmarks just loaded. One stat, at most one 4 KB read
 * into a transient OS block, freed before returning. */
static void reconcile_export(void)
{
    if (!s_ui) return;
    char path[192];
    if (!make_path(RA_UI_EXPORT_FILE, path, sizeof path)) return;
    int exists = hb_fs_exists(path);
    if (ra_ui_bookmark_count(s_ui) == 0 && !exists) return;   /* never bookmarked: no file */
    stage_export();
    if (!s_export_pending) return;
    int same = 0;
    if (exists && hb_fs_size(path) == (uint32_t)s_export_len) {
        char *old = hb_os_alloc((uint32_t)s_export_len);
        if (old) {
            same = hb_fs_read(path, old, (uint32_t)s_export_len) == (uint32_t)s_export_len &&
                   memcmp(old, s_export_buf, (size_t)s_export_len) == 0;
            hb_os_free(old);
        }
    }
    if (same) { s_export_pending = 0; return; }
    hb_trace_log("RAEXPR", (uint32_t)s_export_len, (uint32_t)exists);
    flush_export();
}

static void load_bookmarks_for(const char *book_id)
{
    if (!s_ui) return;
    char path[128];
    bookmark_path_for(book_id, path, sizeof path);
    int n = (int)hb_fs_read(path, s_bm_buf, sizeof s_bm_buf);
    if (n > 0) ra_ui_bookmarks_parse(s_ui, s_bm_buf, n);
}

/* The first five lines are unchanged. New saves append the recording
 * digest so a repack with new audio cannot inherit the old media time. */
static int load_position_file_for(const char *want_book, char *chapter_id, int cap,
                                  int32_t *media_ms, int *percent)
{
    char path[128], buf[384];
    state_path_for(want_book, path, sizeof path);
    int n = (int)hb_fs_read(path, buf, sizeof buf - 1);
    if (n <= 0) return 0;
    buf[n] = 0;
    char *lines[6];
    int nl = 0;
    char *p = buf;
    while (nl < 6) {
        lines[nl++] = p;
        while (*p && *p != '\n') p++;
        if (*p == '\n') { *p = 0; p++; }
        else break;
    }
    if (nl < 4 || strcmp(lines[0], want_book)) return 0;
    if (nl >= 6 && lines[5][0] &&
        (s_pkg.file_count != 1 || strcmp(lines[5], s_pkg.files[0].sha256))) return 0;
    int k = 0;
    for (; lines[1][k] && k < cap - 1; k++) chapter_id[k] = lines[1][k];
    chapter_id[k] = 0;
    if (!parse_i32_line(lines[3], media_ms)) return 0;
    int pct = -1;
    if (nl >= 5) {
        int32_t v = 0;
        if (parse_i32_line(lines[4], &v)) pct = (int)v;
    }
    if (percent) *percent = pct;
    return 1;
}

/* Keep one complete position record while the reader settles over the
 * Library. The paths and chapters are mutable, so retain the exact bytes
 * for this book and flush before another save or a confirmed unload. */
static struct {
    char path[128], data[384];
    uint32_t bytes, since_ms;
} s_slide_save;

static void flush_slide_save(void)
{
    if (!s_slide_save.bytes) return;
    uint32_t wait = hb_time_uptime_ms() - s_slide_save.since_ms;
    int ok = hb_fs_write(s_slide_save.path, s_slide_save.data, s_slide_save.bytes);
    hb_trace_log("RATRPOS", s_slide_save.bytes, ok ? wait : 0xffffffffu);
    s_slide_save.bytes = 0;
}

/* Voice books keep their own position too (spec: each book keeps its
 * own). No MP3 time or recording digest: the same first five lines, with
 * the sentence index of the chapter where media time would be, an empty
 * text id and a progress over chapters and sentences. */
static void save_voice_position(void)
{
    book_entry_t *be = &s_books[s_current_book];
    int count = s_view ? s_view->chapter.sentence_count : 0;
    int at = s_voice_at < 0 ? 0 : (count > 0 && s_voice_at >= count ? count - 1 : s_voice_at);
    int chapters = s_pkg.chapter_count > 0 ? s_pkg.chapter_count : 1;
    int64_t p = (int64_t)s_chapter_index * 1000 + (count > 0 ? (int64_t)at * 1000 / count : 0);
    int pct = (int)(p / chapters);
    if (pct > 999) pct = 999;
    if (be->finished) pct = 1000;
    be->saved_ms = at;
    be->progress = pct;
    char buf[160];
    int n = 0;
    const char *parts[2] = {be->id, s_pkg.chapters[s_chapter_index].id};
    for (int k = 0; k < 2; ++k) {
        for (const char *c = parts[k]; *c && n < (int)sizeof buf - 40; c++) buf[n++] = *c;
        buf[n++] = '\n';
    }
    buf[n++] = '\n';
    int32_t nums[2] = {at, pct};
    for (int k = 0; k < 2; ++k) {
        char d[12]; int j = 0; int32_t v = nums[k];
        do { d[j++] = (char)('0' + v % 10); v /= 10; } while (v > 0 && j < 11);
        while (j > 0) buf[n++] = d[--j];
        buf[n++] = '\n';
    }
    char path[128];
    state_path_for(be->id, path, sizeof path);
    int ok = hb_fs_write(path, buf, (uint32_t)n);
    hb_trace_log("P5SAVE", (uint32_t)s_chapter_index, ok ? (uint32_t)at : 0xffffffffu);
}

static void save_position_file(const char *reason)
{
    flush_slide_save();
    if (!s_ui || s_chapter_index < 0 || s_current_book < 0 || s_current_book >= s_book_count) return;
    if (s_pkg.vocalizer) { save_voice_position(); return; }
    ra_position_t pos;
    if (ra_state_position(ra_ui_state(s_ui), &pos) < 0) return;
    ra_audio_state_t audio = {0};
    int fresh = s_audio_active && ra_playback_state(&audio);
    if (!fresh && ra_playback_background()) return;
    if (fresh && audio.audio_ok) pos.media_ms = audio.pos_ms;
    char buf[384];
    int n = 0;
    book_entry_t *be = &s_books[s_current_book];
    int32_t dur = be->duration_ms > 0 ? be->duration_ms : (int32_t)s_view->chapter.audio_duration_ms;
    int32_t v = pos.media_ms < 0 ? 0 : pos.media_ms;
    int pct = 0;
    if (dur > 0) {
        int64_t p1000 = (int64_t)v * 1000 / dur;
        if (p1000 < 0) p1000 = 0;
        if (p1000 > 1000) p1000 = 1000;
        pct = (int)p1000;
    }
    if (be->finished) pct = 1000;
    be->saved_ms = v;
    be->progress = pct;
#define APPEND_LINE(str) do { const char *_s=(str); while (*_s && n < (int)sizeof(buf)-2) buf[n++]=*_s++; buf[n++]='\n'; } while(0)
    APPEND_LINE(be->id);
    int saved_chapter = chapter_at(s_pkg.chapters, s_pkg.chapter_count, s_chapter_index, pos.media_ms);
    APPEND_LINE(saved_chapter < 0 ? s_view->chapter.id : s_pkg.chapters[saved_chapter].id);
    APPEND_LINE(pos.has_text && saved_chapter == s_chapter_index ? pos.text_id : "");
    char num[16]; int k = 0;
    if (v == 0) num[k++] = '0';
    while (v > 0 && k < 15) { num[k++] = (char)('0' + v % 10); v /= 10; }
    while (k > 0 && n < (int)sizeof(buf) - 2) buf[n++] = num[--k];
    buf[n++] = '\n';
    k = 0;
    if (pct == 0) num[k++] = '0';
    while (pct > 0 && k < 15) { num[k++] = (char)('0' + pct % 10); pct /= 10; }
    while (k > 0 && n < (int)sizeof(buf) - 2) buf[n++] = num[--k];
    buf[n++] = '\n';
    if (s_pkg.file_count == 1 && s_pkg.files[0].sha256[0])
        APPEND_LINE(s_pkg.files[0].sha256);
#undef APPEND_LINE
    char path[128];
    state_path_for(be->id, path, sizeof path);
    if (reason && !strcmp(reason, "library") && fresh && audio.playing &&
        ((ra_trans_kind() == RA_TR_LIBRARY && !ra_trans_dragging()) ||
         ra_trans_switching() == RA_TR_LIBRARY)) {
        memcpy(s_slide_save.path, path, strlen(path) + 1);
        memcpy(s_slide_save.data, buf, (size_t)n);
        s_slide_save.bytes = (uint32_t)n;
        s_slide_save.since_ms = hb_time_uptime_ms();
    } else {
        hb_fs_write(path, buf, (uint32_t)n);
    }
    if (fresh && audio.audio_ok) ra_playback_save(&s_pkg, &audio);
}

/* ---- library scan -------------------------------------------------------- */

static int lower_ch(char c) { return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c; }

static int title_cmp(const char *a, const char *b)
{
    /* ignore a leading English article for sorting */
    const char *arts[] = { "the ", "a ", "an " };
    for (int k = 0; k < 3; k++) {
        const char *art = arts[k];
        int i = 0;
        while (art[i] && lower_ch(a[i]) == art[i]) i++;
        if (!art[i] && a[i]) a += i;
    }
    for (int k = 0; k < 3; k++) {
        const char *art = arts[k];
        int i = 0;
        while (art[i] && lower_ch(b[i]) == art[i]) i++;
        if (!art[i] && b[i]) b += i;
    }
    for (;; a++, b++) {
        int ca = lower_ch(*a), cb = lower_ch(*b);
        if (ca != cb) return ca - cb;
        if (!ca) return 0;
    }
}

static int build_root_for(const char *rel_dir, char *out, int cap)
{
    int n = 0;
    const char *pre = PKG_ROOT;
    for (const char *p = pre; *p && n < cap - 1; p++) out[n++] = *p;
    if (rel_dir && rel_dir[0]) {
        if (n >= cap - 2) return 0;
        out[n++] = '/';
        for (const char *p = rel_dir; *p && n < cap - 1; p++) out[n++] = *p;
    }
    out[n] = 0;
    return 1;
}

static void scan_one_book(const char *rel_dir, const char *fallback)
{
    if (s_book_count >= MAX_BOOKS) return;
    char root[96];
    if (!build_root_for(rel_dir, root, sizeof root)) return;
    char mcheck[160];
    {
        int n = 0;
        for (const char *p = root; *p && n < (int)sizeof(mcheck) - 32; p++) mcheck[n++] = *p;
        const char *sfx = "/manifest.json";
        for (const char *p = sfx; *p && n < (int)sizeof(mcheck) - 1; p++) mcheck[n++] = *p;
        mcheck[n] = 0;
    }
    if (!hb_fs_exists(mcheck)) return;
    int n = 0;
    for (const char *p = root; *p && n < (int)sizeof(s_root) - 1; p++) s_root[n++] = *p;
    s_root[n] = 0;
    book_entry_t *be = &s_books[s_book_count];
    memset(be, 0, sizeof *be);
    int cap = 0;
    const char *name = fallback ? fallback : "Book";
    for (const char *p = rel_dir ? rel_dir : ""; *p; p++) if (*p == '/') name = p + 1;
    int ok = load_manifest();
    if (!ok) {
        be->broken = s_pkg.too_many_chapters ? 2 : 1;
        strcpy(be->id, name);
        strcpy(be->title, name);
        strcpy(be->rel_dir, rel_dir ? rel_dir : "");
        be->progress = -1;
        s_book_count++;
        return;
    }
    be->broken = 0;
    be->vocalizer = s_pkg.vocalizer;
    be->recording = ra_recording_id(&s_pkg);
    int k = 0;
    for (; s_pkg.book_id[k] && k < (int)sizeof(be->id)-1; k++) be->id[k] = s_pkg.book_id[k];
    be->id[k] = 0;
    k = 0;
    for (; s_pkg.title[k] && k < (int)sizeof(be->title)-1; k++) be->title[k] = s_pkg.title[k];
    be->title[k] = 0;
    k = 0;
    for (; s_pkg.author[k] && k < (int)sizeof(be->author)-1; k++) be->author[k] = s_pkg.author[k];
    be->author[k] = 0;
    if (!be->title[0]) { strcpy(be->title, name); }
    if (!be->author[0]) { strcpy(be->author, "Unknown author"); }
    k = 0;
    for (; rel_dir && rel_dir[k] && k < (int)sizeof(be->rel_dir)-1; k++) be->rel_dir[k] = rel_dir[k];
    be->rel_dir[k] = 0;
    cap = s_pkg.chapter_count;
    be->chapter_count = cap;
    be->duration_ms = 0;
    for (int f = 0; f < s_pkg.file_count; f++) {
        if (s_pkg.files[f].duration_ms) { be->duration_ms = (int32_t)s_pkg.files[f].duration_ms; break; }
    }
    if (be->duration_ms <= 0 && s_pkg.chapter_count > 0)
        be->duration_ms = (int32_t)s_pkg.chapters[s_pkg.chapter_count - 1].end_ms;
    for (int f = 0; f < s_pkg.file_count; f++) if (s_pkg.files[f].stream.present) be->has_stream = 1;
    be->cover_ok = 0;
    if (s_pkg.cover_present) {
        char path[192];
        int m = 0;
        for (const char *q = root; *q && m < (int)sizeof(path) - 1; q++) path[m++] = *q;
        path[m++] = '/';
        for (const char *q = s_pkg.cover_thumb; *q && m < (int)sizeof(path) - 1; q++) path[m++] = *q;
        path[m] = 0;
        uint32_t need = (uint32_t)sizeof(be->cover_px);
        if (hb_fs_read(path, be->cover_px, need) == need) {
            memset(&be->cover_dsc, 0, sizeof(be->cover_dsc));
            be->cover_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
            be->cover_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
            be->cover_dsc.header.flags = 0;
            be->cover_dsc.header.w = 52;
            be->cover_dsc.header.h = 72;
            be->cover_dsc.header.stride = 52 * 2;
            be->cover_dsc.data_size = need;
            be->cover_dsc.data = be->cover_px;
            be->cover_ok = 1;
            int h = 0;
            for (; s_pkg.cover_hero[h] && h < (int)sizeof(be->cover_hero) - 1; h++) be->cover_hero[h] = s_pkg.cover_hero[h];
            be->cover_hero[h] = 0;
        }
    }
    char ch_id[RA_CHAPTER_ID_CAP];
    int32_t ms = 0;
    int pct = -1;
    be->progress = -1;
    if (load_position_file_for(be->id, ch_id, sizeof ch_id, &ms, &pct)) {
        be->saved_ms = ms;
        if (pct < 0) {
            if (be->duration_ms > 0) {
                int64_t p1000 = (int64_t)ms * 1000 / be->duration_ms;
                if (p1000 < 0) p1000 = 0;
                if (p1000 > 1000) p1000 = 1000;
                pct = (int)p1000;
            } else pct = 0;
        }
        be->progress = pct;
        be->finished = pct >= 1000 ? 1 : 0;
    }
    s_book_count++;
}

static void scan_library(void)
{
    s_book_count = 0;
    scan_one_book("", "ReadAlong");
    hb_dir_t d;
    if (hb_fs_dir_open(&d, BOOKS_DIR, false)) {
        char name[128];
        bool is_dir = false;
        while (hb_fs_dir_next(&d, name, (int)sizeof(name), &is_dir)) {
            if (!is_dir || name[0] == '.') continue;
            char rel[48];
            int n = 0;
            const char *pre = "books/";
            for (const char *p = pre; *p && n < (int)sizeof(rel) - 2; p++) rel[n++] = *p;
            for (const char *p = name; *p && n < (int)sizeof(rel) - 1; p++) rel[n++] = *p;
            rel[n] = 0;
            scan_one_book(rel, name);
            if (s_book_count >= MAX_BOOKS) break;
        }
        hb_fs_dir_close(&d);
    }
    /* sort by title (insertion sort; tiny N) */
    for (int i = 1; i < s_book_count; i++) {
        book_entry_t key = s_books[i];
        int j = i - 1;
        while (j >= 0 && title_cmp(s_books[j].title, key.title) > 0) {
            s_books[j + 1] = s_books[j];
            j--;
        }
        s_books[j + 1] = key;
    }
    for (int i = 0; i < s_book_count; i++)
        if (s_books[i].cover_ok) s_books[i].cover_dsc.data = s_books[i].cover_px;
    s_hero_loaded_idx = -1;
}

/* ---- audio backends / helpers -------------------------------------------- */

typedef struct {
    int mock;
    int playing;
    int32_t pos_ms;
    int32_t duration_ms;
    uint32_t last_tick_ms;
    char audio_id[RA_AUDIO_ID_CAP];
} backend_t;

static backend_t s_be;

static const audio_file_t *book_audio_file(const chapter_meta_t *m)
{
    for (int i = 0; i < s_pkg.file_count; i++)
        if (!strcmp(s_pkg.files[i].id, m->audio_id)) return &s_pkg.files[i];
    return s_pkg.file_count > 0 ? &s_pkg.files[0] : 0;
}

static ra_player_result_t be_snapshot(void *ctx, ra_media_t *out)
{
    backend_t *b = (backend_t *)ctx;
    if (!b->mock) return RA_PLAYER_UNSUPPORTED;
    out->position_ms = b->pos_ms;
    out->duration_ms = b->duration_ms;
    out->playing = (uint8_t)b->playing;
    out->seek_serial = 0;
    int i = 0;
    for (; b->audio_id[i] && i < (int)sizeof(out->audio_id) - 1; i++) out->audio_id[i] = b->audio_id[i];
    out->audio_id[i] = 0;
    return RA_PLAYER_OK;
}

static ra_player_result_t be_seek(void *ctx, int32_t target_ms)
{
    backend_t *b = (backend_t *)ctx;
    if (!b->mock) return RA_PLAYER_UNSUPPORTED;
    if (target_ms < 0) target_ms = 0;
    if (b->duration_ms > 0 && target_ms > b->duration_ms) target_ms = b->duration_ms;
    b->pos_ms = target_ms;
    return RA_PLAYER_OK;
}

static void be_set_playing(backend_t *b, int playing)
{
    b->playing = playing ? 1 : 0;
}

static void be_tick(backend_t *b, uint32_t now_ms)
{
    if (!b->mock) return;
    uint32_t dt = now_ms - b->last_tick_ms;
    if (dt > 5000) dt = 5000;
    b->last_tick_ms = now_ms;
    if (b->playing && dt > 0) {
        int64_t np = (int64_t)b->pos_ms + (int64_t)dt;
        if (b->duration_ms > 0 && np > b->duration_ms) {
            np = b->duration_ms;
            b->playing = 0;
        }
        b->pos_ms = (int32_t)np;
    }
}

/* ---- UI callbacks -------------------------------------------------------- */

static void apply_backend_snapshot(void)
{
    if (!s_ui) return;
    if (s_be.mock) {
        ra_media_t m;
        memset(&m, 0, sizeof m);
        if (be_snapshot(&s_be, &m) == RA_PLAYER_OK)
            ra_ui_update(s_ui, m.audio_id, m.position_ms, m.playing);
        return;
    }
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        if (!ra_playback_state(&a) && ra_playback_background()) return;
        const char *aid = (s_chapter_index >= 0 && s_chapter_index < s_pkg.chapter_count)
                          ? s_pkg.chapters[s_chapter_index].audio_id : NULL;
        ra_ui_update(s_ui, aid, a.pos_ms, a.playing);
        return;
    }
    ra_ui_refresh(s_ui);   /* no audio linked: keep reader-only state */
}

static void cb_seek(void *ctx, int32_t target_ms)
{
    (void)ctx;
    s_key_nav.batch.count = 0;
    hb_trace_log("RASEEK", (uint32_t)target_ms, s_audio_active ? 1u : 0u);
    if (s_be.mock) {
        if (be_seek(&s_be, target_ms) == RA_PLAYER_OK) apply_backend_snapshot();
        return;
    }
    if (s_audio_active) {
        if (!ra_playback_seek(target_ms)) {
            ra_ui_set_notice(s_ui, "Seek unavailable");
            return;
        }
        apply_backend_snapshot();
        return;
    }
    ra_ui_set_notice(s_ui, "Audio not linked");
}

static hb_speech_t speech;
static int speech_following;
static void cb_switch_chapter(void *ctx, int index);

static void speech_stop(void)
{
    if (speech.state) {
        hb_speech_t m = {.op = HB_SAY_STOP};
        hb_speech(&m);
    }
    memset(&speech, 0, sizeof speech);
}

static void speech_show(hb_speech_t *m)
{
    int changed = speech.state != m->state || speech.index != m->index;
    speech = *m;
    speech.lines = NULL;
    if (!changed) return;
    if (m->state != HB_SAY_IDLE && m->state != HB_SAY_FAILED) s_voice_at = (int)m->index;
    int speaking = m->state == HB_SAY_PLAYING;
    int preparing = m->state == HB_SAY_PREPARING;
    int visible = speaking || (m->state == HB_SAY_HELD && m->elapsed_ms);
    ra_ui_speech(s_ui, visible ? (int)m->index : -1, speaking || preparing,
                 preparing, m->state == HB_SAY_ENDED);
    hb_trace_log("P5STATE", m->index, m->state);
    if (speaking) hb_trace_log("P5MARK", ra_ui_highlighted_sentence(s_ui), ra_ui_state(s_ui)->page);
    if (m->state == HB_SAY_FAILED) ra_ui_set_notice(s_ui, "Voice unavailable");
}

static void speech_start(void *ctx, int sentence)
{
    (void)ctx;
    if (!s_view || sentence < 0 || sentence >= s_view->chapter.sentence_count) return;
    const char *paths[RA_MAX_CHAPTERS];
    for (int i = 0; i < s_pkg.chapter_count; ++i) paths[i] = s_pkg.chapters[i].text;
    hb_speech_book_t b = {.voice = {.op = HB_SAY_BOOK, .lines = paths,
        .count = s_pkg.chapter_count, .index = sentence}, .chapter = s_chapter_index};
    strcpy(b.book, s_pkg.book_id);
    s_voice_at = sentence;
    if (!hb_speech_book(&b)) {
        speech_stop();
        ra_ui_speech(s_ui, -1, 0, 0, 0);
        ra_ui_set_notice(s_ui, "Voice unavailable");
        return;
    }
    speech_show(&b.voice);
}

static void speech_poll(void)
{
    if (!speech.state || speech.state == HB_SAY_ENDED || speech.state == HB_SAY_FAILED) return;
    /* Each status call takes the speech service's refill gate (speechd
     * speech_lock), the same gate its pump needs to keep the mixer fed.
     * Polling every frame contended with synthesis and starved the output
     * (NanoEmu r7bd13d: 6 empty, 5 gaps). A sentence highlight needs no
     * frame accuracy: 8 Hz while speaking or preparing, 4 Hz when held
     * (a held voice changes only on a key at Home). */
    static uint32_t last_poll_ms;
    uint32_t now = hb_time_uptime_ms();
    if (now - last_poll_ms < (speech.state == HB_SAY_HELD ? 250u : RA_VOICE_POLL_MS)) return;
    last_poll_ms = now;
    hb_speech_book_t b = {.voice = {.op = HB_SAY_BOOK_STATUS}};
    if (!hb_speech_book(&b)) return;
    if (b.chapter != (unsigned)s_chapter_index) {
        speech_following = 1;
        cb_switch_chapter(NULL, (int)b.chapter);
        speech_following = 0;
        if (b.chapter != (unsigned)s_chapter_index) {
            speech_stop();
            ra_ui_set_notice(s_ui, "Could not load chapter");
            return;
        }
        speech.state = HB_SAY_IDLE; /* force repaint even for equal sentence indices */
    }
    speech_show(&b.voice);
}

static void cb_set_playing(void *ctx, int playing)
{
    (void)ctx;
    s_key_nav.batch.count = 0;
    if (s_pkg.vocalizer) {
        /* Play starts where the voice was in this chapter (a reopened book
         * resumes at its saved sentence); after the book ended, from the top. */
        if (playing && speech.state != HB_SAY_HELD)
            speech_start(NULL, speech.state == HB_SAY_ENDED ? 0 : s_voice_at);
        else {
            hb_speech_t m = {.op = playing ? HB_SAY_RESUME : HB_SAY_PAUSE};
            if (hb_speech(&m)) speech_show(&m);
            if (!playing) save_position_file("pause");
        }
        return;
    }
    hb_trace_log("RAPLAY", playing ? 1u : 0u, s_audio_active ? 1u : 0u);
    if (s_be.mock) {
        be_set_playing(&s_be, playing);
        apply_backend_snapshot();
        return;
    }
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        if (!ra_playback_state(&a) && ra_playback_background() && playing) return;
        if (playing) {
            int32_t target = a.pos_ms;
            if (a.ended || (a.duration_ms > 0 && target >= a.duration_ms - 50)) {
                target = (s_chapter_index >= 0 && s_chapter_index < s_pkg.chapter_count)
                         ? (int32_t)s_pkg.chapters[s_chapter_index].start_ms : 0;
            }
            if (!ra_playback_play(target)) {
                ra_ui_set_notice(s_ui, "Audio unavailable");
                return;
            }
            reserve_chapter();
            apply_backend_snapshot();
        } else {
            if (!ra_playback_pause()) return;
            s_was_playing = 0;
            apply_backend_snapshot();
            save_position_file("pause");
            flush_export();                 /* a bookmark made while it played */
        }
        return;
    }
    ra_ui_set_notice(s_ui, "Audio not linked");
}

static void cb_save_position(void *ctx, const char *reason)
{
    (void)ctx;
    save_position_file(reason);
}

static int cb_chapter_count(void *ctx) { (void)ctx; return s_pkg.chapter_count; }
static const char *cb_chapter_title(void *ctx, int i)
{
    (void)ctx;
    return (i >= 0 && i < s_pkg.chapter_count) ? s_pkg.chapters[i].title : "";
}
/* Contents second line: the chapter's span in its audio file. */
static int32_t cb_chapter_duration_ms(void *ctx, int i)
{
    (void)ctx;
    if (i < 0 || i >= s_pkg.chapter_count) return -1;
    const chapter_meta_t *m = &s_pkg.chapters[i];
    return m->end_ms > m->start_ms ? (int32_t)(m->end_ms - m->start_ms) : -1;
}
static int cb_current_chapter(void *ctx) { (void)ctx; return s_chapter_index; }

static void open_ui_for_chapter(int index, int32_t pos_ms, int playing, int following);

static void cb_switch_chapter(void *ctx, int index)
{
    (void)ctx;
    s_key_nav.batch.count = 0;
    if (index < 0 || index >= s_pkg.chapter_count || index == s_chapter_index) return;
    const chapter_meta_t *m = &s_pkg.chapters[index];
    if (s_audio_active && strcmp(m->audio_id, s_view->chapter.audio_id)) {
        ra_ui_set_notice(s_ui, RA_UI_ERR_WRONG_AUDIO);
        return;
    }
    if (prepare_chapter(index, 1) < 0) {
        ra_ui_set_notice(s_ui, "Could not load chapter");
        return;
    }
    int32_t start_ms = (int32_t)m->start_ms;
    int playing = 0;
    if (s_be.mock) {
        s_be.duration_ms = (int32_t)m->audio_duration_ms;
        s_be.pos_ms = start_ms;
        playing = s_be.playing;          /* feedback 7: a switch keeps the play state */
        s_be.last_tick_ms = hb_time_uptime_ms();
        int k = 0;
        for (; m->audio_id[k] && k < (int)sizeof(s_be.audio_id)-1; k++) s_be.audio_id[k] = m->audio_id[k];
        s_be.audio_id[k] = 0;
    } else if (s_audio_active) {
        /* A playing seek already starts the new run. Do it exactly once. */
        if (!ra_playback_seek(start_ms)) {
            ra_ui_set_notice(s_ui, "Seek unavailable");
            return;
        }
        ra_audio_state_t after;
        ra_playback_state(&after);
        playing = after.playing;
    }
    /* A chapter chosen in Contents while the voice speaks: it reads on from
     * the top of that chapter, like an audiobook seek while playing. Held or
     * idle, the old chapter's voice is dropped and Play starts the new one. */
    int voice_on = s_pkg.vocalizer && !speech_following &&
                   (speech.state == HB_SAY_PLAYING || speech.state == HB_SAY_PREPARING);
    if (s_pkg.vocalizer && !speech_following && !voice_on) speech_stop();
    if (s_pkg.vocalizer) s_voice_at = 0;    /* a new chapter starts at its top */
    use_prepared_chapter();
    open_ui_for_chapter(index, start_ms, playing, 1);
    if (voice_on) {
        hb_trace_log("P5JUMP", (uint32_t)index, 0);
        speech_start(NULL, 0);
    }
    save_position_file("chapter_change");
}

static void follow_chapter(const ra_audio_state_t *a)
{
    if (s_current_book < 0 || s_chapter_index < 0 || !a->audio_ok) return;
    int ci = chapter_at(s_pkg.chapters, s_pkg.chapter_count, s_chapter_index, a->pos_ms);
    if (ci < 0) return;
    if (ci == s_chapter_index) {
        s_failed_follow = -1;
        int next = ci + 1;
        if (!a->playing || next >= s_pkg.chapter_count) return;
        const chapter_meta_t *m = &s_pkg.chapters[next];
        if (strcmp(m->audio_id, s_view->chapter.audio_id)) return;
        if ((int32_t)m->start_ms - a->pos_ms <= 20000 && s_preparing != next) {
            hb_trace_log("RACHPRE", next, (uint32_t)a->pos_ms);
            (void)prepare_chapter(next, 0);
        }
        return;
    }
    if (!ra_ui_state(s_ui)->follow || ci == s_failed_follow) return;
    /* A font tap can invalidate a ready layout just before the boundary.
     * While the reader is hidden, keep paginating one step per frame.
     * The next poll uses the current audio clock. A visible reader, pause
     * or failed load still takes the normal catch-up path below. */
    if (s_lib_narrating && a->playing && s_preparing == ci && s_loading.phase == CH_PAGES) {
        hb_trace_log("RACHWAIT", ci, (uint32_t)a->pos_ms);
        return;
    }
    int ready = s_preparing == ci && s_loading.phase == CH_READY;
    if (!ready && prepare_chapter(ci, 1) < 0) {
        s_failed_follow = ci; /* no blocking retry loop on a bad file */
        ra_ui_set_notice(s_ui, "Could not load chapter");
        return;
    }
    uint32_t start = hb_time_uptime_us();
    use_prepared_chapter();
    open_ui_for_chapter(ci, a->pos_ms, a->playing, 1);
    hb_trace_log(ready ? "RACHHIT" : "RACHMISS", ci, hb_time_uptime_us() - start);
    /* Save the new chapter on the next regular autosave. Never reopen or
     * seek the continuous audio stream at a text-only transition. */
}

static void cb_status(void *ctx, const char *text)
{
    (void)ctx;
    hb_trace_log("RALOG", (uint32_t)(uintptr_t)text, 0);
}

static void cb_exit_to_library(void *ctx);

static void ra_media_claim(int on)
{
    s_key_nav.batch.count = 0;
    int abi = ra_keys_claim(hb_shared, &s_ra_media_seq, on);
    hb_trace_log("RAKEY", abi ? (on ? 1u : 0u) : 2u, s_ra_media_seq);
    if (abi == 2) hb_trace_log("RAKEYABI", 2, RA_KEYS_COUNT);
}

/* The key action taken, in the trace ring only: there is no on-screen key
 * echo (F7 was dropped after the device session). Never touches LVGL. */
enum { KEY_UNAVAILABLE, KEY_PLAY, KEY_PAUSE, KEY_FORWARD, KEY_BACK };
static void key_feedback(int action)
{
    uint32_t lead = s_audio_active ? ra_out_lead_frames() : 0xffffffffu;
    hb_trace_log("RAKEYACT", (uint32_t)action, lead);
}

static void key_notice(const char *message)
{
    if (s_ui && !lv_obj_has_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN))
        ra_ui_set_notice(s_ui, message);
    else if (s_lib)
        ra_library_set_notice(s_lib, message);
}

static void key_error(const char *message)
{
    s_key_nav.batch.count = 0;
    key_feedback(KEY_UNAVAILABLE);
    key_notice(message);
}

/* Give the key target one chapter preparation step per frame. Do not
 * disturb the current view, play state or position on a failed load. */
static void key_seek(void)
{
    int ci = s_key_nav.need;
    if (ci < 0 || ci >= s_pkg.chapter_count || !s_view ||
        strcmp(s_pkg.chapters[ci].audio_id, s_view->chapter.audio_id)) {
        key_error(RA_UI_ERR_WRONG_AUDIO);
        return;
    }
    const ra_chapter_t *ch = &s_view->chapter;
    if (ci != s_chapter_index) {
        int ok = prepare_chapter(ci, 0);
        if (ok < 0) key_error("Could not load chapter");
        if (ok <= 0) return;
        ch = &s_loading.view->chapter;
    }
    ra_key_result_t action = ra_key_step(&s_key_nav, ch, s_pkg.chapter_count);
    if (action == RA_NAV_MORE) return;
    s_key_nav.batch.count = 0;
    if (action == RA_NAV_END) { key_error("The end"); return; }
    if (action == RA_NAV_START) { key_error("Start of book"); return; }
    if (action == RA_NAV_INVALID) { key_error("Seek unavailable"); return; }

    int32_t pos = s_key_nav.pos_ms;
    hb_trace_log("RAKNAV", action, (uint32_t)pos);
    hb_trace_log("RASEEK", (uint32_t)pos, 1);
    if (!ra_playback_seek(pos)) { key_error("Seek unavailable"); return; }
    ra_audio_state_t a;
    ra_playback_state(&a);
    if (ci != s_chapter_index) {
        use_prepared_chapter();
        open_ui_for_chapter(ci, a.pos_ms, a.playing, 1);
    } else if (s_ui) {
        ra_ui_update(s_ui, ch->audio_id, a.pos_ms, a.playing);
        ra_ui_follow(s_ui);
    }
    if (!a.playing) save_position_file("gesture");
    /* The highlight does not move on a restart. Confirm the successful seek. */
    if (action == RA_NAV_RESTART) key_notice("Sentence restarted");
}

static void key_frame(void)
{
    if (!hb_shared || hb_shared->ra_media.magic != HB_RA_MEDIA_MAGIC ||
        (hb_shared->ra_media.claim != 1 && hb_shared->ra_media.claim != 2)) {
        s_key_nav.batch.count = 0;
        return;
    }
    if (s_key_nav.batch.count) { key_seek(); return; }
    if (s_ra_media_seq == __atomic_load_n(&hb_shared->ra_media.seq, __ATOMIC_ACQUIRE)) return;

    /* Do not acknowledge an action against a stale cached snapshot. */
    ra_audio_state_t a = {0};
    if (s_audio_active && !ra_playback_state(&a)) return;
    ra_key_batch_t *b = &s_key_nav.batch;
    unsigned n = ra_key_collect(hb_shared, &s_ra_media_seq, b);
    if (b->lost) hb_trace_log("RAKDROP", b->lost, b->last_seq);
    if (!n) return;
    uint32_t code = b->codes[n-1];
    if (s_pkg.vocalizer && s_ui) {
        b->count = 0;
        if (code == RA_KEY_TOGGLE)
            cb_set_playing(NULL, speech.state != HB_SAY_PLAYING && speech.state != HB_SAY_PREPARING);
        else {
            int target = (int)speech.index;
            for (unsigned i = 0; i < n; ++i)
                target += b->codes[i] == RA_KEY_NEXT ? 1 : -1;
            if (target >= 0 && target < s_view->chapter.sentence_count) speech_start(NULL, target);
            else ra_ui_set_notice(s_ui, target < 0 ? "First sentence" : "Last sentence");
        }
        return;
    }
    int playing = s_be.mock ? s_be.playing : a.playing;
    hb_trace_log("RAPHKAPP", b->last_seq, code == RA_KEY_TOGGLE ? (uint32_t)!playing : code);
    if (hb_shared->ra_media.claim == 2)
        hb_trace_log("RAKBATCH", n, hb_time_uptime_us() - b->first_us);
    if (code == RA_KEY_TOGGLE && (a.audio_ok || s_be.mock)) {
        key_feedback(playing ? KEY_PAUSE : KEY_PLAY);
        cb_set_playing(NULL, !playing);
        return;
    }
    if (!a.audio_ok) { key_error("Audio not linked"); return; }
    key_feedback(code == RA_KEY_NEXT ? KEY_FORWARD : KEY_BACK);
    int ci = chapter_at(s_pkg.chapters, s_pkg.chapter_count, s_chapter_index, a.pos_ms);
    hb_trace_log("RAKFROM", b->last_seq, (uint32_t)a.pos_ms);
    ra_key_begin(&s_key_nav, ci, a.pos_ms);
    key_seek();
}

#ifdef RA_TR_PROFILE
/* tools/fps_lab.sh: one record set per burst of drawn frames, closed after
 * 100 ms without a draw. Profile builds only: no cost in a release build.
 * cpu covers the whole callback pair (input, timers, LVGL refresh, present).
 * draw is each LVGL refresh that flushed, flush only the flush callback. */
static struct {
    uint32_t first, last, frames, calls, cpu_sum, cpu_max, draw_sum, draw_max, flush_sum, flush_max;
    uint32_t idle_calls, idle_cpu, cb_draw, cb_flush, flush_t0;
    int32_t lead;
    int cb_drew;
    uint32_t steps;     /* RATRSTEP: one per slide frame drawn on the surface */
} lab;

static void lab_event(lv_event_code_t code)
{
    uint32_t now = hb_time_uptime_us();
    if (code == LV_EVENT_FLUSH_START) lab.flush_t0 = now;
    else if (code == LV_EVENT_FLUSH_FINISH) lab.cb_flush += now - lab.flush_t0;
    else if (code == LV_EVENT_REFR_READY && draw.flushed) {
        lab.cb_draw += now - draw.refresh_start;
        lab.cb_drew = 1;
    }
}

static void lab_close(void)
{
    if (lab.frames >= 2) {
        hb_trace_log("RALABT", lab.first, lab.last);
        hb_trace_log("RALABN", (lab.frames & 0xffffu) | (lab.calls << 16),
                     lab.lead < 0 ? 0xffffffffu : (uint32_t)lab.lead);
        hb_trace_log("RALABC", lab.cpu_sum, lab.cpu_max);
        hb_trace_log("RALABD", lab.draw_sum / lab.frames, lab.draw_max);
        hb_trace_log("RALABF", lab.flush_sum / lab.frames, lab.flush_max);
    }
    lab.frames = lab.calls = lab.cpu_sum = lab.cpu_max = lab.draw_sum = lab.draw_max = 0;
    lab.flush_sum = lab.flush_max = lab.idle_calls = lab.idle_cpu = 0;
}

static void lab_frame(void)
{
    uint32_t end = hb_time_uptime_us(), cpu = end - draw.frame_start;
    /* One time-stamped sample per scroll callback, including input,
     * binding, dirty rendering, and the synchronous display flush. */
    static ra_present_stats_t previous;
    const ra_present_stats_t *p = ra_present_stats();
    if(p->moves != previous.moves || p->scrolled != previous.scrolled || p->refused != previous.refused) {
        int32_t lead = tr_lead_ms();
        uint32_t ms = lead < 0 || lead > 2046 ? 2047u : (uint32_t)lead;
        hb_trace_log("RASCMOVE", end, (cpu > 0xfffffu ? 0xfffffu : cpu) | (ms << 20) |
                     (p->refused != previous.refused ? 0x80000000u : 0u));
        previous = *p;
    }
    uint32_t dr = lab.cb_draw, fl = lab.cb_flush;
    int drew = lab.cb_drew;
    lab.cb_drew = 0;
    lab.cb_draw = lab.cb_flush = 0;
    if (lab.frames && end - lab.last > 100000u) lab_close();
    if (!drew) {
        /* Charged to the burst only when another drawn frame follows. */
        if (lab.frames) { lab.idle_calls++; lab.idle_cpu += cpu; }
        return;
    }
    if (!lab.frames) { lab.first = draw.frame_start; lab.lead = -1; }
    lab.calls += lab.idle_calls + 1;
    lab.cpu_sum += lab.idle_cpu + cpu;
    lab.idle_calls = lab.idle_cpu = 0;
    lab.last = end;
    lab.frames++;
    if (cpu > lab.cpu_max) lab.cpu_max = cpu;
    lab.draw_sum += dr;
    if (dr > lab.draw_max) lab.draw_max = dr;
    lab.flush_sum += fl;
    if (fl > lab.flush_max) lab.flush_max = fl;
    int32_t l = tr_lead_ms();
    if (l >= 0 && (lab.lead < 0 || l < lab.lead)) lab.lead = l;
}
#endif

/* LVGL can run a refresh without drawing a pixel. Measure only refreshes
 * that flushed an area, including layout and the surface flush itself.
 * These counters do not measure panel scanout or the stock compositor. */
static void measure_display(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_REFR_START) {
        draw.refresh_start = hb_time_uptime_us();
        draw.flushed = draw.full_area = 0;
        /* Let a waiting decoder run between heavy input, layout and
         * rendering. Charge the time to the measured refresh. */
        if (s_audio_active && draw.refresh_start - draw.frame_start > 15000u)
            playback_checkpoint();
    } else if (code == LV_EVENT_RENDER_START) {
        if (s_audio_active && hb_time_uptime_us() - draw.refresh_start > 15000u)
            playback_checkpoint();
    } else if (code == LV_EVENT_FLUSH_START) {
        const lv_area_t *area = lv_event_get_param(e);
        if (!area) return;
        draw.flushed = 1;
        ra_shot_changed();
        if (area->x1 == 0 && area->y1 == 0 && area->x2 == 239 && area->y2 == 431)
            draw.full_area = 1;
    } else if (code == LV_EVENT_REFR_READY && draw.flushed) {
        uint32_t cost = hb_time_uptime_us() - draw.refresh_start;
        if (draw.full_area) {
            ++draw.full;
            if (cost > draw.max_full) draw.max_full = cost;
        } else {
            ++draw.part;
            if (cost > draw.max_part) draw.max_part = cost;
        }
    }
#ifdef RA_TR_PROFILE
    lab_event(code);
#endif
}

/* ---- Screen capture (ra_shot, docs/device-debugging.md) -------------------
 * The panel buffer (LVGL display user data: the resident's framebuffer,
 * portrait 240x432 in every layout) is copied in the post hook, after
 * transitions and direct blits, and written to /Data/ReadAlong/shots. */
#define SHOTS_DIR PKG_ROOT "/shots"
#ifndef RA_APP_SHA
#define RA_APP_SHA "unknown"
#endif
static ra_setpanel_t *s_lib_set;
static int s_shot_claim;
static int clock_hour(void);
static void tr_trace(const char *tag, uint32_t a, uint32_t b);

static void *shot_alloc(uint32_t n) { return hb_os_alloc(n); }
static void shot_free(void *p) { hb_os_free(p); }
static int shot_busy(void) { return ra_trans_active(); }
static uint32_t shot_now_ms(void) { return hb_time_uptime_ms(); }
static uint32_t shot_now_us(void) { return hb_time_uptime_us(); }
static int shot_open(const char *path) { return hb_fs_stream_open(path); }
static int shot_write(const void *p, uint32_t n) { return hb_fs_stream_write(p, n); }
static int shot_close(void) { return hb_fs_stream_close(); }
static int shot_save(const char *path, const void *p, uint32_t n) { return hb_fs_write(path, p, n); }
static void shot_mkdir(const char *path) { hb_fs_mkdir(path); }

static const uint32_t *shot_panel(int *w, int *h, int *rot)
{
    lv_display_t *d = lv_display_get_default();
    if (!d) return NULL;
    const uint32_t *fb = (const uint32_t *)lv_display_get_user_data(d);
    if (!fb) fb = (const uint32_t *)hb_lv_framebuffer();
    if (lv_display_get_horizontal_resolution(d) * lv_display_get_vertical_resolution(d) != 240 * 432) return NULL;
    *w = 240;
    *h = 432;
    *rot = s_layout == RA_LAYOUT_LANDSCAPE ? RA_ORIENT_LAND_ANGLE : 0;
    return fb;
}

static int shot_last_index(const char *dir)
{
    hb_dir_t d;
    char name[64];
    bool is_dir;
    int best = -1;
    if (!hb_fs_dir_open(&d, dir, false)) return -1;
    while (hb_fs_dir_next(&d, name, sizeof name, &is_dir)) {
        const char *b = name;
        for (const char *q = name; *q; q++) if (*q == '/') b = q + 1;
        int v = 0, k = 0;
        while (k < 4 && b[k] >= '0' && b[k] <= '9') v = v * 10 + (b[k++] - '0');
        if (!is_dir && k == 4 && b[4] == '.' && v > best) best = v;
    }
    hb_fs_dir_close(&d);
    return best;
}

typedef struct { char *p; int n, cap; } shot_sb_t;
static void shot_s(shot_sb_t *b, const char *s) { while (s && *s && b->n < b->cap - 1) b->p[b->n++] = *s++; b->p[b->n] = 0; }
static void shot_u(shot_sb_t *b, uint32_t v, int width)
{
    char t[11];
    int i = 0;
    do { t[i++] = (char)('0' + v % 10u); v /= 10u; } while (v || i < width);
    while (i && b->n < b->cap - 1) b->p[b->n++] = t[--i];
    b->p[b->n] = 0;
}
static void shot_x(shot_sb_t *b, uint32_t v)
{
    for (int s = 28; s >= 0 && b->n < b->cap - 1; s -= 4) b->p[b->n++] = "0123456789abcdef"[(v >> s) & 15u];
    b->p[b->n] = 0;
}
static void shot_kv(shot_sb_t *b, const char *k, const char *v) { shot_s(b, k); shot_s(b, "="); shot_s(b, v); shot_s(b, "\n"); }

static int shot_describe(char *out, int cap)
{
    shot_sb_t b = {out, 0, cap};
    const char *screen = "library";
    if (s_fig) screen = "figure";
    else if (s_ui && !s_lib_narrating && !lv_obj_has_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN)) {
        screen = ra_ui_settings_open(s_ui) ? "settings" : ra_ui_drawer_open(s_ui) ? "contents" : "reader";
    } else if (s_lib_set && ra_setpanel_is_open(s_lib_set)) screen = "library-settings";
    shot_kv(&b, "screen", screen);
    shot_kv(&b, "state", s_was_playing ? "playing" : "paused");
    if (s_current_book >= 0 && s_current_book < s_book_count) {
        shot_kv(&b, "book", s_books[s_current_book].id);
        shot_s(&b, "chapter="); shot_u(&b, (uint32_t)(s_chapter_index < 0 ? 0 : s_chapter_index), 1); shot_s(&b, "\n");
    }
    shot_kv(&b, "layout", s_layout == RA_LAYOUT_LANDSCAPE ? "landscape" : "portrait");
    {
        /* F13: what the setting asked, what the sensor says, what the turn did */
        ra_rotate_stats_t rs;
        ra_rotate_stats(&rs);
        int32_t raw[3];
        hb_accel_read_raw(raw);
        shot_kv(&b, "orientation", ra_orient_name(s_orient.setting));
        shot_s(&b, "orient_vote="); shot_u(&b, (uint32_t)s_sense.angle, 1); shot_s(&b, "\n");
        shot_kv(&b, "home_x", s_sense.home_x > 0 ? "1" : s_sense.home_x < 0 ? "-1" : "0");
        shot_s(&b, "accel_mg=");
        for (int i = 0; i < 3; i++) {
            int mg = ra_orient_mg(raw[i]);
            if (i) shot_s(&b, ",");
            if (mg < 0) { shot_s(&b, "-"); mg = -mg; }
            shot_u(&b, (uint32_t)mg, 1);
        }
        shot_s(&b, "\n");
        shot_s(&b, "accel_samples="); shot_u(&b, s_sense.samples, 1); shot_s(&b, "\n");
        shot_s(&b, "rotate="); shot_u(&b, (uint32_t)rs.angle, 1);
        shot_s(&b, " attached="); shot_u(&b, (uint32_t)rs.attached, 1);
        shot_s(&b, " result="); shot_u(&b, (uint32_t)rs.last_result, 1);
        shot_s(&b, " turns="); shot_u(&b, rs.turns, 1);
        shot_s(&b, " refused="); shot_u(&b, rs.refused, 1);
        shot_s(&b, " flush_us_max="); shot_u(&b, rs.flush_us_max, 1); shot_s(&b, "\n");
    }
    shot_kv(&b, "theme", ra_theme_name(s_cfg.theme));
    shot_kv(&b, "theme_shown", ra_theme_name(ra_theme_resolve(s_cfg.theme, clock_hour())));
    shot_kv(&b, "accent", ra_accent_name(ra_theme_accent()));
    hb_rtc_time_t t;
    memset(&t, 0, sizeof t);
    hb_rtc_read(&t);
    shot_s(&b, "clock=");
    shot_u(&b, t.year, 4); shot_s(&b, "-"); shot_u(&b, t.month, 2); shot_s(&b, "-"); shot_u(&b, t.day_of_month, 2);
    shot_s(&b, " ");
    shot_u(&b, t.hours, 2); shot_s(&b, ":"); shot_u(&b, t.minutes, 2); shot_s(&b, ":"); shot_u(&b, t.seconds, 2);
    shot_s(&b, "\n");
    shot_s(&b, "heap_free="); shot_u(&b, hb_os_heap_free(), 1); shot_s(&b, "\n");
    shot_s(&b, "shared=0x"); shot_x(&b, (uint32_t)(uintptr_t)hb_shared); shot_s(&b, "\n");
    return b.n;
}

/* The resident owns the trace ring (hb_trace.c layout: 16-byte header
 * magic 'HBTR', write_idx, count, seq; 256 entries of tag[8], v1, v2) and
 * apps only forward to it. Find it once: log a marker, then look for the
 * ring whose newest entry is that marker. */
#define SHOT_RING_MAGIC 0x48425452u
#define SHOT_RING_N     256u
static const volatile uint32_t *s_shot_ring;

static int shot_ring_has(const volatile uint32_t *h, uint32_t nonce)
{
    if (h[0] != SHOT_RING_MAGIC || h[1] >= SHOT_RING_N || !h[2] || h[2] % SHOT_RING_N != h[1]) return 0;
    const volatile uint32_t *e = h + 4 + ((h[1] + SHOT_RING_N - 1u) % SHOT_RING_N) * 4u;
    const volatile char *tag = (const volatile char *)e;
    static const char want[8] = {'R', 'A', 'S', 'H', 'O', 'T', 'M', 'K'};
    for (int i = 0; i < 8; i++) if (tag[i] != want[i]) return 0;
    return e[2] == nonce;
}

static int shot_trace_tail(char *out, int cap, int lines)
{
    shot_sb_t b = {out, 0, cap};
#if defined(__arm__)
    uint32_t nonce = hb_time_uptime_us() ^ 0x5A17C0DEu;
    hb_trace_log("RASHOTMK", nonce, 0);
    if (!s_shot_ring || !shot_ring_has(s_shot_ring, nonce)) {
        /* The resident's image sits in the OS heap at an 8-byte aligned
         * arena, so its ring is word aligned at best: the SDK's heap range
         * first, then the rest of SDRAM below it. Once per session. */
        /* hb_shared is a static of the same resident image: look outward
         * from it first (the two are a few KB apart), then everywhere. */
        uint32_t near = (uint32_t)(uintptr_t)hb_shared & ~3u, headers = 0;
        s_shot_ring = NULL;
        for (uint32_t d = 0; d < 0x200000u && !s_shot_ring; d += 4u) {
            for (int side = 0; side < 2; side++) {
                uint32_t a = side ? near - d : near + d;
                if (a < 0x08000000u || a + 16u + 16u * SHOT_RING_N > 0x0A000000u) continue;
                const volatile uint32_t *h = (const volatile uint32_t *)(uintptr_t)a;
                if (h[0] != SHOT_RING_MAGIC) continue;
                headers++;
                if (shot_ring_has(h, nonce)) { s_shot_ring = h; break; }
            }
        }
        for (uintptr_t a = 0x08000000u; !s_shot_ring && a + 16u + 16u * SHOT_RING_N <= 0x0A000000u; a += 4u) {
            const volatile uint32_t *h = (const volatile uint32_t *)a;
            if (h[0] != SHOT_RING_MAGIC) continue;
            headers++;
            if (shot_ring_has(h, nonce)) s_shot_ring = h;
        }
        if (!s_shot_ring) {
            shot_s(&b, "(trace ring not found: "); shot_u(&b, headers, 1); shot_s(&b, " HBTR headers)\n");
            return b.n;
        }
    }
    const volatile uint32_t *h = s_shot_ring;
    uint32_t count = h[2], widx = h[1];
    uint32_t n = count < SHOT_RING_N ? count : SHOT_RING_N;
    if (n > (uint32_t)lines) n = (uint32_t)lines;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t slot = (widx + SHOT_RING_N - n + i) % SHOT_RING_N;
        const volatile uint32_t *e = h + 4 + slot * 4u;
        char tag[9];
        for (int k = 0; k < 8; k++) {
            char c = ((const volatile char *)e)[k];
            tag[k] = (c >= 32 && c < 127) ? c : '?';
        }
        tag[8] = 0;
        shot_u(&b, count - n + i, 1); shot_s(&b, " ");
        shot_s(&b, tag); shot_s(&b, " ");
        shot_x(&b, e[2]); shot_s(&b, " ");
        shot_x(&b, e[3]); shot_s(&b, "\n");
    }
#else
    (void)lines;
    shot_s(&b, "(no trace ring on this host)\n");
#endif
    return b.n;
}

static void shot_diag(int action)
{
    if (action == RA_SETPANEL_DIAG_SHOT) ra_shot_request(3000);
    else ra_shot_burst(RA_SHOT_BURST_MS, RA_SHOT_BURST_MAX);
}

static void shot_env(void)
{
    ra_shot_env_t e;
    memset(&e, 0, sizeof e);
    e.alloc = shot_alloc;
    e.free = shot_free;
    e.heap_largest = hb_os_heap_largest;
    e.lead_ms = tr_lead_ms;
    e.busy = shot_busy;
    e.now_ms = shot_now_ms;
    e.now_us = shot_now_us;
    e.panel = shot_panel;
    e.open = shot_open;
    e.write = shot_write;
    e.close = shot_close;
    e.save = shot_save;
    e.mkdir = shot_mkdir;
    e.last_index = shot_last_index;
    e.describe = shot_describe;
    e.trace_tail = shot_trace_tail;
    e.trace = tr_trace;
    e.dir = SHOTS_DIR;
    e.app_sha = RA_APP_SHA;
    ra_shot_init(&e);
    ra_setpanel_set_diag(shot_diag);
}

/* Per frame, before LVGL: Vol+ and Vol- held together, or two fingers held
 * still (not in the figure viewer, where two fingers pinch). Once two
 * still fingers own the gesture, LVGL's press is dropped until release. */
static void shot_input(void)
{
    ra_shot_keys(hb_button_pressed(HB_BTN_VOL_UP), hb_button_pressed(HB_BTN_VOL_DOWN));
    if (s_fig || !hb_shared || hb_shared->touch_snap.magic != HB_TOUCH_SNAP_MAGIC) return;
    volatile hb_touch_snap_t *ts = &hb_shared->touch_snap;
    uint32_t seq = ts->seq;
    int n = 0;
    int32_t xy[4] = {0, 0, 0, 0};
    for (int q = 0; q < 8; q++) {
        int32_t st = ts->finger[q][1], x = ts->finger[q][2], y = ts->finger[q][3];
        if (st != 0 && st != 2) continue;          /* snapshot: 0 down, 2 move (1 up) */
        if ((uint32_t)x >= 240u || (uint32_t)y >= 432u) continue;
        if (n < 2) { xy[n * 2] = x; xy[n * 2 + 1] = y; }
        n++;
    }
    if (ts->seq != seq) return;                    /* torn copy: next frame */
    int claim = ra_shot_fingers(n, xy);
    if (claim && !s_shot_claim) {
        lv_indev_t *in = lv_indev_get_next(NULL);
        if (in && lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER) {
            lv_indev_reset(in, NULL);
            lv_indev_wait_release(in);
        }
    }
    s_shot_claim = claim;
}

static void after_frame(void)
{
    ra_present_finish();
#ifdef RA_TR_PROFILE
    uint32_t lab_t0 = hb_time_uptime_us(), lab_steps = lab.steps;
    ra_trans_present();
    if (lab.steps != lab_steps) {
        lab.cb_drew = 1;
        lab.cb_draw += hb_time_uptime_us() - lab_t0;
    }
#else
    ra_trans_present();
#endif
    if (ra_trans_active()) ra_shot_changed();   /* a slide frame drawn on the surface */
    ra_shot_after_frame();                       /* last: the exact pixels of this frame */
    draw.last_us = hb_time_uptime_us() - draw.frame_start;
    if (s_rot_draw) {                    /* F13: the one full redraw after a rotation */
        s_rot_draw = 0;
        hb_trace_log("RAROTD", (uint32_t)s_layout, draw.last_us);
    }
#ifdef RA_TR_PROFILE
    lab_frame();
#endif
    if (!s_audio_active) {
        draw.frames = 0;
        return;
    }
    uint32_t end = hb_time_uptime_us();
    if (!draw.frames) {
        draw.window_start = draw.frame_start;
        draw.sum_us = draw.max_us = 0;
    }
    uint32_t us = end - draw.frame_start;
    ++draw.frames;
    draw.sum_us += us;
    if (us > draw.max_us) draw.max_us = us;
    uint32_t span = end - draw.window_start;
    if (span < 5000000u) return;
    hb_trace_log("RAUI", draw.max_us, draw.sum_us / draw.frames);
    hb_trace_log("RACAD", draw.frames, span);
    /* Keep lifetime maxima and counts visible after trace wrap. */
    hb_trace_log("RADRAW", draw.max_full, draw.max_part);
    hb_trace_log("RAFLUSH", draw.full, draw.part);
    if (s_ui) {
        /* Word underline placements (lifetime): count, then the worst and
         * mean device cost of one move in us (16 bits each, saturating). */
        ra_ui_word_stats_t ws;
        ra_ui_word_stats(s_ui, &ws);
        if (ws.moves) {
            uint32_t mean = ws.us_total / ws.moves;
            hb_trace_log("RAWORD", ws.moves, (ws.us_max > 0xffffu ? 0xffffu : ws.us_max) << 16 |
                                             (mean > 0xffffu ? 0xffffu : mean));
        }
    }
    draw.frames = 0;
}

static void on_frame_work(void);

static int32_t orient_lead(void)
{
    const ra_trans_env_t *env = ra_trans_env();
    return (env && env->lead_ms && s_audio_active) ? env->lead_ms() : -1;
}

/* RAORIENT (ra_orient.h): every request, result and vote, with the sample. */
static void orient_trace(int event, int value, const int32_t *raw)
{
    hb_trace_log("RAORIENT", ra_orient_trace_a(event, s_orient.setting, s_layout, value), ra_orient_trace_b(raw));
}

/* The layout the screen shows: the committed orientation, on every screen
 * (F13: the Library, Settings, Contents, Search and the figure viewer all
 * have a landscape layout from ui/ra_layout.h). */
static int layout_target(void)
{
    return s_orient.layout == RA_LAYOUT_LANDSCAPE ? RA_LAYOUT_LANDSCAPE : RA_LAYOUT_PORTRAIT;
}

/* The OS heap block for the landscape canvas, when the largest block is
 * short: the Home picture goes first (it is taken again at the next Home). */
static int rot_reclaim(uint32_t bytes)
{
    if (hb_os_heap_largest() >= bytes || !s_home_px) return 0;
    home_snapshot_free();
    hb_trace_log("RAHOMESN", 0x0E000000u, hb_os_heap_largest());
    return 1;
}
static void *rot_alloc(uint32_t n) { return hb_os_alloc(n); }
static void rot_free(void *p) { hb_os_free(p); }
/* The OS query rounds down to a power of two, so a 1 MB block can read 512 KB
 * and refuse a canvas that fits. When it reads short, ask the nothrow
 * allocator for the real size, with room left in total for the OS. */
#define RA_ROT_FREE_AFTER (384u * 1024u)
static uint32_t rot_largest(void)
{
    uint32_t largest = hb_os_heap_largest();
    const uint32_t need = RA_ROTATE_CANVAS + RA_ROTATE_MARGIN;
    if (largest >= need || hb_os_heap_free() < RA_ROTATE_CANVAS + RA_ROT_FREE_AFTER) return largest;
    void *probe = hb_os_alloc(need);
    if (!probe) return largest;
    hb_os_free(probe);
    return need;
}
static uint32_t rot_now_us(void) { return hb_time_uptime_us(); }

/* Before any turn: the SDK must draw DIRECT into the panel (the display's
 * user data), which ra_rotate then owns. Else F13 stays portrait and the
 * apply lines say why (result 3). */
static void orient_attach(void)
{
    lv_display_t *d = lv_display_get_default();
    void *panel = d ? lv_display_get_user_data(d) : NULL;
    ra_rotate_env_t env = { rot_alloc, rot_free, rot_largest, rot_reclaim, rot_now_us };
    int ok = panel && hb_lv_framebuffer() == panel && ra_rotate_attach(d, (uint32_t *)panel, &env);
    hb_trace_log("RAROTATT", (uint32_t)ok, (uint32_t)(uintptr_t)panel);
}

static void current_settings(ra_settings_t *s);

static void apply_layout(int layout)
{
    if (layout == s_layout) return;
    uint32_t now = hb_time_uptime_ms();
    if (layout == RA_LAYOUT_LANDSCAPE && s_rot_retry_ms && (int32_t)(now - s_rot_retry_ms) < 0) return;
    int32_t lead = orient_lead();
    uint32_t t0 = hb_time_uptime_us();
    int angle = layout == RA_LAYOUT_LANDSCAPE ? RA_ORIENT_LAND_ANGLE : 0;
    int r = ra_rotate_set(angle);
    orient_trace(RA_ORIENT_EV_APPLY, angle | r << 12, s_sense.samples ? s_sense.raw : NULL);
    if (r != RA_ROTATE_OK) {
        /* Nothing changed: the reader stays portrait and asks again in 2 s
         * (a figure or a book open may have taken the room). */
        hb_trace_log("RAROTERR", (uint32_t)angle | (uint32_t)r << 12, hb_os_heap_largest());
        s_rot_retry_ms = now + 2000u;
        if (!s_rot_retry_ms) s_rot_retry_ms = 1;
        if (!s_rot_noticed && s_ui && r == RA_ROTATE_NOMEM) {
            ra_ui_set_notice(s_ui, "Not enough memory to turn");
            s_rot_noticed = 1;
        }
        return;
    }
    s_rot_retry_ms = 0;
    s_layout = layout;
    uint32_t t1 = hb_time_uptime_us();
    ra_layout_set(layout == RA_LAYOUT_LANDSCAPE);
    if (s_ui) ra_ui_set_layout(s_ui, layout);
    else ra_trans_set_size(ra_layout()->w, ra_layout()->h);
    if (s_lib) ra_library_set_layout(s_lib);
    if (ra_setpanel_layout(s_lib_set)) {
        ra_settings_t cs;
        current_settings(&cs);
        ra_setpanel_sync(s_lib_set, &cs);
    }
    if (s_fig) ra_figure_set_layout(s_fig);
    uint32_t t2 = hb_time_uptime_us();
    /* RAROT a = angle | lead ms << 12 (0xfffff none), b = rotate us | relayout us << 16 */
    hb_trace_log("RAROT", (uint32_t)angle | ((uint32_t)(lead < 0 ? 0xfffff : lead) << 12),
                 ((t1 - t0) & 0xffffu) | ((t2 - t1) << 16));
    s_rot_draw = 1;
}

/* Auto: one accelerometer read and vote per UI frame (three words, no
 * syscall), a RAORIENT line on each vote change and every 2 s. */
static int orient_sample(uint32_t now_ms)
{
    int32_t raw[3];
    hb_accel_read_raw(raw);
    int angle = ra_orient_sense(&s_sense, raw, hb_time_uptime_us());
    if (s_sense.changed) {
        s_sense.changed = 0;
        orient_trace(RA_ORIENT_EV_VOTE, angle, raw);
    }
    if (now_ms - s_sense_log_ms >= RA_ORIENT_SAMPLE_MS) {
        s_sense_log_ms = now_ms;
        orient_trace(RA_ORIENT_EV_SAMPLE, ra_orient_mg(raw[2]), raw);
    }
    return angle;
}

/* Keep automatic saves, clock changes and rotation out of a gesture,
 * including the return spring after the finger lifts. */
static int motion_busy(void)
{
    return ra_trans_active() || ra_ui_busy(s_ui) || ra_library_busy(s_lib) || ra_setpanel_busy(s_lib_set);
}

static int save_settings(void);

static void orient_frame(void)
{
    if (ra_orient_learning(&s_orient, s_layout)) {
        /* Landscape locked: the way it is held gives the sensor's sign. */
        int32_t raw[3];
        hb_accel_read_raw(raw);
        if (ra_orient_learn(&s_sense, raw, hb_time_uptime_us())) {
            s_home_learned = 1;
            orient_trace(RA_ORIENT_EV_HOME, s_sense.home_x & 0xffff, raw);
        }
    }
    if (s_home_learned && !motion_busy()) {
        s_home_learned = 0;
        playback_checkpoint();
        save_settings();
        playback_checkpoint();
    }
    int sensor = ra_orient_wants_sensor(&s_orient);
    if (!sensor && s_orient.layout == s_layout && s_layout == RA_LAYOUT_PORTRAIT) return;   /* locked, nothing to do */
    uint32_t now = hb_time_uptime_ms();
    int32_t lead = orient_lead();
    int busy = motion_busy() || (lead >= 0 && lead < RA_TR_MIN_LEAD_MS);
    int c = ra_orient_poll(&s_orient, sensor ? orient_sample(now) : -1, now, busy);
    if (c >= 0) {
        ra_orient_committed(&s_orient, c, now);
        orient_trace(RA_ORIENT_EV_COMMIT, c, s_sense.samples ? s_sense.raw : NULL);
    }
    int want = layout_target();
    if (want != s_layout && !busy) apply_layout(want);
}

static void orient_setting(int value)
{
    int c = ra_orient_set_setting(&s_orient, value, -1);
    orient_trace(RA_ORIENT_EV_SETTING, s_orient.setting, s_sense.samples ? s_sense.raw : NULL);
    s_rot_retry_ms = 0;                     /* a new choice tries at once */
    s_rot_noticed = 0;
    if (c >= 0) {
        ra_orient_committed(&s_orient, c, hb_time_uptime_ms());
        orient_trace(RA_ORIENT_EV_COMMIT, c, s_sense.samples ? s_sense.raw : NULL);
    }
}

static void on_frame(void)
{
    draw.frame_start = hb_time_uptime_us();
    /* The resident can deliver two callbacks close together after the
     * snapshots. Don't defer a fresh pointer sample for a whole refresh. */
    lv_indev_t *in = lv_indev_get_next(NULL);
    if (in && lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER && lv_indev_get_state(in) == LV_INDEV_STATE_PRESSED) {
        lv_timer_t *read = lv_indev_get_read_timer(in);
        if (read) lv_timer_ready(read);
    }
    shot_input();
    on_frame_work();
    orient_frame();
    /* F11/F11b: no file streams while a slide's frames are being drawn. */
    if (ra_trans_active()) return;
    tr_pool_step();
    if (s_fig_wait && s_fig && !ra_trans_bytes_held()) {
        s_fig_wait = 0;
        fig_load_first();                /* this frame's file work */
        return;
    }
    if (s_fig_load) fig_pump();          /* last: measured against this frame */
    else if (!s_fig) inl_pump();         /* inline images of the page, same pacing */
}

static void auto_theme_tick(uint32_t now);

static void on_frame_work(void)
{
    uint32_t now = hb_time_uptime_ms();
    auto_theme_tick(now);
    if (s_slide_save.bytes && (!ra_trans_active() ||
            now - s_slide_save.since_ms >= RA_TR_SETTLE_MAX_MS))
        flush_slide_save();

    if (s_retry_book >= 0) {
        int index = s_retry_book;
        s_retry_book = -1;
        open_book_index(index, 0);
        if (s_retry_book < 0) s_reattaching = 0;
        if (s_retry_book < 0 && !s_ui && s_lib) ra_library_show(s_lib, 1);
        return;
    }
    key_frame();
    if (s_current_book >= 0 && s_pkg.vocalizer) {
        if (!ra_trans_active()) speech_poll();   /* never repaint under a slide */
        return;
    }
    if (!ra_trans_active()) book_figures_step();   /* F11b: one chapter's files, never under a slide */

    if (s_be.mock) {
        if (now - s_last_poll_ms < 100) return;
        s_last_poll_ms = now;
        be_tick(&s_be, now);
        apply_backend_snapshot();
        return;
    }
    if (!s_audio_active) return;
    if (!ra_playback_background()) ra_refill_frame();
    if (!s_key_nav.batch.count && s_preparing >= 0 &&
        s_loading.phase != CH_FAILED && s_loading.phase != CH_READY)
        (void)prepare_chapter(s_preparing, 0);
    if (now - s_last_poll_ms < 100) return;
    ra_audio_state_t a;
    if (!ra_playback_state(&a)) {
        if (ra_playback_background() && !a.audio_ok) {
            /* The other surface replaced or closed this stream. Never
             * issue a transport command or checkpoint its position. */
            ra_playback_close();
            s_audio_active = 0;
            ra_media_claim(0);
            if (s_ui) {
                ra_position_t pos;
                if (ra_state_position(ra_ui_state(s_ui), &pos) >= 0)
                    ra_ui_update(s_ui, s_view->chapter.audio_id, pos.media_ms, 0);
                ra_ui_set_notice(s_ui, "Background audio stopped");
            }
            if (s_lib_narrating) ra_library_update_playback(s_lib);
        }
        return;
    }
    uint32_t snapshot_ms = hb_time_uptime_ms();
    s_last_poll_ms = snapshot_ms;

    if (!s_key_nav.batch.count) follow_chapter(&a);
    if (s_ui) {
        const char *aid = (s_chapter_index >= 0 && s_chapter_index < s_pkg.chapter_count)
                          ? s_pkg.chapters[s_chapter_index].audio_id : NULL;
        ra_ui_update(s_ui, aid, a.pos_ms, a.playing);
    }
    if (now - s_last_pos_trace_ms >= 1000u) {
        s_last_pos_trace_ms = now;
        if (a.playing) hb_trace_log("RATICK", snapshot_ms, (uint32_t)a.pos_ms);
        /* Keep 1x and held records byte-compatible. The rate at the head
         * is self-contained even if the ring lost the Settings request. */
        uint32_t flags = a.playing ? 1u : 0u;
        if (a.playing && a.speed_pct != 100) flags |= a.speed_pct << 16;
        hb_trace_log("RAPOS", (uint32_t)a.pos_ms, flags);
    }

    if (ra_playback_background() && !a.playing) {
        if (s_ui) ra_setpanel_pause_hint(ra_ui_settings_panel(s_ui), 0);
        if (s_was_playing && a.paused) save_position_file("unplug");
    }
    s_was_playing = a.playing;
    /* An automatic write can use most of a refresh. Bound the deferral
     * even when the finger stays down. Explicit saves still take priority. */
    uint32_t age = now - s_last_autosave_ms;
    if (a.playing && age >= 5000u && (age >= 6000u || !motion_busy())) {
        s_last_autosave_ms = now;
        save_position_file("auto");
    }
    if (a.ended && s_current_book >= 0 && s_current_book < s_book_count) {
        if (!s_books[s_current_book].finished) {
            s_books[s_current_book].finished = 1;
            s_books[s_current_book].progress = 1000;
            save_position_file("end");
        }
    }
    if (s_lib_narrating) {
        s_lib_ended = a.ended;
        ra_library_update_playback(s_lib);
    }
}

/* ---- library callbacks --------------------------------------------------- */

static int lib_book_count(void *ctx) { (void)ctx; return s_book_count; }
static const char *lib_book_id(void *ctx, int i)
{
    (void)ctx;
    return (i >= 0 && i < s_book_count) ? s_books[i].id : "";
}
static const char *lib_book_title(void *ctx, int i)
{
    (void)ctx;
    return (i >= 0 && i < s_book_count) ? s_books[i].title : "";
}
static const char *lib_book_author(void *ctx, int i)
{
    (void)ctx;
    return (i >= 0 && i < s_book_count) ? s_books[i].author : "";
}
static int lib_book_progress(void *ctx, int i)
{
    (void)ctx;
    return (i >= 0 && i < s_book_count) ? s_books[i].progress : -1;
}
static int lib_book_state(void *ctx, int i)
{
    (void)ctx;
    if (i < 0 || i >= s_book_count) return RA_LIB_STATE_BROKEN;
    if (s_books[i].broken) return RA_LIB_STATE_BROKEN;
    if (s_books[i].finished) return RA_LIB_STATE_FINISHED;
    if (s_books[i].saved_ms > 0 || s_books[i].progress > 0) return RA_LIB_STATE_READING;
    return RA_LIB_STATE_NEW;
}
static int lib_book_voice(void *ctx, int i)
{
    (void)ctx;
    return i >= 0 && i < s_book_count && s_books[i].vocalizer;
}

static const char *lib_book_meta(void *ctx, int i)
{
    (void)ctx;
    (void)i;
    return NULL;   /* the widget writes "New", "41%", "Finished" from the state */
}

/* Now reading row (polish spec 10): the loaded book while the Library shows
 * over the narrating reader. */
static int lib_now_reading(void *ctx, int *chapter, int *playing)
{
    (void)ctx;
    if (!s_lib_narrating || s_lib_ended || !s_audio_active || !s_ui || s_current_book < 0) return -1;
    if (chapter) *chapter = s_chapter_index;
    if (playing) *playing = ra_ui_state(s_ui)->playing ? 1 : 0;
    return s_current_book;
}

static const lv_image_dsc_t *lib_book_cover(void *ctx, int i, int hero)
{
    (void)ctx;
    if (i < 0 || i >= s_book_count) return NULL;
    book_entry_t *be = &s_books[i];
    if (!hero) return be->cover_ok ? &be->cover_dsc : NULL;
    if (!be->cover_ok || !be->cover_hero[0]) return NULL;
    if (s_hero_loaded_idx != i) {
        char path[192];
        int m = 0;
        const char *pre = PKG_ROOT "/";
        for (const char *q = pre; *q && m < (int)sizeof(path) - 1; q++) path[m++] = *q;
        for (const char *q = be->rel_dir; *q && m < (int)sizeof(path) - 1; q++) path[m++] = *q;
        if (m > 0 && be->rel_dir[0] && m < (int)sizeof(path) - 1) path[m++] = '/';
        for (const char *q = be->cover_hero; *q && m < (int)sizeof(path) - 1; q++) path[m++] = *q;
        path[m] = 0;
        uint32_t need = RA_HERO_BYTES;
        if (hb_fs_read(path, s_hero_px, need) != need) return NULL;
        memset(&s_hero_dsc, 0, sizeof(s_hero_dsc));
        s_hero_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_hero_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_hero_dsc.header.flags = 0;
        s_hero_dsc.header.w = 120;
        s_hero_dsc.header.h = 168;
        s_hero_dsc.header.stride = 120 * 2;
        s_hero_dsc.data_size = need;
        s_hero_dsc.data = s_hero_px;
        s_hero_loaded_idx = i;
    }
    return &s_hero_dsc;
}


static void lib_open_book(void *ctx, int i)
{
    (void)ctx;
    open_book_index(i, 0);
}
static void lib_status(void *ctx, const char *text)
{
    (void)ctx;
    hb_trace_log("RALIB", (uint32_t)(uintptr_t)text, 0);
}
static void lib_resume_reader(void *ctx)
{
    (void)ctx;
    if (s_current_book >= 0) open_book_index(s_current_book, 0);
}

/* ---- global settings (theme) --------------------------------------------- */

/* Read once at launch, before any widget exists. Missing file: light. */
/* The local hour for Theme Auto (Dark 20:00..07:00, ra_theme_resolve): the
 * RetailOS clock the status bar shows. The nano has no light sensor. */
static int clock_hour(void)
{
    hb_rtc_time_t t;
    memset(&t, 0, sizeof t);
    hb_rtc_read(&t);
    return t.hours <= 23 ? (int)t.hours : -1;
}

static int cb_clock_hour(void *ctx)
{
    (void)ctx;
    return clock_hour();
}

/* Theme Auto while the app runs: look at the clock every 30 s and restyle
 * once when it crosses 20:00 or 07:00. The crossing waits (checked every
 * frame) for a screen that restyles in place: not under a slide or a
 * finger, not over Search or the figure viewer (built in one palette). */
static uint32_t s_auto_look_ms;
static int s_auto_pending;

static void auto_theme_tick(uint32_t now)
{
    if (s_cfg.theme != RA_THEME_AUTO) {
        s_auto_pending = 0;
        return;
    }
    if (!s_auto_pending) {
        if (now - s_auto_look_ms < 30000u) return;
        s_auto_look_ms = now;
        if (ra_theme_resolve(RA_THEME_AUTO, clock_hour()) == ra_theme_get()) return;
        s_auto_pending = 1;
    }
    if (motion_busy() || s_fig || (s_ui && ra_ui_search(s_ui))) return;
    s_auto_pending = 0;
    int shown = ra_theme_resolve(RA_THEME_AUTO, clock_hour());
    if (shown == ra_theme_get()) return;
    uint32_t t0 = hb_time_uptime_us();
    ra_theme_set(shown);
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(ra_theme()->paper), 0);
    if (s_lib_set) ra_setpanel_apply_theme(s_lib_set);
    if (s_lib) ra_library_apply_theme(s_lib);
    if (s_ui) ra_ui_apply_theme(s_ui);
    if (s_fig) ra_figure_apply_theme(s_fig);
    hb_trace_log("RAAUTO", (uint32_t)shown, hb_time_uptime_us() - t0);
}

static void load_theme_setting(void)
{
    char buf[192];
    uint32_t n = hb_fs_read(SETTINGS_FILE, buf, sizeof buf - 1);
    if (n > sizeof buf - 1) n = 0;
    buf[n] = 0;
    ra_settings_t s;
    ra_settings_parse(buf, (int)n, &s);
    s_cfg = s;
    ra_theme_set_accent(s.accent);
    int theme = ra_theme_resolve(s.theme, clock_hour());
    ra_theme_set(theme);
    ra_w_set_yield(playback_checkpoint);
    ra_font_family_set(s.font);            /* F8: before any widget exists */
    s_figures_on = s.figures_on;
    s_speed = s.speed;
    s_sleep_min = s.sleep_min;
    ra_trans_set_enabled(s.transitions == RA_TRANS_SLIDE);
    s_sense.home_x = s.home_x;
    {
        /* A launch sample has no 200 ms history: it votes portrait, and the
         * frames after it turn a sideways device. */
        int32_t raw[3];
        hb_accel_read_raw(raw);
        int angle = s.orientation == RA_ORIENT_AUTO ? ra_orient_sense(&s_sense, raw, hb_time_uptime_us()) : -1;
        ra_orient_init(&s_orient, s.orientation, angle);
        orient_trace(RA_ORIENT_EV_LAUNCH, angle < 0 ? 0xffff : angle, raw);
    }
    hb_trace_log("RATHEME", (uint32_t)theme | ((uint32_t)!s_figures_on << 4), n);
}

/* F1: the book fonts are linked into the image (.rodata, no heap, no file
 * I/O). One launch line proves the running build carries them:
 * a = coverage bits (em dash, right quote, left double quote, ellipsis,
 * multiply, e-acute), b = body line height | glyph-table size << 8. */
static void trace_fonts(void)
{
    static const uint32_t probe[6] = { 0x2014, 0x2019, 0x201C, 0x2026, 0x00D7, 0x00E9 };
    uint32_t bits = 0;
    for (int i = 0; i < 6; i++)
        if (ra_font_covers(probe[i])) bits |= 1u << i;
    hb_trace_log("RAFONT", bits, (uint32_t)lv_font_get_line_height(&ra_font_body16) |
                                 ((uint32_t)ra_font_covered_count() << 8));
    /* F8: a = family (0 Vibes Mono, 1 Inter), b = its body line height. */
    hb_trace_log("RAFAM", (uint32_t)ra_font_family_get(), (uint32_t)lv_font_get_line_height(ra_font_body));
}

/* Library toggle: the Library already switched the palette and restyled
 * itself. Persist (one tiny write, only on a tap) and restyle the hidden
 * reader once so it is ready when a book opens. Audio is stopped here:
 * the Library only shows after "< Library" closed the book. */
static void current_settings(ra_settings_t *s)
{
    *s = s_cfg;
    if (s->theme != RA_THEME_AUTO) s->theme = ra_theme_get();   /* Auto stays the setting */
    s->accent = ra_theme_accent();
    s->figures_on = s_figures_on;
    s->speed = s_speed;
    s->sleep_min = s_sleep_min;
    s->font = ra_font_family_get();
    s->home_x = s_sense.home_x;            /* learned here, never a panel's */
}

/* The whole settings.cfg in one tiny write, only on a user choice. */
static int save_settings(void)
{
    ra_settings_t s;
    current_settings(&s);
    char buf[192];
    int n = ra_settings_write(&s, buf, (int)sizeof buf);
    if (n > 0) hb_fs_write(SETTINGS_FILE, buf, (uint32_t)n);
    return n;
}

/* The setting is in permille. The engine takes 50, 100 or 200 percent. */
static void apply_speed(void)
{
    if (s_audio_active) {
        int ok = ra_playback_background() ? s_speed == RA_SPEED_1X :
                 ra_refill_set_speed((unsigned)(ra_speed_permille(s_speed) / 10));
        hb_trace_log("RASPEED", (uint32_t)ra_speed_permille(s_speed), (uint32_t)ok);
    }
}

/* Settings over the Library (gear, polish spec 9/10): the same panel as
 * the reader's, owned here. A choice applies, persists (one tiny write)
 * and restyles the hidden reader once. */
static ra_setpanel_t *s_lib_set;

static int accept_speed(int speed)
{
    if (!s_audio_active || !ra_playback_background() || speed == RA_SPEED_1X) return 1;
    if (ra_playback_local_when_held(&s_pkg, s_root)) return 1;
    ra_settings_t previous;
    current_settings(&previous);
    if (s_ui) {
        ra_ui_set_settings(s_ui, &previous);
        ra_setpanel_pause_hint(ra_ui_settings_panel(s_ui), 1);
    }
    if (s_lib_set) {
        ra_setpanel_sync(s_lib_set, &previous);
        ra_setpanel_pause_hint(s_lib_set, 1);
    }
    return 0;
}

static void lib_set_chose(void *ctx, int what, int value)
{
    (void)ctx;
    ra_settings_t s;
    current_settings(&s);
    switch (what) {
    case RA_UI_SET_THEME: s.theme = value; ra_theme_set(ra_theme_resolve(value, clock_hour())); break;
    case RA_UI_SET_ACCENT: s.accent = value; ra_theme_set_accent(value); break;
    case RA_UI_SET_SPEED:
        if (!accept_speed(value)) return;
        s.speed = value;
        break;
    case RA_UI_SET_SLEEP: s.sleep_min = value; break;
    case RA_UI_SET_FIGURES: s.figures_on = value ? 1 : 0; break;
    case RA_UI_SET_FONT: s.font = value; ra_font_family_set(value); break;
    case RA_UI_SET_TRANS:
        s.transitions = value;
        ra_trans_set_enabled(value == RA_TRANS_SLIDE);
        if (value == RA_TRANS_SLIDE && s_ui) tr_pool_arm();
        break;
    case RA_UI_SET_WORDS: s.words = value ? 1 : 0; break;
    case RA_UI_SET_ORIENT: s.orientation = value; orient_setting(value); break;
    default: return;
    }
    s_cfg = s;
    s_figures_on = s.figures_on;
    s_speed = s.speed;
    s_sleep_min = s.sleep_min;
    if (s_preparing >= 0 && (what == RA_UI_SET_FONT || what == RA_UI_SET_FIGURES))
        chapter_settings_changed(&s_loading, s_figures_on, what == RA_UI_SET_FONT);
    playback_checkpoint();
    int n = save_settings();
    playback_checkpoint();
    if (what == RA_UI_SET_THEME || what == RA_UI_SET_ACCENT) {
        lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(ra_theme()->paper), 0);
        ra_setpanel_apply_theme(s_lib_set);
        if (s_lib) ra_library_apply_theme(s_lib);
    }
    if (what == RA_UI_SET_FONT) {
        ra_setpanel_apply_fonts(s_lib_set);
        if (s_lib) ra_library_apply_fonts(s_lib);
    }
    ra_setpanel_sync(s_lib_set, &s);
    if (what == RA_UI_SET_SPEED) apply_speed();
    if (s_ui) {
        ra_ui_set_settings(s_ui, &s);
        if (what == RA_UI_SET_THEME || what == RA_UI_SET_ACCENT) ra_ui_apply_theme(s_ui);
    }
    hb_trace_log("RALIBSET", (uint32_t)what | ((uint32_t)value << 8), (uint32_t)n);
}

static int lib_set_close_now(void *ctx)
{
    (void)ctx;
    if (s_lib_set) ra_setpanel_show(s_lib_set, 0);
    if (s_lib) ra_library_set_covered(s_lib, 0);
    return 1;
}

/* F11b: the Library comes back up over the panel (a played slide). */
static void lib_set_close(void *ctx)
{
    ra_trans_play(RA_TR_SETTINGS, RA_TR_PLAY_PUSH, lv_screen_active(), lib_set_close_now, ctx);
}

static void lib_open_settings(void *ctx)
{
    (void)ctx;
    if (s_lib_narrating && s_ui) {
        /* Building another LVGL panel here can drain the entire queue. */
        ra_ui_show_library_settings(s_ui);
        return;
    }
    if (!s_lib_set) {
        ra_setpanel_cbs_t pc;
        memset(&pc, 0, sizeof pc);
        pc.chose = lib_set_chose;
        pc.close = lib_set_close;
        s_lib_set = ra_setpanel_create(lv_screen_active(), &pc);
        if (!s_lib_set) return;
    }
    ra_settings_t s;
    current_settings(&s);
    ra_setpanel_apply_theme(s_lib_set);
    ra_setpanel_apply_fonts(s_lib_set);
    ra_setpanel_sync(s_lib_set, &s);
    lv_obj_move_to_index(ra_setpanel_root(s_lib_set), -1);
    ra_setpanel_show(s_lib_set, 1);
    if (s_lib) ra_library_set_covered(s_lib, 1);   /* rule 4: nothing redraws under it */
}

/* Reader Settings panel: the UI already switched the palette and restyled
 * the reader; persist the whole file, then apply what the host owns. */
static void cb_settings_changed(void *ctx, const ra_settings_t *s, int what)
{
    (void)ctx;
    if (!s) return;
    if (what == RA_UI_SET_SPEED && !accept_speed(s->speed)) return;
    s_cfg = *s;
    s_figures_on = s->figures_on ? 1 : 0;   /* next chapter load */
    if (s_preparing >= 0 && (what == RA_UI_SET_FONT || what == RA_UI_SET_FIGURES))
        chapter_settings_changed(&s_loading, s_figures_on, what == RA_UI_SET_FONT);
    s_speed = s->speed;
    s_sleep_min = s->sleep_min;              /* the reader runs the timer */
    if (what == RA_UI_SET_ORIENT) orient_setting(s->orientation);
    playback_checkpoint();
    int n = save_settings();
    playback_checkpoint();
    if (what == RA_UI_SET_THEME || what == RA_UI_SET_ACCENT) {
        lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(ra_theme()->paper), 0);
    }
    if (what == RA_UI_SET_SPEED) apply_speed();
    /* The Library can be visible behind the reader's Settings panel. */
    if (s_lib_narrating && s_lib) {
        if (what == RA_UI_SET_THEME || what == RA_UI_SET_ACCENT) ra_library_apply_theme(s_lib);
        if (what == RA_UI_SET_FONT) ra_library_apply_fonts(s_lib);
    }
    if (what == RA_UI_SET_FONT)
        hb_trace_log("RAFAM", (uint32_t)ra_font_family_get() | 0x100u, (uint32_t)n);
    hb_trace_log("RASET", (uint32_t)what | ((uint32_t)s->theme << 4) | ((uint32_t)s->speed << 8) |
                 ((uint32_t)s->figures_on << 12) | ((uint32_t)s->sleep_min << 16), (uint32_t)n);
}

/* RASWIPE a = RA_UI_SWIPE_* (1 next, 2 prev, 3 Library, 4 Contents,
 * 5 Settings), b = 1 LVGL gesture / 2 press-release delta fallback /
 * 3 F11 interactive slide completed. */
static void cb_swiped(void *ctx, int action, int path)
{
    (void)ctx;
    hb_trace_log("RASWIPE", (uint32_t)action, (uint32_t)path);
}

/* ---- F11 transitions: snapshots in the OS heap, the audio lead guard --- */

static void *tr_alloc(uint32_t bytes) { return hb_os_alloc(bytes); }
static void tr_free(void *p) { hb_os_free(p); }
static uint32_t tr_heap_free(void) { return hb_os_heap_free(); }
static uint32_t tr_now_us(void) { return hb_time_uptime_us(); }
static void tr_trace(const char *tag, uint32_t a, uint32_t b)
{
#ifdef RA_TR_PROFILE
    if (!strcmp(tag, "RATRSTEP")) lab.steps++;
#endif
    hb_trace_log(tag, a, b);
}

/* Per-gesture snapshots failed (no reserved pair): the Home picture gives
 * way, the Library then slides over the wallpaper colour. */
static int tr_reclaim(uint32_t bytes)
{
    (void)bytes;
    if (!s_home_px || ra_trans_active()) return 0;
    home_snapshot_free();
    hb_trace_log("RAHOMESN", 0x0D000000u, hb_os_heap_largest());
    return 1;
}

/* ---- F11: the reserved slide pair ------------------------------------------
 * The device's OS heap reports a 2 MiB largest block at launch, the app
 * takes most of it, and once the book's views, audio, search index and
 * figures are in, two more 207 KB blocks per gesture are often not there:
 * the slide fell back to an instant switch (RATRANS no_mem). So the pair is
 * taken once per open book, after the book's own needs (first view, audio
 * start, the second chapter view), and kept until unload. If both cannot
 * fit with the usual margin, the Home picture gives way first. */
#define RA_TR_POOL_DELAY_MS 1500u
#define RA_TR_POOL_MARGIN   (128u * 1024u)
static int s_tr_pool_try;
static uint32_t s_tr_pool_at;

static void tr_pool_arm(void)
{
    s_tr_pool_try = 1;
    s_tr_pool_at = hb_time_uptime_ms() + RA_TR_POOL_DELAY_MS;
}

static int tr_pool_fits(void)
{
    return hb_os_heap_largest() >= RA_TR_HOME_BYTES + RA_TR_POOL_MARGIN &&
           hb_os_heap_free() >= 2u * RA_TR_HOME_BYTES + RA_TR_POOL_MARGIN;
}

static void tr_pool_step(void)
{
    if (!s_tr_pool_try || (int32_t)(hb_time_uptime_ms() - s_tr_pool_at) < 0) return;
    s_tr_pool_try = 0;
    if (ra_trans_reserved() || !ra_trans_enabled() || !s_ui) return;
    if (s_view && s_view == s_primary) reserve_chapter();   /* the next chapter's view first */
    if (!tr_pool_fits() && s_home_px) {
        home_snapshot_free();
        hb_trace_log("RAHOMESN", 0x0D000000u, hb_os_heap_largest());
    }
    if (!tr_pool_fits() || !ra_trans_reserve())
        hb_trace_log("RATRPOOL", 0u, hb_os_heap_largest());
}

/* ---- the app's OS heap at launch, open and unload ------------------------
 * The resident refuses a launch when the largest free block reads under
 * span + 256 KB (HEAVYNO), and the query reads powers of two only. RAHEAP*
 * records a = largest, b = total free: L at the first app allocation,
 * O after a book opens, U before the unload frees, F after them (only the
 * image arena is left, the resident frees it next). The same readings go to
 * STATE_DIR/heap.log (last ~1 KB) so a refused relaunch on the device leaves
 * the runs before it on disk. */
#define RA_HEAP_LOG STATE_DIR "/heap.log"
#define RA_HEAP_LOG_CAP 1024
static int s_released;

static void heap_log(const char *a, uint32_t al, uint32_t af, const char *b, uint32_t bl, uint32_t bf)
{
    char buf[RA_HEAP_LOG_CAP + 192];
    uint32_t n = hb_fs_exists(RA_HEAP_LOG) ? hb_fs_read(RA_HEAP_LOG, buf, RA_HEAP_LOG_CAP) : 0;
    if (n > RA_HEAP_LOG_CAP) n = 0;
    char line[192];
    int k = lv_snprintf(line, sizeof line, "%s %lu largest=%lu free=%lu sha=%s\n", a,
                        (unsigned long)hb_time_uptime_ms(), (unsigned long)al, (unsigned long)af, RA_APP_SHA);
    if (b && k > 0 && k < (int)sizeof line)
        k += lv_snprintf(line + k, sizeof line - (uint32_t)k, "%s %lu largest=%lu free=%lu\n", b,
                         (unsigned long)hb_time_uptime_ms(), (unsigned long)bl, (unsigned long)bf);
    if (k <= 0 || k >= (int)sizeof line) return;
    uint32_t skip = 0;                      /* drop whole old lines to stay under the cap */
    while (n - skip + (uint32_t)k > RA_HEAP_LOG_CAP && skip < n) {
        while (skip < n && buf[skip] != '\n') skip++;
        if (skip < n) skip++;
    }
    if (skip) memmove(buf, buf + skip, n - skip);
    n -= skip;
    memcpy(buf + n, line, (uint32_t)k);
    hb_fs_write(RA_HEAP_LOG, buf, n + (uint32_t)k);
}

/* The big state blocks (s_pkg, s_loading, s_books, s_hero_px, s_bfig and
 * its rows): separate blocks, so a fragmented heap can still hold them. */
extern void *ra_mp3_scratch;              /* minimp3_impl.c, RA_MP3_HEAP_SCRATCH */
unsigned ra_mp3_scratch_bytes(void);
static void *s_pag_scratch;               /* ra_ui_set_scratch */

static void big_free(void)
{
    ra_ui_set_scratch(NULL);
    void **p[] = {(void **)&s_pkg_p, (void **)&s_loading_p, (void **)&s_books, (void **)&s_hero_px,
                  (void **)&s_bfig, (void **)&s_bfig_rows, &ra_mp3_scratch, &s_pag_scratch};
    for (unsigned i = 0; i < sizeof p / sizeof p[0]; ++i) {
        if (*p[i]) hb_os_free(*p[i]);
        *p[i] = NULL;
    }
}

static int big_alloc(void)
{
    s_pkg_p = hb_os_alloc(sizeof *s_pkg_p);
    s_loading_p = hb_os_alloc(sizeof *s_loading_p);
    s_books = hb_os_alloc(MAX_BOOKS * sizeof *s_books);
    s_hero_px = hb_os_alloc(RA_HERO_BYTES);
    s_bfig = hb_os_alloc(RA_UI_MAX_FIGURES * sizeof *s_bfig);
    s_bfig_rows = hb_os_alloc(RA_FIG_MAX * sizeof *s_bfig_rows);
    ra_mp3_scratch = hb_os_alloc(ra_mp3_scratch_bytes());
    s_pag_scratch = hb_os_alloc(ra_ui_scratch_bytes());
    if (!s_pkg_p || !s_loading_p || !s_books || !s_hero_px || !s_bfig || !s_bfig_rows ||
        !ra_mp3_scratch || !s_pag_scratch) {
        big_free();
        return 0;
    }
    memset(s_pkg_p, 0, sizeof *s_pkg_p);    /* as .bss was */
    memset(s_loading_p, 0, sizeof *s_loading_p);
    memset(s_books, 0, MAX_BOOKS * sizeof *s_books);
    memset(s_hero_px, 0, RA_HERO_BYTES);
    memset(s_bfig, 0, RA_UI_MAX_FIGURES * sizeof *s_bfig);
    memset(s_bfig_rows, 0, RA_FIG_MAX * sizeof *s_bfig_rows);
    ra_ui_set_scratch(s_pag_scratch);
    return 1;
}

/* Every OS heap block the app holds, on every way out (Home while playing,
 * paused, mid-slide, in landscape, from a panel or a figure, sleep, another
 * app's launch): the resident calls this through prepare_unload once the
 * unload is certain, and may call it again before a cached relaunch. */
static void free_app_buffers(void)
{
    if (s_released) return;                 /* a second call: all of it is gone */
    uint32_t ul = hb_os_heap_largest(), uf = hb_os_heap_free();
    hb_trace_log("RAHEAPU", ul, uf);
    ra_shot_stop();                         /* closes a partial .raw, frees its block */
    s_tr_pool_try = 0;
    ra_trans_unload();
    home_snapshot_free();
    fig_free_all();
    flush_slide_save();
    flush_export();                         /* Home or unload: the reader goes */
    if (s_pkg_p && s_pkg.vocalizer && s_current_book >= 0) save_position_file("home");
    release_primary();                      /* the save above reads s_view */
    cb_search_release(NULL);                /* Search open at Home: its index and text */
    ra_rotate_release();                    /* the panel back to portrait, canvas freed */
    big_free();
    ra_lv_pool_free();                      /* last: no LVGL call after this */
    s_released = 1;
    uint32_t fl = hb_os_heap_largest(), ff = hb_os_heap_free();
    hb_trace_log("RAHEAPF", fl, ff);
    heap_log("U", ul, uf, "F", fl, ff);
}

/* Queued lead in ms while our own voice plays, else -1 (nothing to guard). */
static int32_t tr_lead_ms(void)
{
    if (!s_audio_active || !s_was_playing || ra_playback_background() || s_lead_rate <= 0) return -1;
    return (int32_t)(((uint64_t)ra_out_lead_frames() * 1000u) / (uint32_t)s_lead_rate);
}

static void transitions_env(void)
{
    /* Either path can allocate before a local audio stream is opened. */
    ra_out_init();
    ra_out_set_app_unload(free_app_buffers);
    ra_trans_env_t env;
    memset(&env, 0, sizeof env);
    env.alloc = tr_alloc;
    env.free = tr_free;
    env.heap_free = tr_heap_free;
    env.lead_ms = tr_lead_ms;
    env.now_us = tr_now_us;
    env.trace = tr_trace;
    env.reclaim = tr_reclaim;
    /* Only a synchronous direct surface may skip the SDK's alpha pass. */
    if (hb_lv_framebuffer() == lv_display_get_user_data(lv_display_get_default()))
        env.surface = hb_lv_framebuffer();
    env.at_rest = ra_w_clear_held;   /* a snapshot shows no tap hold-over */
    ra_trans_set_env(&env);
    ra_w_set_trace(tr_trace);   /* RAPRESS: one line per press (delayed press look) */
}

/* The Library under a left-edge slide: its root, hidden behind the reader. */
static lv_obj_t *cb_library_root(void *ctx)
{
    (void)ctx;
    ra_library_t *lib = s_lib;
    /* A back swipe snapshots the hidden destination before show(). */
    if (!lib) return NULL;
    ra_library_apply_theme(lib);
    ra_library_apply_fonts(lib);
    return ra_library_root(lib);
}

static ra_ui_callbacks_t make_reader_cbs(void)
{
    static ra_ui_callbacks_t cbs;
    memset(&cbs, 0, sizeof cbs);
    if (s_pkg.vocalizer) cbs.speak = speech_start;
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
    cbs.swiped = cb_swiped;
    cbs.bookmarks_changed = cb_bookmarks_changed;
    cbs.library_root = cb_library_root;
    cbs.search_index = cb_search_index;
    cbs.search_release = cb_search_release;
    cbs.line_text = cb_line_text;
    return cbs;
}

static ra_library_cbs_t make_library_cbs(void)
{
    ra_library_cbs_t cbs;
    memset(&cbs, 0, sizeof cbs);
    cbs.book_count = lib_book_count;
    cbs.book_id = lib_book_id;
    cbs.book_title = lib_book_title;
    cbs.book_author = lib_book_author;
    cbs.book_progress = lib_book_progress;
    cbs.book_state = lib_book_state;
    cbs.book_meta = lib_book_meta;
    cbs.book_voice = lib_book_voice;
    cbs.book_cover = lib_book_cover;
    cbs.open_book = lib_open_book;
    cbs.status = lib_status;
    cbs.now_reading = lib_now_reading;
    cbs.resume_reader = lib_resume_reader;
    cbs.open_settings = lib_open_settings;
    if (home_supported()) cbs.go_home = lib_go_home;   /* F11c */
    return cbs;
}

/* ---- opening books / switching screens ---------------------------------- */

static void open_ui_for_chapter(int index, int32_t pos_ms, int playing, int following)
{
    if (!s_ui || index < 0 || index >= s_pkg.chapter_count) return;
    const chapter_meta_t *m = &s_pkg.chapters[index];
    ra_ui_open_opts_t o;
    memset(&o, 0, sizeof o);
    o.book_title = s_pkg.title;
    o.chapter_id = m->id;
    o.audio_id = (s_be.mock || s_audio_active) ? m->audio_id : NULL;
    o.media_ms = pos_ms;
    o.playing = playing ? 1 : 0;
    o.start_following = following ? 1 : 0;
    o.figure_slot = s_view->fig_count ? s_view->fig_slot : NULL;
    o.inline_map = s_view->inl.count ? &s_view->inl : NULL;
    o.rich = s_view->rich.rows ? &s_view->rich : NULL;
    ra_ui_open_chapter(s_ui, &s_view->chapter, s_view->lines, s_view->para, &o);
}

static void show_reader(void)
{
    if (s_lib_set) ra_setpanel_show(s_lib_set, 0);
    if (s_lib) ra_library_show(s_lib, 0);
    if (s_ui) lv_obj_remove_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
}

static void show_library_screen(void)
{
    apply_layout(RA_LAYOUT_PORTRAIT);    /* F13: the Library is portrait only */
    if (s_ui) lv_obj_add_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
    if (s_lib) {
        if (s_lib_narrating) ra_library_show_playback(s_lib);
        else ra_library_show(s_lib, 1);
    }
}

static void cb_exit_to_library(void *ctx)
{
    (void)ctx;
    fig_close_now();
    speech_stop();
    if (s_current_book >= 0) save_position_file("library");
    flush_export();                         /* the reader closes */
    uint32_t why = 0x10u | (s_audio_active ? 1u : 0u);
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        int fresh = ra_playback_state(&a);
        if (!fresh && ra_playback_background()) return;
        why |= (a.playing ? 2u : 0u) | (fresh ? 4u : 0u);
        if (a.playing && s_current_book >= 0) {
            /* Spec: narration keeps playing in the Library, which shows the
             * book as "Now reading"; its row returns to the reader as it is.
             * The reader stays built (hidden) and the poll keeps following. */
            s_lib_narrating = 1;
            s_lib_ended = 0;
            hb_trace_log("RALIBX", (uint32_t)s_current_book, 1u);
            show_library_screen();
            return;
        }
        if (a.playing) ra_playback_pause();
        ra_playback_close();
        s_audio_active = 0;
    }
    /* b: 0x10 | 4 fresh state | 2 was playing | 1 audio was open (narration stopped) */
    hb_trace_log("RALIBX", (uint32_t)s_current_book, why);
    s_lib_narrating = 0;
    ra_media_claim(0);
    if (s_be.mock) s_be.mock = 0;
    s_current_book = -1;
    s_chapter_index = s_preparing = -1;
    scan_library();
    show_library_screen();
}

static void open_book_index(int i, int auto_start)
{
    if (i < 0 || i >= s_book_count) return;
    flush_export();                         /* the Library closes */
    s_retry_book = -1;
    book_entry_t *be = &s_books[i];
    if (be->broken) {
        if (s_lib) ra_library_set_notice(s_lib, be->broken == 2 ?
                                         "Too many chapters" : RA_LIB_BROKEN_NOTICE);
        return;
    }
    if (s_lib_narrating && s_audio_active && i == s_current_book && s_ui) {
        /* "Now reading": back to the narrating book, nothing reloads. */
        s_lib_narrating = 0;
        hb_trace_log("RAOPEN", (uint32_t)i, 0x80000000u);
        show_reader();
        return;
    }
    fig_close_now();
    /* stop any previous book audio */
    if (s_audio_active) {
        if (!ra_playback_pause()) return;
        apply_backend_snapshot();
        save_position_file("replace");
        ra_playback_close();
        s_audio_active = 0;
    }
    if (s_lib_narrating) {
        /* A bad replacement must leave the Library with stock controls. */
        s_lib_narrating = 0;
        s_current_book = -1;
        ra_media_claim(0);
    }
    s_be.mock = 0;
    /* Contents borrows titles from one package and creates its rows once.
     * Drop the hidden reader before replacing that package. The Now reading
     * fast path above and ordinary chapter crossings retain the same UI. */
    if (s_ui) {
        ra_ui_destroy(s_ui);
        s_ui = NULL;
    }
    char root[96];
    if (!build_root_for(be->rel_dir, root, sizeof root)) return;
    int n = 0;
    for (const char *p = root; *p && n < (int)sizeof(s_root) - 1; p++) s_root[n++] = *p;
    s_root[n] = 0;
    if (!load_manifest()) {
        if (s_lib) ra_library_set_notice(s_lib, s_pkg.too_many_chapters ?
                                         "Too many chapters" : RA_LIB_BROKEN_NOTICE);
        return;
    }
    char saved_ch[RA_CHAPTER_ID_CAP];
    strcpy(saved_ch, "");
    int32_t saved_ms = 0;
    int has_saved = load_position_file_for(be->id, saved_ch, sizeof saved_ch, &saved_ms, NULL);
    /* A voice book saves a sentence index where media time would be. */
    int32_t voice_saved = 0;
    s_voice_at = 0;
    if (s_pkg.vocalizer && has_saved) { voice_saved = saved_ms; saved_ms = 0; }
    hb_speech_book_t live_voice = {.voice = {.op = HB_SAY_ATTACH}};
    int speaking = s_pkg.vocalizer && hb_speech_book(&live_voice) &&
                   !strcmp(live_voice.book, s_pkg.book_id) &&
                   live_voice.chapter < (unsigned)s_pkg.chapter_count;
    s_be.mock = !s_pkg.vocalizer && hb_fs_exists(MOCK_FLAG);
    ra_open_source_t source = s_be.mock ? RA_OPEN_LOCAL : ra_playback_lookup(&s_pkg, &saved_ms);
    if (source == RA_OPEN_BUSY) {
        if (s_lib) ra_library_set_notice(s_lib, "Background audio in use");
        return;
    }
    if (source == RA_OPEN_RETRY) {
        s_retry_book = i;
        return;
    }
    int from_service = source == RA_OPEN_SAVED || source == RA_OPEN_LIVE;
    int start = 0;
    if (speaking) start = (int)live_voice.chapter;
    else if (from_service) {
        has_saved = 1;
        start = chapter_at(s_pkg.chapters, s_pkg.chapter_count, 0, saved_ms);
    } else if (has_saved) {
        for (int c = 0; c < s_pkg.chapter_count; c++)
            if (!strcmp(s_pkg.chapters[c].id, saved_ch)) { start = c; break; }
    }
    s_view = NULL;
    s_preparing = -1;
    if (prepare_chapter(start, 1) < 0) {
        if (s_lib) ra_library_set_notice(s_lib, s_primary ? "Chapter missing or invalid"
                                                          : "Not enough memory to open the book");
        return;
    }
    ra_ui_callbacks_t cbs = make_reader_cbs();
    s_bfig_count = 0;                        /* Contents Figures: found in steps */
    s_bfig_next = 0;
    apply_layout(RA_LAYOUT_PORTRAIT);    /* F13: a new reader is built in portrait */
    s_ui = ra_ui_create(lv_screen_active(), &cbs);
    int rows = ra_ui_chapter_button_count(s_ui);
    hb_trace_log("RACHMAP", (uint32_t)s_pkg.chapter_count, (uint32_t)rows);
    if (!s_ui || rows != s_pkg.chapter_count) {
        ra_ui_destroy(s_ui);
        s_ui = NULL;
        if (s_lib) ra_library_set_notice(s_lib, "Could not load Contents");
        return;
    }
    ra_settings_t set;
    current_settings(&set);
    ra_ui_set_settings(s_ui, &set);
    use_prepared_chapter();
    const chapter_meta_t *m = &s_pkg.chapters[start];
    int32_t start_pos;
    if (from_service) {
        /* A live voice may be in the gap between two chapter ranges. */
        start_pos = saved_ms;
    } else if (has_saved) {
        start_pos = saved_ms;
        if (start_pos < (int32_t)m->start_ms) start_pos = (int32_t)m->start_ms;
        if (m->end_ms > m->start_ms && start_pos >= (int32_t)m->end_ms) start_pos = (int32_t)m->end_ms - 1;
    } else {
        start_pos = (int32_t)m->start_ms;
    }
    s_current_book = i;
    hb_trace_log("RAOPEN", (uint32_t)i, (uint32_t)start_pos);
    int audio_id_present = 0;
    int playing = 0;
    if (s_be.mock) {
        memset(&s_be, 0, sizeof s_be);
        s_be.mock = 1;
        s_be.duration_ms = (int32_t)m->audio_duration_ms;
        s_be.pos_ms = start_pos;
        s_be.playing = 1;
        s_be.last_tick_ms = hb_time_uptime_ms();
        int k = 0; for (; m->audio_id[k] && k < (int)sizeof(s_be.audio_id)-1; k++) s_be.audio_id[k] = m->audio_id[k];
        s_be.audio_id[k] = 0;
        audio_id_present = 1;
        playing = 1;
    } else {
        const audio_file_t *af = book_audio_file(m);
        if (af && af->stream.present) {
            unsigned percent = (unsigned)(ra_speed_permille(s_speed) / 10);
            if (ra_playback_open(&s_pkg, s_root, af, source, percent, start_pos)) {
                s_audio_active = 1;
                if (source != RA_OPEN_LIVE && ra_playback_background())
                    ra_playback_publish_cues(&s_pkg, read_pkg_file, &s_loading);
                s_lead_rate = af->stream.sample_rate;
                apply_speed();
                if (source == RA_OPEN_LIVE) {
                    ra_audio_state_t live;
                    if (ra_playback_state(&live)) {
                        start_pos = live.pos_ms;
                        playing = live.playing;
                        hb_trace_log("P8ATTACH", (uint32_t)start_pos, (uint32_t)playing);
                    }
                }
                hb_trace_log("RAAUD", (uint32_t)start_pos, (uint32_t)af->stream.total_frames);
                audio_id_present = 1;
            }
        }
    }
    ra_media_claim(1);   /* the open book owns the media key even if audio failed */
    if (s_ui) ra_ui_set_mock_badge(s_ui, s_be.mock);
    open_ui_for_chapter(start, start_pos, playing, 1);
    if (s_pkg.vocalizer && !speaking && has_saved) {
        int count = s_view->chapter.sentence_count;
        s_voice_at = voice_saved < count ? (int)voice_saved : count - 1;
        if (s_voice_at < 0) s_voice_at = 0;
        hb_trace_log("P5RESUME", (uint32_t)start, (uint32_t)s_voice_at);
        if (s_voice_at > 0) ra_ui_speech(s_ui, s_voice_at, 0, 0, 0);   /* the page it stopped on */
    }
    if (speaking) {
        hb_trace_log("P5ATTACH", live_voice.chapter, live_voice.voice.index);
        speech_show(&live_voice.voice);
    }
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        if (ra_playback_state(&a)) ra_ui_update(s_ui, m->audio_id, a.pos_ms, a.playing);
    }
    if (!has_saved && !s_be.mock) ra_ui_set_chrome_open(s_ui, 1);
    if (!has_saved && s_be.mock) ra_ui_set_chrome_open(s_ui, 0);
    load_bookmarks_for(be->id);
    reconcile_export();
    /* Opened at a saved position: "Resumed · 12:04" for 3 s (goals F9). */
    if (has_saved && start_pos > (int32_t)m->start_ms) ra_ui_show_resumed(s_ui);
    s_last_poll_ms = hb_time_uptime_ms();
    s_last_autosave_ms = s_last_poll_ms;
    s_was_playing = playing;
    show_reader();
    if ((s_audio_active || s_pkg.vocalizer) && !from_service && !speaking && auto_start) cb_set_playing(NULL, 1);
    tr_pool_arm();                       /* F11: the slide pair, once the book has what it needs */
    hb_trace_log("RAHEAPO", hb_os_heap_largest(), hb_os_heap_free());
    (void)audio_id_present;
}

HB_APP_ENTRY(payload_entry)
{
    /* Keep the panel awake like RetailOS's own now-playing screen: without
     * this the OS idle timer dims and sleeps the screen ~20-40 s into reading
     * or listening, which also stops the frame callback that drives audio. */
    hb_wake_lock(true);
    hb_trace_init();
    /* The unload hook first: from here on every block taken is given back
     * however the app leaves, even before the Library exists. */
    ra_out_init();
    ra_out_set_app_unload(free_app_buffers);
    uint32_t ll, lf;
    ra_lv_pool_launch_heap(&ll, &lf);
    hb_trace_log("RAHEAPL", ll, lf);
    uint32_t lv_bytes = ra_lv_pool_grow();
    int big = big_alloc();
    hb_trace_log("RALVPOOL", lv_bytes, big ? hb_os_heap_largest() : 0u);
    /* F11c: before anything can draw, while the LCD still shows Home. */
    if (big) home_snapshot_take();
    hb_fs_mkdir("/Data");
    hb_fs_mkdir(PKG_ROOT);
    hb_fs_mkdir(BOOKS_DIR);
    hb_fs_mkdir(STATE_DIR);
    heap_log("L", ll, lf, NULL, 0, 0);
    if (!big || lv_bytes < RA_LV_POOL_TOTAL / 2u) {
        /* Not enough OS heap for the reader: say so and hold nothing more. */
        lv_obj_t *msg = lv_label_create(lv_screen_active());
        lv_label_set_text(msg, "Not enough memory.\nPress Home and open ReadAlong again.");
        lv_obj_center(msg);
        hb_trace_log("RANOMEM", lv_bytes, (uint32_t)big);
        return;
    }

    load_theme_setting();
    trace_fonts();
    uint32_t live = ra_live_recording();
    s_reattaching = live && !hb_fs_exists(MOCK_FLAG);
    if (s_reattaching) playback_checkpoint();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(ra_theme()->paper), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    /* Every launch starts portrait, as the display does; the first turn
     * (apply_layout) moves the layout table and the slide size. */
    ra_layout_set(0);
    ra_trans_set_size(RA_TR_W, RA_TR_H);

    scan_library();
    ra_library_cbs_t lcbs = make_library_cbs();
    s_lib = ra_library_create(scr, &lcbs);
    if (!s_lib) return;
    show_library_screen();
    ra_media_claim(0);   /* physical Play/Pause stays stock-owned on the Library */

    s_last_poll_ms = hb_time_uptime_ms();
    s_last_autosave_ms = s_last_poll_ms;
    lv_display_add_event_cb(lv_display_get_default(), measure_display, LV_EVENT_ALL, NULL);
    orient_attach();
    transitions_env();
    shot_env();
    hb_lv_set_frame_cb(on_frame);
    hb_lv_set_post_cb(after_frame);
    hb_speech_book_t live_voice = {.voice = {.op = HB_SAY_ATTACH}};
    if (hb_speech_book(&live_voice)) {
        for (int i = 0; i < s_book_count; ++i) {
            if (s_books[i].vocalizer && !strcmp(s_books[i].id, live_voice.book)) {
                s_retry_book = i;
                return;
            }
        }
        hb_speech_t stop = {.op = HB_SAY_STOP};
        hb_speech(&stop);
        ra_library_set_notice(s_lib, "Speaking book unavailable");
        return;
    }
    if (s_reattaching) {
        int match = -1;
        for (int i = 0; i < s_book_count; ++i) {
            if (s_books[i].recording != live) continue;
            if (match >= 0) {
                s_reattaching = 0;
                ra_library_set_notice(s_lib, "Choose the playing book");
                return;
            }
            match = i;
        }
        if (match >= 0) {
            /* Let the launcher return before building the reader. Doing
             * both in this callback can delay audiod by a full 128 ms. */
            ra_library_show(s_lib, 0);
            s_retry_book = match;
        } else {
            s_reattaching = 0;
            ra_library_set_notice(s_lib, "Playing book unavailable");
        }
        return;
    }
    if (hb_fs_exists(PKG_ROOT "/.autoopen") && s_book_count > 0) {
        char sel[16];
        uint32_t n = hb_fs_read(PKG_ROOT "/.autoopen", sel, sizeof sel - 1);
        sel[n < sizeof sel ? n : sizeof sel - 1] = 0;
        int idx = 0, any = 0;
        for (const char *q = sel; *q >= '0' && *q <= '9'; q++) { idx = idx * 10 + (*q - '0'); any = 1; if (idx >= MAX_BOOKS) break; }
        if (!any) idx = 0;
        if (idx >= s_book_count) idx = 0;
        hb_trace_log("RAAUTO", (uint32_t)idx, (uint32_t)s_book_count);
        open_book_index(idx, 1);
    }
}
