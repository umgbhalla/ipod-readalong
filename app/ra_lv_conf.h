/*
 * ra_lv_conf.h - the SDK's LVGL configuration with LVGL's heap moved out of
 * the app image.
 *
 * The resident loads the app (code + data + .bss) only when the OS heap's
 * largest-free-block query reads at least span + alignment + 256 KB, and
 * that query (0x0800cbb8 -> 0x0801c7a4) returns 1 << the highest non-empty
 * TLSF bin: powers of two only. With LVGL's 640 KB pool in .bss the span
 * needed a free 2 MiB block, which the nano loses after some use (it then
 * reads 1 MiB and the icon does nothing). Here LVGL's first pool is a small
 * OS heap block taken at lv_init and the rest is added in pieces
 * (ra_lv_pool.c), all freed at unload, so the span fits the 1 MiB class.
 * app/Makefile points LV_CONF_PATH here; build_nanoapp.sh checks the span.
 */
#include RA_SDK_LV_CONF

#undef LV_MEM_SIZE
#define LV_MEM_SIZE (64U * 1024U)
/* TLSF sizes its bins from LV_MEM_SIZE + this, and refuses a larger pool or
 * block: without it lv_mem_add_pool rejects every piece over 64 KB. */
#undef LV_MEM_POOL_EXPAND_SIZE
#define LV_MEM_POOL_EXPAND_SIZE (576U * 1024U)
#define LV_MEM_POOL_INCLUDE RA_LV_POOL_INC
#define LV_MEM_POOL_ALLOC ra_lv_pool_first
