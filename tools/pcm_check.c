/* Compare an uninterrupted NanoEmu E1 WAV to one continuous minimp3 decode.
 * cc -O2 -ffp-contract=off -Ithird_party tools/pcm_check.c app/minimp3_impl.c -o build/pcm_check
 * build/pcm_check out.wav audio/seg/s*.mp3
 * Expect the default stream_prep format, four preroll frames, no seek,
 * full volume, and a single 80 ms start fade. No time alignment or tolerance. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "minimp3.h"

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "invalid input: %s\n", #x); return 2; } } while (0)
#define PREROLL 4

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int main(int argc, char **argv)
{
    REQUIRE(argc >= 3);
    FILE *wav = fopen(argv[1], "rb");
    uint8_t header[44];
    REQUIRE(wav && fread(header, 1, 44, wav) == 44);
    REQUIRE(!memcmp(header, "RIFF", 4) && !memcmp(header+8, "WAVEfmt ", 8));
    REQUIRE(le32(header+16) == 16 && le32(header+20) == 0x20001);
    REQUIRE(le32(header+24) == 44100 && le32(header+32) == 0x100004);
    REQUIRE(!memcmp(header+36, "data", 4));
    uint32_t bytes = le32(header+40);
    REQUIRE(bytes && bytes % 4 == 0 && le32(header+4) == bytes + 36u);

    static uint8_t buf[262144+1], tail[PREROLL*2048];
    int tail_bytes = 0;
    mp3dec_t decoder = {0};
    uint64_t frames = 0, wrong = 0;
    for (int arg = 2; arg < argc; ++arg) {
        FILE *mp3 = fopen(argv[arg], "rb");
        REQUIRE(mp3);
        int size = (int)fread(buf, 1, sizeof buf, mp3);
        REQUIRE(size > tail_bytes && size < (int)sizeof buf && feof(mp3) && !ferror(mp3));
        fclose(mp3);
        /* Skip copied MP3 bytes. Preserve the reservoir across files. */
        REQUIRE(!memcmp(buf, tail, tail_bytes));
        int pos = tail_bytes, starts[PREROLL], count = 0;
        while (pos < size) {
            starts[count++ % PREROLL] = pos;
            mp3dec_frame_info_t fi = {0};
            mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
            int samples = mp3dec_decode_frame(&decoder, buf+pos, size-pos, pcm, &fi);
            REQUIRE(samples == 576 && fi.hz == 22050 && fi.channels == 1);
            REQUIRE(!fi.frame_offset && fi.frame_bytes > 0 && fi.frame_bytes <= size-pos);
            pos += fi.frame_bytes;
            uint8_t actual[576*2*4];
            REQUIRE(fread(actual, 1, sizeof actual, wav) == sizeof actual);
            for (int j = 0; j < 576*2; ++j, ++frames) {
                int x = pcm[j/2];
                if (frames < 1764*2) x = x * (int)((frames/2)*4096/1764) >> 12;
                uint32_t stereo = (uint16_t)x * 0x10001u;
                uint32_t pair = le32(actual + 4*j);
                if (pair != stereo && wrong++ == 0)
                    fprintf(stderr, "first mismatch at %llu expected=%08x got=%08x\n",
                            (unsigned long long)frames, stereo, pair);
            }
        }
        if (arg+1 < argc) {
            REQUIRE(count >= PREROLL);
            tail_bytes = size - starts[count % PREROLL];
            REQUIRE(tail_bytes <= (int)sizeof tail);
            memcpy(tail, buf+size-tail_bytes, tail_bytes);
        }
    }
    printf("reference=%llu captured=%u different=%llu\n",
           (unsigned long long)frames, bytes/4, (unsigned long long)wrong);
    int extra = fgetc(wav);
    REQUIRE(extra == EOF && !ferror(wav) && bytes == frames*4);
    fclose(wav);
    return wrong != 0;
}
