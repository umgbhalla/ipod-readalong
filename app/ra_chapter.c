#include "ra_chapter.h"
#include <string.h>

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

static char *next_line(char **cursor);

/* One parser for the active chapter and the optional Home key map. */
int chapter_next_cue(char **cursor, const char **id, ra_cue_t *cue)
{
    char *line = next_line(cursor);
    if (!*line || *line == '#') return 0;
    char *cols[4];
    int nc = 0;
    char *p = line;
    cols[nc++] = p;
    while (*p && nc < 4) {
        if (*p == '\t') { *p = 0; cols[nc++] = p + 1; }
        p++;
    }
    if (nc != 4) return -1;
    uint32_t a = 0, b = 0;
    if (!parse_u32(cols[1], &a) || !parse_u32(cols[2], &b) || b <= a || b > INT32_MAX) return -1;
    ra_cue_kind_t kind;
    if (!strcmp(cols[3], "text")) kind = RA_CUE_TEXT;
    else if (!strcmp(cols[3], "unmatched")) kind = RA_CUE_UNMATCHED;
    else if (!strcmp(cols[3], "gap")) kind = RA_CUE_GAP;
    else return -1;
    *id = kind == RA_CUE_TEXT ? cols[0] : NULL;
    *cue = (ra_cue_t){.start_ms = a, .end_ms = b, .sentence = -1, .kind = kind};
    return 1;
}

static int safe_rel(const char *rel)
{
    if (!rel || !rel[0] || rel[0] == '/') return 0;
    for (const char *p = rel; *p; p++)
        if (p[0] == '.' && p[1] == '.' && (p == rel || p[-1] == '/') && (p[2] == '/' || p[2] == 0)) return 0;
    return 1;
}

static int fig_u16(const char *s, uint16_t *out)
{
    uint32_t v = 0;
    if (!parse_u32(s, &v) || v == 0 || v > 2048) return 0;
    *out = (uint16_t)v;
    return 1;
}

int fig_parse_row(fig_meta_t *f, char *line)
{
    char *col[7];
    int nc = 0;
    char *q = line;
    col[nc++] = q;
    for (; *q && nc < 7; q++) if (*q == '\t') { *q = 0; col[nc++] = q + 1; }
    if (nc != 4 && nc != 7) return 0;
    memset(f, 0, sizeof *f);
    f->sentence = -1;
    if (strlen(col[0]) >= sizeof f->id || strlen(col[1]) >= sizeof f->file || !safe_rel(col[1])) return 0;
    if (!fig_u16(col[2], &f->w) || !fig_u16(col[3], &f->h)) return 0;
    if (nc == 7 && (strlen(col[4]) >= sizeof f->file2x || !safe_rel(col[4]) ||
                    !fig_u16(col[5], &f->w2) || !fig_u16(col[6], &f->h2))) return 0;
    strcpy(f->id, col[0]);
    strcpy(f->file, col[1]);
    if (nc == 7) strcpy(f->file2x, col[4]);
    return 1;
}

/* Parse one .figs row into v->figs[v->fig_count]; bad rows are skipped. */
static void parse_fig_line(chapter_view_t *v, char *line)
{
    if (fig_parse_row(&v->figs[v->fig_count], line)) v->fig_count++;
}

/* Figure index for a "[Figure N] ..." line listed in the .figs file, else -1. */
static int fig_for_line(const chapter_view_t *v, const char *chapter_id, const char *line)
{
    if (v->fig_count == 0 || strncmp(line, "[Figure ", 8) != 0) return -1;
    char tid[RA_TEXT_ID_CAP];
    if (ra_make_text_id(chapter_id, line, tid) != 0) return -1;
    for (int k = 0; k < v->fig_count; k++)
        if (!strcmp(v->figs[k].id, tid)) return k;
    return -1;
}

void chapter_begin(chapter_load_t *job, chapter_view_t *view, const chapter_meta_t *m)
{
    job->meta = m;
    job->view = view;
    job->phase = CH_FIGS;
    job->figures_on = 1;
    job->paragraph = 1;
    job->cursor = NULL;
}

static void start_pages(chapter_load_t *job)
{
    job->cursor = NULL;
    memset(&job->pagination, 0, sizeof job->pagination);
    job->pagination.figure_slot = job->view->fig_slot;
    job->pagination.inline_map = job->view->inl.count ? &job->view->inl : 0;
    job->pagination.rich = job->view->rich.rows ? &job->view->rich : 0;
    job->phase = CH_PAGES;
}

void chapter_settings_changed(chapter_load_t *job, int figures_on, int font_changed)
{
    if (job->phase == CH_FAILED || !job->meta || !job->view) return;
    if (job->figures_on != figures_on) {
        /* Marker filtering changes sentence indices. Start over if any
         * sentences could already have been added or skipped. */
        if (job->phase >= CH_SENTENCES && job->meta->figs && job->meta->figs[0])
            chapter_begin(job, job->view, job->meta);
        job->figures_on = figures_on;
    }
    if (font_changed && (job->phase == CH_READY || job->phase == CH_PAGES))
        start_pages(job);
}

static char *next_line(char **cursor)
{
    char *line = *cursor, *end = line;
    while (*end && *end != '\n') ++end;
    *cursor = *end ? end + 1 : end;
    while (end > line && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) --end;
    *end = 0;
    return line;
}

int chapter_step(chapter_load_t *job, chapter_read_fn read, chapter_pages_fn pages)
{
    const chapter_meta_t *m = job->meta;
    chapter_view_t *v = job->view;
    ra_chapter_t *ch = &v->chapter;
    switch (job->phase) {
    case CH_FIGS:
        /* Optional: a missing or unreadable .figs file means no figures. */
        v->fig_count = v->fig_dropped = 0;
        memset(v->fig_slot, 0, sizeof v->fig_slot);
        if (m->figs[0] && read(m->figs, job->cues, sizeof job->cues) > 0) {
            job->cursor = job->cues;
            while (*job->cursor && v->fig_count < RA_FIG_MAX) {
                char *line = next_line(&job->cursor);
                if (*line && *line != '#') parse_fig_line(v, line);
            }
        }
        job->phase = CH_IMGS;
        return 0;
    case CH_IMGS: {
        /* Optional, likewise: chapters/chNN.imgs next to the text. */
        char rel[96];
        ra_inline_map_reset(&v->inl);
        if (m->inline_count && ra_inline_path_for_text(m->text, rel, (int)sizeof rel) &&
            read(rel, job->cues, sizeof job->cues) > 0)
            ra_inline_map_parse(&v->inl, job->cues);
        job->phase = CH_RICH;
        return 0;
    }
    case CH_RICH: {
        /* Optional (F5): chapters/chNN.rich and .notes next to the text. */
        char rel[96];
        int n;
        ra_rich_map_reset(&v->rich);
        if (m->rich_count && ra_rich_path_for_text(m->text, ".rich", rel, (int)sizeof rel) &&
            (n = read(rel, job->cues, sizeof job->cues)) > 0)
            ra_rich_map_load(&v->rich, job->cues, n);
        if (v->rich.rows && m->note_count && ra_rich_path_for_text(m->text, ".notes", rel, (int)sizeof rel) &&
            (n = read(rel, job->cues, sizeof job->cues)) > 0)
            ra_rich_map_load_notes(&v->rich, job->cues, n);
        job->phase = CH_TEXT;
        return 0;
    }
    case CH_TEXT:
        if (!*m->cues && !*m->audio_id) {
            /* Explicit text edition. No fabricated cues or media duration. */
            memset(ch, 0, sizeof *ch);
            strcpy(ch->id, m->id);
            strcpy(ch->title, m->title);
            if (read(m->text, v->text, sizeof v->text) <= 0) break;
            job->cursor = v->text;
            job->phase = CH_SENTENCES;
            return 0;
        }
        if (ra_chapter_init(ch, m->id, m->title, m->audio_id,
                            m->audio_duration_ms ? m->audio_duration_ms : m->end_ms,
                            m->start_ms, m->end_ms) < 0 ||
            read(m->text, v->text, sizeof v->text) <= 0) break;
        job->cursor = v->text;
        job->phase = CH_SENTENCES;
        return 0;
    case CH_SENTENCES:
        for (int n = 0; n < 24 && *job->cursor; ++n) {
            char *line = next_line(&job->cursor);
            if (!*line) { job->paragraph = 1; continue; }
            int fig = fig_for_line(v, m->id, line);
            if (fig >= 0 && !job->figures_on) { v->fig_dropped++; continue; }   /* Figures: Off */
            int i = ra_chapter_add_sentence(ch, line);
            if (i < 0) goto fail;
            if (fig >= 0) { v->fig_slot[i] = (uint8_t)(fig + 1); v->figs[fig].sentence = (int16_t)i; }
            else ra_inline_map_bind(&v->inl, ra_inline_map_find(&v->inl, m->id, line), i);
            ra_rich_map_bind(&v->rich, m->id, line, i);
            v->lines[i] = line;
            v->para[i] = (uint8_t)job->paragraph;
            job->paragraph = 0;
        }
        if (!*job->cursor) {
            if (!*m->cues && !*m->audio_id) {
                if (!ch->sentence_count) break;
                start_pages(job);
            } else job->phase = CH_CUES;
        }
        return 0;
    case CH_CUES:
        if (read(m->cues, job->cues, sizeof job->cues) <= 0) break;
        job->cursor = job->cues;
        job->phase = CH_ROWS;
        return 0;
    case CH_ROWS:
        for (int n = 0; n < 24 && *job->cursor; ++n) {
            const char *id;
            ra_cue_t cue;
            int row = chapter_next_cue(&job->cursor, &id, &cue);
            if (row < 0 || (row && ra_chapter_add_cue(ch, id, cue.start_ms,
                                                      cue.end_ms, cue.kind) < 0)) goto fail;
        }
        if (!*job->cursor) job->phase = CH_FINISH;
        return 0;
    case CH_FINISH:
        if (ra_chapter_finish(ch) < 0) break;
        if (!job->figures_on) v->fig_count = 0;
        job->phase = CH_WORDS;
        return 0;
    case CH_WORDS:
        /* Optional word timings: a missing, unreadable or too large file
         * means every cue shares its time over its words by length. */
        if (m->words && m->words[0] && read(m->words, job->cues, sizeof job->cues) > 0) {
            job->cursor = job->cues;
            job->phase = CH_WORD_ROWS;
        }
        else start_pages(job);
        return 0;
    case CH_WORD_ROWS:
        /* "start_ms<TAB>hex", one row per timed text cue. A row that does
         * not fit its cue is skipped: that cue falls back, the rest keep
         * their timings. */
        for (int n = 0; n < 24 && *job->cursor; ++n) {
            char *line = next_line(&job->cursor);
            if (!*line || *line == '#') continue;
            char *tab = strchr(line, '\t');
            uint32_t at = 0;
            if (!tab) continue;
            *tab = 0;
            if (parse_u32(line, &at)) ra_chapter_add_words(ch, (const char *const *)v->lines, at, tab + 1);
        }
        if (!*job->cursor) start_pages(job);
        return 0;
    case CH_PAGES: {
        int more = pages(ch, v->lines, v->para, &job->pagination);
        if (more < 0) break;
        if (more) return 0;
        job->phase = CH_READY;
        return 1;
    }
    case CH_READY:
        return 1;
    case CH_FAILED:
        return -1;
    }
fail:
    job->phase = CH_FAILED;
    return -1;
}

/* Hold the preceding chapter during an audio-only interval. Only compare
 * timestamps from the same audio file. */
int chapter_at(const chapter_meta_t *chapters, int count, int current, int32_t media_ms)
{
    if (current < 0 || current >= count) return -1;
    int found = -1;
    for (int i = 0; i < count; ++i) {
        if (strcmp(chapters[i].audio_id, chapters[current].audio_id)) continue;
        if (found < 0) found = i;
        if (media_ms < (int32_t)chapters[i].start_ms) break;
        found = i;
    }
    return found;
}
