/*
 * ReadAlong — native NanoApps reader for iPod nano 7 (240x432 LVGL surface).
 *
 * It loads a ReadAlong v1 package from /Data/ReadAlong (manifest.json, chapter
 * text and cue tables under chapters/), renders it with the shared ra_ui LVGL
 * frontend, and talks to audio through core/readalong_player.h.
 *
 * Audio policy:
 *   - Stock backend: the published NanoApps SDK e81e150 exposes only
 *     play/pause/next/prev. It has no documented track identity, authoritative
 *     media clock, or arbitrary seek. Unless/until a hardware probe verifies
 *     those calls, this backend reports RA_PLAYER_UNSUPPORTED: the reader still
 *     displays and lets you browse, but follow/tap-to-seek are disabled and the
 *     UI says why. We deliberately do not use a wall-clock timer as playhead
 *     and do not register a second Play/Pause handler.
 *   - Demo clock backend (/Data/ReadAlong/.mock_clock present, for NanoEmu or
 *     UI review only): an in-app simulated media clock implementing the full
 *     player contract. It plays no sound and is labelled as a demo clock.
 */
#include "hb_sdk.h"
#include "hb_prefs.h"
#include "hb_shared.h"
#include "ra_key_nav.h"
#include "hb_heap.h"
#include "ra_chapter.h"
#include "lvgl/lvgl.h"
#include <string.h>
#include "readalong.h"
#include "readalong_player.h"
#include "ra_ui.h"
#include "ra_library.h"
#include "ra_refill.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_audio_out.h"
#include "ra_figure.h"
#include "hb_heap.h"

#define PKG_ROOT       "/Data/ReadAlong"
#define BOOKS_DIR      PKG_ROOT "/books"
#define STATE_DIR      PKG_ROOT "/state"
#define MANIFEST_MAX   24576
#define MAX_FILES      4
#define MAX_CHAPTERS   32
#define MAX_BOOKS      12
#define MOCK_FLAG      PKG_ROOT "/.mock_clock"
#define SETTINGS_FILE  STATE_DIR "/settings.cfg"   /* global: theme=light|dark, figures=off */

typedef struct {
    char id[RA_AUDIO_ID_CAP];
    char file[64];
    uint32_t duration_ms;
    ra_stream_info_t stream;
} audio_file_t;

typedef struct {
    char book_id[RA_BOOK_ID_CAP];
    char title[RA_TITLE_CAP];
    char author[RA_AUTHOR_CAP];
    audio_file_t files[MAX_FILES];
    int file_count;
    chapter_meta_t chapters[MAX_CHAPTERS];
    int chapter_count;
    int cover_present;
    char cover_hero[64];
    char cover_thumb[64];
    int32_t cover_w, cover_h, cover_tw, cover_th;
} package_t;

typedef struct {
    const char *p;
    const char *end;
} jcur_t;

static char s_manifest[MANIFEST_MAX];
static chapter_view_t s_primary;
static chapter_view_t *s_view, *s_extra;
static chapter_load_t s_loading;
static int s_preparing = -1;
static int s_failed_follow = -1;
static uint32_t s_stage_max_us;
static package_t s_pkg;
static int s_chapter_index = -1;
static char s_root[96] = PKG_ROOT;
static ra_ui_t *s_ui;
static ra_library_t *s_lib;
static int s_reader_ready;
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
    int has_stream;
    int32_t saved_ms;
    int progress;          /* 0..1000, -1 = never opened */
    int finished;
    int cover_ok;
    char cover_hero[64];
    uint8_t cover_px[52 * 72 * 2];
    lv_image_dsc_t cover_dsc;
} book_entry_t;

static book_entry_t s_books[MAX_BOOKS];
static int s_book_count;
static int s_current_book = -1;
static int s_lib_narrating;        /* Library shown while the current book narrates */
static int s_audio_active;      /* real PCM engine owns the book audio */
static int s_pending_resume;    /* start audio after opening a new book? */
static uint32_t s_audio_serial;
static uint8_t s_hero_px[120 * 168 * 2];
static lv_image_dsc_t s_hero_dsc;
static int s_hero_loaded_idx = -1;

/* ---- minimal JSON reader ------------------------------------------------- */

static void j_ws(jcur_t *c)
{
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\n' || *c->p == '\r' || *c->p == '\t'))
        c->p++;
}

static int j_peek(jcur_t *c)
{
    j_ws(c);
    return c->p < c->end ? (unsigned char)*c->p : -1;
}

static int j_take(jcur_t *c, char ch)
{
    if (j_peek(c) != (unsigned char)ch) return 0;
    c->p++;
    return 1;
}

static unsigned j_hex4(jcur_t *c)
{
    unsigned v = 0;
    for (int i = 0; i < 4 && c->p < c->end; i++) {
        unsigned char h = (unsigned char)*c->p++;
        v <<= 4;
        if (h >= '0' && h <= '9') v |= h - '0';
        else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
        else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
    }
    return v;
}

static int j_string(jcur_t *c, char *out, int cap)
{
    if (!j_take(c, '"')) return 0;
    int n = 0;
    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            if (out && cap > 0) out[n < cap ? n : cap - 1] = 0;
            return 1;
        }
        if (ch == '\\') {
            if (c->p >= c->end) return 0;
            ch = (unsigned char)*c->p++;
            switch (ch) {
                case '"': case '\\': case '/': break;
                case 'b': ch = '\b'; break;
                case 'f': ch = '\f'; break;
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                case 'u': {
                    /* \uXXXX (and surrogate pairs) become UTF-8, so titles
                     * written with ASCII escapes draw with the book fonts
                     * like raw UTF-8 ones. A sequence that does not fit in
                     * out is dropped whole, never cut. */
                    unsigned v = j_hex4(c);
                    if (v >= 0xD800 && v <= 0xDBFF && c->end - c->p >= 6 &&
                        c->p[0] == '\\' && c->p[1] == 'u') {
                        const char *save = c->p;
                        c->p += 2;
                        unsigned lo = j_hex4(c);
                        if (lo >= 0xDC00 && lo <= 0xDFFF)
                            v = 0x10000u + ((v - 0xD800u) << 10) + (lo - 0xDC00u);
                        else {
                            c->p = save;
                            v = 0xFFFDu;
                        }
                    }
                    else if (v >= 0xD800 && v <= 0xDFFF) v = 0xFFFDu;
                    unsigned char u8[4];
                    int k;
                    if (v < 0x80) { u8[0] = (unsigned char)v; k = 1; }
                    else if (v < 0x800) {
                        u8[0] = (unsigned char)(0xC0 | (v >> 6));
                        u8[1] = (unsigned char)(0x80 | (v & 0x3F)); k = 2;
                    }
                    else if (v < 0x10000) {
                        u8[0] = (unsigned char)(0xE0 | (v >> 12));
                        u8[1] = (unsigned char)(0x80 | ((v >> 6) & 0x3F));
                        u8[2] = (unsigned char)(0x80 | (v & 0x3F)); k = 3;
                    }
                    else {
                        u8[0] = (unsigned char)(0xF0 | (v >> 18));
                        u8[1] = (unsigned char)(0x80 | ((v >> 12) & 0x3F));
                        u8[2] = (unsigned char)(0x80 | ((v >> 6) & 0x3F));
                        u8[3] = (unsigned char)(0x80 | (v & 0x3F)); k = 4;
                    }
                    if (out && n + k <= cap - 1)
                        for (int i = 0; i < k; i++) out[n + i] = (char)u8[i];
                    else if (out && n < cap) cap = n + 1;   /* stop writing here */
                    n += k;
                    continue;
                }
                default: break;
            }
        }
        if (out && n < cap - 1) out[n] = (char)ch;
        n++;
    }
    return 0;
}

static int j_skip(jcur_t *c);

static int j_skip_array(jcur_t *c)
{
    if (!j_take(c, '[')) return 0;
    if (j_take(c, ']')) return 1;
    for (;;) {
        if (!j_skip(c)) return 0;
        if (j_take(c, ']')) return 1;
        if (!j_take(c, ',')) return 0;
    }
}

static int j_skip_object(jcur_t *c)
{
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 1;
    for (;;) {
        if (!j_string(c, 0, 0) || !j_take(c, ':') || !j_skip(c)) return 0;
        if (j_take(c, '}')) return 1;
        if (!j_take(c, ',')) return 0;
    }
}

static int j_skip(jcur_t *c)
{
    int ch = j_peek(c);
    if (ch == '"') return j_string(c, 0, 0);
    if (ch == '{') return j_skip_object(c);
    if (ch == '[') return j_skip_array(c);
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        while (c->p < c->end && (*c->p == '-' || *c->p == '+' || *c->p == '.' || *c->p == 'e' || *c->p == 'E' ||
                                  (*c->p >= '0' && *c->p <= '9'))) c->p++;
        return 1;
    }
    static const char k_null[] = "null", k_true[] = "true", k_false[] = "false";
    const char *keys[] = { k_null, k_true, k_false };
    for (int i = 0; i < 3; i++) {
        int n = i == 0 ? 4 : (i == 1 ? 4 : 5);
        if (c->p + n <= c->end) {
            int same = 1;
            for (int j = 0; j < n; j++) if (c->p[j] != keys[i][j]) { same = 0; break; }
            if (same) { c->p += n; return 1; }
        }
    }
    return 0;
}

static int j_int(jcur_t *c, int32_t *out)
{
    j_ws(c);
    int neg = 0;
    if (c->p < c->end && *c->p == '-') { neg = 1; c->p++; }
    if (c->p >= c->end || *c->p < '0' || *c->p > '9') return 0;
    int64_t v = 0;
    while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
        v = v * 10 + (*c->p - '0');
        if (v > 0x7fffffffLL) return 0;
        c->p++;
    }
    if (c->p < c->end && *c->p == '.') {
        while (c->p < c->end && ((*c->p >= '0' && *c->p <= '9') || *c->p == '.')) c->p++;
    }
    *out = (int32_t)(neg ? -v : v);
    return 1;
}

/* ---- manifest parsing ---------------------------------------------------- */

static int parse_cover(jcur_t *c)
{
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 0;
    char format[16];
    format[0] = 0;
    s_pkg.cover_present = 1;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        int32_t v = 0;
        if (!strcmp(key, "hero")) { if (!j_string(c, s_pkg.cover_hero, sizeof s_pkg.cover_hero)) return 0; }
        else if (!strcmp(key, "thumb")) { if (!j_string(c, s_pkg.cover_thumb, sizeof s_pkg.cover_thumb)) return 0; }
        else if (!strcmp(key, "format")) { if (!j_string(c, format, sizeof format)) return 0; }
        else if (!strcmp(key, "width")) { if (!j_int(c, &v)) return 0; s_pkg.cover_w = v; }
        else if (!strcmp(key, "height")) { if (!j_int(c, &v)) return 0; s_pkg.cover_h = v; }
        else if (!strcmp(key, "thumb_width")) { if (!j_int(c, &v)) return 0; s_pkg.cover_tw = v; }
        else if (!strcmp(key, "thumb_height")) { if (!j_int(c, &v)) return 0; s_pkg.cover_th = v; }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) break;
        if (!j_take(c, ',')) return 0;
    }
    if (strcmp(format, "rgb565le") || !s_pkg.cover_hero[0] || !s_pkg.cover_thumb[0] ||
        s_pkg.cover_w != 120 || s_pkg.cover_h != 168 ||
        s_pkg.cover_tw != 52 || s_pkg.cover_th != 72)
        s_pkg.cover_present = 0;
    return 1;
}

static int parse_book(jcur_t *c)
{
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 1;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        if (!strcmp(key, "id")) { if (!j_string(c, s_pkg.book_id, sizeof s_pkg.book_id)) return 0; }
        else if (!strcmp(key, "title")) { if (!j_string(c, s_pkg.title, sizeof s_pkg.title)) return 0; }
        else if (!strcmp(key, "author")) { if (!j_string(c, s_pkg.author, sizeof s_pkg.author)) return 0; }
        else if (!strcmp(key, "cover")) { if (!parse_cover(c)) return 0; }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) return 1;
        if (!j_take(c, ',')) return 0;
    }
}

static int parse_stream(jcur_t *c, ra_stream_info_t *st)
{
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 0;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        int32_t v = 0;
        if (!strcmp(key, "format")) { if (!j_string(c, st->format, sizeof st->format)) return 0; }
        else if (!strcmp(key, "codec")) { if (!j_string(c, st->codec, sizeof st->codec)) return 0; }
        else if (!strcmp(key, "dir")) { if (!j_string(c, st->dir, sizeof st->dir)) return 0; }
        else if (!strcmp(key, "pattern")) { if (!j_string(c, st->pattern, sizeof st->pattern)) return 0; }
        else if (!strcmp(key, "sample_rate")) { if (!j_int(c, &v) || v < 0) return 0; st->sample_rate = v; }
        else if (!strcmp(key, "channels")) { if (!j_int(c, &v) || v < 0) return 0; st->channels = v; }
        else if (!strcmp(key, "bitrate_kbps")) { if (!j_int(c, &v) || v < 0) return 0; st->bitrate_kbps = v; }
        else if (!strcmp(key, "frame_samples")) { if (!j_int(c, &v) || v < 0) return 0; st->frame_samples = v; }
        else if (!strcmp(key, "frames_per_segment")) { if (!j_int(c, &v) || v < 0) return 0; st->frames_per_segment = v; }
        else if (!strcmp(key, "preroll_frames")) { if (!j_int(c, &v) || v < 0) return 0; st->preroll_frames = v; }
        else if (!strcmp(key, "total_frames")) { if (!j_int(c, &v) || v < 0) return 0; st->total_frames = v; }
        else if (!strcmp(key, "segment_count")) { if (!j_int(c, &v) || v < 0) return 0; st->segment_count = v; }
        else if (!strcmp(key, "duration_ms")) { if (!j_int(c, &v) || v < 0) return 0; st->duration_ms = v; }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) break;
        if (!j_take(c, ',')) return 0;
    }
    st->present = st->sample_rate > 0 && st->total_frames > 0 && st->segment_count > 0 &&
                  st->frames_per_segment > 0 && st->dir[0] && st->pattern[0];
    return 1;
}

static int parse_audio_file(jcur_t *c)
{
    audio_file_t f;
    memset(&f, 0, sizeof f);
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 0;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        if (!strcmp(key, "id")) { if (!j_string(c, f.id, sizeof f.id)) return 0; }
        else if (!strcmp(key, "file")) { if (!j_string(c, f.file, sizeof f.file)) return 0; }
        else if (!strcmp(key, "duration_ms")) { int32_t v; if (!j_int(c, &v) || v < 0) return 0; f.duration_ms = (uint32_t)v; }
        else if (!strcmp(key, "sha256")) { char tmp[72]; if (!j_string(c, tmp, sizeof tmp)) return 0; }
        else if (!strcmp(key, "stream")) { if (!parse_stream(c, &f.stream)) return 0; }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) break;
        if (!j_take(c, ',')) return 0;
    }
    if (s_pkg.file_count < MAX_FILES && f.id[0])
        s_pkg.files[s_pkg.file_count++] = f;
    return 1;
}

static int parse_audio(jcur_t *c)
{
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 1;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        if (!strcmp(key, "files")) {
            if (!j_take(c, '[')) return 0;
            if (!j_take(c, ']')) {
                for (;;) {
                    if (!parse_audio_file(c)) return 0;
                    if (j_take(c, ']')) break;
                    if (!j_take(c, ',')) return 0;
                }
            }
        } else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) return 1;
        if (!j_take(c, ',')) return 0;
    }
}

static int parse_chapter(jcur_t *c)
{
    chapter_meta_t m;
    memset(&m, 0, sizeof m);
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 0;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        int32_t v = 0;
        if (!strcmp(key, "id")) { if (!j_string(c, m.id, sizeof m.id)) return 0; }
        else if (!strcmp(key, "title")) { if (!j_string(c, m.title, sizeof m.title)) return 0; }
        else if (!strcmp(key, "text")) { if (!j_string(c, m.text, sizeof m.text)) return 0; }
        else if (!strcmp(key, "cues")) { if (!j_string(c, m.cues, sizeof m.cues)) return 0; }
        else if (!strcmp(key, "figures")) { if (!j_string(c, m.figs, sizeof m.figs)) return 0; }
        else if (!strcmp(key, "audio_id")) { if (!j_string(c, m.audio_id, sizeof m.audio_id)) return 0; }
        else if (!strcmp(key, "start_ms")) { if (!j_int(c, &v) || v < 0) return 0; m.start_ms = (uint32_t)v; }
        else if (!strcmp(key, "end_ms")) { if (!j_int(c, &v) || v < 0) return 0; m.end_ms = (uint32_t)v; }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) break;
        if (!j_take(c, ',')) return 0;
    }
    if (s_pkg.chapter_count < MAX_CHAPTERS && m.id[0] && m.text[0] && m.cues[0]) {
        if (!m.title[0]) strcpy(m.title, m.id);
        s_pkg.chapters[s_pkg.chapter_count++] = m;
    }
    return 1;
}

static int parse_chapters(jcur_t *c)
{
    if (!j_take(c, '[')) return 0;
    if (j_take(c, ']')) return 1;
    for (;;) {
        if (!parse_chapter(c)) return 0;
        if (j_take(c, ']')) return 1;
        if (!j_take(c, ',')) return 0;
    }
}

static int manifest_parse(const char *buf, int len)
{
    memset(&s_pkg, 0, sizeof s_pkg);
    jcur_t c = { buf, buf + len };
    if (!j_take(&c, '{')) return 0;
    if (j_take(&c, '}')) return 0;
    for (;;) {
        char key[32];
        if (!j_string(&c, key, sizeof key) || !j_take(&c, ':')) return 0;
        int ok;
        if (!strcmp(key, "book")) ok = parse_book(&c);
        else if (!strcmp(key, "audio")) ok = parse_audio(&c);
        else if (!strcmp(key, "chapters")) ok = parse_chapters(&c);
        else ok = j_skip(&c);
        if (!ok) return 0;
        if (j_take(&c, '}')) break;
        if (!j_take(&c, ',')) return 0;
    }
    for (int i = 0; i < s_pkg.chapter_count; i++) {
        for (int f = 0; f < s_pkg.file_count; f++) {
            if (!strcmp(s_pkg.files[f].id, s_pkg.chapters[i].audio_id)) {
                s_pkg.chapters[i].audio_duration_ms = s_pkg.files[f].duration_ms;
                break;
            }
        }
    }
    return s_pkg.chapter_count > 0 && s_pkg.book_id[0];
}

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
    int n = read_pkg_file("manifest.json", s_manifest, sizeof s_manifest);
    if (n < 0 || !manifest_parse(s_manifest, n)) return 0;
    return 1;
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
    if (s_fig_touch_timer) { lv_timer_delete(s_fig_touch_timer); s_fig_touch_timer = 0; }
    uint32_t held = s_fig_px_bytes + s_fig_need + (s_fig_view ? (uint32_t)RA_FIG_VIEW_BYTES : 0u);
    ra_figure_destroy(s_fig);            /* the image goes before its pixels */
    s_fig = 0;
    fig_free_all();
    s_fig_pinching = 0;
    memset(&s_fig_dsc, 0, sizeof s_fig_dsc);
    if (s_ui) lv_obj_remove_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
    hb_trace_log("RAFIG", 0x05000000u | fig_kb(held), hb_os_heap_largest());
}

static void fig_close_async(void *p) { (void)p; fig_close_now(); }
static void fig_cb_close(void *ctx) { (void)ctx; lv_async_call(fig_close_async, NULL); }

static void fig_cb_want_detail(void *ctx)
{
    (void)ctx;
    if (!s_fig || !s_fig_cur.file2x[0] || s_fig_load) return;
    fig_start_load(s_fig_cur.file2x, s_fig_cur.w2, s_fig_cur.h2, 1);
}

static void *fig_cb_view_alloc(void *ctx, uint32_t bytes)
{
    (void)ctx;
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

static void cb_open_figure(void *ctx, int slot, int sentence)
{
    (void)ctx;
    if (!s_view || slot < 0 || slot >= s_view->fig_count) return;
    if (s_fig) fig_close_now();
    s_fig_cur = s_view->figs[slot];
    ra_out_init();                        /* installs prepare_unload for fig_free_all */
    ra_out_set_app_unload(fig_free_all);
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
    if (s_ui) lv_obj_add_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
    hb_trace_log("RAFIG", 0x01000000u | ((uint32_t)slot << 16) | (uint32_t)(sentence & 0xffff), hb_os_heap_largest());
    int rc = fig_start_load(s_fig_cur.file, s_fig_cur.w, s_fig_cur.h, 0);
    if (rc == -1) ra_figure_set_message(s_fig, "Not enough memory for this figure");
    else if (rc != 0) ra_figure_set_message(s_fig, "Could not read this figure");
    s_fig_touch_seq = (hb_shared && hb_shared->touch_snap.magic == HB_TOUCH_SNAP_MAGIC) ? hb_shared->touch_snap.seq : 0;
    s_fig_pinching = 0;
    s_fig_touch_timer = lv_timer_create(fig_touch_cb, 33, NULL);
}


/* Reserve only after audio has had first use of the OS heap. Keep a
 * stable second view for the lifetime of the UI. The resident owns its
 * release on Home or unload, including cached relaunch. */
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
        chapter_view_t *target = &s_primary;
        if (s_view == &s_primary) {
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
        status = chapter_step(&s_loading, read_pkg_file, ra_ui_paginate);
        uint32_t cost = hb_time_uptime_us() - start;
        if (cost > s_stage_max_us) s_stage_max_us = cost;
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

/* State file: book_id \n chapter_id \n text_id \n media_ms \n percent \n */
static int load_position_file_for(const char *want_book, char *chapter_id, int cap,
                                  int32_t *media_ms, int *percent)
{
    char path[128], buf[224];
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

static void save_position_file(const char *reason)
{
    if (!s_ui || s_chapter_index < 0 || s_current_book < 0 || s_current_book >= s_book_count) return;
    ra_position_t pos;
    if (ra_state_position(ra_ui_state(s_ui), &pos) < 0) return;
    char buf[256];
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
#undef APPEND_LINE
    char path[128];
    state_path_for(be->id, path, sizeof path);
    hb_fs_write(path, buf, (uint32_t)n);
    (void)reason;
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
        be->broken = 1;
        strcpy(be->id, name);
        strcpy(be->title, name);
        strcpy(be->rel_dir, rel_dir ? rel_dir : "");
        be->progress = -1;
        s_book_count++;
        return;
    }
    be->broken = 0;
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
        ra_refill_get_state(&a);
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
        if (!ra_refill_seek(target_ms)) {
            ra_ui_set_notice(s_ui, "Seek unavailable");
            return;
        }
        apply_backend_snapshot();
        return;
    }
    ra_ui_set_notice(s_ui, "Audio not linked");
}

static void cb_set_playing(void *ctx, int playing)
{
    (void)ctx;
    s_key_nav.batch.count = 0;
    hb_trace_log("RAPLAY", playing ? 1u : 0u, s_audio_active ? 1u : 0u);
    if (s_be.mock) {
        be_set_playing(&s_be, playing);
        apply_backend_snapshot();
        return;
    }
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        ra_refill_get_state(&a);
        if (playing) {
            int32_t target = a.pos_ms;
            if (a.ended || (a.duration_ms > 0 && target >= a.duration_ms - 50)) {
                target = (s_chapter_index >= 0 && s_chapter_index < s_pkg.chapter_count)
                         ? (int32_t)s_pkg.chapters[s_chapter_index].start_ms : 0;
            }
            if (!ra_refill_start_at(target)) {
                ra_ui_set_notice(s_ui, "Audio unavailable");
                return;
            }
            reserve_chapter();
            apply_backend_snapshot();
        } else {
            ra_refill_pause();
            apply_backend_snapshot();
            save_position_file("pause");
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
static int cb_current_chapter(void *ctx) { (void)ctx; return s_chapter_index; }

static void open_ui_for_chapter(int index, int32_t pos_ms, int playing, int following);

static void cb_switch_chapter(void *ctx, int index)
{
    (void)ctx;
    s_key_nav.batch.count = 0;
    if (index < 0 || index >= s_pkg.chapter_count || index == s_chapter_index) return;
    const chapter_meta_t *m = &s_pkg.chapters[index];
    if (s_audio_active && strcmp(m->audio_id, s_view->chapter.audio_id)) {
        ra_ui_set_notice(s_ui, "Wrong audio");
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
        s_be.playing = playing = 1;
        s_be.last_tick_ms = hb_time_uptime_ms();
        int k = 0;
        for (; m->audio_id[k] && k < (int)sizeof(s_be.audio_id)-1; k++) s_be.audio_id[k] = m->audio_id[k];
        s_be.audio_id[k] = 0;
    } else if (s_audio_active) {
        /* A playing seek already starts the new run. Do it exactly once. */
        if (!ra_refill_seek(start_ms)) {
            ra_ui_set_notice(s_ui, "Seek unavailable");
            return;
        }
        ra_audio_state_t after;
        ra_refill_get_state(&after);
        playing = after.playing;
    }
    use_prepared_chapter();
    open_ui_for_chapter(index, start_ms, playing, 1);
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

/* F7 owns the LVGL feedback layer. Never move a widget from the worker.
 * A reader without that layer still reports the exact action in the ring. */
enum { KEY_UNAVAILABLE, KEY_PLAY, KEY_PAUSE, KEY_FORWARD, KEY_BACK };
static void key_feedback(int action)
{
#ifdef RA_UI_KEY_ECHO
    if (s_ui) ra_ui_key_echo(s_ui, action);
#else
    (void)action;
#endif
}

static void key_error(const char *message)
{
    s_key_nav.batch.count = 0;
    key_feedback(KEY_UNAVAILABLE);
    if (s_ui && !lv_obj_has_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN))
        ra_ui_set_notice(s_ui, message);
    else if (s_lib)
        ra_library_set_notice(s_lib, message);
}

/* Give the key target one chapter preparation step per frame. Do not
 * disturb the current view, play state or position on a failed load. */
static void key_seek(void)
{
    int ci = s_key_nav.need;
    if (ci < 0 || ci >= s_pkg.chapter_count || !s_view ||
        strcmp(s_pkg.chapters[ci].audio_id, s_view->chapter.audio_id)) {
        key_error("Wrong audio");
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
    if (!ra_refill_seek(pos)) { key_error("Seek unavailable"); return; }
    ra_audio_state_t a;
    ra_refill_get_state(&a);
    if (ci != s_chapter_index) {
        use_prepared_chapter();
        open_ui_for_chapter(ci, a.pos_ms, a.playing, 1);
    } else if (s_ui) {
        ra_ui_update(s_ui, ch->audio_id, a.pos_ms, a.playing);
        ra_ui_follow(s_ui);
    }
    if (!a.playing) save_position_file("gesture");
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
    if (s_audio_active && !ra_refill_get_state(&a)) return;
    ra_key_batch_t *b = &s_key_nav.batch;
    unsigned n = ra_key_collect(hb_shared, &s_ra_media_seq, b);
    if (b->lost) hb_trace_log("RAKDROP", b->lost, b->last_seq);
    if (!n) return;
    uint32_t code = b->codes[n-1];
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
    ra_key_begin(&s_key_nav, ci, a.pos_ms);
    key_seek();
}

/* LVGL can run a refresh without drawing a pixel. Measure only refreshes
 * that flushed an area, including layout and the surface flush itself.
 * These counters do not measure panel scanout or the stock compositor. */
static void measure_display(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_REFR_START) {
        draw.refresh_start = hb_time_uptime_us();
        draw.flushed = draw.full_area = 0;
    } else if (code == LV_EVENT_FLUSH_START) {
        const lv_area_t *area = lv_event_get_param(e);
        if (!area) return;
        draw.flushed = 1;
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
}

static void after_frame(void)
{
    draw.last_us = hb_time_uptime_us() - draw.frame_start;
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
    draw.frames = 0;
}

static void on_frame_work(void);

static void on_frame(void)
{
    draw.frame_start = hb_time_uptime_us();
    on_frame_work();
    if (s_fig_load) fig_pump();          /* last: measured against this frame */
}

static void on_frame_work(void)
{
    uint32_t now = hb_time_uptime_ms();

    key_frame();

    if (s_be.mock) {
        if (now - s_last_poll_ms < 100) return;
        s_last_poll_ms = now;
        be_tick(&s_be, now);
        apply_backend_snapshot();
        return;
    }
    if (!s_audio_active) return;
    ra_refill_frame();
    if (!s_key_nav.batch.count && s_preparing >= 0 &&
        s_loading.phase != CH_FAILED && s_loading.phase != CH_READY)
        (void)prepare_chapter(s_preparing, 0);
    if (now - s_last_poll_ms < 100) return;
    ra_audio_state_t a;
    if (!ra_refill_get_state(&a)) return;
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
        hb_trace_log("RAPOS", (uint32_t)a.pos_ms, (uint32_t)a.playing);
    }

    if (a.playing && now - s_last_autosave_ms >= 5000u) {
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
    if (s_books[i].progress > 0) return RA_LIB_STATE_READING;
    return RA_LIB_STATE_NEW;
}
static const char *lib_book_meta(void *ctx, int i)
{
    (void)ctx;
    return (s_lib_narrating && s_audio_active && i == s_current_book) ? "Now reading" : NULL;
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
        uint32_t need = (uint32_t)sizeof(s_hero_px);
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

static void open_book_index(int i);

static void lib_open_book(void *ctx, int i)
{
    (void)ctx;
    open_book_index(i);
}
static void lib_status(void *ctx, const char *text)
{
    (void)ctx;
    hb_trace_log("RALIB", (uint32_t)(uintptr_t)text, 0);
}

/* ---- global settings (theme) --------------------------------------------- */

/* Read once at launch, before any widget exists. Missing file: light. */
static void load_theme_setting(void)
{
    char buf[64];
    uint32_t n = hb_fs_read(SETTINGS_FILE, buf, sizeof buf - 1);
    if (n > sizeof buf - 1) n = 0;
    buf[n] = 0;
    int theme = ra_theme_parse(buf, (int)n, RA_THEME_LIGHT);
    ra_theme_set(theme);
    s_figures_on = ra_settings_parse_figures(buf, (int)n, 1);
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
}

/* Library toggle: the Library already switched the palette and restyled
 * itself. Persist (one tiny write, only on a tap) and restyle the hidden
 * reader once so it is ready when a book opens. Audio is stopped here:
 * the Library only shows after "< Library" closed the book. */
static void lib_set_theme(void *ctx, int theme)
{
    (void)ctx;
    char buf[48];
    int n = ra_settings_format(theme, s_figures_on, buf, (int)sizeof buf);
    if (n > 0) hb_fs_write(SETTINGS_FILE, buf, (uint32_t)n);
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(ra_theme()->paper), 0);
    int writes = s_ui ? ra_ui_apply_theme(s_ui) : 0;
    hb_trace_log("RATHEME", (uint32_t)theme | 0x100u, (uint32_t)writes);
}

/* Library "Figures: On/Off": persisted with the theme; the next chapter load
 * keeps or leaves out the marker lines. */
static int lib_figures_on(void *ctx) { (void)ctx; return s_figures_on; }
static void lib_set_figures(void *ctx, int on)
{
    (void)ctx;
    s_figures_on = on ? 1 : 0;
    char buf[48];
    int n = ra_settings_format(ra_theme_get(), s_figures_on, buf, (int)sizeof buf);
    if (n > 0) hb_fs_write(SETTINGS_FILE, buf, (uint32_t)n);
    hb_trace_log("RAFIGSET", (uint32_t)s_figures_on, (uint32_t)n);
}

static ra_ui_callbacks_t make_reader_cbs(void)
{
    static ra_ui_callbacks_t cbs;
    memset(&cbs, 0, sizeof cbs);
    cbs.seek = cb_seek;
    cbs.set_playing = cb_set_playing;
    cbs.save_position = cb_save_position;
    cbs.chapter_count = cb_chapter_count;
    cbs.chapter_title = cb_chapter_title;
    cbs.current_chapter = cb_current_chapter;
    cbs.switch_chapter = cb_switch_chapter;
    cbs.status = cb_status;
    cbs.exit_to_library = cb_exit_to_library;
    cbs.open_figure = cb_open_figure;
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
    cbs.book_cover = lib_book_cover;
    cbs.open_book = lib_open_book;
    cbs.status = lib_status;
    cbs.set_theme = lib_set_theme;
    cbs.figures_on = lib_figures_on;
    cbs.set_figures = lib_set_figures;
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
    ra_ui_open_chapter(s_ui, &s_view->chapter, s_view->lines, s_view->para, &o);
}

static void show_reader(void)
{
    if (s_lib) ra_library_show(s_lib, 0);
    if (s_ui) lv_obj_remove_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
}

static void show_library_screen(void)
{
    if (s_ui) lv_obj_add_flag(ra_ui_root(s_ui), LV_OBJ_FLAG_HIDDEN);
    if (s_lib) {
        ra_library_show(s_lib, 1);
        ra_library_refresh(s_lib);
    }
}

static void cb_exit_to_library(void *ctx)
{
    (void)ctx;
    fig_close_now();
    if (s_current_book >= 0) save_position_file("library");
    uint32_t why = 0x10u | (s_audio_active ? 1u : 0u);
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        int fresh = ra_refill_get_state(&a);
        why |= (a.playing ? 2u : 0u) | (fresh ? 4u : 0u);
        if (a.playing && s_current_book >= 0) {
            /* Spec: narration keeps playing in the Library, which shows the
             * book as "Now reading"; its row returns to the reader as it is.
             * The reader stays built (hidden) and the poll keeps following. */
            s_lib_narrating = 1;
            hb_trace_log("RALIBX", (uint32_t)s_current_book, 1u);
            show_library_screen();
            return;
        }
        if (a.playing) ra_refill_pause();
        ra_refill_close();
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

static void open_book_index(int i)
{
    if (i < 0 || i >= s_book_count) return;
    book_entry_t *be = &s_books[i];
    if (be->broken) {
        if (s_lib) ra_library_set_notice(s_lib, "Can't open this book");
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
    if (s_audio_active) { ra_refill_pause(); ra_refill_close(); s_audio_active = 0; }
    if (s_lib_narrating) {
        /* A bad replacement must leave the Library with stock controls. */
        s_lib_narrating = 0;
        s_current_book = -1;
        ra_media_claim(0);
    }
    s_be.mock = 0;
    char root[96];
    if (!build_root_for(be->rel_dir, root, sizeof root)) return;
    int n = 0;
    for (const char *p = root; *p && n < (int)sizeof(s_root) - 1; p++) s_root[n++] = *p;
    s_root[n] = 0;
    if (!load_manifest()) {
        if (s_lib) ra_library_set_notice(s_lib, "Can't open this book");
        return;
    }
    char saved_ch[RA_CHAPTER_ID_CAP];
    strcpy(saved_ch, "");
    int32_t saved_ms = 0;
    int has_saved = load_position_file_for(be->id, saved_ch, sizeof saved_ch, &saved_ms, NULL);
    int start = 0;
    if (has_saved) {
        for (int c = 0; c < s_pkg.chapter_count; c++)
            if (!strcmp(s_pkg.chapters[c].id, saved_ch)) { start = c; break; }
    }
    s_view = NULL;
    s_preparing = -1;
    if (prepare_chapter(start, 1) < 0) {
        if (s_lib) ra_library_set_notice(s_lib, "Chapter missing or invalid");
        return;
    }
    if (!s_ui) {
        ra_ui_callbacks_t cbs = make_reader_cbs();
        s_ui = ra_ui_create(lv_screen_active(), &cbs);
        if (!s_ui) return;
        s_reader_ready = 1;
    }
    use_prepared_chapter();
    const chapter_meta_t *m = &s_pkg.chapters[start];
    int32_t start_pos;
    if (has_saved) {
        start_pos = saved_ms;
        if (start_pos < (int32_t)m->start_ms) start_pos = (int32_t)m->start_ms;
        if (m->end_ms > m->start_ms && start_pos >= (int32_t)m->end_ms) start_pos = (int32_t)m->end_ms - 1;
    } else {
        start_pos = (int32_t)m->start_ms;
    }
    s_current_book = i;
    hb_trace_log("RAOPEN", (uint32_t)i, (uint32_t)start_pos);
    s_be.mock = hb_fs_exists(MOCK_FLAG);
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
            if (ra_refill_open(s_root, &af->stream)) {
                s_audio_active = 1;
                ra_refill_seek(start_pos);
                hb_trace_log("RAAUD", (uint32_t)start_pos, (uint32_t)af->stream.total_frames);
                audio_id_present = 1;
                playing = 0;   /* open paused; user taps Play */
            }
        }
    }
    ra_media_claim(1);   /* the open book owns the media key even if audio failed */
    if (s_ui) ra_ui_set_mock_badge(s_ui, s_be.mock);
    open_ui_for_chapter(start, start_pos, playing, 1);
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        ra_refill_get_state(&a);
        ra_ui_update(s_ui, m->audio_id, a.pos_ms, a.playing);
    }
    if (!has_saved && !s_be.mock) ra_ui_set_chrome_open(s_ui, 1);
    if (!has_saved && s_be.mock) ra_ui_set_chrome_open(s_ui, 0);
    s_last_poll_ms = hb_time_uptime_ms();
    s_last_autosave_ms = s_last_poll_ms;
    show_reader();
    (void)audio_id_present;
}

HB_APP_ENTRY(payload_entry)
{
    /* Keep the panel awake like RetailOS's own now-playing screen: without
     * this the OS idle timer dims and sleeps the screen ~20-40 s into reading
     * or listening, which also stops the frame callback that drives audio. */
    hb_wake_lock(true);
    hb_trace_init();
    hb_fs_mkdir("/Data");
    hb_fs_mkdir(PKG_ROOT);
    hb_fs_mkdir(BOOKS_DIR);
    hb_fs_mkdir(STATE_DIR);

    load_theme_setting();
    trace_fonts();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(ra_theme()->paper), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    scan_library();
    ra_library_cbs_t lcbs = make_library_cbs();
    s_lib = ra_library_create(scr, &lcbs);
    if (!s_lib) return;
    show_library_screen();
    ra_media_claim(0);   /* physical Play/Pause stays stock-owned on the Library */

    s_last_poll_ms = hb_time_uptime_ms();
    s_last_autosave_ms = s_last_poll_ms;
    lv_display_add_event_cb(lv_display_get_default(), measure_display, LV_EVENT_ALL, NULL);
    hb_lv_set_frame_cb(on_frame);
    hb_lv_set_post_cb(after_frame);
    if (hb_fs_exists(PKG_ROOT "/.autoopen") && s_book_count > 0) {
        char sel[16];
        uint32_t n = hb_fs_read(PKG_ROOT "/.autoopen", sel, sizeof sel - 1);
        sel[n < sizeof sel ? n : sizeof sel - 1] = 0;
        int idx = 0, any = 0;
        for (const char *q = sel; *q >= '0' && *q <= '9'; q++) { idx = idx * 10 + (*q - '0'); any = 1; if (idx >= MAX_BOOKS) break; }
        if (!any) idx = 0;
        if (idx >= s_book_count) idx = 0;
        hb_trace_log("RAAUTO", (uint32_t)idx, (uint32_t)s_book_count);
        open_book_index(idx);
        if (s_audio_active) cb_set_playing(NULL, 1);
    }
}
