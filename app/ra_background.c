/* P8 is optional at both build and run time. Do not start a second
 * player on top of an existing service, including another app's stream. */
#include "ra_background.h"
#include "ra_refill.h"
#include "hb_sdk.h"
#include "hb_shared.h"
#include <string.h>

#ifdef HB_SERVICE_DIRECTORY
#include "hb_background.h"
#ifdef HB_BG_MAX_CUES
#include "hb_heap.h"
#endif
#include "hb_position.h"
#include "hb_resume.h"
#include "ra_keys.h"

static uint32_t active_track;

/* The service reports its own heap, but only the foreground can read the
 * PMU here. Sample on existing position saves. Repeat the first reading
 * for a short trace ring and start over on each attachment or resume. */
static struct {
    uint32_t start_ms, last_ms, first;
    int playing;
} battery;

static void sample_service_battery(int playing)
{
    if (!playing && !battery.playing) return;
    uint32_t now = hb_time_uptime_ms();
    if (battery.playing && playing && now - battery.last_ms < 30000u) return;
    uint32_t sample = ra_refill_battery_sample();
    if (!battery.playing) {
        battery.start_ms = now;
        battery.first = sample;
    }
    if (!battery.playing || now != battery.last_ms) {
        hb_trace_log("P8BTIME", battery.start_ms, now - battery.start_ms);
        hb_trace_log("P8BATT", battery.first, sample);
    }
    battery.last_ms = now;
    battery.playing = playing;
}

static int platform(void)
{
    return hb_shared && hb_shared->platform == HB_PLATFORM &&
           hb_shared->foreground == RA_KEYS_APP_ID;
}

/* Same boot-local handle as the platform pilot. The disk service
 * separately verifies the complete book ID and recording digest. */
uint32_t ra_recording_id(const package_t *pkg)
{
    if (pkg->file_count != 1 || !pkg->book_id[0] || !pkg->files[0].stream.present ||
        !pkg->files[0].sha256[0]) return 0;
    uint32_t hash = 2166136261u;
    const char *keys[] = {pkg->book_id, pkg->files[0].sha256};
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned char *s = (const unsigned char *)keys[i];
        do { hash = (hash ^ *s) * 16777619u; } while (*s++);
    }
    return hash ? hash : 1;
}

uint32_t ra_live_recording(void)
{
    if (!platform()) return 0;
    hb_bg_message_t m = {.op = HB_BG_STATUS};
    hb_background(&m);
    return m.owner == RA_KEYS_APP_ID ? m.track : 0;
}

static int can_delegate(const package_t *pkg)
{
    /* Both image readers use the local refill gate for their 8 KiB reads.
     * A service worker cannot see that gate. */
    for (int i = 0; i < pkg->chapter_count; ++i) {
        const chapter_meta_t *c = &pkg->chapters[i];
        if (c->inline_count || (c->figs && c->figs[0]) ||
            strcmp(c->audio_id, pkg->files[0].id)) return 0;
    }
    return 1;
}

ra_open_source_t ra_playback_lookup(const package_t *pkg, int32_t *ms)
{
    if (!platform()) return RA_OPEN_LOCAL;
    uint32_t track = ra_recording_id(pkg);
    hb_bg_message_t m = {.op = HB_BG_STATUS};
    int fresh = hb_background(&m);
    if (m.owner) {
        if (!track || m.owner != RA_KEYS_APP_ID || m.track != track || !can_delegate(pkg))
            return RA_OPEN_BUSY;
        if (!fresh) return RA_OPEN_RETRY;
        if (!m.state.audio_ok) return RA_OPEN_BUSY;
        *ms = m.state.pos_ms;
        return RA_OPEN_LIVE;
    }
    if (track) {
        const audio_file_t *file = &pkg->files[0];
        hb_resume_t mark = {.op = HB_RESUME_LOAD, .book = pkg->book_id,
                            .edition = file->sha256, .duration_ms = file->stream.duration_ms};
        if (hb_resume(&mark)) {
            *ms = mark.ms;
            hb_trace_log("P8LOAD", mark.ms, mark.seq);
            return RA_OPEN_SAVED;
        }
    }
    return RA_OPEN_LOCAL;
}

static int owns(const hb_bg_message_t *m)
{
    return active_track && m->owner == RA_KEYS_APP_ID && m->track == active_track;
}

static int command(uint32_t op, int32_t ms)
{
    if (!platform()) return 0;
    hb_bg_message_t m = {.op = HB_BG_STATUS};
    hb_background(&m);
    if (!owns(&m)) return 0;
    m.op = op;
    m.ms = ms;
    return hb_background(&m);
}

int ra_playback_background(void)
{
    return active_track != 0;
}

int ra_playback_state(ra_audio_state_t *out)
{
    if (!active_track) return ra_refill_get_state(out);
    hb_bg_message_t m = {.op = HB_BG_STATUS};
    int fresh = platform() && hb_background(&m);
    if (!owns(&m)) {
        memset(out, 0, sizeof *out);
        return 0;
    }
    *out = (ra_audio_state_t){
        .audio_ok = m.state.audio_ok, .playing = m.state.playing,
        .paused = m.state.paused, .ended = m.state.ended,
        .pos_ms = m.state.pos_ms, .duration_ms = m.state.duration_ms, .speed_pct = 100
    };
    return fresh;
}

int ra_playback_play(int32_t ms)
{
    if (!active_track) return ra_refill_start_at(ms);
    ra_audio_state_t a;
    if (!ra_playback_state(&a)) return 0;
    /* PLAY alone resumes at the exact held frame, including a fraction
     * of a millisecond. Only seek for an actual reposition or replay. */
    return ((!a.ended && a.pos_ms == ms) || command(HB_BG_SEEK, ms)) &&
           command(HB_BG_PLAY, 0);
}

int ra_playback_seek(int32_t ms)
{
    return active_track ? command(HB_BG_SEEK, ms) : ra_refill_seek(ms);
}

int ra_playback_pause(void)
{
    return active_track ? command(HB_BG_PAUSE, 0) : ra_refill_pause();
}

int ra_playback_local_when_held(const package_t *pkg, const char *root)
{
    if (!active_track) return 1;
    ra_audio_state_t a;
    if (active_track != ra_recording_id(pkg) || !ra_playback_state(&a) ||
        !a.audio_ok || a.playing || !command(HB_BG_CLOSE, 0)) return 0;
    active_track = 0;
    const audio_file_t *file = &pkg->files[0];
    if (ra_refill_open(root, &file->stream)) {
        if (ra_refill_seek(a.pos_ms)) {
            hb_trace_log("P8LOCAL", (uint32_t)a.pos_ms, 1);
            return 1;
        }
        ra_refill_close();
    }
    /* Local memory may be tight. Restore the held position on the
     * service if possible, leaving the old speed selected. */
    int restored = ra_playback_open(pkg, root, file, RA_OPEN_SAVED, 100, a.pos_ms);
    hb_trace_log("P8REST", (uint32_t)a.pos_ms, (uint32_t)restored);
    return 0;
}

void ra_playback_close(void)
{
    if (active_track) command(HB_BG_CLOSE, 0);
    else ra_refill_close();
    active_track = 0;
}

void ra_playback_save(const package_t *pkg, const ra_audio_state_t *fresh)
{
    if (!platform() || !fresh->audio_ok) return;
    uint32_t track = ra_recording_id(pkg);
    if (!track || (active_track && track != active_track)) return;
    if (active_track) sample_service_battery(fresh->playing);
    hb_position_t pos = {.op = HB_POSITION_SAVE, .ms = fresh->pos_ms, .track = track};
    hb_position(&pos);
    hb_resume_t save = {.op = HB_RESUME_SAVE, .book = pkg->book_id,
                        .edition = pkg->files[0].sha256, .duration_ms = fresh->duration_ms,
                        .ms = fresh->pos_ms};
    if (hb_resume(&save)) hb_trace_log("P8SAVE", save.ms, save.seq);
}

/* Return -1 if opening a local decoder would steal a live stream. */
static int try_service(const package_t *pkg, const char *root, const audio_file_t *file,
                       ra_open_source_t source, unsigned speed)
{
    if (!platform()) return source == RA_OPEN_LIVE ? -1 : 0;
    uint32_t track = ra_recording_id(pkg);
    hb_bg_message_t m = {.op = HB_BG_STATUS};
    hb_background(&m);
    if (source == RA_OPEN_LIVE) {
        if (!track || m.owner != RA_KEYS_APP_ID || m.track != track) return -1;
        active_track = track;
        return 1;
    }
    if (m.owner) return -1;
    if (!track || speed != 100 || !can_delegate(pkg)) return 0;
    hb_audio_mp3_t info;
    _Static_assert(sizeof info == sizeof file->stream, "P8 MP3 layout changed");
    memcpy(&info, &file->stream, sizeof info);
    m = (hb_bg_message_t){.op = HB_BG_OPEN, .track = track, .root = root, .stream = &info};
    if (!hb_background(&m)) {
        m = (hb_bg_message_t){.op = HB_BG_STATUS};
        hb_background(&m);
        return m.owner ? -1 : 0;
    }
    if (m.owner != RA_KEYS_APP_ID || m.track != track) return -1;
    active_track = track;
    hb_trace_log("P8OPEN", track, command(HB_BG_JACK, 1));
    return 1;
}
#else
/* The original NanoApps SDK has no appended service directory. */
uint32_t ra_recording_id(const package_t *pkg) { (void)pkg; return 0; }
uint32_t ra_live_recording(void) { return 0; }
int ra_playback_background(void) { return 0; }
ra_open_source_t ra_playback_lookup(const package_t *pkg, int32_t *ms)
{ (void)pkg; (void)ms; return RA_OPEN_LOCAL; }
void ra_playback_save(const package_t *pkg, const ra_audio_state_t *a) { (void)pkg; (void)a; }
int ra_playback_state(ra_audio_state_t *a) { return ra_refill_get_state(a); }
int ra_playback_play(int32_t ms) { return ra_refill_start_at(ms); }
int ra_playback_seek(int32_t ms) { return ra_refill_seek(ms); }
int ra_playback_pause(void) { return ra_refill_pause(); }
int ra_playback_local_when_held(const package_t *pkg, const char *root)
{ (void)pkg; (void)root; return 1; }
void ra_playback_close(void) { ra_refill_close(); }
#endif

#ifdef HB_BG_MAX_CUES
/* Keep only the times of spoken occurrences, including repeated text.
 * Leave room for the daemon's copy. No heap or file work during playback. */
static int grow_cues(hb_bg_cue_t **rows, uint32_t *capacity)
{
    if (*capacity >= HB_BG_MAX_CUES) return 0;
    uint32_t next = *capacity ? *capacity * 2u : 256u;
    if (next > HB_BG_MAX_CUES) next = HB_BG_MAX_CUES;
    uint32_t bytes = next * sizeof **rows;
    if (hb_os_heap_largest() < bytes * 2u + 128u * 1024u) return 0;
    hb_bg_cue_t *p = hb_os_alloc(bytes);
    if (!p) return 0;
    if (*rows) {
        memcpy(p, *rows, *capacity * sizeof *p);
        hb_os_free(*rows);
    }
    *rows = p;
    *capacity = next;
    return 1;
}
#endif

int ra_playback_publish_cues(const package_t *pkg, chapter_read_fn read, chapter_load_t *scratch)
{
#ifdef HB_BG_MAX_CUES
    int32_t duration = pkg->files[0].stream.duration_ms;
    if (!active_track || !platform() || active_track != ra_recording_id(pkg) || duration <= 0)
        return 0;
    hb_bg_cue_t *rows = NULL;
    uint32_t started = hb_time_uptime_us(), count = 0, capacity = 0, last = 0;
    int ok = 0;
    for (int i = 0; i < pkg->chapter_count; ++i) {
        const chapter_meta_t *m = &pkg->chapters[i];
        char *p = scratch->cues;
        int n = read(m->cues, p, sizeof scratch->cues);
        if (n <= 0 || n >= (int)sizeof scratch->cues) goto done;
        p[n] = 0;
        if ((int)strlen(p) != n) goto done;
        int seen = 0;
        while (*p) {
            const char *id;
            ra_cue_t cue;
            int row = chapter_next_cue(&p, &id, &cue);
            if (row < 0) goto done;
            if (!row) continue;
            if (++seen > RA_MAX_CUES || cue.start_ms < last || cue.start_ms < m->start_ms ||
                cue.end_ms > m->end_ms || cue.end_ms > (uint32_t)duration) goto done;
            last = cue.end_ms;
            if (cue.kind != RA_CUE_TEXT) continue;
            if (!*id || !strcmp(id, "-") || strlen(id) >= RA_TEXT_ID_CAP) goto done;
            if (count == capacity && !grow_cues(&rows, &capacity)) goto done;
            rows[count++] = (hb_bg_cue_t){cue.start_ms, cue.end_ms};
        }
    }
    if (count) ok = hb_bg_set_cues(active_track, rows, count);
done:
    if (rows) hb_os_free(rows);
    hb_trace_log("P8CUES", ok ? count : 0, hb_time_uptime_us() - started);
    return ok;
#else
    (void)pkg; (void)read; (void)scratch;
    return 0;
#endif
}

int ra_playback_open(const package_t *pkg, const char *root, const audio_file_t *file,
                     ra_open_source_t source, unsigned speed, int32_t ms)
{
    if (source == RA_OPEN_BUSY || source == RA_OPEN_RETRY) return 0;
#ifdef HB_SERVICE_DIRECTORY
    int result = try_service(pkg, root, file, source, speed);
    if (result < 0) return 0;
    battery.playing = 0;
    if (source == RA_OPEN_LIVE) return 1;
    if (!result && !ra_refill_open(root, &file->stream)) return 0;
#else
    (void)pkg;
    (void)speed;
    if (!ra_refill_open(root, &file->stream)) return 0;
#endif
    if (ra_playback_seek(ms)) return 1;
    ra_playback_close();
    return 0;
}
