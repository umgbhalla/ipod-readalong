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
void ra_refill_get_state(ra_audio_state_t *out);
void ra_refill_frame(void);

/* Called only from the serialized engine and the resident unload hook. */
int ra_refill_shutdown(void);
uint32_t ra_refill_ms(void);
void ra_refill_log(const char *tag, uint32_t a, uint32_t b);

#endif
