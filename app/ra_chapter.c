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

/* Parse a cue line "text_id\tstart\tend\tkind". */
static int parse_cue_line(ra_chapter_t *chapter, char *line)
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
    return ra_chapter_add_cue(chapter, id, a, b, kind) >= 0;
}

void chapter_begin(chapter_load_t *job, chapter_view_t *view, const chapter_meta_t *m)
{
    job->meta = m;
    job->view = view;
    job->phase = CH_TEXT;
    job->paragraph = 1;
    job->cursor = NULL;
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
    case CH_TEXT:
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
            int i = ra_chapter_add_sentence(ch, line);
            if (i < 0) goto fail;
            v->lines[i] = line;
            v->para[i] = (uint8_t)job->paragraph;
            job->paragraph = 0;
        }
        if (!*job->cursor) job->phase = CH_CUES;
        return 0;
    case CH_CUES:
        if (read(m->cues, job->cues, sizeof job->cues) <= 0) break;
        job->cursor = job->cues;
        job->phase = CH_ROWS;
        return 0;
    case CH_ROWS:
        for (int n = 0; n < 24 && *job->cursor; ++n) {
            char *line = next_line(&job->cursor);
            if (*line && *line != '#' && !parse_cue_line(ch, line)) goto fail;
        }
        if (!*job->cursor) job->phase = CH_FINISH;
        return 0;
    case CH_FINISH:
        if (ra_chapter_finish(ch) < 0) break;
        job->phase = CH_PAGES;
        return 0;
    case CH_PAGES:
        if (pages(ch, v->lines, v->para, NULL) < 0) break;
        job->phase = CH_READY;
        return 1;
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
