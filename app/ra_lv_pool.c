/* ra_lv_pool.c - LVGL's heap in OS heap blocks. See ra_lv_pool.h. */
#include "ra_lv_pool.h"
#include "hb_heap.h"
#include "lvgl.h"

#define RA_LV_MAX_POOLS 8
#define RA_LV_MIN_PIECE (64U * 1024U)

static void *s_block[RA_LV_MAX_POOLS];
static uint32_t s_bytes[RA_LV_MAX_POOLS];
static int s_count;
static uint32_t s_launch_largest, s_launch_free;

void *ra_lv_pool_first(size_t bytes)
{
    /* The first app code that allocates: the heap as the app found it. */
    s_launch_largest = hb_os_heap_largest();
    s_launch_free = hb_os_heap_free();
    void *p = hb_os_alloc((uint32_t)bytes);
    if (p) {
        s_block[0] = p;
        s_bytes[0] = (uint32_t)bytes;
        s_count = 1;
    }
    return p;
}

void ra_lv_pool_launch_heap(uint32_t *largest, uint32_t *free_bytes)
{
    if (largest) *largest = s_launch_largest;
    if (free_bytes) *free_bytes = s_launch_free;
}

uint32_t ra_lv_pool_grow(void)
{
    uint32_t have = 0;
    for (int i = 0; i < s_count; ++i) have += s_bytes[i];
    uint32_t piece = RA_LV_POOL_TOTAL - have;
    while (have < RA_LV_POOL_TOTAL && s_count < RA_LV_MAX_POOLS) {
        uint32_t want = RA_LV_POOL_TOTAL - have;
        if (piece > want) piece = want;
        void *p = hb_os_alloc(piece);
        if (!p) {
            if (piece <= RA_LV_MIN_PIECE) break;
            piece /= 2u;                       /* a fragmented heap: smaller pieces */
            if (piece < RA_LV_MIN_PIECE) piece = RA_LV_MIN_PIECE;
            continue;
        }
        if (!lv_mem_add_pool(p, piece)) {
            hb_os_free(p);
            break;
        }
        s_block[s_count] = p;
        s_bytes[s_count] = piece;
        s_count++;
        have += piece;
    }
    return have;
}

void ra_lv_pool_free(void)
{
    for (int i = s_count - 1; i >= 0; --i) {
        if (s_block[i]) hb_os_free(s_block[i]);
        s_block[i] = 0;
        s_bytes[i] = 0;
    }
    s_count = 0;
}
