// Log lines from any thread, printed to the Monitor by loop(). The control thread must never wait on the Bridge
// (the Monitor goes over it), so it only copies the line into this ring; a full ring drops the line and counts it.
#pragma once

#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <zephyr/kernel.h>

class LogQueue {
  public:
    static constexpr int LINES = 16, WIDTH = 120;

    void vprint(const char *prefix, const char *fmt, va_list args) {
        char line[WIDTH];
        int n = snprintf(line, sizeof line, "%s", prefix);
        if (n < 0) n = 0;
        if (n < WIDTH) vsnprintf(line + n, sizeof line - n, fmt, args);
        k_spinlock_key_t key = k_spin_lock(&_lock);
        if (_count == LINES) {
            _dropped++;
        } else {
            memcpy(_lines[(_head + _count) % LINES], line, WIDTH);
            _count++;
        }
        k_spin_unlock(&_lock, key);
    }

    void print(const char *fmt, ...) {
        va_list args;
        va_start(args, fmt);
        vprint("", fmt, args);
        va_end(args);
    }

    /** The oldest line, copied out; false when empty. */
    bool pop(char out[WIDTH], uint32_t &dropped) {
        k_spinlock_key_t key = k_spin_lock(&_lock);
        const bool any = _count > 0;
        if (any) {
            memcpy(out, _lines[_head], WIDTH);
            _head = (_head + 1) % LINES;
            _count--;
        }
        dropped = _dropped;
        _dropped = 0;
        k_spin_unlock(&_lock, key);
        return any;
    }

  private:
    struct k_spinlock _lock = {};
    char _lines[LINES][WIDTH];
    int _head = 0, _count = 0;
    uint32_t _dropped = 0;
};
