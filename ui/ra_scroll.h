/* One vertical gesture model. Offsets and velocities increase towards the
 * end of the content. Time is the LVGL tick, including across its wrap. */
#ifndef RA_SCROLL_H
#define RA_SCROLL_H

#include "lvgl.h"

/* RC6 can issue a second callback immediately after a slow draw. Leave
 * room for jitter at 60 Hz without advancing the same pulse twice. */
#define RA_SCROLL_TICK_MS 12
#define RA_SCROLL_SAMPLES 8

typedef struct {
    int32_t origin, finger;
    int16_t y[RA_SCROLL_SAMPLES];
    uint32_t t[RA_SCROLL_SAMPLES];
    unsigned count;
    int64_t pos_m;
    int32_t speed;
} ra_scroll_t;

void ra_scroll_press(ra_scroll_t *s, int32_t pos, int32_t y);
int32_t ra_scroll_drag(ra_scroll_t *s, int32_t y, int32_t max, bool elastic);
uint32_t ra_scroll_lift_age(const ra_scroll_t *s);
bool ra_scroll_release(ra_scroll_t *s, int32_t pos, int32_t max);
bool ra_scroll_coast(ra_scroll_t *s, uint32_t dt, int32_t max, bool elastic, int32_t *pos);
int32_t ra_scroll_ease(int32_t from, int32_t to, uint32_t elapsed, uint32_t duration);

/* An LVGL list uses the same gesture model. The owner keeps horizontal
 * navigation and may reserve a pull from one end to dismiss a panel. */
enum { RA_PULL_NONE, RA_PULL_TOP, RA_PULL_BOTTOM };
typedef struct {
    lv_obj_t *view, *edges, *thumb, *header;
    ra_scroll_t track;
    lv_timer_t *timer;
    lv_point_t press;
    int32_t pos, max, bounce_from, bounce_to;
    uint32_t start, last;
    uint8_t pull, down, dragging, caught, returning, placing;
} ra_list_t;

void ra_list_init(ra_list_t *list, lv_obj_t *view, int pull);
void ra_list_stop(ra_list_t *list);
bool ra_list_input(ra_list_t *list, lv_event_code_t code, lv_point_t p);
bool ra_list_busy(const ra_list_t *list);
/* Index the retained row slots from one row above the visible section.
 * The offset is measured from the top of the entire list. */
int ra_list_first(const ra_list_t *list, int top, int row_height, int count, int slots);

#endif
