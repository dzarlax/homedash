#pragma once
#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>
void photo_frame_ui_init(void);
void photo_frame_confirm_timezone(const char *timezone, const char *posix_timezone);
void photo_frame_network_init(const char *url, const char *key);
void photo_frame_update_network(const char *url, const char *key);
void photo_frame_apply_web_preferences(bool enabled, int idle_seconds,
                                       int interval_seconds);
// Call from the LVGL thread to bypass the idle delay for this session.
bool photo_frame_start_now(void);
bool photo_frame_touch(bool pressed);
// LVGL thread: reports whether a widget above the photo owns this point. Such
// presses go to LVGL and leave the photo on screen.
typedef bool (*photo_frame_touch_owner_cb_t)(int x, int y);
void photo_frame_set_touch_owner(photo_frame_touch_owner_cb_t owner);
// Call before wake-touch filtering on every input sample.
void photo_frame_observe_raw_touch(bool pressed);
void photo_frame_filter_touch(bool pressed, uint16_t x, uint16_t y,
                              lv_indev_data_t *data);
void photo_frame_reader_closed(void);
// LVGL thread: suspend photo updates and preserve the current frame beneath voice.
void photo_frame_set_voice_active(bool active);
bool photo_frame_pause_for_ota(void);
void photo_frame_resume_after_ota(void);

#ifdef SIMULATOR
void photo_frame_sim_accelerate(void);
bool photo_frame_sim_visible(void);
#endif
