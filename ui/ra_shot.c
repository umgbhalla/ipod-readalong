/* ra_shot.c — on-device screen capture, see ra_shot.h. */
#include "ra_shot.h"
#include "ra_present.h"
#include "ra_fonts.h"

enum { PH_IDLE, PH_RAW, PH_TEXT };
#define TRACE_AT 2048       /* text area: header below, trace lines from here */
#define FRAME_BUDGET_US 4000u   /* raw writes per frame: at least one slice, then until this */
#define FRAME_SLICES_MAX 8
enum { WHY_PANEL = 1, WHY_MEMORY, WHY_OPEN, WHY_WRITE, WHY_SAVE, WHY_FULL };

static struct {
    ra_shot_env_t env;
    int have_env;
    int want;                  /* a single shot is armed           */
    uint32_t due_ms;
    int burst;                 /* a burst is running               */
    uint32_t burst_end;
    int burst_max, burst_n;
    int dirty;
    uint8_t *buf;              /* pixels, then the sidecar text    */
    uint32_t px_bytes, off, buf_fmt;
    int phase;
    int w, h, rot, fmt, burst_frame;
    char *txt;
    int txt_len, trace_len;
    int index, next_index;     /* -2: the folder is not scanned yet */
    int wait_frames;
    uint32_t write_t0, slices_this;
    char path[96];
    int keys_state;
    uint32_t keys_t0;
    int f_state;
    uint32_t f_t0;
    int32_t f_xy[4];
    lv_obj_t *pill;
    uint32_t pill_until;
    char pill_txt[32];
    ra_shot_stats_t st;
} S;

static uint32_t now_ms(void) { return S.env.now_ms ? S.env.now_ms() : 0; }
static uint32_t now_us(void) { return S.env.now_us ? S.env.now_us() : now_ms() * 1000u; }
static void trace(const char *tag, uint32_t a, uint32_t b) { if(S.env.trace) S.env.trace(tag, a, b); }

/* ---- tiny text helpers (no libc) ---------------------------------------- */
typedef struct { char *p; int n, cap; } sb_t;

static void sb_str(sb_t *b, const char *s)
{
    while(s && *s && b->n < b->cap - 1) b->p[b->n++] = *s++;
    b->p[b->n] = 0;
}

static void sb_u(sb_t *b, uint32_t v)
{
    char t[11];
    int i = 0;
    do { t[i++] = (char)('0' + v % 10u); v /= 10u; } while(v);
    while(i && b->n < b->cap - 1) b->p[b->n++] = t[--i];
    b->p[b->n] = 0;
}

static void sb_i(sb_t *b, int32_t v)
{
    if(v < 0) { sb_str(b, "-"); v = -v; }
    sb_u(b, (uint32_t)v);
}

static void sb_kv(sb_t *b, const char *k, uint32_t v) { sb_str(b, k); sb_str(b, "="); sb_u(b, v); sb_str(b, "\n"); }

static void name4(char *out, int index, const char *ext)
{
    out[0] = (char)('0' + index / 1000 % 10);
    out[1] = (char)('0' + index / 100 % 10);
    out[2] = (char)('0' + index / 10 % 10);
    out[3] = (char)('0' + index % 10);
    int i = 4;
    while(*ext) out[i++] = *ext++;
    out[i] = 0;
}

static void make_path(int index, const char *ext)
{
    sb_t b = { S.path, 0, (int)sizeof S.path };
    char n[12];
    name4(n, index, ext);
    sb_str(&b, S.env.dir ? S.env.dir : "");
    sb_str(&b, "/");
    sb_str(&b, n);
}

/* ---- the pill (top layer, never in an image) ---------------------------- */
static void pill_hide(void)
{
    if(S.pill && !lv_obj_has_flag(S.pill, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(S.pill, LV_OBJ_FLAG_HIDDEN);
        ra_present_hold(0);
    }
}

static void pill_show(const char *text, uint32_t n)
{
    sb_t b = { S.pill_txt, 0, (int)sizeof S.pill_txt };
    sb_str(&b, text);
    if(n) { sb_str(&b, " "); sb_u(&b, n); }
    lv_obj_t *top = lv_layer_top();
    if(!top) return;
    if(!S.pill) {
        S.pill = lv_label_create(top);
        lv_obj_set_style_text_font(S.pill, &ra_font_ui14, 0);
        lv_obj_set_style_text_color(S.pill, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_color(S.pill, lv_color_hex(0x1C1C1E), 0);
        lv_obj_set_style_bg_opa(S.pill, LV_OPA_90, 0);
        lv_obj_set_style_radius(S.pill, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_pad_hor(S.pill, 12, 0);
        lv_obj_set_style_pad_ver(S.pill, 3, 0);
        lv_obj_remove_flag(S.pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(S.pill, LV_ALIGN_BOTTOM_MID, 0, -14);
    }
    lv_label_set_text(S.pill, S.pill_txt);
    lv_obj_remove_flag(S.pill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(S.pill);
    /* Direct blits would copy the pill along with the rows under it. */
    ra_present_hold(1);
    S.pill_until = now_ms() + RA_SHOT_PILL_MS;
}

const char *ra_shot_pill_text(void) { return S.pill_txt; }
int ra_shot_pill_visible(void) { return S.pill && !lv_obj_has_flag(S.pill, LV_OBJ_FLAG_HIDDEN); }

/* ---- life cycle ----------------------------------------------------------- */
void ra_shot_init(const ra_shot_env_t *env)
{
    ra_shot_stop();
    lv_obj_t *pill = S.pill;
    __builtin_memset(&S, 0, sizeof S);
    S.pill = pill;
    S.next_index = -2;
    S.st.last_index = -1;
    if(env) { S.env = *env; S.have_env = 1; }
}

static void release(void)
{
    if(S.buf && S.env.free) S.env.free(S.buf);
    S.buf = 0;
    S.txt = 0;
}

void ra_shot_stop(void)
{
    if(S.phase == PH_RAW && S.env.close) S.env.close();
    S.phase = PH_IDLE;
    release();
    S.want = S.burst = 0;
    if(S.pill) {
        pill_hide();
        lv_obj_delete(S.pill);
        S.pill = 0;
    }
}

void ra_shot_request(uint32_t delay_ms)
{
    if(!S.have_env) return;
    S.want = 1;
    S.due_ms = now_ms() + delay_ms;
    trace("RASHOTQ", 1u, delay_ms);
}

void ra_shot_burst(uint32_t ms, int max)
{
    if(!S.have_env) return;
    if(!ms) ms = RA_SHOT_BURST_MS;
    if(max <= 0 || max > RA_SHOT_BURST_MAX) max = RA_SHOT_BURST_MAX;
    S.burst = 1;
    S.burst_end = now_ms() + ms;
    S.burst_max = max;
    S.burst_n = 0;
    S.dirty = 1;
    trace("RASHOTQ", 2u, ms);
}

void ra_shot_changed(void) { S.dirty = 1; }

int ra_shot_active(void) { return S.want || S.burst || S.phase != PH_IDLE; }

void ra_shot_stats(ra_shot_stats_t *out) { if(out) *out = S.st; }

static void fail(int why, uint32_t detail)
{
    S.st.failed++;
    trace("RASHOTX", (uint32_t)why, detail);
    if(S.phase == PH_RAW && S.env.close) S.env.close();
    S.phase = PH_IDLE;
    S.want = 0;
    S.burst = 0;
    release();
    pill_show(why == WHY_MEMORY ? "No memory to capture" : "Capture failed", 0);
}

static int lead_ok(void)
{
    int32_t l = S.env.lead_ms ? S.env.lead_ms() : -1;
    return l < 0 || l >= RA_SHOT_MIN_LEAD_MS;
}

/* ---- the copy --------------------------------------------------------------- */
static int take_buffer(int w, int h)
{
    uint32_t px = (uint32_t)w * (uint32_t)h;
    uint32_t largest = S.env.heap_largest ? S.env.heap_largest() : 0xffffffffu;
    int fmt = RA_SHOT_XRGB8888;
    uint32_t need = px * 4u + RA_SHOT_TEXT_CAP;
    if(largest < need + RA_SHOT_HEAP_MARGIN) {
        fmt = RA_SHOT_RGB565;
        need = px * 2u + RA_SHOT_TEXT_CAP;
        if(largest < need + RA_SHOT_HEAP_MARGIN) return -1;
    }
    S.buf = S.env.alloc ? (uint8_t *)S.env.alloc(need) : 0;
    if(!S.buf) return -1;
    S.buf_fmt = (uint32_t)fmt;
    S.px_bytes = px * (fmt == RA_SHOT_XRGB8888 ? 4u : 2u);
    S.txt = (char *)S.buf + S.px_bytes;
    return fmt;
}

static void copy_pixels(const uint32_t *src, uint32_t px)
{
    if(S.buf_fmt == RA_SHOT_XRGB8888) {
        __builtin_memcpy(S.buf, src, px * 4u);
        return;
    }
    uint16_t *o = (uint16_t *)S.buf;
    for(uint32_t i = 0; i < px; i++) {
        uint32_t c = src[i];
        o[i] = (uint16_t)(((c >> 8) & 0xF800u) | ((c >> 5) & 0x07E0u) | ((c >> 3) & 0x001Fu));
    }
}

static void begin_text(int32_t lead, uint32_t largest, uint32_t copy_us)
{
    sb_t b = { S.txt, 0, TRACE_AT - 160 };   /* room for tail_text's lines */
    char n[12];
    sb_str(&b, "readalong-shot 1\n");
    name4(n, S.index, ".raw");
    sb_str(&b, "file="); sb_str(&b, n); sb_str(&b, "\n");
    sb_kv(&b, "index", (uint32_t)S.index);
    sb_kv(&b, "width", (uint32_t)S.w);
    sb_kv(&b, "height", (uint32_t)S.h);
    sb_str(&b, S.fmt == RA_SHOT_XRGB8888 ? "format=XRGB8888\n" : "format=RGB565\n");
    sb_kv(&b, "bytes_per_pixel", S.fmt == RA_SHOT_XRGB8888 ? 4u : 2u);
    sb_kv(&b, "stride", (uint32_t)S.w * (S.fmt == RA_SHOT_XRGB8888 ? 4u : 2u));
    sb_str(&b, "byte_order=little\n");
    sb_kv(&b, "rotation", (uint32_t)S.rot);
    sb_kv(&b, "uptime_ms", now_ms());
    sb_str(&b, "app_sha="); sb_str(&b, S.env.app_sha ? S.env.app_sha : "unknown"); sb_str(&b, "\n");
    sb_str(&b, S.burst ? "mode=burst\n" : "mode=single\n");
    if(S.burst) sb_kv(&b, "burst_frame", (uint32_t)S.burst_frame);
    sb_str(&b, "lead_ms="); sb_i(&b, lead); sb_str(&b, "\n");
    sb_kv(&b, "heap_largest", largest);
    sb_kv(&b, "copy_us", copy_us);
    if(S.env.describe) {
        int k = S.env.describe(b.p + b.n, b.cap - b.n);
        if(k > 0 && b.n + k < b.cap) b.n += k;
        b.p[b.n] = 0;
    }
    S.txt_len = b.n;
}

/* The trace lines are read at the copy, into the back of the text area;
 * the write figures go before them once the raw file is complete. */
static void grab_trace(void)
{
    char *t = S.txt + TRACE_AT;
    int cap = (int)RA_SHOT_TEXT_CAP - TRACE_AT;
    int k = S.env.trace_tail ? S.env.trace_tail(t, cap, RA_SHOT_TRACE_LINES) : 0;
    S.trace_len = (k > 0 && k < cap) ? k : 0;
}

static void tail_text(void)
{
    sb_t b = { S.txt, S.txt_len, TRACE_AT };
    sb_kv(&b, "write_ms", (now_us() - S.write_t0) / 1000u);
    sb_kv(&b, "slices", S.slices_this);
    sb_kv(&b, "trace_lines", RA_SHOT_TRACE_LINES);
    sb_str(&b, "trace:\n");
    const char *t = S.txt + TRACE_AT;
    for(int i = 0; i < S.trace_len; i++) S.txt[b.n + i] = t[i];   /* b.n < TRACE_AT: forward copy is safe */
    S.txt_len = b.n + S.trace_len;
}

static void copy_now(void)
{
    int w = 0, h = 0, rot = 0;
    const uint32_t *px = S.env.panel ? S.env.panel(&w, &h, &rot) : 0;
    if(!px || w <= 0 || h <= 0) { fail(WHY_PANEL, 0); return; }
    if(S.next_index == -2) {
        if(S.env.mkdir) S.env.mkdir(S.env.dir);
        S.next_index = (S.env.last_index ? S.env.last_index(S.env.dir) : -1) + 1;
        if(S.next_index < 0) S.next_index = 0;
    }
    if(S.next_index > 9999) { fail(WHY_FULL, 9999); return; }
    uint32_t largest = S.env.heap_largest ? S.env.heap_largest() : 0;
    if(S.buf && (S.w != w || S.h != h)) release();
    if(!S.buf && take_buffer(w, h) < 0) { fail(WHY_MEMORY, largest); return; }
    uint32_t t0 = now_us();
    copy_pixels(px, (uint32_t)w * (uint32_t)h);
    uint32_t copy_us = now_us() - t0;
    S.w = w; S.h = h; S.rot = rot; S.fmt = (int)S.buf_fmt;
    S.index = S.next_index;
    int32_t lead = S.env.lead_ms ? S.env.lead_ms() : -1;
    if(S.burst) S.burst_frame = ++S.burst_n;
    begin_text(lead, largest, copy_us);
    grab_trace();
    S.dirty = 0;
    S.want = 0;
    trace("RASHOT", (uint32_t)S.index | (uint32_t)S.fmt << 16 | (S.burst ? 1u : 0u) << 24,
          (uint32_t)(lead < 0 ? 0xffffu : (uint32_t)lead) << 16 | (copy_us > 0xffffu ? 0xffffu : copy_us));
    make_path(S.index, ".raw");
    if(!S.env.open || !S.env.open(S.path)) { fail(WHY_OPEN, (uint32_t)S.index); return; }
    S.off = 0;
    S.slices_this = 0;
    S.write_t0 = now_us();
    S.phase = PH_RAW;
}

static void finish_burst(void)
{
    uint32_t n = (uint32_t)S.burst_n;
    S.burst = 0;
    release();
    trace("RASHOTB", n, S.st.shots);
    pill_show("Captured", n);
}

static void write_slice(void);
static void finish_text(void);

static void write_step(void)
{
    if(S.phase == PH_RAW) {
        uint32_t frame_t0 = now_us();
        for(int k = 0; k < FRAME_SLICES_MAX && S.phase == PH_RAW; k++) {
            if(k && now_us() - frame_t0 >= FRAME_BUDGET_US) break;
            write_slice();
        }
        return;
    }
    finish_text();
}

static void write_slice(void)
{
    {
        uint32_t len = S.px_bytes - S.off;
        if(len > RA_SHOT_SLICE_BYTES) len = RA_SHOT_SLICE_BYTES;
        uint32_t t0 = now_us();
        int ok = S.env.write && S.env.write(S.buf + S.off, len);
        uint32_t us = now_us() - t0;
        if(us > S.st.slice_us_max) S.st.slice_us_max = us;
        S.st.slices++;
        S.slices_this++;
        if(!ok) { fail(WHY_WRITE, S.off); return; }
        S.off += len;
        if(S.off < S.px_bytes) return;
        if(S.env.close) S.env.close();
        S.phase = PH_TEXT;
    }
}

static void finish_text(void)
{
    tail_text();
    make_path(S.index, ".txt");
    if(!S.env.save || !S.env.save(S.path, S.txt, (uint32_t)S.txt_len)) { fail(WHY_SAVE, (uint32_t)S.index); return; }
    S.phase = PH_IDLE;
    S.st.shots++;
    S.st.last_index = S.index;
    S.st.last_format = S.fmt;
    S.next_index++;
    trace("RASHOTW", (uint32_t)S.index, S.slices_this << 16 | ((now_us() - S.write_t0) / 1000u & 0xffffu));
    if(S.burst) return;                 /* the block stays for the next frame */
    release();
    if(!S.want) pill_show("Captured", 0);
}

void ra_shot_after_frame(void)
{
    if(!S.have_env) return;
    uint32_t now = now_ms();
    int busy = S.env.busy && S.env.busy();
    if(S.pill && !lv_obj_has_flag(S.pill, LV_OBJ_FLAG_HIDDEN) &&
       ((int32_t)(now - S.pill_until) >= 0 || busy)) pill_hide();
    if(S.phase != PH_IDLE) {
        if(busy || !lead_ok()) { S.st.deferred++; return; }
        write_step();
        return;
    }
    int burst_over = S.burst && ((int32_t)(now - S.burst_end) >= 0 || S.burst_n >= S.burst_max);
    if(burst_over) { finish_burst(); return; }
    int due = (S.want && (int32_t)(now - S.due_ms) >= 0) || (S.burst && S.dirty);
    if(!due) return;
    if(ra_shot_pill_visible()) {        /* off the panel before the copy */
        pill_hide();
        S.wait_frames = 1;
        return;
    }
    if(S.wait_frames > 0) { S.wait_frames--; return; }
    if(!lead_ok() || (busy && !S.burst)) { S.st.deferred++; return; }
    copy_now();
}

/* ---- gestures --------------------------------------------------------------- */
void ra_shot_keys(int up, int down)
{
    if(up && down) {
        if(S.keys_state == 0) { S.keys_state = 1; S.keys_t0 = now_ms(); }
        else if(S.keys_state == 1 && now_ms() - S.keys_t0 >= RA_SHOT_KEYS_MS) {
            S.keys_state = 2;
            trace("RASHOTG", 1u, 0u);
            ra_shot_request(0);
        }
    }
    else if(!up && !down) S.keys_state = 0;
    else if(S.keys_state == 1) S.keys_state = 0;   /* one let go early */
}

int ra_shot_fingers(int n, const int32_t *xy)
{
    uint32_t now = now_ms();
    if(n >= 2 && xy) {
        if(S.f_state == 0) {
            S.f_state = 1;
            S.f_t0 = now;
            for(int i = 0; i < 4; i++) S.f_xy[i] = xy[i];
            return 0;
        }
        if(S.f_state == 1) {
            for(int i = 0; i < 4; i++) {
                int32_t d = xy[i] - S.f_xy[i];
                if(d > RA_SHOT_STILL_PX || d < -RA_SHOT_STILL_PX) { S.f_state = 2; return 0; }   /* a pinch */
            }
            uint32_t held = now - S.f_t0;
            if(held >= RA_SHOT_HOLD_MS) {
                S.f_state = 3;
                trace("RASHOTG", 2u, held);
                ra_shot_request(0);
                return 1;
            }
            return held >= RA_SHOT_CLAIM_MS;
        }
        return S.f_state == 3;
    }
    /* Fewer than two fingers. A hold that already owns the press keeps it
     * until every finger is up (no tap from the one left). */
    if(S.f_state == 1 && now - S.f_t0 >= RA_SHOT_CLAIM_MS) S.f_state = 3;
    if(S.f_state == 3 && n > 0) return 1;
    S.f_state = 0;
    return 0;
}
