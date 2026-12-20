#ifndef HB_HEAP_H
#define HB_HEAP_H
#include <stdint.h>
uint32_t hb_os_heap_largest(void);
void    *hb_os_alloc(uint32_t size);
void     hb_os_free(void *p);
#endif
