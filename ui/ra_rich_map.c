/* ra_rich_map.c — F5 rich text sidecar of one chapter (no LVGL). */
#include "ra_rich_map.h"
#include <string.h>

/* The device's freestanding string.h has no memchr or strrchr. */
static void *rr_memchr(const void *p, int c, size_t n)
{
    const unsigned char *s = p;
    for(size_t i = 0; i < n; i++)
        if(s[i] == (unsigned char)c) return (void *)(s + i);
    return NULL;
}

static const char *rr_strrchr(const char *s, int c)
{
    const char *last = NULL;
    for(; *s; s++)
        if(*s == (char)c) last = s;
    return c == 0 ? s : last;
}

void ra_rich_map_reset(ra_rich_map_t *m)
{
    if(m == NULL) return;
    m->rows = m->notes = 0;
    memset(m->row_of, 0, sizeof m->row_of);
    memset(m->cell_w, 0, sizeof m->cell_w);
    memset(m->cell_grp, 0, sizeof m->cell_grp);
    m->list_hang = 0;
    m->buf[0] = m->nbuf[0] = 0;
}

static int hex8(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    for(int i = 0; i < 8; i++) {
        char c = s[i];
        uint32_t d;
        if(c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if(c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
        else return 0;
        v = v << 4 | d;
    }
    *out = v;
    return 1;
}

/* Copy src into dst (cap), turn LF into NUL and return the copied length. */
static int take(char *dst, int cap, const char *src, int len)
{
    if(len < 0) len = (int)strlen(src);
    if(len > cap - 1) {
        /* Keep whole lines only. */
        len = cap - 1;
        while(len > 0 && src[len - 1] != '\n') len--;
    }
    memcpy(dst, src, (size_t)len);
    dst[len] = 0;
    for(int i = 0; i < len; i++) if(dst[i] == '\n' || dst[i] == '\r') dst[i] = 0;
    return len;
}

int ra_rich_map_load(ra_rich_map_t *m, const char *rich, int len)
{
    if(m == NULL || rich == NULL) return 0;
    m->rows = 0;
    memset(m->row_of, 0, sizeof m->row_of);
    memset(m->cell_w, 0, sizeof m->cell_w);
    memset(m->cell_grp, 0, sizeof m->cell_grp);
    m->list_hang = 0;
    int n = take(m->buf, RA_RICH_BUF_CAP, rich, len);
    for(int i = 0; i < n && m->rows < RA_RICH_MAX_ROWS;) {
        char *line = m->buf + i;
        int l = (int)strlen(line);
        int next = i + l + 1;
        char *tab = rr_memchr(line, '\t', (size_t)l);
        char *dash = tab ? rr_memchr(line, '-', (size_t)(tab - line)) : NULL;
        uint32_t key;
        if(tab && dash && tab - dash == 9 && hex8(dash + 1, &key) && tab + 1 - m->buf < 0xffff) {
            m->key[m->rows] = key;
            m->at[m->rows] = (uint16_t)(tab + 1 - m->buf);
            m->rows++;
        }
        i = next;
    }
    return m->rows;
}

int ra_rich_map_load_notes(ra_rich_map_t *m, const char *notes, int len)
{
    if(m == NULL || notes == NULL) return 0;
    m->notes = 0;
    int n = take(m->nbuf, RA_RICH_NOTES_CAP, notes, len);
    for(int i = 0; i < n && m->notes < RA_RICH_MAX_NOTES;) {
        char *line = m->nbuf + i;
        int l = (int)strlen(line);
        char *tab = rr_memchr(line, '\t', (size_t)l);
        if(tab && rr_memchr(tab + 1, '\t', (size_t)(l - (tab + 1 - line))) && tab + 1 - m->nbuf < 0xffff)
            m->note_at[m->notes++] = (uint16_t)(tab + 1 - m->nbuf);
        i += l + 1;
    }
    return m->notes;
}

void ra_rich_map_bind(ra_rich_map_t *m, const char *chapter_id, const char *line, int s)
{
    if(m == NULL || m->rows == 0 || s < 0 || s >= RA_MAX_SENTENCES) return;
    char tid[RA_TEXT_ID_CAP];
    if(ra_make_text_id(chapter_id, line, tid) != 0) return;
    const char *dash = rr_strrchr(tid, '-');
    uint32_t key;
    if(dash == NULL || !hex8(dash + 1, &key)) return;
    for(int r = 0; r < m->rows; r++)
        if(m->key[r] == key) { m->row_of[s] = (uint16_t)(r + 1); return; }
}

int ra_rich_has(const ra_rich_map_t *m, int s)
{
    return m != NULL && s >= 0 && s < RA_MAX_SENTENCES && m->row_of[s] != 0;
}

/* Field k (0 block, 1 runs, 2 notes) of sentence s: start and length. */
static const char *field(const ra_rich_map_t *m, int s, int k, int *len)
{
    *len = 0;
    if(!ra_rich_has(m, s)) return NULL;
    const char *p = m->buf + m->at[m->row_of[s] - 1];
    for(int i = 0; i < k; i++) {
        const char *t = strchr(p, '\t');
        if(t == NULL) return NULL;
        p = t + 1;
    }
    const char *e = strchr(p, '\t');
    *len = e ? (int)(e - p) : (int)strlen(p);
    return p;
}

static int num(const char **p, const char *end, int *out)
{
    int v = 0, any = 0;
    while(*p < end && **p >= '0' && **p <= '9') { v = v * 10 + (**p - '0'); (*p)++; any = 1; if(v > 65535) return 0; }
    *out = v;
    return any;
}

int ra_rich_block(const ra_rich_map_t *m, int s, ra_rich_block_t *out)
{
    memset(out, 0, sizeof *out);
    int len;
    const char *p = field(m, s, 0, &len);
    if(p == NULL || len == 0) return 0;
    const char *end = p + len;
    while(p < end) {
        const char *e = rr_memchr(p, ';', (size_t)(end - p));
        if(e == NULL) e = end;
        int v = 0;
        if(e - p >= 3 && p[0] == 'h' && p[1] == '=') {
            const char *q = p + 2;
            if(num(&q, e, &v)) out->heading = (uint8_t)(v < 1 ? 1 : v > 3 ? 3 : v);
        }
        else if(e - p == 1 && p[0] == 'q') out->quote = 1;
        else if(e - p >= 4 && !strncmp(p, "li=", 3)) {
            const char *q = p + 3;
            if(num(&q, e, &v)) out->list_depth = (uint8_t)(v < 1 ? 1 : v > 3 ? 3 : v);
            if(q < e && *q == ':') {
                q++;
                int ml = (int)(e - q);
                if(ml > (int)sizeof out->marker - 1) ml = 0;
                memcpy(out->marker, q, (size_t)ml);
                out->marker[ml] = 0;
            }
        }
        else if(e - p >= 4 && !strncmp(p, "td=", 3)) {
            const char *q = p + 3;
            int row = 0, col = 0;
            if(num(&q, e, &row) && q < e && *q == ':' && (q++, num(&q, e, &col))) {
                out->cell = (uint8_t)(1 + (col > 7 ? 7 : col));
                out->cell_row0 = col == 0;
                out->cell_tr = (uint16_t)row;
            }
        }
        p = e + 1;
    }
    return out->heading || out->quote || out->list_depth || out->cell;
}

int ra_rich_runs(const ra_rich_map_t *m, int s, ra_rich_run_t *out, int cap)
{
    int len, n = 0;
    const char *p = field(m, s, 1, &len);
    if(p == NULL) return 0;
    const char *end = p + len;
    while(p < end && n < cap) {
        int a, b;
        if(!num(&p, end, &a) || p >= end || *p++ != '-' || !num(&p, end, &b) || p >= end || *p++ != ':') break;
        uint8_t f = 0;
        while(p < end && *p != ',') {
            switch(*p++) {
            case 'i': f |= RA_RICH_ITALIC; break;
            case 'b': f |= RA_RICH_BOLD; break;
            case 'c': f |= RA_RICH_SMALLCAPS; break;
            case 'p': f |= RA_RICH_SUP; break;
            case 'u': f |= RA_RICH_SUB; break;
            default: break;
            }
        }
        if(p < end) p++;
        if(b > a && f) out[n++] = (ra_rich_run_t){ .a = (uint16_t)a, .b = (uint16_t)b, .flags = f };
    }
    return n;
}

int ra_rich_refs(const ra_rich_map_t *m, int s, ra_rich_ref_t *out, int cap)
{
    int len, n = 0;
    const char *p = field(m, s, 2, &len);
    if(p == NULL) return 0;
    const char *end = p + len;
    while(p < end && n < cap) {
        int at, k;
        if(!num(&p, end, &at) || p >= end || *p++ != ':' || !num(&p, end, &k)) break;
        if(p < end && *p == ',') p++;
        if(k >= 1 && k <= m->notes) out[n++] = (ra_rich_ref_t){ .at = (uint16_t)at, .note = (uint16_t)k };
    }
    return n;
}

int ra_rich_note(const ra_rich_map_t *m, int k, const char **label, const char **text)
{
    if(m == NULL || k < 1 || k > m->notes) return 0;
    const char *l = m->nbuf + m->note_at[k - 1];
    const char *t = strchr(l, '\t');
    if(t == NULL) return 0;
    if(label) *label = l;      /* up to the tab */
    if(text) *text = t + 1;
    return 1;
}

int ra_rich_path_for_text(const char *text_rel, const char *ext, char *out, int cap)
{
    if(text_rel == NULL || ext == NULL) return 0;
    const char *dot = rr_strrchr(text_rel, '.');
    int base = dot ? (int)(dot - text_rel) : (int)strlen(text_rel);
    int el = (int)strlen(ext);
    if(base + el + 1 > cap) return 0;
    memcpy(out, text_rel, (size_t)base);
    memcpy(out + base, ext, (size_t)el + 1);
    return 1;
}
