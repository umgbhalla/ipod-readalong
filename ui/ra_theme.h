/*
 * ra_theme.h — one global Light/Dark palette for every ReadAlong screen.
 *
 * The Library, the Reader (text, bars, highlight, dimmed controls), Contents
 * and the future figure viewer (F2) all read their colours from ra_theme().
 * There is one current theme for the whole app; the host loads it from a
 * small key=value settings file before building any widget and saves it only
 * when the user toggles it (Library top bar: "Dark" / "Light").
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

#ifdef __cplusplus
extern "C" {
#endif

#define RA_THEME_LIGHT 0
#define RA_THEME_DARK  1

/* All colours are 0xRRGGBB. The first RA_THEME_RECOLOR_FIELDS members are
 * the "reader set": every reader widget colour is one of them and each value
 * is unique inside a palette, so ra_theme_recolor_tree() can map light <->
 * dark exactly. Keep new reader colours inside that block. */
typedef struct {
    /* -- reader set (unique per palette) -- */
    uint32_t paper;        /* page / screen background                     */
    uint32_t paper_hover;  /* pressed fill on transparent text buttons     */
    uint32_t row_current;  /* Contents: current chapter row tint           */
    uint32_t ink;          /* primary text, titles                         */
    uint32_t ink_body;     /* reader body text (inactive sentences)        */
    uint32_t ink_soft;     /* secondary text: page count, time left        */
    uint32_t ink_faint;    /* dimmed controls (Prev/Next with no page)     */
    uint32_t hilite;       /* active-sentence marker background            */
    uint32_t ink_active;   /* text on the active-sentence marker           */
    uint32_t accent;       /* Follow, Library, Contents, Playing           */
    uint32_t badge;        /* MOCK badge                                   */
    uint32_t badge_ink;
    /* -- Library-only colours (may repeat values) -- */
    uint32_t hair;         /* outlines, empty-state book                   */
    uint32_t card;         /* empty-state book page                        */
    uint32_t accent_dark;  /* audio-missing meta, real-cover border        */
    uint32_t cream;        /* text on generated covers / check badge disc  */
    uint32_t check_ink;    /* check glyph on the cream disc (real covers)  */
    uint32_t track;        /* progress track, scrollbar                    */
    uint32_t toast_bg;     /* transient notice box                         */
    uint32_t toast_ink;
    /* -- F7 edge press (ui/ra_edge.c, recoloured by ra_edge_apply_theme) -- */
    uint32_t bezel;        /* the glass edge pushed in beside a key: dark
                              slate front on light paper, white front on dark */
} ra_palette_t;

#define RA_THEME_RECOLOR_FIELDS 12

/* Current palette (never NULL). Default is light. */
const ra_palette_t *ra_theme(void);
/* Palette for RA_THEME_LIGHT / RA_THEME_DARK (anything else: light). */
const ra_palette_t *ra_theme_palette(int theme);
int ra_theme_get(void);
/* Select the current theme. Does not touch widgets: callers restyle with
 * ra_library_apply_theme() / ra_ui_apply_theme(). */
void ra_theme_set(int theme);
const char *ra_theme_name(int theme);      /* "light" / "dark" */

/* Settings file helpers (key=value lines, '#' comments, unknown keys kept
 * out of the way for later settings such as F2's "images=on").
 * parse: returns RA_THEME_DARK / RA_THEME_LIGHT from a "theme=" line, or
 *        fallback when the buffer has no valid theme line.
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
 *   theme=light|dark   figures=off   speed=0.5|2   sleep=15|30|60
 *   motion=reduce   key_y_volup=N   key_y_play=N   key_y_voldown=N
 * speed is the narration rate choice (RA_SPEED_*); sleep_min is the sleep
 * timer in minutes (0 = off) that pauses narration after that much
 * uninterrupted playback. */
#define RA_SPEED_HALF 0
#define RA_SPEED_1X   1
#define RA_SPEED_2X   2
typedef struct {
    int theme;        /* RA_THEME_LIGHT / RA_THEME_DARK */
    int figures_on;   /* 1 / 0 */
    int speed;        /* RA_SPEED_* */
    int sleep_min;    /* 0, 15, 30 or 60 */
    int reduce_motion;/* motion=reduce: the key echo never animates (F7) */
    int font;         /* RA_FONT_VIBES (default) / RA_FONT_INTER: font= (F8) */
    int key_y[3];     /* key_y_volup/_play/_voldown: physical key centres in
                         display y, RA_EDGE_Y_* (ui/ra_edge.h) by default */
} ra_settings_t;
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

/* Walk obj and all its children once and replace every local bg/text/border
 * colour (parts MAIN, INDICATOR, SCROLLBAR; states DEFAULT and PRESSED) that
 * equals a reader-set colour of from with the same field of to. Returns the
 * number of style writes. Only for trees built purely from the reader set. */
int ra_theme_recolor_tree(lv_obj_t *obj, const ra_palette_t *from, const ra_palette_t *to);

#ifdef __cplusplus
}
#endif
#endif /* RA_THEME_H_INCLUDED */
