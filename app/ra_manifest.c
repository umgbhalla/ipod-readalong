/* Device package metadata. No SDK, UI, or file access. */
#include "ra_manifest.h"
#include <string.h>

typedef struct {
    const char *p;
    const char *end;
    package_t *pkg;
    size_t used;
} jcur_t;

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
    c->pkg->cover_present = 1;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        int32_t v = 0;
        if (!strcmp(key, "hero")) { if (!j_string(c, c->pkg->cover_hero, sizeof c->pkg->cover_hero)) return 0; }
        else if (!strcmp(key, "thumb")) { if (!j_string(c, c->pkg->cover_thumb, sizeof c->pkg->cover_thumb)) return 0; }
        else if (!strcmp(key, "format")) { if (!j_string(c, format, sizeof format)) return 0; }
        else if (!strcmp(key, "width")) { if (!j_int(c, &v)) return 0; c->pkg->cover_w = v; }
        else if (!strcmp(key, "height")) { if (!j_int(c, &v)) return 0; c->pkg->cover_h = v; }
        else if (!strcmp(key, "thumb_width")) { if (!j_int(c, &v)) return 0; c->pkg->cover_tw = v; }
        else if (!strcmp(key, "thumb_height")) { if (!j_int(c, &v)) return 0; c->pkg->cover_th = v; }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) break;
        if (!j_take(c, ',')) return 0;
    }
    if (strcmp(format, "rgb565le") || !c->pkg->cover_hero[0] || !c->pkg->cover_thumb[0] ||
        c->pkg->cover_w != 120 || c->pkg->cover_h != 168 ||
        c->pkg->cover_tw != 52 || c->pkg->cover_th != 72)
        c->pkg->cover_present = 0;
    return 1;
}

static int parse_book(jcur_t *c)
{
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 1;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        if (!strcmp(key, "id")) { if (!j_string(c, c->pkg->book_id, sizeof c->pkg->book_id)) return 0; }
        else if (!strcmp(key, "title")) { if (!j_string(c, c->pkg->title, sizeof c->pkg->title)) return 0; }
        else if (!strcmp(key, "author")) { if (!j_string(c, c->pkg->author, sizeof c->pkg->author)) return 0; }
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
        else if (!strcmp(key, "sha256")) {
            /* j_string truncates. A longer value with a valid prefix must
             * never become the identity of an unrelated recording. */
            char hash[66];
            j_ws(c);
            const char *begin = c->p;
            if (!j_string(c, hash, sizeof hash)) return 0;
            int i = 0;
            while ((hash[i] >= '0' && hash[i] <= '9') ||
                   (hash[i] >= 'a' && hash[i] <= 'f')) ++i;
            if (i == 64 && c->p - begin == 66) memcpy(f.sha256, hash, 65);
            else f.sha256[0] = 0;
        }
        else if (!strcmp(key, "stream")) { if (!parse_stream(c, &f.stream)) return 0; }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) break;
        if (!j_take(c, ',')) return 0;
    }
    if (c->pkg->file_count < RA_MANIFEST_FILES && f.id[0])
        c->pkg->files[c->pkg->file_count++] = f;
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

static int chapter_field(jcur_t *c, const char **out, size_t cap)
{
    if (cap > sizeof c->pkg->strings - c->used) return 0;
    char *dst = c->pkg->strings + c->used;
    if (!j_string(c, dst, (int)cap)) return 0;
    *out = dst;
    c->used += strlen(dst) + 1;
    return 1;
}

static int parse_chapter(jcur_t *c)
{
    if (c->pkg->chapter_count >= RA_MAX_CHAPTERS) {
        c->pkg->too_many_chapters = 1;
        return 0;
    }
    chapter_meta_t m = {
        .id = "", .title = "", .text = "", .cues = "", .audio_id = "", .figs = "", .words = ""
    };
    if (!j_take(c, '{')) return 0;
    if (j_take(c, '}')) return 0;
    for (;;) {
        char key[24];
        if (!j_string(c, key, sizeof key) || !j_take(c, ':')) return 0;
        int32_t v = 0;
        if (!strcmp(key, "id")) { if (!chapter_field(c, &m.id, RA_CHAPTER_ID_CAP)) return 0; }
        else if (!strcmp(key, "title")) { if (!chapter_field(c, &m.title, RA_TITLE_CAP)) return 0; }
        else if (!strcmp(key, "text")) { if (!chapter_field(c, &m.text, RA_CHAPTER_PATH_CAP)) return 0; }
        else if (!strcmp(key, "cues")) { if (!chapter_field(c, &m.cues, RA_CHAPTER_PATH_CAP)) return 0; }
        else if (!strcmp(key, "figures")) { if (!chapter_field(c, &m.figs, RA_CHAPTER_PATH_CAP)) return 0; }
        else if (!strcmp(key, "words")) { if (!chapter_field(c, &m.words, RA_CHAPTER_PATH_CAP)) return 0; }
        else if (!strcmp(key, "audio_id")) { if (!chapter_field(c, &m.audio_id, RA_AUDIO_ID_CAP)) return 0; }
        else if (!strcmp(key, "start_ms")) { if (!j_int(c, &v) || v < 0) return 0; m.start_ms = (uint32_t)v; }
        else if (!strcmp(key, "end_ms")) { if (!j_int(c, &v) || v < 0) return 0; m.end_ms = (uint32_t)v; }
        else if (!strcmp(key, "rich_count")) { if (!j_int(c, &v) || v < 0) return 0; m.rich_count = (uint16_t)(v > 0xffff ? 0xffff : v); }
        else if (!strcmp(key, "note_count")) { if (!j_int(c, &v) || v < 0) return 0; m.note_count = (uint16_t)(v > 0xffff ? 0xffff : v); }
        else if (!strcmp(key, "inline_image_count")) { if (!j_int(c, &v) || v < 0) return 0; m.inline_count = (uint16_t)(v > 0xffff ? 0xffff : v); }
        else if (!j_skip(c)) return 0;
        if (j_take(c, '}')) break;
        if (!j_take(c, ',')) return 0;
    }
    if (!m.id[0] || !m.text[0]) return 0;
    if (!m.title[0]) m.title = m.id;
    c->pkg->chapters[c->pkg->chapter_count++] = m;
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

int ra_manifest_parse(package_t *pkg, const char *buf, int len)
{
    if (!pkg || !buf || len <= 0 || (unsigned)len > RA_MANIFEST_BYTES) return 0;
    memset(pkg, 0, sizeof *pkg);
    jcur_t c = { buf, buf + len, pkg, 0 };
    if (!j_take(&c, '{')) return 0;
    if (j_take(&c, '}')) return 0;
    for (;;) {
        char key[32];
        if (!j_string(&c, key, sizeof key) || !j_take(&c, ':')) return 0;
        int ok;
        if (!strcmp(key, "book")) ok = parse_book(&c);
        else if (!strcmp(key, "audio")) ok = parse_audio(&c);
        else if (!strcmp(key, "narration")) {
            char mode[24];
            ok = j_string(&c, mode, sizeof mode);
            if (ok && !strcmp(mode, "vocalizer")) pkg->vocalizer = 1;
        }
        else if (!strcmp(key, "chapters")) ok = parse_chapters(&c);
        else ok = j_skip(&c);
        if (!ok) return 0;
        if (j_take(&c, '}')) break;
        if (!j_take(&c, ',')) return 0;
    }
    for (int i = 0; i < pkg->chapter_count; i++) {
        const chapter_meta_t *ch = &pkg->chapters[i];
        if (pkg->vocalizer) {
            if (pkg->file_count || *ch->cues || *ch->audio_id || ch->start_ms ||
                ch->end_ms || *ch->figs || ch->inline_count) return 0;
        } else if (!*ch->cues) return 0;
        for (int f = 0; f < pkg->file_count; f++) {
            if (!strcmp(pkg->files[f].id, pkg->chapters[i].audio_id)) {
                pkg->chapters[i].audio_duration_ms = pkg->files[f].duration_ms;
                break;
            }
        }
    }
    return j_peek(&c) == -1 && pkg->chapter_count > 0 && pkg->book_id[0];
}
