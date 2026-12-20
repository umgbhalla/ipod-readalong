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
 *     returns PCM starting at file frame 2 (the two copied preroll frames
 *     0..P-3 must prime those). The real content starts at file frame P, so
 *     the PCM of file frames 2..P-1 is discarded; with P = 4 that is 2 * 576
 *     samples. Seeking to real local MP3 frame L inside segment k > 0
 *     therefore decodes/discards file frames 0..P+L-1 (dropping (P - 2 + L) *
 *     frame_samples PCM samples plus an optional partial-frame offset inside
 *     the target frame), and crossing from k to k+1 decodes/discards file
 *     frames 0..P-1 (dropping (P - 2) * frame_samples samples). Decoded
 *     samples before the target are never counted: the position timeline is
 *     the output PCM frame counter 0..total_pcm-1.
 *     preroll_frames >= 4 is required: host tests showed P = 4 is bit-exact
 *     against a continuous decode, while P = 2 or 3 leave the first 1-2 real
 *     frames of every segment k > 0 unprimed (packer default is 4).
 *
 * Position maps completed output blocks plus in-block progress from the
 * voice's remaining-source counter (voice+0x50) to source PCM samples.
 * Only a speed change adds a new mapping. No wall-clock playhead is used.
 */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_shared.h"
#include "ra_audio.h"
#include "ra_audio_out.h"
#include "ra_refill.h"
#include "ra_tempo.h"
#include "minimp3.h"
#include <stddef.h>
#include <string.h>

#define SEG_BUF_CAP     262144u   /* > largest segment (~201 KB) */
#define RESERVE_MARGIN  (128u * 1024u)
#define PRIME_FRAMES    8u        /* full-decode frames kept before a fast-skip seek target */
#define MAX_ZERO_FRAMES 16        /* consecutive no-PCM frames tolerated (reservoir priming) */

/* ---- S2: chunked next-segment prefetch -----------------------------------
 * Budget (22050 Hz, 48 kbps, 1280 frames/segment): a segment is ~200.6 KB and
 * plays for 33.44 s; the output queue holds 640..960 ms of audio in steady
 * state. The old path read a whole segment with one blocking hb_fs_read
 * inside the audio tick at every crossing. Now, while playing, the NEXT
 * segment is read into a second 256 KB buffer through a persistent read
 * handle, PF_CHUNK bytes per tick (one OS read call per tick, never more):
 *   8 KB/chunk -> 26 ticks (open + 25 reads) per segment, ~0.9 s at 30 fps,
 *   ~2.6 s at 10 fps, against a 33 s window; average need is ~6 KB/s.
 *   One 8 KB read is ~4 ms at 2 MB/s (+ per-call overhead), i.e. < 1% of
 *   the 640 ms worst-phase lead; a whole segment was ~100+ ms in one tick.
 * The crossing then only swaps buffers (no I/O) and decodes the P preroll
 * frames. Prefetch I/O is skipped on ticks where the queued lead is under
 * PF_LOW_WATER_FRAMES so decode always comes first. If the second buffer
 * cannot be allocated, the reader fails, or the data does not validate,
 * playback falls back to the old synchronous read (traced as RASEG). */
#ifndef RA_SEG_PREFETCH
#define RA_SEG_PREFETCH 1
#endif
#define PF_CHUNK            8192u   /* largest read per tick */
#define PF_CHUNK_MIN        1024u   /* smallest read per tick */
#define PF_CALL_BUDGET_US   6000u   /* adapt the chunk so one read stays under ~6 ms */
#define PF_LOW_WATER_FRAMES 7056u   /* one 320 ms block */
#define PF_MAX_FAILS        2       /* reader failures before prefetch is disabled */

/* S3 trace cadence */
#define PERF_PERIOD_US  5000000u    /* RAPERF every 5 s while playing */
#define UND_PERIOD_US   5000000u    /* RAUND at most every 5 s (first one immediately) */

/* RASEG kinds (v1 = kind << 24 | segment) */
#define SEGK_SYNC_PLAY   0u   /* synchronous whole read at a play crossing (no prefetch) */
#define SEGK_SYNC_SEEK   1u   /* synchronous whole read for start/seek/starve rebase */
#define SEGK_PREFETCHED  2u   /* prefetch completed in chunks */
#define SEGK_FINISHED    3u   /* crossing/seek reached a prefetch still reading: finished it synchronously */
#define SEGK_PF_FAIL     4u   /* reader open/read failed or data did not validate */
#define SEGK_PF_OFF      5u   /* second buffer not allocated (v2 = heap largest) */

#define PF_IDLE    0
#define PF_READING 1
#define PF_READY   2
#define PF_FAILED  3

/* Three slots of two pulls each can contain six changes plus the current
 * speed. Changes requested before another pull replace the pending one. */
#define RATE_MARKS 8
typedef struct {
    uint64_t output, source;
    unsigned percent;
} rate_mark_t;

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
    int      mono_44100;               /* one logical frame = two mono samples */
    int16_t  previous;                 /* carried across pulls, blocks and segments */

    int      seg_k;                    /* segment loaded in seg_buf, -1 none */
    uint32_t seg_len;
    uint32_t seg_pos;
    uint32_t seg_pre;                  /* preroll MP3 frames at file start */
    uint32_t seg_real;                 /* real content MP3 frames in this segment */
    uint32_t seg_total;                /* seg_pre + seg_real (expected file frames) */
    uint32_t seg_frame;                /* next file frame index to decode */

    uint64_t cur_frame;                /* next decoded sample, including lookahead */
    uint64_t rendered;                 /* logical frames handed to the output queue */
    unsigned speed, rate_count;
    rate_mark_t rates[RATE_MARKS];
    ra_tempo_t tempo;
    uint64_t held_frame;               /* PCM frame position while held/paused/ended */
    int32_t  held_ms;                  /* ms position while held/paused/ended */
    int      dec_err_logged;

    /* S2 prefetch */
    void    *nxt_buf;                  /* second SEG_BUF_CAP buffer, 0 = no prefetch */
    int      nxt_denied;               /* heap too small: never retry this open */
    int      pf_state;
    int      pf_k;                     /* segment being / already prefetched */
    uint32_t pf_len;
    uint32_t pf_max_us;                /* slowest single OS call for pf_k */
    uint32_t pf_min_lead, pf_step_peak; /* lead before I/O and entire step, us */
    uint32_t pf_sum_us;                /* total OS time for pf_k */
    uint32_t pf_chunk;                 /* current adaptive read size */
    int      pf_finishing;             /* pf_take is finishing a read: full PF_CHUNK, no adapt */
    int      pf_fails;

    /* S3 perf window + cumulative */
    int      perf_valid;               /* last tick was a playing tick */
    uint32_t perf_last_us;             /* start of the previous playing tick */
    uint32_t perf_win_start_us;
    uint32_t win_max_loop_us, win_sum_loop_us, win_n, win_max_tick_us, win_min_lead;
    uint32_t und_logged;               /* underruns + starves already traced */
    uint32_t und_last_us;
    int      und_any_logged;
    ra_audio_perf_t perf;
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
    /* A cue includes its start. Select the first frame at or after it.
     * Rounding down on both conversions can land in the preceding cue. */
    uint64_t f = ((uint64_t)(uint32_t)ms * (uint32_t)s.info.sample_rate + 999u) / 1000ull;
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
    RA_TRACE("RADEC", (uint32_t)(s.seg_k < 0 ? 0 : s.seg_k), code);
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

static uint32_t seg_expected_frames(int k)
{
    uint32_t fps = (uint32_t)s.info.frames_per_segment;
    uint32_t total = (uint32_t)s.info.total_frames;
    uint32_t start = (uint32_t)k * fps;
    uint32_t pre = 0;
    if (k > 0) {
        pre = (uint32_t)s.info.preroll_frames;
        if (pre > start) pre = start;
    }
    uint32_t real = total > start ? total - start : 0u;
    if (real > fps) real = fps;
    return pre + real;
}

static uint32_t us_now(void) { return hb_time_uptime_us(); }

static uint32_t lead_us(uint32_t frames)
{
    return (uint32_t)((uint64_t)frames * 1000000u / (uint32_t)s.info.sample_rate);
}

static uint32_t clamp16(uint32_t v) { return v > 0xffffu ? 0xffffu : v; }

/* RASEG: v1 = kind << 24 | segment, v2 = (slowest OS call in 0.1 ms) << 16 |
 * (total OS ms for this segment). About one per 33 s while playing. */
static void seg_trace(uint32_t kind, int k, uint32_t max_us, uint32_t sum_us)
{
    RA_TRACE("RASEG", (kind << 24) | ((uint32_t)(k < 0 ? 0 : k) & 0xffffffu),
                 (clamp16(max_us / 100u) << 16) | clamp16(sum_us / 1000u));
}

/* Header-only walk over a loaded segment buffer: every frame must be a
 * Layer III frame with the stream's sample rate and the walk must cover at
 * least the expected file frames. Integer header math only (~1300 frames,
 * no decode). Return the validated length. Trailing sector padding can
 * make minimp3 discard the final frame when it looks for another header. */
static uint32_t seg_payload_bytes(const uint8_t *p, uint32_t len, int k)
{
    static const uint16_t br1[16] = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
    static const uint16_t br2[16] = {0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0};
    static const uint32_t sr[3][3] = {{11025,12000,8000},{22050,24000,16000},{44100,48000,32000}};
    uint32_t want = seg_expected_frames(k);
    uint32_t pos = 0, n = 0;
    while (pos + 4u <= len && n < want) {
        if (p[pos] != 0xff || (p[pos + 1] & 0xe0) != 0xe0) return 0;
        uint32_t ver = (p[pos + 1] >> 3) & 3u, layer = (p[pos + 1] >> 1) & 3u;
        uint32_t bri = (p[pos + 2] >> 4) & 15u, sri = (p[pos + 2] >> 2) & 3u;
        uint32_t pad = (p[pos + 2] >> 1) & 1u;
        if (layer != 1u || ver == 1u || bri == 0u || bri == 15u || sri == 3u) return 0;
        uint32_t vg = ver == 3u ? 2u : (ver == 2u ? 1u : 0u);
        uint32_t rate = sr[vg][sri];
        if (rate != (uint32_t)s.info.sample_rate) return 0;
        uint32_t flen = vg == 2u ? (144000u * br1[bri]) / rate + pad
                                 : (72000u * br2[bri]) / rate + pad;
        if (flen < 24u || pos + flen > len) return 0;
        pos += flen;
        n++;
    }
    return n == want ? pos : 0;
}

/* ---- persistent sequential reader (prefetch and threaded sync reads) -----
 * Same OS file object calls as NanoApps sdk/hb_fs.c (hb_fs_read_chunked
 * proves FOBJ_READ continues sequentially on one open object), but on its own
 * static object + cache so hb_fs_read/hb_fs_write (autosave) never share it.
 * The host test pre-defines RA_FOBJ_* to stdio. */
typedef void (*ra_fobj_open_fn) (void *o, const char *path, int a2, int a3,
                                 uint32_t a4, uint32_t a5, void *a6);
typedef void (*ra_fobj_close_fn)(void *o);
typedef int  (*ra_fobj_ready_fn)(void *o);
typedef int  (*ra_fobj_read_fn) (void *o, uint32_t n, void *buf, uint32_t *got);
#ifndef RA_FOBJ_OPEN
#define RA_FOBJ_OPEN  ((ra_fobj_open_fn) (0x084137a8u | 1u))
#define RA_FOBJ_CLOSE ((ra_fobj_close_fn)(0x08423be0u | 1u))
#define RA_FOBJ_READY ((ra_fobj_ready_fn)(0x08417e18u | 1u))
#define RA_FOBJ_READ  ((ra_fobj_read_fn) (0x0841cddcu | 1u))
#endif
#define RD_OBJ_SIZE    0x400
#define RD_CACHE_BYTES 0x1010
static uint8_t s_rd_obj[RD_OBJ_SIZE] __attribute__((aligned(8)));
static uint8_t s_rd_cache[RD_CACHE_BYTES] __attribute__((aligned(32)));
static int     s_rd_live;

static void rd_close(void)
{
    if (!s_rd_live) return;
    RA_FOBJ_CLOSE(s_rd_obj);
    s_rd_live = 0;
}

static int rd_open(const char *path)
{
    rd_close();
    for (uint32_t i = 0; i < RD_CACHE_BYTES; i++) s_rd_cache[i] = 0;
    RA_FOBJ_OPEN(s_rd_obj, path, 1 /* read */, 0 /* main volume */, 0x1000, 1, s_rd_cache);
    if (RA_FOBJ_READY(s_rd_obj)) { s_rd_live = 1; return 1; }
    RA_FOBJ_CLOSE(s_rd_obj);
    return 0;
}

/* Bytes read (0 at EOF), or -1 on an OS error. */
static int32_t rd_read(void *buf, uint32_t n)
{
    if (!s_rd_live) return -1;
    uint64_t got64 = 0;   /* 64-bit slot, low word holds the count (hb_fs.c) */
    int status = RA_FOBJ_READ(s_rd_obj, n, buf, (uint32_t *)&got64);
    /* 39A10023, 0x080679dc..0x08067a24. A read starting exactly at
     * EOF returns 5 and zero bytes. pf_step still validates every frame. */
    if (status == 5 && !got64) return 0;
    if (status != 0) return -1;
    uint32_t got = (uint32_t)got64;
    if (got > n) return -1;
    return (int32_t)got;
}

static void pf_cancel(void)
{
    rd_close();
    s.pf_state = PF_IDLE;
    s.pf_k = -1;
    s.pf_len = 0;
}

static void pf_fail(void)
{
    rd_close();
    s.pf_state = PF_FAILED;
    s.perf.seg_prefetch_fail++;
    if (++s.pf_fails >= PF_MAX_FAILS) s.perf.prefetch_enabled = 0;
    seg_trace(SEGK_PF_FAIL, s.pf_k, s.pf_max_us, s.pf_sum_us);
}

static void pf_note(uint32_t us)
{
    if (us > s.pf_max_us) s.pf_max_us = us;
    s.pf_sum_us += us;
    if (us > s.perf.max_chunk_us) s.perf.max_chunk_us = us;
}

/* One bounded unit of prefetch work: open the next segment, or read one
 * PF_CHUNK into the second buffer. Returns 1 if it did any OS call. */
static int pf_step(void)
{
    if (!s.nxt_buf || !s.perf.prefetch_enabled) return 0;
    if (s.pf_state == PF_IDLE) {
        if (s.seg_k < 0) return 0;
        int k = s.seg_k + 1;
        if (k >= s.info.segment_count) return 0;
        char path[256];
        if (!build_seg_path(path, (int)sizeof path, k)) return 0;
        s.pf_k = k;
        s.pf_len = 0;
        s.pf_max_us = 0;
        s.pf_sum_us = 0;
        uint32_t t0 = us_now();
        int ok = rd_open(path);
        pf_note(us_now() - t0);
        if (!ok) { pf_fail(); return 1; }
        s.pf_state = PF_READING;
        return 1;
    }
    if (s.pf_state != PF_READING) return 0;

    if (s.pf_chunk < PF_CHUNK_MIN || s.pf_chunk > PF_CHUNK) s.pf_chunk = PF_CHUNK;
    uint32_t chunk = s.pf_finishing ? PF_CHUNK : s.pf_chunk;
    uint32_t want = SEG_BUF_CAP - s.pf_len;
    if (want > chunk) want = chunk;
    int32_t got = 0;
    if (want) {
        uint32_t t0 = us_now();
        got = rd_read((uint8_t *)s.nxt_buf + s.pf_len, want);
        uint32_t dt = us_now() - t0;
        pf_note(dt);
        if (got < 0) { pf_fail(); return 1; }
        s.pf_len += (uint32_t)got;
        /* Slow storage: halve the read; fast: grow back to PF_CHUNK. A
         * synchronous finish (pf_take) uses full chunks and does not adapt. */
        if (s.pf_finishing) { /* keep the per-tick chunk */ }
        else if (dt > PF_CALL_BUDGET_US && s.pf_chunk > PF_CHUNK_MIN) s.pf_chunk >>= 1;
        else if (dt < PF_CALL_BUDGET_US / 3u && s.pf_chunk < PF_CHUNK) s.pf_chunk <<= 1;
    }
    if ((uint32_t)got < want || s.pf_len >= SEG_BUF_CAP) {
        rd_close();
        s.pf_len = seg_payload_bytes(s.nxt_buf, s.pf_len, s.pf_k);
        if (!s.pf_len) {
            pf_fail();
            return 1;
        }
        s.pf_state = PF_READY;
        s.pf_fails = 0;
    }
    return 1;
}

/* Charge open, validation and close to the step that performed the work.
 * Measure only playback prefetch here. Forced completion is RASEG kind 3. */
static void pf_schedule(void)
{
    if (!s.nxt_buf || !s.perf.prefetch_enabled) return;
    if (s.pf_state != PF_IDLE && s.pf_state != PF_READING) return;
    if (s.pf_state == PF_IDLE && (s.seg_k < 0 || s.seg_k + 1 >= s.info.segment_count)) return;
    /* PCM waiting behind the quiet loop has no sounding head yet.
     * Use the same verified counter for admission and the trace. */
    uint32_t frames = ra_out_confirmed_lead();
    if (frames < PF_LOW_WATER_FRAMES) return;
    if (s.pf_state == PF_IDLE) {
        s.pf_min_lead = UINT32_MAX;
        s.pf_step_peak = 0;
    }
    uint32_t lead = lead_us(frames);
    uint32_t t = us_now();
    if (!pf_step()) return;
    uint32_t dt = us_now() - t;
    if (lead < s.pf_min_lead) s.pf_min_lead = lead;
    if (dt > s.pf_step_peak) s.pf_step_peak = dt;
    if (s.pf_state == PF_READY) RA_TRACE("RAREAD", s.pf_min_lead, s.pf_step_peak);
}

/* Use the prefetched buffer for segment k if possible (finishing a read that
 * is still in progress synchronously). Returns 1 when seg_buf now holds k. */
static int pf_take(int k)
{
    if (s.pf_k != k || !s.nxt_buf) return 0;
    uint32_t kind = SEGK_PREFETCHED;
    if (s.pf_state == PF_READING) {
        kind = SEGK_FINISHED;
        /* Finish from pf_len (keep what is already read) with full PF_CHUNK
         * reads, whatever the adaptive per-tick chunk has shrunk to: the
         * remaining bytes cost at most one synchronous whole read (no open),
         * so a crossing/seek here never blocks longer than the old path. The
         * guard covers the remaining bytes + the EOF read. */
        uint32_t guard = (SEG_BUF_CAP - s.pf_len) / PF_CHUNK + 4u;
        s.pf_finishing = 1;
        while (s.pf_state == PF_READING && guard--) pf_step();
        s.pf_finishing = 0;
    }
    if (s.pf_state != PF_READY) { pf_cancel(); return 0; }
    void *t = s.seg_buf;
    s.seg_buf = s.nxt_buf;
    s.nxt_buf = t;
    s.seg_k = k;
    s.seg_len = s.pf_len;
    s.seg_pos = 0;
    seg_meta(k);
    if (kind == SEGK_PREFETCHED) s.perf.seg_prefetched++;
    else s.perf.seg_prefetch_finished++;
    seg_trace(kind, k, s.pf_max_us, s.pf_sum_us);
    s.pf_state = PF_IDLE;
    s.pf_k = -1;
    s.pf_len = 0;
    return 1;
}

/* Load segment k into the heap buffer if it is not already there: from the
 * prefetch buffer when it holds k, else with one synchronous whole read
 * (start/seek/starve, or prefetch unavailable). */
static int seg_ensure(int k, uint32_t sync_kind)
{
    if (k < 0 || k >= s.info.segment_count) return 0;
    if (s.seg_k == k && s.seg_len > 0) return 1;
    if (pf_take(k)) return 1;
    pf_cancel();
    s.seg_k = -1;
    s.seg_len = 0;
    s.seg_pos = 0;
    if (!s.seg_buf) return 0;
    char path[256];
    if (!build_seg_path(path, (int)sizeof path, k)) return 0;
    uint32_t t0 = us_now();
#ifdef RA_REFILL_WORKER
    /* Keep the worker away from the SDK's UI/autosave file object. */
    int32_t got = rd_open(path) ? rd_read(s.seg_buf, SEG_BUF_CAP) : -1;
    rd_close();
    uint32_t n = got > 0 ? (uint32_t)got : 0;
#else
    uint32_t n = hb_fs_read(path, s.seg_buf, SEG_BUF_CAP);
#endif
    uint32_t dt = us_now() - t0;
    if (dt > s.perf.max_sync_read_us) s.perf.max_sync_read_us = dt;
    s.perf.seg_sync_reads++;
    seg_trace(sync_kind, k, dt, dt);
    if (n == 0) return 0;
    s.seg_k = k;
    /* Keep the existing best-effort decode for truncated sync reads. */
    uint32_t payload = seg_payload_bytes(s.seg_buf, n, k);
    s.seg_len = payload ? payload : n;
    s.seg_pos = 0;
    seg_meta(k);
    return 1;
}

/* Rewind the decoder to the start of segment k's file. */
static int seg_rewind(int k, uint32_t sync_kind)
{
    if (!seg_ensure(k, sync_kind)) return 0;
    s.seg_pos = 0;
    seg_meta(k);
    return 1;
}

#ifdef RA_ARM_VFP
int mp3dec_decode_frame_vfp(mp3dec_t *, const uint8_t *, int, mp3d_sample_t *,
                            mp3dec_frame_info_t *);
#endif

static uint32_t decode_peak, decode_sum, decode_count, decode_vfp;

static void report_decode(void)
{
    if (!decode_count) return;
    RA_TRACE("RADECUS", decode_peak, decode_sum / decode_count);
    RA_TRACE("RAMP3", decode_count, decode_vfp);
    ra_out_stats_t st;
    ra_out_get_stats(&st);
    RA_TRACE("RAFEED", lead_us(st.min_link_frames),
             (clamp16(st.unknown_links) << 16) | clamp16(st.links));
    decode_peak = decode_sum = decode_count = decode_vfp = 0;
}

static int decode_pcm(mp3dec_t *dec, const uint8_t *data, int len,
                      mp3d_sample_t *pcm, mp3dec_frame_info_t *info)
{
    uint32_t start = us_now();
    int n;
#ifdef RA_ARM_VFP
    /* Check the firmware's lazy FP handler and both scheduler pointers
     * before attaching either the draw task (seek) or the refill task. */
    const volatile uint32_t *handler = (const volatile uint32_t *)0x0862d294u;
    if (handler[0] == 0xe92d4070u && handler[3] == 0xe5900030u &&
        handler[22] == 0x0890b950u && handler[24] == 0x0890b97cu &&
        hb_fpu_attach_current_task(NULL) > 0) {
        ++decode_vfp;
        n = mp3dec_decode_frame_vfp(dec, data, len, pcm, info);
    } else
#endif
    {
        n = mp3dec_decode_frame(dec, data, len, pcm, info);
    }
    uint32_t dt = us_now() - start;
    ++decode_count;
    decode_sum += dt;
    if (dt > decode_peak) decode_peak = dt;
    return n;
}

/* Decode the next file frame of the loaded segment into s.pcm.
 * Returns  1: PCM ready (s.pcm_len samples/channel, s.pcm_pos = 0)
 *          0: frame consumed but no PCM (bit-reservoir priming on cold start)
 *         -1: end of buffer / no usable frame (never loops) */
static int seg_decode_frame(void)
{
    if (!s.seg_buf || s.seg_len == 0 || s.seg_pos >= s.seg_len) return -1;
    mp3dec_frame_info_t fi;
    int samples = decode_pcm(&s.dec,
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
    if (s.mono_44100 && (spc != 1 || fi.hz != 22050)) return -1;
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

/* Decode and discard every file frame before `want_frame` (a file frame index
 * within the loaded segment). Any PCM those frames produce is dropped; frames
 * that return no PCM (bit-reservoir priming on cold start) are simply consumed
 * and counted via seg_frame. On return seg_frame == want_frame and no PCM is
 * pending, so the next seg_decode_frame() decodes file frame `want_frame`.
 *
 * With P = preroll_frames this drops exactly the PCM of the copied preroll
 * output frames (2..P-1, i.e. (P - 2) * frame_samples samples for P = 4) and
 * any no-PCM lead frames, matching tools/stream_prep.py's verified layout. */
static int seg_advance_to_frame(uint32_t want_frame)
{
    s.pcm_len = 0;
    s.pcm_pos = 0;
    uint32_t guard = 0;
    while (s.seg_frame < want_frame) {
        int r = seg_decode_frame();
        if (r < 0) return 0;
        s.pcm_len = 0;
        s.pcm_pos = 0;
        if (++guard > 200000u) return 0;
    }
    return s.seg_frame == want_frame;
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
    if (!seg_rewind(seg, SEGK_SYNC_SEEK)) return 0;
    if (local >= s.seg_real) return 0;
    mp3dec_init(&s.dec);
    s.pcm_len = 0;
    s.pcm_pos = 0;

    /* Real local MP3 frame `local` lives at file frame seg_pre + local: the
     * file begins with seg_pre copied preroll frames. With P = 4 this is
     * 4 + local; all PCM from earlier file frames (preroll output + lead
     * frames) is discarded, never counted on the position timeline. */
    uint32_t target_file = s.seg_pre + local;
    if (target_file >= s.seg_total) return 0;

    /* Fast-skip header-only up to PRIME_FRAMES before the target, then re-init
     * and fully decode the last frames so the bit reservoir is primed. Host
     * verified bit-exact against a full cold decode for every local frame of
     * both segment 0 and a primed segment. */
    uint32_t fast = target_file > PRIME_FRAMES ? target_file - PRIME_FRAMES : 0u;
    uint32_t guard = 0;
    while (s.seg_frame < fast) {
        int r = seg_skip_frame();
        if (r != 1) return 0;
        if (++guard > 100000u) return 0;
    }
    if (fast > 0) mp3dec_init(&s.dec);
    if (!seg_advance_to_frame(target_file)) return 0;

    /* Decode the target MP3 frame and start inside it at sample `intra`. */
    int r = seg_decode_frame();
    if (r != 1) return 0;
    if (intra > 0) {
        if (intra >= (uint32_t)s.pcm_len) return 0;
        s.pcm_pos = (int)intra;
    }
    if (s.mono_44100) s.previous = s.pcm[s.pcm_pos];
    s.cur_frame = target;
    s.rendered = 0;
    s.rates[0] = (rate_mark_t){0, target, s.speed};
    s.rate_count = 1;
    memset(&s.tempo, 0, sizeof s.tempo);
    return 1;
}

/* Move from the exhausted segment k to k+1: load it, reset the decoder, and
 * decode/discard every file frame before the real content (the copied
 * preroll frames). For P = 4 this drops the PCM of file frames 2 and 3
 * ((P - 2) * frame_samples samples) and consumes the two no-PCM lead frames,
 * so the next decoded PCM frame is real local frame 0 of segment k+1. Total
 * emitted PCM frames across all segments is then exactly
 * total_frames * frame_samples. */
static int advance_segment_for_play(void)
{
    if (s.seg_k < 0) return 0;
    int nextk = s.seg_k + 1;
    if (nextk >= s.info.segment_count) return 0;
    if (!seg_rewind(nextk, SEGK_SYNC_PLAY)) return 0;
    mp3dec_init(&s.dec);
    s.pcm_len = 0;
    s.pcm_pos = 0;
    if (!seg_advance_to_frame(s.seg_pre)) return 0;
    return 1;
}

/* ---- pull callback (source -> output blocks) ----------------------------- */

static unsigned read_source(int16_t *dst, unsigned want)
{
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
            if (s.mono_44100) {
                memcpy(dst + got, src, n * sizeof *src);
            } else if (s.pcm_ch == 1) {
                int16_t *d = dst + (size_t)got * 2u;
                for (uint32_t i = 0; i < n; i++) {
                    int16_t v = src[i];
                    d[2 * i] = v;
                    d[2 * i + 1] = v;
                }
            } else {
                memcpy(dst + (size_t)got * 2u, src, n * 2u * sizeof *src);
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

static uint32_t player_pull(int16_t *dst, uint32_t want, void *ctx)
{
    (void)ctx;
    unsigned got;
    if (s.mono_44100) {
        /* Store 22.05 kHz samples in the upper half of the caller's buffer.
         * Write 44.1 kHz pairs forward, always behind the next unread value. */
        int16_t *mono = dst + want;
        got = ra_tempo_pull(&s.tempo, s.speed, mono, want, read_source);
        int last = s.previous;
        for (unsigned i = 0; i < got; ++i) {
            int value = mono[i];
            dst[2 * i] = (int16_t)((last + value) >> 1);
            dst[2 * i + 1] = (int16_t)value;
            last = value;
        }
        s.previous = (int16_t)last;
    } else {
        got = read_source(dst, want);
    }
    s.rendered += got;
    return got;
}

/* ---- player state -------------------------------------------------------- */

static uint64_t media_frame(uint64_t done, unsigned *speed)
{
    unsigned i = s.rate_count - 1;
    while (i && s.rates[i].output > done) --i;
    const rate_mark_t *m = &s.rates[i];
    if (speed) *speed = m->percent;
    uint64_t delta = done - m->output;
    if (m->percent == 50) delta /= 2;
    if (m->percent == 200) delta *= 2;
    /* The final 2x pair may have only one source sample. */
    uint64_t frame = m->source + delta;
    return frame < s.cur_frame ? frame : s.cur_frame;
}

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
    uint64_t f = media_frame(p.completed_frames, NULL);
    if (f > total) f = total;
    finish_playback(f, 1, 0);
    report_decode();
    RA_TRACE("RAEND", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
}

static void capture_current_position(void)
{
    ra_out_pos_t p;
    ra_out_get_pos(&p);
    uint64_t total = total_pcm_frames();
    uint64_t f = media_frame(p.completed_frames + p.in_block_frames, NULL);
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
        RA_TRACE("RAEND", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
        return 1;
    }
    if (!decoder_seek(target)) {
        ra_out_stop();
        finish_playback(target, 0, 1);
        RA_TRACE("RAERR", 3, (uint32_t)(target / ((uint64_t)s.info.frame_samples * fps)));
        return 0;
    }
    s.dec_err_logged = 0;

    unsigned flags = RA_OUT_FADE_IN | (s.mono_44100 ? RA_OUT_MONO_44100 : 0);
    if (s.speed == 200) flags |= RA_OUT_PRIME_NEXT;
    if (!ra_out_start((uint32_t)s.info.sample_rate, player_pull, &s, flags)) {
        ra_out_stop();
        finish_playback(target, 0, 1);
        RA_TRACE("RAERR", 6, (uint32_t)target);
        return 0;
    }

    s.playing = 1;
    s.paused = 0;
    s.ended = 0;
    s.ever_played = 1;
    s.perf_valid = 0;           /* do not count the gap before this start */
    s.perf_win_start_us = us_now();
#if RA_SEG_PREFETCH
    /* Second segment buffer, allocated lazily after the PCM blocks so the
     * output never loses its heap to the prefetch. Same largest-block guard. */
    if (!s.nxt_buf && !s.nxt_denied) {
        if (hb_os_heap_largest() >= SEG_BUF_CAP + RESERVE_MARGIN) s.nxt_buf = hb_os_alloc(SEG_BUF_CAP);
        if (!s.nxt_buf) {
            s.nxt_denied = 1;
            s.perf.prefetch_enabled = 0;
            RA_TRACE("RASEG", SEGK_PF_OFF << 24, hb_os_heap_largest());
        }
    }
#endif
    s.held_frame = target;
    s.held_ms = frame_to_ms(target);
    if (s.held_ms > s.duration_ms) s.held_ms = s.duration_ms;

    /* A decode failure on the very first pull finishes immediately. */
    sync_playing_end();
    return 1;
}

static void player_unload_hook(void)
{
    pf_cancel();
    if (s.seg_buf) {
        hb_os_free(s.seg_buf);
        s.seg_buf = 0;
    }
    if (s.nxt_buf) {
        hb_os_free(s.nxt_buf);
        s.nxt_buf = 0;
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
    pf_cancel();
    memset(&s, 0, sizeof s);
    s.seg_k = -1;
    s.pf_k = -1;
    decode_peak = decode_sum = decode_count = decode_vfp = 0;
    s.perf.prefetch_enabled = RA_SEG_PREFETCH ? 1 : 0;
    /* The output counters outlive a book. Start a new trace baseline so
     * a previous gap does not trigger a report and throttle the next one. */
    ra_audio_reset_perf();
    s.und_logged = s.perf.underrun_base + s.perf.starve_base;

    if (!book_root || !book_root[0] || !info || !info->present) {
        RA_TRACE("RAERR", 1, 0);
        return 0;
    }
    s.info = *info;
#ifndef RA_STEREO_OUTPUT
    s.mono_44100 = info->sample_rate == 22050 && info->channels == 1;
#endif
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
    /* Verified on host: minimp3 consumes 2 lead frames without PCM on a cold
     * segment and needs the two PCM preroll frames after them to prime the
     * bit reservoir; P = 4 is bit-exact, P = 2/3 corrupt the first real
     * frames of segments k > 0. The packer default is 4. */
    if (s.info.preroll_frames < 4 || s.info.preroll_frames > 64) bad = 1;
    if (s.info.preroll_frames > s.info.frames_per_segment) bad = 1;
    if (s.info.total_frames < 1) bad = 1;
    if (s.info.segment_count < 1 || s.info.segment_count > 99999) bad = 1;
    if (!s.info.dir[0] || !s.info.pattern[0]) bad = 1;
    if (cstr_len(book_root) >= sizeof s.root) bad = 1;
    if (bad) {
        RA_TRACE("RAERR", 2, 0);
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
        RA_TRACE("RAERR", 4, hb_os_heap_largest());
        return 0;
    }
    s.seg_buf = hb_os_alloc(SEG_BUF_CAP);
    if (!s.seg_buf) {
        RA_TRACE("RAERR", 4, 0);
        return 0;
    }

    /* Fail open early if the first segment is not on disk. */
    char path[256];
    if (!build_seg_path(path, (int)sizeof path, 0) || !hb_fs_exists(path)) {
        hb_os_free(s.seg_buf);
        s.seg_buf = 0;
        RA_TRACE("RAERR", 5, 0);
        return 0;
    }

    s.ok = 1;
    s.playing = 0;
    s.paused = 1;
    s.ended = 0;
    s.speed = 100;
    s.cur_frame = 0;
    s.held_frame = 0;
    s.held_ms = 0;
    RA_TRACE("RAOPEN", (uint32_t)s.info.segment_count, (uint32_t)s.info.total_frames);
    return 1;
}

void ra_audio_close(void)
{
    if (s.ok) ra_out_close();     /* detaches the pull, silences, frees PCM when safe */
    pf_cancel();
    if (s.seg_buf) {
        hb_os_free(s.seg_buf);
        s.seg_buf = 0;
    }
    if (s.nxt_buf) {
        hb_os_free(s.nxt_buf);
        s.nxt_buf = 0;
    }
    s.nxt_denied = 0;
    if (s.ok) RA_TRACE("RACLOSE", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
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
    /* A pause captures a sample offset more precise than its UI timestamp.
     * Resume that exact sample unless the caller supplied a different time. */
    uint64_t target = s.paused && ms < s.duration_ms && ms == s.held_ms
                    ? s.held_frame : ms_to_frame(ms);
    const char *tag = (s.paused && s.ever_played) ? "RARESUM" : "RASTART";
    RA_TRACE(tag, (uint32_t)ms, (uint32_t)target);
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
    uint64_t f = media_frame(p.completed_frames + p.in_block_frames, NULL);
    if (f > total) f = total;
    finish_playback(f, 0, 1);
    ra_out_pause();
    /* Keep a completed prefetch; do not hold a file open while paused. */
    if (s.pf_state != PF_READY) pf_cancel();
    s.perf_valid = 0;
    RA_TRACE("RAPAUS", (uint32_t)s.held_ms, p.hw_pos_valid ? 1u : 0u);
    return 1;
}

int ra_audio_set_speed(unsigned percent)
{
    if (!s.ok || (percent != 50 && percent != 100 && percent != 200)) return 0;
    if (percent != 100 && !s.mono_44100) return 0;
    if (percent == s.speed) return 1;
    sync_playing_end();
    uint64_t boundary = 0;
    if (s.playing) {
        ra_out_pos_t p;
        ra_out_get_pos(&p);
        /* Keep the mark for the current block, even on a transiently
         * unreadable in-block counter. Discard only fully retired changes. */
        unsigned skip = 0;
        while (skip + 1 < s.rate_count &&
               s.rates[skip + 1].output <= p.completed_frames) ++skip;
        if (skip) {
            s.rate_count -= skip;
            memmove(s.rates, s.rates + skip, s.rate_count * sizeof *s.rates);
        }
        boundary = s.rendered + s.tempo.remaining;
        uint64_t source = s.cur_frame - s.tempo.buffered;
        if (s.rates[s.rate_count - 1].output == boundary) --s.rate_count;
        if (s.rate_count == RATE_MARKS) return 0;
        s.rates[s.rate_count++] = (rate_mark_t){boundary, source, percent};
    }
    s.speed = percent;
    /* The output-frame boundary lets a second decoder replay the exact
     * handoff without rounding a position or estimating UI latency. */
    RA_TRACE("RATEMPO", percent, (uint32_t)boundary);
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
        RA_TRACE("RASEEK", (uint32_t)ms, (uint32_t)target);
        uint32_t t = us_now();
        int ok = player_play_from(target);
        RA_TRACE("RAJUMP", (uint32_t)ms, us_now() - t);
        return ok;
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
    pf_cancel();
    s.perf_valid = 0;
    RA_TRACE("RASTOP", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
}

static uint32_t frames_to_ms32(uint32_t frames)
{
    uint32_t rate = (uint32_t)s.info.sample_rate;
    return rate ? (uint32_t)(((uint64_t)frames * 1000u) / rate) : 0u;
}

/* RAUND: v1 = cumulative underruns (chain ran dry), v2 = starves << 16 |
 * position seconds. First event immediately, then at most every 5 s while
 * the count keeps rising. */
static void und_check(uint32_t now)
{
    ra_out_stats_t st;
    ra_out_get_stats(&st);
    s.perf.underruns = st.underruns;
    s.perf.starves = st.starves;
    s.perf.catchup_slices = st.catchup_slices;
    uint32_t sum = st.underruns + st.starves;
    if (sum == s.und_logged) return;
    if (s.und_any_logged && now - s.und_last_us < UND_PERIOD_US) return;
    s.und_logged = sum;
    s.und_last_us = now;
    s.und_any_logged = 1;
    uint32_t pos_s = (uint32_t)(frame_to_ms(s.cur_frame) / 1000);
    RA_TRACE("RAUND", st.underruns, (clamp16(st.starves) << 16) | clamp16(pos_s));
}

/* RAPERF every 5 s while playing:
 *   v1 = max tick-to-tick interval ms << 16 | average interval ms
 *        (the max interval IS the worst tick lateness the queue absorbed)
 *   v2 = max ra_audio_tick cost in 0.1 ms << 16 | min queued lead ms */
static void perf_account(uint32_t t0, uint32_t t1)
{
    uint32_t cost = t1 - t0;
    if (!s.playing) { s.perf_valid = 0; return; }
    uint32_t lead_ms = frames_to_ms32(ra_out_lead_frames());
    if (s.perf_valid) {
        uint32_t dt = t0 - s.perf_last_us;
        if (dt > s.win_max_loop_us) s.win_max_loop_us = dt;
        s.win_sum_loop_us += dt;
        s.win_n++;
        if (dt > s.perf.max_loop_us) s.perf.max_loop_us = dt;
    } else {
        s.perf_win_start_us = t0;
        s.win_max_loop_us = s.win_sum_loop_us = s.win_n = s.win_max_tick_us = 0;
        s.win_min_lead = 0xffffffffu;
    }
    if (cost > s.win_max_tick_us) s.win_max_tick_us = cost;
    if (cost > s.perf.max_tick_us) s.perf.max_tick_us = cost;
    /* Lead is only meaningful while the source still feeds the chain (at
     * the end of the stream it drains to 0 by design). */
    ra_out_stats_t os;
    ra_out_get_stats(&os);
    if (!os.source_done) {
        if (lead_ms < s.win_min_lead) s.win_min_lead = lead_ms;
        if (s.perf_valid && lead_ms < s.perf.min_lead_ms) s.perf.min_lead_ms = lead_ms;
    }
    s.perf_valid = 1;
    s.perf_last_us = t0;
    s.perf.ticks++;

    if (t0 - s.perf_win_start_us >= PERF_PERIOD_US && s.win_n) {
        uint32_t avg = s.win_sum_loop_us / s.win_n;
        uint32_t minl = s.win_min_lead == 0xffffffffu ? 0u : s.win_min_lead;
        RA_TRACE("RAPERF",
                     (clamp16(s.win_max_loop_us / 1000u) << 16) | clamp16(avg / 1000u),
                     (clamp16(s.win_max_tick_us / 100u) << 16) | clamp16(minl));
        report_decode();
        s.perf.perf_traces++;
        s.perf_win_start_us = t0;
        s.win_max_loop_us = s.win_sum_loop_us = s.win_n = s.win_max_tick_us = 0;
        s.win_min_lead = 0xffffffffu;
    }
}

void ra_audio_tick(void)
{
    uint32_t t0 = us_now();
    ra_out_tick();
    if (!s.ok) return;
    if (!s.playing) { s.perf_valid = 0; return; }

    /* Rebase only if the stalled voice could not be verified. Preserve
     * confirmed in-block progress as well as the fully retired blocks. */
    uint64_t done = 0;
    if (ra_out_take_starved(&done)) {
        uint64_t total = total_pcm_frames();
        uint64_t f = media_frame(done, NULL);
        if (f > total) f = total;
        if (f >= total) {
            ra_out_stop();
            finish_playback(total, 1, 0);
            RA_TRACE("RAEND", (uint32_t)s.held_ms, (uint32_t)s.held_frame);
            return;
        }
        if (!decoder_seek(f)) {
            ra_out_stop();
            finish_playback(f, 0, 1);
            RA_TRACE("RAERR", 3, (uint32_t)f);
            return;
        }
        s.dec_err_logged = 0;
    }

    sync_playing_end();
    if (!s.playing) { s.perf_valid = 0; und_check(t0); return; }

    /* Keep the file call out of an already expensive decode tick. In
     * particular a 15 ms open after a crossing can exceed the 30 ms gate. */
    {
        ra_out_stats_t os;
        ra_out_get_stats(&os);
        if (os.last_tick_slices <= 1u && us_now() - t0 < 12000u) pf_schedule();
    }

    und_check(t0);
    perf_account(t0, us_now());
}

void ra_audio_get_perf(ra_audio_perf_t *out)
{
    if (!out) return;
    ra_out_stats_t st;
    ra_out_get_stats(&st);
    s.perf.underruns = st.underruns;
    s.perf.starves = st.starves;
    s.perf.catchup_slices = st.catchup_slices;
    *out = s.perf;
    out->prefetch_ready = (s.pf_state == PF_READY) ? 1 : 0;
}

uint32_t ra_audio_refill_delay_us(void)
{
    if (!s.playing) return 50000u;
    /* Keep the original pace at double speed, at low water, while reading
     * the next segment and whenever the mixer position is uncertain. */
    if (!s.mono_44100 || s.speed > 100 ||
        (s.seg_k + 1 < s.info.segment_count && s.pf_state != PF_READY))
        return 20000u;
    return ra_out_confirmed_lead() >= 2u * PF_LOW_WATER_FRAMES ? 45000u : 20000u;
}

void ra_audio_reset_perf(void)
{
    ra_out_stats_t st;
    ra_out_get_stats(&st);
    int en = s.perf.prefetch_enabled;
    memset(&s.perf, 0, sizeof s.perf);
    s.perf.prefetch_enabled = en;
    s.perf.min_lead_ms = 0xffffffffu;
    /* underrun counters stay cumulative in the output layer; report deltas */
    s.perf.underrun_base = st.underruns;
    s.perf.starve_base = st.starves;
}

void ra_audio_get_state(ra_audio_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!s.ok) return;

    out->audio_ok = 1;
    out->speed_pct = s.speed;
    sync_playing_end();

    if (s.playing) {
        ra_out_pos_t p;
        ra_out_get_pos(&p);
        uint64_t total = total_pcm_frames();
        uint64_t f = media_frame(p.completed_frames + p.in_block_frames, &out->speed_pct);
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
