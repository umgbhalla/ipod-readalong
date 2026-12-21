/*
 * test_audio_host.c — S5 host stall test for the ReadAlong audio engine.
 *
 * Compiles the REAL app/ra_audio.c + app/ra_audio_out.c + minimp3 against
 * hb_* stubs (stubs/) and a simulated RetailOS SFX voice engine:
 *
 *   - virtual clock (hb_time_uptime_us/ms); every simulated cost advances it
 *     and the voices consume samples while it advances (the OS audio task
 *     runs "during" a slow tick, exactly like on the device);
 *   - voices follow descriptor+0x54 NEXT chains, set/clear desc+0x64, write
 *     the voice pointer to desc+0x48 (cleared again with +0x64 at completion), latch the source frame count into
 *     desc+0x40, point voice+0x78 at the descriptor and decrement the
 *     remaining-source counter voice+0x50 per consumed sample (RetailOS
 *     39A10023 model, docs/research/G1.md). desc+0x34 must stay 0 (a positive
 *     duration would add a silent tail); voice fields are read-only;
 *   - the SFX descriptor ctor/dtor pair is counted: a descriptor is built
 *     once per slot and destroyed only when no voice holds it;
 *   - file I/O (hb_fs_read and the prefetch reader) and minimp3 decode charge
 *     device-like time (see cfg_default());
 *   - the UI is modelled as a fixed frame interval, a 100 ms poll with a UI
 *     cost, and injected stalls (periodic at sweeping phases + right after
 *     every segment-crossing tick).
 *
 * Every voice records the samples it actually played, so the tests check:
 *   - no underrun (output-layer counter, and exactly one data voice per run);
 *   - bit-exact content against a continuous minimp3 decode of the stream;
 *   - exact position accounting: ra_audio_get_state().pos_ms ==
 *     floor((target + samples really played) * 1000 / rate) at every poll;
 *   - bounded per-tick cost, RASEG/RAPERF/RAUND traces.
 *
 * Run: make -C app test-host   (see app/tests/Makefile)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_shared.h"
#include "../ra_audio.h"
#include "../ra_audio_out.h"
#include "../ra_tempo.h"
#include "minimp3.h"

#ifndef RA_SEG_PREFETCH
#define RA_SEG_PREFETCH 1
#endif

/* ---- simulated device ---------------------------------------------------- */

typedef struct {
    uint32_t out_rate;        /* mixer rate (voice+0x0c) */
    uint32_t open_us;         /* file open */
    uint32_t call_us;         /* per read call */
    uint32_t bytes_per_s;     /* storage throughput */
    uint32_t dec_full_us;     /* one full MP3 frame decode */
    uint32_t dec_skip_us;     /* header-only step */
    uint32_t heap_largest;
    int      fobj_fail;       /* prefetch reader cannot open */
    int      fobj_rewind;     /* reader re-reads from offset 0 every call (bad semantics) */
    int      fobj_eof;        /* EOF status after a final whole chunk */
    int      fobj_truncate;   /* report EOF after just the first chunk */
    int      stale_desc;      /* voice changed owner during a counter read */
} cfg_t;

static cfg_t cfg;

static void cfg_default(void)
{
    memset(&cfg, 0, sizeof cfg);
    cfg.out_rate = 22050;
    cfg.open_us = 15000;        /* assumption: FAT open on flash */
    cfg.call_us = 1000;
    cfg.bytes_per_s = 2000000;  /* assumption: 2 MB/s sustained read */
    cfg.dec_full_us = 1500;     /* assumption: soft-float minimp3 frame */
    cfg.dec_skip_us = 150;
    cfg.heap_largest = 16u << 20;
}

static uint64_t g_now_us;
static uint64_t g_mix_done;

typedef struct { uint64_t t_us; uint8_t *desc; size_t at; } mark_t;

typedef struct {
    uint32_t handle;
    int      live;
    int      quiet;          /* started on a self-looped descriptor (pause loop) */
    uint8_t *qdesc;
    uint8_t *desc;
    int16_t *pcm;
    uint32_t frames, pos;
    uint32_t step;           /* descriptor frames per logical 22050 Hz frame */
    int32_t  remain;
    uint64_t start_us;
    int16_t *rec;
    size_t   rec_n, rec_cap;
    mark_t  *marks;
    size_t   mark_n, mark_cap;
} voice_t;

#define MAXV 4096
static voice_t V[MAXV];
static int nV;
static uint32_t g_plays;

#define MAXH 8192
static const void *H[MAXH];
static int nH;

uint32_t host_ptr32(const void *p)
{
    if (!p) return 0;
    for (int i = 0; i < nH; i++) if (H[i] == p) return 0x08100000u + (uint32_t)i * 0x10u;
    if (nH >= MAXH) { fprintf(stderr, "handle table full\n"); exit(2); }
    H[nH] = p;
    return 0x08100000u + (uint32_t)(nH++) * 0x10u;
}

static void *ptr_of(uint32_t h)
{
    if (!h) return NULL;
    uint32_t i = (h - 0x08100000u) / 0x10u;
    if (i >= (uint32_t)nH) { fprintf(stderr, "bad handle %08x\n", h); exit(2); }
    return (void *)H[i];
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static voice_t *voice_of(uint32_t h)
{
    if (h < 0x09000000u) return NULL;
    uint32_t i = (h - 0x09000000u) / 0x100u;
    return i < (uint32_t)nV ? &V[i] : NULL;
}

static void set_source(voice_t *v, uint8_t *desc)
{
    v->desc = desc;
    desc[0x64] = 1;
    wr32(desc + 0x48, v->handle);
    v->pcm = (int16_t *)ptr_of(rd32(desc + 0x04));
    uint32_t channels = rd32(desc + 0x18);
    v->step = channels == 1 ? 2 : 1;
    if ((channels != 1 && channels != 2) || rd32(desc + 0x14) != v->step * cfg.out_rate ||
        rd32(desc + 0x1c) != 16 || (rd32(desc + 0x0c) % 4u) != 0) {
        fprintf(stderr, "unsupported SFX format or incomplete sample pair\n");
        exit(2);
    }
    v->frames = rd32(desc + 0x0c) / 4u;
    wr32(desc + 0x40, v->frames * v->step); /* setSource latches descriptor frames */
    if (rd32(desc + 0x34) != 0) {
        fprintf(stderr, "desc+0x34 = %u: exhaustion tail must stay empty\n", rd32(desc + 0x34));
        exit(2);
    }
    v->remain = (int32_t)(v->frames * v->step);
    v->pos = 0;
    if (v->mark_n == v->mark_cap) {
        v->mark_cap = v->mark_cap ? v->mark_cap * 2 : 64;
        v->marks = realloc(v->marks, v->mark_cap * sizeof *v->marks);
    }
    v->marks[v->mark_n++] = (mark_t){ g_now_us, desc, v->rec_n };
}

int g_sfx_ctors, g_sfx_dtors;
void host_sfx_ctor(void *d) { memset(d, 0, 0x80); g_sfx_ctors++; }
void host_sfx_dtor(void *d)
{
    uint8_t *p = (uint8_t *)d;
    if (p[0x64]) { fprintf(stderr, "RA_SFX_DTOR on a descriptor a voice holds\n"); exit(2); }
    for (int i = 0; i < nV; i++)
        if (V[i].live && V[i].desc == p) { fprintf(stderr, "RA_SFX_DTOR on a live voice's descriptor\n"); exit(2); }
    g_sfx_dtors++;
}
void *host_sfx_inst(void) { static int player; return &player; }
void host_sfx_play(void *player, void *desc)
{
    (void)player;
    if (nV >= MAXV) { fprintf(stderr, "too many voices\n"); exit(2); }
    voice_t *v = &V[nV];
    memset(v, 0, sizeof *v);
    v->handle = 0x09000000u + (uint32_t)nV * 0x100u;
    nV++;
    v->live = 1;
    v->start_us = g_now_us;
    uint8_t *d = (uint8_t *)desc;
    if (rd32(d + 0x54) == host_ptr32(d)) { v->quiet = 1; v->qdesc = d; }
    else g_plays++;
    if (getenv("RA_DEBUG_PLAYS") && g_plays > 1 && g_plays < 40) {
        int live = 0;
        for (int i = 0; i < nV - 1; i++) live += V[i].live;
        fprintf(stderr, "play #%u t=%.3fs desc=%p live_before=%d\n", g_plays, g_now_us / 1e6, desc, live);
    }
    set_source(v, d);
}

uint32_t host_voice_rd32(uint32_t h, uint32_t off)
{
    voice_t *v = voice_of(h);
    if (!v) return 0;
    if (off == 0x0c) return cfg.out_rate * v->step;
    if (off == 0x50) return (uint32_t)v->remain;
    if (off == 0x78) return cfg.stale_desc ? 0 : host_ptr32(v->desc);
    return 0;
}

static void mix_one(void)
{
    for (int i = 0; i < nV; i++) {
        voice_t *v = &V[i];
        if (!v->live) continue;
        if (v->pos < v->frames) {
            if (v->rec_n == v->rec_cap) {
                v->rec_cap = v->rec_cap ? v->rec_cap * 2 : 65536;
                v->rec = realloc(v->rec, v->rec_cap * sizeof *v->rec);
            }
            /* Stereo left, or the original after the interpolated sample.
             * pcm_check separately compares both samples at 44100 Hz. */
            v->rec[v->rec_n++] = v->pcm[2u * v->pos + v->step - 1u];
            v->pos++;
            v->remain -= (int32_t)v->step;
        }
        if (v->pos >= v->frames) {
            /* RetailOS completion (0x08631574..7c) clears desc+0x48 and +0x64
             * together before following NEXT (G1.md). */
            wr32(v->desc + 0x48, 0);
            v->desc[0x64] = 0;
            uint32_t nx = rd32(v->desc + 0x54);
            if (nx) set_source(v, (uint8_t *)ptr_of(nx));
            else v->live = 0;
        }
    }
}

static int g_mix_frozen;   /* OS audio task not running (e.g. app in background) */
static void sim_advance(uint64_t us)
{
    g_now_us += us;
    uint64_t due = (g_now_us * cfg.out_rate) / 1000000u;
    if (g_mix_frozen) { g_mix_done = due; return; }
    while (g_mix_done < due) { mix_one(); g_mix_done++; }
}

void host_busy_wait(void) { sim_advance(1000); }

uint32_t hb_time_uptime_us(void) { return (uint32_t)g_now_us; }
uint32_t hb_time_uptime_ms(void) { return (uint32_t)(g_now_us / 1000u); }

/* ---- traces --------------------------------------------------------------- */

typedef struct { char tag[9]; uint32_t v1, v2; uint64_t t_us; } trace_t;
static trace_t T[65536];
static int nT;
void hb_trace_log(const char *tag, uint32_t v1, uint32_t v2)
{
    if (nT >= 65536) return;
    snprintf(T[nT].tag, sizeof T[nT].tag, "%s", tag);
    T[nT].v1 = v1; T[nT].v2 = v2; T[nT].t_us = g_now_us;
    nT++;
}
static int trace_count(const char *tag, int kind)
{
    int n = 0;
    for (int i = 0; i < nT; i++)
        if (!strcmp(T[i].tag, tag) && (kind < 0 || (int)(T[i].v1 >> 24) == kind)) n++;
    return n;
}

/* ---- heap / shared / fs stubs -------------------------------------------- */

static hb_shared_t g_shared;
hb_shared_t *hb_shared = &g_shared;
/* Crude heap: "largest" shrinks by what is allocated. */
static uint64_t g_heap_used;
typedef struct { void *p; uint32_t n; } alloc_t;
static alloc_t A[64];
uint32_t hb_os_heap_largest(void)
{
    return g_heap_used >= cfg.heap_largest ? 0u : (uint32_t)(cfg.heap_largest - g_heap_used);
}
void *hb_os_alloc(uint32_t size)
{
    void *p = malloc(size);
    for (int i = 0; i < 64; i++) if (!A[i].p) { A[i].p = p; A[i].n = size; break; }
    g_heap_used += size;
    return p;
}
void hb_os_free(void *p)
{
    for (int i = 0; i < 64; i++) if (A[i].p == p && p) { g_heap_used -= A[i].n; A[i].p = NULL; break; }
    free(p);
}

static uint32_t g_max_io_call_us;
static void charge_io(uint32_t bytes, uint32_t fixed)
{
    uint64_t us = fixed + ((uint64_t)bytes * 1000000u) / cfg.bytes_per_s;
    if (us > g_max_io_call_us) g_max_io_call_us = (uint32_t)us;
    sim_advance(us);
}

bool hb_fs_exists(const char *path) { return access(path, R_OK) == 0; }
uint32_t hb_fs_read(const char *path, void *buf, uint32_t max_size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { sim_advance(cfg.open_us); return 0; }
    size_t n = fread(buf, 1, max_size, f);
    fclose(f);
    charge_io((uint32_t)n, cfg.open_us + cfg.call_us);
    return (uint32_t)n;
}

static FILE *g_rd;
void host_fobj_open(void *o, const char *path, int a2, int a3, uint32_t a4, uint32_t a5, void *a6)
{
    (void)o; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    if (g_rd) { fprintf(stderr, "reader opened twice\n"); exit(2); }
    g_rd = cfg.fobj_fail ? NULL : fopen(path, "rb");
    charge_io(0, cfg.open_us);
}
int host_fobj_ready(void *o) { (void)o; return g_rd != NULL; }
void host_fobj_close(void *o) { (void)o; if (g_rd) fclose(g_rd); g_rd = NULL; }
int host_fobj_read(void *o, uint32_t n, void *buf, uint32_t *got)
{
    (void)o;
    if (!g_rd) return -1;
    if (cfg.fobj_rewind) fseek(g_rd, 0, SEEK_SET);
    if (cfg.fobj_truncate && ftell(g_rd) > 0) { *got = 0; return 5; }
    size_t k = fread(buf, 1, n, g_rd);
    /* Pad the last read to force an exact chunk boundary, even when
     * different MP3 encoders produce different final frame sizes. */
    if (cfg.fobj_eof && k && k < n) {
        memset((uint8_t *)buf + k, 0, n - k);
        k = n;
    }
    *got = (uint32_t)k;
    charge_io((uint32_t)k, cfg.call_us);
    if (!k && feof(g_rd)) return cfg.fobj_eof;
    return 0;
}

int host_mp3dec_decode_frame(mp3dec_t *dec, const uint8_t *mp3, int mp3_bytes,
                             mp3d_sample_t *pcm, mp3dec_frame_info_t *info)
{
    sim_advance(pcm ? cfg.dec_full_us : cfg.dec_skip_us);
    return mp3dec_decode_frame(dec, mp3, mp3_bytes, pcm, info);
}

/* ---- fixture -------------------------------------------------------------- */

typedef struct {
    char root[256];
    ra_stream_info_t info;
    int16_t *ref;       /* continuous decode of the whole stream (mono) */
    size_t   ref_n;
    uint64_t total_pcm;
} pkg_t;

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f);
    b[n] = 0;
    if (len) *len = (size_t)n;
    return b;
}

static int json_int(const char *js, const char *key)
{
    char k[64];
    snprintf(k, sizeof k, "\"%s\"", key);
    const char *p = strstr(js, k);
    if (!p) return -1;
    p = strchr(p + strlen(k), ':');
    return p ? atoi(p + 1) : -1;
}

static void json_str(const char *js, const char *key, char *out, size_t cap)
{
    char k[64];
    snprintf(k, sizeof k, "\"%s\"", key);
    const char *p = strstr(js, k);
    out[0] = 0;
    if (!p) return;
    p = strchr(p + strlen(k), ':');
    if (!p) return;
    p = strchr(p, '"');
    if (!p) return;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap) out[i++] = *p++;
    out[i] = 0;
}

static uint32_t frame_len(const uint8_t *p)
{
    static const int br2[16] = {0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0};
    static const int sr2[3] = {22050, 24000, 16000};
    if (p[0] != 0xff || (p[1] & 0xe0) != 0xe0) return 0;
    int bri = (p[2] >> 4) & 15, sri = (p[2] >> 2) & 3, pad = (p[2] >> 1) & 1;
    if (((p[1] >> 3) & 3) != 2 || sri == 3) return 0;   /* fixture is MPEG2 */
    return (uint32_t)(72000 * br2[bri] / sr2[sri] + pad);
}

static int pkg_load(pkg_t *pk, const char *root)
{
    memset(pk, 0, sizeof *pk);
    snprintf(pk->root, sizeof pk->root, "%s", root);
    char path[512];
    snprintf(path, sizeof path, "%s/stream.json", root);
    char *js = slurp(path, NULL);
    if (!js) { fprintf(stderr, "missing %s (run make fixture)\n", path); return 0; }
    ra_stream_info_t *in = &pk->info;
    in->present = 1;
    json_str(js, "format", in->format, sizeof in->format);
    json_str(js, "codec", in->codec, sizeof in->codec);
    json_str(js, "dir", in->dir, sizeof in->dir);
    json_str(js, "pattern", in->pattern, sizeof in->pattern);
    in->sample_rate = json_int(js, "sample_rate");
    in->channels = json_int(js, "channels");
    in->bitrate_kbps = json_int(js, "bitrate_kbps");
    in->frame_samples = json_int(js, "frame_samples");
    in->frames_per_segment = json_int(js, "frames_per_segment");
    in->preroll_frames = json_int(js, "preroll_frames");
    in->total_frames = json_int(js, "total_frames");
    in->segment_count = json_int(js, "segment_count");
    in->duration_ms = json_int(js, "duration_ms");
    free(js);
    pk->total_pcm = (uint64_t)in->total_frames * (uint64_t)in->frame_samples;

    /* Rebuild the continuous stream: segment 0 whole + segments k>0 minus
     * their P copied preroll frames; decode it continuously. */
    size_t cap = 0, n = 0;
    uint8_t *all = NULL;
    for (int k = 0; k < in->segment_count; k++) {
        char sp[512], name[64];
        snprintf(name, sizeof name, in->pattern, k);
        snprintf(sp, sizeof sp, "%s/%s/%s", root, in->dir, name);
        size_t len;
        uint8_t *b = (uint8_t *)slurp(sp, &len);
        if (!b) { fprintf(stderr, "missing %s\n", sp); return 0; }
        size_t pos = 0;
        int skip = k ? in->preroll_frames : 0;
        while (pos + 4 <= len) {
            uint32_t fl = frame_len(b + pos);
            if (!fl) { fprintf(stderr, "bad frame in %s\n", sp); return 0; }
            if (skip > 0) { skip--; pos += fl; continue; }
            if (n + fl > cap) { cap = (cap + fl) * 2; all = realloc(all, cap); }
            memcpy(all + n, b + pos, fl);
            n += fl;
            pos += fl;
        }
        free(b);
    }
    static mp3dec_t dec;
    mp3dec_init(&dec);
    pk->ref = malloc((size_t)(pk->total_pcm + 4096) * sizeof(int16_t));
    mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    size_t pos = 0;
    while (pos < n) {
        mp3dec_frame_info_t fi;
        int s = mp3dec_decode_frame(&dec, all + pos, (int)(n - pos), pcm, &fi);
        if (fi.frame_bytes <= 0) break;
        pos += (size_t)fi.frame_bytes;
        for (int i = 0; i < s && pk->ref_n < pk->total_pcm + 4096; i++) pk->ref[pk->ref_n++] = pcm[i];
    }
    free(all);
    if (pk->ref_n != pk->total_pcm) {
        fprintf(stderr, "reference decode %zu != total_pcm %llu\n", pk->ref_n,
                (unsigned long long)pk->total_pcm);
        return 0;
    }
    return 1;
}

/* ---- run accounting ------------------------------------------------------ */

typedef struct {
    uint64_t target;      /* PCM frame the run started at */
    int      first_voice; /* voices with index >= this belong to the run */
    int      resume;      /* started from paused: data may ride the quiet voice */
    unsigned percent;
    uint64_t start_us;
    uint32_t plays0;
    uint32_t und0, starve0;
} run_t;

static int seg_included(const run_t *r, const voice_t *v, int vi, const mark_t *m)
{
    if (v->quiet) {
        if (!r->resume) return 0;
        if (m->desc == v->qdesc) return 0;
        return m->t_us >= r->start_us;
    }
    return vi >= r->first_voice;
}

/* Samples of real run content played so far; copies them into out if given. */
static size_t run_played(const run_t *r, int16_t *out, size_t cap)
{
    size_t n = 0;
    for (int vi = 0; vi < nV; vi++) {
        voice_t *v = &V[vi];
        for (size_t mi = 0; mi < v->mark_n; mi++) {
            mark_t *m = &v->marks[mi];
            if (!seg_included(r, v, vi, m)) continue;
            size_t a = m->at, b = mi + 1 < v->mark_n ? v->marks[mi + 1].at : v->rec_n;
            for (size_t k = a; k < b; k++) {
                if (out && n < cap) out[n] = v->rec[k];
                n++;
            }
        }
    }
    return n;
}

static ra_out_stats_t ostats(void) { ra_out_stats_t s; ra_out_get_stats(&s); return s; }

static void run_begin(run_t *r, uint64_t target, int resume)
{
    r->target = target;
    r->percent = 100;
    r->first_voice = nV;
    r->resume = resume;
    r->start_us = g_now_us;
    r->plays0 = g_plays;
    ra_out_stats_t s = ostats();
    r->und0 = s.underruns;
    r->starve0 = s.starves;
}

static int g_fail;
static int g_checks;
static int g_info_only;   /* informational scenario: report, do not print FAIL */
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; if (!g_info_only) { printf("    FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static uint64_t ms_to_frame(const pkg_t *pk, int32_t ms)
{
    uint64_t scaled = (uint64_t)ms * (uint64_t)pk->info.sample_rate;
    uint64_t f = scaled / 1000u + (scaled % 1000u != 0);
    return f > pk->total_pcm ? pk->total_pcm : f;
}

/* Compare the run's content with the reference (skipping the fade-in) up to
 * upto samples (0 = everything played so far). Returns mismatches. */
static size_t run_content_check(const pkg_t *pk, const run_t *r, size_t upto, size_t *compared)
{
    size_t n = run_played(r, NULL, 0);
    if (upto && upto < n) n = upto;
    int16_t *buf = malloc((n + 1) * sizeof *buf);
    run_played(r, buf, n);
    size_t fade = (size_t)(80u * (uint32_t)pk->info.sample_rate / 1000u);
    size_t bad = 0;
    *compared = 0;
    for (size_t i = fade; i < n; i++) {
        uint64_t f = r->target + i;
        if (f >= pk->ref_n) { bad++; continue; }
        if (buf[i] != pk->ref[f]) bad++;
        (*compared)++;
    }
    free(buf);
    return bad;
}

/* ---- driver --------------------------------------------------------------- */

typedef struct {
    uint32_t frame_us;          /* UI frame interval */
    uint32_t poll_ui_us;        /* UI work in the 100 ms poll */
    uint32_t stall_us;          /* periodic stall length (0 = none) */
    uint32_t stall_every_us;    /* period, chosen to sweep all block phases */
    uint32_t cross_stall_us;    /* stall right after a segment-crossing tick */
    uint64_t max_us;            /* run limit */
    int      check_pos;
} drive_t;

typedef struct {
    uint32_t max_tick_us;
    uint32_t polls, pos_bad, pos_nonmono;
    int32_t  last_pos;
    int      ended;
    uint32_t stalls, cross_stalls;
} drive_res_t;

static uint32_t seg_events(void)
{
    ra_audio_perf_t p;
    ra_audio_get_perf(&p);
    return p.seg_sync_reads + p.seg_prefetched + p.seg_prefetch_finished;
}

static void drive(const pkg_t *pk, const run_t *r, const drive_t *d, uint64_t dur_us, drive_res_t *res)
{
    uint64_t end = g_now_us + dur_us;
    uint64_t next_poll = g_now_us;
    uint64_t next_stall = g_now_us + (d->stall_every_us ? d->stall_every_us : 0);
    uint64_t last_frame = g_now_us;
    uint32_t segs = seg_events();
    res->last_pos = -1;
    while (g_now_us < end) {
        uint64_t t0 = g_now_us;
        ra_audio_tick();
        uint32_t cost = (uint32_t)(g_now_us - t0);
        if (cost > res->max_tick_us) res->max_tick_us = cost;

        uint32_t se = seg_events();
        if (se != segs) {
            segs = se;
            if (d->cross_stall_us) { sim_advance(d->cross_stall_us); res->cross_stalls++; }
        }

        if (g_now_us >= next_poll) {
            next_poll = g_now_us + 100000u;
            ra_audio_state_t st;
            ra_audio_get_state(&st);
            res->polls++;
            if (st.ended) { res->ended = 1; break; }
            if (d->check_pos && st.playing) {
                uint64_t truth = r->target + run_played(r, NULL, 0) * r->percent / 100;
                int32_t want = (int32_t)((truth * 1000u) / (uint64_t)pk->info.sample_rate);
                if (want > pk->info.duration_ms) want = pk->info.duration_ms;
                int near_end = truth + 2u * 7056u >= pk->total_pcm;
                int ok = near_end ? (st.pos_ms <= want && want - st.pos_ms <= 330) : (st.pos_ms == want);
                if (!ok) {
                    if (res->pos_bad < 5)
                        printf("    pos mismatch t=%llums pos=%d want=%d\n",
                               (unsigned long long)(g_now_us / 1000u), st.pos_ms, want);
                    res->pos_bad++;
                }
                if (st.pos_ms < res->last_pos) res->pos_nonmono++;
                res->last_pos = st.pos_ms;
            }
            sim_advance(d->poll_ui_us);
        }
        if (d->stall_us && g_now_us >= next_stall) {
            sim_advance(d->stall_us);
            res->stalls++;
            next_stall = g_now_us + d->stall_every_us;
        }
        uint64_t nf = last_frame + d->frame_us;
        if (g_now_us < nf) sim_advance(nf - g_now_us);
        last_frame = g_now_us;
    }
}

static drive_t drive_default(void)
{
    drive_t d;
    memset(&d, 0, sizeof d);
    d.frame_us = 33333;
    d.poll_ui_us = 8000;
    d.stall_every_us = 1730000;   /* not a multiple of 320 ms: sweeps every phase */
    d.max_us = 0;
    d.check_pos = 1;
    return d;
}

static void sim_reset(void)
{
    /* Let voices left over from the previous scenario drain the way they
     * would on the device (closed engine, faded blocks finish). */
    for (int i = 0; i < 90; i++) { ra_audio_tick(); sim_advance(33333); }
    for (int i = 0; i < nV; i++)
        if (V[i].live) { V[i].desc[0x64] = 0; V[i].live = 0; }
    for (int i = 0; i < nV; i++) { free(V[i].rec); free(V[i].marks); }
    memset(V, 0, sizeof V);
    nV = 0;
    g_plays = 0;
    nT = 0;
    g_max_io_call_us = 0;
}

/* ---- scenarios ------------------------------------------------------------ */

#define TICK_BUDGET_US 30000u   /* asserted per-tick cost bound with prefetch */

typedef struct {
    const char *name;
    uint32_t max_tick_us, max_loop_us, min_lead_ms, und, starves;
    uint32_t sync_reads, prefetched, finished, pf_fail, max_chunk_us, max_sync_us;
    size_t   compared, mismatches;
    uint32_t pos_bad, plays;
    int      ended;
} report_t;

static void print_report(const report_t *r)
{
    printf("  %-34s tick<=%5.1fms loop<=%6.1fms lead>=%4ums und=%u starve=%u plays=%u "
           "sync=%u pf=%u fin=%u fail=%u chunk<=%4.1fms sync<=%5.1fms cmp=%zu bad=%zu pos_bad=%u%s\n",
           r->name, r->max_tick_us / 1000.0, r->max_loop_us / 1000.0, r->min_lead_ms, r->und,
           r->starves, r->plays, r->sync_reads, r->prefetched, r->finished, r->pf_fail,
           r->max_chunk_us / 1000.0, r->max_sync_us / 1000.0, r->compared, r->mismatches,
           r->pos_bad, r->ended ? " ended" : "");
}

/* Full play-through from 0 with the given drive; returns the report. */
static report_t play_through(const char *name, const pkg_t *pk, const drive_t *d)
{
    sim_reset();
    report_t rep;
    memset(&rep, 0, sizeof rep);
    rep.name = name;
    if (!ra_audio_open(pk->root, &pk->info)) { CHECK(0, "%s: open failed", name); return rep; }
    run_t r;
    run_begin(&r, 0, 0);
    CHECK(ra_audio_start_at(0) == 1, "%s: start", name);
    drive_res_t res;
    memset(&res, 0, sizeof res);
    uint64_t dur = (uint64_t)pk->info.duration_ms * 1000u * 3u + 10000000u;
    drive(pk, &r, d, dur, &res);
    ra_audio_state_t st;
    ra_audio_get_state(&st);
    ra_audio_perf_t p;
    ra_audio_get_perf(&p);
    rep.max_tick_us = res.max_tick_us;
    rep.max_loop_us = p.max_loop_us;
    rep.min_lead_ms = p.min_lead_ms == 0xffffffffu ? 0 : p.min_lead_ms;
    rep.und = p.underruns - r.und0;
    rep.starves = p.starves - r.starve0;
    rep.sync_reads = p.seg_sync_reads;
    rep.prefetched = p.seg_prefetched;
    rep.finished = p.seg_prefetch_finished;
    rep.pf_fail = p.seg_prefetch_fail;
    rep.max_chunk_us = p.max_chunk_us;
    rep.max_sync_us = p.max_sync_read_us;
    rep.plays = g_plays - r.plays0;
    rep.pos_bad = res.pos_bad + res.pos_nonmono;
    rep.ended = st.ended;
    rep.mismatches = run_content_check(pk, &r, 0, &rep.compared);
    size_t played = run_played(&r, NULL, 0);
    CHECK(st.ended && st.pos_ms == pk->info.duration_ms, "%s: ended=%d pos=%d dur=%d", name,
          st.ended, st.pos_ms, pk->info.duration_ms);
    CHECK(played == pk->total_pcm, "%s: played %zu != total %llu", name, played,
          (unsigned long long)pk->total_pcm);
    CHECK(rep.mismatches == 0 && rep.compared + 1764 >= pk->total_pcm,
          "%s: content mismatches=%zu compared=%zu", name, rep.mismatches, rep.compared);
    CHECK(rep.pos_bad == 0, "%s: position errors=%u", name, rep.pos_bad);
    ra_audio_close();
    return rep;
}

static uint32_t g_tick_budget_us = TICK_BUDGET_US;
static void expect_smooth(const report_t *rep, const pkg_t *pk)
{
    CHECK(rep->und == 0 && rep->starves == 0, "%s: underruns=%u starves=%u", rep->name, rep->und, rep->starves);
    CHECK(rep->plays == 1, "%s: data voices started=%u (an underrun restarts the chain)", rep->name, rep->plays);
#if RA_SEG_PREFETCH
    CHECK(rep->max_tick_us <= g_tick_budget_us, "%s: max tick %u us > %u", rep->name, rep->max_tick_us, g_tick_budget_us);
    CHECK(rep->sync_reads == 1, "%s: sync whole-segment reads=%u (only the start may read synchronously)",
          rep->name, rep->sync_reads);
    CHECK(rep->prefetched == (uint32_t)pk->info.segment_count - 1u, "%s: prefetched=%u want %d", rep->name,
          rep->prefetched, pk->info.segment_count - 1);
#else
    (void)pk;
#endif
}

static void t_play_through(const pkg_t *big, const pkg_t *small)
{
    printf("[play-through] 30 fps, 8 ms UI poll, stalls at sweeping phases + after every crossing\n");
    const char *names[] = {"big: no stalls", "big: stall 50ms", "big: stall 100ms", "big: stall 150ms"};
    uint32_t stalls[] = {0, 50000, 100000, 150000};
    for (int i = 0; i < 4; i++) {
        drive_t d = drive_default();
        d.stall_us = stalls[i];
        d.cross_stall_us = stalls[i];
        report_t r = play_through(names[i], big, &d);
        print_report(&r);
        expect_smooth(&r, big);
    }
    {
        drive_t d = drive_default();
        d.frame_us = 100000;   /* 10 fps: exercise long intervals between ticks */
        report_t r = play_through("big: 10 fps frames", big, &d);
        print_report(&r);
        expect_smooth(&r, big);
    }
    {
        drive_t d = drive_default();
        d.frame_us = 100000;
        d.stall_us = 150000;
        d.cross_stall_us = 150000;
        report_t r = play_through("big: 10 fps + stall 150ms", big, &d);
        print_report(&r);
        expect_smooth(&r, big);
    }
    {
        drive_t d = drive_default();
        d.stall_us = 150000;
        d.cross_stall_us = 150000;
        report_t r = play_through("small segs: stall 150ms", small, &d);
        print_report(&r);
        expect_smooth(&r, small);
    }
    {
        cfg_t save = cfg;
        cfg.bytes_per_s = 400000;   /* slow storage: 0.4 MB/s */
        cfg.open_us = 40000;
        drive_t d = drive_default();
        d.stall_us = 150000;
        d.cross_stall_us = 150000;
        report_t r = play_through("big: slow storage + stall 150ms", big, &d);
        print_report(&r);
#if RA_SEG_PREFETCH
        g_tick_budget_us = cfg.open_us + 20000u;   /* the open itself is one call */
        expect_smooth(&r, big);
        g_tick_budget_us = TICK_BUDGET_US;
#endif
        cfg = save;
    }
    {
        /* One UI stall longer than a 320 ms block (well under the 2.88 s
         * starve limit): the voice finishes the head and moves on to the next
         * chained block while nobody looks. The engine must retire the head
         * from FIFO order alone (no desc+0x48 / duration logic): no replay,
         * no second voice, position continuous and bit-exact content. */
        drive_t d = drive_default();
        d.stall_us = 400000;
        d.stall_every_us = 2730000;
        report_t r = play_through("big: one 400ms stall per 2.7s", big, &d);
        print_report(&r);
        CHECK(r.und == 0 && r.starves == 0, "%s: underruns=%u starves=%u", r.name, r.und, r.starves);
        CHECK(r.plays == 1, "%s: data voices started=%u (a replayed head starts a second voice)",
              r.name, r.plays);
    }
}

/* Seeks while playing, across segment boundaries and into the prefetched
 * segment; each run must be bit-exact from its target with exact position. */
static void t_seek(const pkg_t *pk, const char *label)
{
    printf("[seek] playing seeks across segments (%s)\n", label);
    sim_reset();
    CHECK(ra_audio_open(pk->root, &pk->info), "open");
    int32_t seg_ms = (int32_t)((uint64_t)pk->info.frames_per_segment * pk->info.frame_samples * 1000u /
                               (uint64_t)pk->info.sample_rate);
    int32_t targets[] = {
        0, seg_ms - 700, seg_ms, seg_ms + 1, 2 * seg_ms - 300, 1234, 3 * seg_ms + 5000,
        seg_ms * 2 + 7, pk->info.duration_ms - 2500, 400, 7488,
    };
    int nt = (int)(sizeof targets / sizeof targets[0]);
    for (int i = 0; i < nt; i++) {
        if (targets[i] < 0) targets[i] = 0;
        if (targets[i] > pk->info.duration_ms - 2500) targets[i] = pk->info.duration_ms - 2500;
    }
    drive_t d = drive_default();
    d.stall_us = 150000;
    d.stall_every_us = 730000;
    run_t r;
    run_begin(&r, ms_to_frame(pk, targets[0]), 0);
    CHECK(ra_audio_start_at(targets[0]) == 1, "start");
    for (int i = 0; i < nt; i++) {
        drive_res_t res;
        memset(&res, 0, sizeof res);
        /* play long enough after the previous seek for the prefetch to land */
        drive(pk, &r, &d, i == 0 ? 3000000u : 2000000u, &res);
        size_t cmp = 0;
        size_t played = run_played(&r, NULL, 0);
        size_t bad = run_content_check(pk, &r, played, &cmp);
        ra_out_stats_t os = ostats();
        CHECK(bad == 0 && cmp > 0, "seek %d -> %d ms: mismatches=%zu compared=%zu", i, targets[i], bad, cmp);
        CHECK(res.pos_bad == 0 && res.pos_nonmono == 0, "seek %d: pos errors %u/%u", i, res.pos_bad, res.pos_nonmono);
        CHECK(os.underruns == r.und0 && g_plays - r.plays0 == 1, "seek %d: underruns=%u plays=%u", i,
              os.underruns - r.und0, g_plays - r.plays0);
        printf("  run from %7d ms: played %6zu frames, compared %6zu, bad %zu, pos_bad %u\n",
               targets[i], played, cmp, bad, res.pos_bad);
        if (i + 1 < nt) {
            run_begin(&r, ms_to_frame(pk, targets[i + 1]), 0);
            CHECK(ra_audio_seek(targets[i + 1]) == 1, "seek %d", i + 1);
            ra_audio_state_t st;
            ra_audio_get_state(&st);
            /* The cue includes its start. Landing one ms early leaves the
             * preceding sentence active and Next goes to the same cue. */
            CHECK(st.pos_ms == targets[i + 1],
                  "seek %d: pos right after seek %d", i + 1, st.pos_ms);
        }
    }
    ra_audio_perf_t p;
    ra_audio_get_perf(&p);
    printf("  sync reads=%u prefetched=%u finished=%u max sync read=%.1f ms\n", p.seg_sync_reads,
           p.seg_prefetched, p.seg_prefetch_finished, p.max_sync_read_us / 1000.0);
#if RA_SEG_PREFETCH
    CHECK(p.seg_prefetched + p.seg_prefetch_finished >= 1, "a seek into the next segment should use the prefetch");
#endif
    ra_audio_close();
}

/* S2 regression: slow storage settles the adaptive prefetch chunk at its
 * minimum (1 KB); a seek into the last second of a segment makes the crossing
 * reach a prefetch that is still READING. Finishing it must cost no more than
 * one synchronous whole-segment read (plus the tick's normal decode/refill)
 * and must not underrun. Before the fix pf_take gave up after 36 small reads,
 * discarded them and re-read the whole file (~720 ms tick, underrun). */
static void t_slow_seek_end(const pkg_t *pk)
{
#if RA_SEG_PREFETCH
    printf("[slow-seek] slow storage, seek into the last 1 s of a segment (crossing finishes a READING prefetch)\n");
    if (pk->info.segment_count < 4) { printf("  (needs >= 4 segments, skipped)\n"); return; }
    cfg_t save = cfg;
    cfg.bytes_per_s = 400000;   /* 0.4 MB/s */
    cfg.open_us = 40000;
    sim_reset();
    CHECK(ra_audio_open(pk->root, &pk->info), "slow-seek: open");
    int32_t seg_ms = (int32_t)((uint64_t)pk->info.frames_per_segment * pk->info.frame_samples * 1000u /
                               (uint64_t)pk->info.sample_rate);
    drive_t d = drive_default();
    run_t r;
    run_begin(&r, 0, 0);
    CHECK(ra_audio_start_at(0) == 1, "slow-seek: start");
    drive_res_t res;
    memset(&res, 0, sizeof res);
    drive(pk, &r, &d, 12000000u, &res);   /* segment 1 prefetch lands; chunk adapts down */
    int32_t tgt = 3 * seg_ms - 1000;      /* segment 2, 1 s before its end: the next
                                           * prefetch opens but cannot finish (1 KB chunks) */
    run_begin(&r, ms_to_frame(pk, tgt), 0);
    /* The seek's own whole read runs at normal speed (a slow read inside
     * ra_audio_seek while the old voice drains is a separate case); the
     * adapted chunk and the slow reads around the crossing stay. */
    cfg.bytes_per_s = save.bytes_per_s;
    cfg.open_us = save.open_us;
    CHECK(ra_audio_seek(tgt) == 1, "slow-seek: seek");
    cfg.bytes_per_s = 400000;
    cfg.open_us = 40000;
    ra_audio_perf_t p0;
    ra_audio_get_perf(&p0);
    memset(&res, 0, sizeof res);
    drive(pk, &r, &d, 4000000u, &res);
    ra_audio_perf_t p;
    ra_audio_get_perf(&p);
    ra_out_stats_t os = ostats();
    size_t cmp = 0, bad = run_content_check(pk, &r, 0, &cmp);
    for (int i = 0; i < nT; i++) if (!strcmp(T[i].tag, "RASEG"))
        printf("  RASEG @%.2fs kind=%u seg=%u max_call=%.1fms total=%ums\n", T[i].t_us / 1e6, T[i].v1 >> 24,
               T[i].v1 & 0xffffff, (T[i].v2 >> 16) / 10.0, T[i].v2 & 0xffff);
    printf("  seek to %d ms: max tick %.1f ms, one sync read %.1f ms, finished=%u sync=%u und=%u starves=%u bad=%zu\n",
           tgt, res.max_tick_us / 1000.0, p.max_sync_read_us / 1000.0,
           p.seg_prefetch_finished - p0.seg_prefetch_finished, p.seg_sync_reads - p0.seg_sync_reads,
           os.underruns - r.und0, os.starves - r.starve0, bad);
    CHECK(p.seg_prefetch_finished > p0.seg_prefetch_finished, "slow-seek: crossing must reach a READING prefetch");
    CHECK(p.seg_sync_reads == p0.seg_sync_reads, "slow-seek: no synchronous re-read after the crossing (%u)",
          p.seg_sync_reads - p0.seg_sync_reads);
    CHECK(res.max_tick_us <= p.max_sync_read_us + TICK_BUDGET_US,
          "slow-seek: max tick %u us > one sync read %u us + normal tick %u us",
          res.max_tick_us, p.max_sync_read_us, TICK_BUDGET_US);
    CHECK(os.underruns == r.und0 && os.starves == r.starve0 && g_plays - r.plays0 == 1,
          "slow-seek: underruns=%u starves=%u plays=%u", os.underruns - r.und0, os.starves - r.starve0,
          g_plays - r.plays0);
    CHECK(bad == 0 && cmp > 0, "slow-seek: content mismatches=%zu compared=%zu", bad, cmp);
    CHECK(res.pos_bad == 0 && res.pos_nonmono == 0, "slow-seek: pos errors %u/%u", res.pos_bad, res.pos_nonmono);
    ra_audio_close();
    cfg = save;
#else
    (void)pk;
#endif
}

/* Pause mid-prefetch, held seek into another segment, resume (quiet handoff);
 * then pause/resume in place. Resumed runs must be bit-exact. */
static void t_pause_resume(const pkg_t *pk)
{
    printf("[pause/resume] held seek across segments + quiet-loop handoff\n");
    sim_reset();
    CHECK(ra_audio_open(pk->root, &pk->info), "open");
    drive_t d = drive_default();
    d.stall_us = 150000;
    d.stall_every_us = 910000;
    run_t r;
    run_begin(&r, 0, 0);
    ra_audio_start_at(0);
    drive_res_t res;
    memset(&res, 0, sizeof res);
    drive(pk, &r, &d, 500000u, &res);   /* prefetch of segment 1 still in progress */
    CHECK(ra_audio_pause() == 1, "pause");
    ra_audio_state_t st;
    ra_audio_get_state(&st);
    int32_t held = st.pos_ms;
    sim_advance(2000000);
    for (int i = 0; i < 30; i++) { ra_audio_tick(); sim_advance(33333); }
    ra_audio_get_state(&st);
    CHECK(st.paused && st.pos_ms == held, "paused pos frozen %d vs %d", st.pos_ms, held);

    int32_t seg_ms = (int32_t)((uint64_t)pk->info.frames_per_segment * pk->info.frame_samples * 1000u /
                               (uint64_t)pk->info.sample_rate);
    int32_t tgt = seg_ms * 2 + 1500;
    CHECK(ra_audio_seek(tgt) == 1, "held seek");
    ra_audio_get_state(&st);
    CHECK(st.paused && st.pos_ms == tgt, "held seek pos %d", st.pos_ms);

    run_begin(&r, ms_to_frame(pk, tgt), 1);
    CHECK(ra_audio_start_at(tgt) == 1, "resume");
    CHECK(ostats().queued == 2 && !ra_out_confirmed_lead(),
          "two speech blocks must be staged behind silence, not yet counted as sounding");
    memset(&res, 0, sizeof res);
    drive(pk, &r, &d, 4000000u, &res);
    size_t cmp = 0, bad = run_content_check(pk, &r, 0, &cmp);
    CHECK(bad == 0 && cmp > 50000, "resumed run mismatches=%zu compared=%zu", bad, cmp);
    CHECK(res.pos_bad == 0, "resumed pos errors %u", res.pos_bad);
    ra_out_stats_t resumed = ostats();
    CHECK(resumed.links > 0 && !resumed.unknown_links, "after held seek: %u/%u unconfirmed links",
          resumed.unknown_links, resumed.links);
    CHECK(trace_count("RAPAIR", -1) == 1, "report the prepared pair separately");
    int read_count = 0;
    for (int i = 0; i < nT; ++i) {
        if (T[i].t_us < r.start_us || strcmp(T[i].tag, "RAREAD")) continue;
        ++read_count;
        CHECK(T[i].v1 >= 320000u, "after held seek: read at %u us confirmed lead", T[i].v1);
    }
    CHECK(read_count > 0, "after held seek: next segment was not prefetched");
    printf("  resume at %d ms via quiet handoff: compared %zu, bad %zu, pos_bad %u\n", tgt, cmp, bad, res.pos_bad);

    /* pause + resume in place */
    uint64_t pause_frame = r.target + run_played(&r, NULL, 0);
    ra_audio_pause();
    ra_audio_get_state(&st);
    held = st.pos_ms;
    for (int i = 0; i < 20; i++) { ra_audio_tick(); sim_advance(33333); }
    CHECK(held == (int32_t)(pause_frame * 1000u / pk->info.sample_rate),
          "pause disagrees with simulated consumer");
    run_begin(&r, pause_frame, 1);
    ra_audio_start_at(held);
    memset(&res, 0, sizeof res);
    drive(pk, &r, &d, 3000000u, &res);
    bad = run_content_check(pk, &r, 0, &cmp);
    CHECK(bad == 0 && cmp > 40000, "in-place resume mismatches=%zu compared=%zu", bad, cmp);
    CHECK(res.pos_bad == 0, "in-place resume pos errors %u", res.pos_bad);
    ra_out_stats_t os = ostats();
    CHECK(os.underruns == r.und0, "pause/resume underruns %u", os.underruns - r.und0);
    CHECK(os.links > 0 && !os.unknown_links, "in place: %u/%u unconfirmed links",
          os.unknown_links, os.links);
    printf("  resume in place at %d ms: compared %zu, bad %zu\n", held, cmp, bad);
    ra_audio_close();
}

/* The host runs all outstanding voices. A paused or replaced voice can
 * continue reading its descriptor even after another voice has started. */
static void t_old_voice(const pkg_t *pk)
{
    for (int action = 0; action < 4; ++action) {
        sim_reset();
        CHECK(ra_audio_open(pk->root, &pk->info) && ra_audio_start_at(4200), "old voice start");
        sim_advance(25000);
        ra_audio_tick();
        voice_t *old = &V[0];
        size_t before = old->rec_n;
        CHECK(old->live && before > 0 && old->frames > old->pos + 4096, "old speech head");
        int16_t original[2 * 7056];
        memcpy(original, old->pcm, sizeof original);
        if (action == 0) CHECK(ra_audio_pause(), "old voice pause");
        if (action == 1) ra_audio_stop();
        if (action == 2) CHECK(ra_audio_seek(5300), "old voice seek");
        if (action == 3) {
            cfg.stale_desc = 1;
            CHECK(ra_audio_pause(), "pause with untrusted voice");
            cfg.stale_desc = 0;
        }
        size_t after = old->rec_n;
        size_t safe = after + (action == 3 ? 200 : 12) * cfg.out_rate / 1000;
        CHECK(safe <= old->frames && !memcmp(original, old->pcm, 2 * safe * sizeof *original),
              "action %d modified consumed PCM or the guard", action);
        if (action != 3) {
            int mismatch = 0;
            size_t fade = 8 * cfg.out_rate / 1000;
            for (size_t k = safe; k < old->frames; ++k) {
                int gain = k < safe + fade ? 4096 - (int)((k - safe) * 4096 / fade) : 0;
                for (int j = 0; j < 2; ++j)
                    mismatch += old->pcm[2*k+j] != ((original[2*k+j] * gain) >> 12);
            }
            CHECK(!mismatch, "action %d fade or silence mismatches: %d", action, mismatch);
        }
        sim_advance(350000);
        size_t last = 0;
        for (size_t k = after; k < old->rec_n; ++k)
            if (old->rec[k] != 0) last = k - after + 1;
        printf("  old voice action %d: last nonzero at frame %zu after return\n", action, last);
        CHECK(!old->live && old->rec_n >= after + 1024, "old voice drained independently");
        if (action != 3)
            CHECK(last <= cfg.out_rate / 40, "old voice %d still audible after 25 ms: %zu frames",
                  action, last);
        ra_audio_close();
    }
}

static const int16_t *speed_src;
static size_t speed_left;

static unsigned read_reference(int16_t *dst, unsigned n)
{
    if (n > speed_left) n = (unsigned)speed_left;
    memcpy(dst, speed_src, n * sizeof *dst);
    speed_src += n;
    speed_left -= n;
    return n;
}

/* Compare the actual voice across MP3 segment joins to one continuous
 * decode transformed with unrelated 137-sample pulls. */
static void check_speed_pcm(const pkg_t *pk, const run_t *r)
{
    size_t n = run_played(r, NULL, 0), bad = 0;
    int16_t *recording = malloc((n + 1) * sizeof *recording);
    run_played(r, recording, n);
    ra_tempo_t t = {0};
    speed_src = pk->ref + r->target;
    speed_left = pk->ref_n - r->target;
    for (size_t i = 0; i < n; ) {
        int16_t ref[137];
        unsigned count = ra_tempo_pull(&t, r->percent, ref, 137, read_reference);
        if (!count) { bad += n - i; break; }
        for (unsigned j = 0; j < count && i < n; ++j, ++i)
            if (i >= 1764 && recording[i] != ref[j]) ++bad;
    }
    free(recording);
    CHECK(n > 1764 && !bad, "speed %u: bad %zu of %zu frames", r->percent, bad, n);
}

/* Drive the real worker delay AFTER charging the decode/read cost. A
 * periodic scheduler stall sweeps the mixer block and prefetch phases. */
static void t_cadence(const pkg_t *pk)
{
    for (unsigned speed = 50; speed <= 200; speed *= 2) {
        sim_reset();
        CHECK(ra_audio_refill_delay_us() == 50000, "idle worker");
        CHECK(ra_audio_open(pk->root, &pk->info) && ra_audio_set_speed(speed),
              "cadence open %u", speed);
        run_t r;
        run_begin(&r, 0, 0);
        r.percent = speed;
        CHECK(ra_audio_start_at(0) && ra_audio_refill_delay_us() == 20000,
              "startup needs a fast tick");
        uint64_t next_stall = g_now_us + 1730000;
        uint64_t until = g_now_us + (uint64_t)pk->info.duration_ms * 3000;
        unsigned slow = 0, fast = 0, invalid = 0, stalls = 0;
        ra_audio_state_t a = {0};
        while (g_now_us < until) {
            ra_audio_tick();
            ra_audio_get_state(&a);
            if (!a.playing) break;
            uint32_t delay = ra_audio_refill_delay_us();
            if (delay == 20000) {
                fast++;
            } else {
                slow++;
                if (delay != 45000 || ra_out_confirmed_lead() < 14112) invalid++;
                cfg.stale_desc = 1;
                if (ra_audio_refill_delay_us() != 20000) invalid++;
                cfg.stale_desc = 0;
            }
            sim_advance(delay);
            if (g_now_us >= next_stall) {
                sim_advance(227000);
                next_stall += 1730000;
                stalls++;
            }
        }
        ra_audio_perf_t p;
        ra_audio_get_perf(&p);
        CHECK(fast && ((slow > 0) == (speed <= 100)) && stalls && !invalid,
              "delay counts %u/%u/%u", fast, slow, invalid);
        CHECK(a.ended && ra_audio_refill_delay_us() == 50000 &&
              run_played(&r, NULL, 0) == (pk->total_pcm * 100 + speed - 1) / speed,
              "cadence %u%% ended early", speed);
        CHECK(g_plays == 1 && p.underruns == r.und0 && p.starves == r.starve0 &&
              p.seg_sync_reads == 1, "cadence %u%%: plays=%u sync=%u", speed, g_plays, p.seg_sync_reads);
        check_speed_pcm(pk, &r);
        printf("[cadence] %u%%: fast %u slow %u stalls %u min lead %u ms\n",
               speed, fast, slow, stalls, p.min_lead_ms);
        ra_audio_close();
    }
}

static void t_speed(const pkg_t *pk)
{
    printf("[speed] speech at half and double rate, transitions behind queued audio\n");
    for (unsigned percent = 50; percent <= 200; percent *= 4) {
        sim_reset();
        CHECK(!ra_audio_set_speed(percent), "reject closed player");
        CHECK(ra_audio_open(pk->root, &pk->info), "speed open");
        CHECK(ra_audio_set_speed(percent) && ra_audio_set_speed(percent), "set speed");
        CHECK(!ra_audio_set_speed(0) && !ra_audio_set_speed(150), "reject unsupported rates");
        run_t r;
        run_begin(&r, 0, 0);
        r.percent = percent;
        CHECK(ra_audio_start_at(0), "speed start");
        if (percent == 200) {
            ra_out_stats_t primed = ostats();
            CHECK(primed.queued == 2 && primed.links == 1 && !primed.unknown_links,
                  "cold double speed: %u queued, %u/%u unconfirmed",
                  primed.queued, primed.unknown_links, primed.links);
            /* The first real draw can delay the worker past the 320 ms
             * boundary. The mixer must already have its successor. */
            sim_advance(340000u);
            CHECK(g_plays == 1 && ra_out_confirmed_lead() > 0,
                  "cold double speed ran out during first draw");
        }
        drive_t d = drive_default();
        d.stall_us = 150000;
        drive_res_t res = {0};
        drive(pk, &r, &d, (uint64_t)pk->info.duration_ms * 3000, &res);
        ra_audio_state_t st;
        ra_audio_get_state(&st);
        size_t n = run_played(&r, NULL, 0);
        CHECK(st.ended && st.pos_ms == pk->info.duration_ms && st.speed_pct == percent,
              "speed %u: end at %d", percent, st.pos_ms);
        CHECK(n == (pk->total_pcm * 100 + percent - 1) / percent, "speed %u: %zu frames", percent, n);
        CHECK(!res.pos_bad && !res.pos_nonmono, "speed %u: position %u/%u", percent,
              res.pos_bad, res.pos_nonmono);
        CHECK(g_plays == 1 && ostats().underruns == r.und0 && ostats().starves == r.starve0,
              "speed %u: plays=%u underruns=%u", percent, g_plays, ostats().underruns - r.und0);
        check_speed_pcm(pk, &r);
        printf("  %u%% at %d segments: %zu frames, %u polls, %u stalls simulated, tick <= %u us\n",
               percent, pk->info.segment_count, n, res.polls, res.stalls, res.max_tick_us);
        ra_audio_close();
    }
    sim_reset();
    CHECK(ra_audio_open(pk->root, &pk->info), "speed changes open");
    run_t r;
    run_begin(&r, 0, 0);
    CHECK(ra_audio_start_at(0), "speed changes start");
    int32_t last = 0;
    unsigned errors = 0, observed = 0;
    for (unsigned i = 0; i < 750; ++i) {
        static const unsigned rates[] = {200, 50, 100};
        ra_audio_tick();
        if (i % 3 == 0) {
            if (!ra_audio_set_speed(50) || !ra_audio_set_speed(rates[(i/3) % 3])) ++errors;
        }
        ra_audio_state_t st;
        ra_audio_get_state(&st);
        if (st.pos_ms < last || st.pos_ms - last > 170 || !st.playing) ++errors;
        observed |= st.speed_pct == 50 ? 1 : st.speed_pct == 100 ? 2 : st.speed_pct == 200 ? 4 : 0;
        last = st.pos_ms;
        sim_advance(20000);
    }
    CHECK(!errors && observed == 7 && g_plays == 1 && ostats().underruns == r.und0,
          "rapid changes: errors=%u speeds=%u voices=%u", errors, observed, g_plays);
    CHECK(ra_audio_pause() && ra_audio_set_speed(200), "change while held");
    ra_audio_state_t st;
    ra_audio_get_state(&st);
    sim_advance(1300000);
    ra_audio_state_t held;
    ra_audio_get_state(&held);
    CHECK(held.paused && held.pos_ms == st.pos_ms && held.speed_pct == 200, "pause must freeze");
    CHECK(ra_audio_seek(32481), "held seek");
    run_begin(&r, ms_to_frame(pk, 32481), 1);
    r.percent = 200;
    CHECK(ra_audio_start_at(32481), "resume at double speed");
    drive_t d = drive_default();
    drive_res_t res = {0};
    drive(pk, &r, &d, 4500000u, &res);
    CHECK(!res.pos_bad && !res.pos_nonmono, "resumed double-speed position");
    check_speed_pcm(pk, &r);
    ra_audio_close();

    /* The voice's counter can still name an old descriptor immediately
     * after play. Keep the finished successor for the first fresh tick. */
    sim_reset();
    CHECK(ra_audio_open(pk->root, &pk->info) && ra_audio_set_speed(200), "stale startup open");
    run_begin(&r, 0, 0);
    r.percent = 200;
    cfg.stale_desc = 1;
    CHECK(ra_audio_start_at(0), "stale startup play");
    CHECK(ostats().queued == 1 && !ostats().links, "linked without startup confirmation");
    cfg.stale_desc = 0;
    ra_audio_tick();
    CHECK(ostats().queued == 2 && ostats().links == 1 && !ostats().unknown_links,
          "first fresh tick did not link the prepared successor");
    memset(&res, 0, sizeof res);
    drive(pk, &r, &d, 2100000u, &res);
    CHECK(!res.pos_bad && !res.pos_nonmono && g_plays == 1, "stale startup recovery");
    check_speed_pcm(pk, &r);
    ra_audio_close();

    /* End in the extra slice prepared before first play. Exercise an
     * incomplete final block and an odd number of remaining samples. */
    sim_reset();
    int32_t tail = pk->info.duration_ms - 787;
    while (!(ms_to_frame(pk, tail) & 1u)) ++tail;
    CHECK(ra_audio_open(pk->root, &pk->info) && ra_audio_set_speed(200), "speed tail open");
    run_begin(&r, ms_to_frame(pk, tail), 0);
    r.percent = 200;
    CHECK(ra_audio_start_at(tail), "speed tail start");
    memset(&res, 0, sizeof res);
    drive(pk, &r, &d, 1800000u, &res);
    ra_audio_get_state(&st);
    CHECK(st.ended && st.pos_ms == pk->info.duration_ms && g_plays == 1 &&
          run_played(&r, NULL, 0) == (pk->total_pcm - r.target + 1) / 2,
          "double speed final block at %d", st.pos_ms);
    check_speed_pcm(pk, &r);
    ra_audio_close();
}

/* Distinguish RetailOS EOF on a chunk boundary from a real reader failure.
 * Failed prefetch must still fall back to a whole-segment read. */
static void t_fallback(const pkg_t *pk)
{
#if RA_SEG_PREFETCH
    printf("[fallback] prefetch reader failures fall back to whole-segment reads\n");
    cfg_t save = cfg;
    drive_t d = drive_default();
    cfg.fobj_eof = 5;
    report_t r = play_through("exact chunk EOF", pk, &d);
    print_report(&r);
    CHECK(!r.pf_fail && r.sync_reads == 1 && r.prefetched == (uint32_t)pk->info.segment_count - 1,
          "EOF lost prefetch: failed=%u sync=%u prefetched=%u", r.pf_fail, r.sync_reads, r.prefetched);
    cfg.fobj_eof = 2;
    r = play_through("non-EOF read error", pk, &d);
    CHECK(r.pf_fail >= 1 && !r.prefetched, "other errors must fail prefetch");
    cfg = save;
    cfg.fobj_truncate = 1;
    r = play_through("premature EOF", pk, &d);
    CHECK(r.pf_fail >= 1 && !r.prefetched, "early EOF must fail validation");
    cfg = save;
    cfg.fobj_fail = 1;
    r = play_through("reader open fails", pk, &d);
    print_report(&r);
    CHECK(r.pf_fail >= 1 && r.sync_reads >= 2, "open-fail: fail=%u sync=%u", r.pf_fail, r.sync_reads);
    CHECK(r.und == 0, "open-fail underruns=%u", r.und);
    CHECK(trace_count("RASEG", 4) >= 1, "RASEG kind 4 traced");
    cfg = save;
    cfg.fobj_rewind = 1;
    r = play_through("reader not sequential", pk, &d);
    print_report(&r);
    CHECK(r.pf_fail >= 1 && r.prefetched == 0, "rewind: validation must reject (fail=%u pf=%u)", r.pf_fail, r.prefetched);
    cfg = save;
    cfg.heap_largest = 700u * 1024u;   /* segment buffer + PCM blocks fit, the 2nd buffer does not */
    r = play_through("heap too small for prefetch", pk, &d);
    print_report(&r);
    CHECK(trace_count("RASEG", 5) == 1 && r.sync_reads == (uint32_t)pk->info.segment_count,
          "small heap: RASEG kind 5 once and sync reads (%u)", r.sync_reads);
    cfg = save;
#else
    (void)pk;
#endif
}

/* Trace markers: RAPERF cadence, RASEG per crossing, RAUND on a forced
 * underrun and a starve. */
static void t_traces(const pkg_t *pk)
{
    printf("[traces] RAPERF / RASEG / RAUND\n");
    drive_t d = drive_default();
    report_t r = play_through("traces: clean run", pk, &d);
    print_report(&r);
    int perf = trace_count("RAPERF", -1);
    int dur_s = pk->info.duration_ms / 1000;
    CHECK(perf >= dur_s / 5 - 1 && perf <= dur_s / 5 + 1, "RAPERF count %d for %d s", perf, dur_s);
    CHECK(trace_count("RAUND", -1) == 0, "no RAUND on a clean run");
#if RA_SEG_PREFETCH
    CHECK(trace_count("RASEG", 2) == pk->info.segment_count - 1, "RASEG kind 2 per crossing: %d",
          trace_count("RASEG", 2));
    CHECK(trace_count("RASEG", 0) == 0 && trace_count("RASEG", 3) == 0, "no sync/finish RASEG on clean run");
#endif
    int shown = 0;
    for (int i = 0; i < nT && shown < 2; i++) {
        if (!strcmp(T[i].tag, "RAPERF")) {
            printf("  RAPERF @%6.1fs max_loop=%ums avg=%ums max_tick=%.1fms min_lead=%ums\n",
                   T[i].t_us / 1e6, T[i].v1 >> 16, T[i].v1 & 0xffff, (T[i].v2 >> 16) / 10.0, T[i].v2 & 0xffff);
            shown++;
        }
        if (!strcmp(T[i].tag, "RASEG") && shown < 2) {
            printf("  RASEG  @%6.1fs kind=%u seg=%u max_call=%.1fms total=%ums\n", T[i].t_us / 1e6,
                   T[i].v1 >> 24, T[i].v1 & 0xffffff, (T[i].v2 >> 16) / 10.0, T[i].v2 & 0xffff);
        }
    }

    /* forced underrun: one 1200 ms stall */
    sim_reset();
    ra_audio_open(pk->root, &pk->info);
    run_t run;
    run_begin(&run, 0, 0);
    ra_audio_start_at(0);
    drive_res_t res;
    memset(&res, 0, sizeof res);
    drive(pk, &run, &d, 5000000u, &res);
    sim_advance(1200000);
    memset(&res, 0, sizeof res);
    drive(pk, &run, &d, 5000000u, &res);
    ra_out_stats_t os = ostats();
    CHECK(os.underruns > run.und0, "1200 ms stall must register an underrun");
    CHECK(trace_count("RAUND", -1) >= 1, "RAUND traced");
    size_t cmp = 0, bad = run_content_check(pk, &run, 0, &cmp);
    CHECK(bad == 0, "content after an underrun stays in order (no replayed block): bad=%zu", bad);
    CHECK(res.pos_bad == 0, "position after underrun exact: %u", res.pos_bad);
    printf("  forced 1200 ms stall: underruns=%u RAUND=%d content bad=%zu pos_bad=%u\n",
           os.underruns - run.und0, trace_count("RAUND", -1), bad, res.pos_bad);

    /* gap where the OS audio task is also stopped (app in background): the
     * queued blocks are still held after 3.5 s -> starve recovery */
    g_mix_frozen = 1;
    sim_advance(3500000);
    g_mix_frozen = 0;
    memset(&res, 0, sizeof res);
    drive_t d2 = d;
    d2.check_pos = 0;
    drive(pk, &run, &d2, 6000000u, &res);
    os = ostats();
    ra_audio_state_t st;
    ra_audio_get_state(&st);
    CHECK(os.starves > run.starve0, "3500 ms frozen gap must starve");
    CHECK(st.playing || st.ended, "still playing after starve recovery");
    int und_v = 0;
    for (int i = 0; i < nT; i++) if (!strcmp(T[i].tag, "RAUND") && (T[i].v2 >> 16)) und_v = 1;
    CHECK(und_v, "RAUND carries the starve count");
    printf("  3500 ms gap: starves=%u playing=%d pos=%d\n", os.starves - run.starve0, st.playing, st.pos_ms);
    ra_audio_close();
}

/* Keep a partially played head while both mixer and pump are suspended.
 * A held voice must continue uninterrupted. An untrusted head needs a
 * clean decoder restart from the last sample the mixer confirmed. */
static void t_frozen_recovery(const pkg_t *pk, int stale)
{
    static const unsigned rates[] = { 100, 50, 200, 100 };
    for (unsigned k = 0; k < sizeof rates / sizeof *rates; ++k) {
        sim_reset();
        unsigned rate = rates[k];
        int32_t ms = k == 3 ? pk->info.duration_ms - 450 : 4200;
        CHECK(ra_audio_open(pk->root, &pk->info) && ra_audio_set_speed(rate), "frozen open");
        run_t r;
        run_begin(&r, ms_to_frame(pk, ms), 0);
        r.percent = rate;
        CHECK(ra_audio_start_at(ms), "frozen start");
        sim_advance(41000);
        /* Force a single slice to expose any unpublished partial buffer. */
        cfg_t save = cfg;
        cfg.dec_full_us = 4500;
        ra_audio_tick();
        cfg = save;
        ra_out_pos_t p;
        ra_out_get_pos(&p);
        CHECK(p.hw_pos_valid && !p.completed_frames && p.in_block_frames,
              "need a partially consumed first voice");
        ra_audio_perf_t perf;
        ra_audio_get_perf(&perf);
        CHECK(!trace_count("RAUND", -1) && perf.starve_base == r.starve0 &&
              perf.underrun_base == r.und0, "new open inherited an earlier gap");
        CHECK(k != 3 || ostats().source_done, "tail must have fully decoded before stall");
        uint64_t expected = ms_to_frame(pk, ms) + p.in_block_frames * rate / 100;
        if (stale) {
            run_begin(&r, expected, 0);
            r.percent = rate;
            cfg.stale_desc = 1;
        }
        g_mix_frozen = 1;
        sim_advance(3500000);
        ra_audio_tick();
        g_mix_frozen = 0;
        cfg.stale_desc = 0;
        ra_audio_state_t st;
        ra_audio_get_state(&st);
        CHECK(st.playing && st.pos_ms == (int32_t)(expected * 1000 / cfg.out_rate),
              "%u%% recovery at %d ms, expected %llu", rate, st.pos_ms,
              (unsigned long long)(expected * 1000 / cfg.out_rate));
        drive_t d = drive_default();
        drive_res_t res = {0};
        drive(pk, &r, &d, 1800000, &res);
        CHECK(!res.pos_bad && !res.pos_nonmono, "recovery position error at %u%%", rate);
        CHECK(ostats().starves == r.starve0 + 1 && g_plays == r.plays0 + 1,
              "expected one starvation with %s voice", stale ? "replacement" : "original");
        int reports = 0;
        for (int i = 0; i < nT; ++i)
            if (!strcmp(T[i].tag, "RAUND") && (T[i].v2 >> 16) == r.starve0 + 1) ++reports;
        CHECK(reports == 1 && trace_count("RAUND", -1) == 1,
              "recovery must report exactly the new long gap");
        CHECK(k != 3 || (res.ended && run_played(&r, NULL, 0) == pk->total_pcm - r.target),
              "lost final block after freeze");
        if (stale) {
            size_t leaked = 0;
            for (size_t j = p.in_block_frames + cfg.out_rate / 40; j < V[0].rec_n; ++j)
                leaked += V[0].rec[j] != 0;
            CHECK(!leaked, "superseded voice emitted %zu extra nonzero frames", leaked);
        }
        check_speed_pcm(pk, &r);
        ra_audio_close();
    }
}

/* Informational: stalls longer than the assertion range. */
static void t_stall_table(const pkg_t *pk)
{
    printf("[info] longer stalls (not asserted; queue lead is 640..960 ms)\n");
    uint32_t stalls[] = {300000, 450000, 600000};
    static char names[3][48];
    for (int i = 0; i < 3; i++) {
        snprintf(names[i], sizeof names[i], "big: stall %ums (info)", stalls[i] / 1000);
        drive_t d = drive_default();
        d.stall_us = stalls[i];
        d.cross_stall_us = stalls[i];
        int fail0 = g_fail, chk0 = g_checks;
        g_info_only = 1;
        report_t r = play_through(names[i], pk, &d);
        g_info_only = 0;
        g_fail = fail0;   /* informational only */
        g_checks = chk0;
        print_report(&r);
    }
}

int main(int argc, char **argv)
{
    const char *big_root = argc > 1 ? argv[1] : "build/pkg_big";
    const char *small_root = argc > 2 ? argv[2] : "build/pkg_small";
    cfg_default();
    static pkg_t big, small;
    if (!pkg_load(&big, big_root) || !pkg_load(&small, small_root)) return 2;
    printf("ra_audio host test (%s prefetch): big %d segs x %d frames (%d ms), small %d segs x %d frames\n",
           RA_SEG_PREFETCH ? "WITH" : "WITHOUT", big.info.segment_count, big.info.frames_per_segment,
           big.info.duration_ms, small.info.segment_count, small.info.frames_per_segment);
    printf("model: 30 fps frames, decode %u us/frame, open %u us, %u B/s, call %u us\n",
           cfg.dec_full_us, cfg.open_us, cfg.bytes_per_s, cfg.call_us);

    const char *only = argc > 3 ? argv[3] : NULL;
#define WANT(n) (!only || !strcmp(only, n))
    if (WANT("play")) t_play_through(&big, &small);
    if (!RA_SEG_PREFETCH) {
        printf("\n(report-only build: old whole-segment read path; %d checks, %d failed - not gating)\n",
               g_checks, g_fail);
        return 0;
    }
    if (WANT("seek")) { t_seek(&big, "big"); t_seek(&small, "small"); t_slow_seek_end(&big); }
    if (WANT("pause")) { t_pause_resume(&big); t_old_voice(&big); }
    if (WANT("speed")) { t_speed(&big); t_speed(&small); }
    if (WANT("cadence")) t_cadence(&big);
    if (WANT("fallback")) t_fallback(&big);
    if (WANT("traces")) t_traces(&big);
    if (WANT("freeze")) { t_frozen_recovery(&big, 0); t_frozen_recovery(&big, 1); }
    if (WANT("info")) t_stall_table(&big);
    /* Descriptor reuse: one ctor per slot lifetime, dtor only once drained. */
    printf("SFX descriptors: %d ctor, %d dtor, %u data voices started\n", g_sfx_ctors, g_sfx_dtors, g_plays);
    CHECK(g_sfx_ctors - g_sfx_dtors <= 4, "descriptor helpers leaked: %d ctor vs %d dtor", g_sfx_ctors, g_sfx_dtors);
    printf("\n%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
