/* st_perm.h — the permutation sweep (mock selftest step): every theme x
 * accent x font x orientation, on every screen, after every live switch,
 * rendered like the device (direct surface) and compared against a full
 * clean redraw of the same state (stale pixels, seams) and against the
 * same screen built fresh in the switched settings (wrong colours left). */
#ifndef ST_PERM_H
#define ST_PERM_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *figures_package_dir;   /* the illustrated fixture (required) */
    const char *sandbox;               /* scratch folder (required) */
    const char *evidence_dir;          /* optional: worst offenders as BMP */
    int full;                          /* 1: every combination; 0: the fast subset */
    void (*log)(const char *line);     /* one line of the table at a time */
} perm_opts_t;
typedef struct {
    int cases;        /* compared states */
    int dirty;        /* ... with any stale pixel (redraw diff) */
    int stale_style;  /* ... differing from the fresh build (rebuild diff) */
    int setup_fail;   /* navigation that did not reach its screen */
    long worst_px;
} perm_result_t;
int perm_sweep(const perm_opts_t *o, perm_result_t *r);
/* The press sweep: every pressable control on every screen, Light / Dark x
 * accent x orientation, on the device frame loop: a drag never shows the
 * pressed look, a still press shows it after the delay in its own shape
 * (nothing outside the rounded body, shadow one level lower), a quick tap
 * shows it at the release. */
typedef struct {
    int presses, shapes, taps;
    int flashes;      /* drags that showed the look (pixels, state or count) */
    int noshow;       /* still presses that never showed it */
    int stale;        /* pressed frame != clean redraw */
    int outside;      /* pixels changed outside the control's reach */
    int wedge;        /* drawn outside the pressed rounded shape */
    int tapfail;      /* quick taps without the release look */
    int setup_fail;
} perm_press_result_t;
int perm_press_sweep(const perm_opts_t *o, perm_press_result_t *r);
#ifdef __cplusplus
}
#endif
#endif
