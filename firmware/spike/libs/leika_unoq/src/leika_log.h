#pragma once
// Where Leika's ESP_LOG* lines go on the UNO Q. The sketch sets the sink (the Bridge's Monitor); null drops them.
#include <cstdarg>
namespace leika_log {
inline void (*sink)(char level, const char *tag, const char *fmt, va_list args) = nullptr;
inline void write(char level, const char *tag, const char *fmt, ...) {
    if (!sink) return;
    va_list args;
    va_start(args, fmt);
    sink(level, tag, fmt, args);
    va_end(args);
}
}  // namespace leika_log
