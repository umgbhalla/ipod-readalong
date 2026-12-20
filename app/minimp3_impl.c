/*
 * minimp3_impl.c — minimp3 (CC0) implementation.
 *
 * ReadAlong is an MP3-only, freestanding, single-core app: no SIMD, Layer III
 * only. ra_audio.c includes minimp3.h in header mode for the types and
 * declarations. The ARM build also compiles this file with renamed symbols
 * and VFP. The two entry points share the stream state, each with its own
 * scratch buffer. The refill gate serializes both paths.
 */
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "minimp3.h"
