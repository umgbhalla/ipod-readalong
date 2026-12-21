/* Compare an uninterrupted NanoEmu E1 WAV to one continuous minimp3 decode.
 * cc -O2 -ffp-contract=off -Ithird_party tools/pcm_check.c app/minimp3_impl.c -o build/pcm_check
 * build/pcm_check [--mono|--stereo] [--prefix-frames N] [--start-ms MS] out.wav audio/seg/s*.mp3
 * For a soak stopped during playback, supply the exact 44100 Hz frame
 * count from the mixer exit event. The default still requires book EOF.
 * For 0.5x and 2x, also compile with -DRA_PCM_TEMPO app/ra_tempo.c and
 * use --speed 50 or --speed 200 before the path to the recording.
 * Repeat --at OUTPUT_FRAME PERCENT for changes within a run (RATEMPO b a).
 * For a cold resume supply the exact initial media ms. Decode continuously
 * from segment zero and discard samples strictly before that time.
 * Expect the default stream_prep format, four preroll frames, no later seek,
 * full volume, and a single 80 ms start fade. No time alignment or tolerance.
 * Require one conversion for the entire capture, including all segment joins. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef RA_PCM_TEMPO
#include "../app/ra_tempo.h"
#endif
#include "minimp3.h"

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "invalid input: %s\n", #x); exit(2); } } while (0)
#define PREROLL 4

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Keep one MP3 reservoir across all segment files. Feed the reference
 * transform in independent chunks, with no app player or SFX descriptors. */
static int files;
static char **paths;

static unsigned source(int16_t *dst, unsigned want)
{
    static uint8_t buf[262144 + 1], tail[PREROLL * 2048];
    static mp3dec_t decoder;
    static mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    static int size, pos, starts[PREROLL], count, available;
    unsigned got = 0;
    while (got < want) {
        if (available) {
            unsigned n = want - got;
            if (n > (unsigned)available) n = (unsigned)available;
            memcpy(dst + got, pcm + 576 - available, n * sizeof *dst);
            available -= n;
            got += n;
            continue;
        }
        if (pos == size) {
            if (!files) break;
            int overlap = 0;
            if (size) {
                REQUIRE(count >= PREROLL);
                overlap = size - starts[count % PREROLL];
                REQUIRE(overlap <= (int)sizeof tail);
                memcpy(tail, buf + size - overlap, overlap);
            }
            FILE *mp3 = fopen(*paths++, "rb");
            REQUIRE(mp3);
            --files;
            size = (int)fread(buf, 1, sizeof buf, mp3);
            REQUIRE(size > overlap && size < (int)sizeof buf && feof(mp3) && !ferror(mp3));
            fclose(mp3);
            REQUIRE(!memcmp(buf, tail, overlap));
            pos = overlap;
            count = 0;
        }
        starts[count++ % PREROLL] = pos;
        mp3dec_frame_info_t fi = {0};
        available = mp3dec_decode_frame(&decoder, buf + pos, size - pos, pcm, &fi);
        REQUIRE(available == 576 && fi.hz == 22050 && fi.channels == 1);
        REQUIRE(!fi.frame_offset && fi.frame_bytes > 0 && fi.frame_bytes <= size - pos);
        pos += fi.frame_bytes;
    }
    return got;
}

#ifdef RA_PCM_TEMPO
static unsigned parse_speed(const char *arg)
{
    REQUIRE(!strcmp(arg, "50") || !strcmp(arg, "100") || !strcmp(arg, "200"));
    return (unsigned)atoi(arg);
}
#endif

int main(int argc, char **argv)
{
    int force = -1;
    if (argc > 1 && (!strcmp(argv[1], "--mono") || !strcmp(argv[1], "--stereo"))) {
        force = !strcmp(argv[1], "--mono");
        ++argv;
        --argc;
    }
    uint64_t prefix = 0;
    if (argc > 2 && !strcmp(argv[1], "--prefix-frames")) {
        REQUIRE(*argv[2] && strspn(argv[2], "0123456789") == strlen(argv[2]));
        prefix = strtoull(argv[2], NULL, 10);
        REQUIRE(prefix && prefix <= (UINT32_MAX - 36u) / 4);
        argv += 2;
        argc -= 2;
    }
    uint64_t start_ms = 0;
    if (argc > 2 && !strcmp(argv[1], "--start-ms")) {
        REQUIRE(*argv[2] && strspn(argv[2], "0123456789") == strlen(argv[2]));
        start_ms = strtoull(argv[2], NULL, 10);
        REQUIRE(start_ms <= INT32_MAX);
        argv += 2;
        argc -= 2;
    }
#ifdef RA_PCM_TEMPO
    ra_tempo_t tempo = {0};
    unsigned speed = 100;
    if (argc > 2 && !strcmp(argv[1], "--speed")) {
        speed = parse_speed(argv[2]);
        argc -= 2;
        argv += 2;
    }
    char **change = argv + 1;
    while (argc > 3 && !strcmp(argv[1], "--at")) {
        argc -= 3;
        argv += 3;
    }
    if (speed != 100 || change != argv + 1) {
        REQUIRE(force != 0);
        force = 1;
    }
#endif
    REQUIRE(argc >= 3);
    files = argc - 2;
    paths = argv + 2;
    FILE *wav = fopen(argv[1], "rb");
    uint8_t header[44];
    REQUIRE(wav && fread(header, 1, 44, wav) == 44);
    REQUIRE(!memcmp(header, "RIFF", 4) && !memcmp(header+8, "WAVEfmt ", 8));
    REQUIRE(le32(header+16) == 16 && le32(header+20) == 0x20001);
    REQUIRE(le32(header+24) == 44100 && le32(header+32) == 0x100004);
    REQUIRE(!memcmp(header+36, "data", 4));
    uint32_t bytes = le32(header+40);
    REQUIRE(bytes && bytes % 4 == 0 && le32(header+4) == bytes + 36u);
    REQUIRE(!prefix || bytes / 4 == prefix);

    /* Offsets are in the 22050 Hz source, before tempo, fade and upsampling. */
    uint64_t skip = (start_ms * 22050 + 999) / 1000;
    while (skip) {
        int16_t discarded[576];
        unsigned n = skip > 576 ? 576 : (unsigned)skip;
        REQUIRE(source(discarded, n) == n);
        skip -= n;
    }
    uint64_t frames = 0;
    struct { uint64_t wrong, first; uint32_t expected, actual; } match[2] = {0};
    int previous = 0;
    while (!prefix || frames < prefix) {
        int16_t pcm[576];
#ifdef RA_PCM_TEMPO
        unsigned want = 576;
        while (change != argv + 1) {
            char *end;
            uint64_t frame = strtoull(change[1], &end, 0);
            REQUIRE(end != change[1] && !*end && frame >= frames / 2);
            uint64_t left = frame - frames / 2;
            if (left) {
                if (left < want) want = (unsigned)left;
                break;
            }
            REQUIRE(!tempo.remaining);
            speed = parse_speed(change[2]);
            change += 3;
        }
        unsigned n = ra_tempo_pull(&tempo, speed, pcm, want, source);
#else
        unsigned n = source(pcm, 576);
#endif
        if (!n) break;
        uint8_t actual[576 * 2 * 4];
        unsigned count = n * 2;
        /* Exit can split the two output samples of one source sample. */
        if (prefix && count > prefix - frames) count = (unsigned)(prefix - frames);
        REQUIRE(fread(actual, 4, count, wav) == count);
        for (unsigned j = 0; j < count; ++j, ++frames) {
            int sample = pcm[j/2];
            int mid = !frames || (j & 1) ? sample : (previous + sample) >> 1;
            previous = sample;
            uint32_t pair = le32(actual + 4*j);
            for (int mode = 0; mode < 2; ++mode) {
                int x = mode ? mid : sample;
                if (frames < 1764*2) x = x * (int)((frames/2)*4096/1764) >> 12;
                uint32_t stereo = (uint16_t)x * 0x10001u;
                if (pair != stereo && match[mode].wrong++ == 0) {
                    match[mode].first = frames;
                    match[mode].expected = stereo;
                    match[mode].actual = pair;
                }
            }
        }
    }
#ifdef RA_PCM_TEMPO
    REQUIRE(change == argv + 1);
#endif
    int mode = force >= 0 ? force : match[1].wrong < match[0].wrong;
    uint64_t wrong = match[mode].wrong;
    if (wrong)
        fprintf(stderr, "first mismatch at %llu expected=%08x got=%08x\n",
                (unsigned long long)match[mode].first, match[mode].expected, match[mode].actual);
    if (prefix) printf("prefix ");
    printf("reference=%llu captured=%u different=%llu mode=%s\n",
           (unsigned long long)frames, bytes/4, (unsigned long long)wrong,
           mode ? "mono" : "stereo");
    int extra = fgetc(wav);
    REQUIRE(extra == EOF && !ferror(wav) && bytes == frames*4);
    fclose(wav);
    return wrong != 0;
}
