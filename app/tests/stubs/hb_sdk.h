/* Host stub of the NanoApps SDK surface used by app/ra_audio*.c. */
#ifndef HB_SDK_H
#define HB_SDK_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
bool     hb_fs_exists(const char *path);
uint32_t hb_fs_read(const char *path, void *buf, uint32_t max_size);
uint32_t hb_time_uptime_us(void);
uint32_t hb_time_uptime_ms(void);
void     hb_trace_log(const char *tag, uint32_t v1, uint32_t v2);
#endif
