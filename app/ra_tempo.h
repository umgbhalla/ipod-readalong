#ifndef RA_TEMPO_H
#define RA_TEMPO_H

#include <stdint.h>

/* Two periods of a 65 Hz voice at 22050 Hz. All counts are mono samples. */
#define RA_TEMPO_WINDOW 680u

typedef struct {
    int16_t input[RA_TEMPO_WINDOW], output[RA_TEMPO_WINDOW];
    unsigned buffered, offset, remaining;
    int eof;
} ra_tempo_t;

typedef unsigned (*ra_tempo_read_t)(int16_t *dst, unsigned count);

/* Zero the state after every seek. A new percent takes effect after the
 * remaining synthesized samples. Unmodified source lookahead is retained.
 * read returns a short count only at EOF or on a decoder error. */
unsigned ra_tempo_pull(ra_tempo_t *t, unsigned percent, int16_t *dst,
                       unsigned count, ra_tempo_read_t read);

#endif
