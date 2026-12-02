#pragma once
// UNO Q stand-in for ESP-IDF logging: forwards to leika_log's sink. Verbose and debug lines are dropped.
#include <leika_log.h>
#define ESP_LOGE(tag, ...) leika_log::write('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) leika_log::write('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) leika_log::write('I', tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) ((void)0)
#define ESP_LOGV(tag, ...) ((void)0)
