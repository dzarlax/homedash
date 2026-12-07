#pragma once
#define ESP_LOG_NONE 0
#include <cstdio>
void capture_log_info(const char *, const char *, ...);
#define ESP_LOGI(tag, ...) capture_log_info(tag, __VA_ARGS__)
#define ESP_LOGE(...) ((void)0)
void esp_log_level_set(const char *, int);
int esp_log_level_get(const char *);
