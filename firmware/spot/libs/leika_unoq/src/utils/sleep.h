#pragma once
// UNO Q replacement for Leika's utils/sleep.h: Zephyr's k_msleep already waits at least the time asked.
#include <cstdint>
#include <zephyr/kernel.h>
inline void sleepAtLeastMs(uint32_t ms) { k_msleep((int32_t)ms); }
