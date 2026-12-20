/* Real package parser and core. Only the file reader and LVGL are doubles. */
#include "ra_chapter.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static chapter_load_t job;
static chapter_view_t showing, staging;
static int reads, layouts, reject_layout;
static const char *text, *rows;

static int read_file(const char *file, char *dst, int cap)
{
    ++reads;
    const char *src = !strcmp(file, "text") ? text : rows;
    if (!src || strlen(src) >= (size_t)cap) return -1;
    strcpy(dst, src);
    return (int)strlen(src);
}

static int paginate(ra_chapter_t *ch, const char *const *lines,
                    const uint8_t *para, int *unused)
{
    (void)unused;
    ++layouts;
    assert(lines[0] && para[0]);
    uint16_t start = 0;
    return reject_layout ? -1 : ra_chapter_set_pages(ch, &start, 1);
}

static int finish(void)
{
    int result;
    do {
        int before = reads;
        int sentences = job.view->chapter.sentence_count;
        int cues = job.view->chapter.cue_count;
        result = chapter_step(&job, read_file, paginate);
        assert(reads - before <= 1);
        assert(job.view->chapter.sentence_count - sentences <= 24);
        assert(job.view->chapter.cue_count - cues <= 24);
    } while (!result);
    return result;
}

int main(void)
{
    chapter_meta_t m[] = {
        {"ch01","One","text","cues","book",100,500,2000},
        {"ch02","Two","text","cues","book",600,1000,2000},
        {"ch03","Three","text","cues","book",1200,1900,2000},
        {"ch04","Other","text","cues","other",0,200,200}
    };
    assert(chapter_at(m, 0, -1, 100) == -1);
    assert(chapter_at(m, 4, 0, 0) == 0);
    assert(chapter_at(m, 4, 0, 500) == 0);
    assert(chapter_at(m, 4, 0, 599) == 0);
    assert(chapter_at(m, 4, 0, 600) == 1);
    assert(chapter_at(m, 4, 1, 1100) == 1);
    assert(chapter_at(m, 4, 0, 2000) == 2);
    assert(chapter_at(m, 4, 3, 123) == 3);
    text = "One. \r\nTwo.\n\nThree.";
    char cue[128], id[RA_TEXT_ID_CAP];
    assert(!ra_make_text_id("ch01", "One.", id));
    snprintf(cue, sizeof cue, "# first\r\n%s\t100\t470\ttext\r\n-\t470\t500\tgap", id);
    rows = cue;
    chapter_begin(&job, &showing, m);
    assert(finish() == 1);
    assert(showing.chapter.sentence_count == 3 && showing.chapter.cue_count == 2);
    assert(!showing.para[1] && showing.para[2]);
    assert(!strcmp(showing.lines[2], "Three."));
    assert(showing.chapter.sentence_cue[0] == 0 && showing.chapter.sentence_cue[2] == -1);
    assert(finish() == 1 && reads == 2 && layouts == 1);

    /* Cancel a partial chapter, then handle a broken replacement. */
    chapter_begin(&job, &staging, m+1);
    assert(!chapter_step(&job, read_file, paginate));
    chapter_begin(&job, &staging, m+2);
    rows = "unknown\t1200\t1300\ttext";
    assert(finish() < 0 && layouts == 1);
    assert(!strcmp(showing.lines[0], "One.") && showing.chapter.sentence_cue[0] == 0);
    rows = "-\t600\t750\tgap\n-\t740\t880\tunmatched";
    chapter_begin(&job, &staging, m+1);
    assert(finish() < 0);
    rows = NULL;
    chapter_begin(&job, &staging, m+1);
    assert(finish() < 0);
    rows = "-\t600\t1000\tunmatched";
    reject_layout = 1;
    chapter_begin(&job, &staging, m+1);
    assert(finish() < 0 && !strcmp(showing.chapter.id, "ch01"));
    reject_layout = 0;
    static char many[18000];
    size_t n = 0;
    for (int i = 0; i < RA_MAX_SENTENCES; ++i)
        n += (size_t)snprintf(many+n, sizeof many-n, "Sentence %d.\n", i);
    text = many;
    chapter_begin(&job, &staging, m+1);
    assert(finish() > 0 && staging.chapter.sentence_count == RA_MAX_SENTENCES);
    assert(!strcmp(staging.lines[767], "Sentence 767."));
    strcpy(many+n, "Overflow.\n");
    chapter_begin(&job, &staging, m+2);
    assert(finish() < 0 && showing.chapter.cue_count == 2);
    fprintf(stderr, "staging=%zu bytes on host, %d reads, %d layouts\n",
            sizeof staging, reads, layouts);
}
