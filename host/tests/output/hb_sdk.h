#pragma once
#include <stdint.h>
#include <stdbool.h>
uint32_t hb_time_uptime_ms(void);
uint32_t hb_time_uptime_us(void);
void hb_trace_log(const char *, uint32_t, uint32_t);
