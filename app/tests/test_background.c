/* Real SDK call wrappers with a controllable single-owner service. */
#include "ra_background.h"
#include "ra_refill.h"
#include "ra_keys.h"
#include "hb_background.h"
#include "hb_position.h"
#include "hb_resume.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static hb_shared_t shared;
hb_shared_t *hb_shared = &shared;
static package_t book;
static char root[] = "/Data/ReadAlong/books/lantern";
static uint32_t track, owner;
static hb_audio_state_t voice;
static int local, held, unavailable, cached, local_fail;
static unsigned opens, seeks, starts, pauses, closes, jack, saves, published;
static int32_t saved;
static char edition[65];
static uint32_t wall_ms, pmu, first_pmu, latest_pmu, start_ms, elapsed_ms;
static unsigned pmu_reads, times, readings;

#ifdef HB_BG_MAX_CUES
static chapter_load_t scratch;
static hb_bg_cue_t mapped[512];
static int map_count, map_calls, reject_map, allocations, limit = -1;
static uint32_t largest = 4u << 20;
uint32_t hb_os_heap_largest(void) { return largest; }
uint32_t hb_time_uptime_us(void) { return wall_ms * 1000u; }
void *hb_os_alloc(uint32_t n)
{
    if (limit == 0) return NULL;
    if (limit > 0) --limit;
    ++allocations;
    return malloc(n);
}
void hb_os_free(void *p) { assert(p && allocations > 0); --allocations; free(p); }
#endif

uint32_t hb_time_uptime_ms(void) { return wall_ms; }
uint32_t ra_refill_battery_sample(void) { ++pmu_reads; return pmu; }

void hb_trace_log(const char *tag, uint32_t a, uint32_t b)
{
    if (!strcmp(tag, "P8BTIME")) {
        assert(times == readings);
        start_ms = a; elapsed_ms = b; ++times;
    } else if (!strcmp(tag, "P8BATT")) {
        assert(times == readings + 1);
        first_pmu = a; latest_pmu = b; ++readings;
    }
}

int ra_refill_open(const char *path, const ra_stream_info_t *stream)
{
    assert(!owner && !local && !strcmp(root, path) && stream == &book.files[0].stream);
    local = !local_fail;
    return local;
}
void ra_refill_close(void) { assert(local); local = 0; }
int ra_refill_seek(int32_t ms) { assert(local); held = ms; return 1; }
int ra_refill_start_at(int32_t ms) { assert(local && ms == held); return 1; }
int ra_refill_pause(void) { assert(local); return 1; }
int ra_refill_get_state(ra_audio_state_t *out)
{
    assert(local);
    *out = (ra_audio_state_t){.audio_ok = 1, .pos_ms = held, .paused = 1, .speed_pct = 200};
    return 1;
}

static int background(hb_bg_message_t *m)
{
    assert(!local);
    if (m->op != HB_BG_STATUS && m->op != HB_BG_OPEN)
        assert(owner == RA_KEYS_APP_ID && track == m->track);
    switch (m->op) {
    case HB_BG_OPEN:
        assert(!owner && !strcmp(m->root, root));
        assert(!memcmp(m->stream, &book.files[0].stream, sizeof *m->stream));
        if (unavailable) return 0;
        owner = shared.foreground;
        track = m->track;
        voice = (hb_audio_state_t){.audio_ok = 1, .paused = 1, .duration_ms = 48692};
        ++opens;
        break;
    case HB_BG_JACK: assert(m->ms == 1); ++jack; break;
#ifdef HB_BG_MAX_CUES
    case HB_BG_CUES:
        ++map_calls;
        if (reject_map) return 0;
        assert(!voice.playing && m->ms > 0 && m->ms <= 512);
        map_count = m->ms;
        memcpy(mapped, m->root, (unsigned)map_count * sizeof *mapped);
        break;
#endif
    case HB_BG_STATUS: break;
    case HB_BG_SEEK: voice.pos_ms = m->ms; ++seeks; break;
    case HB_BG_PLAY: voice.playing = 1; voice.paused = 0; ++starts; break;
    case HB_BG_PAUSE: voice.playing = 0; voice.paused = 1; ++pauses; break;
    case HB_BG_CLOSE: track = owner = 0; ++closes; break;
    default: assert(0);
    }
    m->owner = owner;
    m->track = track;
    m->state = voice;
    return m->op != HB_BG_STATUS || !cached;
}

static int directory(uint32_t id, void *msg, uint32_t bytes)
{
    if (id == HB_POSITION_V1) {
        hb_position_t *p = msg;
        assert(bytes == sizeof *p && p->op == HB_POSITION_SAVE);
        assert(p->track == ra_recording_id(&book) && p->ms == voice.pos_ms);
        ++published;
        return 1;
    }
    hb_resume_t *m = msg;
    assert(id == HB_RESUME_V1 && bytes == sizeof *m && m->duration_ms == 48692);
    assert(!strcmp(m->book, "lantern") && !strcmp(m->edition, book.files[0].sha256));
    if (m->op == HB_RESUME_LOAD) {
        if (!saves || strcmp(edition, m->edition)) return 0;
        m->ms = saved;
    } else {
        assert(m->op == HB_RESUME_SAVE);
        strcpy(edition, m->edition);
        saved = m->ms;
        ++saves;
    }
    m->seq = saves;
    return 1;
}

static int open_book(ra_open_source_t source, unsigned speed, int32_t ms)
{
    return ra_playback_open(&book, root, &book.files[0], source, speed, ms);
}

static void check_local(unsigned speed)
{
    ra_audio_state_t a;
    assert(open_book(RA_OPEN_LOCAL, speed, 111) && local && !ra_playback_background());
    assert(ra_playback_play(111) && ra_playback_seek(222) && ra_playback_pause());
    assert(ra_playback_state(&a) && a.pos_ms == 222 && a.speed_pct == 200);
    ra_playback_close();
}

#ifdef HB_BG_MAX_CUES
static const char *second;
static int read_cues(const char *path, char *buf, int size)
{
    if (!strcmp(path, "first"))
        return snprintf(buf, size, "# header\r\n\nx\t0\t50\ttext\r\n"
                        "-\t50\t60\tgap\n-\t60\t80\tunmatched\nx\t80\t100\ttext\n");
    assert(!strcmp(path, "second"));
    if (!second) return -1;
    if (!strcmp(second, "many")) {
        int used = 0;
        for (int i = 100; i < 400; ++i)
            used += snprintf(buf + used, size - used, "y\t%d\t%d\ttext\n", i, i + 1);
        return used;
    }
    return snprintf(buf, size, "%s", second);
}

static void check_map(void)
{
    book.chapter_count = 2;
    book.chapters[0].cues = "first";
    book.chapters[0].end_ms = 100;
    book.chapters[1] = (chapter_meta_t){.cues = "second", .start_ms = 100, .end_ms = 48692};
    const char *bad[] = {NULL, "", "unknown", "y\t100\t100\ttext", "y\t99\t120\ttext",
                         "y\t100\t48693\ttext", "y\t100\t101\tsong", "-\t100\t120\ttext",
                         "y\t100\t112\ttext\ny\t110\t120\ttext"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        second = bad[i];
        assert(!ra_playback_publish_cues(&book, read_cues, &scratch));
        assert(!map_calls && !allocations);
    }
    second = "many";
    largest = 1024;
    assert(!ra_playback_publish_cues(&book, read_cues, &scratch));
    largest = 4u << 20;
    limit = 1; /* Fail growth after allocating the first 256 entries. */
    assert(!ra_playback_publish_cues(&book, read_cues, &scratch));
    assert(!allocations && !map_calls);
    limit = -1;
    reject_map = 1; /* Old service. Keep playback usable. */
    assert(!ra_playback_publish_cues(&book, read_cues, &scratch));
    assert(!allocations && map_calls == 1 && !map_count);
    reject_map = 0;
    assert(ra_playback_publish_cues(&book, read_cues, &scratch));
    assert(!allocations && map_calls == 2 && map_count == 302);
    assert(mapped[0].start_ms == 0 && mapped[0].end_ms == 50);
    assert(mapped[1].start_ms == 80 && mapped[1].end_ms == 100);
    for (unsigned i = 2; i < 302; ++i)
        assert(mapped[i].start_ms == 98 + i && mapped[i].end_ms == 99 + i);
    book.chapter_count = 1;
}
#endif

int main(void)
{
    strcpy(book.book_id, "lantern");
    book.file_count = book.chapter_count = 1;
    book.chapters[0].audio_id = "main";
    audio_file_t *file = &book.files[0];
    strcpy(file->id, "main");
    file->stream.present = 1;
    file->stream.duration_ms = 48692;
    memset(file->sha256, 'a', 64);
    shared.foreground = RA_KEYS_APP_ID;
    shared.services = HB_SERVICE_AUDIO | HB_SERVICE_DIRECTORY;
    shared.background = background;
    shared.service = directory;
    int32_t ms = 301;
    /* Old runtime, missing service, unsupported rates and figure I/O. */
    check_local(100);
    shared.platform = HB_PLATFORM;
    unavailable = 1; check_local(100); unavailable = 0;
    check_local(50); check_local(200);
    book.chapters[0].figs = "a.figs"; check_local(100); book.chapters[0].figs = "";
    book.chapters[0].inline_count = 1; check_local(100); book.chapters[0].inline_count = 0;
    file->sha256[0] = 0; check_local(100); file->sha256[0] = 'a';
    book.file_count = 2; check_local(100); book.file_count = 1;
    assert(!opens && !ra_live_recording());
    assert(ra_playback_lookup(&book, &ms) == RA_OPEN_LOCAL && ms == 301);
    assert(open_book(RA_OPEN_LOCAL, 100, ms) && ra_playback_background());
    assert(track && track == ra_recording_id(&book) && opens == 1 && jack == 1 && seeks == 1);
#ifdef HB_BG_MAX_CUES
    check_map();
#endif
    assert(ra_playback_play(ms) && starts == 1 && seeks == 1);
    assert(!ra_playback_local_when_held(&book, root) && !local && !closes);
    voice.pos_ms = 5000;
    ra_audio_state_t a;
    assert(ra_playback_state(&a) && a.speed_pct == 100 && a.playing);
    ra_playback_save(&book, &a);
    assert(saves == 1 && published == 1 && saved == 5000);

    /* Home leaves the owner, worker and held data alone. No implicit
     * seek or PLAY on re-entry. A cached poll never becomes an anchor. */
    voice.pos_ms = 34920;
    cached = 1;
    assert(!ra_playback_state(&a) && !ra_playback_play(301));
    assert(ra_playback_lookup(&book, &ms) == RA_OPEN_RETRY && ms == 301);
    cached = 0;
    assert(ra_live_recording() == track);
    assert(ra_playback_lookup(&book, &ms) == RA_OPEN_LIVE && ms == 34920);
    assert(open_book(RA_OPEN_LIVE, 100, ms));
    assert(opens == 1 && starts == 1 && seeks == 1 && !pauses && !closes);
    assert(ra_playback_seek(35400) && ra_playback_pause());
    assert(ra_playback_state(&a) && a.paused && a.pos_ms == 35400);
    ra_playback_save(&book, &a);
    ra_playback_close();
    assert(!owner && closes == 1);
    assert(ra_playback_lookup(&book, &ms) == RA_OPEN_SAVED && ms == 35400);
    assert(open_book(RA_OPEN_SAVED, 100, ms) && voice.paused && voice.pos_ms == ms);
    assert(starts == 1 && published == 2 && saves == 2);
    local_fail = 1;
    assert(!ra_playback_local_when_held(&book, root) && voice.paused && voice.pos_ms == ms);
    local_fail = 0;
    assert(ra_playback_local_when_held(&book, root) && local && !owner && held == ms);
    ra_playback_close();
    file->sha256[0] = 'b';
    assert(ra_playback_lookup(&book, &ms) == RA_OPEN_LOCAL);

    /* An ownership change between lookup and open, or during playback,
     * must not steal, seek, stop or replace the other stream. */
    owner = 42; track = ra_recording_id(&book);
    assert(!ra_live_recording() && ra_playback_lookup(&book, &ms) == RA_OPEN_BUSY);
    assert(!open_book(RA_OPEN_LOCAL, 100, 0) && !open_book(RA_OPEN_LIVE, 100, 0));
    owner = RA_KEYS_APP_ID;
    assert(open_book(RA_OPEN_LIVE, 100, 0));
    ++track;
    assert(!ra_playback_state(&a) && !a.audio_ok && !ra_playback_pause());
    assert(!ra_playback_seek(22) && !ra_playback_play(0));
    ra_playback_close();
    assert(owner && !local && opens == 3 && closes == 3);
    /* Use only foreground checkpoints, including across the uptime wrap.
     * A reattachment and a restart after pause each need a new baseline. */
    owner = 0;
    assert(open_book(RA_OPEN_LOCAL, 100, 0) && ra_playback_play(0));
    assert(ra_playback_state(&a) && a.playing);
    unsigned before = readings;
    wall_ms = UINT32_MAX - 10000;
    pmu = (4100u << 16) | (14u << 8);
    ra_playback_save(&book, &a);
    assert(readings == before + 1 && start_ms == wall_ms && !elapsed_ms);
    assert(first_pmu == pmu && latest_pmu == pmu);
    wall_ms += 29999;
    pmu = (4080u << 16) | (13u << 8);
    ra_playback_save(&book, &a);
    assert(pmu_reads == readings && readings == before + 1);
    ++wall_ms;
    ra_playback_save(&book, &a);
    assert(elapsed_ms == 30000 && first_pmu != pmu && latest_pmu == pmu);
    assert(open_book(RA_OPEN_LIVE, 100, 0));
    ra_playback_save(&book, &a);
    assert(!elapsed_ms && start_ms == wall_ms && first_pmu == pmu);
    wall_ms += 100;
    assert(ra_playback_pause() && ra_playback_state(&a));
    ra_playback_save(&book, &a);
    ra_playback_save(&book, &a);
    assert(readings == before + 4 && elapsed_ms == 100);
    wall_ms += 5000;
    assert(ra_playback_play(0) && ra_playback_state(&a));
    ra_playback_save(&book, &a);
    assert(readings == before + 5 && !elapsed_ms && start_ms == wall_ms);
    ra_playback_close();
    puts("P8 owner, service fallback, live attach, pause, checkpoint and cold restore passed");
}
