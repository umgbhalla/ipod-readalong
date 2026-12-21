/*
 * readalong.c — portable ReadAlong chapter engine.
 *
 * Pure C99 with no OS, UI, file or dynamic-memory dependencies. All state
 * lives in the caller's fixed-size structures declared in readalong.h.
 */
#include "readalong.h"

#include <string.h>

/* A chapter ID must leave room for "-" + 8 hex digits + NUL in a text ID. */
#define RA_MAX_CHAPTER_ID_LEN (RA_TEXT_ID_CAP - 10)

#define RA_FNV_OFFSET 2166136261u
#define RA_FNV_PRIME  16777619u

/* ---- Text normalization and IDs ----------------------------------------- */

static int ra_is_ascii_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' ||
           c == '\v' || c == '\f' || c == '\r';
}

static unsigned char ra_ascii_lower(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

size_t ra_normalize_text(const char *text, char *out, size_t out_cap)
{
    size_t n = 0;
    int pending_space = 0;
    int started = 0;
    size_t i;

    if (text == NULL || out == NULL || out_cap == 0) {
        return 0;
    }

    for (i = 0; text[i] != '\0'; i++) {
        unsigned char c = (unsigned char)text[i];
        if (ra_is_ascii_space(c)) {
            if (started) {
                pending_space = 1;
            }
            continue;
        }
        if (pending_space) {
            if (n + 1 >= out_cap) {
                out[0] = '\0';
                return 0;
            }
            out[n++] = ' ';
            pending_space = 0;
        }
        if (n + 1 >= out_cap) {
            out[0] = '\0';
            return 0;
        }
        out[n++] = (char)ra_ascii_lower(c);
        started = 1;
    }
    out[n] = '\0';
    return n;
}

uint32_t ra_fnv1a32(const void *data, size_t len)
{
    const unsigned char *p = (const unsigned char *)data;
    uint32_t h = RA_FNV_OFFSET;
    size_t i;

    if (p == NULL) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        h ^= (uint32_t)p[i];
        h *= RA_FNV_PRIME;
    }
    return h;
}

int ra_make_text_id(const char *chapter_id, const char *text,
                    char out[RA_TEXT_ID_CAP])
{
    size_t id_len;
    size_t i;
    size_t norm_len = 0;
    int pending_space = 0;
    int started = 0;
    uint32_t h = RA_FNV_OFFSET;
    static const char hex[] = "0123456789abcdef";

    if (chapter_id == NULL || text == NULL || out == NULL) {
        return RA_ERR_ARG;
    }
    id_len = strlen(chapter_id);
    if (id_len == 0) {
        return RA_ERR_ARG;
    }
    if (id_len > RA_MAX_CHAPTER_ID_LEN) {
        return RA_ERR_RANGE;
    }

    /* Normalize and hash in one streaming pass (no input length limit). */
    for (i = 0; text[i] != '\0'; i++) {
        unsigned char c = (unsigned char)text[i];
        if (ra_is_ascii_space(c)) {
            if (started) {
                pending_space = 1;
            }
            continue;
        }
        if (pending_space) {
            h ^= (uint32_t)' ';
            h *= RA_FNV_PRIME;
            norm_len++;
            pending_space = 0;
        }
        c = ra_ascii_lower(c);
        h ^= (uint32_t)c;
        h *= RA_FNV_PRIME;
        norm_len++;
        started = 1;
    }
    if (norm_len == 0) {
        return RA_ERR_ARG;
    }

    memcpy(out, chapter_id, id_len);
    out[id_len] = '-';
    for (i = 0; i < 8; i++) {
        out[id_len + 1 + i] = hex[(h >> (28 - 4 * i)) & 0xfu];
    }
    out[id_len + 9] = '\0';
    return 0;
}

/* ---- Chapter lifecycle --------------------------------------------------- */

int ra_chapter_init(ra_chapter_t *ch, const char *chapter_id, const char *title,
                    const char *audio_id, uint32_t audio_duration_ms,
                    uint32_t start_ms, uint32_t end_ms)
{
    size_t len;
    int i;

    if (ch == NULL || chapter_id == NULL || title == NULL || audio_id == NULL) {
        return RA_ERR_ARG;
    }
    len = strlen(chapter_id);
    if (len == 0 || len > RA_MAX_CHAPTER_ID_LEN) {
        return RA_ERR_ARG;
    }
    if (strlen(title) >= RA_TITLE_CAP) {
        return RA_ERR_ARG;
    }
    len = strlen(audio_id);
    if (len == 0 || len >= RA_AUDIO_ID_CAP) {
        return RA_ERR_ARG;
    }
    if (start_ms >= end_ms || end_ms > audio_duration_ms) {
        return RA_ERR_ARG;
    }

    memset(ch, 0, sizeof(*ch));
    memcpy(ch->id, chapter_id, strlen(chapter_id) + 1);
    memcpy(ch->title, title, strlen(title) + 1);
    memcpy(ch->audio_id, audio_id, strlen(audio_id) + 1);
    ch->audio_duration_ms = audio_duration_ms;
    ch->start_ms = start_ms;
    ch->end_ms = end_ms;
    ch->sentence_count = 0;
    ch->cue_count = 0;
    ch->page_count = 0;
    for (i = 0; i < RA_MAX_SENTENCES; i++) {
        ch->sentence_cue[i] = -1;
        ch->sentence_page[i] = 0xffffu;
    }
    return 0;
}

int ra_chapter_add_sentence(ra_chapter_t *ch, const char *text_utf8)
{
    char id[RA_TEXT_ID_CAP];
    int rc;
    int i;
    int idx;

    if (ch == NULL || text_utf8 == NULL || ch->id[0] == '\0') {
        return RA_ERR_ARG;
    }
    if (ch->sentence_count < 0) {
        return RA_ERR_ARG;
    }
    if (ch->sentence_count >= RA_MAX_SENTENCES) {
        return RA_ERR_FULL;
    }
    rc = ra_make_text_id(ch->id, text_utf8, id);
    if (rc != 0) {
        return rc;
    }
    for (i = 0; i < ch->sentence_count; i++) {
        if (strcmp(ch->text_id[i], id) == 0) {
            return RA_ERR_DUPLICATE;
        }
    }
    idx = ch->sentence_count;
    memcpy(ch->text_id[idx], id, sizeof(id));
    ch->sentence_cue[idx] = -1;
    ch->sentence_page[idx] = 0xffffu;
    ch->sentence_count = idx + 1;
    return idx;
}

int ra_chapter_add_cue(ra_chapter_t *ch, const char *text_id, uint32_t start_ms,
                       uint32_t end_ms, ra_cue_kind_t kind)
{
    int sentence = -1;
    int idx;
    ra_cue_t *cue;

    if (ch == NULL) {
        return RA_ERR_ARG;
    }
    if (kind != RA_CUE_TEXT && kind != RA_CUE_UNMATCHED && kind != RA_CUE_GAP) {
        return RA_ERR_KIND;
    }
    if (start_ms >= end_ms) {
        return RA_ERR_RANGE;
    }
    if (start_ms < ch->start_ms || end_ms > ch->end_ms ||
        end_ms > ch->audio_duration_ms) {
        return RA_ERR_RANGE;
    }
    if (ch->cue_count < 0) {
        return RA_ERR_ARG;
    }
    if (ch->cue_count >= RA_MAX_CUES) {
        return RA_ERR_FULL;
    }

    if (kind == RA_CUE_TEXT) {
        if (text_id == NULL) {
            return RA_ERR_ARG;
        }
        sentence = ra_chapter_find_sentence(ch, text_id);
        if (sentence < 0) {
            return RA_ERR_UNKNOWN_ID;
        }
        /* A sentence may be narrated more than once (leaf-duet moved passages,
         * repeated epigraphs). The first chronological cue stays the tap-to-seek
         * target; later cues are valid and select the sentence again by clock. */
    } else {
        if (text_id != NULL && strcmp(text_id, "-") != 0) {
            return RA_ERR_ARG;
        }
    }

    if (ch->cue_count > 0) {
        const ra_cue_t *prev = &ch->cues[ch->cue_count - 1];
        if (start_ms < prev->start_ms) {
            return RA_ERR_ORDER;
        }
        if (start_ms < prev->end_ms) {
            return RA_ERR_OVERLAP;
        }
    }

    idx = ch->cue_count;
    cue = &ch->cues[idx];
    cue->start_ms = start_ms;
    cue->end_ms = end_ms;
    cue->sentence = (int16_t)sentence;
    cue->kind = (uint8_t)kind;
    cue->reserved = 0;
    ch->cue_count = idx + 1;
    if (sentence >= 0 && ch->sentence_cue[sentence] == -1) {
        ch->sentence_cue[sentence] = (int16_t)idx;
    }
    return idx;
}

int ra_chapter_finish(ra_chapter_t *ch)
{
    int16_t mapping[RA_MAX_SENTENCES];
    uint32_t prev_start = 0;
    uint32_t prev_end = 0;
    int have_prev = 0;
    int i;

    if (ch == NULL) {
        return RA_ERR_ARG;
    }
    if (ch->id[0] == '\0' || ch->start_ms >= ch->end_ms ||
        ch->end_ms > ch->audio_duration_ms) {
        return RA_ERR_ARG;
    }
    if (ch->sentence_count < 0 || ch->sentence_count > RA_MAX_SENTENCES) {
        return RA_ERR_ARG;
    }
    if (ch->cue_count < 0 || ch->cue_count > RA_MAX_CUES) {
        return RA_ERR_ARG;
    }

    for (i = 0; i < RA_MAX_SENTENCES; i++) {
        mapping[i] = -1;
    }
    for (i = 0; i < ch->cue_count; i++) {
        const ra_cue_t *c = &ch->cues[i];
        if (c->kind != RA_CUE_TEXT && c->kind != RA_CUE_UNMATCHED &&
            c->kind != RA_CUE_GAP) {
            return RA_ERR_KIND;
        }
        if (c->start_ms >= c->end_ms || c->start_ms < ch->start_ms ||
            c->end_ms > ch->end_ms || c->end_ms > ch->audio_duration_ms) {
            return RA_ERR_RANGE;
        }
        if (have_prev) {
            if (c->start_ms < prev_start) {
                return RA_ERR_ORDER;
            }
            if (c->start_ms < prev_end) {
                return RA_ERR_OVERLAP;
            }
        }
        if (c->kind == RA_CUE_TEXT) {
            if (c->sentence < 0 || c->sentence >= ch->sentence_count) {
                return RA_ERR_UNKNOWN_ID;
            }
            if (mapping[c->sentence] == -1) {
                mapping[c->sentence] = (int16_t)i;   /* first cue = tap-to-seek target */
            }
        } else if (c->sentence != -1) {
            return RA_ERR_ARG;
        }
        prev_start = c->start_ms;
        prev_end = c->end_ms;
        have_prev = 1;
    }

    /* Commit only after every invariant checked out. */
    for (i = 0; i < RA_MAX_SENTENCES; i++) {
        ch->sentence_cue[i] = mapping[i];
        ch->sentence_page[i] = 0xffffu;
    }
    for (i = 0; i < ch->sentence_count; i++) {
        ch->sentence_page[i] = 0;
    }
    memset(ch->page_offset, 0, sizeof ch->page_offset);
    memset(ch->page_frac, 0, sizeof ch->page_frac);
    ch->page_count = (ch->sentence_count > 0) ? 1 : 0;
    return 0;
}

int ra_chapter_set_pages(ra_chapter_t *ch, const uint16_t *page_first,
                         int page_count)
{
    uint16_t pages[RA_MAX_SENTENCES];
    int i;
    int s;

    if (ch == NULL || page_first == NULL) {
        return RA_ERR_ARG;
    }
    if (ch->sentence_count <= 0 || ch->sentence_count > RA_MAX_SENTENCES) {
        return RA_ERR_ARG;
    }
    if (page_count <= 0) {
        return RA_ERR_ARG;
    }
    if (page_count > RA_MAX_PAGES || page_count > RA_MAX_SENTENCES) {
        return RA_ERR_FULL;
    }
    if (page_first[0] != 0) {
        return RA_ERR_RANGE;
    }
    for (i = 0; i < page_count; i++) {
        if ((int)page_first[i] >= ch->sentence_count) {
            return RA_ERR_RANGE;
        }
        if (i > 0 && page_first[i] <= page_first[i - 1]) {
            return RA_ERR_RANGE;
        }
    }

    for (s = 0; s < ch->sentence_count; s++) {
        pages[s] = 0xffffu;
    }
    for (i = 0; i < page_count; i++) {
        int first = (int)page_first[i];
        int last = (i + 1 < page_count) ? (int)page_first[i + 1]
                                        : ch->sentence_count;
        for (s = first; s < last; s++) {
            pages[s] = (uint16_t)i;
        }
    }
    for (s = 0; s < ch->sentence_count; s++) {
        ch->sentence_page[s] = pages[s];
    }
    memset(ch->page_offset, 0, sizeof ch->page_offset);
    memset(ch->page_frac, 0, sizeof ch->page_frac);
    ch->page_count = page_count;
    return 0;
}

int ra_cue_at(const ra_chapter_t *ch, int32_t media_ms)
{
    int lo;
    int hi;
    int found = -1;
    int64_t t;

    if (ch == NULL || ch->cue_count <= 0 || ch->cue_count > RA_MAX_CUES) {
        return -1;
    }
    t = (int64_t)media_ms;
    lo = 0;
    hi = ch->cue_count;
    /* Upper bound: first cue with start_ms > t. */
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if ((int64_t)ch->cues[mid].start_ms <= t) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    found = lo - 1;
    if (found < 0) {
        return -1;
    }
    if (t < (int64_t)ch->cues[found].start_ms ||
        t >= (int64_t)ch->cues[found].end_ms) {
        return -1;
    }
    return found;
}

int ra_chapter_find_sentence(const ra_chapter_t *ch, const char *text_id)
{
    int i;

    if (ch == NULL || text_id == NULL || ch->sentence_count < 0) {
        return -1;
    }
    for (i = 0; i < ch->sentence_count && i < RA_MAX_SENTENCES; i++) {
        if (strcmp(ch->text_id[i], text_id) == 0) {
            return i;
        }
    }
    return -1;
}

int ra_chapter_page_for_sentence(const ra_chapter_t *ch, int sentence)
{
    uint16_t p;

    if (ch == NULL || sentence < 0 || sentence >= ch->sentence_count ||
        sentence >= RA_MAX_SENTENCES) {
        return -1;
    }
    p = ch->sentence_page[sentence];
    if (p == 0xffffu || (int)p >= ch->page_count) {
        return -1;
    }
    return (int)p;
}

int ra_chapter_first_sentence_on_page(const ra_chapter_t *ch, int page)
{
    int lo;
    int hi;

    if (ch == NULL || page < 0 || page >= ch->page_count ||
        page >= RA_MAX_PAGES || ch->sentence_count <= 0) {
        return -1;
    }
    /* Lower bound: the first sentence starting on `page` or later. */
    lo = 0;
    hi = ch->sentence_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if ((int)ch->sentence_page[mid] < page) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (ch->page_offset[page] == 0 && lo < ch->sentence_count &&
        (int)ch->sentence_page[lo] == page) {
        return lo;
    }
    return lo > 0 ? lo - 1 : 0;   /* the page continues an earlier sentence */
}

int ra_chapter_last_sentence_on_page(const ra_chapter_t *ch, int page)
{
    int next;

    if (ch == NULL || page < 0 || page >= ch->page_count ||
        page >= RA_MAX_PAGES || ch->sentence_count <= 0) {
        return -1;
    }
    if (page + 1 >= ch->page_count) {
        return ch->sentence_count - 1;
    }
    next = ra_chapter_first_sentence_on_page(ch, page + 1);
    if (ch->page_offset[page + 1] == 0) {
        next--;
    }
    return next;
}

/* Page q continues sentence s: it begins inside s's bytes. */
static int continues(const ra_chapter_t *ch, int s, int q)
{
    if (q <= 0 || q >= ch->page_count || q >= RA_MAX_PAGES ||
        ch->page_offset[q] == 0) {
        return 0;
    }
    return s + 1 >= ch->sentence_count || (int)ch->sentence_page[s + 1] >= q;
}

int ra_chapter_page_at(const ra_chapter_t *ch, int sentence, int32_t media_ms)
{
    int p = ra_chapter_page_for_sentence(ch, sentence);
    int ci;
    int j;
    int64_t start;
    int64_t end;
    int64_t frac;

    if (p < 0 || !continues(ch, sentence, p + 1)) {
        return p;
    }
    ci = ch->sentence_cue[sentence];
    if (ci < 0 || ci >= ch->cue_count) {
        return p;
    }
    /* The sentence's narration: its first cue to the end of its last one
     * (gap or unmatched cues between its own cues are part of it). */
    start = (int64_t)ch->cues[ci].start_ms;
    end = (int64_t)ch->cues[ci].end_ms;
    for (j = ci + 1; j < ch->cue_count; j++) {
        const ra_cue_t *c = &ch->cues[j];
        if (c->kind == RA_CUE_TEXT && (int)c->sentence != sentence) {
            break;
        }
        if (c->kind == RA_CUE_TEXT) {
            end = (int64_t)c->end_ms;
        }
    }
    if ((int64_t)media_ms < start || end <= start) {
        return p;
    }
    frac = (((int64_t)media_ms - start) * 65536) / (end - start);
    while (continues(ch, sentence, p + 1) &&
           frac >= (int64_t)ch->page_frac[p + 1]) {
        p++;
    }
    return p;
}

int32_t ra_chapter_resume_ms(const ra_chapter_t *ch, int32_t saved_ms)
{
    int64_t s = (int64_t)saved_ms;

    if (ch == NULL) {
        return 0;
    }
    if (s < (int64_t)ch->start_ms) {
        return (int32_t)ch->start_ms;
    }
    if (s >= (int64_t)ch->end_ms) {
        return (int32_t)ch->end_ms;
    }
    return (int32_t)s;
}

/* ---- Words inside a sentence --------------------------------------------- */

int ra_word_count(const char *text)
{
    int n = 0;
    int in = 0;
    if (text == NULL) {
        return 0;
    }
    for (; *text; text++) {
        int sp = ra_is_ascii_space((unsigned char)*text);
        if (!sp && !in) {
            n++;
        }
        in = !sp;
    }
    return n;
}

int ra_word_span(const char *text, int k, uint32_t *start, uint32_t *end)
{
    uint32_t i = 0;
    int n = -1;
    int in = 0;
    if (text == NULL || k < 0) {
        return 0;
    }
    for (; text[i]; i++) {
        int sp = ra_is_ascii_space((unsigned char)text[i]);
        if (!sp && !in && ++n == k) {
            uint32_t j = i;
            while (text[j] && !ra_is_ascii_space((unsigned char)text[j])) {
                j++;
            }
            if (start) *start = i;
            if (end) *end = j;
            return 1;
        }
        in = !sp;
    }
    return 0;
}

static int ra_hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int ra_chapter_add_words(ra_chapter_t *ch, const char *const *lines,
                         uint32_t start_ms, const char *hex)
{
    int cue;
    int n;
    int k;
    size_t len;
    uint32_t t;
    const ra_cue_t *c;

    if (ch == NULL || lines == NULL || hex == NULL) {
        return RA_ERR_ARG;
    }
    cue = ra_cue_at(ch, (int32_t)start_ms);
    if (cue < 0 || ch->cues[cue].start_ms != start_ms || ch->cues[cue].kind != RA_CUE_TEXT ||
        ch->cues[cue].sentence < 0 || ch->cues[cue].sentence >= ch->sentence_count) {
        return RA_ERR_UNKNOWN_ID;
    }
    c = &ch->cues[cue];
    if (ch->cue_word[cue] != 0) {
        return RA_ERR_DUPLICATE;
    }
    n = ra_word_count(lines[c->sentence]);
    len = strlen(hex);
    if (n <= 0 || len != (size_t)n * 2u) {
        return RA_ERR_ARG;
    }
    if ((int)ch->word_used + n > RA_MAX_WORDS) {
        return RA_ERR_FULL;
    }
    t = c->start_ms;
    for (k = 0; k < n; k++) {
        int hi = ra_hex_val(hex[2 * k]);
        int lo = ra_hex_val(hex[2 * k + 1]);
        if (hi < 0 || lo < 0) {
            return RA_ERR_ARG;
        }
        t += (uint32_t)(hi * 16 + lo) * RA_WORD_UNIT_MS;
        if (t >= c->end_ms) {
            return RA_ERR_RANGE;
        }
    }
    for (k = 0; k < n; k++) {
        ch->word_dt[ch->word_used + k] =
            (uint8_t)(ra_hex_val(hex[2 * k]) * 16 + ra_hex_val(hex[2 * k + 1]));
    }
    ch->cue_word[cue] = (uint16_t)(ch->word_used + 1);
    ch->word_used = (uint16_t)(ch->word_used + n);
    return cue;
}

/* Spoken length of one word for the shared fallback: its letters (UTF-8
 * lead bytes and ASCII alphanumerics) + 1, and a pause after punctuation. */
static uint32_t ra_word_weight(const char *w, uint32_t len)
{
    uint32_t i;
    uint32_t wt = 1;
    uint32_t e = len;
    for (i = 0; i < len; i++) {
        unsigned char b = (unsigned char)w[i];
        if ((b >= '0' && b <= '9') || ((b | 0x20) >= 'a' && (b | 0x20) <= 'z') || b >= 0xc0) {
            wt++;
        }
    }
    /* Closing quotes and brackets do not hide the pause. */
    while (e > 0 && (w[e - 1] == '"' || w[e - 1] == '\'' || w[e - 1] == ')' || w[e - 1] == ']' ||
                     (unsigned char)w[e - 1] >= 0x80)) {
        e--;
    }
    if (e > 0) {
        char p = w[e - 1];
        if (p == ',' || p == ';' || p == ':') wt += 2;
        else if (p == '.' || p == '!' || p == '?') wt += 4;
    }
    return wt;
}

/* One pass over cue `cue`'s words. want >= 0: returns word want's start
 * (media ms), or -1. want < 0: returns the index of the last word that
 * starts at or before t (0 before the first start), or -1. At most two
 * passes over the sentence's bytes, no allocation. */
static int32_t ra_word_walk(const ra_chapter_t *ch, int cue, const char *text, int want, int32_t t)
{
    const ra_cue_t *c;
    int n;
    int k;
    int best = 0;
    if (ch == NULL || text == NULL || cue < 0 || cue >= ch->cue_count) {
        return -1;
    }
    c = &ch->cues[cue];
    if (c->kind != RA_CUE_TEXT) {
        return -1;
    }
    n = ra_word_count(text);
    if (n <= 0 || want >= n) {
        return -1;
    }
    if (ch->cue_word[cue] != 0) {
        uint32_t s = c->start_ms;
        const uint8_t *dt = &ch->word_dt[ch->cue_word[cue] - 1];
        for (k = 0; k < n; k++) {
            s += (uint32_t)dt[k] * RA_WORD_UNIT_MS;
            if (k == want) return (int32_t)s;
            if (want < 0) {
                if (k > 0 && (int64_t)s > (int64_t)t) break;
                best = k;
            }
        }
        return want < 0 ? best : -1;
    }
    {
        uint64_t total = 0;
        uint64_t acc = 0;
        uint32_t dur = c->end_ms - c->start_ms;
        const char *p = text;
        uint32_t s0, e0;
        for (k = 0; k < n; k++) {
            ra_word_span(p, 0, &s0, &e0);
            total += ra_word_weight(p + s0, e0 - s0);
            p += e0;
        }
        p = text;
        for (k = 0; k < n; k++) {
            int64_t s = (int64_t)c->start_ms + (int64_t)(acc * dur / total);
            if (k == want) return (int32_t)s;
            if (want < 0) {
                if (k > 0 && s > (int64_t)t) break;
                best = k;
            }
            ra_word_span(p, 0, &s0, &e0);
            acc += ra_word_weight(p + s0, e0 - s0);
            p += e0;
        }
        return want < 0 ? best : -1;
    }
}

int ra_word_at(const ra_chapter_t *ch, int cue, const char *text, int32_t media_ms)
{
    if (ch == NULL || cue < 0 || cue >= ch->cue_count) {
        return -1;
    }
    if ((int64_t)media_ms < (int64_t)ch->cues[cue].start_ms ||
        (int64_t)media_ms >= (int64_t)ch->cues[cue].end_ms) {
        return -1;
    }
    return (int)ra_word_walk(ch, cue, text, -1, media_ms);
}

int32_t ra_word_start_ms(const ra_chapter_t *ch, int cue, const char *text, int k)
{
    if (k < 0) {
        return -1;
    }
    return ra_word_walk(ch, cue, text, k, 0);
}

/* ---- Session state ------------------------------------------------------- */

void ra_state_init(ra_state_t *st)
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->chapter = NULL;
    st->media_ms = 0;
    st->active_cue = -1;
    st->active_sentence = -1;
    st->page = 0;
    st->follow = 0;
    st->playing = 0;
    st->audio_ok = 0;
    st->chapter_ended = 0;
    st->has_audio = 0;
}

void ra_state_clear(ra_state_t *st)
{
    ra_state_init(st);
}

static int ra_sentence_for_cue(const ra_chapter_t *ch, int cue_idx)
{
    int s;

    if (cue_idx < 0 || cue_idx >= ch->cue_count) {
        return -1;
    }
    if (ch->cues[cue_idx].kind != RA_CUE_TEXT) {
        return -1;
    }
    s = ch->cues[cue_idx].sentence;
    if (s < 0 || s >= ch->sentence_count || s >= RA_MAX_SENTENCES) {
        return -1;
    }
    return s;
}

int ra_state_open_chapter(ra_state_t *st, ra_chapter_t *ch, int32_t media_ms,
                          const char *audio_id, int playing,
                          int start_following)
{
    int cue;
    int sentence;

    if (st == NULL || ch == NULL) {
        return RA_ERR_ARG;
    }
    if (ch->id[0] == '\0' || ch->start_ms >= ch->end_ms ||
        ch->sentence_count < 0 || ch->sentence_count > RA_MAX_SENTENCES ||
        ch->cue_count < 0 || ch->cue_count > RA_MAX_CUES) {
        return RA_ERR_ARG;
    }

    ra_state_init(st);
    st->chapter = ch;
    st->media_ms = media_ms;
    st->playing = playing ? 1 : 0;
    st->has_audio = 1;
    st->audio_ok = (audio_id != NULL && ch->audio_id[0] != '\0' &&
                    strcmp(audio_id, ch->audio_id) == 0) ? 1 : 0;
    if (!st->audio_ok) {
        /* Wrong/missing audio: no follow, no highlight, page 0. */
        return 0;
    }

    st->follow = start_following ? 1 : 0;
    cue = ra_cue_at(ch, media_ms);
    st->active_cue = (int16_t)cue;
    sentence = ra_sentence_for_cue(ch, cue);
    st->active_sentence = (int16_t)sentence;
    if (st->follow && sentence >= 0) {
        int p = ra_chapter_page_at(ch, sentence, media_ms);
        if (p >= 0) {
            st->page = (int16_t)p;
        }
    }
    st->chapter_ended =
        ((int64_t)media_ms >= (int64_t)ch->end_ms) ? 1 : 0;
    return 0;
}

uint32_t ra_state_update(ra_state_t *st, const char *audio_id, int32_t media_ms,
                         int playing)
{
    uint32_t change = RA_CHANGE_NONE;
    ra_chapter_t *ch;
    int audio_ok_now;

    if (st == NULL || st->chapter == NULL) {
        return RA_CHANGE_NONE;
    }
    ch = st->chapter;
    st->has_audio = 1;
    audio_ok_now = (audio_id != NULL && strcmp(audio_id, ch->audio_id) == 0);

    if (!audio_ok_now) {
        /*
         * Wrong or missing audio. Never highlight another chapter's cues and
         * never adopt its clock as this chapter's playhead. The page is left
         * alone; only follow/highlight are dropped.
         */
        if (st->audio_ok) {
            st->audio_ok = 0;
            change |= RA_CHANGE_AUDIO;
        }
        if (st->follow) {
            st->follow = 0;
            change |= RA_CHANGE_FOLLOW;
        }
        if (st->active_cue != -1) {
            st->active_cue = -1;
            change |= RA_CHANGE_CUE;
        }
        if (st->active_sentence != -1) {
            st->active_sentence = -1;
            change |= RA_CHANGE_HIGHLIGHT;
        }
        st->playing = playing ? 1 : 0;
        return change;
    }

    if (!st->audio_ok) {
        /* Re-matched audio re-enables observation, not following. */
        st->audio_ok = 1;
        change |= RA_CHANGE_AUDIO;
    }
    st->playing = playing ? 1 : 0;
    st->media_ms = media_ms;

    {
        int new_cue = ra_cue_at(ch, media_ms);
        int new_sentence = ra_sentence_for_cue(ch, new_cue);
        int ended;

        if (new_cue != (int)st->active_cue) {
            st->active_cue = (int16_t)new_cue;
            change |= RA_CHANGE_CUE;
        }
        if (new_sentence != (int)st->active_sentence) {
            st->active_sentence = (int16_t)new_sentence;
            change |= RA_CHANGE_HIGHLIGHT;
        }
        if (st->follow && new_sentence >= 0) {
            int p = ra_chapter_page_at(ch, new_sentence, media_ms);
            if (p >= 0 && p != (int)st->page) {
                st->page = (int16_t)p;
                change |= RA_CHANGE_PAGE;
            }
        }
        /* Gaps / unmatched / ended: page is intentionally left alone. */

        ended = ((int64_t)media_ms >= (int64_t)ch->end_ms) ? 1 : 0;
        if (ended != (int)st->chapter_ended) {
            st->chapter_ended = (uint8_t)ended;
            change |= RA_CHANGE_ENDED;
        }
    }
    return change;
}

uint32_t ra_state_browse(ra_state_t *st, int delta)
{
    uint32_t change;
    int pages;
    int64_t want;

    if (st == NULL || st->chapter == NULL) {
        return RA_CHANGE_NONE;
    }
    pages = st->chapter->page_count;
    if (pages <= 0) {
        return RA_CHANGE_NONE;
    }
    want = (int64_t)st->page + (int64_t)delta;
    if (want < 0) {
        want = 0;
    }
    if (want > (int64_t)(pages - 1)) {
        want = (int64_t)(pages - 1);
    }
    if ((int)want == (int)st->page) {
        return RA_CHANGE_NONE;
    }
    change = RA_CHANGE_PAGE;
    st->page = (int16_t)want;
    if (st->follow) {
        st->follow = 0;
        change |= RA_CHANGE_FOLLOW;
    }
    return change;
}

uint32_t ra_state_goto_page(ra_state_t *st, int page)
{
    uint32_t change;
    int pages;

    if (st == NULL || st->chapter == NULL) {
        return RA_CHANGE_NONE;
    }
    pages = st->chapter->page_count;
    if (pages <= 0 || page < 0 || page >= pages) {
        return RA_CHANGE_NONE;
    }
    if (page == (int)st->page) {
        return RA_CHANGE_NONE;
    }
    change = RA_CHANGE_PAGE;
    st->page = (int16_t)page;
    if (st->follow) {
        st->follow = 0;
        change |= RA_CHANGE_FOLLOW;
    }
    return change;
}

uint32_t ra_state_follow_now(ra_state_t *st)
{
    uint32_t change = RA_CHANGE_NONE;

    if (st == NULL || st->chapter == NULL) {
        return RA_CHANGE_NONE;
    }
    if (st->active_sentence >= 0) {
        int p = ra_chapter_page_at(st->chapter, st->active_sentence,
                                   st->media_ms);
        if (p >= 0 && p != (int)st->page) {
            st->page = (int16_t)p;
            change |= RA_CHANGE_PAGE;
        }
    }
    if (!st->follow) {
        st->follow = 1;
        change |= RA_CHANGE_FOLLOW;
    }
    return change;
}

int ra_state_tap_sentence(ra_state_t *st, int sentence, int32_t *out_target_ms)
{
    ra_chapter_t *ch;
    ra_cue_t *cue;
    int cue_idx;
    int p;

    if (st == NULL || st->chapter == NULL) {
        return 0;
    }
    ch = st->chapter;
    if (sentence < 0 || sentence >= ch->sentence_count) {
        return 0;
    }
    cue_idx = ch->sentence_cue[sentence];
    if (cue_idx < 0 || cue_idx >= ch->cue_count) {
        return 0;
    }
    cue = &ch->cues[cue_idx];
    if (cue->kind != RA_CUE_TEXT || (int)cue->sentence != sentence) {
        return 0;
    }
    if (out_target_ms != NULL) {
        *out_target_ms = (int32_t)cue->start_ms;
    }

    /* Request only: state highlight waits for the authoritative readback. */
    st->follow = 1;
    p = ra_chapter_page_for_sentence(ch, sentence);
    if (p >= 0) {
        st->page = (int16_t)p;
    }
    return 1;
}

int ra_state_rewind_15(ra_state_t *st, int32_t *out_target_ms)
{
    int64_t target;

    if (st == NULL || st->chapter == NULL) {
        return 0;
    }
    target = (int64_t)st->media_ms - 15000;
    if (target < 0) {
        target = 0;
    }
    if (out_target_ms != NULL) {
        *out_target_ms = (int32_t)target;
    }
    st->follow = 1;
    return 1;
}

int ra_state_position(const ra_state_t *st, ra_position_t *out)
{
    const ra_chapter_t *ch;
    int sentence;

    if (st == NULL || st->chapter == NULL || out == NULL) {
        return RA_ERR_ARG;
    }
    ch = st->chapter;
    memset(out, 0, sizeof(*out));
    memcpy(out->chapter_id, ch->id, strlen(ch->id) + 1);
    out->media_ms = st->media_ms;
    sentence = st->active_sentence;
    if (sentence >= 0 && sentence < ch->sentence_count &&
        sentence < RA_MAX_SENTENCES) {
        memcpy(out->text_id, ch->text_id[sentence],
               strlen(ch->text_id[sentence]) + 1);
        out->has_text = 1;
    } else {
        out->text_id[0] = '\0';
        out->has_text = 0;
    }
    return 0;
}

const char *ra_state_active_text_id(const ra_state_t *st)
{
    if (st == NULL || st->chapter == NULL || st->active_sentence < 0) {
        return "";
    }
    if (st->active_sentence >= st->chapter->sentence_count ||
        st->active_sentence >= RA_MAX_SENTENCES) {
        return "";
    }
    return st->chapter->text_id[st->active_sentence];
}

/* ---- Balanced line breaks (Good Rag) ----------------------------------- */
/* Costs from good-rag 0.4.2 (MIT, Jean Chen, https://goodrag.design), the
 * "natural" level of its paragraph solver, in units of (0.1 % of the
 * measure)^2: a gap of d tenths of a percent costs d^2, plus 3 (d - 40)^2
 * past 4 %. See docs/research/good-rag.md. */
enum { RAG_BOND_NONE, RAG_BOND_MEDIUM, RAG_BOND_NAME, RAG_BOND_PREP, RAG_BOND_STRONG };
static const int32_t rag_bond_cost[] = { 0, 400, 1000, 1400, 2500 };
#define RAG_DENT        3
#define RAG_LONELY      200000000   /* a one-word last line: never */
#define RAG_STUB        6000        /* a last line under a quarter of the measure */
#define RAG_OVER        40000       /* a lone word wider than the edge (still fits max_w) */
#define RAG_EDGE_STEP   150         /* per (edge inset in %)^2 */

static const char *const rag_strong[] = { "a", "an", "the", "my", "your", "his", "her", "its", "our", "their",
    "this", "these", "those", "every", "each", "no", "mr", "mrs", "ms", "dr", "st", "mt", "vs", "p", "pp", "fig", NULL };
static const char *const rag_prep[] = { "of", "to", "in", "on", "at", "by", "for", "with", "from", "into", "onto",
    "upon", "about", "over", "under", "than", "via", "per", "like", NULL };
static const char *const rag_medium[] = { "and", "or", "but", "nor", "as", "if", "so", "i", "we", "you", "he", "she",
    "it", "they", "is", "am", "are", "was", "were", "be", "been", "not", "very", "more", "most", "such", NULL };
static const char *const rag_abbrev[] = { "mr.", "mrs.", "ms.", "dr.", "st.", "mt.", "no.", "p.", "pp.", "fig.", NULL };

/* Opening quote or bracket at s (ASCII or curly), its byte length or 0. */
static int rag_open_at(const char *s, const char *e)
{
    if(s < e && (*s == '(' || *s == '[' || *s == '"' || *s == '\'')) return 1;
    if(e - s >= 3 && (uint8_t)s[0] == 0xE2 && (uint8_t)s[1] == 0x80 && ((uint8_t)s[2] == 0x98 || (uint8_t)s[2] == 0x9C)) return 3;
    return 0;
}

/* Closing quote or bracket ending at e, its byte length or 0. */
static int rag_close_at(const char *s, const char *e)
{
    if(e > s && (e[-1] == ')' || e[-1] == ']' || e[-1] == '"' || e[-1] == '\'')) return 1;
    if(e - s >= 3 && (uint8_t)e[-3] == 0xE2 && (uint8_t)e[-2] == 0x80 && ((uint8_t)e[-1] == 0x99 || (uint8_t)e[-1] == 0x9D)) return 3;
    return 0;
}

static int rag_in(const char *s, const char *e, const char *const *list)
{
    size_t n = (size_t)(e - s);
    for(; *list; list++) {
        size_t k = 0;
        while(k < n && (*list)[k] && ((s[k] >= 'A' && s[k] <= 'Z') ? s[k] + 32 : s[k]) == (*list)[k]) k++;
        if(k == n && (*list)[k] == 0) return 1;
    }
    return 0;
}

static int rag_is_cap(const char *s, const char *e)
{
    int k;
    while((k = rag_open_at(s, e)) > 0) s += k;
    return s < e && *s >= 'A' && *s <= 'Z';
}

static int rag_ends_sentence(const char *s, const char *e)
{
    int k;
    while((k = rag_close_at(s, e)) > 0) e -= k;
    return e > s && (e[-1] == '.' || e[-1] == '!' || e[-1] == '?');
}

static int rag_is_number(const char *s, const char *e)
{
    if(s < e && (*s == '(' || *s == '$')) s++;
    if(s >= e || *s < '0' || *s > '9') return 0;
    for(; s < e; s++)
        if(!((*s >= '0' && *s <= '9') || *s == '.' || *s == ',' || *s == ':' || *s == '/' || *s == '%')) return 0;
    return 1;
}

/* Good Rag's breakPenalty class for a break between word w and the next. */
static int rag_bond(const char *ws, const char *we, const char *ns, const char *ne, const char *ps, const char *pe)
{
    const char *cs = ws, *ce = we;
    int k;
    if(ns < ne && (*ns == '-' || (ne - ns >= 3 && (uint8_t)ns[0] == 0xE2 && (uint8_t)ns[1] == 0x80 &&
                                   ((uint8_t)ns[2] == 0x93 || (uint8_t)ns[2] == 0x94))))
        return RAG_BOND_STRONG;                                   /* never start a line with a dash */
    while((k = rag_open_at(cs, ce)) > 0) cs += k;
    while((k = rag_close_at(cs, ce)) > 0) ce -= k;
    int punct = ce > cs && (ce[-1] == ',' || ce[-1] == ';' || ce[-1] == ':' || ce[-1] == '.' || ce[-1] == '!' || ce[-1] == '?');
    if(!punct && rag_in(cs, ce, rag_strong)) return RAG_BOND_STRONG;
    if(rag_in(cs, ce, rag_abbrev)) return RAG_BOND_STRONG;
    if(!punct && rag_is_number(ws, we)) return RAG_BOND_STRONG;
    if(we - ws == 1 && (((*ws | 32) >= 'a' && (*ws | 32) <= 'z') || *ws == '&')) return RAG_BOND_STRONG;
    if(!punct && rag_in(cs, ce, rag_prep)) return RAG_BOND_PREP;
    if(!punct && rag_in(cs, ce, rag_medium)) return RAG_BOND_MEDIUM;
    if(rag_ends_sentence(ws, we) || punct) return RAG_BOND_NONE;
    if(ps && rag_is_cap(ws, we) && rag_is_cap(ns, ne) && !rag_ends_sentence(ps, pe)) return RAG_BOND_NAME;
    return RAG_BOND_NONE;
}

int ra_rag_breaks(const char *text, int32_t max_w, int lines,
                  ra_text_width_fn width, void *ctx, uint16_t *out)
{
    static uint16_t ws[RA_RAG_MAX_WORDS], we[RA_RAG_MAX_WORDS];
    static int32_t pw[RA_RAG_MAX_WORDS + 1], bond[RA_RAG_MAX_WORDS];
    static int32_t cost[2][RA_RAG_MAX_WORDS + 1];
    static uint8_t back[RA_RAG_MAX_LINES + 1][RA_RAG_MAX_WORDS + 1];
    static uint8_t best_end[RA_RAG_MAX_LINES + 1];
    if(!text || !width || !out || max_w <= 0 || lines < 1) return -1;
    if(lines == 1) return 0;
    if(lines > RA_RAG_MAX_LINES) return -1;
    /* Words: runs between single spaces; any other whitespace keeps LVGL. */
    int n = 0;
    uint32_t i = 0;
    if(text[0] == ' ' || text[0] == 0) return -1;
    while(text[i]) {
        if(n >= RA_RAG_MAX_WORDS || i > 0xFFF0) return -1;
        ws[n] = (uint16_t)i;
        while(text[i] && text[i] != ' ') {
            if(text[i] == '\n' || text[i] == '\r' || text[i] == '\t') return -1;
            i++;
        }
        we[n++] = (uint16_t)i;
        if(text[i] == ' ') {
            i++;
            if(text[i] == ' ' || text[i] == 0) return -1;
        }
    }
    if(n < lines) return -1;
    int32_t sp = width(" ", 1, ctx);
    pw[0] = 0;
    for(int k = 0; k < n; k++) {
        int32_t w = width(text + ws[k], (uint32_t)(we[k] - ws[k]), ctx);
        if(w > max_w) return -1;
        pw[k + 1] = pw[k] + w;
        bond[k] = k + 1 < n ? rag_bond_cost[rag_bond(text + ws[k], text + we[k], text + ws[k + 1], text + we[k + 1],
                                                     k ? text + ws[k - 1] : NULL, k ? text + we[k - 1] : NULL)] : 0;
    }
    /* int32 holds every sum: at most 48 lines of 3.8e6 plus RAG_LONELY. */
    int64_t best = -1;
    /* (edge - L) * 1000 / max_w by multiply and shift (no divide on the ARM9). */
    uint32_t inv = (uint32_t)((1000u << 16) / (uint32_t)max_w);
    for(int e = 0; e <= 10; e++) {
        int32_t edge = max_w - max_w * e / 100;
        /* Line j can only end between the latest start the rest still fits
         * after (packing the end) and the farthest first fit reaches. */
        static int16_t lo[RA_RAG_MAX_LINES + 1], hi[RA_RAG_MAX_LINES + 1];
        hi[0] = 0;
        for(int j = 1; j <= lines; j++) {
            int b = hi[j - 1] + 1;
            if(b > n) b = n;
            while(b < n && pw[b + 1] - pw[hi[j - 1]] + (b - hi[j - 1]) * sp <= edge) b++;
            hi[j] = (int16_t)b;
        }
        lo[lines] = (int16_t)n;
        for(int j = lines - 1; j >= 0; j--) {
            int a = lo[j + 1] - 1;
            if(a < 0) a = 0;
            while(a > 0 && pw[lo[j + 1]] - pw[a - 1] + (lo[j + 1] - a) * sp <= edge) a--;
            lo[j] = (int16_t)a;
        }
        if(hi[lines] < n || lo[0] > 0) break;   /* a narrower edge fits no better */
        int32_t *prev = cost[0], *cur = cost[1];
        for(int b = 0; b <= n; b++) prev[b] = -1;
        prev[0] = 0;
        for(int j = 1; j <= lines; j++) {
            int last_line = j == lines;
            int bmin = lo[j] > j ? lo[j] : j, bmax = last_line ? n : n - (lines - j);
            if(hi[j] < bmax) bmax = hi[j];
            for(int b = 0; b <= n; b++) cur[b] = -1;
            for(int b = last_line ? n : bmin; b <= bmax; b++) {
                int a0 = b - 1 < hi[j - 1] ? b - 1 : hi[j - 1];
                for(int a = a0; a >= j - 1 && a >= lo[j - 1]; a--) {
                    int32_t L = pw[b] - pw[a] + (b - a - 1) * sp;
                    int32_t c;
                    if(L > edge) {
                        if(b - a > 1 || L > max_w) break;            /* longer lines only grow */
                        c = RAG_OVER;
                    }
                    else c = 0;
                    if(prev[a] < 0) continue;
                    if(b < n) {
                        int32_t q = L > edge ? 0 : (int32_t)(((uint32_t)(edge - L) * inv) >> 16);
                        int32_t o = q > 40 ? q - 40 : 0;
                        c += q * q + RAG_DENT * o * o + bond[b - 1];
                    }
                    else if(n > 3) {
                        if(b - a == 1) c += RAG_LONELY;
                        if(L * 4 < max_w) c += RAG_STUB;
                    }
                    c += prev[a];
                    if(cur[b] < 0 || c < cur[b]) {
                        cur[b] = c;
                        back[j][b] = (uint8_t)(b - a);
                    }
                }
            }
            int32_t *t = prev;
            prev = cur;
            cur = t;
        }
        if(prev[n] < 0) break;                  /* a narrower edge fits no better */
        int64_t total = prev[n] + (int64_t)RAG_EDGE_STEP * e * e;
        if(best < 0 || total < best) {
            best = total;
            int b = n;
            for(int j = lines; j >= 1; j--) {
                best_end[j] = (uint8_t)b;
                b -= back[j][b];
            }
        }
    }
    if(best < 0) return -1;
    /* A line near max_w is measured again as one string (kerning around
     * its spaces): the label must agree. */
    int a = 0;
    for(int j = 1; j <= lines; j++) {
        int b = best_end[j];
        int32_t L = pw[b] - pw[a] + (b - a - 1) * sp;
        if(L > max_w - 4 && width(text + ws[a], (uint32_t)(we[b - 1] - ws[a]), ctx) > max_w) return -1;
        if(j < lines) out[j - 1] = we[b - 1];
        a = b;
    }
    return lines - 1;
}
