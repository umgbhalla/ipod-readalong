/*
 * mock_backend.c — MOCK ReadAlong audio backend (ra_player_t, RA_CAP_ALL).
 *
 * MOCK semantics:
 *   - position_ms is an in-memory integer clock advanced ONLY by tick(ctx,
 *     elapsed_ms) with the real elapsed milliseconds measured by the host
 *     while playing. snapshot() never extrapolates from a wall timer.
 *   - seek_ms(target) clamps to [0, duration_ms], stores the landed position,
 *     increments seek_serial and records requested vs actual for logs.
 *   - audio_id is fixed per backend instance ("main" normally, something else
 *     with --wrong-audio so the reader can exercise the wrong-track path).
 *   - pause/resume are plain play-state changes; no audio hardware is read.
 *
 * Optional afplay: when enabled, the same play/pause/seek calls also
 * fork/exec `afplay` so the file is audible. It is best-effort only: afplay
 * has no seek flag, so after a seek it restarts from the beginning of the
 * file. The MOCK media clock is still what the UI follows.
 */
#define _POSIX_C_SOURCE 200809L

#include "mock_backend.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

struct mock_backend {
    char correct_id[16];
    char wrong_id[16];
    int wrong_audio;

    int32_t position_ms;
    int32_t duration_ms;
    int32_t seek_serial;
    uint8_t playing;

    int32_t seek_count;
    int32_t last_req_ms;
    int32_t last_actual_ms;

    int speed_permille;   /* narration rate (Settings speed); 1000 = 1x */
    int32_t speed_carry;  /* sub-ms remainder of rate * elapsed */

    /* optional real audio (best effort, never the playhead source) */
    int afplay_enabled;
    char audio_path[1024];
    pid_t afplay_pid;
};

/* ---- optional afplay helper --------------------------------------------- */

static void afplay_stop(mock_backend_t *b)
{
    if(b->afplay_pid > 0) {
        kill(b->afplay_pid, SIGTERM);
        /* Reap without blocking the UI for long. */
        waitpid(b->afplay_pid, NULL, WNOHANG);
        b->afplay_pid = -1;
    }
}

static void afplay_reap(mock_backend_t *b)
{
    if(b->afplay_pid > 0) {
        int status = 0;
        pid_t r = waitpid(b->afplay_pid, &status, WNOHANG);
        if(r == b->afplay_pid) b->afplay_pid = -1;
    }
}

static void afplay_start(mock_backend_t *b)
{
    if(!b->afplay_enabled || b->audio_path[0] == '\0') return;
    afplay_stop(b);
    if(!b->playing) return;
    int32_t remaining = b->duration_ms - b->position_ms;
    if(remaining <= 0) return;

    /* afplay has no start-offset flag; it plays from the file start. */
    char secs[32];
    snprintf(secs, sizeof(secs), "%d.%03d", (int)(b->duration_ms / 1000),
             (int)(b->duration_ms % 1000));

    pid_t pid = fork();
    if(pid == 0) {
        /* Child: silence stdio, then exec afplay. */
        execlp("afplay", "afplay", "-t", secs, b->audio_path, (char *)NULL);
        _exit(127);
    }
    else if(pid > 0) {
        b->afplay_pid = pid;
    }
}

/* ---- ra_player_t implementation ----------------------------------------- */

static uint32_t mock_caps(void *ctx)
{
    (void)ctx;
    return RA_CAP_ALL;
}

static ra_player_result_t mock_snapshot(void *ctx, ra_media_t *out)
{
    mock_backend_t *b = (mock_backend_t *)ctx;
    if(b == NULL || out == NULL) return RA_PLAYER_ERROR;

    memset(out, 0, sizeof(*out));
    snprintf(out->audio_id, sizeof(out->audio_id), "%s",
             b->wrong_audio ? b->wrong_id : b->correct_id);
    out->position_ms = b->position_ms;
    out->duration_ms = b->duration_ms;
    out->seek_serial = b->seek_serial;
    out->playing = b->playing;
    return RA_PLAYER_OK;
}

static ra_player_result_t mock_seek_ms(void *ctx, int32_t target_ms)
{
    mock_backend_t *b = (mock_backend_t *)ctx;
    if(b == NULL) return RA_PLAYER_ERROR;

    int32_t landed = target_ms;
    if(landed < 0) landed = 0;
    if(landed > b->duration_ms) landed = b->duration_ms;

    b->last_req_ms = target_ms;
    b->last_actual_ms = landed;
    b->seek_count++;
    b->position_ms = landed;
    b->seek_serial++;
    if(b->playing) afplay_start(b);   /* best-effort restart */
    return RA_PLAYER_OK;
}

static void mock_tick(void *ctx, uint32_t elapsed_ms)
{
    mock_backend_t *b = (mock_backend_t *)ctx;
    if(b == NULL) return;

    afplay_reap(b);
    if(!b->playing || elapsed_ms == 0) return;

    int64_t scaled = (int64_t)elapsed_ms * (b->speed_permille > 0 ? b->speed_permille : 1000) + b->speed_carry;
    b->speed_carry = (int32_t)(scaled % 1000);
    int64_t next = (int64_t)b->position_ms + scaled / 1000;
    if(next >= (int64_t)b->duration_ms) {
        b->position_ms = b->duration_ms;
        b->playing = 0;   /* natural end of media */
        afplay_stop(b);
    }
    else {
        b->position_ms = (int32_t)next;
    }
}

/* ---- lifecycle ----------------------------------------------------------- */

mock_backend_t *mock_backend_create(const mock_backend_opts_t *opts)
{
    if(opts == NULL || opts->duration_ms <= 0) return NULL;

    mock_backend_t *b = (mock_backend_t *)calloc(1, sizeof(*b));
    if(b == NULL) return NULL;

    snprintf(b->correct_id, sizeof(b->correct_id), "%s",
             opts->audio_id ? opts->audio_id : "main");
    snprintf(b->wrong_id, sizeof(b->wrong_id), "%s",
             opts->wrong_audio_id ? opts->wrong_audio_id : "other");
    b->wrong_audio = opts->wrong_audio ? 1 : 0;
    b->duration_ms = opts->duration_ms;
    b->position_ms = opts->start_ms;
    if(b->position_ms < 0) b->position_ms = 0;
    if(b->position_ms > b->duration_ms) b->position_ms = b->duration_ms;
    b->seek_serial = 0;
    b->playing = opts->playing ? 1 : 0;
    b->seek_count = 0;
    b->last_req_ms = b->position_ms;
    b->last_actual_ms = b->position_ms;
    b->afplay_pid = -1;
    b->afplay_enabled = opts->enable_afplay ? 1 : 0;
    if(opts->audio_path) {
        snprintf(b->audio_path, sizeof(b->audio_path), "%s", opts->audio_path);
    }
    return b;
}

void mock_backend_destroy(mock_backend_t *b)
{
    if(b == NULL) return;
    afplay_stop(b);
    free(b);
}

ra_player_t mock_backend_player(mock_backend_t *b)
{
    ra_player_t p;
    p.ctx = b;
    p.name = "mock";
    p.caps = mock_caps;
    p.snapshot = mock_snapshot;
    p.seek_ms = mock_seek_ms;
    p.tick = mock_tick;
    return p;
}

/* ---- hooks --------------------------------------------------------------- */

void mock_backend_set_wrong_audio(mock_backend_t *b, int wrong_audio)
{
    if(b) b->wrong_audio = wrong_audio ? 1 : 0;
}

int mock_backend_set_playing(mock_backend_t *b, int playing)
{
    if(b == NULL) return 0;
    playing = playing ? 1 : 0;
    if(b->playing == playing) return b->playing;
    b->playing = (uint8_t)playing;
    if(playing) afplay_start(b);
    else afplay_stop(b);
    return b->playing;
}

void mock_backend_reanchor(mock_backend_t *b, int32_t position_ms)
{
    if(b == NULL) return;
    if(position_ms < 0) position_ms = 0;
    if(position_ms > b->duration_ms) position_ms = b->duration_ms;
    b->position_ms = position_ms;
    b->seek_serial++;
}

void mock_backend_set_speed(mock_backend_t *b, int permille)
{
    if(b == NULL) return;
    b->speed_permille = permille > 0 ? permille : 1000;
    b->speed_carry = 0;
}

int mock_backend_speed(const mock_backend_t *b)
{
    return (b && b->speed_permille > 0) ? b->speed_permille : 1000;
}

int32_t mock_backend_position(const mock_backend_t *b)
{
    return b ? b->position_ms : 0;
}

int32_t mock_backend_duration(const mock_backend_t *b)
{
    return b ? b->duration_ms : 0;
}

int mock_backend_playing(const mock_backend_t *b)
{
    return b ? (int)b->playing : 0;
}

int32_t mock_backend_seek_serial(const mock_backend_t *b)
{
    return b ? b->seek_serial : 0;
}

const char *mock_backend_audio_id(const mock_backend_t *b)
{
    if(b == NULL) return "";
    return b->wrong_audio ? b->wrong_id : b->correct_id;
}

int32_t mock_backend_seek_count(const mock_backend_t *b)
{
    return b ? b->seek_count : 0;
}

int32_t mock_backend_last_seek_requested(const mock_backend_t *b)
{
    return b ? b->last_req_ms : 0;
}

int32_t mock_backend_last_seek_actual(const mock_backend_t *b)
{
    return b ? b->last_actual_ms : 0;
}
