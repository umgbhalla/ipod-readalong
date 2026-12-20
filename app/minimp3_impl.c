/*
 * minimp3_impl.c — single implementation translation unit for minimp3 (CC0).
 *
 * ReadAlong is an MP3-only, freestanding, single-core app: no SIMD, Layer III
 * only. ra_audio.c includes minimp3.h in header mode for the types and
 * declarations; the implementation lives here so exactly one object defines
 * mp3dec_init / mp3dec_decode_frame (and its static scratch buffer).
 */
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "minimp3.h"
