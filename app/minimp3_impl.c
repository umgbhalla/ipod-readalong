/*
 * minimp3_impl.c — minimp3 (CC0) implementation.
 *
 * ReadAlong is an MP3-only, freestanding, single-core app: no SIMD, Layer III
 * only. ra_audio.c includes minimp3.h in header mode for the types and
 * declarations. The ARM build also compiles this file with renamed symbols
 * and VFP. The two entry points share the stream state, each with its own
 * scratch buffer. The refill gate serializes both paths.
 */
#ifdef RA_MP3_BLOCKS
#include <string.h>

/* The freestanding SDK copies and clears one byte at a time. Let GCC
 * inline fixed-size chunks of the large synthesis and granule buffers.
 * Keep unaligned input, variable lengths and tails on the SDK path. */
static inline void *mp3_copy(void *dst, const void *src, size_t n)
{
    if (!__builtin_constant_p(n) || n < 1024 || n % 16)
        return memcpy(dst, src, n);
    for (size_t i = 0; i < n; i += 16)
        __builtin_memcpy((unsigned char *)dst + i, (const unsigned char *)src + i, 16);
    return dst;
}

static inline void *mp3_set(void *dst, int c, size_t n)
{
    if (c || !__builtin_constant_p(n) || n < 1024 || n % 16)
        return memset(dst, c, n);
    for (size_t i = 0; i < n; i += 16)
        __builtin_memset((unsigned char *)dst + i, 0, 16);
    return dst;
}

#define memcpy mp3_copy
#define memset mp3_set
#endif

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "minimp3.h"

#if defined(RA_MP3_HEAP_SCRATCH) && !defined(RA_MP3_BLOCKS)
/* The decoders' shared scratch (minimp3.h): an OS heap block the app takes
 * at launch and frees at unload. Defined once, in the soft-float build. */
void *ra_mp3_scratch;
unsigned ra_mp3_scratch_bytes(void) { return (unsigned)sizeof(mp3dec_scratch_t); }
#endif
