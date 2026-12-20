/*
 * readalong_player.h — the only surface between the reader UI and audio.
 *
 * The engine/UI never infer playback position from a wall-clock timer. A
 * backend either returns an authoritative media snapshot or it says the
 * capability is missing. On iPod nano 7 / NanoApps SDK e81e150 the stock
 * backend returns RA_PLAYER_UNSUPPORTED for identity, position and seek until
 * a hardware-verified integration exists; the macOS mock backend implements
 * the whole contract for UI and logic testing.
 */
#ifndef READALONG_PLAYER_H
#define READALONG_PLAYER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_CAP_TRACK_ID    (1u << 0)  /* audio_id identifies the playing file */
#define RA_CAP_POSITION    (1u << 1)  /* position_ms is authoritative */
#define RA_CAP_PLAY_STATE  (1u << 2)  /* playing flag is authoritative */
#define RA_CAP_SEEK        (1u << 3)  /* seek_ms is supported */
#define RA_CAP_ALL         (RA_CAP_TRACK_ID | RA_CAP_POSITION | RA_CAP_PLAY_STATE | RA_CAP_SEEK)

typedef enum {
    RA_PLAYER_OK = 0,
    RA_PLAYER_UNSUPPORTED = -1,  /* SDK has no verified call for this */
    RA_PLAYER_NO_SESSION = -2,   /* nothing is playing/queued */
    RA_PLAYER_WRONG_AUDIO = -3,  /* playing file is not the chapter's audio */
    RA_PLAYER_ERROR = -4
} ra_player_result_t;

typedef struct {
    char audio_id[16];     /* manifest audio file id, e.g. "main" */
    int32_t position_ms;   /* authoritative media time */
    int32_t duration_ms;
    int32_t seek_serial;   /* increments when a seek or wake re-anchors */
    uint8_t playing;       /* 1 playing, 0 paused */
} ra_media_t;

typedef struct {
    void *ctx;
    const char *name;
    /* Bitmask of RA_CAP_* that this backend actually provides. */
    uint32_t (*caps)(void *ctx);
    /* Fill *out with an authoritative snapshot. Must not extrapolate from a
     * timer. Returns RA_PLAYER_UNSUPPORTED if identity/position/state are not
     * all available from the platform. */
    ra_player_result_t (*snapshot)(void *ctx, ra_media_t *out);
    /* Request a seek to media time target_ms. Returns RA_PLAYER_UNSUPPORTED
     * when the platform has no verified seek. Readback is done with snapshot(),
     * never by assuming the seek landed. */
    ra_player_result_t (*seek_ms)(void *ctx, int32_t target_ms);
    /* Advance backend state (mock clock, or poll hardware). May be NULL. */
    void (*tick)(void *ctx, uint32_t elapsed_ms);
} ra_player_t;

#ifdef __cplusplus
}
#endif
#endif /* READALONG_PLAYER_H */
