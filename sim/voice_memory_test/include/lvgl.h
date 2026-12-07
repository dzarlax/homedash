#pragma once
#include <cstdint>
struct lv_obj_t {};
struct lv_timer_t {};
struct lv_indev_data_t {};
lv_obj_t *lv_screen_active();
lv_timer_t *lv_timer_create(void (*)(lv_timer_t *), uint32_t, void *);
