/*
 * ra_package.h — ReadAlong v1 package loader for the macOS mock frontend.
 *
 * Reads manifest.json (small hand-written JSON parser), then loads only the
 * currently selected chapter: chapters/chNN.txt (one sentence per non-empty
 * line, blank lines start a new paragraph) and chapters/chNN.cues
 * (textID<TAB>start<TAB>end<TAB>kind). The chapter is built through
 * core/readalong.c (ra_chapter_init / add_sentence / add_cue / finish).
 *
 * Also implements the small listening-position state file used by the mock.
 */
#ifndef RA_PACKAGE_H
#define RA_PACKAGE_H

#include "readalong.h"
#include "ra_inline_map.h"
#include "ra_rich_map.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_PKG_MAX_CHAPTERS RA_MAX_CHAPTERS
#define RA_PKG_MAX_AUDIO    16
#define RA_PKG_PATH_CAP     512
#define RA_PKG_ERR_CAP      256

typedef struct {
    char id[RA_AUDIO_ID_CAP];
    char file[RA_PKG_PATH_CAP];   /* may be empty: manifest declared no file */
    uint32_t duration_ms;
} ra_audio_meta_t;

typedef struct {
    char id[RA_CHAPTER_ID_CAP];
    int order;
    char title[RA_TITLE_CAP];
    char text[RA_PKG_PATH_CAP];
    char cues[RA_PKG_PATH_CAP];
    char audio_id[RA_AUDIO_ID_CAP];
    uint32_t start_ms;
    uint32_t end_ms;
    uint32_t audio_duration_ms;   /* resolved from audio.files[] */
    int sentences;                /* declared count, -1 if absent */
    int narrated_sentences;       /* declared count, -1 if absent */
    char figures[RA_PKG_PATH_CAP];/* F2: chapters/chNN.figs, "" when none */
    int figure_count;
    char words[RA_PKG_PATH_CAP];  /* word timings: chapters/chNN.words, "" when none */
} ra_chapter_meta_t;

typedef struct {
    int present;
    char hero[RA_PKG_PATH_CAP];
    char thumb[RA_PKG_PATH_CAP];
    int width, height, thumb_width, thumb_height;
} ra_cover_meta_t;

typedef struct {
    char format[32];
    int version;
    char book_id[RA_BOOK_ID_CAP];
    char title[RA_TITLE_CAP];
    char author[RA_AUTHOR_CAP];
    char language[16];
    ra_cover_meta_t cover;
    int chapter_count;
    ra_chapter_meta_t chapters[RA_PKG_MAX_CHAPTERS];
    int audio_count;
    ra_audio_meta_t audios[RA_PKG_MAX_AUDIO];
    /* "narration": "vocalizer": no recording, cues or figures; the iPod
     * voice reads chapters/chNN.txt (NanoApps-platform tools/vocalizer_book.py). */
    int vocalizer;
} ra_manifest_t;

#define RA_PKG_MAX_FIGURES 64

/* F2: one figure of the loaded chapter (row of chapters/chNN.figs). */
typedef struct {
    int sentence;                 /* marker line index */
    char file[RA_PKG_PATH_CAP];
    int w, h;
    char file2x[RA_PKG_PATH_CAP]; /* "" when there is no detail copy */
    int w2, h2;
} ra_figure_meta_t;

/* One loaded chapter: core chapter struct + sentence text (borrowed by UI). */
typedef struct {
    ra_chapter_t ch;
    char *texts[RA_MAX_SENTENCES];
    uint8_t para_start[RA_MAX_SENTENCES];
    int sentence_count;
    int max_page_used_px;
    /* F2: figure_slot[s] = k + 1 when sentence s is the marker of figs[k]. */
    uint8_t figure_slot[RA_MAX_SENTENCES];
    ra_figure_meta_t figs[RA_PKG_MAX_FIGURES];
    int fig_count;
    int fig_dropped;              /* markers left out because figures are off */
    /* Inline images: chapters/chNN.imgs next to the text ("[Image K]" lines). */
    ra_inline_map_t inl;
    int word_rows, word_rows_bad;  /* .words rows attached / skipped */
    /* F5: chapters/chNN.rich / .notes next to the text (styles, footnotes). */
    ra_rich_map_t rich;
} ra_loaded_chapter_t;

/* F2: one figure of the book (Contents Figures section): its chapter, the N
 * of its "[Figure N]" marker, a caption (the next line "Figure N. ..." when
 * the book prints one, else the marker's own words) and its .figs row. */
typedef struct {
    int chapter;
    int number;
    char caption[64];
    ra_figure_meta_t meta;
} ra_book_figure_t;
/* Every figure of the book in reading order: for each chapter with a .figs
 * file, the marker lines listed there. Returns the count (<= cap). */
int ra_book_figures(const char *package_dir, const ra_manifest_t *m, ra_book_figure_t *out, int cap);

/* Parse <package_dir>/manifest.json. Returns 0 on success, -1 on error with a
 * message in err. */
int ra_manifest_load(const char *package_dir, ra_manifest_t *out,
                     char *err, size_t err_cap);

/* Load one chapter's text + cues into out (calls ra_chapter_* including
 * ra_chapter_finish). Does NOT paginate; the host calls ra_ui_paginate().
 * Returns 0 on success, -1 on error. On failure out is left unloaded. */
int ra_chapter_load(const char *package_dir, const ra_chapter_meta_t *meta,
                    ra_loaded_chapter_t *out, char *err, size_t err_cap);
/* Same, with the global Figures setting: want_figures = 0 leaves the marker
 * lines listed in chapters/chNN.figs out of the chapter entirely. */
int ra_chapter_load_ex(const char *package_dir, const ra_chapter_meta_t *meta,
                       int want_figures, ra_loaded_chapter_t *out, char *err, size_t err_cap);

void ra_chapter_unload(ra_loaded_chapter_t *lc);

const ra_audio_meta_t *ra_manifest_audio(const ra_manifest_t *m, const char *audio_id);
int ra_manifest_find_chapter(const ra_manifest_t *m, const char *chapter_id);

/* ---- Listening-position state file -------------------------------------- */
#define RA_SNIPPET_CAP 68
typedef struct {
    char book_id[RA_BOOK_ID_CAP];
    char chapter_id[RA_CHAPTER_ID_CAP];
    char text_id[RA_TEXT_ID_CAP];
    char audio_id[RA_AUDIO_ID_CAP];
    int32_t media_ms;
    /* Optional resume snippet: the first 64 bytes of the resume sentence
     * (polish spec 10), shown by the Library without reading chapter data.
     * Saved as "snippet=" when non-empty; older files load without it. */
    char snippet[RA_SNIPPET_CAP];
} ra_saved_pos_t;

/* Default: $TMPDIR/readalong-mock-<book_id>.pos (or /tmp when TMPDIR unset).
 * `override_path` (from --state FILE) wins when non-NULL/non-empty. */
void ra_state_default_path(const ra_manifest_t *m, const char *override_path,
                           char *out, size_t out_cap);

/* Returns 0 if a complete, well-formed state file was parsed, -1 otherwise. */
int ra_state_load(const char *path, ra_saved_pos_t *out);
/* Writes book/chapter/text/audio/media_ms atomically (tmp file + rename).
 * Returns 0 on success. */
int ra_state_save(const char *path, const ra_saved_pos_t *pos);

#ifdef __cplusplus
}
#endif
#endif /* RA_PACKAGE_H */
