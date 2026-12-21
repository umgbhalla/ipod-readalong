#ifndef RA_CHAPTER_H
#define RA_CHAPTER_H

#include "readalong.h"
#include "ra_inline_map.h"
#include "ra_rich_map.h"

/* Strings belong to the open package and stay valid across staged views. */
typedef struct {
    const char *id, *title, *text, *cues, *audio_id;
    uint32_t start_ms, end_ms, audio_duration_ms;
    const char *figs;            /* F2: chapters/chNN.figs, "" when none */
    uint16_t inline_count;       /* inline images: chapters/chNN.imgs beside the text when > 0 */
    const char *words;           /* word timings: chapters/chNN.words, NULL or "" when none (last: positional initializers) */
    uint16_t rich_count;         /* F5: chapters/chNN.rich beside the text when > 0 */
    uint16_t note_count;         /* F5: chapters/chNN.notes beside the text when > 0 */
} chapter_meta_t;

/* F2: one row of chapters/chNN.figs, "text_id\tfile\tw\th[\tfile2x\tw2\th2]". */
#define RA_FIG_MAX 64
typedef struct {
    char id[RA_TEXT_ID_CAP];
    char file[48];
    char file2x[48];
    uint16_t w, h, w2, h2;
    int16_t sentence;
} fig_meta_t;

/* Parse one .figs row (the line is split in place); 1 when valid. */
int fig_parse_row(fig_meta_t *f, char *line);

/* The UI borrows these pointers. Keep each view at a stable address. */
typedef struct {
    ra_chapter_t chapter;
    char text[98304];
    const char *lines[RA_MAX_SENTENCES];
    uint8_t para[RA_MAX_SENTENCES];
    /* F2 figures of this view: fig_slot[sentence] is figure index + 1, 0 for
     * text. Staged with the view so a prepared chapter never touches the
     * figures of the one on screen. */
    fig_meta_t figs[RA_FIG_MAX];
    int fig_count, fig_dropped;
    uint8_t fig_slot[RA_MAX_SENTENCES];
    /* Inline images ("[Image K]" lines, chapters/chNN.imgs next to the text). */
    ra_inline_map_t inl;
    /* F5 styles, blocks and footnotes (chapters/chNN.rich / .notes). */
    ra_rich_map_t rich;
} chapter_view_t;

typedef enum {
    CH_FIGS, CH_IMGS, CH_RICH, CH_TEXT, CH_SENTENCES, CH_CUES, CH_ROWS, CH_FINISH, CH_WORDS, CH_WORD_ROWS,
    CH_PAGES, CH_READY, CH_FAILED
} chapter_phase_t;

typedef struct {
    chapter_phase_t phase;
    const chapter_meta_t *meta;
    chapter_view_t *view;
    char *cursor;
    int paragraph;
    int figures_on;   /* 0: drop "[Figure N]" marker lines listed in .figs */
    /* Parsing copies all cues before the first layout slice. */
    union {
        char cues[36864];
        ra_pagination_t pagination;
    };
} chapter_load_t;

typedef int (*chapter_read_fn)(const char *, char *, int);
/* Consume one .cues line in place. Return 1 for a row, 0 for a comment
 * or blank line and -1 on malformed data. The ID borrows the line. */
int chapter_next_cue(char **cursor, const char **id, ra_cue_t *cue);
/* Positive while more slices remain, zero on publication, negative on failure. */
typedef int (*chapter_pages_fn)(ra_chapter_t *, const char *const *, const uint8_t *, ra_pagination_t *);

/* Starts with figures on; set job->figures_on after this to drop markers. */
void chapter_begin(chapter_load_t *, chapter_view_t *, const chapter_meta_t *);
/* Update only the off-screen view. Leave all I/O and layout to chapter_step. */
void chapter_settings_changed(chapter_load_t *, int figures_on, int font_changed);
/* A step reads one file, parses up to 24 lines, validates, or lays out a slice.
 * Return 1 when ready, 0 if more work remains, -1 on error. */
int chapter_step(chapter_load_t *, chapter_read_fn, chapter_pages_fn);
int chapter_at(const chapter_meta_t *chapters, int count, int current, int32_t media_ms);

#endif
