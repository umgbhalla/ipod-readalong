#ifndef RA_BACKGROUND_H
#define RA_BACKGROUND_H

#include "ra_manifest.h"

/* One foreground reader. Only audiod owns the stream across Home.
 * Resolve its position before choosing which chapter to prepare. */
typedef enum {
    RA_OPEN_LOCAL, RA_OPEN_SAVED, RA_OPEN_LIVE, RA_OPEN_BUSY, RA_OPEN_RETRY
} ra_open_source_t;

uint32_t ra_recording_id(const package_t *pkg);
uint32_t ra_live_recording(void);
ra_open_source_t ra_playback_lookup(const package_t *pkg, int32_t *ms);
int ra_playback_open(const package_t *pkg, const char *root, const audio_file_t *file,
                     ra_open_source_t source, unsigned speed, int32_t ms);
/* Cold service open only, before PLAY. The daemon copies the timing map
 * synchronously. A live reattachment keeps the map it already owns. */
int ra_playback_publish_cues(const package_t *pkg, chapter_read_fn read, chapter_load_t *scratch);
int ra_playback_background(void);
int ra_playback_state(ra_audio_state_t *out);
int ra_playback_play(int32_t ms);
int ra_playback_seek(int32_t ms);
int ra_playback_pause(void);
/* P8 only speaks at 1x. While held, a speed choice can safely hand
 * playback to the local worker. Never cut a sounding voice. */
int ra_playback_local_when_held(const package_t *pkg, const char *root);
void ra_playback_close(void);
void ra_playback_save(const package_t *pkg, const ra_audio_state_t *fresh);

#endif
