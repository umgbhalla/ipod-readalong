/*
 * ra_theme.c — Light/Dark palettes and the one-shot recolour walk.
 * See ra_theme.h. Only lvgl.h + stdint.h; no libc.
 *
 * Contrast (WCAG 2 relative luminance; every pair is a mock selftest check,
 * docs/ux/polish-spec.md section 3):           light    dark
 *   ink_body on paper (book text, >= 7)         12.11   11.03
 *   ink on paper (titles, >= 7)                 13.37   14.67
 *   mark_ink on mark_tint (current text, >= 7)  13.31   11.04
 *   mark_bar vs paper / tint (>= 3)              5.88 / 5.20   8.22 / 5.92
 *   ink_soft on paper / surface (>= 4.5)         5.12 / 4.63   6.65 / 6.00
 *   accent on paper / surface (>= 4.5)           5.89 / 5.34   8.21 / 7.42
 *   on_accent on accent_fill (>= 4.5)            6.44    6.97
 *   line_strong, ink_faint on paper (>= 3)       3.57, 3.76    3.65, 3.61
 *   warn on paper (>= 4.5)                       5.49    7.88
 * The highlight is a light tint behind the sentence plus a 4 px bar in the
 * margin: the bar carries the 3:1 against paper, the text on the tint 7:1.
 */
#include "ra_theme.h"
#include "ra_widgets.h"
#include "ra_depth.h"
#include "ra_skin.h"

static const ra_palette_t s_light = {
    .paper       = 0xF6F0E4u,
    .surface     = 0xEDE5D4u,
    .line        = 0xD6C9B0u,
    .line_strong = 0x887D69u,
    .ink         = 0x2A2520u,
    .ink_body    = 0x332C25u,
    .ink_soft    = 0x6E6455u,
    .ink_faint   = 0x857964u,
    .accent      = 0x4A5E73u,
    .accent_fill = 0x4A5E72u,
    .accent_down = 0x394A5Cu,
    .on_accent   = 0xFFFAF0u,
    .mark_tint   = 0xDCE4EBu,
    .mark_ink    = 0x1F1B17u,
    .mark_bar    = 0x4A5E74u,
    .track       = 0xDDD0B8u,
    .warn        = 0x9A4A1Eu,
    .toast_bg    = 0xE5DBC8u,   /* raised panel + line_strong border */
    .toast_ink   = 0x26211Cu,
    .cream       = 0xFFF9EEu,
    .check_ink   = 0x394A5Cu,
};

static const ra_palette_t s_dark = {
    .paper       = 0x1B1916u,
    .surface     = 0x25221Eu,
    .line        = 0x3A352Eu,
    .line_strong = 0x7A7163u,
    .ink         = 0xF2EADBu,
    .ink_body    = 0xD6CCBAu,
    .ink_soft    = 0xA99E8Cu,
    .ink_faint   = 0x7A7062u,
    .accent      = 0x9DB4CCu,
    .accent_fill = 0x3D5166u,   /* deep slate + light text: never reads disabled */
    .accent_down = 0x2C3B4Bu,
    .on_accent   = 0xF4ECDEu,
    .mark_tint   = 0x2A3440u,
    .mark_ink    = 0xF6EFE2u,
    .mark_bar    = 0x9DB4CDu,
    .track       = 0x3A342Cu,
    .warn        = 0xE0A070u,
    .toast_bg    = 0x36312Au,
    .toast_ink   = 0xF3EBDCu,
    .cream       = 0xFFF9EEu,
    .check_ink   = 0x394A5Cu,   /* cream disc stays light: keep the dark ink */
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
};

static int s_theme = RA_THEME_LIGHT;

const ra_palette_t *ra_theme_palette(int theme)
{
    return theme == RA_THEME_DARK ? &s_dark : theme == RA_THEME_CLASSIC ? &s_classic : &s_light;
}

const ra_palette_t *ra_theme(void)
{
    return ra_theme_palette(s_theme);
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

const char *ra_theme_name(int theme)
{
    return theme == RA_THEME_DARK ? "dark" : theme == RA_THEME_CLASSIC ? "classic" : "light";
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
                       unsigned *visited)
{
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
        writes += recolor_obj(lv_obj_get_child(obj, (int32_t)i), from, to, visited);
    }
    return writes;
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
    int writes = recolor_obj(obj, from, to, &visited);
    lv_obj_enable_style_refresh(true);
    lv_display_enable_invalidation(display, true);
    ra_skin_tree(obj);          /* into Classic: hook the gloss bodies once */
    lv_obj_invalidate(obj);
    ra_w_yield();
    return writes;
}
