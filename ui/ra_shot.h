/*
 * ra_shot.h — on-device screen capture (docs/device-debugging.md).
 *
 * The iPod nano 7 has no live screen over USB, only disk mode. A capture
 * copies the exact panel pixels after a frame is complete (the post-render
 * hook, after transitions and direct blits) into one OS heap block, then
 * writes it to <dir>/NNNN.raw in small slices on later frames and finishes
 * with NNNN.txt (the sidecar: size, format, rotation, time, app sha, the
 * screen, theme, accent, heap, the last trace lines). A .raw without its
 * .txt is incomplete.
 *
 *   single  the next quiet frame (Vol+ and Vol- held together, two fingers
 *           held still for 1 s, or Settings > Diagnostics "In 3 s")
 *   burst   every frame that changed, for RA_SHOT_BURST_MS, at most
 *           RA_SHOT_BURST_MAX files (Settings > Diagnostics "Burst 60 s")
 *
 * Audio and frame rules: the copy and every file write need no voice
 * playing or a queued lead of at least RA_SHOT_MIN_LEAD_MS; files are never
 * written while a transition draws (busy). A single copy also waits for a
 * frame without a transition; a burst copies transition frames too (that
 * is what it is for: one memcpy after the frame is on the panel). One copy
 * buffer is taken from the OS heap at the copy (XRGB8888, else RGB565 when
 * the heap is short) and freed when the shot or burst is written.
 * Afterwards a 1 s "Captured" pill shows on the top layer; it is hidden
 * (and the panel redrawn) before any copy, so it is never in an image.
 *
 * Portability: lvgl.h and libc-free; the host supplies everything else.
 */
#ifndef RA_SHOT_H
#define RA_SHOT_H
#include "lvgl.h"
#include <stdint.h>

#define RA_SHOT_MIN_LEAD_MS   400
#define RA_SHOT_SLICE_BYTES   16384u        /* one file write per frame        */
#define RA_SHOT_TEXT_CAP      6144u         /* sidecar, in the same heap block */
#define RA_SHOT_HEAP_MARGIN   (128u * 1024u) /* left in the largest block      */
#define RA_SHOT_BURST_MS      60000u
#define RA_SHOT_BURST_MAX     40
#define RA_SHOT_PILL_MS       1000u
#define RA_SHOT_TRACE_LINES   64
#define RA_SHOT_KEYS_MS       250u          /* Vol+ and Vol- both held         */
#define RA_SHOT_HOLD_MS       1000u         /* two fingers held still          */
#define RA_SHOT_CLAIM_MS      200u          /* ... after this the press is ours */
#define RA_SHOT_STILL_PX      16

enum { RA_SHOT_XRGB8888 = 0, RA_SHOT_RGB565 = 1 };

typedef struct {
    void *(*alloc)(uint32_t bytes);
    void (*free)(void *p);
    uint32_t (*heap_largest)(void);
    int32_t (*lead_ms)(void);            /* queued voice lead, -1 when none plays */
    int (*busy)(void);                   /* a transition is drawing               */
    uint32_t (*now_ms)(void);
    uint32_t (*now_us)(void);            /* optional: slice timing          */
    /* The panel: XRGB8888 rows of *w pixels, *h rows, exactly as scanned out.
     * *rotation: degrees the logical screen is turned on it (0, 90, 270). */
    const uint32_t *(*panel)(int *w, int *h, int *rotation);
    int (*open)(const char *path);       /* one streamed file at a time */
    int (*write)(const void *data, uint32_t len);
    int (*close)(void);
    int (*save)(const char *path, const void *data, uint32_t len);
    void (*mkdir)(const char *path);
    int (*last_index)(const char *dir);  /* highest NNNN already there, -1 none */
    /* Extra "key=value\n" sidecar lines (screen, state, theme, accent, clock). */
    int (*describe)(char *out, int cap);
    /* The newest lines of the trace ring, oldest first, one per line. */
    int (*trace_tail)(char *out, int cap, int lines);
    void (*trace)(const char *tag, uint32_t a, uint32_t b);
    const char *dir;                     /* e.g. "/Data/ReadAlong/shots" */
    const char *app_sha;
} ra_shot_env_t;

typedef struct {
    uint32_t shots;          /* sidecars written                           */
    uint32_t failed;         /* copies refused (memory) or writes failed   */
    uint32_t slices;         /* raw writes                                 */
    uint32_t slice_us_max;   /* slowest raw write (host clock)             */
    uint32_t deferred;       /* frames a due copy or write waited (lead/busy) */
    int last_index;          /* NNNN of the last sidecar, -1 none          */
    int last_format;         /* RA_SHOT_*                                  */
} ra_shot_stats_t;

void ra_shot_init(const ra_shot_env_t *env);
/* Single capture delay_ms from now (0: the next quiet frame). */
void ra_shot_request(uint32_t delay_ms);
/* Burst: every changed frame for ms, at most max files (0: the defaults). */
void ra_shot_burst(uint32_t ms, int max);
/* The host drew pixels this frame (an LVGL flush or a direct blit). */
void ra_shot_changed(void);
/* Last thing in the post-render hook: copy when due, else one write step. */
void ra_shot_after_frame(void);
/* Per frame: the volume buttons. Both held RA_SHOT_KEYS_MS: a single shot. */
void ra_shot_keys(int vol_up, int vol_down);
/* Per frame: fingers down (n) and the first two (x0, y0, x1, y1). Returns 1
 * while two fingers held still own the gesture: the host cancels its press. */
int ra_shot_fingers(int n, const int32_t *xy);
/* A capture is armed, copied or being written. */
int ra_shot_active(void);
/* Unload: close the file, free the block, drop the pill. */
void ra_shot_stop(void);
void ra_shot_stats(ra_shot_stats_t *out);
/* Sidecar line written for a mode and the pill text (tests). */
const char *ra_shot_pill_text(void);
int ra_shot_pill_visible(void);

#endif
