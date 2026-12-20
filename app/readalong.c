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
#include "lvgl/lvgl.h"
#include <string.h>
#include "readalong.h"
#include "readalong_player.h"
#include "ra_ui.h"

#define PKG_ROOT       "/Data/ReadAlong"
#define MANIFEST_MAX   24576
#define TEXT_MAX       98304
#define CUES_MAX       36864
#define MAX_FILES      4
#define MAX_CHAPTERS   32
#define MOCK_FLAG      PKG_ROOT "/.mock_clock"
#define STATE_PATH     PKG_ROOT "/state.pos"

typedef struct {
    char id[RA_AUDIO_ID_CAP];
    char file[64];
    uint32_t duration_ms;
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
static char s_root[64] = PKG_ROOT;
static ra_ui_t *s_ui;
static uint32_t s_last_poll_ms;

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
                    /* Keep ASCII \uXXXX escapes; everything else becomes '?'. */
                    unsigned v = 0;
                    for (int i = 0; i < 4 && c->p < c->end; i++) {
                        unsigned char h = (unsigned char)*c->p++;
                        v <<= 4;
                        if (h >= '0' && h <= '9') v |= h - '0';
                        else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
                    }
                    ch = v < 0x80 ? (unsigned char)v : '?';
                    break;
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
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) return 1;
        if (!j_take(c, ',')) return 0;
    }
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
    char path[160];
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

static void save_position_file(const char *reason)
{
    if (!s_ui || s_chapter_index < 0) return;
    ra_position_t pos;
    if (ra_state_position(ra_ui_state(s_ui), &pos) < 0) return;
    char buf[160];
    int n = 0;
#define APPEND_STR(s) do { const char *_s=(s); while (*_s && n < (int)sizeof(buf)-2) buf[n++]=*_s++; buf[n++]='\n'; } while(0)
    APPEND_STR(s_pkg.book_id);
    APPEND_STR(s_chapter.id);
    APPEND_STR(pos.text_id);
    char num[16]; int k = 0; int32_t v = pos.media_ms < 0 ? 0 : pos.media_ms;
    if (v == 0) num[k++] = '0';
    while (v > 0) { num[k++] = (char)('0' + v % 10); v /= 10; }
    while (k > 0 && n < (int)sizeof(buf) - 2) buf[n++] = num[--k];
    buf[n++] = '\n';
#undef APPEND_STR
    hb_fs_write(STATE_PATH, buf, (uint32_t)n);
    (void)reason;
}

static int load_position_file(char *chapter_id, int cap, int32_t *media_ms)
{
    char buf[192];
    int n = (int)hb_fs_read(STATE_PATH, buf, sizeof buf - 1);
    if (n <= 0) return 0;
    buf[n] = 0;
    char *lines[4]; int nl = 0; char *p = buf;
    while (*p && nl < 4) {
        lines[nl++] = p;
        while (*p && *p != '\n') p++;
        if (*p == '\n') *p++ = 0;
    }
    if (nl < 4 || strcmp(lines[0], s_pkg.book_id)) return 0;
    int k = 0;
    for (; lines[1][k] && k < cap - 1; k++) chapter_id[k] = lines[1][k];
    chapter_id[k] = 0;
    long v = 0;
    for (const char *q = lines[3]; *q >= '0' && *q <= '9'; q++) v = v * 10 + (*q - '0');
    *media_ms = (int32_t)v;
    return 1;
}

/* ---- audio backends ------------------------------------------------------ */

typedef struct {
    int mock;
    int playing;
    int32_t pos_ms;
    int32_t duration_ms;
    uint32_t last_tick_ms;
    char audio_id[RA_AUDIO_ID_CAP];
} backend_t;

static backend_t s_be;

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
    if (dt > 5000) dt = 5000;   /* wake/relaunch gap is not played audio */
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
    ra_media_t m;
    memset(&m, 0, sizeof m);
    if (be_snapshot(&s_be, &m) == RA_PLAYER_OK)
        ra_ui_update(s_ui, m.audio_id, m.position_ms, m.playing);
}

static void cb_seek(void *ctx, int32_t target_ms)
{
    (void)ctx;
    if (be_seek(&s_be, target_ms) == RA_PLAYER_OK)
        apply_backend_snapshot();
    else
        ra_ui_set_notice(s_ui, "Seek unavailable: no verified stock-player API");
}

static void cb_set_playing(void *ctx, int playing)
{
    (void)ctx;
    if (s_be.mock) {
        be_set_playing(&s_be, playing);
        apply_backend_snapshot();
    } else {
        ra_ui_set_notice(s_ui, "Audio transport stays with the stock player");
    }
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

static void cb_switch_chapter(void *ctx, int index)
{
    (void)ctx;
    if (index < 0 || index >= s_pkg.chapter_count || index == s_chapter_index) return;
    save_position_file("chapter_change");
    if (!load_chapter(index)) {
        ra_ui_set_notice(s_ui, "Could not load chapter");
        return;
    }
    int used = 0;
    if (ra_ui_paginate(&s_chapter, s_lines, s_para, &used) < 0) {
        ra_ui_set_notice(s_ui, "Chapter is too long for the reader");
        return;
    }
    const chapter_meta_t *m = &s_pkg.chapters[index];
    if (s_be.mock) {
        s_be.duration_ms = (int32_t)m->audio_duration_ms;
        s_be.pos_ms = (int32_t)m->start_ms;
        s_be.playing = 1;
        s_be.last_tick_ms = hb_time_uptime_ms();
        int k = 0; for (; m->audio_id[k] && k < (int)sizeof(s_be.audio_id)-1; k++) s_be.audio_id[k] = m->audio_id[k];
        s_be.audio_id[k] = 0;
    }
    ra_ui_open_opts_t o;
    memset(&o, 0, sizeof o);
    o.book_title = s_pkg.title;
    o.chapter_id = m->id;
    o.audio_id = s_be.mock ? m->audio_id : 0;
    o.media_ms = s_be.mock ? s_be.pos_ms : 0;
    o.playing = s_be.mock ? s_be.playing : 0;
    o.start_following = s_be.mock ? 1 : 0;
    ra_ui_open_chapter(s_ui, &s_chapter, s_lines, s_para, &o);
    apply_backend_snapshot();
}

static void cb_status(void *ctx, const char *text)
{
    (void)ctx;
    hb_trace_log("RALOG", (uint32_t)(uintptr_t)text, 0);
}

static const char *s_last_notice = "";

static void on_frame(void)
{
    uint32_t now = hb_time_uptime_ms();
    if (now - s_last_poll_ms < 100) return;
    s_last_poll_ms = now;
    be_tick(&s_be, now);
    if (!s_be.mock) return;
    ra_media_t m;
    memset(&m, 0, sizeof m);
    if (be_snapshot(&s_be, &m) == RA_PLAYER_OK)
        ra_ui_update(s_ui, m.audio_id, m.position_ms, m.playing);
}

HB_APP_ENTRY(payload_entry)
{
    hb_trace_init();
    hb_fs_mkdir("/Data");
    hb_fs_mkdir(PKG_ROOT);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xf5f0e0), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    if (!load_manifest()) {
        lv_obj_t *l = lv_label_create(scr);
        lv_label_set_text(l, "ReadAlong\n\nNo package at\n/Data/ReadAlong\n\nCopy a ReadAlong v1 book folder there:\nmanifest.json\nchapters/*.txt\nchapters/*.cues");
        lv_obj_set_width(l, 212);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0x2a2622), 0);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_center(l);
        return;
    }

    /* Choose starting chapter: saved chapter if present, else first chapter. */
    char saved_ch[RA_CHAPTER_ID_CAP]; strcpy(saved_ch, "");
    int32_t saved_ms = 0;
    int has_saved = load_position_file(saved_ch, sizeof saved_ch, &saved_ms);
    int start = 0;
    if (has_saved) {
        for (int i = 0; i < s_pkg.chapter_count; i++)
            if (!strcmp(s_pkg.chapters[i].id, saved_ch)) { start = i; break; }
    }
    if (!load_chapter(start)) {
        lv_obj_t *l = lv_label_create(scr);
        lv_label_set_text(l, "ReadAlong\n\nPackage manifest loaded, but the first chapter is missing or invalid.");
        lv_obj_set_width(l, 212);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0x2a2622), 0);
        lv_obj_center(l);
        return;
    }

    s_be.mock = hb_fs_exists(MOCK_FLAG);
    memset(&s_be, 0, sizeof s_be);
    s_be.mock = hb_fs_exists(MOCK_FLAG);
    const chapter_meta_t *m = &s_pkg.chapters[start];
    if (s_be.mock) {
        s_be.playing = 1;
        s_be.pos_ms = (has_saved && !strcmp(saved_ch, m->id)) ? saved_ms : (int32_t)m->start_ms;
        if (s_be.pos_ms < (int32_t)m->start_ms) s_be.pos_ms = (int32_t)m->start_ms;
        s_be.duration_ms = (int32_t)m->audio_duration_ms;
        int k = 0; for (; m->audio_id[k] && k < (int)sizeof(s_be.audio_id)-1; k++) s_be.audio_id[k] = m->audio_id[k];
        s_be.audio_id[k] = 0;
        s_be.last_tick_ms = hb_time_uptime_ms();
    }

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

    s_ui = ra_ui_create(scr, &cbs);
    if (!s_ui) return;

    int used = 0;
    if (ra_ui_paginate(&s_chapter, s_lines, s_para, &used) < 0) {
        ra_ui_set_notice(s_ui, "Chapter is too long for the reader");
        return;
    }
    ra_ui_open_opts_t o;
    memset(&o, 0, sizeof o);
    o.book_title = s_pkg.title;
    o.chapter_id = m->id;
    o.audio_id = s_be.mock ? m->audio_id : 0;
    o.media_ms = s_be.mock ? s_be.pos_ms : 0;
    o.playing = s_be.mock ? 1 : 0;
    o.start_following = s_be.mock ? 1 : 0;
    ra_ui_open_chapter(s_ui, &s_chapter, s_lines, s_para, &o);
    apply_backend_snapshot();
    if (s_be.mock)
        ra_ui_set_notice(s_ui, "Demo clock: no device audio sync");
    else
        ra_ui_set_notice(s_ui, "No follow: stock API has no track ID / media clock / seek");

    s_last_poll_ms = hb_time_uptime_ms();
    hb_lv_set_frame_cb(on_frame);
    (void)s_last_notice;
}
