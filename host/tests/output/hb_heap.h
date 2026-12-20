#pragma once
#include <stdint.h>
uint32_t hb_os_heap_free(void);
uint32_t hb_os_heap_largest(void);
void *hb_os_alloc(uint32_t);
void hb_os_free(void *);
