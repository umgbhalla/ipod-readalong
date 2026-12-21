#ifndef RA_REFILL_H
#define RA_REFILL_H

#include "ra_audio.h"

/* UI facade. The decoder, output queue and their clock have one owner
 * at a time. The draw task never waits to refresh a playing snapshot. */
int ra_refill_open(const char *root, const ra_stream_info_t *info);
void ra_refill_close(void);
int ra_refill_start_at(int32_t ms);
int ra_refill_seek(int32_t ms);
int ra_refill_pause(void);
#define RA_REFILL_HAS_SPEED 1
int ra_refill_set_speed(unsigned percent);
/* Returns zero and the last UI snapshot if a refill owns the engine.
 * A cached snapshot must never receive a fresh trace timestamp. */
int ra_refill_get_state(ra_audio_state_t *out);
void ra_refill_frame(void);
/* UI task only, outside the engine gate. Give an active refill time to
 * finish during an expensive layout. No LVGL or input dispatch. */
void ra_refill_checkpoint(void);
/* A live P8 stream has a worker even before the surface is rebuilt. */
void ra_refill_service_checkpoint(void);
/* Cached PMU values shared by the local and P8 trace paths. Zero on failure. */
uint32_t ra_refill_battery_sample(void);
/* F2: hold the engine for one short UI-side storage read (a figure chunk) so
 * it never overlaps a refill. Never waits: 0 while the pump or a control owns
 * it, or while shutting down. Release at once after the read. */
int ra_refill_try_hold(void);
void ra_refill_release(void);

/* Called only from the serialized engine and the resident unload hook. */
int ra_refill_shutdown(void);
uint32_t ra_refill_ms(void);
void ra_refill_yield(void);
void ra_refill_log(const char *tag, uint32_t a, uint32_t b);

/* Trace breadcrumbs from code the pump thread may run (ra_audio_tick and
 * everything below it: RASEG, RAUND, RAPERF, RADEC, RAHWPOS, ...). The SDK
 * trace ring is single-writer, so once the worker is built in
 * (-DRA_REFILL_WORKER, together with ra_refill.c in SRCS) they go through
 * ra_refill_log, which defers them to the UI-side drain while in the pump and
 * writes directly otherwise. Tags must be string literals. */
#if defined(RA_REFILL_WORKER)
#define RA_TRACE(tag, a, b) ra_refill_log((tag), (a), (b))
#else
#define RA_TRACE(tag, a, b) hb_trace_log((tag), (a), (b))
#endif

#endif
