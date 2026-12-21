/*
 * ra_package.c — ReadAlong v1 package loader + position state file (mock).
 */
#define _POSIX_C_SOURCE 200809L

#include "ra_package.h"
#include "ra_fonts.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_err(char *err, size_t cap, const char *fmt, ...)
{
    if(err == NULL || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static void copy_cap(char *dst, size_t cap, const char *src)
{
    if(cap == 0) return;
    if(src == NULL) src = "";
    size_t n = strlen(src);
    if(n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Core hashing always sees the original UTF-8 sentence; this helper produces a
 * display copy / title. Codepoints the book fonts (ui/fonts, tools/font_prep.py)
 * draw are kept; other typographic punctuation is folded to its ASCII
 * equivalent and anything else becomes '?'. */
static void display_sanitize(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    if(cap == 0) return;
    while(*p && n + 1 < cap) {
        unsigned char c = *p;
        if(c < 0x80) {
            out[n++] = (char)c;
            p++;
            continue;
        }
        unsigned cp = 0;
        int len = 0;
        if((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; len = 2; }
        else if((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; len = 3; }
        else if((c & 0xF8) == 0xF0) { cp = c & 0x07u; len = 4; }
        else { p++; continue; }                 /* stray continuation byte */
        int ok = 1;
        for(int i = 1; i < len; i++) {
            if((p[i] & 0xC0) != 0x80) { ok = 0; break; }
            cp = (cp << 6) | (unsigned)(p[i] & 0x3Fu);
        }
        if(!ok) { p++; continue; }
        if(ra_font_covers(cp)) {                /* the book fonts draw it */
            if(n + (size_t)len + 1 > cap) break;
            memcpy(out + n, p, (size_t)len);
            n += (size_t)len;
            p += len;
            continue;
        }
        p += len;
        const char *rep = "?";
        switch(cp) {
            case 0x2018: case 0x2019: case 0x201A: case 0x2032: rep = "'"; break;
            case 0x201C: case 0x201D: case 0x201E: case 0x2033: rep = "\""; break;
            case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014:
            case 0x2015: case 0x2212: rep = "-"; break;
            case 0x2026: rep = "..."; break;
            case 0x00A0: case 0x2000: case 0x2001: case 0x2002: case 0x2003:
            case 0x2004: case 0x2005: case 0x2006: case 0x2007: case 0x2008:
            case 0x2009: case 0x200A: case 0x202F: case 0x205F: case 0x3000: rep = " "; break;
            case 0x2022: rep = "\xE2\x80\xA2"; break;  /* present in montserrat */
            case 0x00B0: rep = "\xC2\xB0"; break;        /* present in montserrat */
            default: rep = "?"; break;
        }
        size_t rl = strlen(rep);
        if(n + rl + 1 > cap) break;
        memcpy(out + n, rep, rl);
        n += rl;
    }
    out[n] = '\0';
}

/* ======================================================================== *
 *  Minimal JSON DOM parser (objects, arrays, strings, numbers, bool, null) *
 * ======================================================================== */

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype_t;
typedef struct jval jval_t;
struct jval {
    jtype_t type;
    double num;
    int boolean;
    char *str;
    jval_t **items;
    char **keys;
    int count;
    int cap;
};

static void jfree(jval_t *v)
{
    if(v == NULL) return;
    if(v->type == J_STR) free(v->str);
    for(int i = 0; i < v->count; i++) {
        if(v->type == J_ARR) jfree(v->items[i]);
        else if(v->type == J_OBJ) {
            free(v->keys[i]);
            jfree(v->items[i]);
        }
    }
    free(v->items);
    free(v->keys);
    free(v);
}

static jval_t *jnew(jtype_t t)
{
    jval_t *v = (jval_t *)calloc(1, sizeof(*v));
    if(v) v->type = t;
    return v;
}

static void jskip_ws(const char **p)
{
    while(**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') (*p)++;
}

static int jfail(char *err, size_t cap, const char *msg, const char *at)
{
    set_err(err, cap, "manifest.json: %s near '%.24s'", msg, at ? at : "");
    return -1;
}

static int jparse_value(const char **p, jval_t **out, char *err, size_t cap, int depth);

static int jhex4(const char *s, unsigned *out)
{
    unsigned v = 0;
    for(int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if(c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if(c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if(c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static void jbuf_put(char **buf, size_t *len, size_t *capv, char c)
{
    if(*len + 2 > *capv) {
        size_t nc = (*capv == 0) ? 32 : *capv * 2;
        char *nb = (char *)realloc(*buf, nc);
        if(nb == NULL) return;
        *buf = nb;
        *capv = nc;
    }
    (*buf)[(*len)++] = c;
    (*buf)[*len] = '\0';
}

static void jbuf_utf8(char **buf, size_t *len, size_t *capv, unsigned cp)
{
    if(cp < 0x80) jbuf_put(buf, len, capv, (char)cp);
    else if(cp < 0x800) {
        jbuf_put(buf, len, capv, (char)(0xC0 | (cp >> 6)));
        jbuf_put(buf, len, capv, (char)(0x80 | (cp & 0x3F)));
    }
    else {
        jbuf_put(buf, len, capv, (char)(0xE0 | (cp >> 12)));
        jbuf_put(buf, len, capv, (char)(0x80 | ((cp >> 6) & 0x3F)));
        jbuf_put(buf, len, capv, (char)(0x80 | (cp & 0x3F)));
    }
}

static int jparse_string(const char **p, char **out, char *err, size_t cap)
{
    if(**p != '"') return jfail(err, cap, "expected string", *p);
    (*p)++;
    char *buf = (char *)malloc(32);
    if(buf == NULL) return jfail(err, cap, "out of memory", *p);
    size_t len = 0, bcap = 32;
    buf[0] = '\0';

    while(**p && **p != '"') {
        unsigned char c = (unsigned char)**p;
        if(c == '\\') {
            (*p)++;
            char e = **p;
            if(e == '\0') { free(buf); return jfail(err, cap, "unterminated escape", *p); }
            (*p)++;
            switch(e) {
                case '"': jbuf_put(&buf, &len, &bcap, '"'); break;
                case '\\': jbuf_put(&buf, &len, &bcap, '\\'); break;
                case '/': jbuf_put(&buf, &len, &bcap, '/'); break;
                case 'b': jbuf_put(&buf, &len, &bcap, '\b'); break;
                case 'f': jbuf_put(&buf, &len, &bcap, '\f'); break;
                case 'n': jbuf_put(&buf, &len, &bcap, '\n'); break;
                case 'r': jbuf_put(&buf, &len, &bcap, '\r'); break;
                case 't': jbuf_put(&buf, &len, &bcap, '\t'); break;
                case 'u': {
                    unsigned cp = 0;
                    if(jhex4(*p, &cp) != 0) { free(buf); return jfail(err, cap, "bad \\u escape", *p); }
                    *p += 4;
                    if(cp >= 0xD800 && cp <= 0xDBFF && (*p)[0] == '\\' && (*p)[1] == 'u') {
                        unsigned lo = 0;
                        if(jhex4(*p + 2, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            *p += 6;
                        }
                    }
                    if(cp >= 0x80) jbuf_utf8(&buf, &len, &bcap, cp);
                    else jbuf_put(&buf, &len, &bcap, (char)cp);
                    break;
                }
                default:
                    free(buf);
                    return jfail(err, cap, "bad string escape", *p);
            }
        }
        else {
            if(c < 0x20) { free(buf); return jfail(err, cap, "control char in string", *p); }
            jbuf_put(&buf, &len, &bcap, (char)c);
            (*p)++;
        }
    }
    if(**p != '"') { free(buf); return jfail(err, cap, "unterminated string", *p); }
    (*p)++;
    *out = buf;
    return 0;
}

static int jparse_value(const char **p, jval_t **out, char *err, size_t cap, int depth)
{
    *out = NULL;
    if(depth > 48) return jfail(err, cap, "nesting too deep", *p);
    jskip_ws(p);
    char c = **p;

    if(c == '{') {
        (*p)++;
        jval_t *v = jnew(J_OBJ);
        if(v == NULL) return jfail(err, cap, "out of memory", *p);
        jskip_ws(p);
        if(**p == '}') { (*p)++; *out = v; return 0; }
        for(;;) {
            jskip_ws(p);
            char *key = NULL;
            if(jparse_string(p, &key, err, cap) != 0) { jfree(v); return -1; }
            jskip_ws(p);
            if(**p != ':') { free(key); jfree(v); return jfail(err, cap, "expected ':'", *p); }
            (*p)++;
            jval_t *val = NULL;
            if(jparse_value(p, &val, err, cap, depth + 1) != 0) { free(key); jfree(v); return -1; }
            if(v->count == v->cap) {
                int nc = v->cap ? v->cap * 2 : 8;
                jval_t **ni = (jval_t **)realloc(v->items, (size_t)nc * sizeof(*ni));
                char **nk = (char **)realloc(v->keys, (size_t)nc * sizeof(*nk));
                if(ni == NULL || nk == NULL) {
                    free(ni ? ni : v->items);
                    free(nk ? nk : v->keys);
                    free(key); jfree(val); jfree(v);
                    return jfail(err, cap, "out of memory", *p);
                }
                v->items = ni; v->keys = nk; v->cap = nc;
            }
            v->keys[v->count] = key;
            v->items[v->count] = val;
            v->count++;
            jskip_ws(p);
            if(**p == ',') { (*p)++; continue; }
            if(**p == '}') { (*p)++; *out = v; return 0; }
            jfree(v);
            return jfail(err, cap, "expected ',' or '}'", *p);
        }
    }
    if(c == '[') {
        (*p)++;
        jval_t *v = jnew(J_ARR);
        if(v == NULL) return jfail(err, cap, "out of memory", *p);
        jskip_ws(p);
        if(**p == ']') { (*p)++; *out = v; return 0; }
        for(;;) {
            jval_t *val = NULL;
            if(jparse_value(p, &val, err, cap, depth + 1) != 0) { jfree(v); return -1; }
            if(v->count == v->cap) {
                int nc = v->cap ? v->cap * 2 : 8;
                jval_t **ni = (jval_t **)realloc(v->items, (size_t)nc * sizeof(*ni));
                if(ni == NULL) { jfree(val); jfree(v); return jfail(err, cap, "out of memory", *p); }
                v->items = ni; v->cap = nc;
            }
            v->items[v->count++] = val;
            jskip_ws(p);
            if(**p == ',') { (*p)++; continue; }
            if(**p == ']') { (*p)++; *out = v; return 0; }
            jfree(v);
            return jfail(err, cap, "expected ',' or ']'", *p);
        }
    }
    if(c == '"') {
        char *s = NULL;
        if(jparse_string(p, &s, err, cap) != 0) return -1;
        jval_t *v = jnew(J_STR);
        if(v == NULL) { free(s); return jfail(err, cap, "out of memory", *p); }
        v->str = s;
        *out = v;
        return 0;
    }
    if(strncmp(*p, "true", 4) == 0 || strncmp(*p, "false", 5) == 0) {
        int b = (**p == 't');
        *p += b ? 4 : 5;
        jval_t *v = jnew(J_BOOL);
        if(v == NULL) return jfail(err, cap, "out of memory", *p);
        v->boolean = b;
        *out = v;
        return 0;
    }
    if(strncmp(*p, "null", 4) == 0) {
        *p += 4;
        jval_t *v = jnew(J_NULL);
        if(v == NULL) return jfail(err, cap, "out of memory", *p);
        *out = v;
        return 0;
    }
    if(c == '-' || (c >= '0' && c <= '9')) {
        char *end = NULL;
        errno = 0;
        double d = strtod(*p, &end);
        if(end == *p || errno == ERANGE) return jfail(err, cap, "bad number", *p);
        *p = end;
        jval_t *v = jnew(J_NUM);
        if(v == NULL) return jfail(err, cap, "out of memory", *p);
        v->num = d;
        *out = v;
        return 0;
    }
    return jfail(err, cap, "unexpected token", *p);
}

static const jval_t *jget(const jval_t *o, const char *key)
{
    if(o == NULL || o->type != J_OBJ) return NULL;
    for(int i = 0; i < o->count; i++) {
        if(strcmp(o->keys[i], key) == 0) return o->items[i];
    }
    return NULL;
}

static int jstr(const jval_t *o, const char *key, const char **out)
{
    const jval_t *v = jget(o, key);
    if(v == NULL || v->type != J_STR) return -1;
    *out = v->str;
    return 0;
}

static int jint(const jval_t *o, const char *key, int64_t *out)
{
    const jval_t *v = jget(o, key);
    if(v == NULL || v->type != J_NUM) return -1;
    if(v->num < -9.0e15 || v->num > 9.0e15) return -1;
    *out = (int64_t)(v->num >= 0 ? v->num + 0.5 : v->num - 0.5);
    return 0;
}

/* ======================================================================== *
 *  Manifest                                                                 *
 * ======================================================================== */

static int safe_rel_path(const char *p)
{
    if(p == NULL || p[0] == '\0' || p[0] == '/') return 0;
    if(strlen(p) >= RA_PKG_PATH_CAP) return 0;
    const char *s = p;
    while(*s) {
        const char *slash = strchr(s, '/');
        size_t n = slash ? (size_t)(slash - s) : strlen(s);
        if(n == 2 && s[0] == '.' && s[1] == '.') return 0;
        if(!slash) break;
        s = slash + 1;
    }
    return 1;
}

int ra_manifest_load(const char *package_dir, ra_manifest_t *out,
                     char *err, size_t err_cap)
{
    if(package_dir == NULL || out == NULL) return -1;
    memset(out, 0, sizeof(*out));

    char path[RA_PKG_PATH_CAP + 64];
    snprintf(path, sizeof(path), "%s/manifest.json", package_dir);

    FILE *f = fopen(path, "rb");
    if(f == NULL) {
        set_err(err, err_cap, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    if(fseek(f, 0, SEEK_END) != 0) { fclose(f); set_err(err, err_cap, "cannot seek %s", path); return -1; }
    long sz = ftell(f);
    if(sz < 0 || sz > 8 * 1024 * 1024) { fclose(f); set_err(err, err_cap, "%s is empty or too large", path); return -1; }
    rewind(f);
    char *text = (char *)malloc((size_t)sz + 1);
    if(text == NULL) { fclose(f); set_err(err, err_cap, "out of memory"); return -1; }
    if(fread(text, 1, (size_t)sz, f) != (size_t)sz) { free(text); fclose(f); set_err(err, err_cap, "cannot read %s", path); return -1; }
    text[sz] = '\0';
    fclose(f);

    const char *p = text;
    jval_t *root = NULL;
    int rc = jparse_value(&p, &root, err, err_cap, 0);
    if(rc == 0) {
        jskip_ws(&p);
        if(*p != '\0') { set_err(err, err_cap, "manifest.json: trailing data after JSON document"); rc = -1; }
    }
    if(rc != 0) { jfree(root); free(text); return -1; }
    free(text);

    if(root->type != J_OBJ) { set_err(err, err_cap, "manifest.json: root must be an object"); jfree(root); return -1; }

    const char *s = NULL;
    int64_t n = 0;
    if(jstr(root, "format", &s) != 0 || strcmp(s, "ipod-readalong") != 0) {
        set_err(err, err_cap, "manifest.json: format must be \"ipod-readalong\"");
        jfree(root); return -1;
    }
    copy_cap(out->format, sizeof(out->format), s);
    if(jint(root, "version", &n) != 0 || n != 1) {
        set_err(err, err_cap, "manifest.json: version must be 1");
        jfree(root); return -1;
    }
    out->version = (int)n;

    const jval_t *book = jget(root, "book");
    if(book == NULL || book->type != J_OBJ) {
        set_err(err, err_cap, "manifest.json: missing \"book\" object");
        jfree(root); return -1;
    }
    const char *book_id = NULL, *book_title = NULL;
    if(jstr(book, "id", &book_id) != 0 || book_id[0] == '\0' || strlen(book_id) >= RA_BOOK_ID_CAP) {
        set_err(err, err_cap, "manifest.json: book.id missing or too long");
        jfree(root); return -1;
    }
    if(jstr(book, "title", &book_title) != 0) {
        set_err(err, err_cap, "manifest.json: book.title missing");
        jfree(root); return -1;
    }
    copy_cap(out->book_id, sizeof(out->book_id), book_id);
    display_sanitize(book_title, out->title, sizeof(out->title));
    if(jstr(book, "author", &s) == 0) display_sanitize(s, out->author, sizeof(out->author));
    {
        const jval_t *cov = jget(book, "cover");
        if(cov != NULL && cov->type == J_OBJ) {
            const char *hero = NULL, *thumb = NULL, *fmt = NULL;
            if(jstr(cov, "hero", &hero) == 0 && jstr(cov, "thumb", &thumb) == 0 &&
               (jstr(cov, "format", &fmt) != 0 || strcmp(fmt, "rgb565le") == 0)) {
                const jval_t *w = jget(cov, "width");
                const jval_t *hh = jget(cov, "height");
                const jval_t *tw = jget(cov, "thumb_width");
                const jval_t *th = jget(cov, "thumb_height");
                if(w && hh && tw && th && w->type == J_NUM && hh->type == J_NUM &&
                   tw->type == J_NUM && th->type == J_NUM && w->num > 0 && hh->num > 0 &&
                   tw->num > 0 && th->num > 0 && w->num <= 1024 && hh->num <= 1024 &&
                   tw->num <= 1024 && th->num <= 1024) {
                    out->cover.present = 1;
                    copy_cap(out->cover.hero, sizeof(out->cover.hero), hero);
                    copy_cap(out->cover.thumb, sizeof(out->cover.thumb), thumb);
                    out->cover.width = (int)w->num;
                    out->cover.height = (int)hh->num;
                    out->cover.thumb_width = (int)tw->num;
                    out->cover.thumb_height = (int)th->num;
                }
            }
        }
    }
    if(jstr(book, "language", &s) == 0) copy_cap(out->language, sizeof(out->language), s);

    if(jstr(root, "narration", &s) == 0) {
        if(strcmp(s, "vocalizer") != 0) {
            set_err(err, err_cap, "manifest.json: unknown narration \"%s\"", s);
            jfree(root); return -1;
        }
        out->vocalizer = 1;
    }
    const jval_t *audio = jget(root, "audio");
    const jval_t *files = audio ? jget(audio, "files") : NULL;
    if(out->vocalizer && audio != NULL) {
        set_err(err, err_cap, "manifest.json: a vocalizer edition has no audio");
        jfree(root); return -1;
    }
    if(out->vocalizer) files = NULL;
    else if(files == NULL || files->type != J_ARR || files->count <= 0) {
        set_err(err, err_cap, "manifest.json: audio.files missing or empty");
        jfree(root); return -1;
    }
    if(files != NULL && files->count > RA_PKG_MAX_AUDIO) {
        set_err(err, err_cap, "manifest.json: too many audio files (max %d)", RA_PKG_MAX_AUDIO);
        jfree(root); return -1;
    }
    for(int i = 0; files != NULL && i < files->count; i++) {
        const jval_t *af = files->items[i];
        const char *aid = NULL, *afile = NULL;
        int64_t dur = 0;
        if(af->type != J_OBJ || jstr(af, "id", &aid) != 0 || aid[0] == '\0' ||
           strlen(aid) >= RA_AUDIO_ID_CAP || jint(af, "duration_ms", &dur) != 0 || dur <= 0) {
            set_err(err, err_cap, "manifest.json: audio.files[%d] needs id, duration_ms", i);
            jfree(root); return -1;
        }
        ra_audio_meta_t *a = &out->audios[out->audio_count++];
        copy_cap(a->id, sizeof(a->id), aid);
        a->duration_ms = (uint32_t)dur;
        if(jstr(af, "file", &afile) == 0) copy_cap(a->file, sizeof(a->file), afile);
    }

    const jval_t *chs = jget(root, "chapters");
    if(chs == NULL || chs->type != J_ARR || chs->count <= 0) {
        set_err(err, err_cap, "manifest.json: chapters missing or empty");
        jfree(root); return -1;
    }
    if(chs->count > RA_PKG_MAX_CHAPTERS) {
        set_err(err, err_cap, "manifest.json: too many chapters (max %d)", RA_PKG_MAX_CHAPTERS);
        jfree(root); return -1;
    }
    for(int i = 0; i < chs->count; i++) {
        const jval_t *cj = chs->items[i];
        const char *id = NULL, *title = NULL, *text = NULL, *cues = NULL, *audio_id = NULL;
        int64_t order = i + 1, start = 0, end = 0, sent = -1, narr = -1;
        if(out->vocalizer) {
            /* Text only: id, title, text. No cues, audio, times or figures. */
            if(cj->type != J_OBJ ||
               jstr(cj, "id", &id) != 0 || id[0] == '\0' || strlen(id) >= RA_CHAPTER_ID_CAP ||
               jstr(cj, "text", &text) != 0 || !safe_rel_path(text)) {
                set_err(err, err_cap, "manifest.json: chapters[%d] needs id and a safe text path", i);
                jfree(root); return -1;
            }
            if(jget(cj, "cues") || jget(cj, "audio_id") || jget(cj, "start_ms") ||
               jget(cj, "end_ms") || jget(cj, "figures")) {
                set_err(err, err_cap, "manifest.json: vocalizer chapters[%d] has cues, audio or figures", i);
                jfree(root); return -1;
            }
            if(jstr(cj, "title", &title) != 0 || title[0] == '\0') title = id;
            for(int k = 0; k < out->chapter_count; k++) {
                if(strcmp(out->chapters[k].id, id) == 0) {
                    set_err(err, err_cap, "manifest.json: duplicate chapter id '%s'", id);
                    jfree(root); return -1;
                }
            }
            (void)jint(cj, "order", &order);
            ra_chapter_meta_t *c = &out->chapters[out->chapter_count++];
            memset(c, 0, sizeof(*c));
            copy_cap(c->id, sizeof(c->id), id);
            display_sanitize(title, c->title, sizeof(c->title));
            copy_cap(c->text, sizeof(c->text), text);
            c->order = (int)order;
            c->sentences = c->narrated_sentences = -1;
            continue;
        }
        if(cj->type != J_OBJ ||
           jstr(cj, "id", &id) != 0 || id[0] == '\0' || strlen(id) >= RA_CHAPTER_ID_CAP ||
           jstr(cj, "title", &title) != 0 ||
           jstr(cj, "text", &text) != 0 || jstr(cj, "cues", &cues) != 0 ||
           jstr(cj, "audio_id", &audio_id) != 0 || audio_id[0] == '\0' ||
           strlen(audio_id) >= RA_AUDIO_ID_CAP ||
           jint(cj, "start_ms", &start) != 0 || jint(cj, "end_ms", &end) != 0) {
            set_err(err, err_cap, "manifest.json: chapters[%d] is missing required keys", i);
            jfree(root); return -1;
        }
        if(!safe_rel_path(text) || !safe_rel_path(cues)) {
            set_err(err, err_cap, "manifest.json: chapters[%d] has an unsafe or too-long text/cues path", i);
            jfree(root); return -1;
        }
        (void)jint(cj, "order", &order);
        (void)jint(cj, "sentences", &sent);
        (void)jint(cj, "narrated_sentences", &narr);
        const char *figs = NULL;
        int64_t figc = 0;
        if(jstr(cj, "figures", &figs) == 0 && !safe_rel_path(figs)) {
            set_err(err, err_cap, "manifest.json: chapters[%d] has an unsafe figures path", i);
            jfree(root); return -1;
        }
        (void)jint(cj, "figure_count", &figc);
        const char *words = NULL;
        if(jstr(cj, "words", &words) == 0 && !safe_rel_path(words)) {
            set_err(err, err_cap, "manifest.json: chapters[%d] has an unsafe words path", i);
            jfree(root); return -1;
        }

        const ra_audio_meta_t *am = ra_manifest_audio(out, audio_id);
        if(am == NULL) {
            set_err(err, err_cap, "manifest.json: chapter %s references unknown audio id '%s'", id, audio_id);
            jfree(root); return -1;
        }
        if(start < 0 || end <= start || (uint64_t)end > (uint64_t)am->duration_ms) {
            set_err(err, err_cap, "manifest.json: chapter %s has an invalid time range [%lld, %lld)", id,
                    (long long)start, (long long)end);
            jfree(root); return -1;
        }
        for(int k = 0; k < out->chapter_count; k++) {
            if(strcmp(out->chapters[k].id, id) == 0) {
                set_err(err, err_cap, "manifest.json: duplicate chapter id '%s'", id);
                jfree(root); return -1;
            }
        }
        ra_chapter_meta_t *c = &out->chapters[out->chapter_count++];
        memset(c, 0, sizeof(*c));
        copy_cap(c->id, sizeof(c->id), id);
        display_sanitize(title, c->title, sizeof(c->title));
        copy_cap(c->text, sizeof(c->text), text);
        copy_cap(c->cues, sizeof(c->cues), cues);
        copy_cap(c->audio_id, sizeof(c->audio_id), audio_id);
        c->order = (int)order;
        c->start_ms = (uint32_t)start;
        c->end_ms = (uint32_t)end;
        c->audio_duration_ms = am->duration_ms;
        c->sentences = (int)sent;
        c->narrated_sentences = (int)narr;
        if(figs != NULL) copy_cap(c->figures, sizeof(c->figures), figs);
        c->figure_count = (int)figc;
        if(words != NULL) copy_cap(c->words, sizeof(c->words), words);
    }
    jfree(root);

    /* Stable sort by chapter order (manifest order breaks ties). */
    for(int i = 1; i < out->chapter_count; i++) {
        ra_chapter_meta_t key = out->chapters[i];
        int j = i - 1;
        while(j >= 0 && out->chapters[j].order > key.order) {
            out->chapters[j + 1] = out->chapters[j];
            j--;
        }
        out->chapters[j + 1] = key;
    }
    return 0;
}

const ra_audio_meta_t *ra_manifest_audio(const ra_manifest_t *m, const char *audio_id)
{
    if(m == NULL || audio_id == NULL) return NULL;
    for(int i = 0; i < m->audio_count; i++) {
        if(strcmp(m->audios[i].id, audio_id) == 0) return &m->audios[i];
    }
    return NULL;
}

int ra_manifest_find_chapter(const ra_manifest_t *m, const char *chapter_id)
{
    if(m == NULL || chapter_id == NULL) return -1;
    for(int i = 0; i < m->chapter_count; i++) {
        if(strcmp(m->chapters[i].id, chapter_id) == 0) return i;
    }
    return -1;
}

/* ======================================================================== *
 *  Chapter loading (text + cue table)                                       *
 * ======================================================================== */

static int is_ascii_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

/* Trim ASCII whitespace in place, return pointer to first non-ws char. */
static char *trim_ws(char *s)
{
    while(*s && is_ascii_ws(*s)) s++;
    size_t n = strlen(s);
    while(n > 0 && is_ascii_ws(s[n - 1])) s[--n] = '\0';
    return s;
}

static const char *ra_rc_name(int rc)
{
    switch(rc) {
        case RA_ERR_ARG: return "bad argument";
        case RA_ERR_FULL: return "capacity full";
        case RA_ERR_DUPLICATE: return "duplicate sentence/text id";
        case RA_ERR_ORDER: return "cues out of order";
        case RA_ERR_RANGE: return "timestamp/range out of bounds";
        case RA_ERR_OVERLAP: return "cue overlaps previous cue";
        case RA_ERR_UNKNOWN_ID: return "unknown text id";
        case RA_ERR_KIND: return "bad cue kind";
        default: return "error";
    }
}

void ra_chapter_unload(ra_loaded_chapter_t *lc)
{
    if(lc == NULL) return;
    for(int i = 0; i < RA_MAX_SENTENCES; i++) {
        free(lc->texts[i]);
        lc->texts[i] = NULL;
    }
    lc->sentence_count = 0;
    lc->max_page_used_px = 0;
    memset(&lc->ch, 0, sizeof(lc->ch));
}

static int parse_u32(const char *s, uint32_t *out)
{
    if(s == NULL || *s == '\0') return -1;
    if(*s == '-') return -1;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if(errno != 0 || end == s || *end != '\0' || v > 0xFFFFFFFFUL) return -1;
    *out = (uint32_t)v;
    return 0;
}

/* F2: read chapters/chNN.figs ("text_id\tfile\tw\th[\tfile2x\tw2\th2]") into
 * out->figs with sentence = -1; ids[] receives each row's text id. A missing
 * or malformed file yields no figures (the markers then read as text). */
static int load_figs(const char *package_dir, const ra_chapter_meta_t *meta,
                     ra_loaded_chapter_t *out, char ids[][RA_TEXT_ID_CAP])
{
    out->fig_count = 0;
    if(meta->figures[0] == '\0') return 0;
    char path[RA_PKG_PATH_CAP + 512];
    snprintf(path, sizeof(path), "%s/%s", package_dir, meta->figures);
    FILE *f = fopen(path, "rb");
    if(f == NULL) {
        fprintf(stderr, "warning: %s: cannot open figures file %s\n", meta->id, path);
        return 0;
    }
    char line[2048];
    while(fgets(line, sizeof(line), f) != NULL && out->fig_count < RA_PKG_MAX_FIGURES) {
        size_t n = strlen(line);
        while(n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if(n == 0 || line[0] == '#') continue;
        char *col[7];
        int nc = 0;
        char *p = line;
        col[nc++] = p;
        for(; *p && nc < 7; p++) {
            if(*p == '\t') { *p = '\0'; col[nc++] = p + 1; }
        }
        if(nc != 4 && nc != 7) continue;
        ra_figure_meta_t *fm = &out->figs[out->fig_count];
        memset(fm, 0, sizeof(*fm));
        fm->sentence = -1;
        copy_cap(ids[out->fig_count], RA_TEXT_ID_CAP, col[0]);
        copy_cap(fm->file, sizeof(fm->file), col[1]);
        fm->w = atoi(col[2]);
        fm->h = atoi(col[3]);
        if(nc == 7) {
            copy_cap(fm->file2x, sizeof(fm->file2x), col[4]);
            fm->w2 = atoi(col[5]);
            fm->h2 = atoi(col[6]);
        }
        if(fm->w <= 0 || fm->h <= 0 || !safe_rel_path(fm->file) ||
           (fm->file2x[0] && (!safe_rel_path(fm->file2x) || fm->w2 <= 0 || fm->h2 <= 0))) continue;
        out->fig_count++;
    }
    fclose(f);
    return out->fig_count;
}

/* Inline images: chapters/chNN.imgs next to the chapter text. A missing or
 * malformed file means none (the "[Image K]" lines then read as text). */
static void load_inline(const char *package_dir, const ra_chapter_meta_t *meta, ra_loaded_chapter_t *out)
{
    ra_inline_map_reset(&out->inl);
    char rel[RA_PKG_PATH_CAP + 8];
    if(!ra_inline_path_for_text(meta->text, rel, (int)sizeof(rel))) return;
    char path[RA_PKG_PATH_CAP + 512];
    snprintf(path, sizeof(path), "%s/%s", package_dir, rel);
    FILE *f = fopen(path, "rb");
    if(f == NULL) return;
    static char buf[RA_INLINE_MAX * 96 + 1];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    ra_inline_map_parse(&out->inl, buf);
}

/* Word timings: chapters/chNN.words, "start_ms<TAB>hex" per timed text cue
 * (docs/package-format.md). Optional like on the device: a missing file, or
 * one the device could not read (36 KiB and over), leaves every cue shared by
 * word length; a row that does not fit its cue is skipped. */
#define RA_PKG_WORDS_MAX 36864
static void load_words(const char *package_dir, const ra_chapter_meta_t *meta, ra_loaded_chapter_t *out)
{
    if(meta->words[0] == '\0') return;
    char path[RA_PKG_PATH_CAP + 512];
    snprintf(path, sizeof(path), "%s/%s", package_dir, meta->words);
    FILE *f = fopen(path, "rb");
    if(f == NULL) {
        fprintf(stderr, "warning: %s: cannot open words file %s\n", meta->id, path);
        return;
    }
    static char buf[RA_PKG_WORDS_MAX];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if(n >= sizeof(buf)) {
        fprintf(stderr, "warning: %s: words file %s is over %d bytes; the device skips it\n",
                meta->id, path, RA_PKG_WORDS_MAX - 1);
        return;
    }
    buf[n] = '\0';
    for(char *p = buf; *p;) {
        char *line = p, *e = p;
        while(*e && *e != '\n') e++;
        p = *e ? e + 1 : e;
        *e = '\0';
        if(e > line && e[-1] == '\r') e[-1] = '\0';
        if(*line == '\0' || *line == '#') continue;
        char *tab = strchr(line, '\t');
        uint32_t at = 0;
        if(tab != NULL) *tab = '\0';
        if(tab != NULL && parse_u32(line, &at) == 0 &&
           ra_chapter_add_words(&out->ch, (const char *const *)out->texts, at, tab + 1) >= 0)
            out->word_rows++;
        else out->word_rows_bad++;
    }
}

/* F5: chapters/chNN.rich and .notes beside the text; missing means plain. */
static void load_rich(const char *package_dir, const ra_chapter_meta_t *meta, ra_loaded_chapter_t *out)
{
    ra_rich_map_reset(&out->rich);
    static char buf[RA_RICH_BUF_CAP + 1];
    const char *ext[2] = { ".rich", ".notes" };
    for(int k = 0; k < 2; k++) {
        char rel[RA_PKG_PATH_CAP + 8];
        if(!ra_rich_path_for_text(meta->text, ext[k], rel, (int)sizeof(rel))) return;
        char path[RA_PKG_PATH_CAP + 512];
        snprintf(path, sizeof(path), "%s/%s", package_dir, rel);
        FILE *f = fopen(path, "rb");
        if(f == NULL) return;
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = '\0';
        if(k == 0 && ra_rich_map_load(&out->rich, buf, (int)n) == 0) return;
        if(k == 1) ra_rich_map_load_notes(&out->rich, buf, (int)n);
    }
}

int ra_chapter_load(const char *package_dir, const ra_chapter_meta_t *meta,
                    ra_loaded_chapter_t *out, char *err, size_t err_cap)
{
    return ra_chapter_load_ex(package_dir, meta, 1, out, err, err_cap);
}

int ra_chapter_load_ex(const char *package_dir, const ra_chapter_meta_t *meta,
                       int want_figures, ra_loaded_chapter_t *out, char *err, size_t err_cap)
{
    if(package_dir == NULL || meta == NULL || out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    static char fig_ids[RA_PKG_MAX_FIGURES][RA_TEXT_ID_CAP];
    /* Text-only (vocalizer) chapter: no cues, no media span, no figures. */
    const int text_only = meta->cues[0] == '\0' && meta->audio_id[0] == '\0';
    if(!text_only) {
        load_figs(package_dir, meta, out, fig_ids);
        load_inline(package_dir, meta, out);
        load_rich(package_dir, meta, out);
    }

    int rc = 0;
    if(text_only) {
        /* Same as the device (app/ra_chapter.c): no fabricated cue times. */
        copy_cap(out->ch.id, sizeof(out->ch.id), meta->id);
        copy_cap(out->ch.title, sizeof(out->ch.title), meta->title);
    }
    else rc = ra_chapter_init(&out->ch, meta->id, meta->title, meta->audio_id,
                              meta->audio_duration_ms, meta->start_ms, meta->end_ms);
    if(rc != 0) {
        set_err(err, err_cap, "chapter %s: ra_chapter_init failed (%s)", meta->id, ra_rc_name(rc));
        return -1;
    }

    /* ---- text ---- */
    char path[RA_PKG_PATH_CAP + 512];
    snprintf(path, sizeof(path), "%s/%s", package_dir, meta->text);
    FILE *f = fopen(path, "rb");
    if(f == NULL) {
        set_err(err, err_cap, "cannot open chapter text %s: %s", path, strerror(errno));
        ra_chapter_unload(out);
        return -1;
    }
    char *line = NULL;
    size_t linecap = 0;
    ssize_t len;
    int lineno = 0;
    int next_para = 1;
    while((len = getline(&line, &linecap, f)) >= 0) {
        lineno++;
        char *t = trim_ws(line);
        if(*t == '\0') {
            if(out->sentence_count > 0) next_para = 1;
            continue;
        }
        int fig = -1;
        if(out->fig_count > 0 && strncmp(t, "[Figure ", 8) == 0) {
            char tid[RA_TEXT_ID_CAP];
            if(ra_make_text_id(meta->id, t, tid) == 0) {
                for(int k = 0; k < out->fig_count; k++)
                    if(strcmp(fig_ids[k], tid) == 0) { fig = k; break; }
            }
            if(fig >= 0 && !want_figures) {
                out->fig_dropped++;      /* Figures: Off - the marker is not part of the chapter */
                continue;
            }
        }
        int idx = ra_chapter_add_sentence(&out->ch, t);
        if(idx < 0) {
            set_err(err, err_cap, "%s:%d: ra_chapter_add_sentence failed (%s)", meta->text, lineno, ra_rc_name(idx));
            free(line); fclose(f); ra_chapter_unload(out);
            return -1;
        }
        {
            size_t raw_len = strlen(t);
            char *shown = (char *)malloc(raw_len + 1);
            if(shown == NULL) {
                set_err(err, err_cap, "out of memory");
                free(line); fclose(f); ra_chapter_unload(out);
                return -1;
            }
            display_sanitize(t, shown, raw_len + 1);
            out->texts[idx] = shown;
        }
        out->para_start[idx] = (uint8_t)next_para;
        out->sentence_count = idx + 1;
        if(fig >= 0) {
            out->figure_slot[idx] = (uint8_t)(fig + 1);
            out->figs[fig].sentence = idx;
        }
        else {
            int ik = ra_inline_map_find(&out->inl, meta->id, t);
            if(ik >= 0) ra_inline_map_bind(&out->inl, ik, idx);
        }
        ra_rich_map_bind(&out->rich, meta->id, t, idx);
        next_para = 0;
    }
    if(!want_figures) out->fig_count = 0;
    free(line);
    line = NULL;
    fclose(f);

    if(out->sentence_count == 0) {
        set_err(err, err_cap, "%s: chapter has no sentences", meta->text);
        ra_chapter_unload(out);
        return -1;
    }
    if(meta->sentences >= 0 && meta->sentences != out->sentence_count + out->fig_dropped) {
        fprintf(stderr, "warning: %s declares sentences=%d but text has %d sentences\n",
                meta->id, meta->sentences, out->sentence_count);
    }

    if(text_only) return 0;

    /* ---- cue table ---- */
    snprintf(path, sizeof(path), "%s/%s", package_dir, meta->cues);
    f = fopen(path, "rb");
    if(f == NULL) {
        set_err(err, err_cap, "cannot open cue table %s: %s", path, strerror(errno));
        ra_chapter_unload(out);
        return -1;
    }
    lineno = 0;
    int narrated = 0;
    while((len = getline(&line, &linecap, f)) >= 0) {
        lineno++;
        while(len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *s = line;
        while(*s == ' ' || *s == '\t') s++;
        if(*s == '\0' || *s == '#') continue;

        /* Split into exactly 4 TAB-separated fields. */
        char *fields[4] = { s, NULL, NULL, NULL };
        int nf = 1;
        for(char *q = s; *q; q++) {
            if(*q == '\t') {
                if(nf >= 4) { nf = 5; break; }
                *q = '\0';
                fields[nf++] = q + 1;
            }
        }
        if(nf != 4) {
            set_err(err, err_cap, "%s:%d: expected 4 TAB-separated columns", meta->cues, lineno);
            free(line); fclose(f); ra_chapter_unload(out);
            return -1;
        }
        for(int i = 0; i < 4; i++) fields[i] = trim_ws(fields[i]);
        uint32_t start = 0, end = 0;
        if(parse_u32(fields[1], &start) != 0 || parse_u32(fields[2], &end) != 0) {
            set_err(err, err_cap, "%s:%d: bad start/end timestamp", meta->cues, lineno);
            free(line); fclose(f); ra_chapter_unload(out);
            return -1;
        }
        ra_cue_kind_t kind;
        const char *text_id;
        if(strcmp(fields[3], "text") == 0) {
            kind = RA_CUE_TEXT;
            text_id = fields[0];
        }
        else if(strcmp(fields[3], "unmatched") == 0) {
            kind = RA_CUE_UNMATCHED;
            text_id = "-";
        }
        else if(strcmp(fields[3], "gap") == 0) {
            kind = RA_CUE_GAP;
            text_id = "-";
        }
        else {
            set_err(err, err_cap, "%s:%d: unknown cue kind '%s'", meta->cues, lineno, fields[3]);
            free(line); fclose(f); ra_chapter_unload(out);
            return -1;
        }
        int cidx = ra_chapter_add_cue(&out->ch, text_id, start, end, kind);
        if(cidx < 0) {
            set_err(err, err_cap, "%s:%d: ra_chapter_add_cue failed (%s) [%s %u..%u %s]",
                    meta->cues, lineno, ra_rc_name(cidx), fields[0], start, end, fields[3]);
            free(line); fclose(f); ra_chapter_unload(out);
            return -1;
        }
        if(kind == RA_CUE_TEXT) narrated++;
    }
    free(line);
    fclose(f);

    rc = ra_chapter_finish(&out->ch);
    if(rc != 0) {
        set_err(err, err_cap, "chapter %s: ra_chapter_finish failed (%s)", meta->id, ra_rc_name(rc));
        ra_chapter_unload(out);
        return -1;
    }
    if(meta->narrated_sentences >= 0 && meta->narrated_sentences != narrated) {
        fprintf(stderr, "warning: %s declares narrated_sentences=%d but cue table narrates %d\n",
                meta->id, meta->narrated_sentences, narrated);
    }
    load_words(package_dir, meta, out);
    return 0;
}

/* ======================================================================== *
 *  Listening-position state file                                            *
 * ======================================================================== */

void ra_state_default_path(const ra_manifest_t *m, const char *override_path,
                           char *out, size_t out_cap)
{
    if(out == NULL || out_cap == 0) return;
    if(override_path != NULL && override_path[0] != '\0') {
        copy_cap(out, out_cap, override_path);
        return;
    }
    const char *tmp = getenv("TMPDIR");
    if(tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
    size_t tl = strlen(tmp);
    int need_slash = (tmp[tl - 1] != '/');

    char safe[RA_BOOK_ID_CAP];
    const char *bid = (m && m->book_id[0]) ? m->book_id : "book";
    size_t k = 0;
    for(; bid[k] && k + 1 < sizeof(safe); k++) {
        char c = bid[k];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '-' || c == '_' || c == '.';
        safe[k] = ok ? c : '_';
    }
    safe[k] = '\0';
    snprintf(out, out_cap, "%s%sreadalong-mock-%s.pos", tmp, need_slash ? "/" : "", safe);
}

int ra_state_load(const char *path, ra_saved_pos_t *out)
{
    if(path == NULL || out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "rb");
    if(f == NULL) return -1;

    int have_book = 0, have_chapter = 0, have_text = 0, have_audio = 0, have_ms = 0;
    char line[512];
    while(fgets(line, sizeof(line), f) != NULL) {
        size_t n = strlen(line);
        while(n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if(line[0] == '\0' || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if(eq == NULL) continue;
        *eq = '\0';
        const char *key = line;
        const char *val = eq + 1;
        if(strcmp(key, "book") == 0) { copy_cap(out->book_id, sizeof(out->book_id), val); have_book = 1; }
        else if(strcmp(key, "chapter") == 0) { copy_cap(out->chapter_id, sizeof(out->chapter_id), val); have_chapter = 1; }
        else if(strcmp(key, "text") == 0) { copy_cap(out->text_id, sizeof(out->text_id), val); have_text = 1; }
        else if(strcmp(key, "audio") == 0) { copy_cap(out->audio_id, sizeof(out->audio_id), val); have_audio = 1; }
        else if(strcmp(key, "snippet") == 0) copy_cap(out->snippet, sizeof(out->snippet), val);
        else if(strcmp(key, "media_ms") == 0) {
            char *end = NULL;
            errno = 0;
            long v = strtol(val, &end, 10);
            if(errno == 0 && end != val && *end == '\0' && v >= 0 && v <= INT32_MAX) {
                out->media_ms = (int32_t)v;
                have_ms = 1;
            }
        }
    }
    fclose(f);
    if(!(have_book && have_chapter && have_text && have_audio && have_ms)) return -1;
    return 0;
}

int ra_state_save(const char *path, const ra_saved_pos_t *pos)
{
    if(path == NULL || path[0] == '\0' || pos == NULL) return -1;
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if(f == NULL) return -1;
    fprintf(f, "# ReadAlong mock listening position v1\n");
    fprintf(f, "# (book, chapter, sentence text id, audio id, media time in ms)\n");
    fprintf(f, "book=%s\n", pos->book_id);
    fprintf(f, "chapter=%s\n", pos->chapter_id);
    fprintf(f, "text=%s\n", pos->text_id);
    fprintf(f, "audio=%s\n", pos->audio_id);
    fprintf(f, "media_ms=%d\n", (int)pos->media_ms);
    if(pos->snippet[0]) fprintf(f, "snippet=%s\n", pos->snippet);
    if(fclose(f) != 0) { remove(tmp); return -1; }
    if(rename(tmp, path) != 0) { remove(tmp); return -1; }
    return 0;
}

/* Caption of a marker: the next line "Figure N. text" when it is this
 * figure's own caption, else the marker's words after "[Figure N] ". */
static void figure_caption_of(const char *marker, const char *next, int number, char *out, size_t cap)
{
    const char *c = strchr(marker, ']');
    c = c ? c + 1 : marker;
    while(*c == ' ') c++;
    if(next != NULL && strncmp(next, "Figure ", 7) == 0) {
        char *end = NULL;
        long n = strtol(next + 7, &end, 10);
        if(end != next + 7 && n == number && (*end == '.' || *end == ':')) {
            c = end + 1;
            while(*c == ' ') c++;
        }
    }
    char tmp[256];
    display_sanitize(c, tmp, sizeof(tmp));
    /* Cut at a character boundary. */
    size_t n = strlen(tmp);
    if(n >= cap) {
        n = cap - 1;
        while(n > 0 && ((unsigned char)tmp[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, tmp, n);
    out[n] = '\0';
}

int ra_book_figures(const char *package_dir, const ra_manifest_t *m, ra_book_figure_t *out, int cap)
{
    if(package_dir == NULL || m == NULL || out == NULL || cap <= 0) return 0;
    ra_loaded_chapter_t *scratch = (ra_loaded_chapter_t *)calloc(1, sizeof(*scratch));
    static char ids[RA_PKG_MAX_FIGURES][RA_TEXT_ID_CAP];
    if(scratch == NULL) return 0;
    int count = 0;
    for(int ci = 0; ci < m->chapter_count && count < cap; ci++) {
        const ra_chapter_meta_t *meta = &m->chapters[ci];
        if(load_figs(package_dir, meta, scratch, ids) <= 0) continue;
        char path[RA_PKG_PATH_CAP + 512];
        snprintf(path, sizeof(path), "%s/%s", package_dir, meta->text);
        FILE *f = fopen(path, "rb");
        if(f == NULL) continue;
        char *line = NULL, *prev = NULL;
        size_t linecap = 0;
        int pending = -1;            /* figure waiting for a look at the next line */
        while(getline(&line, &linecap, f) >= 0) {
            char *t = trim_ws(line);
            if(*t == '\0') continue;
            if(pending >= 0) {
                figure_caption_of(prev, t, out[pending].number, out[pending].caption, sizeof(out[pending].caption));
                pending = -1;
            }
            if(count >= cap || strncmp(t, "[Figure ", 8) != 0) continue;
            char tid[RA_TEXT_ID_CAP];
            if(ra_make_text_id(meta->id, t, tid) != 0) continue;
            for(int k = 0; k < scratch->fig_count; k++) {
                if(strcmp(ids[k], tid) != 0) continue;
                ra_book_figure_t *bf = &out[count];
                memset(bf, 0, sizeof(*bf));
                bf->chapter = ci;
                bf->number = atoi(t + 8);
                bf->meta = scratch->figs[k];
                free(prev);
                prev = strdup(t);
                figure_caption_of(t, NULL, bf->number, bf->caption, sizeof(bf->caption));
                pending = prev ? count : -1;
                count++;
                break;
            }
        }
        free(line);
        free(prev);
        fclose(f);
    }
    free(scratch);
    return count;
}
