/* ra_widgets.c — shared chrome components, see ra_widgets.h. */
#include "ra_widgets.h"
#include "src/misc/lv_text_private.h"   /* the line breaks lv_label uses */

#define HEX(c) lv_color_hex(c)
#define PAL (ra_theme())

static void (*yield_cb)(void);

void ra_w_set_yield(void (*callback)(void))
{
    yield_cb = callback;
}

void ra_w_yield(void)
{
    if(yield_cb) yield_cb();
}

/* Split long input and software drawing passes. No timer or idle work.
 * Many buttons draw in one batch, so limit handoffs by elapsed time. */
static void checkpoint(void)
{
    static uint32_t last;
    uint32_t now = lv_tick_get();
    if(now - last < 8) return;
    last = now;
    ra_w_yield();
}

static void before_draw(lv_event_t *e)
{
    (void)e;
    checkpoint();
}

static void plain(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE);
}

lv_obj_t *ra_w_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg, lv_opa_t opa)
{
    lv_obj_t *o = lv_obj_create(parent);
    plain(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, HEX(bg), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    return o;
}

lv_obj_t *ra_w_label(lv_obj_t *parent, int x, int y, int w, int h, const char *text,
                     const lv_font_t *font, uint32_t color, lv_label_long_mode_t mode,
                     lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, HEX(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_long_mode(l, mode);
    lv_label_set_text(l, text ? text : "");
    return l;
}

lv_obj_t *ra_w_icon(lv_obj_t *parent, int x, int y, int icon, int px, uint32_t color)
{
    lv_obj_t *im = lv_image_create(parent);
    plain(im);
    lv_obj_remove_flag(im, LV_OBJ_FLAG_CLICKABLE);
    const lv_image_dsc_t *d = ra_icon(icon, px);
    if(d) lv_image_set_src(im, d);
    lv_obj_set_pos(im, x, y);
    lv_obj_set_size(im, px, px);
    lv_obj_set_style_image_recolor(im, HEX(color), 0);
    lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
    return im;
}

int ra_w_icon_set(lv_obj_t *img, int icon, int px)
{
    if(img == NULL) return 0;
    const lv_image_dsc_t *d = ra_icon(icon, px);
    if(d == NULL || lv_image_get_src(img) == (const void *)d) return 0;
    lv_image_set_src(img, d);
    return 1;
}

lv_obj_t *ra_w_button(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *b = lv_button_create(parent);
    plain(b);
    lv_obj_add_event_cb(b, before_draw, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    return b;
}

static void mirror(lv_obj_t *obj, lv_state_t st)
{
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(obj, (int32_t)i);
        if(lv_obj_has_flag(c, LV_OBJ_FLAG_CLICKABLE)) continue;   /* its own control */
        lv_state_t cur = lv_obj_get_state(c) & (LV_STATE_PRESSED | LV_STATE_CHECKED);
        if(cur != st) {
            lv_state_t add = st & (lv_state_t)~cur, rem = cur & (lv_state_t)~st;
            if(add) lv_obj_add_state(c, add);
            if(rem) lv_obj_remove_state(c, rem);
        }
        mirror(c, st);
    }
}

static void state_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    if(b != lv_event_get_target(e)) return;
    checkpoint();
    mirror(b, lv_obj_get_state(b) & (LV_STATE_PRESSED | LV_STATE_CHECKED));
    checkpoint();
}

void ra_w_follow_state(lv_obj_t *btn)
{
    if(btn) lv_obj_add_event_cb(btn, state_cb, LV_EVENT_STATE_CHANGED, NULL);
}

void ra_w_pressable(lv_obj_t *btn, uint32_t pressed_bg)
{
    if(btn == NULL) return;
    lv_obj_set_style_bg_color(btn, HEX(pressed_bg), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_STATE_PRESSED);
    ra_w_follow_state(btn);
}

void ra_w_text_states(lv_obj_t *label, uint32_t normal, uint32_t active)
{
    lv_obj_set_style_text_color(label, HEX(normal), 0);
    lv_obj_set_style_text_color(label, HEX(active), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(label, HEX(active), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(label, HEX(active), LV_STATE_CHECKED | LV_STATE_PRESSED);
}

void ra_w_icon_states(lv_obj_t *img, uint32_t normal, uint32_t active)
{
    lv_obj_set_style_image_recolor(img, HEX(normal), 0);
    lv_obj_set_style_image_recolor(img, HEX(active), LV_STATE_PRESSED);
    lv_obj_set_style_image_recolor(img, HEX(active), LV_STATE_CHECKED);
    lv_obj_set_style_image_recolor(img, HEX(active), LV_STATE_CHECKED | LV_STATE_PRESSED);
}

lv_obj_t *ra_w_top_bar(lv_obj_t *parent)
{
    lv_obj_t *bar = ra_w_box(parent, 0, 0, 240, RA_W_BAR_H, PAL->surface, LV_OPA_COVER);
    /* The rule is a child box, not a border: an LVGL border shifts every
     * child by its width, and the hitboxes must sit at exact pixels. */
    ra_w_rule(bar, 0, RA_W_BAR_H - 1, 240);
    return bar;
}

lv_obj_t *ra_w_back_button(lv_obj_t *bar, const char *text, lv_obj_t **out_label)
{
    lv_obj_t *b = ra_w_button(bar, 0, 0, RA_W_BACK_W, RA_W_BAR_H);
    lv_obj_t *im = ra_w_icon(b, 8, 12, RA_ICON_BACK, 20, PAL->accent);
    ra_w_icon_states(im, PAL->accent, PAL->on_accent);
    int lh = lv_font_get_line_height(RA_W_FONT_UI);
    lv_obj_t *l = ra_w_label(b, 30, (RA_W_BAR_H - lh) / 2, RA_W_BACK_W - 30 - 2, lh, text, RA_W_FONT_UI,
                             PAL->accent, LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_LEFT);
    ra_w_text_states(l, PAL->accent, PAL->on_accent);
    ra_w_pressable(b, PAL->accent_fill);
    if(out_label) *out_label = l;
    return b;
}

lv_obj_t *ra_w_icon_button(lv_obj_t *parent, int x, int y, int w, int h, int icon, int px,
                           uint32_t color, lv_obj_t **out_icon)
{
    lv_obj_t *b = ra_w_button(parent, x, y, w, h);
    lv_obj_t *im = ra_w_icon(b, (w - px) / 2, (h - px) / 2, icon, px, color);
    ra_w_icon_states(im, color, PAL->on_accent);
    ra_w_pressable(b, PAL->accent_fill);
    if(out_icon) *out_icon = im;
    return b;
}

lv_obj_t *ra_w_panel_title(lv_obj_t *bar, const char *text)
{
    /* Every screen names itself the same way: Inter SemiBold 20, centred
     * on the screen (x 120) in 64..176, whatever the book font, with or
     * without a Back button on its left. */
    const lv_font_t *f = RA_W_FONT_TITLE;
    int lh = lv_font_get_line_height(f);
    return ra_w_label(bar, RA_W_TITLE_X, (RA_W_BAR_H - lh) / 2, RA_W_TITLE_W, lh, text, f, PAL->ink,
                      LV_LABEL_LONG_MODE_CLIP, LV_TEXT_ALIGN_CENTER);
}

lv_obj_t *ra_w_segment(lv_obj_t *parent, int x, int y, int w, const char *text,
                       const lv_font_t *font, int icon, lv_obj_t **out_label, lv_obj_t **out_icon)
{
    const ra_palette_t *p = PAL;
    lv_obj_t *b = ra_w_button(parent, x, y, w, RA_W_SEG_H);
    lv_obj_set_style_radius(b, RA_W_SEG_R, 0);
    lv_obj_set_style_bg_color(b, HEX(p->surface), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, HEX(p->line_strong), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_opa(b, LV_OPA_TRANSP, LV_STATE_CHECKED);
    lv_obj_set_style_border_opa(b, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, HEX(p->accent_fill), LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(b, HEX(p->accent_fill), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, HEX(p->accent_down), LV_STATE_CHECKED | LV_STATE_PRESSED);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(b, 4, 0);
    lv_obj_t *im = NULL, *l = NULL;
    if(icon >= 0) {
        im = ra_w_icon(b, 0, 0, icon, 16, p->ink);
        ra_w_icon_states(im, p->ink, p->on_accent);
    }
    if(text != NULL) {
        l = lv_label_create(b);
        lv_obj_remove_style_all(l);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(l, font ? font : RA_W_FONT_UI, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text(l, text);
        ra_w_text_states(l, p->ink, p->on_accent);
    }
    ra_w_follow_state(b);
    if(out_label) *out_label = l;
    if(out_icon) *out_icon = im;
    return b;
}

int ra_w_set_checked(lv_obj_t *btn, int on)
{
    if(btn == NULL) return 0;
    int cur = lv_obj_has_state(btn, LV_STATE_CHECKED) ? 1 : 0;
    if(cur == (on ? 1 : 0)) return 0;
    /* Segment states change paint only. LVGL otherwise refreshes every
     * property on every child. Keep the state event and one redraw. */
    lv_display_t *display = lv_obj_get_display(btn);
    lv_display_enable_invalidation(display, false);
    lv_obj_enable_style_refresh(false);
    if(on) lv_obj_add_state(btn, LV_STATE_CHECKED);
    else lv_obj_remove_state(btn, LV_STATE_CHECKED);
    lv_obj_enable_style_refresh(true);
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(btn);
    return 1;
}

lv_obj_t *ra_w_rule(lv_obj_t *parent, int x, int y, int w)
{
    return ra_w_box(parent, x, y, w, 1, PAL->line, LV_OPA_COVER);
}

int ra_w_fit_text(char *out, int cap, const char *text, const lv_font_t *font, int width, int max_lines)
{
    if(out == NULL || cap < 8) return 0;
    if(text == NULL) text = "";
    if(max_lines < 1) max_lines = 1;
    lv_text_attributes_t attrs;
    lv_text_attributes_init(&attrs);
    attrs.max_width = width;
    /* Keep whole lines as LVGL's WRAP would break them... */
    const char *p = text;
    for(int line = 0; line < max_lines - 1 && *p; line++) {
        uint32_t n = lv_text_get_next_line(p, LV_TEXT_LEN_MAX, font, NULL, &attrs);
        if(n == 0) break;
        p += n;
    }
    uint32_t last = *p ? lv_text_get_next_line(p, LV_TEXT_LEN_MAX, font, NULL, &attrs) : 0;
    if(p[last] == '\0' && (int)lv_strlen(text) < cap) {
        lv_strlcpy(out, text, (size_t)cap);
        return 0;
    }
    /* ...then cut the last one at a word that leaves room for "…". */
    static const char ell[] = "\xE2\x80\xA6";
    int head = (int)(p - text);
    if(head > cap - 8) head = cap - 8;
    while(head > 0 && ((unsigned char)text[head] & 0xC0) == 0x80) head--;
    lv_memcpy(out, text, (size_t)head);
    attrs.max_width = width - ra_w_text_w(ell, font);
    uint32_t k = attrs.max_width > 0 ? lv_text_get_next_line(p, LV_TEXT_LEN_MAX, font, NULL, &attrs) : 0;
    int m = (int)k;
    while(m > 0 && (p[m - 1] == ' ' || p[m - 1] == '\n' || p[m - 1] == ',' || p[m - 1] == ';')) m--;
    if(head + m + 4 > cap) m = cap - head - 4;
    while(m > 0 && ((unsigned char)p[m] & 0xC0) == 0x80) m--;
    lv_memcpy(out + head, p, (size_t)m);
    lv_memcpy(out + head + m, ell, sizeof(ell));
    return 1;
}

int ra_w_text_w(const char *text, const lv_font_t *font)
{
    lv_point_t sz;
    lv_text_get_size(&sz, text ? text : "", font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return (int)sz.x;
}

/* ---- Section 13 press guard and scroll clamp ------------------------------ */

static void tap_track_cb(lv_event_t *e)
{
    ra_w_tap_t *t = lv_event_get_user_data(e);
    lv_indev_t *indev = lv_indev_active();
    if(t == NULL || indev == NULL) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if(lv_event_get_code(e) == LV_EVENT_PRESSED) {
        t->p0 = p;
        t->t0 = lv_tick_get();
        t->down = 1;
        t->moved = 0;
        return;
    }
    if(!t->down) return;
    int32_t dx = p.x - t->p0.x, dy = p.y - t->p0.y;
    if(dx < 0) dx = -dx;
    if(dy < 0) dy = -dy;
    if(dx >= RA_W_TAP_SLOP || dy >= RA_W_TAP_SLOP) t->moved = 1;
}

void ra_w_tap_track(lv_obj_t *btn, ra_w_tap_t *t)
{
    if(btn == NULL || t == NULL) return;
    lv_obj_add_event_cb(btn, tap_track_cb, LV_EVENT_PRESSED, t);
    lv_obj_add_event_cb(btn, tap_track_cb, LV_EVENT_PRESSING, t);
    lv_obj_add_event_cb(btn, tap_track_cb, LV_EVENT_RELEASED, t);
}

int ra_w_tap_ok(ra_w_tap_t *t)
{
    if(t == NULL || lv_indev_active() == NULL) return 1;   /* no pointer: a synthetic click */
    int down = t->down;
    t->down = 0;
    if(!down) return 1;
    if(t->moved) return 0;
    return lv_tick_elaps(t->t0) < RA_W_HOLD_MS;
}

static void no_overscroll_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    if(o == NULL) return;
    int32_t st = lv_obj_get_scroll_top(o);
    int32_t sb = lv_obj_get_scroll_bottom(o);
    if(st < 0) {
        lv_obj_scroll_by(o, 0, st, LV_ANIM_OFF);
        return;
    }
    if(sb < 0) {
        int32_t d = -sb;
        if(d > st) d = st;          /* content shorter than the list: stop at the top */
        if(d > 0) lv_obj_scroll_by(o, 0, d, LV_ANIM_OFF);
    }
}

void ra_w_no_overscroll(lv_obj_t *list)
{
    if(list != NULL) lv_obj_add_event_cb(list, no_overscroll_cb, LV_EVENT_SCROLL, NULL);
}
