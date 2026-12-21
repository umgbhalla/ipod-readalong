/* Two real threads. No frames are pumped during the simulated UI stall. */
#define _POSIX_C_SOURCE 200809L
#define RA_REFILL_HOST
#define HB_SERVICE_AUDIO_POWER 8u
#include "ra_refill.c"

static ra_audio_state_t engine;
static hb_shared_t shared;
hb_shared_t *hb_shared = &shared;
static atomic_int holding, stall, hits, stopped;
static atomic_int power, powered_ticks, end_on_tick;
int hb_audio_power(int playing)
{
    assert(__atomic_load_n(&gate, __ATOMIC_RELAXED));
    if (playing) atomic_fetch_add(&powered_ticks, 1);
    atomic_store(&power, playing);
    return 1;
}
static int flushed;
static uint32_t us;
static uint32_t largest = 1024u * 1024u;
static uint32_t voltage = 4100, level = 14, charger;
static uint32_t initial_battery, latest_battery, busy_ms, passes;
static int checking_overflow;
static unsigned periodic, critical, omitted;
uint32_t hb_battery_voltage_mv(void) { return voltage; }
uint32_t hb_battery_level_0_to_15(void) { return level; }
uint32_t hb_battery_charger_state(void) { return charger; }
uint32_t hb_os_heap_free(void) { return 2u * 1024u * 1024u; }
uint32_t hb_os_heap_largest(void) { return largest; }
uint32_t hb_time_uptime_us(void) { return us; }
void hb_trace_log(const char *tag, uint32_t a, uint32_t b)
{
    assert(pthread_equal(pthread_self(), ui));
    if (checking_overflow) {
        static const char *const order[] = {"RAHWERR", "RADEC", "RAERR", "RAEND", "RASTOP", "RAUND"};
        if (!strcmp(tag, "RAPERF")) { assert(a == periodic++); return; }
        if (!strcmp(tag, "RALOST")) { omitted = a; return; }
        assert(critical < sizeof order / sizeof order[0] && !strcmp(tag, order[critical]));
        if (!strcmp(tag, "RAUND")) assert(a == 9 && b == 3u << 16);
        ++critical;
        return;
    }
    if (!strcmp(tag, "RATEST")) flushed++;
    if (!strcmp(tag, "RABATT")) { initial_battery = a; latest_battery = b; }
    if (!strcmp(tag, "RACUM")) { busy_ms = a; passes = b; }
}
int ra_audio_open(const char *root, const ra_stream_info_t *info)
{
    (void)root; (void)info;
    engine.audio_ok = 1;
    return 1;
}
void ra_audio_tick(void)
{
    assert(pthread_equal(pthread_self(), ui) == fail_spawn);
    if (!engine.playing) return;
    atomic_store(&holding, 1);
    while (atomic_load(&stall)) sleep_us(1000);
    engine.pos_ms += 20;
    if (atomic_exchange(&end_on_tick, 0)) engine.playing = 0;
    us += 555;  /* sub-ms work must survive aggregation */
    ra_refill_log("RATEST", 1, 2);
    atomic_fetch_add(&hits, 1);
    atomic_store(&holding, 0);
}
int ra_audio_start_at(int32_t ms)
{
    engine.playing = 1;
    engine.pos_ms = ms;
    return 1;
}
int ra_audio_pause(void) { engine.playing = 0; return 1; }
int ra_audio_set_speed(unsigned percent)
{
    assert(!atomic_load(&holding));
    if (percent != 50 && percent != 100 && percent != 200) return 0;
    engine.speed_pct = percent;
    return 1;
}
void ra_audio_stop(void)
{
    assert(!pthread_equal(pthread_self(), ui));
    engine.playing = 0;
    atomic_fetch_add(&stopped, 1);
}
int ra_audio_seek(int32_t ms) { engine.pos_ms = ms; return 1; }
void ra_audio_get_state(ra_audio_state_t *a) { *a = engine; }
uint32_t ra_audio_refill_delay_us(void) { return engine.playing ? 45000 : 50000; }
void ra_audio_close(void) { memset(&engine, 0, sizeof engine); }

int main(int argc, char **argv)
{
    (void)argv;
    fail_spawn = argc > 1;
    ui = pthread_self();
    /* Defer more than a dark interval before the UI next runs. A repeat
     * should replace only its own earlier overflow record. */
    checking_overflow = in_pump = 1;
    for (unsigned i = 0; i < LOG_CAP + 4096; ++i) ra_refill_log("RAPERF", i, 0);
    ra_refill_log("RAUND", 1, 0);
    ra_refill_log("RAHWERR", 2, 0);
    ra_refill_log("RADEC", 3, 0);
    ra_refill_log("RAERR", 4, 0);
    ra_refill_log("RAEND", 5, 0);
    ra_refill_log("RASTOP", 6, 0);
    ra_refill_log("RAUND", 9, 3u << 16);
    assert(!periodic && !critical && !omitted);
    in_pump = 0;
    drain();
    drain();
    assert(periodic == LOG_CAP && critical == 6 && omitted == 4097);
    checking_overflow = 0;
    us = UINT32_MAX - 500;
    uint32_t prev = ra_refill_ms();
    us += 3000;
    assert(ra_refill_ms() - prev == 3);
    /* An isolated two-hour heap series, including the 32-bit us wrap. */
    heap.next_sample = 10000;
    for (unsigned t = 0; t <= 7200; ++t) {
        largest = (t == 1200) ? 500000u : 1000000u;
        if (t == 1200) { voltage = 3970; level = 11; charger = 5; }
        sample_heap(1);
        us += 1000000u;
    }
    assert(heap.first == 1000000 && heap.low == 500000 && heap.high == 1000000);
    assert(heap.playing_ms == 7200000 && heap.report);
    sample_heap(0);
    us += 120000000;
    sample_heap(1);
    assert(heap.playing_ms == 7200000);
    assert(ra_refill_open("book", NULL));
    assert(initial_battery == ((4100u << 16) | (14u << 8)));
    assert(latest_battery == ((3970u << 16) | (11u << 8) | 5u));
    assert(!heap.first_battery && !heap.busy_us && !heap.passes);
    level = 16;
    assert(!ra_refill_battery_sample());
    level = 11;
    assert(ra_refill_set_speed(200));
    assert(!ra_refill_set_speed(0));
    assert(ra_refill_start_at(500));
    assert(atomic_load(&power));
    if (fail_spawn) {
        ra_refill_frame();
        assert(atomic_load(&hits) == 1 && flushed == 1);
        ra_refill_checkpoint();
        assert(atomic_load(&hits) == 2 && flushed == 2);
        assert(ra_refill_pause());
        assert(!atomic_load(&power) && atomic_load(&powered_ticks) >= 3);
        ra_refill_checkpoint();
        assert(atomic_load(&hits) == 2);
        assert(!heap.passes && !heap.busy_us);
        assert(ra_refill_start_at(800) && atomic_load(&power));
        atomic_store(&end_on_tick, 1);
        ra_refill_frame();
        assert(!atomic_load(&power));
        ra_refill_close();
        assert(ra_refill_shutdown());
        assert(!atomic_load(&detached));
        return 0;
    }
    for (int i = 0; i < 1000 && atomic_load(&hits) < 8; ++i) sleep_us(1000);
    assert(atomic_load(&hits) >= 8 && !flushed);
    ra_refill_frame();
    assert(ra_refill_pause());
    assert(!atomic_load(&power) && atomic_load(&powered_ticks) >= 9);
    assert(atomic_load(&hits) == flushed);
    while (!ra_refill_try_hold()) sleep_us(1000);
    assert(heap.passes == (uint32_t)flushed && heap.busy_us == 555u * heap.passes);
    heap.report = 1;
    ra_refill_release();
    assert(ra_refill_seek(1234));
    assert(passes == (uint32_t)flushed && busy_ms == (555u * passes) / 1000u);
    ra_audio_state_t a;
    /* A pump can hold the gate for one empty tick just after the seek. */
    while (!ra_refill_get_state(&a)) sleep_us(1000);
    assert(!a.playing && a.pos_ms == 1234 && a.speed_pct == 200);
    ra_refill_close();
    /* A hidden panel leaves the claim set. Home removes the claim and
     * stops frames before the next app requests prepare_unload. */
    shared.ra_media.magic = HB_RA_MEDIA_MAGIC;
    for (uint32_t claim = 1; claim <= 2; ++claim) {
        __atomic_store_n(&shared.ra_media.claim, claim, __ATOMIC_RELEASE);
        assert(ra_refill_open("dark", NULL) && ra_refill_start_at(0));
        int before = atomic_load(&hits);
        for (int i = 0; i < 500 && atomic_load(&hits) < before+3; ++i) sleep_us(1000);
        assert(atomic_load(&hits) >= before+3);
        assert(atomic_load(&stopped) == (int)claim-1);
        __atomic_store_n(&shared.ra_media.claim, 0, __ATOMIC_RELEASE);
        for (int i = 0; i < 500 && atomic_load(&stopped) != (int)claim; ++i) sleep_us(1000);
        assert(atomic_load(&stopped) == (int)claim);
        while (!ra_refill_get_state(&a)) sleep_us(1000);
        assert(!a.playing && !atomic_load(&power));
        ra_refill_close();
    }
    assert(ra_refill_open("next", NULL));
    atomic_store(&stall, 1);
    assert(ra_refill_start_at(600));
    while (!atomic_load(&holding)) sleep_us(1000);
    ra_refill_frame();
    /* A sleeping decoder cannot trap a layout pass inside the gate. */
    ra_refill_checkpoint();
    assert(atomic_load(&holding));
    assert(!ra_refill_get_state(&a));
    assert(a.playing && a.pos_ms == 600);
    assert(!ra_refill_shutdown());
    assert(!atomic_load(&detached));
    atomic_store(&stall, 0);
    while (!atomic_load(&task_returned)) sleep_us(1000);
    assert(ra_refill_shutdown());
    assert(!atomic_load(&power));
    assert(atomic_load(&detached) && atomic_load(&hits) == flushed);
    assert(ra_refill_shutdown());
    assert(!ra_refill_start_at(0));
    return 0;
}
