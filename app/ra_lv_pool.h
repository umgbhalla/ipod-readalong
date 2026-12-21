/*
 * ra_lv_pool.h - LVGL's heap in OS heap blocks (see ra_lv_conf.h).
 *
 * LVGL's own allocator (TLSF) keeps working; only its memory comes from
 * hb_os_alloc instead of the app's .bss: a 64 KB first pool at lv_init and
 * the rest added before the UI is built, in as few blocks as the heap
 * allows. Every block is freed by ra_lv_pool_free at unload, after the last
 * LVGL call. Included by LVGL itself (LV_MEM_POOL_INCLUDE): no LVGL types.
 */
#ifndef RA_LV_POOL_H
#define RA_LV_POOL_H

#include <stddef.h>
#include <stdint.h>

/* The LVGL pool the SDK used to reserve in .bss. */
#define RA_LV_POOL_TOTAL (640U * 1024U)

/* LV_MEM_POOL_ALLOC: LVGL's first pool, called once from lv_init. */
void *ra_lv_pool_first(size_t bytes);
/* Add pools up to RA_LV_POOL_TOTAL; returns the bytes LVGL now has. */
uint32_t ra_lv_pool_grow(void);
/* Unload, after every LVGL call: give each block back to the OS heap. */
void ra_lv_pool_free(void);
/* The heap at the first app allocation (before LVGL's first pool). */
void ra_lv_pool_launch_heap(uint32_t *largest, uint32_t *free_bytes);

#endif
