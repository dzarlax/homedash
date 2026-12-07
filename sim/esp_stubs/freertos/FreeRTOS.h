#pragma once
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(x) (x)
typedef void *TaskHandle_t;
typedef void *SemaphoreHandle_t;

#include <cstddef>
struct alignas(std::max_align_t) StaticSemaphore_t { unsigned char storage[128]; };
