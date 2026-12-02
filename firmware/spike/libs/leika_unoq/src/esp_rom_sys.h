#pragma once
#include <zephyr/kernel.h>
inline void esp_rom_delay_us(uint32_t us) { k_busy_wait(us); }
