/* Real package parser and core. Only the file reader and LVGL are doubles. */
#include "ra_chapter.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static chapter_load_t job;
static chapter_view_t showing, staging;
static int reads, layouts, reject_layout, split_layout;
static const char *text, *rows, *figs;

static int read_file(const char *file, char *dst, int cap)
{
    ++reads;
    const char *src = !strcmp(file, "text") ? text : !strcmp(file, "figs") ? figs : rows;
    if (!src || strlen(src) >= (size_t)cap) return -1;
    strcpy(dst, src);
    return (int)strlen(src);
}

static int paginate(ra_chapter_t *ch, const char *const *lines,
                    const uint8_t *para, ra_pagination_t *p)
{
    ++layouts;
    assert(lines[0] && para[0]);
    if (split_layout && !p->rows) {
        p->rows = 64;
        p->byte_offset = 91;
        return 1;
    }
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
        {"ch01","One","text","cues","book",100,500,2000,"",0,"",0,0},
        {"ch02","Two","text","cues","book",600,1000,2000,"",0,"",0,0},
        {"ch03","Three","text","cues","book",1200,1900,2000,"",0,"",0,0},
        {"ch04","Other","text","cues","other",0,200,200,"",0,"",0,0}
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
    /* F2: .figs rows mark their "[Figure N]" lines in the staged view only;
     * figures off drops those lines (and only those). */
    {
        static chapter_meta_t fm = {"ch05","Figs","text","cues","fb",0,900,900,"figs",0,"",0,0};
        char fid[RA_TEXT_ID_CAP], fid2[RA_TEXT_ID_CAP], frow[256], fcue[128];
        text = "Before.\n\n[Figure 1] A lamp\n\n[Figure 9] Not listed\nAfter.";
        assert(!ra_make_text_id("ch05", "[Figure 1] A lamp", fid));
        assert(!ra_make_text_id("ch05", "Before.", fid2));
        snprintf(frow, sizeof frow,
                 "# comment\n%s\timages/fig-001.bin\t240\t180\timages/fig-001-2x.bin\t480\t360\n"
                 "bad\t../x.bin\t1\t1\nshort\trow\n", fid);
        figs = frow;
        snprintf(fcue, sizeof fcue, "%s\t0\t400\ttext", fid2);
        rows = fcue;
        int before = reads;
        chapter_begin(&job, &staging, &fm);
        assert(finish() > 0);
        assert(reads - before == 3);
        assert(staging.fig_count == 1 && staging.fig_dropped == 0);
        assert(staging.chapter.sentence_count == 4);
        assert(staging.fig_slot[1] == 1 && staging.fig_slot[0] == 0 && staging.fig_slot[2] == 0);
        assert(staging.figs[0].sentence == 1 && staging.figs[0].w2 == 480);
        assert(!strcmp(staging.figs[0].file, "images/fig-001.bin"));
        assert(showing.fig_count == 0 && !strcmp(showing.chapter.id, "ch01"));
        int prior_reads = reads, prior_layouts = layouts;
        chapter_settings_changed(&job, 1, 0);
        assert(job.phase == CH_READY);
        chapter_settings_changed(&job, 1, 1);
        assert(job.phase == CH_PAGES && finish() > 0);
        assert(reads == prior_reads && layouts == prior_layouts + 1);
        split_layout = 1;
        chapter_settings_changed(&job, 1, 1);
        assert(!chapter_step(&job, read_file, paginate));
        assert(job.phase == CH_PAGES && job.pagination.rows == 64);
        chapter_settings_changed(&job, 1, 1);
        assert(!job.pagination.rows && !job.pagination.byte_offset);
        assert(!chapter_step(&job, read_file, paginate));
        assert(chapter_step(&job, read_file, paginate) == 1 && reads == prior_reads);
        split_layout = 0;
        chapter_settings_changed(&job, 0, 0);
        assert(job.phase == CH_FIGS && !job.figures_on && reads == prior_reads);
        assert(finish() > 0);
        assert(staging.chapter.sentence_count == 3 && staging.fig_count == 0 && staging.fig_dropped == 1);
        assert(!strcmp(staging.lines[1], "[Figure 9] Not listed") && staging.fig_slot[1] == 0);
        chapter_settings_changed(&job, 1, 0);
        assert(finish() > 0 && staging.fig_slot[1] == 1 && staging.chapter.sentence_count == 4);
        assert(showing.fig_count == 0 && !strcmp(showing.chapter.id, "ch01"));
        figs = NULL;   /* unreadable .figs: no figures, not an error */
        chapter_begin(&job, &staging, &fm);
        assert(finish() > 0 && staging.fig_count == 0 && staging.chapter.sentence_count == 4);
    }
    fprintf(stderr, "staging=%zu bytes on host, %d reads, %d layouts\n",
            sizeof staging, reads, layouts);
}
