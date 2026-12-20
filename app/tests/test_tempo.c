#include "ra_tempo.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define RATE 22050
static int16_t input[RATE * 2], output[RATE * 4 + 1], reference[RATE * 4 + 1];
static unsigned pos, size;

static unsigned read_pcm(int16_t *dst, unsigned count)
{
    if (count > size - pos) count = size - pos;
    memcpy(dst, input + pos, count * sizeof *dst);
    pos += count;
    return count;
}

static unsigned run(unsigned percent, unsigned chunk)
{
    ra_tempo_t t = {0};
    unsigned made = 0;
    const unsigned expected = (size * 100u + percent - 1u) / percent;
    pos = 0;
    output[expected] = 12345;
    for (;;) {
        unsigned want = expected + 1 - made;
        if (want > chunk) want = chunk;
        unsigned n = ra_tempo_pull(&t, percent, output + made, want, read_pcm);
        made += n;
        assert(made <= expected);
        if (n < want) break;
    }
    assert(pos == size && made == expected && !t.remaining && !t.buffered);
    assert(output[expected] == 12345);
    if (percent == 100) assert(!memcmp(input, output, size * sizeof *input));
    return made;
}

int main(void)
{
    static const int tones[] = { 70, 93, 111, 143, 165, 203, 237, 301, 350, 392 };
    size = RATE * 2;
    for (unsigned k = 0; k < sizeof tones / sizeof *tones; ++k) {
        for (unsigned i = 0; i < size; ++i)
            input[i] = (int16_t)(25000 * sin(6.283185307179586 * i * tones[k] / RATE));
        for (unsigned percent = 50; percent <= 200; percent *= 2) {
            unsigned n = run(percent, 3528);
            memcpy(reference, output, n * sizeof *output);
            assert(run(percent, 37) == n && !memcmp(reference, output, n * sizeof *output));
            unsigned crossings = 0;
            /* Ignore the final incomplete period. */
            for (unsigned i = 1; i < n - 256; ++i)
                crossings += output[i - 1] <= 0 && output[i] > 0;
            double hz = (double)crossings * RATE / (n - 256);
            printf("%3u%% %3d Hz -> %.2f Hz\n", percent, tones[k], hz);
            assert(fabs(hz - tones[k]) < tones[k] * 0.02);
        }
    }
    for (unsigned i = 0; i < size; ++i) input[i] = i & 1 ? INT16_MIN : INT16_MAX;
    for (size = 0; size <= 2 * RA_TEMPO_WINDOW; ++size)
        for (unsigned percent = 50; percent <= 200; percent *= 2)
            run(percent, 17);
    /* A speed change drains the previous blend before playing lookahead at
     * native rate. Each sample after the boundary must match the original. */
    for (unsigned percent = 50; percent <= 200; percent *= 4) {
        ra_tempo_t t = {0};
        size = RATE;
        for (unsigned i = 0; i < size; ++i) input[i] = (int16_t)i;
        pos = 0;
        assert(ra_tempo_pull(&t, percent, output, 501, read_pcm) == 501);
        unsigned boundary = 501 + t.remaining;
        unsigned source = boundary * percent / 100;
        assert(source == pos - t.buffered);
        unsigned n = 501 + ra_tempo_pull(&t, 100, output + 501, RATE * 2, read_pcm);
        assert(n == boundary + size - source);
        assert(!memcmp(output + boundary, input + source, (size - source) * sizeof *input));
    }
    puts("tempo tests passed");
    return 0;
}
