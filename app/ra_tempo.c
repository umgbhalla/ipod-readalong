/* Pitch-synchronous overlap-add for the reader's two speech speeds.
 * At 2x collapse two adjacent periods into one. At 0.5x insert a blend
 * that returns to the start of the second period. No resampling of the
 * speech and no error accumulation in the ratio of input to output. */
#include "ra_tempo.h"
#include <string.h>

#define MIN_PERIOD 55u       /* 400 Hz at 22050 samples/s */
#define STRIDE 4u

/* Minimize the mean absolute difference between neighboring periods.
 * Compare fractions without division. The sum fits 32 bits even for
 * alternating full-scale samples. Prefer the shorter period on ties. */
static unsigned closest(const int16_t *x, unsigned lo, unsigned hi)
{
    unsigned best = lo;
    uint32_t least = UINT32_MAX;
    for (unsigned p = lo; p <= hi; ++p) {
        uint32_t diff = 0;
        for (unsigned i = 0; i < p; ++i) {
            int d = (int)x[i] - x[i + p];
            diff += (uint32_t)(d < 0 ? -d : d);
        }
        if ((uint64_t)diff * best < (uint64_t)least * p) {
            best = p;
            least = diff;
            if (!diff) break;
        }
    }
    return best;
}

static unsigned period(const int16_t *x, unsigned n)
{
    unsigned hi = n / 2;
    if (hi < 2 * MIN_PERIOD) return closest(x, MIN_PERIOD, hi);
    /* Search at a quarter of the sample rate, then refine to one sample.
     * Averaging first avoids picking a period from every fourth sample. */
    int16_t coarse[RA_TEMPO_WINDOW / STRIDE];
    for (unsigned i = 0; i < n / STRIDE; ++i) {
        const int16_t *s = x + STRIDE * i;
        coarse[i] = (int16_t)(((int)s[0] + s[1] + s[2] + s[3]) >> 2);
    }
    unsigned p = STRIDE * closest(coarse, (MIN_PERIOD + STRIDE - 1) / STRIDE, hi / STRIDE);
    unsigned lo = p - STRIDE;
    return closest(x, lo < MIN_PERIOD ? MIN_PERIOD : lo, p + STRIDE < hi ? p + STRIDE : hi);
}

static void blend(int16_t *out, const int16_t *a, const int16_t *b, unsigned n)
{
    uint32_t step = (1u << 24) / n;
    for (unsigned i = 0, w = 0; i < n; ++i, w += step) {
        int delta = (int)b[i] - a[i];
        out[i] = (int16_t)(a[i] + ((delta * (int)(w >> 9) + 16384) >> 15));
    }
}

static void consume(ra_tempo_t *t, unsigned n)
{
    t->buffered -= n;
    if (t->buffered) memmove(t->input, t->input + n, t->buffered * sizeof(int16_t));
}

static void synthesize(ra_tempo_t *t, unsigned percent)
{
    const int16_t *x = t->input;
    unsigned n = t->buffered;
    t->offset = 0;
    if (n < 2 * MIN_PERIOD) {
        /* Less than 5 ms left. Drain exactly, including an odd last sample.
         * A final partial period has no full neighbor to overlap. */
        if (percent == 200) {
            t->remaining = (n + 1) / 2;
            for (unsigned i = 0; i < t->remaining; ++i)
                t->output[i] = x[2 * i];
        } else {
            t->remaining = 2 * n;
            for (unsigned i = 0; i < n; ++i)
                t->output[2 * i] = t->output[2 * i + 1] = x[i];
        }
        consume(t, n);
        return;
    }
    unsigned p = period(x, n);
    if (percent == 200) {
        blend(t->output, x, x + p, p);
        t->remaining = p;
        consume(t, 2 * p);
    } else {
        memcpy(t->output, x, p * sizeof(int16_t));
        blend(t->output + p, x + p, x, p);
        t->remaining = 2 * p;
        consume(t, p);
    }
}

unsigned ra_tempo_pull(ra_tempo_t *t, unsigned percent, int16_t *dst,
                       unsigned count, ra_tempo_read_t read)
{
    unsigned got = 0;
    while (got < count) {
        unsigned want = count - got;
        if (t->remaining) {
            unsigned n = t->remaining < want ? t->remaining : want;
            memcpy(dst + got, t->output + t->offset, n * sizeof(int16_t));
            t->offset += n;
            t->remaining -= n;
            got += n;
        } else if (percent == 100) {
            if (!t->buffered) return got + (t->eof ? 0 : read(dst + got, want));
            unsigned n = t->buffered < want ? t->buffered : want;
            memcpy(dst + got, t->input, n * sizeof(int16_t));
            consume(t, n);
            got += n;
        } else {
            if (!t->eof) {
                unsigned need = RA_TEMPO_WINDOW - t->buffered;
                unsigned n = read(t->input + t->buffered, need);
                t->buffered += n;
                t->eof = n < need;
            }
            if (!t->buffered) break;
            synthesize(t, percent);
        }
    }
    return got;
}
