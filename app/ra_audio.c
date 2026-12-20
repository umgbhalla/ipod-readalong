/*
 * ra_audio.c — ReadAlong on-device audio engine: stream metadata, segment
 * reader, minimp3 decode and the player state machine.
 *
 * Stream layout (tools/stream_prep.py, verified on host against ffmpeg):
 *   - CBR MP3, 22050 Hz mono, 576 samples per MP3 frame (MPEG2 Layer III).
 *   - Stream metadata units:
 *       frame_samples       PCM samples per MP3 frame (576, mono)
 *       total_frames        number of MP3 frames in the stream
 *       frames_per_segment  MP3 frames per segment (1280)
 *       preroll_frames      MP3 frames copied from the previous segment (4)
 *       duration_ms         round(total_frames * frame_samples * 1000 / rate)
 *     The player's position/seek timeline is in PCM sample frames
 *     (total_pcm = total_frames * frame_samples), converted to ms with 64-bit
 *     arithmetic.
 *   - Segment 0 (s0000.mp3) holds MP3 frames [0, fps). A fresh mp3dec_init
 *     decodes every frame with samples > 0; output MP3 frame i is stream MP3
 *     frame i.
 *   - Segment k > 0 starts with P = preroll_frames copied MP3 frames from the
 *     end of segment k-1, then its own fps MP3 frames (stream MP3 frames
 *     [k*fps, (k+1)*fps)). With a fresh mp3dec_init minimp3 consumes the first
 *     2 file frames returning samples == 0 (bit-reservoir priming), then
 *     returns PCM starting at file frame 2. The real content starts at file
 *     frame P, so the PCM of file frames 2..P-1 is discarded; with P = 4 that
 *     is 2 * 576 samples. Seeking to real local MP3 frame L inside segment
 *     k > 0 therefore discards (P - 2 + L) * frame_samples output samples
 *     (plus an optional partial-frame offset), and crossing from k to k+1
 *     discards (P - 2) * frame_samples samples. Decoded samples before the
 *     target are never counted: the position timeline is the output PCM
 *     frame counter 0..total_pcm-1. preroll_frames >= 2 is required (P = 4 is
 *     the packer default; verified on host).
 *
 * Position is always: base_frame (PCM stream frame at the start of the current
 * output run) + completed block frames + in-block progress from the voice's
 * remaining-sample counter (voice+0x48), read via ra_audio_out.c. No
 * wall-clock playhead is used.
 */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_shared.h"
#include "ra_audio.h"
#include "ra_audio_out.h"
#include "minimp3.h"
#include <stddef.h>
#include <string.h>

#define SEG_BUF_CAP     262144u   /* > largest segment (~201 KB) */
#define RESERVE_MARGIN  (128u * 1024u)
#define PRIME_FRAMES    8u        /* full-decode frames kept before a fast-skip seek target */
#define MAX_ZERO_FRAMES 16        /* consecutive no-PCM frames tolerated (reservoir priming) */
#define SEG_WARMUP      2u        /* file frames minimp3 consumes without PCM on a primed segment */

static struct {
    int ok;
    int playing;
    int paused;
    int ended;
    int ever_played;

    ra_stream_info_t info;
    char    root[128];
    int32_t duration_ms;

    void    *seg_buf;                  /* OS heap, SEG_BUF_CAP bytes */
    mp3dec_t dec;
    int16_t  pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int      pcm_len;                  /* samples per channel in pcm */
    int      pcm_pos;
    int      pcm_ch;                   /* 1 mono | 2 stereo */

    int      seg_k;                    /* segment loaded in seg_buf, -1 none */
    uint32_t seg_len;
    uint32_t seg_pos;
    uint32_t seg_pre;                  /* preroll MP3 frames at file start */
    uint32_t seg_real;                 /* real content MP3 frames in this segment */
    uint32_t seg_total;                /* seg_pre + seg_real (expected file frames) */
    uint32_t seg_frame;                /* next file frame index to decode */

    uint64_t base_frame;               /* PCM stream frame at start of this run */
    uint64_t cur_frame;                /* next PCM stream frame handed to output */
    uint64_t held_frame;               /* PCM frame position while held/paused/ended */
    int32_t  held_ms;                  /* ms position while held/paused/ended */
    int      dec_err_logged;
} s;

/* ---- tiny helpers -------------------------------------------------------- */

static size_t cstr_len(const char *p)
{
    size_t n = 0;
    while (p[n]) n++;
    return n;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static uint64_t total_pcm_frames(void)
{
    return (uint64_t)(uint32_t)s.info.total_frames *
           (uint64_t)(uint32_t)s.info.frame_samples;
}

static int32_t frame_to_ms(uint64_t frame)
{
    uint32_t rate = (uint32_t)s.info.sample_rate;
    if (!rate) return 0;
    uint64_t ms = (frame * 1000ull) / (uint64_t)rate;
    if (ms > 0x7fffffffull) ms = 0x7fffffffull;
    return (int32_t)ms;
}

static uint64_t ms_to_frame(int32_t ms)
{
    uint64_t total = total_pcm_frames();
    if (ms <= 0) return 0;
    if (ms >= s.duration_ms) return total;
    uint64_t f = ((uint64_t)(uint32_t)ms * (uint64_t)(uint32_t)s.info.sample_rate) / 1000ull;
    if (f >= total) return total;
    return f;
}

/* Format the segment pattern ("s%04d.mp3"): supports one integer conversion
 * %d or %u with optional zero-padded minimum width. */
static int fmt_pattern(const char *pat, int seg, char *out, int cap)
{
    int n = 0;
    const char *p = pat;
    while (*p) {
        if (*p != '%') {
            if (n >= cap - 1) { out[n] = 0; return 0; }
            out[n++] = *p++;
            continue;
        }
        const char *q = p + 1;
        int zero = 0, width = 0;
        if (*q == '0') { zero = 1; q++; }
        while (*q >= '0' && *q <= '9') {
            width = width * 10 + (*q - '0');
            if (width > 12) width = 12;
            q++;
        }
        if (*q != 'd' && *q != 'u') {
            /* Not a conversion we know: copy the '%' literally. */
            if (n >= cap - 1) { out[n] = 0; return 0; }
            out[n++] = *p++;
            continue;
        }
        q++;
        char tmp[12];
        int len = 0;
        uint32_t v = seg < 0 ? 0u : (uint32_t)seg;
        do {
            tmp[len++] = (char)('0' + (int)(v % 10u));
            v /= 10u;
        } while (v && len < (int)sizeof tmp);
        int pad = width - len;
        if (pad < 0) pad = 0;
        if (pad > 8) pad = 8;
        char pc = zero ? '0' : ' ';
        for (int i = 0; i < pad; i++) {
            if (n >= cap - 1) { out[n] = 0; return 0; }
            out[n++] = pc;
        }
        while (len > 0) {
            if (n >= cap - 1) { out[n] = 0; return 0; }
            out[n++] = tmp[--len];
        }
        p = q;
    }
    out[n] = 0;
    return 1;
}

static int append_str(char *out, int cap, int *n, const char *str)
{
    for (; *str; str++) {
        if (*n >= cap - 1) return 0;
        out[(*n)++] = *str;
    }
    return 1;
}

static int build_seg_path(char *out, int cap, int seg)
{
    int n = 0;
    if (!s.root[0]) return 0;
    if (!append_str(out, cap, &n, s.root)) return 0;
    if (out[n - 1] != '/') {
        if (n >= cap - 1) return 0;
        out[n++] = '/';
    }
    const char *dir = s.info.dir;
    if (dir[0]) {
        if (!append_str(out, cap, &n, dir)) return 0;
        if (out[n - 1] != '/') {
            if (n >= cap - 1) return 0;
            out[n++] = '/';
        }
    }
    char name[48];
    if (!fmt_pattern(s.info.pattern, seg, name, (int)sizeof name)) return 0;
    if (!append_str(out, cap, &n, name)) return 0;
    out[n] = 0;
    return 1;
}

static void decode_err(uint32_t code)
{
    if (s.dec_err_logged) return;
    s.dec_err_logged = 1;
    hb_trace_log("RADEC", (uint32_t)(s.seg_k < 0 ? 0 : s.seg_k), code);
}

/* ---- segments ------------------------------------------------------------ */

/* Expected file layout of segment k: P preroll MP3 frames (0 for k == 0)
 * followed by its real content MP3 frames. */
static void seg_meta(int k)
{
    uint32_t fps = (uint32_t)s.info.frames_per_segment;
    uint32_t total = (uint32_t)s.info.total_frames;
    uint32_t pre_max = (uint32_t)s.info.preroll_frames;
    uint32_t start = (uint32_t)k * fps;
    uint32_t pre = 0;
    if (k > 0) {
        pre = pre_max;
        if (pre > start) pre = start;
    }
    uint32_t real = total > start ? total - start : 0u;
    if (real > fps) real = fps;
    s.seg_pre = pre;
    s.seg_real = real;
    s.seg_total = pre + real;
    s.seg_frame = 0;
}

/* Load segment k into the heap buffer if it is not already there. */
static int seg_ensure(int k)
{
    if (k < 0 || k >= s.info.segment_count) return 0;
    if (s.seg_k == k && s.seg_len > 0) return 1;
    s.seg_k = -1;
    s.seg_len = 0;
    s.seg_pos = 0;
    if (!s.seg_buf) return 0;
    char path[256];
    if (!build_seg_path(path, (int)sizeof path, k)) return 0;
    uint32_t n = hb_fs_read(path, s.seg_buf, SEG_BUF_CAP);
    if (n == 0) return 0;
    s.seg_k = k;
    s.seg_len = n;
    s.seg_pos = 0;
    seg_meta(k);
    return 1;
}

/* Rewind the decoder to the start of segment k's file. */
static int seg_rewind(int k)
{
    if (!seg_ensure(k)) return 0;
    s.seg_pos = 0;
    seg_meta(k);
    return 1;
}

/* Decode the next file frame of the loaded segment into s.pcm.
 * Returns  1: PCM ready (s.pcm_len samples/channel, s.pcm_pos = 0)
 *          0: frame consumed but no PCM (bit-reservoir priming on cold start)
 *         -1: end of buffer / no usable frame (never loops) */
static int seg_decode_frame(void)
{
    if (!s.seg_buf || s.seg_len == 0 || s.seg_pos >= s.seg_len) return -1;
    mp3dec_frame_info_t fi;
    int samples = mp3dec_decode_frame(&s.dec,
                                      (const uint8_t *)s.seg_buf + s.seg_pos,
                                      (int)(s.seg_len - s.seg_pos),
                                      s.pcm, &fi);
    if (fi.frame_bytes <= 0) {
        s.seg_pos = s.seg_len;
        return -1;
    }
    s.seg_pos += (uint32_t)fi.frame_bytes;
    s.seg_frame++;
    if (samples <= 0) {
        s.pcm_len = 0;
        s.pcm_pos = 0;
        return 0;
    }
    int spc = (fi.channels == 2) ? 2 : 1;
    if (samples > MINIMP3_MAX_SAMPLES_PER_FRAME / spc) samples = MINIMP3_MAX_SAMPLES_PER_FRAME / spc;
    s.pcm_len = samples;
    s.pcm_pos = 0;
    s.pcm_ch = spc;
    return 1;
}

/* Header-only step over one file frame (no PCM synthesis, no reservoir
 * update). Used only to skip far ahead of a seek target; the frames close to
 * the target are always fully decoded. */
static int seg_skip_frame(void)
{
    if (!s.seg_buf || s.seg_len == 0 || s.seg_pos >= s.seg_len) return -1;
    mp3dec_frame_info_t fi;
    int samples = mp3dec_decode_frame(&s.dec,
                                      (const uint8_t *)s.seg_buf + s.seg_pos,
                                      (int)(s.seg_len - s.seg_pos),
                                      (mp3d_sample_t *)0, &fi);
    if (fi.frame_bytes <= 0) {
        s.seg_pos = s.seg_len;
        return -1;
    }
    s.seg_pos += (uint32_t)fi.frame_bytes;
    s.seg_frame++;
    if (samples <= 0) return 0;
    return 1;
}

/* Fully decode and throw away `rem` output samples (frames producing no PCM
 * are consumed and ignored, so only real output counts toward `rem`). Leaves
 * s.pcm_len/s.pcm_pos pointing at the first kept sample (possibly mid-frame). */
static int discard_output_samples(uint64_t rem)
{
    int zeros = 0;
    while (rem > 0) {
        int r = seg_decode_frame();
        if (r < 0) return 0;
        if (r == 0) {
            if (++zeros > MAX_ZERO_FRAMES) return 0;
            continue;
        }
        zeros = 0;
        uint32_t avail = (uint32_t)s.pcm_len;
        if (rem >= (uint64_t)avail) {
            rem -= (uint64_t)avail;
            s.pcm_len = 0;
            s.pcm_pos = 0;
        } else {
            s.pcm_pos = (int)rem;
            rem = 0;
        }
    }
    if (rem == 0 && s.pcm_pos >= s.pcm_len) {
        s.pcm_len = 0;
        s.pcm_pos = 0;
    }
    return 1;
}

/* Position the decoder so the next PCM sample handed to the pull callback is
 * stream PCM frame `target` (0 <= target < total_pcm_frames()).
 *
 * target / frame_samples is the stream MP3 frame; segment and local MP3 frame
 * come from the metadata's frames_per_segment. Any offset inside the target
 * MP3 frame is skipped sample-accurately via s.pcm_pos. */
static int decoder_seek(uint64_t target)
{
    if (!s.seg_buf) return 0;
    uint64_t total_pcm = total_pcm_frames();
    if (target >= total_pcm) return 0;
    uint32_t fsamp = (uint32_t)s.info.frame_samples;
    uint32_t fps = (uint32_t)s.info.frames_per_segment;
    if (!fsamp || !fps) return 0;

    uint64_t mp3_frame = target / (uint64_t)fsamp;
    uint32_t intra = (uint32_t)(target % (uint64_t)fsamp);
    int seg = (int)(mp3_frame / (uint64_t)fps);
    uint32_t local = (uint32_t)(mp3_frame % (uint64_t)fps);
    if (seg >= s.info.segment_count) return 0;
    if (!seg_rewind(seg)) return 0;
    if (local >= s.seg_real) return 0;
    mp3dec_init(&s.dec);
    s.pcm_len = 0;
    s.pcm_pos = 0;

    /* Primed preroll output frames: P - 2 for k > 0, 0 for segment 0. The
     * first SEG_WARMUP file frames of a primed segment yield no PCM. */
    uint32_t pre_out = (seg > 0 && s.seg_pre > SEG_WARMUP) ? s.seg_pre - SEG_WARMUP : 0u;
    uint32_t lead0 = (seg > 0) ? SEG_WARMUP : 0u;

    /* File frame index that carries the target PCM sample. With P = 4 this is
     * 2 + 2 + local = P + local. */
    uint64_t target_file = (uint64_t)lead0 + (uint64_t)pre_out + (uint64_t)local;
    if (target_file >= (uint64_t)s.seg_total) return 0;

    /* Output samples to discard from the first PCM-producing frame of this
     * file: (pre_out + local) full MP3 frames plus the intra-frame offset. */
    uint64_t pcm_skip = ((uint64_t)pre_out + (uint64_t)local) * (uint64_t)fsamp
                        + (uint64_t)intra;

    /* Fast-skip header-only to just before the target, then re-init and fully
     * decode/discard the last frames so the bit reservoir is primed exactly
     * as in a full cold decode. */
    uint64_t fast = 0;
    if (target_file > PRIME_FRAMES) fast = target_file - PRIME_FRAMES;
    uint32_t guard = 0;
    while ((uint64_t)s.seg_frame < fast) {
        int r = seg_skip_frame();
        if (r != 1) return 0;
        if (++guard > 100000u) return 0;
    }

    uint64_t rem_samples;
    if (fast > 0) {
        mp3dec_init(&s.dec);
        /* A cold init mid-segment consumes SEG_WARMUP lead frames without
         * PCM; every file frame after those before target_file contributes
         * its full 576 samples to the discard. */
        if (target_file < fast + SEG_WARMUP) return 0;
        uint64_t pcm_frames_rem = target_file - fast - SEG_WARMUP;
        rem_samples = pcm_frames_rem * (uint64_t)fsamp + (uint64_t)intra;
    } else {
        rem_samples = pcm_skip;
    }
    if (rem_samples > 0 && !discard_output_samples(rem_samples)) return 0;

    s.cur_frame = target;
    return 1;
}

/* Move from the exhausted segment k to k+1: load it, reset the decoder, and
 * discard the primed preroll output ((P - 2) * frame_samples samples) so the
 * next decoded PCM frame is real local frame 0 of segment k+1. With P == 2
 * nothing is decoded here; the playback loop consumes the 2 no-PCM lead
 * frames itself. */
static int advance_segment_for_play(void)
{
    if (s.seg_k < 0) return 0;
    int nextk = s.seg_k + 1;
    if (nextk >= s.info.segment_count) return 0;
    if (!seg_rewind(nextk)) return 0;
    mp3dec_init(&s.dec);
    s.pcm_len = 0;
    s.pcm_pos = 0;
    uint32_t pre_out = (s.seg_pre > SEG_WARMUP) ? s.seg_pre - SEG_WARMUP : 0u;
    uint64_t rem = (uint64_t)pre_out * (uint64_t)(uint32_t)s.info.frame_samples;
    if (rem > 0 && !discard_output_samples(rem)) return 0;
    return 1;
}

/* ---- pull callback (source -> output blocks) ----------------------------- */

static uint32_t player_pull(int16_t *dst, uint32_t want, void *ctx)
{
    (void)ctx;
    if (!s.ok || !dst || !want || !s.seg_buf) return 0;
    uint64_t total = total_pcm_frames();
    uint32_t got = 0;
    int zeros = 0;

    while (got < want) {
        if (s.cur_frame >= total) break;

        if (s.pcm_pos < s.pcm_len) {
            uint32_t avail = (uint32_t)(s.pcm_len - s.pcm_pos);
            uint32_t n = want - got;
            if (n > avail) n = avail;
            uint64_t left = total - s.cur_frame;
            if ((uint64_t)n > left) n = (uint32_t)left;
            if (n == 0) break;
            const int16_t *src = s.pcm + (size_t)s.pcm_pos * (size_t)s.pcm_ch;
            int16_t *d = dst + (size_t)got * 2u;
            if (s.pcm_ch == 1) {
                for (uint32_t i = 0; i < n; i++) {
                    int16_t v = src[i];
                    d[2 * i] = v;
                    d[2 * i + 1] = v;
                }
            } else {
                for (uint32_t i = 0; i < n * 2u; i++) d[i] = src[i];
            }
            s.pcm_pos += (int)n;
            s.cur_frame += (uint64_t)n;
            got += n;
            zeros = 0;
            continue;
        }

        /* Need another decoded frame. Cross into the next segment when every
         * expected file frame of this one has been consumed. */
        if (s.seg_k < 0 || s.seg_frame >= s.seg_total) {
            if (!advance_segment_for_play()) {
                decode_err(3);
                break;
            }
            continue;
        }

        int r = seg_decode_frame();
        if (r < 0) {
            decode_err(2);
            break;
        }
        if (r == 0) {
            if (++zeros > MAX_ZERO_FRAMES) {
                decode_err(4);
                break;
            }
            continue;
        }
        zeros = 0;
    }
    return got;
}

/* ---- player state -------------------------------------------------------- */

static void finish_playback(uint64_t frame, int ended, int paused)
{
    uint64_t total = total_pcm_frames();
    if (frame > total) frame = total;
    s.playing = 0;
    s.ended = ended ? 1 : 0;
    s.paused = paused ? 1 : 0;
    s.held_frame = frame;
    s.held_ms = frame_to_ms(frame);
    if (ended && frame >= total) s.held_ms = s.duration_ms;
    if (s.held_ms > s.duration_ms) s.held_ms = s.duration_ms;
    if (s.held_ms < 0) s.held_ms = 0;
}

/* If the output finished every block, freeze the authoritative end position. */
static void sync_playing_end(void)
{
    if (!s.ok || !s.playing) return;
    if (!ra_out_finished()) return;
    ra_out_pos_t p;
    ra_out_get_pos(&p);
    uint64_t total = total_pcm_frames();
    uint64_t f = s.base_frame + p.completed_frames;
    if (f > total) f = total;
    finish_playback(f, 1, 0);
    hb_trace_log("RAEND", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
}

static void capture_current_position(void)
{
    ra_out_pos_t p;
    ra_out_get_pos(&p);
    uint64_t total = total_pcm_frames();
    uint64_t f = s.base_frame + p.completed_frames + (uint64_t)p.in_block_frames;
    if (f > total) f = total;
    s.held_frame = f;
    s.held_ms = frame_to_ms(f);
    if (s.held_ms > s.duration_ms) s.held_ms = s.duration_ms;
    if (s.held_ms < 0) s.held_ms = 0;
}

static int player_play_from(uint64_t target)
{
    uint64_t total = total_pcm_frames();
    uint32_t fps = (uint32_t)s.info.frames_per_segment;
    if (target >= total) {
        ra_out_stop();
        finish_playback(total, 1, 0);
        hb_trace_log("RAEND", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
        return 1;
    }
    if (!decoder_seek(target)) {
        ra_out_stop();
        finish_playback(target, 0, 1);
        hb_trace_log("RAERR", 3, (uint32_t)(target / ((uint64_t)s.info.frame_samples * fps)));
        return 0;
    }
    s.base_frame = target;
    s.cur_frame = target;
    s.dec_err_logged = 0;

    if (!ra_out_start((uint32_t)s.info.sample_rate, player_pull, &s, 1)) {
        ra_out_stop();
        finish_playback(target, 0, 1);
        hb_trace_log("RAERR", 6, (uint32_t)target);
        return 0;
    }

    s.playing = 1;
    s.paused = 0;
    s.ended = 0;
    s.ever_played = 1;
    s.held_frame = target;
    s.held_ms = frame_to_ms(target);
    if (s.held_ms > s.duration_ms) s.held_ms = s.duration_ms;

    /* A decode failure on the very first pull finishes immediately. */
    sync_playing_end();
    return 1;
}

static void player_unload_hook(void)
{
    if (s.seg_buf) {
        hb_os_free(s.seg_buf);
        s.seg_buf = 0;
    }
    s.ok = 0;
    s.playing = 0;
    s.paused = 0;
    s.ended = 0;
    s.seg_k = -1;
    s.seg_len = 0;
    s.seg_pos = 0;
    s.pcm_len = 0;
    s.pcm_pos = 0;
}

/* ---- public API ---------------------------------------------------------- */

int ra_audio_open(const char *book_root, const ra_stream_info_t *info)
{
    if (s.ok) ra_audio_close();
    ra_out_init();
    ra_out_set_pre_unload(player_unload_hook);
    memset(&s, 0, sizeof s);
    s.seg_k = -1;

    if (!book_root || !book_root[0] || !info || !info->present) {
        hb_trace_log("RAERR", 1, 0);
        return 0;
    }
    s.info = *info;
    s.info.format[sizeof(s.info.format) - 1] = 0;
    s.info.codec[sizeof(s.info.codec) - 1] = 0;
    s.info.dir[sizeof(s.info.dir) - 1] = 0;
    s.info.pattern[sizeof(s.info.pattern) - 1] = 0;

    int bad = 0;
    if (!str_eq(s.info.format, "mp3-cbr-segments") || !str_eq(s.info.codec, "mp3")) bad = 1;
    if (s.info.sample_rate < 8000 || s.info.sample_rate > 48000) bad = 1;
    if (s.info.channels != 1 && s.info.channels != 2) bad = 1;
    if (s.info.frame_samples < 1 || s.info.frame_samples > 1152) bad = 1;
    if (s.info.frames_per_segment < 16 || s.info.frames_per_segment > 1000000) bad = 1;
    /* Verified: a fresh decoder needs 2 lead frames of a primed segment to
     * produce no PCM; without >= 2 preroll frames the first real frames of
     * segments k > 0 would be lost / misaligned. */
    if (s.info.preroll_frames < 2 || s.info.preroll_frames > 64) bad = 1;
    if (s.info.preroll_frames > s.info.frames_per_segment) bad = 1;
    if (s.info.total_frames < 1) bad = 1;
    if (s.info.segment_count < 1 || s.info.segment_count > 99999) bad = 1;
    if (!s.info.dir[0] || !s.info.pattern[0]) bad = 1;
    if (cstr_len(book_root) >= sizeof s.root) bad = 1;
    if (bad) {
        hb_trace_log("RAERR", 2, 0);
        return 0;
    }
    size_t rl = cstr_len(book_root);
    for (size_t i = 0; i <= rl; i++) s.root[i] = book_root[i];

    int32_t frames_ms = frame_to_ms(total_pcm_frames());
    s.duration_ms = s.info.duration_ms > 0 ? s.info.duration_ms : frames_ms;
    if (s.duration_ms < frames_ms) s.duration_ms = frames_ms;
    if (s.duration_ms < 1) s.duration_ms = 1;

    /* Segment buffer from the OS heap, with entrain's largest-block margin. */
    if (hb_os_heap_largest() < SEG_BUF_CAP + RESERVE_MARGIN) {
        hb_trace_log("RAERR", 4, hb_os_heap_largest());
        return 0;
    }
    s.seg_buf = hb_os_alloc(SEG_BUF_CAP);
    if (!s.seg_buf) {
        hb_trace_log("RAERR", 4, 0);
        return 0;
    }

    /* Fail open early if the first segment is not on disk. */
    char path[256];
    if (!build_seg_path(path, (int)sizeof path, 0) || !hb_fs_exists(path)) {
        hb_os_free(s.seg_buf);
        s.seg_buf = 0;
        hb_trace_log("RAERR", 5, 0);
        return 0;
    }

    s.ok = 1;
    s.playing = 0;
    s.paused = 1;
    s.ended = 0;
    s.base_frame = 0;
    s.cur_frame = 0;
    s.held_frame = 0;
    s.held_ms = 0;
    hb_trace_log("RAOPEN", (uint32_t)s.info.segment_count, (uint32_t)s.info.total_frames);
    return 1;
}

void ra_audio_close(void)
{
    if (s.ok) ra_out_close();     /* detaches the pull, silences, frees PCM when safe */
    if (s.seg_buf) {
        hb_os_free(s.seg_buf);
        s.seg_buf = 0;
    }
    if (s.ok) hb_trace_log("RACLOSE", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
    s.ok = 0;
    s.playing = 0;
    s.paused = 0;
    s.ended = 0;
    s.seg_k = -1;
    s.seg_len = 0;
    s.seg_pos = 0;
    s.pcm_len = 0;
    s.pcm_pos = 0;
}

int ra_audio_start_at(int32_t ms)
{
    if (!s.ok) return 0;
    sync_playing_end();
    if (ms < 0) ms = 0;
    if (ms > s.duration_ms) ms = s.duration_ms;
    uint64_t target = ms_to_frame(ms);
    const char *tag = (s.paused && s.ever_played) ? "RARESUM" : "RASTART";
    hb_trace_log(tag, (uint32_t)ms, (uint32_t)target);
    return player_play_from(target);
}

int ra_audio_pause(void)
{
    if (!s.ok) return 0;
    sync_playing_end();
    if (!s.playing) return 1;

    ra_out_pos_t p;
    ra_out_get_pos(&p);
    uint64_t total = total_pcm_frames();
    uint64_t f = s.base_frame + p.completed_frames + (uint64_t)p.in_block_frames;
    if (f > total) f = total;
    finish_playback(f, 0, 1);
    ra_out_pause();
    hb_trace_log("RAPAUS", (uint32_t)s.held_ms, p.hw_pos_valid ? 1u : 0u);
    return 1;
}

int ra_audio_seek(int32_t ms)
{
    if (!s.ok) return 0;
    sync_playing_end();
    if (ms < 0) ms = 0;
    if (ms > s.duration_ms) ms = s.duration_ms;
    uint64_t target = ms_to_frame(ms);

    if (s.playing) {
        hb_trace_log("RASEEK", (uint32_t)ms, (uint32_t)target);
        return player_play_from(target);
    }

    /* Paused / held / ended: just move the held position. */
    if (target >= total_pcm_frames()) {
        s.held_frame = total_pcm_frames();
        s.held_ms = s.duration_ms;
    } else {
        s.held_frame = target;
        s.held_ms = ms;
    }
    s.ended = 0;
    s.paused = 1;
    return 1;
}

void ra_audio_stop(void)
{
    if (!s.ok) return;
    sync_playing_end();
    if (s.playing) {
        capture_current_position();
        finish_playback(s.held_frame, 0, 1);
    }
    ra_out_stop();
    hb_trace_log("RASTOP", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
}

void ra_audio_tick(void)
{
    ra_out_tick();
    if (!s.ok) return;
    if (!s.playing) return;

    /* A long UI stall dropped queued blocks: rebase the decoder on the frames
     * that actually completed so content and position stay together. */
    uint64_t done = 0;
    if (ra_out_take_starved(&done)) {
        uint64_t total = total_pcm_frames();
        uint64_t f = s.base_frame + done;
        if (f > total) f = total;
        if (f >= total) {
            ra_out_stop();
            finish_playback(total, 1, 0);
            hb_trace_log("RAEND", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
            return;
        }
        if (!decoder_seek(f)) {
            ra_out_stop();
            finish_playback(f, 0, 1);
            hb_trace_log("RAERR", 3, (uint32_t)f);
            return;
        }
        s.base_frame = f;
        s.cur_frame = f;
        s.dec_err_logged = 0;
    }

    sync_playing_end();
}

void ra_audio_get_state(ra_audio_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!s.ok) return;

    out->audio_ok = 1;
    sync_playing_end();

    if (s.playing) {
        ra_out_pos_t p;
        ra_out_get_pos(&p);
        uint64_t total = total_pcm_frames();
        uint64_t f = s.base_frame + p.completed_frames + (uint64_t)p.in_block_frames;
        if (f > total) f = total;
        int32_t ms = frame_to_ms(f);
        if (ms > s.duration_ms) ms = s.duration_ms;
        if (ms < 0) ms = 0;
        out->pos_ms = ms;
        out->playing = 1;
        out->paused = 0;
        out->ended = 0;
    } else {
        int32_t ms = s.held_ms;
        if (ms < 0) ms = 0;
        if (ms > s.duration_ms) ms = s.duration_ms;
        out->pos_ms = ms;
        out->playing = 0;
        out->paused = s.paused ? 1 : 0;
        out->ended = s.ended ? 1 : 0;
    }
    out->duration_ms = s.duration_ms;
}
