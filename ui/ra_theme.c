/*
 * ra_theme.c — Graphite Light/Dark with three accents, Classic, the settings
 * file and the one-shot recolour walk. See ra_theme.h. Only lvgl.h +
 * stdint.h; no libc. Contrast: docs/ux/components.md 5.1 and the table above
 * the Graphite palettes below (every pair is a mock selftest check).
 */
#include "ra_theme.h"
#include "ra_widgets.h"
#include "ra_depth.h"
#include "ra_skin.h"

/* Graphite (docs/ux/components.md 5.1), the one base palette, in Light and
 * Dark, with the accent as a token swap (Settings > Accent): Blue (default),
 * Teal (Slate's accent) and Indigo (Night's accent), each with its own
 * accent_fill, mark_tint and mark_bar. Every value is RGB565-exact
 * (generated from tools/component_mockups.py, the snapped hexes). Contrast
 * on every Graphite fill (paper, raised, sheet, float, well), worst first:
 *                     accent L / D    on_accent L / D   mark_ink on tint L / D
 *   Blue              5.51 / 5.82      6.60 / 5.24        14.17 / 13.96
 *   Teal              5.14 / 5.92      6.16 / 5.24        14.39 / 12.83
 *   Indigo            6.12 / 5.84      7.34 / 6.60        13.43 / 15.74
 * ink 7, ink_body 7, ink_soft 4.5, ink_faint and line_strong 3 hold on every
 * fill as in components.md 5.1; mark_bar on paper 5.92 or more. */
static const ra_palette_t s_light_blue = {
    .paper       = 0xF7FBFFu,
    .surface     = 0xE7EBEFu,
    .line        = 0xDEE3E7u,
    .line_strong = 0x7B828Cu,
    .ink         = 0x181C21u,
    .ink_body    = 0x293039u,
    .ink_soft    = 0x5A616Bu,
    .ink_faint   = 0x7B828Bu,
    .accent      = 0x2155C6u,
    .accent_fill = 0x2155C5u,
    .accent_down = 0x2151B5u,
    .on_accent   = 0xFFFFFFu,
    .mark_tint   = 0xDEE7F7u,
    .mark_ink    = 0x181821u,
    .mark_bar    = 0x2155C3u,
    .track       = 0xE7EBEEu,
    .warn        = 0xB52821u,
    .toast_bg    = 0xFFFFFFu,
    .toast_ink   = 0x181C21u,
    .cream       = 0xFFFFFFu,
    .check_ink   = 0x2155C6u,
    .raised      = 0xFFFFFFu,
    .sheet       = 0xFFFFFFu,
    .float_      = 0xFFFFFFu,
    .well        = 0xE7EBEFu,
    .shadow      = 0x081021u,
    .scrim       = 0x081021u,
    .edge        = 0x081021u,
    .hi          = 0xFFFFFFu,
    .scrim_opa   = 76,
    .edge_opa    = 18,
    .hi_opa      = 0,
    .dark        = 0,
};
static const ra_palette_t s_dark_blue = {
    .paper       = 0x101418u,
    .surface     = 0x080C10u,
    .line        = 0x293039u,
    .line_strong = 0x7B8294u,
    .ink         = 0xEFF3F7u,
    .ink_body    = 0xC6CBD6u,
    .ink_soft    = 0x9CA2ADu,
    .ink_faint   = 0x7B8293u,
    .accent      = 0x84AAFFu,
    .accent_fill = 0x3965D6u,
    .accent_down = 0x2951ADu,
    .on_accent   = 0xFFFFFFu,
    .mark_tint   = 0x212842u,
    .mark_ink    = 0xF7FBFFu,
    .mark_bar    = 0x84AAFEu,
    .track       = 0x080C11u,
    .warn        = 0xFF8E84u,
    .toast_bg    = 0x293039u,
    .toast_ink   = 0xEFF3F7u,
    .cream       = 0xFFFFFFu,
    .check_ink   = 0x3965D6u,
    .raised      = 0x181C21u,
    .sheet       = 0x212429u,
    .float_      = 0x293039u,
    .well        = 0x080C10u,
    .shadow      = 0x000000u,
    .scrim       = 0x000000u,
    .edge        = 0xFFFFFFu,
    .hi          = 0xFFFFFFu,
    .scrim_opa   = 128,
    .edge_opa    = 13,
    .hi_opa      = 18,
    .dark        = 1,
};
static const ra_palette_t s_light_teal = {
    .paper       = 0xF7FBFFu,
    .surface     = 0xE7EBEFu,
    .line        = 0xDEE3E7u,
    .line_strong = 0x7B828Cu,
    .ink         = 0x181C21u,
    .ink_body    = 0x293039u,
    .ink_soft    = 0x5A616Bu,
    .ink_faint   = 0x7B828Bu,
    .accent      = 0x086D6Bu,
    .accent_fill = 0x086D6Cu,
    .accent_down = 0x106563u,
    .on_accent   = 0xFFFFFFu,
    .mark_tint   = 0xDEEBE7u,
    .mark_ink    = 0x181821u,
    .mark_bar    = 0x086D6Eu,
    .track       = 0xE7EBEEu,
    .warn        = 0xB52821u,
    .toast_bg    = 0xFFFFFFu,
    .toast_ink   = 0x181C21u,
    .cream       = 0xFFFFFFu,
    .check_ink   = 0x086D6Bu,
    .raised      = 0xFFFFFFu,
    .sheet       = 0xFFFFFFu,
    .float_      = 0xFFFFFFu,
    .well        = 0xE7EBEFu,
    .shadow      = 0x081021u,
    .scrim       = 0x081021u,
    .edge        = 0x081021u,
    .hi          = 0xFFFFFFu,
    .scrim_opa   = 76,
    .edge_opa    = 18,
    .hi_opa      = 0,
    .dark        = 0,
};
static const ra_palette_t s_dark_teal = {
    .paper       = 0x101418u,
    .surface     = 0x080C10u,
    .line        = 0x293039u,
    .line_strong = 0x7B8294u,
    .ink         = 0xEFF3F7u,
    .ink_body    = 0xC6CBD6u,
    .ink_soft    = 0x9CA2ADu,
    .ink_faint   = 0x7B8293u,
    .accent      = 0x4ABEB5u,
    .accent_fill = 0x107973u,
    .accent_down = 0x10615Au,
    .on_accent   = 0xFFFFFFu,
    .mark_tint   = 0x183431u,
    .mark_ink    = 0xF7FBFFu,
    .mark_bar    = 0x4ABEB4u,
    .track       = 0x080C11u,
    .warn        = 0xFF8E84u,
    .toast_bg    = 0x293039u,
    .toast_ink   = 0xEFF3F7u,
    .cream       = 0xFFFFFFu,
    .check_ink   = 0x107973u,
    .raised      = 0x181C21u,
    .sheet       = 0x212429u,
    .float_      = 0x293039u,
    .well        = 0x080C10u,
    .shadow      = 0x000000u,
    .scrim       = 0x000000u,
    .edge        = 0xFFFFFFu,
    .hi          = 0xFFFFFFu,
    .scrim_opa   = 128,
    .edge_opa    = 13,
    .hi_opa      = 18,
    .dark        = 1,
};
static const ra_palette_t s_light_indigo = {
    .paper       = 0xF7FBFFu,
    .surface     = 0xE7EBEFu,
    .line        = 0xDEE3E7u,
    .line_strong = 0x7B828Cu,
    .ink         = 0x181C21u,
    .ink_body    = 0x293039u,
    .ink_soft    = 0x5A616Bu,
    .ink_faint   = 0x7B828Bu,
    .accent      = 0x4A41C6u,
    .accent_fill = 0x4A41C5u,
    .accent_down = 0x4A41B5u,
    .on_accent   = 0xFFFFFFu,
    .mark_tint   = 0xDEDFF7u,
    .mark_ink    = 0x181821u,
    .mark_bar    = 0x4A41C3u,
    .track       = 0xE7EBEEu,
    .warn        = 0xB52821u,
    .toast_bg    = 0xFFFFFFu,
    .toast_ink   = 0x181C21u,
    .cream       = 0xFFFFFFu,
    .check_ink   = 0x4A41C6u,
    .raised      = 0xFFFFFFu,
    .sheet       = 0xFFFFFFu,
    .float_      = 0xFFFFFFu,
    .well        = 0xE7EBEFu,
    .shadow      = 0x081021u,
    .scrim       = 0x081021u,
    .edge        = 0x081021u,
    .hi          = 0xFFFFFFu,
    .scrim_opa   = 76,
    .edge_opa    = 18,
    .hi_opa      = 0,
    .dark        = 0,
};
static const ra_palette_t s_dark_indigo = {
    .paper       = 0x101418u,
    .surface     = 0x080C10u,
    .line        = 0x293039u,
    .line_strong = 0x7B8294u,
    .ink         = 0xEFF3F7u,
    .ink_body    = 0xC6CBD6u,
    .ink_soft    = 0x9CA2ADu,
    .ink_faint   = 0x7B8293u,
    .accent      = 0xA5A2FFu,
    .accent_fill = 0x5245D6u,
    .accent_down = 0x4238ADu,
    .on_accent   = 0xFFFFFFu,
    .mark_tint   = 0x181C42u,
    .mark_ink    = 0xF7FBFFu,
    .mark_bar    = 0xA5A2FEu,
    .track       = 0x080C11u,
    .warn        = 0xFF8E84u,
    .toast_bg    = 0x293039u,
    .toast_ink   = 0xEFF3F7u,
    .cream       = 0xFFFFFFu,
    .check_ink   = 0x5245D6u,
    .raised      = 0x181C21u,
    .sheet       = 0x212429u,
    .float_      = 0x293039u,
    .well        = 0x080C10u,
    .shadow      = 0x000000u,
    .scrim       = 0x000000u,
    .edge        = 0xFFFFFFu,
    .hi          = 0xFFFFFFu,
    .scrim_opa   = 128,
    .edge_opa    = 13,
    .hi_opa      = 18,
    .dark        = 1,
};
/* Classic (2012), F6. Cream paper, near-black ink, a period blue for links
 * and selection, a yellow highlighter with an amber margin bar. surface is
 * the flat stand-in for the silver gloss bars (ra_skin.h): every pair is
 * checked on it and on the darkest gloss row (#D3D7DC: accent 4.89,
 * ink_soft 4.83); white on the lightest selected-segment row (#3D74C8) 4.64.
 *                                              classic
 *   ink_body / ink on paper                     13.53 / 15.67
 *   mark_ink on mark_tint                       14.59
 *   mark_bar vs paper / tint                     5.35 / 4.70
 *   ink_soft on paper / surface                  6.37 / 5.64
 *   accent on paper / surface                    6.44 / 5.71
 *   on_accent on accent_fill / accent_down       5.96 / 8.64
 *   line_strong, ink_faint on paper              3.85, 4.31
 *   warn on paper / surface                      5.94 / 5.26 */
static const ra_palette_t s_classic = {
    .paper       = 0xF8F3E6u,
    .surface     = 0xE4E6E9u,
    .line        = 0xDDD4C2u,
    .line_strong = 0x7F7A72u,
    .ink         = 0x1C1A17u,
    .ink_body    = 0x2B2620u,
    .ink_soft    = 0x5D5850u,
    .ink_faint   = 0x77726Au,
    .accent      = 0x2456A4u,
    .accent_fill = 0x2E62B4u,
    .accent_down = 0x1F4A8Eu,
    .on_accent   = 0xFFFFFEu,
    .mark_tint   = 0xFBE58Au,
    .mark_ink    = 0x17140Fu,
    .mark_bar    = 0x8A5A06u,
    .track       = 0xE0D8C6u,
    .warn        = 0xA03E12u,
    .toast_bg    = 0xF1ECDFu,
    .toast_ink   = 0x1E1B17u,
    .cream       = 0xFFF9EEu,
    .check_ink   = 0x394A5Cu,
    .raised      = 0xFFFDF8u,
    .sheet       = 0xFFFDF8u,
    .float_      = 0xFFFDF8u,
    .well        = 0xE0D8C6u,
    .shadow      = 0x3A2A18u,
    .scrim       = 0x000000u,
    .edge        = 0x3A2A18u,
    .hi          = 0xFFFFFFu,
    .scrim_opa   = 64,
    .edge_opa    = 20,
    .hi_opa      = 0,
    .dark        = 0,
};

static int s_theme = RA_THEME_LIGHT;
static int s_accent = RA_ACCENT_BLUE;

static const ra_palette_t *const k_graphite[2][RA_ACCENT_COUNT] = {
    { &s_light_blue, &s_light_teal, &s_light_indigo },
    { &s_dark_blue, &s_dark_teal, &s_dark_indigo },
};

const ra_palette_t *ra_theme_palette_ex(int theme, int accent)
{
    if(theme == RA_THEME_CLASSIC) return &s_classic;
    if(accent < 0 || accent >= RA_ACCENT_COUNT) accent = RA_ACCENT_BLUE;
    return k_graphite[theme == RA_THEME_DARK ? 1 : 0][accent];
}

const ra_palette_t *ra_theme_palette(int theme)
{
    return ra_theme_palette_ex(theme, s_accent);
}

const ra_palette_t *ra_theme(void)
{
    return ra_theme_palette_ex(s_theme, s_accent);
}

int ra_theme_get(void)
{
    return s_theme;
}

void ra_theme_set(int theme)
{
    s_theme = (theme == RA_THEME_DARK || theme == RA_THEME_CLASSIC) ? theme : RA_THEME_LIGHT;
    ra_depth_set_dark(s_theme == RA_THEME_DARK);   /* Classic is a light theme for the depth layer */
    ra_depth_set_skin(s_theme == RA_THEME_CLASSIC ? ra_skin_depth : NULL);
}

int ra_theme_accent(void)
{
    return s_accent;
}

void ra_theme_set_accent(int accent)
{
    s_accent = (accent >= 0 && accent < RA_ACCENT_COUNT) ? accent : RA_ACCENT_BLUE;
}

int ra_theme_resolve(int setting, int hour)
{
    if(setting != RA_THEME_AUTO) return setting == RA_THEME_DARK || setting == RA_THEME_CLASSIC ? setting : RA_THEME_LIGHT;
    /* Auto follows the local clock RetailOS keeps (hb_rtc_read, the time the
     * status bar shows): Dark from 20:00 to 07:00, Light otherwise; without a
     * clock (hour < 0), Light. The nano has no ambient light sensor. */
    if(hour < 0 || hour > 23) return RA_THEME_LIGHT;
    return (hour >= RA_THEME_AUTO_DARK_FROM || hour < RA_THEME_AUTO_DARK_TO) ? RA_THEME_DARK : RA_THEME_LIGHT;
}

const char *ra_theme_name(int theme)
{
    return theme == RA_THEME_DARK ? "dark" : theme == RA_THEME_CLASSIC ? "classic" :
           theme == RA_THEME_AUTO ? "auto" : "light";
}

const char *ra_accent_name(int accent)
{
    return accent == RA_ACCENT_TEAL ? "teal" : accent == RA_ACCENT_INDIGO ? "indigo" : "blue";
}

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* Case-sensitive compare of [p, p+n) against a NUL-terminated word. */
static int word_eq(const char *p, int n, const char *w)
{
    int i = 0;
    for(; i < n; i++) {
        if(w[i] == 0 || w[i] != p[i]) return 0;
    }
    return w[i] == 0;
}

int ra_theme_parse(const char *buf, int len, int fallback)
{
    int result = fallback;
    if(buf == NULL || len <= 0) return result;
    int i = 0;
    while(i < len) {
        int ls = i;
        while(i < len && buf[i] != '\n' && buf[i] != 0) i++;
        int le = i;
        if(i < len) i++;
        while(ls < le && is_space(buf[ls])) ls++;
        while(le > ls && is_space(buf[le - 1])) le--;
        if(ls >= le || buf[ls] == '#') continue;
        int eq = ls;
        while(eq < le && buf[eq] != '=') eq++;
        if(eq >= le) continue;
        int ke = eq;
        while(ke > ls && is_space(buf[ke - 1])) ke--;
        int vs = eq + 1;
        while(vs < le && is_space(buf[vs])) vs++;
        if(!word_eq(buf + ls, ke - ls, "theme")) continue;
        if(word_eq(buf + vs, le - vs, "dark")) result = RA_THEME_DARK;
        else if(word_eq(buf + vs, le - vs, "light")) result = RA_THEME_LIGHT;
        else if(word_eq(buf + vs, le - vs, "classic")) result = RA_THEME_CLASSIC;
        else if(word_eq(buf + vs, le - vs, "auto")) result = RA_THEME_AUTO;
    }
    return result;
}

int ra_theme_format(int theme, char *buf, int cap)
{
    const char *name = ra_theme_name(theme);
    const char *key = "theme=";
    int n = 0;
    while(key[n]) n++;
    int m = 0;
    while(name[m]) m++;
    int total = n + m + 1;
    if(buf == NULL || cap < total + 1) return 0;
    int o = 0;
    for(int k = 0; k < n; k++) buf[o++] = key[k];
    for(int k = 0; k < m; k++) buf[o++] = name[k];
    buf[o++] = '\n';
    buf[o] = 0;
    return o;
}

int ra_settings_parse_figures(const char *buf, int len, int fallback)
{
    int result = fallback;
    if(buf == NULL || len <= 0) return result;
    int i = 0;
    while(i < len) {
        int ls = i;
        while(i < len && buf[i] != '\n' && buf[i] != 0) i++;
        int le = i;
        if(i < len) i++;
        while(ls < le && is_space(buf[ls])) ls++;
        while(le > ls && is_space(buf[le - 1])) le--;
        if(ls >= le || buf[ls] == '#') continue;
        int eq = ls;
        while(eq < le && buf[eq] != '=') eq++;
        if(eq >= le) continue;
        int ke = eq;
        while(ke > ls && is_space(buf[ke - 1])) ke--;
        int vs = eq + 1;
        while(vs < le && is_space(buf[vs])) vs++;
        if(!word_eq(buf + ls, ke - ls, "figures")) continue;
        if(word_eq(buf + vs, le - vs, "on")) result = 1;
        else if(word_eq(buf + vs, le - vs, "off")) result = 0;
    }
    return result;
}

int ra_settings_format(int theme, int figures_on, char *buf, int cap)
{
    ra_settings_t s;
    ra_settings_defaults(&s);
    s.theme = theme;
    s.figures_on = figures_on ? 1 : 0;
    return ra_settings_write(&s, buf, cap);
}

void ra_settings_defaults(ra_settings_t *s)
{
    if(s == NULL) return;
    s->theme = RA_THEME_LIGHT;
    s->figures_on = 1;
    s->speed = RA_SPEED_1X;
    s->sleep_min = 0;
    s->font = RA_FONT_VIBES;
    s->transitions = RA_TRANS_SLIDE;
    s->hints = RA_HINTS_ALL;
    s->words = 1;
    s->orientation = RA_ORIENT_AUTO;
    s->accent = RA_ACCENT_BLUE;
}

int ra_settings_valid_sleep(int minutes)
{
    return minutes == 0 || minutes == 15 || minutes == 30 || minutes == 60;
}

int ra_speed_permille(int speed)
{
    return speed == RA_SPEED_HALF ? 500 : speed == RA_SPEED_2X ? 2000 : 1000;
}

void ra_settings_parse(const char *buf, int len, ra_settings_t *s)
{
    if(s == NULL) return;
    ra_settings_defaults(s);
    s->theme = ra_theme_parse(buf, len, RA_THEME_LIGHT);
    s->figures_on = ra_settings_parse_figures(buf, len, 1);
    if(buf == NULL || len <= 0) return;
    int i = 0;
    while(i < len) {
        int ls = i;
        while(i < len && buf[i] != '\n' && buf[i] != 0) i++;
        int le = i;
        if(i < len) i++;
        while(ls < le && is_space(buf[ls])) ls++;
        while(le > ls && is_space(buf[le - 1])) le--;
        if(ls >= le || buf[ls] == '#') continue;
        int eq = ls;
        while(eq < le && buf[eq] != '=') eq++;
        if(eq >= le) continue;
        int ke = eq;
        while(ke > ls && is_space(buf[ke - 1])) ke--;
        int vs = eq + 1;
        while(vs < le && is_space(buf[vs])) vs++;
        const char *v = buf + vs;
        int vn = le - vs;
        if(word_eq(buf + ls, ke - ls, "speed")) {
            if(word_eq(v, vn, "0.5")) s->speed = RA_SPEED_HALF;
            else if(word_eq(v, vn, "1")) s->speed = RA_SPEED_1X;
            else if(word_eq(v, vn, "2")) s->speed = RA_SPEED_2X;
        }
        else if(word_eq(buf + ls, ke - ls, "sleep")) {
            if(word_eq(v, vn, "off")) s->sleep_min = 0;
            else if(word_eq(v, vn, "15")) s->sleep_min = 15;
            else if(word_eq(v, vn, "30")) s->sleep_min = 30;
            else if(word_eq(v, vn, "60")) s->sleep_min = 60;
        }
        else if(word_eq(buf + ls, ke - ls, "font")) {
            if(word_eq(v, vn, "inter")) s->font = RA_FONT_INTER;
            else if(word_eq(v, vn, "vibes")) s->font = RA_FONT_VIBES;
        }
        else if(word_eq(buf + ls, ke - ls, "hints")) {
            if(vn == 1 && v[0] >= '0' && v[0] <= '3') s->hints = v[0] - '0';
        }
        else if(word_eq(buf + ls, ke - ls, "transitions")) {
            if(word_eq(v, vn, "instant")) s->transitions = RA_TRANS_INSTANT;
            else if(word_eq(v, vn, "slide")) s->transitions = RA_TRANS_SLIDE;
        }
        else if(word_eq(buf + ls, ke - ls, "accent")) {
            if(word_eq(v, vn, "blue")) s->accent = RA_ACCENT_BLUE;
            else if(word_eq(v, vn, "teal")) s->accent = RA_ACCENT_TEAL;
            else if(word_eq(v, vn, "indigo")) s->accent = RA_ACCENT_INDIGO;
        }
        else if(word_eq(buf + ls, ke - ls, "words")) {
            if(word_eq(v, vn, "off")) s->words = 0;
            else if(word_eq(v, vn, "on")) s->words = 1;
        }
        else if(word_eq(buf + ls, ke - ls, "orientation")) {
            s->orientation = ra_orient_parse(v, vn);
        }
    }
}

static int put_str(char *buf, int cap, int o, const char *t)
{
    if(o < 0) return o;
    int m = 0;
    while(t[m]) m++;
    if(o + m + 1 > cap) return -1;
    for(int k = 0; k < m; k++) buf[o + k] = t[k];
    buf[o + m] = 0;
    return o + m;
}

int ra_settings_write(const ra_settings_t *s, char *buf, int cap)
{
    if(s == NULL || buf == NULL) return 0;
    int o = ra_theme_format(s->theme, buf, cap);
    if(o <= 0) return 0;
    if(!s->figures_on) o = put_str(buf, cap, o, "figures=off\n");
    if(s->speed == RA_SPEED_HALF) o = put_str(buf, cap, o, "speed=0.5\n");
    else if(s->speed == RA_SPEED_2X) o = put_str(buf, cap, o, "speed=2\n");
    if(s->sleep_min == 15) o = put_str(buf, cap, o, "sleep=15\n");
    else if(s->sleep_min == 30) o = put_str(buf, cap, o, "sleep=30\n");
    else if(s->sleep_min == 60) o = put_str(buf, cap, o, "sleep=60\n");
    if(s->font == RA_FONT_INTER) o = put_str(buf, cap, o, "font=inter\n");
    if(s->transitions == RA_TRANS_INSTANT) o = put_str(buf, cap, o, "transitions=instant\n");
    if(s->hints != RA_HINTS_ALL) {
        char hl[] = "hints=0\n";
        hl[6] = (char)('0' + (s->hints & RA_HINTS_ALL));
        o = put_str(buf, cap, o, hl);
    }
    if(!s->words) o = put_str(buf, cap, o, "words=off\n");
    if(s->orientation == RA_ORIENT_PORTRAIT) o = put_str(buf, cap, o, "orientation=portrait\n");
    else if(s->orientation == RA_ORIENT_LANDSCAPE) o = put_str(buf, cap, o, "orientation=landscape\n");
    if(s->accent == RA_ACCENT_TEAL) o = put_str(buf, cap, o, "accent=teal\n");
    else if(s->accent == RA_ACCENT_INDIGO) o = put_str(buf, cap, o, "accent=indigo\n");
    if(o < 0) { buf[0] = 0; return 0; }
    return o;
}

static int map_color(const ra_palette_t *from, const ra_palette_t *to, lv_color_t c, lv_color_t *out)
{
    const uint32_t *f = (const uint32_t *)from;
    const uint32_t *t = (const uint32_t *)to;
    for(int k = 0; k < RA_THEME_RECOLOR_FIELDS; k++) {
        if(lv_color_eq(c, lv_color_hex(f[k]))) {
            *out = lv_color_hex(t[k]);
            return 1;
        }
    }
    return 0;
}

static int recolor_obj(lv_obj_t *obj, const ra_palette_t *from, const ra_palette_t *to,
                       unsigned *visited, int top)
{
    /* A subtree with its own palette (ra_theme_own: the Settings panel in
     * the reader) restyles itself. Walking it again from this palette maps
     * its already-switched colours a second time (a dark value that equals
     * some light field becomes that field's dark value): the wrong colours
     * a theme switch left behind. */
    if(!top && lv_obj_has_flag(obj, RA_THEME_OWN_FLAG)) return 0;
    static const lv_style_prop_t props[4] = {
        LV_STYLE_BG_COLOR, LV_STYLE_TEXT_COLOR, LV_STYLE_BORDER_COLOR, LV_STYLE_IMAGE_RECOLOR
    };
    static const lv_style_selector_t sels[6] = {
        LV_PART_MAIN | LV_STATE_DEFAULT,
        LV_PART_MAIN | LV_STATE_PRESSED,
        LV_PART_MAIN | LV_STATE_CHECKED,
        LV_PART_MAIN | LV_STATE_CHECKED | LV_STATE_PRESSED,
        LV_PART_INDICATOR | LV_STATE_DEFAULT,
        LV_PART_SCROLLBAR | LV_STATE_DEFAULT,
    };
    int writes = 0;
    for(int s = 0; s < 6; s++) {
        for(int p = 0; p < 4; p++) {
            lv_style_value_t v;
            if(lv_obj_get_local_style_prop(obj, props[p], &v, sels[s]) != LV_STYLE_RES_FOUND) continue;
            lv_color_t nc;
            if(!map_color(from, to, v.color, &nc)) continue;
            if(lv_color_eq(nc, v.color)) continue;
            lv_style_value_t nv;
            nv.color = nc;
            lv_obj_set_local_style_prop(obj, props[p], nv, sels[s]);
            writes++;
        }
    }
    if(++*visited % 8 == 0) ra_w_yield();
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) {
        writes += recolor_obj(lv_obj_get_child(obj, (int32_t)i), from, to, visited, 0);
    }
    return writes;
}

void ra_theme_own(lv_obj_t *obj)
{
    if(obj) lv_obj_add_flag(obj, RA_THEME_OWN_FLAG);
}

int ra_theme_recolor_tree(lv_obj_t *obj, const ra_palette_t *from, const ra_palette_t *to)
{
    if(obj == NULL || from == NULL || to == NULL || from == to) return 0;
    /* Only color values change in this walk. Keep the existing layout
     * and repaint the subtree once. There is no event dispatch here. */
    unsigned visited = 0;
    lv_display_t *display = lv_obj_get_display(obj);
    lv_display_enable_invalidation(display, false);
    lv_obj_enable_style_refresh(false);
    int writes = recolor_obj(obj, from, to, &visited, 1);
    lv_obj_enable_style_refresh(true);
    lv_display_enable_invalidation(display, true);
    ra_skin_tree(obj);          /* into Classic: hook the gloss bodies once */
    lv_obj_invalidate(obj);
    ra_w_yield();
    return writes;
}
