/* RetailOS 39A10023 refill task. See docs/research/G1.md and U8.md. */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_shared.h"
#ifdef HB_SERVICE_AUDIO_POWER
#include "hb_audio_power.h"
#endif
#include "ra_refill.h"
#include "ra_audio_out.h"
#include <stddef.h>
#include <string.h>

#define STACK_BYTES 65536u
/* About two minutes of normal worker reports. Leave space in the SDK's
 * 256-entry ring for UI events and cumulative counters on wake. */
#define LOG_CAP 128u
static const char *const retained[] = {
    "RAUND", "RAHWERR", "RADEC", "RAERR", "RAEND", "RASTOP"
};
#define RETAINED_COUNT (sizeof retained / sizeof retained[0])

/* Only the scheduler and the task lifetime handshake cross the gate. */
static uint32_t gate, quitting;
static uint32_t thread;
static ra_audio_state_t last; /* UI task only */
static int in_pump;
static int owned_media;
static struct { const char *tag; uint32_t a, b; } logbuf[LOG_CAP + RETAINED_COUNT];
static unsigned nlog, lost;

#if defined(RA_REFILL_HOST)
#include "refill_platform.h"
#else
typedef int (*create_fn)(uint32_t *, const uint32_t *, void *(*)(void *), void *);
typedef int (*detach_fn)(uint32_t);
typedef void (*sleep_fn)(uint32_t);

static void sleep_us(uint32_t us)
{
    ((sleep_fn)0x084063afu)(us);
}

static int known_code(uint32_t addr, uint32_t lo, uint32_t hi)
{
    const volatile uint16_t *p = (const volatile uint16_t *)(uintptr_t)addr;
    return (p[0] | ((uint32_t)p[1] << 16)) == lo &&
           (p[2] | ((uint32_t)p[3] << 16)) == hi;
}

static int spawn(void *(*entry)(void *))
{
    /* Fail back to UI pumping on an unknown firmware or a low heap.
     * Unlike the SDK WAV example the handle stays joinable, so it remains
     * valid up to the explicit detach below. */
    static const uint32_t attr[10] = {
        0x50544841u, 0, 1, 0, STACK_BYTES, 0, 2, 1, 1, 0
    };
    if (!hb_shared || !hb_shared->prepare_unload ||
        hb_os_heap_largest() < STACK_BYTES + 132u * 1024u) return 0;
    static const struct { uint32_t addr, lo, hi; } code[] = {
        {0x080226f8u, 0x41f0e92d, 0x46160005}, /* create */
        {0x08022748u, 0xb5704923, 0x6802b398}, /* detach */
        {0x084063aeu, 0x717af44f, 0x4288b510}, /* usleep */
        {0x08024948u, 0x0224f8c4, 0x0124f04f}, /* join state */
        {0x0802b6bau, 0x107ee9d4, 0xf8c44788}, /* call app */
        {0x0802b70cu, 0x0230f884, 0xf3a74630}, /* OS exit flag */
    };
    for (unsigned i = 0; i < sizeof code / sizeof code[0]; ++i)
        if (!known_code(code[i].addr, code[i].lo, code[i].hi)) return 0;
    uint32_t handle = 0;
    if (((create_fn)0x080226f9u)(&handle, attr, entry, NULL)) return 0;
    thread = handle;
    return 1;
}

static int returned(void)
{
    /* The firmware, not the app, publishes this after the entry returns.
     * After detach the OS may free the handle immediately. */
    if ((thread & 3u) || thread < 0x08000000u || thread > 0x0c000000u - 568u)
        return 0;
    if (*(volatile uint32_t *)(uintptr_t)thread != 0x50544852u ||
        *(volatile uint8_t *)(uintptr_t)(thread + 0x230u) != 1) return 0;
    return ((detach_fn)0x08022749u)(thread) == 0;
}
#endif

static int enter(void)
{
    return !__atomic_exchange_n(&gate, 1, __ATOMIC_ACQUIRE);
}

static void leave(void)
{
    __atomic_store_n(&gate, 0, __ATOMIC_RELEASE);
}

static int stopping(void)
{
    return __atomic_load_n(&quitting, __ATOMIC_ACQUIRE);
}

void ra_refill_yield(void)
{
    /* Only a successful spawn proves the firmware sleep signature. */
    if (thread) sleep_us(1000);
}

void ra_refill_service_checkpoint(void)
{
#if defined(HB_SERVICE_DIRECTORY) && !defined(RA_REFILL_HOST)
    /* audiod owns a separate task. It never publishes its handle or gate
     * to the surface. Check the sleep entry independently of spawn(). */
    static uint32_t last_us;
    uint32_t now = hb_time_uptime_us();
    if (now - last_us < 8000u) return;
    if (known_code(0x084063aeu, 0x717af44f, 0x4288b510)) sleep_us(1000);
    last_us = hb_time_uptime_us();
#endif
}

/* SDK hb_time_uptime_ms has mutable static state shared by UI users.
 * Only use its raw, stateless microsecond read on the engine side. */
uint32_t ra_refill_ms(void)
{
    static uint32_t base, ms;
    uint32_t delta_ms = (hb_time_uptime_us() - base) / 1000u;
    base += delta_ms * 1000u;
    ms += delta_ms;
    return ms;
}

/* The SDK trace ring is single-writer. Defer worker breadcrumbs until a
 * UI poll, even when the screen stays dark. Tags are string literals. */
void ra_refill_log(const char *tag, uint32_t a, uint32_t b)
{
    if (!in_pump) { hb_trace_log(tag, a, b); return; }
    if (nlog >= LOG_CAP) {
        /* The UI may be absent for hours. Preserve the latest fault or
         * terminal event of each kind, in order, and count every omission. */
        unsigned k = 0;
        while (k < RETAINED_COUNT && strcmp(tag, retained[k])) ++k;
        if (k == RETAINED_COUNT) { ++lost; return; }
        for (unsigned i = LOG_CAP; i < nlog; ++i) {
            if (strcmp(logbuf[i].tag, tag)) continue;
            --nlog;
            memmove(logbuf + i, logbuf + i + 1, (nlog - i) * sizeof *logbuf);
            ++lost;
            break;
        }
    }
    logbuf[nlog].tag = tag;
    logbuf[nlog].a = a;
    logbuf[nlog++].b = b;
}

/* The SDK reads three cached PMU words on 39A10023. No conversion, file
 * access or extra timer. Zero means the cache did not yield a reading. */
uint32_t ra_refill_battery_sample(void)
{
    uint32_t mv = hb_battery_voltage_mv();
    uint32_t level = hb_battery_level_0_to_15();
    uint32_t state = hb_battery_charger_state();
    if (!mv || mv > UINT16_MAX || level > 15 || state > UINT8_MAX) return 0;
    return (mv << 16) | (level << 8) | state;
}

/* Sample while the task is playing, including when there are no UI frames.
 * Exclude cold allocation and pauses. Keep extrema and totals separately
 * from the short trace queue so they survive a multi-hour dark interval. */
static struct {
    uint32_t previous_ms, playing_ms, next_sample, next_report;
    uint32_t first, low, high, current, first_free, free;
    uint32_t first_battery, battery, passes;
    uint64_t busy_us;
    int active, report;
} heap;

static void sample_heap(int playing)
{
    if (!playing) { heap.active = 0; return; }
    uint32_t now = ra_refill_ms();
    if (heap.active) heap.playing_ms += now - heap.previous_ms;
    heap.previous_ms = now;
    heap.active = 1;
    if (heap.playing_ms < heap.next_sample) return;
    heap.next_sample = heap.playing_ms + 5000u;
    uint32_t largest = hb_os_heap_largest();
    heap.free = hb_os_heap_free();
    heap.battery = ra_refill_battery_sample();
    if (!heap.next_report) {
        heap.first = heap.low = heap.high = largest;
        heap.first_free = heap.free;
        heap.first_battery = heap.battery;
    }
    if (largest < heap.low) heap.low = largest;
    if (largest > heap.high) heap.high = largest;
    heap.current = largest;
    if (heap.playing_ms >= heap.next_report) {
        heap.next_report = heap.playing_ms + 30000u;
        heap.report = 1;
    }
}

static void drain(void)
{
    for (unsigned i = 0; i < nlog; ++i)
        hb_trace_log(logbuf[i].tag, logbuf[i].a, logbuf[i].b);
    if (lost) hb_trace_log("RALOST", lost, 0);
    nlog = lost = 0;
    if (heap.report) {
        hb_trace_log("RAHEAP", heap.first, heap.current);
        hb_trace_log("RAHEXT", heap.low, heap.high);
        hb_trace_log("RAHFREE", heap.first_free, heap.free);
        hb_trace_log("RAHSPAN", heap.playing_ms, heap.next_sample - 5000u);
        hb_trace_log("RABATT", heap.first_battery, heap.battery);
        if (thread) hb_trace_log("RACUM", (uint32_t)(heap.busy_us / 1000u), heap.passes);
        heap.report = 0;
    }
}

static int media_claimed(void)
{
    return hb_shared && hb_shared->ra_media.magic == HB_RA_MEDIA_MAGIC &&
           __atomic_load_n(&hb_shared->ra_media.claim, __ATOMIC_ACQUIRE) != 0;
}

/* The resident consults this timestamp only for automatic sleep.
 * Both the command and tick paths publish under the decoder gate.
 * The independent audiod timestamp is never owned by this app. */
static void publish_power(int playing)
{
#ifdef HB_SERVICE_AUDIO_POWER
    hb_audio_power(playing);
#else
    (void)playing;
#endif
}

static void *pump(void *arg)
{
    (void)arg;
    uint32_t start = hb_time_uptime_us(), ticks = 0, busy = 0;
    while (!stopping()) {
        uint32_t delay = 10000;
        if (enter()) {
            uint32_t t = hb_time_uptime_us();
            in_pump = 1;
            /* Older residents clear claim and stop drawing on Home but
             * ask for unload only at the next launch. Do not keep speaking
             * over stock Music. A dark display leaves the claim alone. */
            if (owned_media && !media_claimed()) {
                owned_media = 0;
                ra_audio_stop();
            }
            ra_audio_tick();
            ra_audio_state_t a;
            ra_audio_get_state(&a);
            publish_power(a.playing);
            sample_heap(a.playing);
            delay = ra_audio_refill_delay_us();
            ticks++;
            uint32_t end = hb_time_uptime_us();
            busy += end - t;
            if (a.playing) {
                /* Time inside the refill gate, including any preemption.
                 * Keep sub-ms work until the (infrequent) report. */
                heap.busy_us += end - t;
                heap.passes++;
            }
            if (end - start >= 5000000u) {
                if (a.playing) {
                    ra_refill_log("RAWORK", ticks, (uint32_t)a.pos_ms);
                    ra_refill_log("RABUSY", busy, end - start);
                }
                start = end;
                ticks = busy = 0;
            }
            in_pump = 0;
            leave();
        }
        sleep_us(delay);
    }
    return NULL;
}

/* Controls can wait for one refill. Yield the core while waiting. */
static int control(void)
{
    while (!enter()) {
        if (stopping()) return 0;
        sleep_us(1000);
    }
    if (stopping()) { leave(); return 0; }
    drain();
    return 1;
}

static int finish(int result)
{
    ra_audio_get_state(&last);
    publish_power(last.playing);
    leave();
    return result;
}

int ra_refill_open(const char *root, const ra_stream_info_t *info)
{
    if (!control()) return 0;
    owned_media = 0;
    memset(&heap, 0, sizeof heap);
    heap.next_sample = 10000u;
    int ok = ra_audio_open(root, info);
    if (ok && !thread) {
        int started = spawn(pump);
        hb_trace_log("RATHREAD", started, thread);
    }
    return finish(ok);
}

void ra_refill_close(void)
{
    if (!control()) return;
    owned_media = 0;
    ra_audio_close();
    heap.active = 0;
    finish(1);
}

int ra_refill_start_at(int32_t ms)
{
    if (!control()) return 0;
    owned_media = media_claimed();
    return finish(ra_audio_start_at(ms));
}

int ra_refill_seek(int32_t ms)
{
    if (!control()) return 0;
    return finish(ra_audio_seek(ms));
}

int ra_refill_pause(void)
{
    if (!control()) return 0;
    heap.active = 0;
    return finish(ra_audio_pause());
}

int ra_refill_set_speed(unsigned percent)
{
    if (!control()) return 0;
    return finish(ra_audio_set_speed(percent));
}

int ra_refill_get_state(ra_audio_state_t *out)
{
    int fresh = 0;
    if (enter()) {
        if (!stopping()) {
            ra_audio_get_state(&last);
            fresh = 1;
        }
        leave();
    }
    *out = last;
    return fresh;
}

void ra_refill_frame(void)
{
    if (!enter()) return;
    if (!stopping()) {
        drain();
        if (!thread) {
            ra_audio_tick();
            ra_audio_get_state(&last);
            publish_power(last.playing);
            sample_heap(last.playing);
        }
    }
    leave();
}

void ra_refill_checkpoint(void)
{
    if (!last.playing) return;
    if (!thread) {
        ra_refill_frame();
        return;
    }
    /* A single 1 ms yield can preempt a just-started decode. Let the
     * worker finish its tick, but never wait indefinitely on storage. */
    for (unsigned i = 0; i < 34; ++i) {
        sleep_us(1000);
        if (!__atomic_load_n(&gate, __ATOMIC_ACQUIRE)) break;
    }
}

int ra_refill_try_hold(void)
{
    if (!enter()) return 0;
    if (stopping()) { leave(); return 0; }
    return 1;
}

void ra_refill_release(void)
{
    leave();
}

int ra_refill_shutdown(void)
{
    __atomic_store_n(&quitting, 1, __ATOMIC_RELEASE);
    /* Serialize against open publishing the thread handle. New commands
     * are excluded by quitting, including on a retry after APPBUSY. */
    if (!enter()) return 0;
    leave();
    if (thread) {
        /* A late exit is safe. APPBUSY keeps the image alive for retry. */
        for (int i = 0; i < 60; ++i) {
            if (returned()) {
                hb_trace_log("RAJOIN", thread, i);
                thread = 0;
                break;
            }
            sleep_us(1000);
        }
        if (thread) return 0;
    }
    if (!enter()) return 0;
    drain();
    publish_power(0);
    leave();
    return 1;
}
