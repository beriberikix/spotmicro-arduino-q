#pragma once
// UNO Q stand-in for esp_timer_get_time(): microseconds since boot, 64-bit, from Zephyr's uptime clock.
#include <cstdint>
#include <zephyr/kernel.h>
inline int64_t esp_timer_get_time() { return (int64_t)k_ticks_to_us_floor64(k_uptime_ticks()); }
