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
#include "ra_keys.h"
#include "lvgl/lvgl.h"
#include <string.h>
#include "readalong.h"
#include "readalong_player.h"
#include "ra_ui.h"
#include "ra_library.h"
#include "ra_theme.h"
#include "ra_fonts.h"
#include "ra_audio.h"

#define PKG_ROOT       "/Data/ReadAlong"
#define BOOKS_DIR      PKG_ROOT "/books"
#define STATE_DIR      PKG_ROOT "/state"
#define MANIFEST_MAX   24576
#define TEXT_MAX       98304
#define CUES_MAX       36864
#define MAX_FILES      4
#define MAX_CHAPTERS   32
#define MAX_BOOKS      12
#define MOCK_FLAG      PKG_ROOT "/.mock_clock"
#define SETTINGS_FILE  STATE_DIR "/settings.cfg"   /* global: theme=light|dark */

typedef struct {
    char id[RA_AUDIO_ID_CAP];
    char file[64];
    uint32_t duration_ms;
    ra_stream_info_t stream;
} audio_file_t;

typedef struct {
    char id[RA_CHAPTER_ID_CAP];
    char title[RA_TITLE_CAP];
    char text[72];
    char cues[72];
    char audio_id[RA_AUDIO_ID_CAP];
    uint32_t start_ms;
    uint32_t end_ms;
    uint32_t audio_duration_ms;
} chapter_meta_t;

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
static char s_text[TEXT_MAX];
static char s_cues[CUES_MAX];
static const char *s_lines[RA_MAX_SENTENCES];
static uint8_t s_para[RA_MAX_SENTENCES];
static ra_chapter_t s_chapter;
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
static int s_audio_active;      /* real PCM engine owns the book audio */
static int s_pending_resume;    /* start audio after opening a new book? */
static uint32_t s_audio_serial;
static uint8_t s_hero_px[120 * 168 * 2];
static lv_image_dsc_t s_hero_dsc;
static int s_hero_loaded_idx = -1;

static int parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) return 0;
    uint32_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t d = (uint32_t)(*s - '0');
        if (v > (0xffffffffu - d) / 10u) return 0;
        v = v * 10u + d;
    }
    *out = v;
    return 1;
}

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
    int n = (int)hb_fs_read(path, buf, (uint32_t)(cap - 1));
    buf[n < 0 ? 0 : n] = 0;
    return n > 0 ? n : -1;
}

static int load_manifest(void)
{
    int n = read_pkg_file("manifest.json", s_manifest, sizeof s_manifest);
    if (n < 0 || !manifest_parse(s_manifest, n)) return 0;
    return 1;
}

/* Parse a cue line "text_id\tstart\tend\tkind". */
static int parse_cue_line(char *line)
{
    char *cols[4];
    int nc = 0;
    char *p = line;
    cols[nc++] = p;
    while (*p && nc < 4) {
        if (*p == '\t') { *p = 0; cols[nc++] = p + 1; }
        p++;
    }
    if (nc != 4) return 0;
    uint32_t a = 0, b = 0;
    if (!parse_u32(cols[1], &a) || !parse_u32(cols[2], &b) || b <= a || b > 0x7fffffffu) return 0;
    ra_cue_kind_t kind;
    if (!strcmp(cols[3], "text")) kind = RA_CUE_TEXT;
    else if (!strcmp(cols[3], "unmatched")) kind = RA_CUE_UNMATCHED;
    else if (!strcmp(cols[3], "gap")) kind = RA_CUE_GAP;
    else return 0;
    const char *id = kind == RA_CUE_TEXT ? cols[0] : 0;
    return ra_chapter_add_cue(&s_chapter, id, a, b, kind) >= 0;
}

static int load_chapter(int index)
{
    if (index < 0 || index >= s_pkg.chapter_count) return 0;
    const chapter_meta_t *m = &s_pkg.chapters[index];
    int tn = read_pkg_file(m->text, s_text, sizeof s_text);
    int cn = read_pkg_file(m->cues, s_cues, sizeof s_cues);
    if (tn < 0 || cn < 0) return 0;
    if (ra_chapter_init(&s_chapter, m->id, m->title, m->audio_id,
                        m->audio_duration_ms ? m->audio_duration_ms : m->end_ms,
                        m->start_ms, m->end_ms) < 0) return 0;

    int n_sent = 0;
    int para_next = 1;
    char *p = s_text;
    while (*p && n_sent < RA_MAX_SENTENCES) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p == '\n') { *p = 0; p++; }
        int len = (int)strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t')) line[--len] = 0;
        if (len == 0) { if (n_sent > 0) para_next = 1; continue; }
        if (ra_chapter_add_sentence(&s_chapter, line) < 0) return 0;
        s_lines[n_sent] = line;
        s_para[n_sent] = (uint8_t)para_next;
        para_next = 0;
        n_sent++;
    }

    p = s_cues;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p == '\n') { *p = 0; p++; }
        int len = (int)strlen(line);
        while (len > 0 && line[len - 1] == '\r') line[--len] = 0;
        if (len == 0 || line[0] == '#') continue;
        if (!parse_cue_line(line)) return 0;
    }
    if (ra_chapter_finish(&s_chapter) < 0) return 0;
    s_chapter_index = index;
    return 1;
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
    int32_t dur = be->duration_ms > 0 ? be->duration_ms : (int32_t)s_chapter.audio_duration_ms;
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
    APPEND_LINE(s_chapter.id);
    APPEND_LINE(pos.has_text ? pos.text_id : "");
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

static int chapter_for_media(int32_t media_ms)
{
    if (s_pkg.chapter_count <= 0) return -1;
    for (int i = 0; i < s_pkg.chapter_count; i++) {
        if (media_ms >= (int32_t)s_pkg.chapters[i].start_ms &&
            media_ms < (int32_t)s_pkg.chapters[i].end_ms)
            return i;
    }
    if (media_ms < (int32_t)s_pkg.chapters[0].start_ms) return 0;
    return s_pkg.chapter_count - 1;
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
        ra_audio_get_state(&a);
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
    hb_trace_log("RASEEK", (uint32_t)target_ms, s_audio_active ? 1u : 0u);
    if (s_be.mock) {
        if (be_seek(&s_be, target_ms) == RA_PLAYER_OK) apply_backend_snapshot();
        return;
    }
    if (s_audio_active) {
        if (!ra_audio_seek(target_ms)) {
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
    hb_trace_log("RAPLAY", playing ? 1u : 0u, s_audio_active ? 1u : 0u);
    if (s_be.mock) {
        be_set_playing(&s_be, playing);
        apply_backend_snapshot();
        return;
    }
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        ra_audio_get_state(&a);
        if (playing) {
            int32_t target = a.pos_ms;
            if (a.ended || (a.duration_ms > 0 && target >= a.duration_ms - 50)) {
                target = (s_chapter_index >= 0 && s_chapter_index < s_pkg.chapter_count)
                         ? (int32_t)s_pkg.chapters[s_chapter_index].start_ms : 0;
            }
            if (!ra_audio_start_at(target)) {
                ra_ui_set_notice(s_ui, "Audio unavailable");
                return;
            }
            apply_backend_snapshot();
        } else {
            ra_audio_pause();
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
    if (index < 0 || index >= s_pkg.chapter_count || index == s_chapter_index) return;
    save_position_file("chapter_change");
    if (s_be.mock) {
        const chapter_meta_t *m = &s_pkg.chapters[index];
        if (!load_chapter(index)) { ra_ui_set_notice(s_ui, "Could not load chapter"); return; }
        int used = 0;
        if (ra_ui_paginate(&s_chapter, s_lines, s_para, &used) < 0) {
            ra_ui_set_notice(s_ui, "Chapter is too long for the reader");
            return;
        }
        s_be.duration_ms = (int32_t)m->audio_duration_ms;
        s_be.pos_ms = (int32_t)m->start_ms;
        s_be.playing = 1;
        s_be.last_tick_ms = hb_time_uptime_ms();
        int k = 0;
        for (; m->audio_id[k] && k < (int)sizeof(s_be.audio_id)-1; k++) s_be.audio_id[k] = m->audio_id[k];
        s_be.audio_id[k] = 0;
        open_ui_for_chapter(index, s_be.pos_ms, 1, 1);
        return;
    }
    if (!load_chapter(index)) { ra_ui_set_notice(s_ui, "Could not load chapter"); return; }
    int used = 0;
    if (ra_ui_paginate(&s_chapter, s_lines, s_para, &used) < 0) {
        ra_ui_set_notice(s_ui, "Chapter is too long for the reader");
        return;
    }
    int32_t start_ms = (int32_t)s_pkg.chapters[index].start_ms;
    if (s_audio_active) {
        ra_audio_state_t before;
        memset(&before, 0, sizeof before);
        ra_audio_get_state(&before);
        int was_playing = before.playing;
        ra_audio_seek(start_ms);
        if (was_playing) ra_audio_start_at(start_ms);
        open_ui_for_chapter(index, start_ms, was_playing, 1);
    } else {
        open_ui_for_chapter(index, start_ms, 0, 1);
    }
}

static void cb_status(void *ctx, const char *text)
{
    (void)ctx;
    hb_trace_log("RALOG", (uint32_t)(uintptr_t)text, 0);
}

static void cb_exit_to_library(void *ctx);

static void ra_media_claim(int on)
{
    int present = ra_keys_claim(hb_shared, &s_ra_media_seq, on);
    hb_trace_log("RAKEY", present ? (on ? 1u : 0u) : 2u, s_ra_media_seq);
}

/* LVGL can run a refresh without drawing a pixel. Measure only refreshes
 * that flushed an area, including layout and the surface flush itself.
 * These counters do not measure panel scanout or the stock compositor. */
static struct {
    uint32_t refresh_start, frame_start, window_start;
    uint32_t full, part, max_full, max_part, frames, sum_us, max_us;
    int flushed, full_area;
} draw;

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

static void on_frame(void)
{
    draw.frame_start = hb_time_uptime_us();
    uint32_t now = hb_time_uptime_ms();

    if (s_audio_active && ra_keys_take(hb_shared, &s_ra_media_seq)) {
        ra_audio_state_t ma;
        ra_audio_get_state(&ma);
        hb_trace_log("RAPHKAPP", s_ra_media_seq, ma.playing ? 0u : 1u);
        cb_set_playing(NULL, !ma.playing);
    }

    if (s_be.mock) {
        if (now - s_last_poll_ms < 100) return;
        s_last_poll_ms = now;
        be_tick(&s_be, now);
        apply_backend_snapshot();
        return;
    }
    if (!s_audio_active) return;
    ra_audio_tick();
    if (now - s_last_poll_ms < 100) return;
    s_last_poll_ms = now;
    ra_audio_state_t a;
    memset(&a, 0, sizeof a);
    ra_audio_get_state(&a);

    uint32_t snapshot_ms = hb_time_uptime_ms();

    /* Follow across chapter boundaries while playing or paused. */
    if (s_current_book >= 0 && s_chapter_index >= 0 && a.audio_ok) {
        int ci = chapter_for_media(a.pos_ms);
        if (ci >= 0 && ci != s_chapter_index) {
            save_position_file("chapter_change");
            if (load_chapter(ci)) {
                int used = 0;
                if (ra_ui_paginate(&s_chapter, s_lines, s_para, &used) >= 0) {
                    open_ui_for_chapter(ci, a.pos_ms, a.playing, 1);
                }
            }
        }
    }
    apply_backend_snapshot();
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
static const char *lib_book_meta(void *ctx, int i) { (void)ctx; (void)i; return NULL; }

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
    hb_trace_log("RATHEME", (uint32_t)theme, n);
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
    char buf[32];
    int n = ra_theme_format(theme, buf, (int)sizeof buf);
    if (n > 0) hb_fs_write(SETTINGS_FILE, buf, (uint32_t)n);
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(ra_theme()->paper), 0);
    int writes = s_ui ? ra_ui_apply_theme(s_ui) : 0;
    hb_trace_log("RATHEME", (uint32_t)theme | 0x100u, (uint32_t)writes);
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
    ra_ui_open_chapter(s_ui, &s_chapter, s_lines, s_para, &o);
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
    hb_trace_log("RALIBX", (uint32_t)s_current_book, 0);
    if (s_current_book >= 0) save_position_file("library");
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        ra_audio_get_state(&a);
        if (a.playing) ra_audio_pause();
        ra_audio_close();
        s_audio_active = 0;
    }
    ra_media_claim(0);
    if (s_be.mock) s_be.mock = 0;
    s_current_book = -1;
    s_chapter_index = -1;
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
    /* stop any previous book audio */
    if (s_audio_active) { ra_audio_pause(); ra_audio_close(); s_audio_active = 0; }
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
    if (!load_chapter(start)) {
        if (s_lib) ra_library_set_notice(s_lib, "Chapter missing or invalid");
        return;
    }
    if (!s_ui) {
        ra_ui_callbacks_t cbs = make_reader_cbs();
        s_ui = ra_ui_create(lv_screen_active(), &cbs);
        if (!s_ui) return;
        s_reader_ready = 1;
    }
    int used = 0;
    if (ra_ui_paginate(&s_chapter, s_lines, s_para, &used) < 0) {
        ra_ui_set_notice(s_ui, "Chapter is too long for the reader");
        return;
    }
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
    s_chapter_index = start;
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
            if (ra_audio_open(s_root, &af->stream)) {
                s_audio_active = 1;
                ra_media_claim(1);   /* physical Play/Pause belongs to this book while the reader is open */
                ra_audio_seek(start_pos);
                hb_trace_log("RAAUD", (uint32_t)start_pos, (uint32_t)af->stream.total_frames);
                audio_id_present = 1;
                playing = 0;   /* open paused; user taps Play */
            }
        }
    }
    if (s_ui) ra_ui_set_mock_badge(s_ui, s_be.mock);
    open_ui_for_chapter(start, start_pos, playing, 1);
    if (s_audio_active) {
        ra_audio_state_t a;
        memset(&a, 0, sizeof a);
        ra_audio_get_state(&a);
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
