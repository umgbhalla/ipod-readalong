#ifndef SELFTEST_H
#define SELFTEST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *package_dir;   /* ReadAlong v1 package folder */
    const char *figures_package_dir; /* F2: illustrated fixture (fixture/dist/the-lantern-keeper-figures) */
    const char *inline_package_dir;
    const char *rich_package_dir;    /* F5 rich text fixture (fixture/dist/the-lantern-keeper-rich) */  /* inline images fixture (fixture/dist/the-lantern-keeper-inline) */
    const char *home_snapshot;       /* F11c: fixture/home/launch.rgb565 (NULL: the step uses the wallpaper colour only) */
    const char *evidence_dir;  /* optional: write step screenshots (BMP) here */
    const char *sandbox_dir;   /* optional: state files for the scripted phases */
    int use_window;            /* 0 = headless LVGL + virtual clock (default), 1 = SDL window + real time */
    int verbose;
} selftest_opts_t;

/* Runs the scripted end-to-end flow with synthetic widget clicks. Returns 0
 * on success, non-zero if any check failed or setup failed. */
int selftest_run(const selftest_opts_t *opts);

#ifdef __cplusplus
}
#endif
#endif /* SELFTEST_H */
