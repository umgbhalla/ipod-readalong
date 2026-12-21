/*
 * ra_theme.h — one global Light/Dark palette for every ReadAlong screen.
 *
 * The Library, the Reader (text, bars, highlight, dimmed controls), Contents
 * and the future figure viewer (F2) all read their colours from ra_theme().
 * There is one current theme for the whole app; the host loads it from a
 * small key=value settings file before building any widget and saves it only
 * when the user changes it (the Settings panel, from the Reader or the Library).
 *
 * Switching restyles once, never per poll:
 *   - ra_library_apply_theme() rebuilds the Library body and restyles its
 *     header once (the widget calls it itself from the toggle).
 *   - ra_ui_apply_theme() recolours an existing reader tree once with
 *     ra_theme_recolor_tree(); ra_ui_refresh() only compares one pointer.
 *   - A figure viewer built later should take its colours from ra_theme()
 *     when it is created and call ra_theme_recolor_tree() if it stays alive
 *     across a toggle.
 *
 * Portability: shared by the macOS mock and the freestanding NanoApps build.
 * Only lvgl.h + stdint.h, no libc, no allocation, no file I/O.
 */
#ifndef RA_THEME_H_INCLUDED
#define RA_THEME_H_INCLUDED

#include "lvgl.h"
#include <stdint.h>

#include "ra_orient.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RA_THEME_LIGHT 0
#define RA_THEME_DARK  1
/* 2 was Classic (F6), retired: a stored theme=classic reads as Light. */
#define RA_THEME_COUNT 2   /* the themes shown: Light, Dark (Auto resolves to one) */
/* Settings value only (never current): Light by day, Dark from 20:00 to
 * 07:00 by the local clock (hb_rtc_read; the nano has no light sensor).
 * The host resolves it with ra_theme_resolve() and calls ra_theme_set() at
 * launch and on a choice, and looks at the clock again while it runs (every
 * 30 s), restyling once at a crossing when nothing is in the way (no
 * Search, figure viewer, slide or finger on the screen). */
#define RA_THEME_AUTO  3
#define RA_THEME_AUTO_DARK_FROM 20
#define RA_THEME_AUTO_DARK_TO    7

/* Accent (Settings > Accent, components.md 5 + the human decision): a token
 * swap on the Graphite base. One restyle pass, no relayout. */
#define RA_ACCENT_BLUE   0   /* Graphite #2155C6 / #84AAFF (default) */
#define RA_ACCENT_TEAL   1   /* Slate's  #086D6B / #4ABEB5 */
#define RA_ACCENT_INDIGO 2   /* Night's  #4A41C6 / #A5A2FF */
#define RA_ACCENT_COUNT  3

/* All colours are 0xRRGGBB. The first RA_THEME_RECOLOR_FIELDS members are
 * the "reader set": every reader widget colour is one of them and each value
 * is unique inside a palette, so ra_theme_recolor_tree() can map light <->
 * dark exactly. Keep new reader colours inside that block. */
typedef struct {
    /* -- reader set (unique per palette; docs/ux/polish-spec.md section 3) -- */
    uint32_t paper;        /* page and panel background                      */
    uint32_t surface;      /* top bar, strip, unselected segments, headers   */
    uint32_t line;         /* decorative 1 px rules (bars, row separators)   */
    uint32_t line_strong;  /* control borders (unselected segments)          */
    uint32_t ink;          /* titles, row titles, segment text, state words  */
    uint32_t ink_body;     /* book text                                      */
    uint32_t ink_soft;     /* secondary text, times, labels, chevrons        */
    uint32_t ink_faint;    /* disabled icons and labels                      */
    uint32_t accent;       /* nav text (Library, Back), bar icons, progress  */
    uint32_t accent_fill;  /* selected segment, pressed fill, strip B nav    */
    uint32_t accent_down;  /* pressed fill on an already-selected segment    */
    uint32_t on_accent;    /* text and icons on accent_fill / accent_down    */
    uint32_t mark_tint;    /* current sentence / row, Now reading, pressed   */
    uint32_t mark_ink;     /* text on mark_tint                              */
    uint32_t mark_bar;     /* the 4 px "current" bar, browsing direction bar */
    uint32_t track;        /* progress track                                 */
    uint32_t warn;         /* problem text and warning icon (with an icon)   */
    /* -- outside the recolour walk (may repeat values) -- */
    uint32_t toast_bg;     /* Library toast (dark adds a line_strong border) */
    uint32_t toast_ink;
    uint32_t cream;        /* text on generated covers / check badge disc    */
    uint32_t check_ink;    /* check on the cream disc (real covers)          */
    /* -- component roles (docs/ux/components.md 1.1), drawn by ra_comp.c at
     *    draw time, never set as a style, so they need not be unique -- */
    uint32_t raised;       /* E1 / E2 body: card, segmented thumb (Light)   */
    uint32_t sheet;        /* E3 body: drawer                               */
    uint32_t float_;       /* E4 body: pill, toast; thumb (Dark)            */
    uint32_t well;         /* sunk: segmented track, progress track, press  */
    uint32_t shadow;       /* the colour every shadow mask is drawn in      */
    uint32_t scrim;        /* the dim under a sheet                         */
    uint32_t edge;         /* 1 px hairline ring on raised bodies           */
    uint32_t hi;           /* 1 px lit top rim (Dark)                       */
    uint8_t scrim_opa, edge_opa, hi_opa;
    uint8_t dark;          /* 1: shadows at full asset strength             */
} ra_palette_t;

#define RA_THEME_RECOLOR_FIELDS 17

/* Current palette (never NULL). Default is light. */
const ra_palette_t *ra_theme(void);
/* Palette for RA_THEME_LIGHT / _DARK (anything else: light) in
 * the current accent; _ex names the accent. */
const ra_palette_t *ra_theme_palette(int theme);
const ra_palette_t *ra_theme_palette_ex(int theme, int accent);
/* Current accent (RA_ACCENT_*) and its setter. Like ra_theme_set, it does not
 * touch widgets: callers restyle once (ra_ui_apply_theme and friends). */
int ra_theme_accent(void);
void ra_theme_set_accent(int accent);
const char *ra_accent_name(int accent);   /* "blue" / "teal" / "indigo" */
/* The theme to show for a Theme setting (RA_THEME_AUTO resolves by hour,
 * 0..23, or Light when hour < 0). */
int ra_theme_resolve(int setting, int hour);
int ra_theme_get(void);
/* Select the current theme. Does not touch widgets: callers restyle with
 * ra_library_apply_theme() / ra_ui_apply_theme(). */
void ra_theme_set(int theme);
const char *ra_theme_name(int theme);      /* "light" / "dark" / "auto" */

/* Settings file helpers (key=value lines, '#' comments, unknown keys kept
 * out of the way for later settings such as F2's "images=on").
 * parse: returns RA_THEME_DARK / _LIGHT / _AUTO from a "theme=" line ("classic",
 *        retired, reads as _LIGHT), or fallback without a valid theme line.
 * format: writes "theme=<name>\n" into buf (NUL-terminated), returns the
 *        length without the NUL, or 0 if cap is too small. */
int ra_theme_parse(const char *buf, int len, int fallback);
int ra_theme_format(int theme, char *buf, int cap);

/* F2 "figures=on|off" in the same file. parse returns 1/0, or fallback.
 * ra_settings_format writes the whole file: "theme=<name>\n" and, only when
 * figures are off, "figures=off\n" (on is the default, so a light, figures-on
 * file stays exactly "theme=light\n"). Returns the length or 0. */
int ra_settings_parse_figures(const char *buf, int len, int fallback);
int ra_settings_format(int theme, int figures_on, char *buf, int cap);

/* All global settings in settings.cfg (Reader Settings panel + Library).
 * Lines are written only when they differ from the default, so a light,
 * figures-on, 1x, no-sleep file stays exactly "theme=light\n":
 *   theme=light|dark|auto (classic: light)   accent=teal|indigo   figures=off   speed=0.5|2   sleep=15|30|60   font=inter
 *   transitions=instant (F11; slide is the default)   hints=0..3 (Rev 4)
 *   words=off (word underline)
 *   orientation=portrait|landscape (F13; auto is the default, ui/ra_orient.h)
 *   home_x=1|-1 (learned, not a choice)
 * (lines a newer or older build wrote, such as the dropped F7 motion= and
 * key_y_*=, are ignored and not written back).
 * speed is the narration rate choice (RA_SPEED_*); sleep_min is the sleep
 * timer in minutes (0 = off) that pauses narration after that much
 * uninterrupted playback. */
#define RA_SPEED_HALF 0
#define RA_SPEED_1X   1
#define RA_SPEED_2X   2
typedef struct {
    int theme;        /* RA_THEME_LIGHT / RA_THEME_DARK / RA_THEME_AUTO */
    int figures_on;   /* 1 / 0 */
    int speed;        /* RA_SPEED_* */
    int sleep_min;    /* 0, 15, 30 or 60 */
    int font;         /* RA_FONT_VIBES (default) / RA_FONT_INTER: font= (F8) */
    int transitions;  /* RA_TRANS_SLIDE (default) / RA_TRANS_INSTANT: transitions= (F11) */
    int hints;        /* Rev 4 first-launch hints still to show: RA_HINT_* bits,
                       * default both; hints=N is written when not the default */
    int words;        /* 1 (default) / 0: the word underline in the spoken sentence, words= */
    int orientation;  /* RA_ORIENT_AUTO (default) / _PORTRAIT / _LANDSCAPE: orientation= (F13) */
    int accent;       /* RA_ACCENT_BLUE (default) / _TEAL / _INDIGO: accent= */
    int home_x;       /* learned accelerometer sign with Home on the left: 1, -1 or
                       * 0 unknown (default): home_x= (ui/ra_orient.h) */
} ra_settings_t;
#define RA_HINT_OVERLAY 1   /* the three edge cards, once */
#define RA_HINT_TOAST   2   /* the toast on the first tap that hits no sentence */
#define RA_HINTS_ALL    (RA_HINT_OVERLAY | RA_HINT_TOAST)
#define RA_TRANS_SLIDE   0
#define RA_TRANS_INSTANT 1
#ifndef RA_FONT_VIBES
#define RA_FONT_VIBES 0   /* same values as ui/fonts/ra_fonts.h */
#define RA_FONT_INTER 1
#endif
void ra_settings_defaults(ra_settings_t *s);
/* Starts from the defaults; unknown keys and bad values are ignored. */
void ra_settings_parse(const char *buf, int len, ra_settings_t *s);
/* Whole file into buf (NUL-terminated); length, or 0 if cap is too small. */
int ra_settings_write(const ra_settings_t *s, char *buf, int cap);
int ra_settings_valid_sleep(int minutes);
int ra_speed_permille(int speed);   /* 500 / 1000 / 2000 */

/* Walk obj and all its children once and replace every local bg/text/border/
 * image-recolour colour (parts MAIN, INDICATOR, SCROLLBAR; states DEFAULT,
 * PRESSED, CHECKED and CHECKED|PRESSED) that
 * equals a reader-set colour of from with the same field of to. Returns the
 * number of style writes. Only for trees built purely from the reader set. */
int ra_theme_recolor_tree(lv_obj_t *obj, const ra_palette_t *from, const ra_palette_t *to);
/* Mark obj as the root of a subtree that keeps its own palette pointer and
 * restyles itself (ra_setpanel_apply_theme): a walk from an ancestor skips
 * it, so no colour is mapped twice. */
#define RA_THEME_OWN_FLAG LV_OBJ_FLAG_USER_2
void ra_theme_own(lv_obj_t *obj);

#ifdef __cplusplus
}
#endif
#endif /* RA_THEME_H_INCLUDED */
