/*
 * ra_search_idx.c — search.idx reader (see ra_search_idx.h).
 */
#include "ra_search_idx.h"

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rd16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

int ra_sx_open(ra_sx_t *x, const void *buf, uint32_t len)
{
    if(x == 0) return -1;
    const uint8_t *b = buf;
    x->buf = 0;
    if(b == 0 || len < 32 || b[0] != 'R' || b[1] != 'A' || b[2] != 'S' || b[3] != 'X') return -1;
    if(rd16(b + 4) != 1) return -2;
    x->chapters = rd16(b + 6);
    x->words = rd32(b + 8);
    x->lines = rd32(b + 12);
    x->off_ch = rd32(b + 16);
    x->off_blocks = rd32(b + 20);
    x->off_words = rd32(b + 24);
    x->off_post = rd32(b + 28);
    x->blocks = (x->words + RA_SX_BLOCK - 1) / RA_SX_BLOCK;
    if(x->off_ch != 32 || x->off_blocks != x->off_ch + 4u * (x->chapters + 1u) ||
       x->off_words != x->off_blocks + 8u * x->blocks || x->off_post < x->off_words || x->off_post > len)
        return -3;
    if(rd32(b + x->off_ch + 4u * x->chapters) != x->lines) return -4;
    x->buf = b;
    x->len = len;
    return 0;
}

uint32_t ra_sx_bitmap_bytes(const ra_sx_t *x)
{
    return (x && x->buf) ? (x->lines + 7u) / 8u : 0;
}

/* Varint at *p (bounded by end); 0 past the end (sets *p = end). */
static uint32_t varint(const uint8_t **p, const uint8_t *end)
{
    uint32_t v = 0;
    int shift = 0;
    while(*p < end && shift < 32) {
        uint8_t c = *(*p)++;
        v |= (uint32_t)(c & 0x7f) << shift;
        if(!(c & 0x80)) return v;
        shift += 7;
    }
    *p = end;
    return 0;
}

/* Decode the first word of block k into out (NUL-terminated). */
static int block_first(const ra_sx_t *x, uint32_t k, char *out)
{
    const uint8_t *bt = x->buf + x->off_blocks + 8u * k;
    const uint8_t *w = x->buf + x->off_words + rd32(bt);
    const uint8_t *end = x->buf + x->off_post;
    if(w >= end) return -1;
    w++;                                    /* shared = 0 */
    int n = 0;
    while(w < end && *w && n < RA_SX_WORD_MAX) out[n++] = (char)*w++;
    out[n] = 0;
    return 0;
}

/* -1 / 0 / 1 like strcmp, but only the first plen bytes of prefix decide a
 * "starts with" (returns 0 when word starts with prefix). */
static int cmp_prefix(const char *word, const char *prefix, int plen)
{
    for(int i = 0; i < plen; i++) {
        unsigned char a = (unsigned char)word[i], b = (unsigned char)prefix[i];
        if(a != b) return a < b ? -1 : 1;      /* a word that ends early is smaller */
    }
    return 0;
}

/* OR the lines of every word that starts with prefix[0..plen) into bits. */
static int merge_prefix(const ra_sx_t *x, const char *prefix, int plen, uint8_t *bits, ra_sx_stats_t *st)
{
    if(x->blocks == 0) return 0;
    /* Last block whose first word is < prefix (a word with the prefix may
     * start inside it); block 0 when none is. */
    uint32_t lo = 0, hi = x->blocks;
    char first[RA_SX_WORD_MAX + 1];
    while(hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        if(block_first(x, mid, first) != 0) return -1;
        if(cmp_prefix(first, prefix, plen) < 0) lo = mid;
        else hi = mid;
    }
    const uint8_t *end = x->buf + x->len;
    const uint8_t *wend = x->buf + x->off_post;
    uint32_t nbits = (x->lines + 7u) / 8u;
    for(uint32_t k = lo; k < x->blocks; k++) {
        const uint8_t *bt = x->buf + x->off_blocks + 8u * k;
        const uint8_t *w = x->buf + x->off_words + rd32(bt);
        const uint8_t *p = x->buf + x->off_post + rd32(bt + 4);
        if(w > wend || p > end) return -1;
        char word[RA_SX_WORD_MAX + 1];
        int wl = 0;
        uint32_t in_block = x->words - k * RA_SX_BLOCK;
        if(in_block > RA_SX_BLOCK) in_block = RA_SX_BLOCK;
        for(uint32_t j = 0; j < in_block; j++) {
            if(w >= wend) return -1;
            int shared = *w++;
            if(shared > wl) return -1;
            wl = shared;
            while(w < wend && *w) {
                if(wl < RA_SX_WORD_MAX) word[wl++] = (char)*w;
                w++;
            }
            w++;
            word[wl] = 0;
            if(st) st->words_scanned++;
            int c = cmp_prefix(word, prefix, plen);
            uint32_t h = varint(&p, end);
            uint32_t n = h >> 1;
            int take = c == 0;
            if(c > 0) return 0;                 /* past every word with the prefix */
            if(take && st) { st->words_matched++; st->postings += n; }
            if(h & 1) {
                if(p + nbits > end) return -1;
                if(take) for(uint32_t i = 0; i < nbits; i++) bits[i] |= p[i];
                p += nbits;
            }
            else {
                uint32_t id = 0;
                for(uint32_t i = 0; i < n; i++) {
                    id += varint(&p, end);
                    if(take && id < x->lines) bits[id >> 3] |= (uint8_t)(1u << (id & 7));
                }
            }
        }
    }
    return 0;
}

int ra_sx_query(const ra_sx_t *x, const char *q, uint8_t *work, uint32_t work_bytes,
                uint32_t *hits, int cap, ra_sx_stats_t *stats)
{
    if(stats) { stats->words_scanned = stats->words_matched = stats->postings = 0; stats->terms = 0; }
    if(x == 0 || x->buf == 0 || q == 0 || work == 0) return -1;
    uint32_t nb = (x->lines + 7u) / 8u;
    if(work_bytes < 2u * nb) return -1;
    uint8_t *acc = work, *cur = work + nb;
    int terms = 0;
    const char *s = q;
    while(*s) {
        while(*s == ' ') s++;
        const char *t = s;
        while(*s && *s != ' ') s++;
        int tl = (int)(s - t);
        if(tl < 2) continue;
        if(tl > RA_SX_WORD_MAX) tl = RA_SX_WORD_MAX;
        uint8_t *dst = terms == 0 ? acc : cur;
        for(uint32_t i = 0; i < nb; i++) dst[i] = 0;
        if(merge_prefix(x, t, tl, dst, stats) != 0) return -2;
        if(terms > 0) for(uint32_t i = 0; i < nb; i++) acc[i] &= cur[i];
        terms++;
    }
    if(stats) stats->terms = terms;
    if(terms == 0) return 0;
    int total = 0;
    for(uint32_t i = 0; i < nb; i++) {
        uint8_t v = acc[i];
        while(v) {
            int b = 0;
            while(!(v & (1u << b))) b++;
            v &= (uint8_t)~(1u << b);
            uint32_t id = i * 8u + (uint32_t)b;
            if(id >= x->lines) break;
            if(hits && total < cap) hits[total] = id;
            total++;
        }
    }
    return total;
}

int ra_sx_locate(const ra_sx_t *x, uint32_t id, int *chapter, int *line)
{
    if(x == 0 || x->buf == 0 || id >= x->lines) return -1;
    uint32_t lo = 0, hi = x->chapters;           /* base[lo] <= id < base[hi] */
    while(hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        if(rd32(x->buf + x->off_ch + 4u * mid) <= id) lo = mid;
        else hi = mid;
    }
    /* Skip empty chapters that share a base. */
    while(lo + 1 < x->chapters && rd32(x->buf + x->off_ch + 4u * (lo + 1)) <= id) lo++;
    if(chapter) *chapter = (int)lo;
    if(line) *line = (int)(id - rd32(x->buf + x->off_ch + 4u * lo));
    return 0;
}

int ra_sx_normalize(const char *in, char *out, int cap)
{
    int n = 0, space = 1;
    if(out == 0 || cap <= 0) return 0;
    for(const char *p = in; p && *p && n < cap - 1; p++) {
        char c = *p;
        if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) { out[n++] = c; space = 0; }
        else if(c == '\'') continue;
        else if(!space) { out[n++] = ' '; space = 1; }
    }
    out[n] = 0;
    return n;
}

static int is_alnum(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

int ra_sx_find(const char *text, const char *q)
{
    if(text == 0 || q == 0) return -1;
    while(*q == ' ') q++;
    int ql = 0;
    while(q[ql] && q[ql] != ' ') ql++;
    if(ql == 0) return -1;
    for(int i = 0; text[i]; i++) {
        if(i > 0 && is_alnum((unsigned char)text[i - 1])) continue;
        int k = 0;
        while(k < ql && text[i + k]) {
            char c = text[i + k];
            if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if(c != q[k]) break;
            k++;
        }
        if(k == ql) return i;
    }
    return -1;
}

static int is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

int ra_sx_line_of(const char *text, int line, char *out, int cap)
{
    if(text == 0 || out == 0 || cap <= 0 || line < 0) return -1;
    int k = 0;
    const char *p = text;
    while(*p) {
        const char *e = p;
        while(*e && *e != '\n') e++;
        const char *s = p, *t = e;
        while(s < t && is_blank(*s)) s++;
        while(t > s && is_blank(t[-1])) t--;
        if(t > s) {
            if(k == line) {
                int n = (int)(t - s);
                if(n > cap - 1) {
                    n = cap - 1;
                    while(n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
                }
                for(int i = 0; i < n; i++) out[i] = s[i];
                out[n] = 0;
                return 0;
            }
            k++;
        }
        p = *e ? e + 1 : e;
    }
    return -1;
}
