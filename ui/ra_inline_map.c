/*
 * ra_inline_map.c — the chapter table of inline images (see ra_inline_map.h).
 * Plain C, no LVGL and no libc: the device chapter loader and host tests
 * link it without the UI.
 */
#include "ra_inline_map.h"

/* ---- Chapter table -------------------------------------------------------- */

static int str_len(const char *s) { int n = 0; while(s[n]) n++; return n; }

static int str_eq(const char *a, const char *b)
{
    while(*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int parse_dec(const char *s, uint32_t max, uint32_t *out)
{
    uint32_t v = 0;
    if(!*s) return 0;
    for(; *s; s++) {
        if(*s < '0' || *s > '9') return 0;
        v = v * 10u + (uint32_t)(*s - '0');
        if(v > max) return 0;
    }
    *out = v;
    return 1;
}

static int safe_rel(const char *rel)
{
    if(!rel[0] || rel[0] == '/') return 0;
    for(const char *p = rel; *p; p++)
        if(p[0] == '.' && p[1] == '.' && (p == rel || p[-1] == '/') && (p[2] == '/' || p[2] == 0)) return 0;
    return 1;
}

void ra_inline_map_reset(ra_inline_map_t *m)
{
    if(!m) return;
    m->count = 0;
    for(int i = 0; i < RA_MAX_SENTENCES; i++) m->slot[i] = 0;
}

int ra_inline_map_add_row(ra_inline_map_t *m, char *line)
{
    if(!m || !line || m->count >= RA_INLINE_MAX) return 0;
    char *col[5];
    int nc = 0;
    col[nc++] = line;
    for(char *q = line; *q && nc < 5; q++)
        if(*q == '\t') { *q = 0; col[nc++] = q + 1; }
    if(nc != 5) return 0;
    for(char *q = col[4]; *q; q++) if(*q == '\t') return 0;   /* more than 5 columns */
    uint32_t w, h, bpp;
    if(str_len(col[0]) >= RA_TEXT_ID_CAP || str_len(col[1]) >= RA_INLINE_FILE_CAP || !safe_rel(col[1])) return 0;
    if(!parse_dec(col[2], RA_INLINE_COL_W, &w) || !parse_dec(col[3], RA_INLINE_MAX_H, &h) ||
       !parse_dec(col[4], 4, &bpp) || !w || !h || (bpp != 1 && bpp != 4)) return 0;
    ra_inline_img_t *im = &m->img[m->count];
    int i;
    for(i = 0; col[0][i]; i++) im->id[i] = col[0][i];
    im->id[i] = 0;
    for(i = 0; col[1][i]; i++) im->file[i] = col[1][i];
    im->file[i] = 0;
    im->w = (uint16_t)w;
    im->h = (uint16_t)h;
    im->bpp = (uint8_t)bpp;
    im->sentence = -1;
    m->count++;
    return 1;
}

int ra_inline_map_parse(ra_inline_map_t *m, char *buf)
{
    if(!m || !buf) return 0;
    char *p = buf;
    while(*p && m->count < RA_INLINE_MAX) {
        char *line = p, *end = p;
        while(*end && *end != '\n') end++;
        p = *end ? end + 1 : end;
        while(end > line && (end[-1] == '\r' || end[-1] == ' ')) end--;
        *end = 0;
        if(*line && *line != '#') ra_inline_map_add_row(m, line);
    }
    return m->count;
}

int ra_inline_map_find(const ra_inline_map_t *m, const char *chapter_id, const char *line)
{
    if(!m || !m->count || !line) return -1;
    const char *pre = "[Image ";
    for(int i = 0; pre[i]; i++) if(line[i] != pre[i]) return -1;
    char tid[RA_TEXT_ID_CAP];
    if(ra_make_text_id(chapter_id, line, tid) != 0) return -1;
    for(int k = 0; k < m->count; k++)
        if(str_eq(m->img[k].id, tid)) return k;
    return -1;
}

void ra_inline_map_bind(ra_inline_map_t *m, int k, int s)
{
    if(!m || k < 0 || k >= m->count || s < 0 || s >= RA_MAX_SENTENCES) return;
    m->slot[s] = (uint8_t)(k + 1);
    m->img[k].sentence = (int16_t)s;
}

int ra_inline_slot(const ra_inline_map_t *m, int s)
{
    if(!m || s < 0 || s >= RA_MAX_SENTENCES || !m->slot[s]) return -1;
    int k = m->slot[s] - 1;
    return k < m->count ? k : -1;
}

int ra_inline_row_h(const ra_inline_map_t *m, int s)
{
    int k = ra_inline_slot(m, s);
    return k < 0 ? 0 : (int)m->img[k].h + 2 * RA_INLINE_PAD_V;
}

int ra_inline_path_for_text(const char *text_rel, char *out, int cap)
{
    if(!text_rel || !out || cap <= 0) return 0;
    int n = str_len(text_rel);
    if(n >= 4 && str_eq(text_rel + n - 4, ".txt")) n -= 4;
    if(n + 6 > cap) { out[0] = 0; return 0; }
    for(int i = 0; i < n; i++) out[i] = text_rel[i];
    const char *ext = ".imgs";
    for(int i = 0; i < 6; i++) out[n + i] = ext[i];
    return 1;
}

uint32_t ra_inline_packed_bytes(const ra_inline_img_t *im)
{
    if(!im) return 0;
    return (uint32_t)im->h * (((uint32_t)im->w * im->bpp + 7u) / 8u);
}

void ra_inline_unpack_a8(const ra_inline_img_t *im, const uint8_t *packed, uint8_t *a8)
{
    uint32_t stride = ((uint32_t)im->w * im->bpp + 7u) / 8u;
    for(uint32_t y = 0; y < im->h; y++) {
        const uint8_t *row = packed + y * stride;
        uint8_t *o = a8 + y * im->w;
        if(im->bpp == 4) {
            for(uint32_t x = 0; x < im->w; x++) {
                uint8_t q = (x & 1u) ? (row[x >> 1] & 0x0f) : (row[x >> 1] >> 4);
                o[x] = (uint8_t)(q * 17u);
            }
        }
        else {
            for(uint32_t x = 0; x < im->w; x++)
                o[x] = (row[x >> 3] & (0x80u >> (x & 7u))) ? 255u : 0u;
        }
    }
}

