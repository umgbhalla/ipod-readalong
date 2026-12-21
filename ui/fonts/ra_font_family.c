/* ra_font_family.c - current font family (F8). Hand-written, see ra_fonts.h. */
#include "ra_fonts.h"
#include "ra_widgets.h"

static const lv_font_t *const k_roles[2][3] = {
    /* body               ui                    head */
    /* Controls are Inter 14 in both families (polish spec 4): only the book
     * text and the screen titles follow the Font setting. */
    { &ra_font_vibes14, &ra_font_ui14,       &ra_font_vibes20b },   /* RA_FONT_VIBES */
    { &ra_font_body16,  &ra_font_ui14,       &ra_font_head20 },     /* RA_FONT_INTER */
};

static int s_family = RA_FONT_VIBES;
const lv_font_t *ra_font_body = &ra_font_vibes14;
const lv_font_t *ra_font_ui = &ra_font_ui14;
const lv_font_t *ra_font_head = &ra_font_vibes20b;

void ra_font_family_set(int family)
{
    s_family = family == RA_FONT_INTER ? RA_FONT_INTER : RA_FONT_VIBES;
    ra_font_body = k_roles[s_family][0];
    ra_font_ui = k_roles[s_family][1];
    ra_font_head = k_roles[s_family][2];
}

const lv_font_t *ra_font_row(void)
{
    static lv_font_t row;          /* a copy of the descriptor, not of the glyphs */
    static int made;
    if(!made) {
        row = ra_font_body16;
        made = 1;
    }
    return &row;
}

int ra_font_family_get(void)
{
    return s_family;
}

const lv_font_t *ra_font_family_font(int family, int role)
{
    if(role < 0 || role > 2) role = 1;
    return k_roles[family == RA_FONT_INTER ? RA_FONT_INTER : RA_FONT_VIBES][role];
}

static int restyle(lv_obj_t *obj, int from, unsigned *pending)
{
    int writes = 0;
    lv_style_value_t v;
    if(lv_obj_get_local_style_prop(obj, LV_STYLE_TEXT_FONT, &v, 0) == LV_STYLE_RES_FOUND) {
        for(int r = 0; r < 3; r++) {
            if(v.ptr == k_roles[from][r] && k_roles[from][r] != k_roles[s_family][r]) {
                lv_obj_set_style_text_font(obj, k_roles[s_family][r], 0);
                writes++;
                /* LVGL lays out the entire screen, including hidden panels.
                 * Bound both the style writes and the deferred layout. */
                if(++*pending == 10) {
                    ra_w_yield();
                    lv_obj_update_layout(obj);
                    ra_w_yield();
                    *pending = 0;
                }
                break;
            }
        }
    }
    uint32_t n = lv_obj_get_child_count(obj);
    for(uint32_t i = 0; i < n; i++)
        writes += restyle(lv_obj_get_child(obj, (int32_t)i), from, pending);
    return writes;
}

int ra_font_family_restyle(lv_obj_t *root, int from)
{
    if(root == NULL) return 0;
    from = from == RA_FONT_INTER ? RA_FONT_INTER : RA_FONT_VIBES;
    if(from == s_family) return 0;
    /* The reader and library roots cover the display. Avoid accumulating
     * invalid areas for each label. LVGL counts nested suspensions. */
    lv_display_t *display = lv_obj_get_display(root);
    lv_display_enable_invalidation(display, false);
    unsigned pending = 0;
    int writes = restyle(root, from, &pending);
    if(pending) ra_w_yield();
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(root);
    return writes;
}
