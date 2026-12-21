#pragma once
#include <stdint.h>
#include <stdbool.h>
uint32_t hb_time_uptime_ms(void);
uint32_t hb_time_uptime_us(void);
uint32_t hb_battery_voltage_mv(void);
uint32_t hb_battery_level_0_to_15(void);
uint32_t hb_battery_charger_state(void);
void hb_trace_log(const char *, uint32_t, uint32_t);
