/* ra_rich.c — F5 synthetic styles over the regular faces (see ra_rich.h). */
#include "ra_rich.h"
#include "ra_fonts.h"
#include "src/misc/lv_text_private.h"   /* lv_text_get_width */
#include <string.h>

#define PUA_BASE   0xF0000u
#define PLANE      0x3000u          /* codepoints below this can be styled */
#define CODES      9u               /* 1..7 italic/bold/smallcaps mixes, 8 sup, 9 sub */
#define GMAX       48               /* largest glyph box handled, px */

static uint32_t code_of(uint8_t f)
{
    if(f & RA_RICH_SUP) return 8;
    if(f & RA_RICH_SUB) return 9;
    return f & (RA_RICH_ITALIC | RA_RICH_BOLD | RA_RICH_SMALLCAPS);
}

static int is_break(uint32_t cp)
{
    return cp == ' ' || cp == ',' || cp == '.' || cp == ';' || cp == ':' || cp == '-' || cp == '_' ||
           cp == ')' || cp == ']' || cp == '}' || cp < 0x20 || cp == 0xA0;
}

uint32_t ra_rich_encode(uint32_t cp, uint8_t flags)
{
    uint32_t code = code_of(flags);
    if(code == 0 || cp >= PLANE) return cp;
    if(code < 8 && is_break(cp)) return cp;
    if(code >= 8 && (cp == ' ' || cp < 0x20)) return cp;
    if(code == RA_RICH_SMALLCAPS && !(cp >= 'a' && cp <= 'z')) return cp;   /* small caps alone: only a..z change */
    return PUA_BASE + (code - 1) * PLANE + cp;
}

static int decode(uint32_t letter, uint32_t *code, uint32_t *cp)
{
    if(letter < PUA_BASE || letter >= PUA_BASE + CODES * PLANE) return 0;
    uint32_t v = letter - PUA_BASE;
    *code = v / PLANE + 1;
    *cp = v % PLANE;
    return 1;
}

/* ---- Glyph geometry ------------------------------------------------------ */

typedef struct {
    int num, den;          /* scale */
    int raise;             /* added to ofs_y after scaling */
    int bold, italic;
    uint32_t src;          /* codepoint taken from the base face */
} xf_t;

static void xf_of(const lv_font_t *base, uint32_t code, uint32_t cp, xf_t *x)
{
    memset(x, 0, sizeof *x);
    x->num = x->den = 1;
    x->src = cp;
    int lh = base->line_height;
    if(code == 8 || code == 9) {
        x->num = 5; x->den = 8;
        x->raise = code == 8 ? lh / 3 : -(lh / 7);
        return;
    }
    x->italic = (code & RA_RICH_ITALIC) != 0;
    x->bold = (code & RA_RICH_BOLD) != 0;
    if((code & RA_RICH_SMALLCAPS) && cp >= 'a' && cp <= 'z') {
        x->src = cp - 'a' + 'A';
        x->num = 4; x->den = 5;
    }
}

static int scl(int v, const xf_t *x)
{
    if(x->num == x->den) return v;
    int s = v * x->num;
    return s >= 0 ? (s + x->den / 2) / x->den : -((-s + x->den / 2) / x->den);
}

/* Shear in 1/256 px for a row hb pixels above the baseline (1:5). */
static int shear256(int hb) { return hb * 256 / 5; }

static int floor256(int v) { return v >= 0 ? v / 256 : -((-v + 255) / 256); }

/* Output box of the glyph (from the base glyph g). */
static void geometry(const lv_font_glyph_dsc_t *g, const xf_t *x, lv_font_glyph_dsc_t *o)
{
    int bw = g->box_w ? scl(g->box_w, x) : 0, bh = g->box_h ? scl(g->box_h, x) : 0;
    if(g->box_w && bw < 1) bw = 1;
    if(g->box_h && bh < 1) bh = 1;
    int ox = scl(g->ofs_x, x), oy = scl(g->ofs_y, x) + x->raise;
    int adv = scl(g->adv_w, x);
    if(x->bold && bw) { bw += 1; adv += 1; }
    if(x->italic && bw && bh) {
        int lo = floor256(shear256(oy)), hi = floor256(shear256(oy + bh - 1)) + 1;
        ox += lo;
        bw += hi - lo;
    }
    o->box_w = (uint16_t)bw;
    o->box_h = (uint16_t)bh;
    o->ofs_x = (int16_t)ox;
    o->ofs_y = (int16_t)oy;
    o->adv_w = (uint16_t)adv;
}

/* ---- The wrapper font ---------------------------------------------------- */

typedef struct {
    lv_font_t font;
    const lv_font_t *base;
} wrap_t;

#define WRAPS 6
static wrap_t s_wrap[WRAPS];

static bool wrap_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *out, uint32_t letter, uint32_t next)
{
    uint32_t code, cp, ncode, ncp;
    if(!decode(letter, &code, &cp)) return false;      /* plain: the fallback (base) draws it */
    const lv_font_t *base = ((const wrap_t *)font)->base;
    xf_t x;
    xf_of(base, code, cp, &x);
    if(decode(next, &ncode, &ncp)) next = ncp;
    lv_font_glyph_dsc_t g;
    if(!lv_font_get_glyph_dsc(base, &g, x.src, next) || g.is_placeholder) return false;
    if(g.box_w > GMAX || g.box_h > GMAX) return false;
    memset(out, 0, sizeof *out);
    geometry(&g, &x, out);
    out->gid.index = letter;
    out->format = (out->box_w && out->box_h) ? LV_FONT_GLYPH_FORMAT_A8 : LV_FONT_GLYPH_FORMAT_NONE;
    return true;
}

static uint8_t s_src[GMAX * GMAX];
static uint8_t s_a[(GMAX + 2) * GMAX];
static uint8_t s_b[(GMAX + 2) * GMAX];

static const void *wrap_bitmap(lv_font_glyph_dsc_t *gd, lv_draw_buf_t *draw_buf)
{
    if(draw_buf == NULL || gd->resolved_font == NULL) return NULL;
    uint32_t code, cp;
    if(!decode(gd->gid.index, &code, &cp)) return NULL;
    const lv_font_t *base = ((const wrap_t *)gd->resolved_font)->base;
    xf_t x;
    xf_of(base, code, cp, &x);
    lv_font_glyph_dsc_t g;
    if(!lv_font_get_glyph_dsc(base, &g, x.src, 0) || g.box_w == 0 || g.box_h == 0 ||
       g.box_w > GMAX || g.box_h > GMAX) return NULL;
    /* The regular glyph as A8 into a private buffer. */
    lv_draw_buf_t tmp;
    lv_memzero(&tmp, sizeof tmp);
    tmp.data = s_src;
    tmp.data_size = sizeof s_src;
    tmp.header.w = g.box_w;
    tmp.header.h = g.box_h;
    tmp.header.cf = LV_COLOR_FORMAT_A8;
    tmp.header.stride = (uint16_t)lv_draw_buf_width_to_stride(g.box_w, LV_COLOR_FORMAT_A8);
    tmp.handlers = lv_draw_buf_get_font_handlers();
    g.req_raw_bitmap = 0;
    const void *got = lv_font_get_glyph_bitmap(&g, &tmp);
    lv_font_glyph_release_draw_data(&g);
    if(got == NULL) return NULL;
    const uint8_t *src = got == (const void *)&tmp ? s_src : (const uint8_t *)got;
    int sstride = (int)lv_draw_buf_width_to_stride(g.box_w, LV_COLOR_FORMAT_A8);
    if(got != (const void *)&tmp) sstride = g.box_w;    /* font-internal A8 (not used by fmt_txt) */

    lv_font_glyph_dsc_t o;
    geometry(&g, &x, &o);
    /* 1. scale (area average) */
    int w = g.box_w, h = g.box_h;
    const uint8_t *cur = src;
    int cstride = sstride;
    if(x.num != x.den) {
        int sw = scl(w, &x), sh = scl(h, &x);
        if(sw < 1) sw = 1;
        if(sh < 1) sh = 1;
        for(int yy = 0; yy < sh; yy++) {
            int y0 = yy * h / sh, y1 = (yy + 1) * h / sh;
            if(y1 <= y0) y1 = y0 + 1;
            for(int xx = 0; xx < sw; xx++) {
                int x0 = xx * w / sw, x1 = (xx + 1) * w / sw;
                if(x1 <= x0) x1 = x0 + 1;
                int sum = 0, n = 0;
                for(int sy = y0; sy < y1; sy++)
                    for(int sx = x0; sx < x1; sx++) { sum += cur[sy * cstride + sx]; n++; }
                s_a[yy * (GMAX + 2) + xx] = (uint8_t)(sum / n);
            }
        }
        cur = s_a; cstride = GMAX + 2; w = sw; h = sh;
    }
    /* 2. bold */
    if(x.bold) {
        uint8_t *dst = cur == s_a ? s_b : s_a;
        for(int yy = 0; yy < h; yy++)
            for(int xx = 0; xx <= w; xx++) {
                int a = xx < w ? cur[yy * cstride + xx] : 0;
                int b = xx > 0 ? cur[yy * cstride + xx - 1] : 0;
                dst[yy * (GMAX + 2) + xx] = (uint8_t)(a > b ? a : b);
            }
        cur = dst; cstride = GMAX + 2; w += 1;
    }
    /* 3. italic shear into the output; else a copy */
    uint32_t ostride = draw_buf->header.stride;
    uint8_t *out = draw_buf->data;
    for(int yy = 0; yy < o.box_h; yy++) lv_memzero(out + yy * ostride, o.box_w);
    int base_x = 0;
    if(x.italic) base_x = floor256(shear256(o.ofs_y));
    for(int yy = 0; yy < h && yy < o.box_h; yy++) {
        int dx = 0, frac = 0;
        if(x.italic) {
            int hb = o.ofs_y + (h - 1 - yy);
            int s = shear256(hb) - base_x * 256;
            dx = floor256(s);
            frac = s - dx * 256;
        }
        uint8_t *row = out + yy * ostride;
        for(int xx = 0; xx < w; xx++) {
            int a = cur[yy * cstride + xx];
            if(!a) continue;
            int p = xx + dx;
            int a1 = a * (256 - frac) / 256, a2 = a - a1;
            if(p >= 0 && p < o.box_w) { int v = row[p] + a1; row[p] = (uint8_t)(v > 255 ? 255 : v); }
            if(a2 && p + 1 >= 0 && p + 1 < o.box_w) { int v = row[p + 1] + a2; row[p + 1] = (uint8_t)(v > 255 ? 255 : v); }
        }
    }
    if(draw_buf->handlers) lv_draw_buf_flush_cache(draw_buf, NULL);
    return draw_buf;
}

const lv_font_t *ra_rich_font(const lv_font_t *base)
{
    if(base == NULL) return NULL;
    for(int i = 0; i < WRAPS; i++)
        if(s_wrap[i].base == base) return &s_wrap[i].font;
    for(int i = 0; i < WRAPS; i++) {
        if(s_wrap[i].base != NULL) continue;
        wrap_t *w = &s_wrap[i];
        lv_memzero(w, sizeof *w);
        w->base = base;
        w->font.get_glyph_dsc = wrap_dsc;
        w->font.get_glyph_bitmap = wrap_bitmap;
        w->font.release_glyph = NULL;
        w->font.line_height = base->line_height;
        w->font.base_line = base->base_line;
        w->font.cap_height = base->cap_height;
        w->font.x_height = base->x_height;
        w->font.subpx = LV_FONT_SUBPX_NONE;
        w->font.kerning = base->kerning;
        w->font.underline_position = base->underline_position;
        w->font.underline_thickness = base->underline_thickness;
        w->font.fallback = base;
        return &w->font;
    }
    return base;   /* table full: plain */
}

/* ---- Rows ---------------------------------------------------------------- */

static int row_ix(const ra_rich_map_t *m, int s)
{
    return ra_rich_has(m, s) ? m->row_of[s] - 1 : -1;
}

void ra_rich_row(const ra_rich_map_t *m, int s, ra_rich_row_t *out)
{
    memset(out, 0, sizeof *out);
    out->font = ra_font_body;
    if(!ra_rich_has(m, s)) return;
    ra_rich_block_t b;
    ra_rich_block(m, s, &b);
    ra_rich_run_t r;
    ra_rich_ref_t f;
    int runs = ra_rich_runs(m, s, &r, 1), refs = ra_rich_refs(m, s, &f, 1);
    if(b.heading == 1 || b.heading == 2) {
        out->font = ra_font_head;
        if(runs || refs) { out->font = ra_rich_font(ra_font_head); out->styled = 1; }
        return;
    }
    if(b.heading == 3 || runs || refs) {
        out->font = ra_rich_font(ra_font_body);
        out->styled = 1;
    }
    if(b.quote) { out->indent += RA_RICH_INDENT_QUOTE; out->rule = 1; }
    if(b.list_depth) {
        /* Hanging indent: every line of the item starts after the marker
         * column; the marker is drawn in it (not part of the text). */
        int hang = m->list_hang > RA_RICH_INDENT_LIST ? m->list_hang : RA_RICH_INDENT_LIST;
        out->indent += RA_RICH_INDENT_LIST * (b.list_depth - 1) + hang;
        out->hang = hang;
        memcpy(out->marker, b.marker, sizeof out->marker);
    }
    if(b.cell) {
        int i = row_ix(m, s);
        out->rule = 1;
        if(i >= 0 && m->cell_w[i]) {
            out->x = m->cell_x[i];
            out->w = m->cell_w[i];
            out->grp = m->cell_grp[i];
            out->indent += RA_RICH_CELL_PAD;
        }
        /* Stacked (too wide): each table row reads as a record, its first
         * cell at the quote inset and the others one step in under it. */
        else out->indent += (b.cell > 1 ? RA_RICH_INDENT_CELL : 0) + RA_RICH_INDENT_QUOTE;
    }
}

/* ---- Table and list layout ------------------------------------------------ */

static int32_t text_w(const char *t, int len, const lv_font_t *font)
{
    lv_text_attributes_t a;
    lv_text_attributes_init(&a);
    return lv_text_get_width(t, (uint32_t)len, font, &a);
}

/* The text a row draws (composed when styled) and its font. */
static const char *row_text(ra_rich_map_t *m, int s, const char *plain, const lv_font_t **font)
{
    static char comp[RA_RICH_COMPOSE_CAP];
    ra_rich_row_t rr;
    ra_rich_row(m, s, &rr);
    *font = rr.font;
    if(plain == NULL) plain = "";
    if(rr.styled && ra_rich_compose(m, s, plain, comp, (int)sizeof comp, NULL, NULL, NULL, 0) >= 0) return comp;
    return plain;
}

/* Widest word and whole width of a row's text. */
static void measure(ra_rich_map_t *m, int s, const char *plain, int32_t *word, int32_t *whole)
{
    const lv_font_t *font;
    const char *t = row_text(m, s, plain, &font);
    int len = (int)strlen(t);
    *whole = text_w(t, len, font);
    *word = 0;
    for(int a = 0; a < len;) {
        int b = a;
        while(b < len && t[b] != ' ') b++;
        if(b > a) {
            int32_t w = text_w(t + a, b - a, font);
            if(w > *word) *word = w;
        }
        a = b + 1;
    }
}

/* Lay out the table whose cells are sentences [a, b). */
static void layout_table(ra_rich_map_t *m, const char *const *texts, int a, int b, int col_w, int cell_over,
                         uint16_t *gid)
{
    int32_t minw[RA_RICH_MAX_COLS] = { 0 }, pref[RA_RICH_MAX_COLS] = { 0 };
    int ncols = 0;
    for(int s = a; s < b; s++) {
        ra_rich_block_t bl;
        ra_rich_block(m, s, &bl);
        int c = bl.cell - 1;
        if(c >= RA_RICH_MAX_COLS) return;            /* too many columns: stacked */
        if(c + 1 > ncols) ncols = c + 1;
        int32_t w, whole;
        measure(m, s, texts[s], &w, &whole);
        if(w > minw[c]) minw[c] = w;
        if(whole > pref[c]) pref[c] = whole;
    }
    if(ncols < 2) return;                            /* one column: a stacked inset block */
    int32_t avail = col_w - ncols * cell_over, smin = 0, spref = 0;
    for(int c = 0; c < ncols; c++) {
        if(minw[c] < 1) minw[c] = 1;                 /* an empty column still gets a sliver */
        if(pref[c] < minw[c]) pref[c] = minw[c];
        smin += minw[c];
        spref += pref[c];
    }
    if(smin > avail) return;                         /* too wide: stacked (and a figure) */
    int32_t w[RA_RICH_MAX_COLS];
    if(spref <= avail) {
        /* Everything fits on one line: share the rest evenly. */
        for(int c = 0; c < ncols; c++) w[c] = pref[c] + (avail - spref) / ncols;
    }
    else {
        /* Each column its longest word plus a share of the rest by how
         * much more it would like. */
        int32_t extra = avail - smin, want = spref - smin;
        for(int c = 0; c < ncols; c++) w[c] = minw[c] + (int32_t)((int64_t)extra * (pref[c] - minw[c]) / want);
    }
    int32_t x = 0;
    for(int c = 0; c < ncols; c++) {
        int32_t lw = w[c] + cell_over;
        if(c == ncols - 1) lw = col_w - x;           /* rounding goes to the last column */
        w[c] = lw;
        x += lw;
    }
    int tr = -1;
    for(int s = a; s < b; s++) {
        ra_rich_block_t bl;
        ra_rich_block(m, s, &bl);
        int i = row_ix(m, s), c = bl.cell - 1;
        if(bl.cell_tr != tr) { tr = bl.cell_tr; (*gid)++; }
        int32_t cx = 0;
        for(int k = 0; k < c; k++) cx += w[k];
        m->cell_x[i] = (uint8_t)cx;
        m->cell_w[i] = (uint8_t)w[c];
        m->cell_grp[i] = *gid;
    }
}

void ra_rich_layout(ra_rich_map_t *m, const char *const *texts, int n, int col_w, int cell_over)
{
    if(m == NULL) return;
    memset(m->cell_w, 0, sizeof m->cell_w);
    memset(m->cell_grp, 0, sizeof m->cell_grp);
    m->list_hang = 0;
    if(m->rows == 0 || texts == NULL || col_w > 255) return;
    if(n > RA_MAX_SENTENCES) n = RA_MAX_SENTENCES;
    int32_t hang = 0;
    uint16_t gid = 0;
    for(int s = 0; s < n;) {
        ra_rich_block_t b;
        if(!ra_rich_block(m, s, &b)) { s++; continue; }
        if(b.marker[0]) {
            ra_rich_row_t rr;
            ra_rich_row(m, s, &rr);
            int32_t w = text_w(b.marker, (int)strlen(b.marker), rr.font) + RA_RICH_HANG_GAP;
            if(w > hang) hang = w;
        }
        if(!b.cell) { s++; continue; }
        /* A table: consecutive cell rows until the row number goes back. */
        int e = s + 1, tr = b.cell_tr;
        while(e < n) {
            ra_rich_block_t c;
            if(!ra_rich_block(m, e, &c) || !c.cell || c.cell_tr < tr) break;
            tr = c.cell_tr;
            e++;
        }
        layout_table(m, texts, s, e, col_w, cell_over, &gid);
        s = e;
    }
    m->list_hang = (uint8_t)(hang > 120 ? 120 : hang);
}

static int put(char *out, int cap, int n, uint32_t cp)
{
    char tmp[4];
    int k;
    if(cp < 0x80) { tmp[0] = (char)cp; k = 1; }
    else if(cp < 0x800) { tmp[0] = (char)(0xC0 | cp >> 6); tmp[1] = (char)(0x80 | (cp & 0x3F)); k = 2; }
    else if(cp < 0x10000) {
        tmp[0] = (char)(0xE0 | cp >> 12); tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F)); k = 3;
    }
    else {
        tmp[0] = (char)(0xF0 | cp >> 18); tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[3] = (char)(0x80 | (cp & 0x3F)); k = 4;
    }
    if(n + k >= cap) return -1;
    memcpy(out + n, tmp, (size_t)k);
    return n + k;
}

/* Next UTF-8 codepoint of s at *i (advanced). */
static uint32_t next_cp(const char *s, int *i)
{
    const unsigned char *u = (const unsigned char *)s + *i;
    uint32_t cp;
    int k;
    if(u[0] < 0x80) { cp = u[0]; k = 1; }
    else if((u[0] & 0xE0) == 0xC0 && u[1]) { cp = (uint32_t)(u[0] & 0x1F) << 6 | (u[1] & 0x3F); k = 2; }
    else if((u[0] & 0xF0) == 0xE0 && u[1] && u[2]) { cp = (uint32_t)(u[0] & 0x0F) << 12 | (uint32_t)(u[1] & 0x3F) << 6 | (u[2] & 0x3F); k = 3; }
    else if((u[0] & 0xF8) == 0xF0 && u[1] && u[2] && u[3]) {
        cp = (uint32_t)(u[0] & 0x07) << 18 | (uint32_t)(u[1] & 0x3F) << 12 | (uint32_t)(u[2] & 0x3F) << 6 | (u[3] & 0x3F); k = 4;
    }
    else { cp = '?'; k = 1; }
    *i += k;
    return cp;
}

static int compose(const ra_rich_map_t *m, int s, const char *plain, char *out, int cap,
                   uint32_t *marks, uint16_t *refs_out, int *mark_count, int mark_cap,
                   uint16_t *cmap, int cmap_cap, uint16_t *mark_at)
{
    if(mark_count) *mark_count = 0;
    if(out == NULL || cap <= 0) return 0;
    out[0] = 0;
    if(plain == NULL) plain = "";
    ra_rich_block_t b;
    ra_rich_block(m, s, &b);
    ra_rich_run_t runs[RA_RICH_MAX_RUNS];
    ra_rich_ref_t refs[RA_RICH_MAX_REFS];
    int nr = ra_rich_runs(m, s, runs, RA_RICH_MAX_RUNS);
    int nf = ra_rich_refs(m, s, refs, RA_RICH_MAX_REFS);
    uint8_t force = b.heading == 3 ? RA_RICH_BOLD : 0;
    uint8_t drop = (b.heading == 1 || b.heading == 2) ? RA_RICH_BOLD : 0;
    int n = 0, chars = 0, nm = 0;
    int len = (int)strlen(plain), i = 0, r = 0, f = 0;
    for(;;) {
        /* footnote markers before the character at byte i */
        while(f < nf && (refs[f].at <= i || i >= len)) {
            const char *label = NULL;
            char num[8];
            if(!ra_rich_note(m, refs[f].note, &label, NULL)) label = NULL;
            int j = 0, k = 0;
            if(label == NULL) { lv_snprintf(num, sizeof num, "%d", refs[f].note); label = num; }
            if(marks && nm < mark_cap) {
                marks[nm] = (uint32_t)chars;
                if(refs_out) refs_out[nm] = refs[f].note;
                if(mark_at) mark_at[nm] = (uint16_t)n;
                nm++;
            }
            while(label[j] && label[j] != '\t' && k < 4) {
                uint32_t cp = next_cp(label, &j);
                int t = put(out, cap, n, ra_rich_encode(cp, RA_RICH_SUP));
                if(t < 0) { out[0] = 0; if(mark_count) *mark_count = 0; return -1; }
                n = t; chars++; k++;
            }
            f++;
        }
        if(cmap) {
            /* Byte i of the plain line starts here (after any marker that
             * stands before it, so a marker stays with the word it follows). */
            if(i + 1 > cmap_cap || n > 0xFFFF) { out[0] = 0; if(mark_count) *mark_count = 0; return -1; }
            cmap[i] = (uint16_t)n;
        }
        if(i >= len) break;
        int i0 = i;
        while(r < nr && runs[r].b <= i) r++;
        uint8_t fl = force;
        if(r < nr && runs[r].a <= i && i < runs[r].b) fl |= runs[r].flags;
        fl &= (uint8_t)~drop;
        uint32_t cp = next_cp(plain, &i);
        int t = put(out, cap, n, fl ? ra_rich_encode(cp, fl) : cp);
        if(t < 0) {
            /* Never draw a cut sentence: the caller shows the plain line. */
            out[0] = 0;
            if(mark_count) *mark_count = 0;
            return -1;
        }
        n = t;
        chars++;
        if(cmap) for(int k = i0 + 1; k < i && k < cmap_cap; k++) cmap[k] = cmap[i0];   /* continuation bytes */
    }
    out[n] = 0;
    if(mark_count) *mark_count = nm;
    return n;
}

int ra_rich_compose(const ra_rich_map_t *m, int s, const char *plain, char *out, int cap,
                    uint32_t *marks, uint16_t *refs_out, int *mark_count, int mark_cap)
{
    return compose(m, s, plain, out, cap, marks, refs_out, mark_count, mark_cap, NULL, 0, NULL);
}

int ra_rich_compose_map(const ra_rich_map_t *m, int s, const char *plain, char *out, int cap,
                        uint16_t *cmap, int cmap_cap, uint16_t *mark_at, uint16_t *refs_out,
                        int *mark_count, int mark_cap)
{
    static uint32_t chars[RA_RICH_MAX_REFS];
    if(mark_cap > RA_RICH_MAX_REFS) mark_cap = RA_RICH_MAX_REFS;
    return compose(m, s, plain, out, cap, mark_at ? chars : NULL, refs_out, mark_count, mark_cap, cmap, cmap_cap, mark_at);
}
