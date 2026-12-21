/*
 * ra_transition.h — interactive edge-swipe transitions (goals F11).
 *
 * Like the stock iPod nano Settings swipe-back: once an edge drag is
 * recognised, the current screen and the destination are each rendered ONCE
 * into an RGB565 snapshot (two 240x432 buffers, 207,360 bytes each: the
 * owner's reserved pair, ra_trans_reserve, or else taken for the gesture
 * only). Every frame after that only blits:
 *
 *   - the current screen slides with the finger;
 *   - the destination sits underneath with parallax (1/3 speed) under a
 *     black dim that fades as it is uncovered;
 *   - a soft shadow strip (pre-rendered A8, RA_TR_SHADOW_PX) lies on the
 *     destination along the moving screen's leading edge.
 *
 * On a synchronous NanoApps surface the post-render callback writes a
 * complete opaque XRGB8888 frame before the compositor takes its copy.
 * Other displays render a full-screen overlay through LVGL. Both paths
 * use the same snapshots, dim and shadow.
 * Release past 1/3 of the distance, or a forward fling, completes with an
 * ease-out of at most RA_TR_SETTLE_MAX_MS; otherwise it springs back. The
 * owner performs the real screen switch at the release that completes, so
 * the state is the destination's at once and only the pixels settle. Then
 * the overlay is deleted and per-gesture snapshots freed: no timer runs
 * and nothing more is allocated while idle.
 *
 * Guard (north star): a transition starts only while the audio lead (env
 * lead_ms, when audio plays) is >= RA_TR_MIN_LEAD_MS; if it drops below
 * mid-gesture, the overlay is torn down at once (a drag falls back to the
 * instant swipe at release, a settle jumps to its end). An allocation
 * failure also falls back to the instant switch.
 *
 * Trace (env trace) at the end of each transition that started or was
 * refused:
 *   RATRANS  a = kind | outcome << 4 | play << 8 | snapshot ms << 16,
 *                b = min lead ms (0xffffffff when no audio played);
 *                play 0 finger drag, 1 played BACK, 2 played PUSH (F11b)
 *   RAFPS    a = frames drawn, b = ms from the first to the last frame
 *   RAFPSA   a = settle frames | worst settle frame gap ms << 16, b = settle ms
 *   RAFPSB   a = average overlay draw us, b = slowest overlay draw us
 *   RAFPSC   a = direct surface frames, b = first to last completion us
 *   RAFPSD   a = longest interval us, b = first to last settle completion us
 *   RATRDRAG a = first drag completion us, b = last drag completion us
 *   RATRSTEP a = completion us, b = offset | settling << 16 (RA_TR_PROFILE only)
 *   RATRFREE a = bytes released at unload, b = heap free after release
 *   RATRPOOL a = bytes reserved (0: refused), b = heap free after (ra_trans_reserve)
 *   RATRHEAP a = heap free before the snapshots, b = heap free after they
 *                were freed (env heap_free; 0 when unknown)
 *   RATRSW   a = kind | play << 8, b = us the owner's switch took between
 *                the two snapshots (played transitions only, F11b)
 *
 * Portability: lvgl.h + LVGL's private draw headers, no libc.
 */
#ifndef RA_TRANSITION_H_INCLUDED
#define RA_TRANSITION_H_INCLUDED

#include "lvgl.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_TR_W               240
#define RA_TR_H               432
#define RA_TR_SNAP_BYTES      (RA_TR_W * RA_TR_H * 2)   /* one RGB565 snapshot */
/* The moving layer's shadow is the const L3 profile of the edge it shows
 * (ui/ra_depth.h ra_depth_profile: 10 to 16 px, Light x 0.45), read per
 * line from .rodata (docs/ux/depth-system.md 6.4). */
#define RA_TR_SHADOW_PX       26      /* longest profile (E3 Dark down, 25) */
#define RA_TR_DIM_MAX_OPA     64      /* covered layer x0.749 at full cover (depth-system 6.3) */
#define RA_TR_PARALLAX_DIV    3       /* destination moves at 1/3 speed */
#define RA_TR_SETTLE_MAX_MS   200
#define RA_TR_SETTLE_MIN_MS   60
#define RA_TR_FLING_PX_S      180     /* forward speed at release that completes */
#define RA_TR_FLING_MIN_PX    40      /* ... once the drag is at least this long */
#define RA_TR_VEL_WINDOW_MS   100     /* release speed is measured over this window */
#define RA_TR_MIN_LEAD_MS     400     /* audio lead needed to animate */

/* Kinds: which screen slides where. */
#define RA_TR_NONE      0
#define RA_TR_LIBRARY   1   /* right from the left edge: reader slides right over the Library */
#define RA_TR_CONTENTS  2   /* up from the bottom strip: reader slides up over Contents */
#define RA_TR_SETTINGS  3   /* down from the top bar: reader slides down over Settings */
#define RA_TR_ZOOM      4   /* F11b, played only: the figure viewer grows from its row */
/* The portrait drawer (Rev 4, depth-system 6.1): an L3 sheet rising from the
 * bottom over the page, which dims under it by up to x0.749. The sheet's rest
 * top is ra_trans_set_sheet_top() (110: 322 px tall). SHEET opens (finger
 * travel = how far the sheet rose; dest = the screen with the sheet open),
 * SHEET_DOWN closes (travel = how far it dropped; dest = the screen without
 * it). Same snapshots, commit rule, settle and lead guard as the slides. */
#define RA_TR_SHEET     5
#define RA_TR_SHEET_DOWN 6
#define RA_TR_HOME      7   /* F11c: right from the left edge: the Library slides right over Home */

/* F11c Home: the destination is the Home screen the platform copied at
 * launch (hb_launch_snapshot: 240 x 432 RGB565, top row first). The owner
 * keeps that buffer, at least RA_TR_HOME_BYTES (one snapshot plus one row of
 * slack for LVGL's sub-image description), for the whole session and hands
 * it over with ra_trans_set_home; the transition only borrows it. Without
 * one (older resident, failed copy, low heap) the Library slides over the
 * plain Home wallpaper colour instead, in a buffer held only during the
 * gesture. A committed release is parked: the overlay stays on the Home
 * picture (no redraw, input swallowed) while RetailOS navigates, for at most
 * RA_TR_HOME_PARK_MS; if the app is still in front then, the Library
 * returns. */
#define RA_TR_HOME_BYTES      (RA_TR_SNAP_BYTES + RA_TR_W * 2)
/* One reserved slide buffer: a screen plus one row of the wider layout
 * (432 px in landscape, F13), 384 B over the portrait-only size. */
#define RA_TR_MAX_W           (RA_TR_W > RA_TR_H ? RA_TR_W : RA_TR_H)
#define RA_TR_SLOT_BYTES      (RA_TR_SNAP_BYTES + RA_TR_MAX_W * 2)
#define RA_TR_HOME_FILL       0x39c7u   /* RetailOS 1.1.2 Home wallpaper (RGB565) */
#define RA_TR_HOME_PARK_MS    1500

/* F11b played transitions (no finger): ra_trans_play / ra_trans_zoom.
 *   RA_TR_PLAY_BACK  the current screen leaves along kind's direction and
 *                    uncovers the new one underneath (the picture of a
 *                    completed edge swipe: Back, Contents / Settings open);
 *   RA_TR_PLAY_PUSH  the reverse: the new screen comes in over the current
 *                    one (Library -> reader, Contents -> chapter, Done).
 * For RA_TR_ZOOM, PUSH grows the new screen out of a rect (the row) and
 * BACK shrinks the current one back into it. RATRANS a bits 8..11 carry
 * 0 for a finger drag, 1 BACK, 2 PUSH. */
#define RA_TR_PLAY_BACK 0
#define RA_TR_PLAY_PUSH 1

/* Outcomes (RATRANS a bits 4..7). */
#define RA_TR_OUT_NONE       0
#define RA_TR_OUT_DONE       1   /* released past 1/3 or flung: completed */
#define RA_TR_OUT_SPRING     2   /* released short: sprang back */
#define RA_TR_OUT_SNAP_LEAD  3   /* lead dropped mid-gesture: torn down at once */
#define RA_TR_OUT_NO_MEM     4   /* snapshot allocation failed: instant switch */
#define RA_TR_OUT_LOW_LEAD   5   /* lead too low at the start: instant switch */
#define RA_TR_OUT_ABORT      6   /* owner aborted (new press, destroy) */
#define RA_TR_OUT_HOME_REFUSED 7 /* F11c: released past 1/3 but the Home request failed: sprang back */

/* Why a gesture or a played switch ended up instant (feedback 3): every
 * fallback path names itself once in a "RATRANS reason=" trace (the trace
 * sink gets tag "RATRANS", a = RA_TR_WHY_MARK | why << 8 | kind, b = detail). */
#define RA_TR_WHY_MARK       0xEE000000u
#define RA_TR_WHY_NONE       0
#define RA_TR_WHY_SETTING    1   /* Transitions: Instant */
#define RA_TR_WHY_DISABLED   2   /* ra_trans_set_enabled(0) (no surface, host) */
#define RA_TR_WHY_HELD       3   /* a hold came first (long press) */
#define RA_TR_WHY_LATE       4   /* the move came after RA_UI_SWIPE_MAX_MS */
#define RA_TR_WHY_PANEL      5   /* a panel is up or the reader is hidden */
#define RA_TR_WHY_AXIS       6   /* the first move past the slop did not match an edge (detail: x0 << 16 | y0) */
#define RA_TR_WHY_LEAD       7   /* audio lead too low */
#define RA_TR_WHY_NO_MEM     8   /* snapshot allocation failed (detail: heap free) */
#define RA_TR_WHY_ABORT      9   /* a snapshot render failed or the owner aborted */
#define RA_TR_WHY_BUSY      10   /* a switch inside a switch */
#define RA_TR_WHY_EVENT     11   /* the release came without a dragged slide (detail: x0 << 16 | dx) */
#define RA_TR_WHY_COUNT     12
void ra_trans_why(int kind, int why, uint32_t detail);
const char *ra_trans_why_name(int why);
/* The last reason noted (RA_TR_WHY_*), and how often each was. */
int ra_trans_last_why(void);
uint32_t ra_trans_why_count(int why);

typedef struct {
    /* Snapshot memory (device: the OS heap; default lv_malloc / lv_free).
     * alloc may return NULL: the transition then falls back. */
    void *(*alloc)(uint32_t bytes);
    void (*free)(void *p);
    /* Optional: free heap bytes, for RATRHEAP. */
    uint32_t (*heap_free)(void);
    /* Optional: queued audio lead in ms, or < 0 when no audio plays. */
    int32_t (*lead_ms)(void);
    /* Optional: a microsecond clock (default lv_tick_get() * 1000). */
    uint32_t (*now_us)(void);
    /* Optional: trace sink for RATRANS / RAFPS / RAFPSA / RATRHEAP. */
    void (*trace)(const char *tag, uint32_t a, uint32_t b);
    /* Optional synchronous XRGB8888 surface. The owner calls ra_trans_present
     * after every LVGL pump, before handing this buffer to the compositor. */
    void *surface;
    /* Optional: a per-gesture allocation failed (no reserved pair). Free
     * what the owner can spare (the Home picture) and return nonzero to
     * have it tried once more. */
    int (*reclaim)(uint32_t bytes);
    /* Optional: called before a screen is snapshotted. A snapshot is the
     * screen at rest: the owner drops transient press looks here (the
     * hold-over a tap leaves, ra_w_clear_held), else the slide carries a
     * pressed control along. */
    void (*at_rest)(void);
} ra_trans_env_t;

typedef struct {
    int kind;
    int outcome;             /* RA_TR_OUT_* */
    int committed;           /* the release completed (owner switched) */
    uint32_t frames;         /* overlay frames drawn */
    uint32_t ms;             /* first to last frame */
    uint32_t settle_frames;  /* frames drawn while settling after the release */
    uint32_t settle_ms;
    uint32_t worst_gap_ms;   /* worst gap between settle frames */
    uint32_t snap_us;        /* both snapshots rendered (not the switch) */
    uint32_t heap_before;    /* env heap_free before the snapshots */
    uint32_t heap_during;    /* ... while they were held */
    uint32_t heap_after;     /* ... after they were freed */
    uint32_t bytes;          /* bytes held during the gesture */
    int32_t min_lead_ms;     /* lowest lead seen, -1 when no audio */
    int max_offset;          /* furthest the screen moved (px) */
    int play;                /* 0 finger drag, 1 played BACK, 2 played PUSH */
    uint32_t switch_us;      /* played: the owner's switch between the snapshots */
    uint32_t blit_parts;     /* overlay draws (a frame can be several parts) */
    uint32_t blit_us_sum;    /* time spent drawing them */
    uint32_t blit_us_max;    /* the slowest one */
    uint32_t direct_parts;   /* ... of which took the direct 32-bit blit */
    uint32_t surface_frames; /* full, distinct frames completed in the post hook */
    uint32_t elapsed_us, worst_us, settle_span_us;
} ra_trans_stats_t;

/* Install the environment (copied). NULL restores the defaults. */
void ra_trans_set_env(const ra_trans_env_t *env);
const ra_trans_env_t *ra_trans_env(void);

/* The owner shows (on = 1) or restores (on = 0) the destination of kind on
 * the screen, for the one destination snapshot. Returns 0 when it cannot. */
typedef int (*ra_trans_dest_fn)(void *ctx, int kind, int on);

/* Start a transition of kind over screen: snapshot the screen as it is, call
 * dest(ctx, kind, 1), snapshot again, dest(ctx, kind, 0), then show the
 * overlay at offset 0. Returns 1 when the overlay is up, 0 when the owner
 * must keep its instant behaviour (see ra_trans_last()->outcome). */
int ra_trans_begin(int kind, lv_obj_t *screen, ra_trans_dest_fn dest, void *ctx);
void ra_trans_present(void);
/* Final unload only, when no more draws are possible. Releases the OS
 * blocks without calling into LVGL on the resident's teardown task. */
void ra_trans_unload(void);

/* The finger's travel toward the destination (px, clamped to the distance). */
void ra_trans_drag(int travel);

/* The finger lifted. Returns 1: completes (the owner switches now, then
 * calls ra_trans_raise()), 0: springs back, -1: no transition is being
 * dragged (the owner decides as without transitions). */
int ra_trans_release(void);

/* Pure decision used by ra_trans_release: completes when travel >= dist/3,
 * or when the forward speed is >= RA_TR_FLING_PX_S after RA_TR_FLING_MIN_PX. */
int ra_trans_commits(int kind, int travel, int speed_px_s);

/* F11b: the owner's real switch, run once inside a played transition between
 * the two snapshots. Returns nonzero when the screen changed (0: nothing to
 * animate, e.g. the book failed to open). It may destroy the caller's UI. */
typedef int (*ra_trans_switch_fn)(void *ctx);

/* Settings > Transitions: 1 Slide (default), 0 Instant. Played transitions
 * then just switch. (Edge drags read the reader's own setting.) */
void ra_trans_set_enabled(int on);
int ra_trans_enabled(void);

/* Play a slide of kind (RA_TR_LIBRARY / CONTENTS / SETTINGS) in direction
 * push (RA_TR_PLAY_*): snapshot the screen, sw(ctx) (always called exactly
 * once, also when refused), snapshot again, then settle over
 * RA_TR_SETTLE_MAX_MS with the same blit, dim, shadow and lead guard as a
 * drag. The lead is checked before the switch and again after it (a switch
 * that restarts the audio leaves it instant). Returns 1 when the overlay
 * animates, 0 when the switch was instant (disabled, low lead, no memory,
 * nothing changed). A play inside a running switch just switches. */
int ra_trans_play(int kind, int push, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx);

/* The figure viewer zoom: push grows the new screen from row (screen
 * coordinates) to full size over the dimmed current one; back shrinks the
 * current screen into row over the new one. row NULL plays a Library-axis
 * slide instead. Same return and guard as ra_trans_play. */
int ra_trans_zoom(int push, const lv_area_t *row, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx);

/* The kind of the played transition whose switch is running right now
 * (between its two snapshots), else RA_TR_NONE. The owner can defer work
 * that would only delay the first frame (a position write). */
int ra_trans_switching(void);

/* The drawer: its rest top in screen px (default 110). */
void ra_trans_set_sheet_top(int top);
/* F13: the logical screen the slides run on (240 x 432 or 432 x 240, the
 * same pixels, so the reserved pair serves both). A slide in flight ends
 * first. 0 for another size. */
int ra_trans_set_size(int w, int h);
int ra_trans_sheet_top(void);
/* Played drawer: open (1) rises the sheet that sw(ctx) shows, close (0)
 * drops it. Same return and guard as ra_trans_play. */
int ra_trans_sheet(int open, lv_obj_t *screen, ra_trans_switch_fn sw, void *ctx);
/* ---- F11c: out to Home ---------------------------------------------------
 * The Home picture (RA_TR_HOME_BYTES or more, RGB565) or NULL for the plain
 * wallpaper colour. Borrowed, never freed here. */
void ra_trans_set_home(const void *rgb565);
const void *ra_trans_home(void);

/* Start the Home slide over screen (the Library): one snapshot of the screen
 * as it is, the Home picture under it. Same guard, refusals and return as
 * ra_trans_begin; follow with ra_trans_drag. */
int ra_trans_begin_home(lv_obj_t *screen);

/* The owner's Home request (hb_app_request_home): 1 when queued. */
typedef int (*ra_trans_home_fn)(void *ctx);

/* Release of a Home slide. Past 1/3 or a fling calls request(ctx) once:
 * accepted, the Library settles off and the overlay parks on Home (returns
 * 1); refused (0, RA_TR_OUT_HOME_REFUSED) or short, it springs back
 * (returns 0). -1: no Home slide is being dragged. */
int ra_trans_release_home(ra_trans_home_fn request, void *ctx);

/* 1 while a committed Home slide holds the Home picture on screen. */
int ra_trans_parked(void);

/* After a committed drag, refresh the preview from the live destination
 * and keep the moving layer above it. */
void ra_trans_raise(void);

/* Tear down at once (no animation). Safe when idle. */
void ra_trans_abort(void);

int ra_trans_active(void);     /* overlay up (dragging or settling) */
int ra_trans_dragging(void);   /* overlay up and the finger down */
int ra_trans_kind(void);
int ra_trans_offset(void);     /* current offset (px) */
int ra_trans_distance(int kind);   /* 240 or 432 */
lv_obj_t *ra_trans_overlay(void);
/* The last finished (or refused) transition. */
const ra_trans_stats_t *ra_trans_last(void);
/* Transitions finished since start, by outcome (index RA_TR_OUT_*). */
uint32_t ra_trans_count(int outcome);
/* Bytes the running transition holds (0 when idle), reserved or not. */
uint32_t ra_trans_bytes_held(void);

/* The reserved pair: both snapshot buffers (2 x (RA_TR_SNAP_BYTES + one
 * row)) taken once from env alloc and kept until ra_trans_unload, so no
 * slide allocates per gesture (the device heap is too fragmented for that
 * once a book, its audio and figures are in). All or nothing: 1 when held
 * (traced RATRPOOL a = bytes or 0, b = heap free). Without it every slide
 * allocates its pair, as before. */
int ra_trans_reserve(void);
int ra_trans_reserved(void);
uint32_t ra_trans_reserve_bytes(void);
/* Idle snapshots can hold edge rows (0) and glyph coverage (1). Reacquire
 * before each use. NULL or a new generation invalidates all saved pixels. */
void *ra_trans_scratch(unsigned slot, uint32_t bytes, uint32_t *generation);

#ifdef __cplusplus
}
#endif
#endif /* RA_TRANSITION_H_INCLUDED */
