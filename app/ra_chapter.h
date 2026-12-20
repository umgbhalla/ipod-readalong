#ifndef RA_CHAPTER_H
#define RA_CHAPTER_H

#include "readalong.h"

typedef struct {
    char id[RA_CHAPTER_ID_CAP];
    char title[RA_TITLE_CAP];
    char text[72];
    char cues[72];
    char audio_id[RA_AUDIO_ID_CAP];
    uint32_t start_ms, end_ms, audio_duration_ms;
} chapter_meta_t;

/* The UI borrows these pointers. Keep each view at a stable address. */
typedef struct {
    ra_chapter_t chapter;
    char text[98304];
    const char *lines[RA_MAX_SENTENCES];
    uint8_t para[RA_MAX_SENTENCES];
} chapter_view_t;

typedef enum {
    CH_TEXT, CH_SENTENCES, CH_CUES, CH_ROWS, CH_FINISH, CH_PAGES, CH_READY, CH_FAILED
} chapter_phase_t;

typedef struct {
    chapter_phase_t phase;
    const chapter_meta_t *meta;
    chapter_view_t *view;
    char *cursor;
    int paragraph;
    char cues[36864]; /* scratch, never borrowed by the UI */
} chapter_load_t;

typedef int (*chapter_read_fn)(const char *, char *, int);
typedef int (*chapter_pages_fn)(ra_chapter_t *, const char *const *, const uint8_t *, int *);

void chapter_begin(chapter_load_t *, chapter_view_t *, const chapter_meta_t *);
/* A step reads one file, parses up to 24 lines, validates, or paginates.
 * Return 1 when ready, 0 if more work remains, -1 on error. */
int chapter_step(chapter_load_t *, chapter_read_fn, chapter_pages_fn);
int chapter_at(const chapter_meta_t *chapters, int count, int current, int32_t media_ms);

#endif
