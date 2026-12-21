/*
 * main.c — ReadAlong macOS mock frontend entry point.
 *
 * Interactive mode opens a real LVGL/SDL2 window (240x432) and runs the
 * shared reader UI against the MOCK audio backend (in-memory media clock).
 * `--selftest` runs the scripted synthetic-click driver in selftest.c.
 */
#define _POSIX_C_SOURCE 200809L

#include "app.h"
#include "ra_ui.h"
#include "ra_inline.h"
#include "selftest.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void usage(FILE *f)
{
    fprintf(f,
        "ReadAlong macOS mock frontend (LVGL 9 + SDL2, 240x432)\n"
        "\n"
        "Usage:\n"
        "  readalong-mock --package DIR [options]\n"
        "  readalong-mock --library DIR [--state-dir DIR] [options]\n"
        "  readalong-mock DIR [options]\n"
        "  readalong-mock --selftest --package DIR [selftest options]\n"
        "\n"
        "Reader options:\n"
        "  --package DIR       ReadAlong v1 package folder (or first positional arg)\n"
        "  --library DIR       Multi-book folder containing one package folder per book\n"
        "  --state-dir DIR     Per-book state folder used with --library (default $TMPDIR)\n"
        "  --theme dark|light|classic  Start in this theme (overrides settings.cfg, not saved)\n"
        "  --state FILE        Position state file (default $TMPDIR/readalong-mock-<bookid>.pos)\n"
        "  --fresh             Ignore any saved position on launch\n"
        "  --paused            Start paused (default: MOCK clock plays on launch)\n"
        "  --autoplay          Start playing (default)\n"
        "  --wrong-audio       MOCK backend reports audio_id \"other\" (wrong-track scenario)\n"
        "  --afplay            Also play the declared audio file via afplay (best effort; MOCK clock stays authoritative)\n"
        "  --headless          No SDL window: plain LVGL display (use with --screenshot or --selftest)\n"
        "  --screenshot FILE   Render, dump the 240x432 LVGL framebuffer to a BMP file, then exit\n"
        "  --browse N          With --screenshot: turn N pages forward (negative: back) from the restored page first\n"
        "  --quiet             Suppress [readalong-mock] log lines\n"
        "\n"
        "Selftest options:\n"
        "  --selftest          Run the scripted end-to-end driver and exit 0/1\n"
        "  --window            With --selftest: use a real SDL window + real time instead of headless virtual time\n"
        "  --evidence-dir DIR  With --selftest: write step screenshots (BMP) into DIR\n"
        "  --sandbox DIR       With --selftest: directory for the scripted state files\n"
        "  --home-snapshot FILE   F11c: the Home picture behind the Library swipe (240x432 RGB565; else $RA_HOME_SNAPSHOT)\n"
        "  --figures-package DIR  With --selftest: illustrated fixture for the F2 step (default: <package>-figures)\n"
        "  --inline-package DIR   With --selftest: inline images fixture (default: <package>-inline)\n"
        "  --rich-package DIR     With --selftest: F5 rich text fixture (default: <package>-rich)\n"
        "\n"
        "Environment:\n"
        "  SDL_VIDEODRIVER=dummy SDLRENDER=software ./mock/build/readalong-mock ...  (build with make SDLRENDER=software)\n"
        "  Headless selftest and --screenshot do not need SDL video at all.\n"
        "\n"
        "Mouse/touch in the window:\n"
        "  tap sentence = seek to its narration | drag up/down = scroll the chapter | hold = bookmark\n"
        "  left-edge swipe = Library | pull down from the top = Settings | tap or pull up the state bar = drawer\n"
        "  state bar with the now-reading glyph = glide back to the voice | Space or P = play/pause (the key)\n"
        "  Close window = save position and quit\n");
}

typedef struct {
    const char *package_dir;
    const char *library_dir;
    const char *state_dir;
    const char *state_path;
    const char *screenshot;
    int browse;
    const char *evidence_dir;
    const char *sandbox_dir;
    const char *figures_package_dir;
    const char *inline_package_dir;
    const char *rich_package_dir;
    const char *home_snapshot;
    int fresh;
    int paused;
    int wrong_audio;
    int afplay;
    int headless;
    int quiet;
    int selftest;
    int window;
    int theme;
} cli_opts_t;

static int parse_cli(int argc, char **argv, cli_opts_t *o)
{
    memset(o, 0, sizeof(*o));
    for(int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if(strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage(stdout);
            return 1;
        }
        else if(strcmp(a, "--package") == 0 || strcmp(a, "-p") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->package_dir = argv[i];
        }
        else if(strcmp(a, "--library") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->library_dir = argv[i];
        }
        else if(strcmp(a, "--state-dir") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->state_dir = argv[i];
        }
        else if(strcmp(a, "--state") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->state_path = argv[i];
        }
        else if(strcmp(a, "--browse") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->browse = atoi(argv[i]);
        }
        else if(strcmp(a, "--screenshot") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->screenshot = argv[i];
        }
        else if(strcmp(a, "--evidence-dir") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->evidence_dir = argv[i];
        }
        else if(strcmp(a, "--figures-package") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->figures_package_dir = argv[i];
        }
        else if(strcmp(a, "--rich-package") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->rich_package_dir = argv[i];
        }
        else if(strcmp(a, "--inline-package") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->inline_package_dir = argv[i];
        }
        else if(strcmp(a, "--home-snapshot") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->home_snapshot = argv[i];
        }
        else if(strcmp(a, "--sandbox") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            o->sandbox_dir = argv[i];
        }
        else if(strcmp(a, "--theme") == 0) {
            if(++i >= argc) { fprintf(stderr, "missing value for %s\n", a); return -1; }
            if(strcmp(argv[i], "dark") == 0) o->theme = APP_THEME_DARK;
            else if(strcmp(argv[i], "light") == 0) o->theme = APP_THEME_LIGHT;
            else if(strcmp(argv[i], "classic") == 0) o->theme = APP_THEME_CLASSIC;
            else { fprintf(stderr, "--theme takes dark, light or classic\n"); return -1; }
        }
        else if(strcmp(a, "--fresh") == 0) o->fresh = 1;
        else if(strcmp(a, "--paused") == 0) o->paused = 1;
        else if(strcmp(a, "--autoplay") == 0) o->paused = 0;
        else if(strcmp(a, "--wrong-audio") == 0) o->wrong_audio = 1;
        else if(strcmp(a, "--afplay") == 0) o->afplay = 1;
        else if(strcmp(a, "--headless") == 0) o->headless = 1;
        else if(strcmp(a, "--quiet") == 0) o->quiet = 1;
        else if(strcmp(a, "--selftest") == 0) o->selftest = 1;
        else if(strcmp(a, "--window") == 0) o->window = 1;
        else if(a[0] == '-') { fprintf(stderr, "unknown option: %s\n", a); return -1; }
        else if(o->package_dir == NULL) o->package_dir = a;
        else { fprintf(stderr, "unexpected argument: %s\n", a); return -1; }
    }
    return 0;
}

static int run_interactive(const cli_opts_t *o)
{
    app_opts_t ao;
    memset(&ao, 0, sizeof(ao));
    ao.package_dir = o->package_dir;
    ao.library_dir = o->library_dir;
    ao.state_dir = o->state_dir;
    ao.state_path = o->state_path;
    ao.fresh = o->fresh;
    ao.wrong_audio = o->wrong_audio;
    ao.start_playing = o->paused ? 0 : 1;
    ao.afplay = o->afplay;
    ao.headless = o->headless;
    ao.create_ui = 1;
    ao.quiet = o->quiet;
    ao.theme = o->theme;
    ao.home_snapshot = o->home_snapshot;

    char err[512];
    app_t *app = app_create(&ao, err, sizeof(err));
    if(app == NULL) {
        fprintf(stderr, "readalong-mock: %s\n", err[0] ? err : "failed to start");
        return 2;
    }

    if(o->screenshot != NULL) {
        /* Let the first frames render, then dump the LVGL framebuffer. */
        for(int i = 0; i < 6; i++) {
            if(!ao.headless) app_tick(app, 16);
            lv_tick_inc(16);
            app_poll_now(app);
            lv_timer_handler();
        }
        ra_ui_t *ui = (ra_ui_t *)app_ui(app);
        if(ui != NULL && o->browse != 0) {
            for(int k = 0; k < (o->browse > 0 ? o->browse : -o->browse); k++) ra_ui_browse(ui, o->browse > 0 ? +1 : -1);
            lv_tick_inc(16);
            lv_timer_handler();
        }
        /* Inline images load one per frame after the page is built. */
        for(int i = 0; i < 200 && ui != NULL && ra_inline_wanted(ra_ui_inline(ui), NULL) >= 0; i++) {
            lv_tick_inc(16);
            app_poll_now(app);
            lv_timer_handler();
        }
        int rc = app_screenshot(app, o->screenshot);
        if(rc == 0) printf("[readalong-mock] screenshot (240x432 framebuffer) -> %s\n", o->screenshot);
        else fprintf(stderr, "readalong-mock: screenshot failed\n");
        app_request_quit(app);
        app_destroy(app);
        if(lv_is_initialized()) lv_deinit();
        return rc == 0 ? 0 : 1;
    }

    if(ao.headless) {
        fprintf(stderr, "readalong-mock: --headless without --screenshot/--selftest has no event source\n");
        app_request_quit(app);
        app_destroy(app);
        if(lv_is_initialized()) lv_deinit();
        return 2;
    }

    /* Interactive SDL window loop. app_tick() advances the MOCK clock by the
     * measured real elapsed time; the 10 Hz LVGL timer snapshots it. */
    uint64_t last = monotonic_us();
    while(app_display_alive(app) && !app_quit_requested(app)) {
        uint64_t now = monotonic_us();
        uint32_t elapsed = (uint32_t)((now - last) / 1000ull);
        last = now;
        if(elapsed > 250) elapsed = 250;   /* never fast-forward across a sleep/wake */
        app_tick(app, elapsed);
        lv_timer_handler();
        usleep(2000);
    }

    app_request_quit(app);   /* saves once; window-close path may already have saved */
    app_destroy(app);
    if(lv_is_initialized()) lv_deinit();
    return 0;
}

int main(int argc, char **argv)
{
    cli_opts_t o;
    int pr = parse_cli(argc, argv, &o);
    if(pr == 1) return 0;
    if(pr < 0 || (o.package_dir == NULL && o.library_dir == NULL)) {
        usage(stderr);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);

    if(o.selftest) {
        selftest_opts_t so;
        memset(&so, 0, sizeof(so));
        so.package_dir = o.package_dir;
        so.evidence_dir = o.evidence_dir;
        so.sandbox_dir = o.sandbox_dir;
        so.figures_package_dir = o.figures_package_dir;
        if(so.figures_package_dir == NULL && o.package_dir != NULL) {
            /* Default: the illustrated fixture next to the plain one. */
            static char sib[1200];
            snprintf(sib, sizeof(sib), "%s-figures", o.package_dir);
            size_t n = strlen(o.package_dir);
            if(n > 0 && o.package_dir[n - 1] == '/') {
                snprintf(sib, sizeof(sib), "%.*s-figures", (int)(n - 1), o.package_dir);
            }
            so.figures_package_dir = sib;
        }
        so.inline_package_dir = o.inline_package_dir;
        if(so.inline_package_dir == NULL && o.package_dir != NULL) {
            static char isib[1200];
            size_t n = strlen(o.package_dir);
            if(n > 0 && o.package_dir[n - 1] == '/') n--;
            snprintf(isib, sizeof(isib), "%.*s-inline", (int)n, o.package_dir);
            so.inline_package_dir = isib;
        }
        so.rich_package_dir = o.rich_package_dir;
        if(so.rich_package_dir == NULL && o.package_dir != NULL) {
            static char rsib[1200];
            size_t n = strlen(o.package_dir);
            if(n > 0 && o.package_dir[n - 1] == '/') n--;
            snprintf(rsib, sizeof(rsib), "%.*s-rich", (int)n, o.package_dir);
            so.rich_package_dir = rsib;
        }
        so.home_snapshot = o.home_snapshot;
        so.use_window = o.window ? 1 : 0;
        so.verbose = o.quiet ? 0 : 1;
        int save_quiet = 0;
        (void)save_quiet;
        return selftest_run(&so);
    }
    return run_interactive(&o);
}
