/* ra_shot (docs/device-debugging.md) on a direct XRGB8888 surface, like the
 * device's: the Settings Diagnostics row arms it, the copy is the exact
 * frame, writes wait for audio lead and never run under a transition, the
 * heap picks XRGB8888 or RGB565 or refuses, the pill never reaches a file,
 * bursts stop at 40 or at their time, and the two hidden gestures fire.
 * Usage: test-shots DIR (the shots are left there for tools/ipod_shots.py). */
#include "ra_shot.h"
#include "ra_setpanel.h"
#include "ra_present.h"
#include "ra_theme.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum { W = 240, H = 432 };
static uint32_t fb[W * H];
static uint32_t ref[W * H];
static char dir[512];
static int32_t lead = -1;
static int busy, rotation;
static uint32_t clock_ms = 1000, largest = 2u << 20, live_bytes, allocs;
static FILE *out;
static int changed_by_flush = 1;
static int diag_last;

static void *allocate(uint32_t n) { allocs++; live_bytes += n; return malloc(n); }
static void release(void *p) { assert(allocs); allocs--; live_bytes = 0; free(p); }
static uint32_t heap_largest(void) { return largest; }
static int32_t lead_ms(void) { return lead; }
static int is_busy(void) { return busy; }
static uint32_t now_ms(void) { return clock_ms; }
static uint32_t us_ticks;
static uint32_t now_us(void) { return clock_ms * 1000u + (us_ticks += 750u); }   /* each read: 0.75 ms later */
static const uint32_t *panel(int *w, int *h, int *rot) { *w = W; *h = H; *rot = rotation; return fb; }
static int fopen_(const char *p) { assert(!out); out = fopen(p, "wb"); return out != NULL; }
static int fwrite_(const void *d, uint32_t n) { return out && fwrite(d, 1, n, out) == n; }
static int fclose_(void) { int ok = out && fclose(out) == 0; out = NULL; return ok; }
static int save(const char *p, const void *d, uint32_t n)
{
    FILE *f = fopen(p, "wb");
    if(!f) return 0;
    int ok = fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}
static void mkdir_(const char *p) { mkdir(p, 0755); }
static int last_index(const char *d)
{
    DIR *dd = opendir(d);
    int best = -1;
    struct dirent *e;
    while(dd && (e = readdir(dd))) {
        int v;
        char ext[8];
        if(strlen(e->d_name) == 8 && sscanf(e->d_name, "%4d.%3s", &v, ext) == 2 && v > best) best = v;
    }
    if(dd) closedir(dd);
    return best;
}
static int describe(char *o, int cap) { return snprintf(o, (size_t)cap, "screen=settings\nstate=playing\ntheme=light\naccent=blue\n"); }
static int trace_tail(char *o, int cap, int lines)
{
    int n = 0;
    for(int i = 0; i < lines && n < cap - 40; i++) n += snprintf(o + n, (size_t)(cap - n), "%d RATICK   %08x %08x\n", i, i, i * 2);
    return n;
}
static void trace(const char *tag, uint32_t a, uint32_t b) { printf("[trace] %-8s 0x%08x 0x%08x\n", tag, (unsigned)a, (unsigned)b); }
static void diag(int action) { diag_last = action; }

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *data)
{
    (void)area;
    assert(data == (uint8_t *)fb);
    if(changed_by_flush) ra_shot_changed();
    lv_display_flush_ready(disp);
}

static void frame(lv_display_t *disp, uint32_t ms)
{
    clock_ms += ms;
    us_ticks = 0;
    lv_tick_inc(ms);
    lv_timer_handler();
    lv_refr_now(disp);
    ra_shot_after_frame();
}

static long file_size(const char *p)
{
    struct stat s;
    return stat(p, &s) == 0 ? (long)s.st_size : -1;
}

static void path_of(char *p, size_t cap, int i, const char *ext) { snprintf(p, cap, "%s/%04d%s", dir, i, ext); }

static uint8_t *slurp(const char *p, long *n)
{
    FILE *f = fopen(p, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)*n + 1);
    assert(fread(b, 1, (size_t)*n, f) == (size_t)*n);
    b[*n] = 0;
    fclose(f);
    return b;
}

/* Runs frames until the shot count reaches want; returns frames used. */
static int until_shots(lv_display_t *disp, uint32_t want, int max)
{
    ra_shot_stats_t s;
    for(int i = 0; i < max; i++) {
        ra_shot_stats(&s);
        if(s.shots >= want) return i;
        frame(disp, 33);
    }
    ra_shot_stats(&s);
    assert(s.shots >= want);
    return max;
}

static void write_ppm(const char *p, const uint32_t *px)
{
    FILE *f = fopen(p, "wb");
    assert(f);
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for(int i = 0; i < W * H; i++) {
        uint8_t c[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    snprintf(dir, sizeof dir, "%s", argc > 1 ? argv[1] : "build/sandbox/shots");
    mkdir(dir, 0755);
    {   /* a fresh folder: old shots would move the numbering */
        DIR *dd = opendir(dir);
        struct dirent *e;
        char p[1024];
        while(dd && (e = readdir(dd))) if(e->d_name[0] != '.') { snprintf(p, sizeof p, "%s/%s", dir, e->d_name); remove(p); }
        if(dd) closedir(dd);
    }
    lv_init();
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(disp, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush);
    ra_theme_set(RA_THEME_LIGHT);

    ra_shot_env_t env = { .alloc = allocate, .free = release, .heap_largest = heap_largest, .lead_ms = lead_ms,
                          .busy = is_busy, .now_ms = now_ms, .now_us = now_us, .panel = panel, .open = fopen_, .write = fwrite_,
                          .close = fclose_, .save = save, .mkdir = mkdir_, .last_index = last_index,
                          .describe = describe, .trace_tail = trace_tail, .trace = trace, .dir = dir,
                          .app_sha = "test123" };
    ra_shot_init(&env);

    /* The Settings panel, scrolled to its Diagnostics row. */
    ra_setpanel_cbs_t cbs = { 0 };
    ra_setpanel_t *sp = ra_setpanel_create(lv_screen_active(), &cbs);
    assert(sp);
    ra_setpanel_show(sp, 1);
    ra_setpanel_scroll_to(sp, ra_setpanel_scroll_max(sp));
    lv_refr_now(disp);
    lv_obj_t *d0 = ra_setpanel_diag(sp, 0), *d1 = ra_setpanel_diag(sp, 1);
    assert(d0 && d1 && ra_setpanel_diag(sp, 2) == NULL);
    lv_area_t a;
    lv_obj_get_coords(d0, &a);
    assert(a.y1 >= 44 && a.y2 < H);            /* on screen at the bottom of the rows */
    ra_setpanel_set_diag(diag);
    lv_obj_send_event(d0, LV_EVENT_CLICKED, NULL);
    assert(diag_last == RA_SETPANEL_DIAG_SHOT);
    lv_obj_send_event(d1, LV_EVENT_CLICKED, NULL);
    assert(diag_last == RA_SETPANEL_DIAG_BURST);
    ra_setpanel_set_diag(NULL);
    lv_refr_now(disp);

    /* 1. "After 3 s": nothing for 3 s, then the frame. A low lead holds the
     * copy; a transition holds a single copy and every write. */
    ra_shot_request(3000);
    for(int i = 0; i < 80; i++) frame(disp, 33);   /* 2.6 s */
    ra_shot_stats_t s;
    ra_shot_stats(&s);
    assert(allocs == 0 && s.shots == 0 && s.deferred == 0);
    lead = 250;
    for(int i = 0; i < 20; i++) frame(disp, 33);
    ra_shot_stats(&s);
    assert(allocs == 0 && s.deferred > 0);       /* due, waiting for lead */
    lead = 600;
    busy = 1;
    frame(disp, 33);
    assert(allocs == 0);                         /* a single shot waits for the transition */
    busy = 0;
    memcpy(ref, fb, sizeof ref);                 /* the frame the copy takes */
    frame(disp, 33);
    assert(allocs == 1 && live_bytes == W * H * 4 + RA_SHOT_TEXT_CAP);
    ra_shot_stats(&s);
    uint32_t slices0 = s.slices;
    busy = 1;
    for(int i = 0; i < 5; i++) frame(disp, 33);
    ra_shot_stats(&s);
    assert(s.slices == slices0);                 /* no write under a transition */
    busy = 0;
    lead = 300;
    frame(disp, 33);
    ra_shot_stats(&s);
    assert(s.slices == slices0);                 /* nor with a short lead */
    lead = 450;
    int frames = until_shots(disp, 1, 100);
    ra_shot_stats(&s);
    assert(s.slices == (W * H * 4 + RA_SHOT_SLICE_BYTES - 1) / RA_SHOT_SLICE_BYTES);
    printf("single: %u slices of %u bytes over %d frames\n", (unsigned)s.slices, RA_SHOT_SLICE_BYTES, frames);
    assert(allocs == 0 && s.last_index == 0 && s.last_format == RA_SHOT_XRGB8888);
    char p[1024];
    long n;
    path_of(p, sizeof p, 0, ".raw");
    uint8_t *raw = slurp(p, &n);
    assert(n == W * H * 4 && memcmp(raw, ref, sizeof ref) == 0);
    free(raw);
    snprintf(p, sizeof p, "%s/ref-0000.ppm", dir);
    write_ppm(p, ref);
    path_of(p, sizeof p, 0, ".txt");
    char *txt = (char *)slurp(p, &n);
    const char *want[] = { "readalong-shot 1\n", "file=0000.raw\n", "width=240\n", "height=432\n", "format=XRGB8888\n",
                           "stride=960\n", "rotation=0\n", "app_sha=test123\n", "mode=single\n", "lead_ms=600\n",
                           "heap_largest=2097152\n", "screen=settings\n", "accent=blue\n", "trace_lines=64\n",
                           "trace:\n", "63 RATICK   0000003f 0000007e\n" };
    for(unsigned i = 0; i < sizeof want / sizeof want[0]; i++) {
        if(!strstr(txt, want[i])) { fprintf(stderr, "sidecar lacks %s---\n%s", want[i], txt); return 1; }
    }
    free(txt);

    /* 2. The pill: on the panel for 1 s, never in a file. */
    assert(ra_shot_pill_visible() && strcmp(ra_shot_pill_text(), "Captured") == 0);
    lv_refr_now(disp);
    assert(memcmp(fb, ref, sizeof ref) != 0);    /* it is drawn */
    ra_shot_request(0);                          /* Vol+ Vol- again at once */
    frame(disp, 33);                             /* hides it */
    assert(!ra_shot_pill_visible() && allocs == 0);
    until_shots(disp, 2, 100);
    path_of(p, sizeof p, 1, ".raw");
    raw = slurp(p, &n);
    assert(memcmp(raw, ref, sizeof ref) == 0);   /* the same screen, no pill */
    free(raw);
    for(int i = 0; i < 40; i++) frame(disp, 33);
    assert(!ra_shot_pill_visible());             /* gone after 1 s */

    /* 3. A short heap: RGB565; shorter: refused, said so, nothing held. */
    largest = 500u * 1024u;
    memcpy(ref, fb, sizeof ref);
    ra_shot_request(0);
    until_shots(disp, 3, 100);
    ra_shot_stats(&s);
    assert(s.last_format == RA_SHOT_RGB565 && allocs == 0);
    path_of(p, sizeof p, 2, ".raw");
    raw = slurp(p, &n);
    assert(n == W * H * 2);
    for(int i = 0; i < W * H; i++) {
        uint32_t c = ref[i];
        uint16_t want565 = (uint16_t)(((c >> 8) & 0xF800u) | ((c >> 5) & 0x07E0u) | ((c >> 3) & 0x1Fu));
        assert((raw[2 * i] | raw[2 * i + 1] << 8) == want565);
    }
    free(raw);
    path_of(p, sizeof p, 2, ".txt");
    txt = (char *)slurp(p, &n);
    assert(strstr(txt, "format=RGB565\n") && strstr(txt, "stride=480\n"));
    free(txt);
    largest = 300u * 1024u;
    for(int i = 0; i < 40; i++) frame(disp, 33);
    ra_shot_request(0);
    for(int i = 0; i < 5; i++) frame(disp, 33);
    ra_shot_stats(&s);
    assert(s.failed == 1 && s.shots == 3 && allocs == 0 && !ra_shot_active());
    assert(ra_shot_pill_visible() && strstr(ra_shot_pill_text(), "memory"));
    largest = 2u << 20;
    for(int i = 0; i < 40; i++) frame(disp, 33);

    /* 4. Burst: every changed frame, through transitions, 40 at most; the
     * block is held for the burst only; the pill comes after it. */
    lv_obj_t *box = lv_obj_create(lv_layer_top());
    lv_obj_set_size(box, 40, 40);
    lv_obj_set_style_bg_color(box, lv_color_hex(0xD0021B), 0);
    ra_shot_burst(60000, 0);
    int x = 0, frames_b = 0;
    for(; frames_b < 4000 && ra_shot_active(); frames_b++) {
        lv_obj_set_pos(box, x = (x + 3) % 200, 300);
        busy = frames_b % 50 < 10;               /* some transition frames */
        frame(disp, 33);
        assert(!ra_shot_pill_visible() || !ra_shot_active());
    }
    busy = 0;
    ra_shot_stats(&s);
    assert(s.shots == 3 + RA_SHOT_BURST_MAX && allocs == 0);
    assert(ra_shot_pill_visible() && strcmp(ra_shot_pill_text(), "Captured 40") == 0);
    path_of(p, sizeof p, 3 + 39, ".txt");
    txt = (char *)slurp(p, &n);
    assert(strstr(txt, "mode=burst\n") && strstr(txt, "burst_frame=40\n"));
    free(txt);
    path_of(p, sizeof p, 3 + 40, ".raw");
    assert(file_size(p) < 0);
    {   /* frames differ (the box moved between them) */
        char q[1024];
        long m;
        path_of(p, sizeof p, 3, ".raw");
        path_of(q, sizeof q, 4, ".raw");
        uint8_t *r1 = slurp(p, &n), *r2 = slurp(q, &m);
        assert(n == m && memcmp(r1, r2, (size_t)n) != 0);
        free(r1);
        free(r2);
    }
    printf("burst: 40 files in %d frames\n", frames_b);
    /* Its time runs out first when nothing changes much. */
    lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
    for(int i = 0; i < 40; i++) frame(disp, 33);
    ra_shot_burst(400, 0);
    for(int i = 0; i < 200 && ra_shot_active(); i++) frame(disp, 33);
    ra_shot_stats(&s);
    assert(!ra_shot_active() && s.shots < 3 + 40 + 5 && s.shots > 3 + 40);

    /* 5. Gestures. Vol+ and Vol- together for 250 ms; one alone, or both
     * for less, nothing. */
    for(int i = 0; i < 40; i++) frame(disp, 33);
    ra_shot_keys(1, 0); clock_ms += 400; ra_shot_keys(1, 0);
    ra_shot_keys(1, 1); clock_ms += 100; ra_shot_keys(1, 0); ra_shot_keys(0, 0);
    assert(!ra_shot_active());
    ra_shot_keys(1, 1); clock_ms += 120; ra_shot_keys(1, 1);
    assert(!ra_shot_active());
    clock_ms += 140; ra_shot_keys(1, 1);
    assert(ra_shot_active());
    clock_ms += 2000; ra_shot_keys(1, 1);            /* held on: still one */
    ra_shot_keys(0, 0);
    uint32_t before = s.shots;
    until_shots(disp, before + 1, 100);
    for(int i = 0; i < 40; i++) frame(disp, 33);
    assert(!ra_shot_active());
    /* Two fingers still for 1 s: claimed at 200 ms, fired at 1 s. A pinch
     * (they move) or one finger never fires. */
    int32_t xy[4] = { 60, 200, 180, 210 };
    assert(ra_shot_fingers(2, xy) == 0);
    clock_ms += 150; assert(ra_shot_fingers(2, xy) == 0);
    clock_ms += 100; assert(ra_shot_fingers(2, xy) == 1);
    clock_ms += 800; assert(ra_shot_fingers(2, xy) == 1 && ra_shot_active());
    assert(ra_shot_fingers(1, xy) == 1);             /* until all are up */
    assert(ra_shot_fingers(0, xy) == 0);
    until_shots(disp, before + 2, 100);
    for(int i = 0; i < 40; i++) frame(disp, 33);
    assert(ra_shot_fingers(2, xy) == 0);
    int32_t moved[4] = { 30, 200, 210, 210 };
    clock_ms += 300; assert(ra_shot_fingers(2, moved) == 0);
    clock_ms += 1500; assert(ra_shot_fingers(2, moved) == 0 && !ra_shot_active());
    assert(ra_shot_fingers(0, xy) == 0);
    assert(ra_shot_fingers(1, xy) == 0);
    clock_ms += 1500; assert(ra_shot_fingers(1, xy) == 0 && !ra_shot_active());
    assert(ra_shot_fingers(0, xy) == 0);
    /* Two fingers lifted early (0.5 s): owned but no shot. */
    assert(ra_shot_fingers(2, xy) == 0);
    clock_ms += 500; assert(ra_shot_fingers(2, xy) == 1);
    assert(ra_shot_fingers(0, xy) == 0 && !ra_shot_active());

    /* 6. A new session numbers after the files there; rotation is noted. */
    ra_shot_init(&env);
    rotation = 270;
    ra_shot_stats(&s);
    uint32_t base = (uint32_t)last_index(dir) + 1;
    ra_shot_request(0);
    until_shots(disp, 1, 100);
    ra_shot_stats(&s);
    assert((uint32_t)s.last_index == base);
    path_of(p, sizeof p, (int)base, ".txt");
    txt = (char *)slurp(p, &n);
    assert(strstr(txt, "rotation=270\n"));
    free(txt);
    ra_shot_stop();
    assert(allocs == 0);
    printf("test-shots: PASS (%u files in %s)\n", base + 1, dir);
    return 0;
}
