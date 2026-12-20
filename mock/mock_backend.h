/*
 * mock_backend.h — MOCK ReadAlong audio backend for the macOS frontend.
 *
 * This implements the full core/readalong_player.h surface (RA_CAP_ALL) with
 * an in-memory media clock. It is NOT hardware readback and NOT a real audio
 * player: position_ms only advances inside tick() by the elapsed real time the
 * host passes while playing. That makes the mock authoritative for UI/logic
 * tests while remaining clearly a mock (the UI badges it "MOCK").
 *
 * Optional: with enable_afplay the backend also spawns `afplay` via
 * fork/exec so a real audio file can be heard. The in-memory MOCK clock stays
 * the source of truth either way.
 */
#ifndef MOCK_BACKEND_H
#define MOCK_BACKEND_H

#include "readalong_player.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mock_backend mock_backend_t;

typedef struct {
    int32_t duration_ms;          /* audio file duration, >= 1 */
    const char *audio_id;         /* id reported when audio is correct, e.g. "main" */
    const char *wrong_audio_id;   /* id reported in --wrong-audio mode, e.g. "other" */
    int wrong_audio;              /* 1 = report wrong_audio_id instead of audio_id */
    int32_t start_ms;             /* initial clock position (clamped) */
    int playing;                  /* initial play state */
    const char *audio_path;       /* optional real audio file for afplay */
    int enable_afplay;            /* 0 = silent MOCK clock only (default) */
} mock_backend_opts_t;

mock_backend_t *mock_backend_create(const mock_backend_opts_t *opts);
void mock_backend_destroy(mock_backend_t *b);

/* ra_player_t vtable with ctx == b. Valid until mock_backend_destroy(). */
ra_player_t mock_backend_player(mock_backend_t *b);

/* ---- Test / scenario hooks (not part of ra_player_t) -------------------- */
void mock_backend_set_wrong_audio(mock_backend_t *b, int wrong_audio);
int mock_backend_set_playing(mock_backend_t *b, int playing);
/* Simulate a wake / external re-anchor: jump the media clock without going
 * through seek_ms, bump seek_serial, keep playing state. */
void mock_backend_reanchor(mock_backend_t *b, int32_t position_ms);
int32_t mock_backend_position(const mock_backend_t *b);
/* Narration rate (Settings speed): the clock advances elapsed * permille/1000. */
void mock_backend_set_speed(mock_backend_t *b, int permille);
int mock_backend_speed(const mock_backend_t *b);
int32_t mock_backend_duration(const mock_backend_t *b);
int mock_backend_playing(const mock_backend_t *b);
int32_t mock_backend_seek_serial(const mock_backend_t *b);
const char *mock_backend_audio_id(const mock_backend_t *b);
int32_t mock_backend_seek_count(const mock_backend_t *b);
int32_t mock_backend_last_seek_requested(const mock_backend_t *b);
int32_t mock_backend_last_seek_actual(const mock_backend_t *b);

#ifdef __cplusplus
}
#endif
#endif /* MOCK_BACKEND_H */
