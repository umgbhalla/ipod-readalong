#ifndef RA_MANIFEST_H
#define RA_MANIFEST_H

#include "ra_audio.h"
#include "ra_chapter.h"

#define RA_MANIFEST_FILES 4
#define RA_CHAPTER_PATH_CAP 72
#define RA_MANIFEST_BYTES (128u * 1024u)

typedef struct {
    char id[RA_AUDIO_ID_CAP];
    char file[64];
    uint32_t duration_ms;
    char sha256[65];              /* original recording, empty if missing or invalid */
    ra_stream_info_t stream;
} audio_file_t;

typedef struct {
    char book_id[RA_BOOK_ID_CAP];
    char title[RA_TITLE_CAP];
    char author[RA_AUTHOR_CAP];
    audio_file_t files[RA_MANIFEST_FILES];
    int file_count, vocalizer;
    chapter_meta_t chapters[RA_MAX_CHAPTERS];
    int chapter_count;
    int too_many_chapters;
    /* Allow all seven fields in all chapters at their original limits. */
    char strings[RA_MAX_CHAPTERS * (RA_CHAPTER_ID_CAP + RA_TITLE_CAP +
                                    RA_AUDIO_ID_CAP + 4 * RA_CHAPTER_PATH_CAP)];
    int cover_present;
    char cover_hero[64];
    char cover_thumb[64];
    int32_t cover_w, cover_h, cover_tw, cover_th;
} package_t;

/* The input may be freed after parsing. Do not move the resulting package. */
int ra_manifest_parse(package_t *pkg, const char *buf, int len);

#endif
