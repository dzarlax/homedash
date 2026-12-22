#include "photo_frame.h"
#include "heap_diagnostics.h"
#include "photo_frame_client.h"
#include "ui_dashboard.h"
#include "ui_strings.h"
#include "weather_icons.h"
#ifndef SIMULATOR
#include "lvgl_port.h"
#else
bool lvgl_port_lock(int);
void lvgl_port_unlock(void);
#endif
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include <atomic>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {
enum job_kind { NONE, MANIFEST, FRAME, CONTEXT, CARD };
struct job_data {
  job_kind kind;
  unsigned generation;
  int64_t request_start_us;
  int buffer, version;
  char bound_frame[65];
  photo_frame_entry frame;
  photo_manifest manifest;
  photo_context context;
  photo_overlay_block card;
  uint8_t *staging;
  photo_result result;
  photo_diagnostic diagnostic;
  bool complete;
};
struct card_state { photo_overlay_block meta; uint8_t *pixels; lv_image_dsc_t desc; lv_obj_t *object; };
struct PhotoPayload {
  job_data job{}, active{}, completed{};
  photo_manifest manifest{};
  photo_context context{};
  card_state cards[3]{};
};
// Published once, never moved or freed while the UI/worker can reference it.
static std::atomic<PhotoPayload *> photo_storage{nullptr};
static PhotoPayload *photo_state() { return photo_storage.load(std::memory_order_acquire); }
static int64_t photo_storage_retry_us = 0;
static lv_timer_t *photo_timer = nullptr;
static std::atomic<bool> photo_network_ready{false};
static int64_t photo_worker_retry_us = 0;
static void reset_job(job_data &value) {
  value.~job_data();
  new (&value) job_data{};
}
static std::atomic<SemaphoreHandle_t> mutex{nullptr};
static SemaphoreHandle_t photo_control_mutex() {
  // Configuration and OTA control must survive optional PSRAM/heap failure.
  static StaticSemaphore_t storage;
  static SemaphoreHandle_t handle = xSemaphoreCreateMutexStatic(&storage);
  return handle;
}
static std::atomic<TaskHandle_t> worker{nullptr};
static std::atomic<unsigned> epoch{1};
static std::atomic<bool> paused{false}, busy{false};
static char bridge_url[128], bridge_key[64];
static char pending_bridge_url[128], pending_bridge_key[64];
static std::atomic<bool> network_update_pending{false};
static uint8_t *buffers[2] = {};
static lv_image_dsc_t descriptor[2] = {};
static lv_obj_t *overlay = nullptr, *image = nullptr;
static int displayed = -1;
static bool gesture = false, physical_down = false;
static bool voice_active = false;
static bool raw_touch_down = false, raw_touch_known = false, swallow_voice_release = false;
static bool touch_passthrough = false;
static photo_frame_touch_owner_cb_t touch_owner = nullptr;
static bool touch_started_in_photo = false, controls_visible = false;
static bool slideshow_paused = false, info_hidden = false, load_error = false;
static bool retry_requested = false, stale_refresh_pending = false;
static int touch_start_x = 0, touch_start_y = 0;
static int touch_last_x = 0, touch_last_y = 0;
static int touch_start_action = -1;
static bool touch_hold_opened = false, touch_hold_cancelled = false;
static int64_t touch_started_us = 0;
static constexpr int TOUCH_TAP_SLOP = 16;
static constexpr int64_t TOUCH_HOLD_US = 700000;
static int64_t controls_until = 0;
static lv_obj_t *control_bar = nullptr, *control_status = nullptr;
static lv_obj_t *control_buttons[6] = {}, *control_labels[6] = {};
static int64_t now();
static int64_t last_touch = 0, last_poll = 0, last_ready = 0, last_slide = 0,
               retry_after = 0;
static int retry_step = 0, idle_seconds = 300, interval_seconds = 60,
           stale_seconds = 900;
static bool web_photos_enabled = true;
static bool web_timing_enabled = false;
static char shown_id[65] = {};

static bool manifest_ready = false, protocol_negotiated = false;
static bool shown_in_manifest() {
  if (!manifest_ready || !shown_id[0]) return false;
  for (int i = 0; i < photo_state()->manifest.count; ++i)
    if (!strcmp(shown_id, photo_state()->manifest.frames[i].id)) return true;
  return false;
}

#ifdef SIMULATOR
static size_t sim_pixel_peak = 0;
#endif

struct pending_photo { bool ready; unsigned generation; int buffer; char id[65]; };
static pending_photo pending = {};
static int manual_target = -1;
static bool manual_target_pending = false;
static char manual_target_id[65] = {};
static void discard_pending() { pending = {}; }
static bool frame_in_manifest(const char *id) {
  if (!manifest_ready) return false;
  for (int i = 0; i < photo_state()->manifest.count; ++i) if (!strcmp(id, photo_state()->manifest.frames[i].id)) return true;
  return false;
}
static int64_t server_anchor = 0, monotonic_anchor = 0, context_poll = 0, card_retry = 0;
// Uptime of the last context request actually sent; context_poll may be moved
// earlier to schedule a poll, so throttling must not be based on it.
static int64_t context_requested = 0;
// An expired card stays on screen until the bridge sends its replacement (or
// drops the block), but not longer than this past its expiry, so a card cannot
// linger indefinitely while the bridge is unreachable.
static constexpr int64_t kCardStaleGraceS = 120;
static bool context_known = false;
static char confirmed_timezone[40] = {}, confirmed_posix_timezone[48] = {};
static lv_obj_t *clock_label = nullptr, *date_label = nullptr, *clock_panel = nullptr;
static lv_obj_t *clock_shadow[4] = {}, *date_shadow[4] = {};
static int last_minute = -1;
static constexpr int kInfoMargin = 24, kInfoMinWidth = 432, kInfoMaxWidth = 600;
static constexpr uint32_t kInfoAccent = 0xE8B26A, kInfoInk = 0x14181C;
static constexpr lv_opa_t kInfoMutedOpa = 166;
static lv_obj_t *info_panel = nullptr, *info_top = nullptr, *info_clock = nullptr, *info_weekday = nullptr, *info_day = nullptr,
                *info_divider = nullptr, *info_weather = nullptr, *info_weather_icon = nullptr, *info_weather_text = nullptr,
                *info_weather_range = nullptr, *info_event = nullptr, *info_event_text = nullptr, *info_event_status = nullptr,
                *info_event_note = nullptr, *info_caption = nullptr, *info_badge = nullptr, *info_caption_box = nullptr,
                *info_caption_text = nullptr;
static uint8_t *info_icon_pixels = nullptr;
static int info_icon_code = -1, info_width_key = -1;

static void render_info();
static void clear_info();
static const char *months[][12] = {{"января","февраля","марта","апреля","мая","июня","июля","августа","сентября","октября","ноября","декабря"},{"January","February","March","April","May","June","July","August","September","October","November","December"},{"januar","februar","mart","april","maj","jun","jul","avgust","septembar","oktobar","novembar","decembar"}};
static const char *days[][7] = {{"воскресенье","понедельник","вторник","среда","четверг","пятница","суббота"},{"Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"},{"nedelja","ponedeljak","utorak","sreda","četvrtak","petak","subota"}};
static int language_index(const char *locale) { return !strcmp(locale,"en") ? 1 : !strcmp(locale,"sr-Latn") ? 2 : 0; }
static void format_date(char *buf, size_t cap, int language, int day, int weekday, int month) {
  snprintf(buf, cap, "%s, %d %s", days[language][weekday], day, months[language][month]);
}
static void format_time(char *buf, size_t cap, int hour, int minute, bool twelve) {
  if (twelve) snprintf(buf, cap, "%d:%02d %s", hour % 12 ? hour % 12 : 12, minute, hour >= 12 ? "PM" : "AM");
  else snprintf(buf, cap, "%02d:%02d", hour, minute);
}
static void measure_clock_widths(int widths[6]) {
  static int cached[6] = {};
  if (cached[0]) { memcpy(widths, cached, sizeof(cached)); return; }
  char buf[128]; lv_point_t size;
  for (int lang = 0; lang < 3; ++lang) {
    int date_width = 0;
    for (int day = 1; day <= 31; ++day) for (int weekday = 0; weekday < 7; ++weekday) for (int month = 0; month < 12; ++month) {
      format_date(buf, sizeof(buf), lang, day, weekday, month);
      lv_text_get_size(&size, buf, &font_montserrat_16_cyr, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
      if (size.x > date_width) date_width = size.x;
    }
    for (int twelve = 0; twelve < 2; ++twelve) {
      int width = date_width;
      for (int minute = 0; minute < 1440; ++minute) {
        format_time(buf, sizeof(buf), minute / 60, minute % 60, twelve);
        lv_text_get_size(&size, buf, &font_photo_clock_80, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (size.x > width) width = size.x;
      }
      width += 34;
      widths[lang * 2 + twelve] = width < 144 ? 144 : width > 480 ? 480 : width;
    }
  }
  memcpy(cached, widths, sizeof(cached));
}
static int64_t server_now() { return server_anchor + (esp_timer_get_time() - monotonic_anchor) / 1000000; }
// LVGL invalidates even when HIDDEN or a text style is assigned its old value.
static void photo_set_visible(lv_obj_t *object, bool visible) {
  if (!object || lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) == !visible) return;
  if (visible) lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}
static void photo_set_text(lv_obj_t *label, const char *text) {
  if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}
static void photo_set_text_color(lv_obj_t *label, lv_color_t color) {
  if (!lv_color_eq(lv_obj_get_style_text_color(label, LV_PART_MAIN), color))
    lv_obj_set_style_text_color(label, color, 0);
}
static void clear_card(int i) {
  if (photo_state()->cards[i].object) lv_obj_delete(photo_state()->cards[i].object);
  if (photo_state()->cards[i].pixels) { lv_image_cache_drop(&photo_state()->cards[i].desc); heap_caps_free(photo_state()->cards[i].pixels); }
  photo_state()->cards[i] = {};
}
static int slot(const char *kind) { return !strcmp(kind, "weather") ? 0 : !strcmp(kind, "event") ? 1 : 2; }
static void clear_context() {
  for (int i = 0; i < 3; ++i) clear_card(i);
  if (clock_label) lv_obj_delete(clock_label);
  if (date_label) lv_obj_delete(date_label);
  for (int i = 0; i < 4; ++i) {
    if (clock_shadow[i]) lv_obj_delete(clock_shadow[i]);
    if (date_shadow[i]) lv_obj_delete(date_shadow[i]);
    clock_shadow[i] = date_shadow[i] = nullptr;
  }
  if (clock_panel) lv_obj_delete(clock_panel);
  clock_panel = nullptr;
  clock_label = date_label = nullptr; last_minute = -1; context_known = false; photo_state()->context = {};
  clear_info();
}
static void render_clock();
static void set_info_hidden(bool hidden) {
  info_hidden = hidden;
  for (int i = 0; i < 3; ++i) if (photo_state()->cards[i].object) {
    photo_set_visible(photo_state()->cards[i].object, !hidden);
  }
  lv_obj_t *objects[] = {clock_panel, clock_label, date_label,
                         clock_shadow[0], clock_shadow[1], clock_shadow[2], clock_shadow[3],
                         date_shadow[0], date_shadow[1], date_shadow[2], date_shadow[3]};
  if (hidden) {
    for (lv_obj_t *object : objects) photo_set_visible(object, false);
    photo_set_visible(info_panel, false); photo_set_visible(info_caption, false);
  } else if (photo_state()->context.version == 4) {
    render_info();
  } else {
    render_clock(); // Recheck time and timezone before revealing the clock.
  }
}
static void clear_controls() {
  if (control_bar) lv_obj_delete(control_bar);
  control_bar = control_status = nullptr;
  for (int i = 0; i < 6; ++i) control_buttons[i] = control_labels[i] = nullptr;
  controls_visible = false;
  controls_until = 0;
}
static void controls_raise() {
  if (!controls_visible || !control_bar) return;
  lv_obj_move_foreground(control_bar);
}
static const char *control_caption(int action) {
  switch (action) {
  case 0: return ui_text("Предыдущая");
  case 1: return ui_text("Следующая");
  case 2: return ui_text(slideshow_paused ? "Продолжить" : "Пауза");
  case 3: return ui_text(info_hidden ? "Показать данные" : "Скрыть данные");
  case 4: return ui_text("Повторить");
  default: return ui_text("Выйти");
  }
}
static void update_controls() {
  if (!control_bar) return;
  const int count = load_error ? 6 : 5;
  const int bar_width = 800, gap = 6, margin = 14;
  const int button_width = (bar_width - 2 * margin - gap * (count - 1)) / count;
  const int button_y = load_error ? 32 : 18;
  for (int i = 0; i < 6; ++i) {
    bool visible = i < count;
    photo_set_visible(control_buttons[i], visible);
    if (!visible) continue;
    int action = (i == count - 1) ? 5 : i;
    lv_obj_set_pos(control_buttons[i], margin + i * (button_width + gap), button_y);
    lv_obj_set_size(control_buttons[i], button_width, 48);
    photo_set_text(control_labels[i], control_caption(action));
  }
  if (load_error) {
    photo_set_visible(control_status, true);
    photo_set_text(control_status, ui_text("Не удалось загрузить фото"));
    lv_obj_set_width(control_status, bar_width - 2 * margin);
    if (lv_obj_get_style_text_align(control_status, LV_PART_MAIN) != LV_TEXT_ALIGN_CENTER)
      lv_obj_set_style_text_align(control_status, LV_TEXT_ALIGN_CENTER, 0);
  } else photo_set_visible(control_status, false);
  controls_raise();
}
static void show_controls() {
  if (!overlay) return;
  if (!control_bar) {
    control_bar = lv_obj_create(overlay);
    lv_obj_remove_style_all(control_bar);
    lv_obj_set_pos(control_bar, 112, 258);
    lv_obj_set_size(control_bar, 800, 84);
    lv_obj_set_style_bg_color(control_bar, lv_color_hex(0x080b10), 0);
    lv_obj_set_style_bg_opa(control_bar, 235, 0);
    lv_obj_set_style_radius(control_bar, 14, 0);
    lv_obj_set_style_border_width(control_bar, 1, 0);
    lv_obj_set_style_border_color(control_bar, lv_color_hex(0x71839a), 0);
    lv_obj_set_style_border_opa(control_bar, 120, 0);
    lv_obj_clear_flag(control_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(control_bar, LV_OBJ_FLAG_CLICKABLE);
    control_status = lv_label_create(control_bar);
    lv_obj_set_pos(control_status, 14, 2);
    lv_obj_set_style_text_color(control_status, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(control_status, &font_montserrat_16_cyr, 0);
    for (int i = 0; i < 6; ++i) {
      control_buttons[i] = lv_obj_create(control_bar);
      lv_obj_remove_style_all(control_buttons[i]);
      lv_obj_set_style_bg_color(control_buttons[i], lv_color_hex(0x263343), 0);
      lv_obj_set_style_bg_opa(control_buttons[i], 255, 0);
      lv_obj_set_style_border_color(control_buttons[i], lv_color_hex(0x71839a), 0);
      lv_obj_set_style_border_width(control_buttons[i], 1, 0);
      lv_obj_set_style_radius(control_buttons[i], 8, 0);
      lv_obj_clear_flag(control_buttons[i], LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_clear_flag(control_buttons[i], LV_OBJ_FLAG_CLICKABLE);
      control_labels[i] = lv_label_create(control_buttons[i]);
      lv_obj_set_style_text_color(control_labels[i], lv_color_hex(0xffffff), 0);
      lv_obj_set_style_text_font(control_labels[i], &font_montserrat_16_cyr, 0);
      lv_obj_set_style_text_align(control_labels[i], LV_TEXT_ALIGN_CENTER, 0);
      lv_obj_center(control_labels[i]);
    }
  }
  controls_visible = true;
  controls_until = now() + 5;
  update_controls();
}
static void render_clock() {
  if (photo_state()->context.version == 3 && !photo_state()->context.clock_enabled && clock_panel) { lv_obj_delete(clock_panel); clock_panel = nullptr; }
  if (!overlay || !context_known || !photo_state()->context.clock_enabled || !ui_dashboard_timezone_matches(photo_state()->context.timezone, confirmed_posix_timezone) || strcmp(confirmed_timezone, photo_state()->context.timezone)) {
    photo_set_visible(clock_panel, false);
    photo_set_visible(clock_label, false);
    photo_set_visible(date_label, false);
    for (int i = 0; i < 4; ++i) {
      photo_set_visible(clock_shadow[i], false);
      photo_set_visible(date_shadow[i], false);
    }
    return;
  }
  time_t wall = time(nullptr);
#ifdef SIMULATOR
  const char *fixed_clock = getenv("HOMEDASH_SIM_FIXED_CLOCK");
  if (fixed_clock) wall = (time_t)strtoll(fixed_clock, nullptr, 10);
#endif
  struct tm t = {};
  if (wall < 1577836800 || !localtime_r(&wall, &t)) {
    photo_set_visible(clock_panel, false);
    photo_set_visible(clock_label, false);
    photo_set_visible(date_label, false);
    for (int i = 0; i < 4; ++i) {
      photo_set_visible(clock_shadow[i], false);
      photo_set_visible(date_shadow[i], false);
    }
    return;
  }
  if (photo_state()->context.version == 3 && !clock_panel) {
    clock_panel = lv_obj_create(overlay); lv_obj_remove_style_all(clock_panel);
    lv_obj_set_pos(clock_panel, 24, 448); lv_obj_set_height(clock_panel, 128);
    lv_obj_set_style_bg_color(clock_panel, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(clock_panel, 69, 0);
    lv_obj_set_style_border_color(clock_panel, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_border_opa(clock_panel, 82, 0);
    lv_obj_set_style_border_width(clock_panel, 1, 0);
    lv_obj_set_style_radius(clock_panel, 16, 0);
    lv_obj_clear_flag(clock_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(clock_panel, LV_OBJ_FLAG_CLICKABLE);
  }
  if (clock_panel) {
    int widths[6]; measure_clock_widths(widths);
    lv_obj_set_width(clock_panel, widths[language_index(photo_state()->context.locale) * 2 + (!strcmp(photo_state()->context.clock_format, "12h") ? 1 : 0)]);
    photo_set_visible(clock_panel, !info_hidden);
  }
  if (!clock_label) {
    static const int dx[4] = {-1, 1, 0, 0}, dy[4] = {0, 0, -1, 1};
    for (int i = 0; i < 4; ++i) {
      clock_shadow[i] = lv_label_create(overlay); date_shadow[i] = lv_label_create(overlay);
      lv_obj_set_style_text_font(clock_shadow[i], &font_photo_clock_80, 0);
      lv_obj_set_style_text_font(date_shadow[i], &font_montserrat_16_cyr, 0);
      lv_obj_set_pos(clock_shadow[i], 38 + dx[i], 475 + dy[i]);
      lv_obj_set_pos(date_shadow[i], 40 + dx[i], 558 + dy[i]);
    }
    clock_label = lv_label_create(overlay); date_label = lv_label_create(overlay);
    lv_obj_set_style_text_color(clock_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_color(date_label, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(clock_label, &font_photo_clock_80, 0);
    lv_obj_set_style_text_font(date_label, &font_montserrat_16_cyr, 0);
    lv_obj_set_pos(clock_label, 38, 475); lv_obj_set_pos(date_label, 40, 558);
    last_minute = -1;
  }
  int clock_y = photo_state()->context.version == 3 ? 463 : 475, date_y = photo_state()->context.version == 3 ? 546 : 558;
  static const int dx[4] = {-1, 1, 0, 0}, dy[4] = {0, 0, -1, 1};
  lv_obj_set_pos(clock_label, 38, clock_y); lv_obj_set_pos(date_label, 40, date_y);
  for (int i = 0; i < 4; ++i) { lv_obj_set_pos(clock_shadow[i], 38 + dx[i], clock_y + dy[i]); lv_obj_set_pos(date_shadow[i], 40 + dx[i], date_y + dy[i]); }
  bool dark = photo_state()->context.version == 2 && !strcmp(photo_state()->context.tone, "dark");
  photo_set_text_color(clock_label, lv_color_hex(dark ? 0x111111 : 0xffffff));
  photo_set_text_color(date_label, lv_color_hex(dark ? 0x111111 : 0xffffff));
  for (int i = 0; i < 4; ++i) {
    photo_set_text_color(clock_shadow[i], lv_color_hex(dark ? 0xffffff : 0x000000));
    photo_set_text_color(date_shadow[i], lv_color_hex(dark ? 0xffffff : 0x000000));
    photo_set_visible(clock_shadow[i], !info_hidden); photo_set_visible(date_shadow[i], !info_hidden);
  }
  photo_set_visible(clock_label, !info_hidden); photo_set_visible(date_label, !info_hidden);
  int minute = t.tm_yday * 1440 + t.tm_hour * 60 + t.tm_min;
  if (last_minute == minute) return;
  last_minute = minute; char buf[128];
  format_time(buf, sizeof(buf), t.tm_hour, t.tm_min, !strcmp(photo_state()->context.clock_format, "12h"));
  photo_set_text(clock_label, buf); for (auto *label : clock_shadow) photo_set_text(label, buf);
  format_date(buf, sizeof(buf), language_index(photo_state()->context.locale), t.tm_mday, t.tm_wday, t.tm_mon);
  photo_set_text(date_label, buf); for (auto *label : date_shadow) photo_set_text(label, buf);
}

// ---- Info context v4: one native glass block bottom-left plus a photo caption.
static void info_style_glass(lv_obj_t *o, int radius) {
  lv_obj_set_style_bg_color(o, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(o, 69, 0);
  lv_obj_set_style_border_color(o, lv_color_hex(0xffffff), 0);
  lv_obj_set_style_border_opa(o, 82, 0);
  lv_obj_set_style_border_width(o, 1, 0);
  lv_obj_set_style_radius(o, radius, 0);
}
static lv_obj_t *info_box(lv_obj_t *parent, lv_flex_flow_t flow, int gap) {
  lv_obj_t *o = lv_obj_create(parent); lv_obj_remove_style_all(o);
  lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(o, flow);
  lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_gap(o, gap, 0);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE); lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
  return o;
}
static lv_obj_t *info_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, lv_opa_t opa = LV_OPA_COVER) {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_obj_set_style_text_opa(l, opa, 0);
  lv_label_set_text(l, "");
  return l;
}
static void clear_info() {
  if (info_weather_icon) lv_image_cache_drop(lv_canvas_get_image(info_weather_icon));
  if (info_panel) lv_obj_delete(info_panel);
  if (info_caption) lv_obj_delete(info_caption);
  if (info_icon_pixels) heap_caps_free(info_icon_pixels);
  info_panel = info_top = info_clock = info_weekday = info_day = info_divider = info_weather = info_weather_icon = nullptr;
  info_weather_text = info_weather_range = info_event = info_event_text = info_event_status = info_event_note = nullptr;
  info_caption = info_badge = info_caption_box = info_caption_text = nullptr;
  info_icon_pixels = nullptr; info_icon_code = -1; info_width_key = -1;
}
static void create_info() {
  if (info_panel || !overlay) return;
  info_panel = info_box(overlay, LV_FLEX_FLOW_COLUMN, 10);
  info_style_glass(info_panel, 16);
  // START, not END: content-sized flex ignores children placed above the top edge.
  lv_obj_set_flex_align(info_panel, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_top(info_panel, 14, 0); lv_obj_set_style_pad_bottom(info_panel, 16, 0);
  lv_obj_set_style_pad_hor(info_panel, 22, 0);
  lv_obj_align(info_panel, LV_ALIGN_BOTTOM_LEFT, kInfoMargin, -kInfoMargin);

  info_top = info_box(info_panel, LV_FLEX_FLOW_ROW, 16);
  info_clock = info_label(info_top, &font_photo_clock_80, 0xffffff);
  lv_obj_t *date = info_box(info_top, LV_FLEX_FLOW_COLUMN, 2);
  lv_obj_set_flex_align(date, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  info_weekday = info_label(date, &font_montserrat_16_cyr, 0xffffff, 209);
  info_day = info_label(date, &font_montserrat_16_cyr, 0xffffff, 209);

  info_divider = lv_obj_create(info_panel); lv_obj_remove_style_all(info_divider);
  lv_obj_set_size(info_divider, lv_pct(100), 1);
  lv_obj_set_style_bg_color(info_divider, lv_color_hex(0xffffff), 0);
  lv_obj_set_style_bg_opa(info_divider, 46, 0);

  info_weather = info_box(info_panel, LV_FLEX_FLOW_ROW, 10);
  info_icon_pixels = (uint8_t *)heap_caps_malloc(48 * 48 * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (info_icon_pixels) {
    info_weather_icon = lv_canvas_create(info_weather);
    lv_canvas_set_buffer(info_weather_icon, info_icon_pixels, 48, 48, LV_COLOR_FORMAT_ARGB8888);
    lv_obj_set_size(info_weather_icon, 30, 30);
    lv_image_set_inner_align(info_weather_icon, LV_IMAGE_ALIGN_STRETCH);
  }
  info_weather_text = info_label(info_weather, &font_montserrat_16_cyr, 0xffffff);
  info_weather_range = info_label(info_weather, &font_montserrat_16_cyr, 0xffffff, kInfoMutedOpa);

  info_event = info_box(info_panel, LV_FLEX_FLOW_ROW, 10);
  lv_obj_set_width(info_event, lv_pct(100));
  lv_obj_t *dot = lv_obj_create(info_event); lv_obj_remove_style_all(dot);
  lv_obj_set_size(dot, 10, 10);
  lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(dot, lv_color_hex(kInfoAccent), 0);
  lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
  lv_obj_set_style_margin_hor(dot, 8, 0);
  info_event_text = info_label(info_event, &font_montserrat_16_cyr, 0xffffff);
  lv_obj_set_flex_grow(info_event_text, 1);
  lv_label_set_long_mode(info_event_text, LV_LABEL_LONG_DOT);
  lv_obj_set_height(info_event_text, lv_font_get_line_height(&font_montserrat_16_cyr));
  info_event_status = info_label(info_event, &font_montserrat_16_cyr, kInfoAccent);
  info_event_note = info_label(info_panel, &font_montserrat_16_cyr, 0xffffff, kInfoMutedOpa);

  info_caption = info_box(overlay, LV_FLEX_FLOW_COLUMN, 6);
  lv_obj_set_flex_align(info_caption, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
  lv_obj_align(info_caption, LV_ALIGN_BOTTOM_RIGHT, -kInfoMargin, -kInfoMargin);
  info_badge = info_label(info_caption, &font_montserrat_16_cyr, kInfoInk);
  lv_obj_set_style_bg_color(info_badge, lv_color_hex(kInfoAccent), 0);
  lv_obj_set_style_bg_opa(info_badge, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(info_badge, 12, 0);
  lv_obj_set_style_pad_ver(info_badge, 4, 0); lv_obj_set_style_pad_hor(info_badge, 12, 0);
  info_caption_box = info_box(info_caption, LV_FLEX_FLOW_ROW, 0);
  info_style_glass(info_caption_box, 12);
  lv_obj_set_style_pad_ver(info_caption_box, 6, 0); lv_obj_set_style_pad_hor(info_caption_box, 12, 0);
  info_caption_text = info_label(info_caption_box, &font_montserrat_16_cyr, 0xffffff);
}
static void info_day_text(char *buf, size_t cap, int language, int day, int month) {
  if (language == 1) snprintf(buf, cap, "%s %d", months[1][month], day);
  else if (language == 2) snprintf(buf, cap, "%d. %s", day, months[2][month]);
  else snprintf(buf, cap, "%d %s", day, months[0][month]);
}
// Panel width fits the widest clock and date of the locale, so it never jumps.
static void info_fit_width(int language, bool twelve) {
  int key = language * 2 + (twelve ? 1 : 0);
  if (key == info_width_key) return;
  static int cached[6] = {};
  if (!cached[key]) {
    char buf[64]; lv_point_t size; int clock_w = 0, date_w = 0;
    for (int minute = 0; minute < 1440; minute += 1) {
      format_time(buf, sizeof(buf), minute / 60, minute % 60, twelve);
      lv_text_get_size(&size, buf, &font_photo_clock_80, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
      if (size.x > clock_w) clock_w = size.x;
    }
    for (int i = 0; i < 7; ++i) {
      lv_text_get_size(&size, days[language][i], &font_montserrat_16_cyr, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
      if (size.x > date_w) date_w = size.x;
    }
    for (int m = 0; m < 12; ++m) {
      info_day_text(buf, sizeof(buf), language, 28, m);
      lv_text_get_size(&size, buf, &font_montserrat_16_cyr, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
      if (size.x > date_w) date_w = size.x;
    }
    int width = 44 + clock_w + 16 + date_w + 8;
    cached[key] = width < kInfoMinWidth ? kInfoMinWidth : width > kInfoMaxWidth ? kInfoMaxWidth : width;
  }
  info_width_key = key;
  lv_obj_set_width(info_panel, cached[key]);
}
// Russian and Serbian share the 1 / 2-4 / 5+ plural rule; English has two forms.
static int info_plural(const char *locale, int n) {
  if (!strcmp(locale, "en")) return n == 1 ? 0 : 2;
  int tens = n % 100, ones = n % 10;
  if (tens >= 11 && tens <= 14) return 2;
  return ones == 1 ? 0 : ones >= 2 && ones <= 4 ? 1 : 2;
}
static bool info_all_day(const photo_info_event &e) {
  if ((e.end - e.start) % 86400) return false;
  time_t start = (time_t)e.start; struct tm t = {};
  return localtime_r(&start, &t) && t.tm_hour == 0 && t.tm_min == 0;
}
static void info_event_texts(const photo_info_event &e, time_t wall, const struct tm &today, char *line, size_t line_cap, char *status, size_t status_cap) {
  const bool twelve = !strcmp(photo_state()->context.clock_format, "12h");
  const char *L = photo_state()->context.locale;
  time_t start = (time_t)e.start, end = (time_t)e.end; struct tm st = {}, et = {};
  localtime_r(&start, &st); localtime_r(&end, &et);
  const bool all_day = info_all_day(e);
  if (all_day) snprintf(line, line_cap, "%s", e.title);
  else { char hm[16]; format_time(hm, sizeof(hm), st.tm_hour, st.tm_min, twelve); snprintf(line, line_cap, "%s %s", hm, e.title); }
  status[0] = 0;
  if (e.start <= wall) {
    if (all_day) snprintf(status, status_cap, "%s", ui_text_in(L, "Весь день"));
    else {
      int left = (int)((e.end - wall + 59) / 60);
      if (left < 60) snprintf(status, status_cap, ui_text_in(L, "идёт · ещё %d мин"), left);
      else snprintf(status, status_cap, ui_text_in(L, "идёт · до %02d:%02d"), et.tm_hour, et.tm_min);
    }
    return;
  }
  bool same_day = st.tm_year == today.tm_year && st.tm_yday == today.tm_yday;
  if (!same_day) { snprintf(status, status_cap, "%s", ui_text_in(L, "завтра")); return; }
  int mins = (int)((e.start - wall + 59) / 60);
  if (mins < 60) snprintf(status, status_cap, ui_text_in(L, "через %d мин"), mins);
  else snprintf(status, status_cap, ui_text_in(L, "через %d ч %02d мин"), mins / 60, mins % 60);
}
static const photo_frame_entry *shown_entry() {
  for (int i = 0; i < photo_state()->manifest.count; ++i)
    if (!strcmp(photo_state()->manifest.frames[i].id, shown_id)) return &photo_state()->manifest.frames[i];
  return nullptr;
}
// "Август 2024 · Durmitor"; on this calendar day (±3 days) in an earlier year
// the exact date is shown and the badge says how many years ago.
static void render_caption(const struct tm &today) {
  const photo_frame_entry *f = shown_entry();
  const char *L = photo_state()->context.locale;
  char text[128] = {}, badge[48] = {};
  if (f && (f->taken[0] || f->place[0])) {
    int y = 0, m = 0, d = 0;
    if (f->taken[0] && sscanf(f->taken, "%4d-%2d-%2d", &y, &m, &d) == 3) {
      struct tm then = {}; then.tm_year = today.tm_year; then.tm_mon = m - 1; then.tm_mday = d; then.tm_hour = 12;
      struct tm now_noon = today; now_noon.tm_hour = 12; now_noon.tm_min = now_noon.tm_sec = 0;
      double diff = difftime(mktime(&then), mktime(&now_noon)) / 86400.0;
      int years = today.tm_year + 1900 - y;
      if (years >= 1 && diff > -3.5 && diff < 3.5) {
        static const char *forms[] = {"%d год назад", "%d года назад", "%d лет назад"};
        snprintf(badge, sizeof(badge), ui_text_in(L, forms[info_plural(L, years)]), years);
        char day[48]; ui_format_day_month_in(L, day, sizeof(day), m - 1, d);
        if (!strcmp(L, "en")) snprintf(text, sizeof(text), "%s, %d", day, y);
        else if (!strcmp(L, "sr-Latn")) snprintf(text, sizeof(text), "%s %d.", day, y);
        else snprintf(text, sizeof(text), "%s %d", day, y);
      } else if (years >= 0) {
        snprintf(text, sizeof(text), "%s %d", ui_month_name_full_in(L, m - 1), y);
        if (text[0] >= 'a' && text[0] <= 'z') text[0] = (char)(text[0] - 'a' + 'A'); // "Jul 2019" starts the caption
      }
    }
    if (f->place[0]) {
      size_t used = strlen(text);
      snprintf(text + used, sizeof(text) - used, "%s%s", used ? " · " : "", f->place);
    }
  }
  photo_set_text(info_badge, badge);
  photo_set_text(info_caption_text, text);
  photo_set_visible(info_badge, badge[0] != 0);
  photo_set_visible(info_caption_box, text[0] != 0);
  photo_set_visible(info_caption, !info_hidden && text[0] != 0);
}
static void render_info() {
  if (!overlay || !context_known || photo_state()->context.version != 4) { photo_set_visible(info_panel, false); photo_set_visible(info_caption, false); return; }
  time_t wall = time(nullptr);
#ifdef SIMULATOR
  const char *fixed_clock = getenv("HOMEDASH_SIM_FIXED_CLOCK");
  if (fixed_clock) wall = (time_t)strtoll(fixed_clock, nullptr, 10);
#endif
  struct tm t = {};
  const photo_context &c = photo_state()->context;
  // Event times and the clock are local: show nothing until the timezone the
  // Bridge uses is the one this device applies.
  bool time_ok = wall >= 1577836800 && localtime_r(&wall, &t) && ui_dashboard_timezone_matches(c.timezone, confirmed_posix_timezone) && !strcmp(confirmed_timezone, c.timezone);
  if (!time_ok) { photo_set_visible(info_panel, false); photo_set_visible(info_caption, false); return; }
  create_info();
  if (!info_panel) return;
  const int64_t server_s = server_now();
  const bool show_weather = c.weather.valid && server_s - c.weather.expires_at < kCardStaleGraceS;
  const bool show_event = c.event.valid && server_s - c.event.expires_at < kCardStaleGraceS && wall < c.event.end;
  const bool twelve = !strcmp(c.clock_format, "12h");
  const int language = language_index(c.locale);
  info_fit_width(language, twelve);
  char buf[160], status[48];
  format_time(buf, sizeof(buf), t.tm_hour, t.tm_min, twelve); photo_set_text(info_clock, buf);
  photo_set_text(info_weekday, days[language][t.tm_wday]);
  info_day_text(buf, sizeof(buf), language, t.tm_mday, t.tm_mon); photo_set_text(info_day, buf);
  photo_set_visible(info_top, c.clock_enabled);
  photo_set_visible(info_divider, c.clock_enabled && (show_weather || show_event));
  if (show_weather) {
    if (info_weather_icon && info_icon_code != c.weather.code) {
      weather_icon_draw(info_weather_icon, c.weather.code, lv_color_hex(0x000000), LV_OPA_TRANSP);
      info_icon_code = c.weather.code;
    }
    if (c.weather.condition[0]) snprintf(buf, sizeof(buf), "%d° · %s", c.weather.temp, c.weather.condition);
    else snprintf(buf, sizeof(buf), "%d°", c.weather.temp);
    photo_set_text(info_weather_text, buf);
    if (c.weather.has_range) snprintf(buf, sizeof(buf), "%d° / %d°", c.weather.min, c.weather.max); else buf[0] = 0;
    photo_set_text(info_weather_range, buf);
    photo_set_visible(info_weather_range, buf[0] != 0);
  }
  photo_set_visible(info_weather, show_weather);
  if (show_event) {
    info_event_texts(c.event, wall, t, buf, sizeof(buf), status, sizeof(status));
    photo_set_text(info_event_text, buf);
    photo_set_text(info_event_status, status);
    photo_set_visible(info_event_status, status[0] != 0);
    photo_set_text(info_event_note, ui_text_in(c.locale, "По доступным календарям"));
  }
  photo_set_visible(info_event, show_event);
  photo_set_visible(info_event_note, show_event && c.event.partial);
  photo_set_visible(info_panel, !info_hidden && (c.clock_enabled || show_weather || show_event));
  render_caption(t);
}

// UI-owned override; cleared by the next physical touch or OTA handoff.
static bool manual_requested = false;
#ifdef SIMULATOR
static bool sim_accelerated = false;
#endif
static int64_t now() {
  int64_t seconds = esp_timer_get_time() / 1000000;
#ifdef SIMULATOR
  if (sim_accelerated)
    seconds *= 30;
#endif
  return seconds;
}
static bool cancelled(void *p) {
  return paused.load() || epoch.load() != *static_cast<unsigned *>(p);
}
static void detach() {
  discard_pending();
  clear_controls();
  clear_context();
  context_poll = 0;
  slideshow_paused = false;
  info_hidden = false;
  load_error = false;
  retry_requested = false;
  stale_refresh_pending = false;
  manual_target = -1;
  manual_target_pending = false;
  manual_target_id[0] = 0;
  if (overlay) {
    lv_obj_delete(overlay);
    overlay = nullptr;
    image = nullptr;
    ui_dashboard_set_photo_active(false);
  }
  if (displayed >= 0) {
    lv_image_cache_drop(&descriptor[displayed]);
    displayed = -1;
  }
  shown_id[0] = 0;
}
static void free_buffers() {
  detach();
  for (auto &b : buffers) {
    heap_caps_free(b);
    b = nullptr;
  }
}
static bool allocate_buffers() {
  if (buffers[0] && buffers[1])
    return true;
  buffers[0] = (uint8_t *)heap_caps_malloc(PHOTO_FRAME_BYTES,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  buffers[1] = (uint8_t *)heap_caps_malloc(PHOTO_FRAME_BYTES,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buffers[0] || !buffers[1]) {
    free_buffers();
    retry_after = now() + 300;
    return false;
  }
  return true;
}
static void publish(int index, const char *id) {
  if (strcmp(shown_id, id) && photo_state()->manifest.scene_context_version != 3) { clear_context(); context_poll = 0; card_retry = 0; }
  if (!overlay) {
    ui_dashboard_cancel_brightness_test();
    ui_dashboard_hide_sensitive();
    overlay = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(overlay);
    lv_obj_set_size(overlay, 1024, 600);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    image = lv_image_create(overlay);
  }
  lv_image_dsc_t &d = descriptor[index];
  memset(&d, 0, sizeof(d));
  d.header.magic = LV_IMAGE_HEADER_MAGIC;
  d.header.cf = LV_COLOR_FORMAT_RGB565;
  d.header.w = 1024;
  d.header.h = 600;
  d.header.stride = 2048;
  d.data_size = PHOTO_FRAME_BYTES;
  d.data = buffers[index];
  lv_image_cache_drop(&d);
  lv_image_set_src(image, &d);
  lv_obj_invalidate(image);
  if (displayed >= 0 && displayed != index)
    lv_image_cache_drop(&descriptor[displayed]);
  displayed = index;
  ui_dashboard_set_photo_active(true);
  strncpy(shown_id, id, 64);
  shown_id[64] = 0;
  last_slide = now();
  load_error = false;
  retry_requested = false;
  if (manual_target_pending && !strcmp(manual_target_id, id)) {
    manual_target_pending = false;
    manual_target = -1;
    manual_target_id[0] = 0;
  }
}
static void worker_task(void *);
static bool ensure_photo_storage() {
  if (photo_state()) return true;
  int64_t t = esp_timer_get_time();
  if (t < photo_storage_retry_us) return false;
  photo_storage_retry_us = t + 30000000;
  if (!mutex.load()) mutex.store(photo_control_mutex());
  if (!mutex.load()) return false;
  void *raw = heap_caps_malloc(sizeof(PhotoPayload), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!raw) return false;
  auto *created = new (raw) PhotoPayload;
  photo_storage.store(created, std::memory_order_release);
  return true;
}
static void ensure_photo_worker() {
  if (!photo_state() || !mutex.load() || !photo_network_ready.load(std::memory_order_acquire) || worker.load()) return;
  xSemaphoreTake(mutex, portMAX_DELAY);
  int64_t t = esp_timer_get_time();
  if (!paused.load() && !network_update_pending.load() && !worker.load() && t >= photo_worker_retry_us) {
    photo_worker_retry_us = t + 30000000;
    TaskHandle_t handle = nullptr;
    if (xTaskCreatePinnedToCore(worker_task, "photo", 12 * 1024, nullptr, 0, &handle, 0) == pdPASS)
      worker.store(handle, std::memory_order_release);
  }
  xSemaphoreGive(mutex);
}
static void process_photo_job() {
  xSemaphoreTake(mutex, portMAX_DELAY);
  job_data &local = photo_state()->active;
  local = photo_state()->job;
  xSemaphoreGive(mutex);
  photo_result result = PHOTO_CANCELLED;
  if (!cancelled(&local.generation)) {
    if (local.kind == MANIFEST)
      result = photo_fetch_manifest(bridge_url, bridge_key, &local.manifest,
                                    cancelled, &local.generation, &local.diagnostic);
    else if (local.kind == CONTEXT)
      result = photo_fetch_context(bridge_url, bridge_key, &local.context, cancelled, &local.generation, &local.diagnostic, local.version, local.bound_frame);
    else if (local.kind == CARD)
      result = photo_fetch_overlay(bridge_url, bridge_key, &local.card, local.staging, cancelled, &local.generation, &local.diagnostic, local.version);
    else if (local.kind == FRAME)
      result = photo_fetch_pixels(bridge_url, bridge_key, &local.frame,
                                  buffers[local.buffer], cancelled,
                                  &local.generation, &local.diagnostic);
  }
  log_stack_snapshot("photo_operation_done");
  xSemaphoreTake(mutex, portMAX_DELAY);
  local.result = result;
  local.complete = true;
  photo_state()->job = local;
  local.staging = nullptr; // Ownership returned to the completed handoff.
  busy.store(false);
  xSemaphoreGive(mutex);
}
static void worker_task(void *) {
  log_stack_snapshot("photo_worker");
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    process_photo_job();
  }
}

static bool submit(job_kind kind, int index, const photo_frame_entry *entry, const photo_overlay_block *card = nullptr, uint8_t *staging = nullptr, const char *bound = nullptr) {
  TaskHandle_t target = worker.load(std::memory_order_acquire);
  if (!mutex || !target || paused.load() || busy.load())
    return false;
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (photo_state()->job.complete || busy.load() || paused.load() || network_update_pending.load()) {
    xSemaphoreGive(mutex);
    return false;
  }
  reset_job(photo_state()->job);
  photo_state()->job.kind = kind;
  photo_state()->job.generation = epoch.load();
  photo_state()->job.request_start_us = esp_timer_get_time();
  photo_state()->job.buffer = index;
  photo_state()->job.version = photo_state()->manifest.scene_context_version == 3 ? (photo_state()->manifest.info_context_version >= 4 ? 4 : 3) : photo_state()->manifest.overlay_context_version == 2 ? 2 : 1;
  if (kind == CONTEXT || kind == CARD) strncpy(photo_state()->job.bound_frame, bound ? bound : shown_id, 64);
  if (entry)
    photo_state()->job.frame = *entry;
  if (card) photo_state()->job.card = *card;
  photo_state()->job.staging = staging;
  busy.store(true);
  xSemaphoreGive(mutex);
  xTaskNotifyGive(target);

  return true;
}
static void retry() {
  static const int delays[] = {30, 60, 120, 300};
  retry_after = now() + delays[retry_step < 4 ? retry_step : 3];
  if (retry_step < 3)
    retry_step++;
}
static int frame_index(const char *id) {
  for (int i = 0; i < photo_state()->manifest.count; ++i)
    if (!strcmp(id, photo_state()->manifest.frames[i].id)) return i;
  return -1;
}
static void request_navigation(int direction) {
  if (!manifest_ready || photo_state()->manifest.count <= 0) {
    load_error = true;
    last_poll = 0;
    retry_after = 0;
    update_controls();
    return;
  }
  int base = manual_target_pending ? frame_index(manual_target_id) : frame_index(shown_id);
  if (base < 0) base = direction > 0 ? -1 : 0;
  manual_target = (base + direction + photo_state()->manifest.count) % photo_state()->manifest.count;
  strncpy(manual_target_id, photo_state()->manifest.frames[manual_target].id, 64);
  manual_target_id[64] = 0;
  if (overlay && !strcmp(shown_id, manual_target_id)) {
    // Returning to the visible frame supersedes any in-flight request just as
    // selecting a different target does. Its late completion must stay stale.
    epoch.fetch_add(1);
    discard_pending();
    manual_target_pending = false;
    manual_target = -1;
    manual_target_id[0] = 0;
    load_error = false;
    retry_after = 0;
    controls_until = now() + 5;
    update_controls();
    return;
  }
  manual_target_pending = true;
  epoch.fetch_add(1);
  discard_pending();
  load_error = false;
  retry_after = 0;
  controls_until = now() + 5;
  update_controls();
}
static void execute_control(int action) {
  switch (action) {
  case 0: request_navigation(-1); break;
  case 1: request_navigation(1); break;
  case 2:
    if (slideshow_paused) { slideshow_paused = false; last_slide = now(); }
    else slideshow_paused = true;
    update_controls();
    break;
  case 3:
    set_info_hidden(!info_hidden);
    update_controls();
    break;
  case 4:
    load_error = false;
    stale_refresh_pending = false;
    retry_after = 0;
    retry_step = 0;
    last_poll = 0;
    retry_requested = true;
    update_controls();
    break;
  case 5:
    manual_requested = false;
    slideshow_paused = false;
    info_hidden = false;
    load_error = false;
    manual_target_pending = false;
    manual_target = -1;
    manual_target_id[0] = 0;
    detach();
    last_touch = now();
    ui_dashboard_photo_exit();
    break;
  }
}
static int control_at(int x, int y) {
  if (!controls_visible) return -1;
  const int count = load_error ? 6 : 5;
  for (int i = 0; i < count; ++i) {
    lv_area_t coords;
    lv_obj_get_coords(control_buttons[i], &coords);
    if (x >= coords.x1 && x <= coords.x2 && y >= coords.y1 && y <= coords.y2)
      return (i == count - 1) ? 5 : i;
  }
  return -1;
}
static void maybe_open_photo_controls() {
  if (!physical_down || !touch_started_in_photo || !overlay || touch_start_action >= 0 ||
      touch_hold_opened || touch_hold_cancelled) return;
  if (esp_timer_get_time() - touch_started_us < TOUCH_HOLD_US) return;
  touch_hold_opened = true;
  show_controls();
}
static bool process_photo_touch(bool pressed, int x, int y) {
  int64_t t = now();
  if (pressed) {
    // GT911 supplies coordinates only while contact is present. Cache every
    // pressed sample, including movement; release coordinates are undefined.
    touch_last_x = x;
    touch_last_y = y;
    if (physical_down) {
      if (abs(x - touch_start_x) > TOUCH_TAP_SLOP || abs(y - touch_start_y) > TOUCH_TAP_SLOP)
        touch_hold_cancelled = true;
      maybe_open_photo_controls();
      return touch_started_in_photo;
    }
    physical_down = true;
    last_touch = t;
    touch_start_x = x;
    touch_start_y = y;
    touch_started_in_photo = overlay != nullptr;
    touch_hold_opened = touch_hold_cancelled = false;
    touch_started_us = esp_timer_get_time();
    touch_start_action = controls_visible ? control_at(x, y) : -1;
    gesture = touch_started_in_photo;
    if (!touch_started_in_photo) {
      epoch.fetch_add(1);
      manual_requested = false;
      return false;
    }
    return true;
  }
  maybe_open_photo_controls();
  physical_down = false;
  if (!touch_started_in_photo) {
    touch_started_in_photo = false;
    gesture = false;
    return false;
  }
  int dx = touch_last_x - touch_start_x, dy = touch_last_y - touch_start_y;
  if (touch_hold_opened) {
    // The release that finishes the hold must neither exit nor press a button
    // newly revealed underneath the finger.
    controls_until = t + 5;
  } else if (abs(dx) >= 60 && abs(dy) < abs(dx) / 2) {
    request_navigation(dx < 0 ? 1 : -1);
  } else if (!touch_hold_cancelled && abs(dx) <= TOUCH_TAP_SLOP && abs(dy) <= TOUCH_TAP_SLOP) {
    if (touch_start_action >= 0) {
      if (control_at(touch_last_x, touch_last_y) == touch_start_action) {
        controls_until = t + 5;
        execute_control(touch_start_action);
      }
    } else {
      execute_control(5);
    }
  }
  touch_start_action = -1;
  touch_hold_opened = touch_hold_cancelled = false;
  touch_started_in_photo = false;
  gesture = false;
  return true;
}
static void schedule_info() {
  if (overlay && !network_update_pending && ((photo_state()->manifest.scene_context_version == 3 && protocol_negotiated) || shown_in_manifest()) && !busy.load() && (context_poll == 0 || esp_timer_get_time() / 1000000 - context_poll >= 60)) {
    if (submit(CONTEXT, 0, nullptr)) context_poll = context_requested = esp_timer_get_time() / 1000000;
  }
  if (overlay && !network_update_pending && ((photo_state()->manifest.scene_context_version == 3 && protocol_negotiated) || shown_in_manifest()) && context_known && !busy.load() && esp_timer_get_time() / 1000000 >= card_retry) {
    for (int i = 0; i < photo_state()->context.count; ++i) {
      photo_overlay_block &b = photo_state()->context.blocks[i]; int n = slot(b.kind);
      if (b.expires_at <= server_now() || (photo_state()->cards[n].pixels && !strcmp(photo_state()->cards[n].meta.id, b.id) && !strcmp(photo_state()->cards[n].meta.sha256, b.sha256) && photo_state()->cards[n].meta.width == b.width && photo_state()->cards[n].meta.height == b.height)) continue;
      size_t bytes = (size_t)b.width * b.height * (photo_state()->manifest.scene_context_version == 3 ? 4 : 2);
      size_t live = 0;
      for (int j = 0; j < 3; ++j) if (photo_state()->cards[j].pixels)
        live += (size_t)photo_state()->cards[j].meta.width * photo_state()->cards[j].meta.height * (photo_state()->manifest.scene_context_version == 3 ? 4 : 2);
      uint8_t *staging = live + bytes <= 768u * 1024u ? (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
      if (!staging) { card_retry = esp_timer_get_time() / 1000000 + 60; break; }
#ifdef SIMULATOR
      if (live + bytes > sim_pixel_peak) sim_pixel_peak = live + bytes;
#endif
      if (!submit(CARD, 0, nullptr, &b, staging)) heap_caps_free(staging);
      break;
    }
  }
}
static void tick(lv_timer_t *) {
  if (paused.load()) return;
  if (!ensure_photo_storage()) return;
  if (!mutex || voice_active)
    return;
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (network_update_pending) {
    clear_context(); context_poll = 0; manifest_ready = false; protocol_negotiated = false;
    if (!busy.load()) {
      strncpy(bridge_url, pending_bridge_url, sizeof(bridge_url) - 1);
      strncpy(bridge_key, pending_bridge_key, sizeof(bridge_key) - 1);
      bridge_url[sizeof(bridge_url) - 1] = 0;
      bridge_key[sizeof(bridge_key) - 1] = 0;
      network_update_pending = false;
      last_ready = 0; last_poll = 0; retry_after = 0;
    }
  }
  xSemaphoreGive(mutex);
  ensure_photo_worker();
  if (!web_photos_enabled) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (photo_state()->job.complete) { if (photo_state()->job.staging) heap_caps_free(photo_state()->job.staging); reset_job(photo_state()->job); }
    xSemaphoreGive(mutex);
    manual_requested = false;
    if (busy.load()) return;
    if (overlay || buffers[0] || buffers[1]) free_buffers();
    manifest_ready = false;
    return;
  }
  job_data &result = photo_state()->completed;
  reset_job(result);
  bool completed = false;
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (photo_state()->job.complete) {
    result = photo_state()->job;
    photo_state()->job.staging = nullptr; // Move staging ownership to this UI result.
    photo_state()->job.complete = false;
    completed = true;
  }
  xSemaphoreGive(mutex);
  int64_t t = now();
  bool eligible = !physical_down && !ui_dashboard_reader_open() &&
                  (manual_target_pending || retry_requested || manual_requested || t - last_touch >= idle_seconds);
  if (pending.ready && (pending.generation != epoch.load() || !frame_in_manifest(pending.id))) discard_pending();
  if (completed && result.generation == epoch.load()) {
    if (result.kind == CONTEXT && overlay && (result.version >= 3 || (shown_in_manifest() && !strcmp(result.bound_frame, shown_id)))) {
      if (result.result == PHOTO_NOT_FOUND && result.version < 3) clear_context();
      else if (result.result == PHOTO_OK && overlay) {
        // A delayed response cannot move the estimated server clock backwards.
        int64_t anchor = result.context.server_time + (esp_timer_get_time() - result.request_start_us) / 1000000;
        if (context_known && anchor < server_now()) anchor = server_now();
        server_anchor = anchor; monotonic_anchor = esp_timer_get_time();
        bool clock_changed = !context_known || photo_state()->context.clock_enabled != result.context.clock_enabled ||
          strcmp(photo_state()->context.locale, result.context.locale) || strcmp(photo_state()->context.clock_format, result.context.clock_format) ||
          strcmp(photo_state()->context.timezone, result.context.timezone) || strcmp(photo_state()->context.tone, result.context.tone);
        photo_state()->context = result.context; context_known = true;
        if (clock_changed) last_minute = -1;
        // v4 has no rasters; a v3 leftover (Bridge upgraded mid-session) goes.
        if (photo_state()->context.version == 4) { for (int i = 0; i < 3; ++i) clear_card(i); render_info(); }
        bool present[3] = {};
        for (int i = 0; i < photo_state()->context.count; ++i) {
          int n = slot(photo_state()->context.blocks[i].kind); present[n] = true;
          // An already expired block leaves the shown card alone: tick() keeps it
          // within the grace period while the replacement is being fetched.
          if (photo_state()->context.blocks[i].expires_at <= server_now()) continue;
          if (photo_state()->cards[n].pixels && !strcmp(photo_state()->cards[n].meta.id, photo_state()->context.blocks[i].id) && !strcmp(photo_state()->cards[n].meta.sha256, photo_state()->context.blocks[i].sha256) && photo_state()->cards[n].meta.width == photo_state()->context.blocks[i].width && photo_state()->cards[n].meta.height == photo_state()->context.blocks[i].height) {
            photo_state()->cards[n].meta = photo_state()->context.blocks[i]; lv_obj_set_pos(photo_state()->cards[n].object, photo_state()->cards[n].meta.x, photo_state()->cards[n].meta.y);
          }
        }
        for (int i = 0; i < 3; ++i) if (!present[i]) clear_card(i);
      }
    } else if (result.kind == CARD && overlay && (result.version == 3 || (shown_in_manifest() && !strcmp(result.bound_frame, shown_id)))) {
      if (result.result != PHOTO_OK) card_retry = esp_timer_get_time() / 1000000 + 60;
      int n = slot(result.card.kind);
      if (result.result == PHOTO_OK && overlay && context_known && result.card.expires_at > server_now()) {
        bool current = false;
        for (int i = 0; i < photo_state()->context.count; ++i) if (!strcmp(photo_state()->context.blocks[i].id, result.card.id) && !strcmp(photo_state()->context.blocks[i].sha256, result.card.sha256) && photo_state()->context.blocks[i].width == result.card.width && photo_state()->context.blocks[i].height == result.card.height && photo_state()->context.blocks[i].expires_at > server_now()) current = true;
        if (current) {
          clear_card(n); photo_state()->cards[n].meta = result.card; photo_state()->cards[n].pixels = result.staging; result.staging = nullptr;
          lv_image_dsc_t &d = photo_state()->cards[n].desc; d.header.magic = LV_IMAGE_HEADER_MAGIC; d.header.cf = result.version == 3 ? LV_COLOR_FORMAT_ARGB8888 : LV_COLOR_FORMAT_RGB565;
          int pixel_bytes = result.version == 3 ? 4 : 2;
          d.header.w = result.card.width; d.header.h = result.card.height; d.header.stride = result.card.width * pixel_bytes;
          d.data_size = (size_t)result.card.width * result.card.height * pixel_bytes; d.data = photo_state()->cards[n].pixels;
          photo_state()->cards[n].object = lv_obj_create(overlay); lv_obj_remove_style_all(photo_state()->cards[n].object);
          lv_obj_set_size(photo_state()->cards[n].object, result.card.width, result.card.height);
          if (result.version == 3) {
            lv_obj_set_style_bg_color(photo_state()->cards[n].object, lv_color_hex(0x000000), 0);
            lv_obj_set_style_bg_opa(photo_state()->cards[n].object, 69, 0);
            lv_obj_set_style_border_color(photo_state()->cards[n].object, lv_color_hex(0xffffff), 0);
            lv_obj_set_style_border_opa(photo_state()->cards[n].object, 82, 0);
            lv_obj_set_style_border_width(photo_state()->cards[n].object, 1, 0);
            lv_obj_set_style_radius(photo_state()->cards[n].object, 16, 0);
          } else if (result.version == 1) {
            lv_obj_set_style_radius(photo_state()->cards[n].object, 3, 0);
            lv_obj_set_style_clip_corner(photo_state()->cards[n].object, true, 0);
          }
          lv_obj_clear_flag(photo_state()->cards[n].object, LV_OBJ_FLAG_SCROLLABLE);
          lv_obj_clear_flag(photo_state()->cards[n].object, LV_OBJ_FLAG_CLICKABLE);
          lv_obj_t *card_image = lv_image_create(photo_state()->cards[n].object);
          lv_image_set_src(card_image, &d); lv_obj_set_pos(card_image, 0, 0);
          lv_obj_set_pos(photo_state()->cards[n].object, result.card.x, result.card.y);
          for (int i = 0; i < 4; ++i) {
            if (clock_shadow[i]) lv_obj_move_foreground(clock_shadow[i]);
            if (date_shadow[i]) lv_obj_move_foreground(date_shadow[i]);
          }
          if (clock_label) lv_obj_move_foreground(clock_label);
          if (date_label) lv_obj_move_foreground(date_label);
        }
      }
    } else
    if (result.kind == MANIFEST && result.result == PHOTO_OK) {
      photo_manifest &m = result.manifest;
      if (!web_timing_enabled) {
        idle_seconds = m.idle;
        interval_seconds = m.interval;
      }
      stale_seconds = m.stale;
      if (!strcmp(m.state, "ready") || m.scene_context_version == 3 || photo_state()->manifest.scene_context_version == 3) {
        if (photo_state()->manifest.overlay_context_version != m.overlay_context_version || photo_state()->manifest.scene_context_version != m.scene_context_version || photo_state()->manifest.info_context_version != m.info_context_version) { discard_pending(); clear_context(); context_poll = 0; }
        photo_state()->manifest = m;
      }
      protocol_negotiated = true;
      eligible = !physical_down && !ui_dashboard_reader_open() &&
                 (manual_target_pending || retry_requested || manual_requested || t - last_touch >= idle_seconds);
      if (!strcmp(m.state, "disabled") || !strcmp(m.state, "empty")) {
        detach();
        free_buffers();
        last_ready = 0;
        retry_step = 0;
        manifest_ready = false;
        manual_requested = false;
      } else if (!strcmp(m.state, "ready")) {
        last_ready = t;
        retry_step = 0;
        retry_after = 0;
        manifest_ready = true;
        if (manual_target_pending) {
          int found = frame_index(manual_target_id);
          if (found < 0) {
            manual_target_pending = false;
            manual_target = -1;
            manual_target_id[0] = 0;
          } else manual_target = found;
        }
        load_error = false;
        if (stale_refresh_pending) {
          stale_refresh_pending = false;
          retry_requested = false;
        }
        if (overlay && !shown_in_manifest() && m.scene_context_version != 3) { clear_context(); context_poll = 0; }
      } else {
        manifest_ready = false;
        retry();
        load_error = overlay != nullptr;
      }
    } else if (result.kind == FRAME && result.result == PHOTO_OK && eligible) {
      if (result.version >= 3) {
        pending.ready = true; pending.generation = result.generation; pending.buffer = result.buffer;
        strncpy(pending.id, result.frame.id, 64);
      } else publish(result.buffer, result.frame.id);
      retry_step = 0;
      retry_after = 0;
    } else if (result.result == PHOTO_NOT_FOUND && result.kind == FRAME) {
      last_poll = 0;
      retry_after = 0;
      load_error = overlay != nullptr;
    } else if (result.result != PHOTO_CANCELLED) {
      retry();
      if (result.kind == FRAME || result.kind == MANIFEST) load_error = overlay != nullptr;
    }
  }
  if (completed && result.staging) { heap_caps_free(result.staging); result.staging = nullptr; }
  if (overlay && context_known) {
    bool expired = false;
    const int64_t server_s = server_now();
    for (int i = 0; i < 3; ++i) if (photo_state()->cards[i].pixels && photo_state()->cards[i].meta.expires_at <= server_s) {
      expired = true;
      if (server_s - photo_state()->cards[i].meta.expires_at >= kCardStaleGraceS) clear_card(i);
    }
    // v4 data follows the same rule: shown through the grace period while the
    // replacement is requested, then dropped.
    photo_info_weather &wx = photo_state()->context.weather;
    photo_info_event &ev = photo_state()->context.event;
    if (wx.valid && wx.expires_at <= server_s) { expired = true; if (server_s - wx.expires_at >= kCardStaleGraceS) wx.valid = false; }
    if (ev.valid && ev.expires_at <= server_s) { expired = true; if (server_s - ev.expires_at >= kCardStaleGraceS) ev.valid = false; }
    // Bridge cards live at most a few minutes (an event card also ends at the
    // event start/end). The expired card stays visible; ask for its replacement
    // now instead of waiting for the next 60 s context poll, but never sooner
    // than 10 s after the previous poll (the poll fires once now - context_poll >= 60).
    if (expired && context_poll != 0) {
      const int64_t now_s = esp_timer_get_time() / 1000000;
      const int64_t due = now_s > context_requested + 10 ? now_s : context_requested + 10;
      if (due - 60 < context_poll) context_poll = due - 60;
    }
    if (photo_state()->context.version == 4) render_info(); else render_clock();
  }
  if (info_hidden) set_info_hidden(true);
  maybe_open_photo_controls();
  if (controls_visible && t >= controls_until && !physical_down) clear_controls();
  if (controls_visible) update_controls();
  controls_raise();
  if (last_ready && t - last_ready >= stale_seconds) {
    const bool was_visible = overlay != nullptr;
    epoch.fetch_add(1);
    discard_pending();
    manifest_ready = false;
    protocol_negotiated = false;
    last_ready = 0;
    last_poll = 0;
    retry_after = 0;
    retry_step = 0;
    clear_context();
    manual_target_pending = false;
    manual_target = -1;
    manual_target_id[0] = 0;
    if (was_visible) {
      load_error = true;
      retry_requested = true;
      stale_refresh_pending = true;
      eligible = true;
      update_controls();
    } else {
      detach();
      manual_requested = false;
    }
  }
  if (photo_state()->manifest.scene_context_version != 3) schedule_info();
  if (eligible && !busy.load() && t >= retry_after &&
      (last_poll == 0 || t - last_poll >= 60)) {
    if (submit(MANIFEST, 0, nullptr))
      last_poll = t;
  }
  if (photo_state()->manifest.scene_context_version != 3 && eligible && manifest_ready && !busy.load() && t >= retry_after &&
      photo_state()->manifest.count > 0 &&
      (manual_target_pending || retry_requested || !overlay || (!slideshow_paused && t - last_slide >= interval_seconds))) {
    int next_frame = 0;
    if (manual_target_pending) next_frame = manual_target;
    else if (overlay) {
      int current = -1;
      for (int i = 0; i < photo_state()->manifest.count; i++)
        if (!strcmp(shown_id, photo_state()->manifest.frames[i].id)) {
          current = i;
          break;
        }
      if (current >= 0)
        next_frame = (current + 1) % photo_state()->manifest.count;
    }
    const photo_frame_entry *entry = &photo_state()->manifest.frames[next_frame];
    if (strcmp(shown_id, entry->id) && allocate_buffers())
      submit(FRAME, displayed == 0 ? 1 : 0, entry);
    else if (manual_target_pending && !strcmp(shown_id, entry->id)) {
      manual_target_pending = false;
      manual_target = -1;
      manual_target_id[0] = 0;
    }
  }
  if (photo_state()->manifest.scene_context_version == 3 && eligible && manifest_ready && !network_update_pending) {
    bool manual_pending_ready = manual_target_pending && pending.ready && !strcmp(pending.id, manual_target_id);
    if (pending.ready && pending.generation == epoch.load() && frame_in_manifest(pending.id) && (!overlay || manual_pending_ready || (!slideshow_paused && t - last_slide >= interval_seconds))) {
      publish(pending.buffer, pending.id); discard_pending();
    }
    int lead = interval_seconds / 2 < 15 ? interval_seconds / 2 : 15;
    if (!pending.ready && !busy.load() && t >= retry_after && photo_state()->manifest.count > 0 &&
        (manual_target_pending || retry_requested || !overlay || (!slideshow_paused && ((!shown_in_manifest() || photo_state()->manifest.count > 1) && t - last_slide >= interval_seconds - lead)))) {
      int next = 0;
      if (manual_target_pending) next = manual_target;
      else for (int i = 0; i < photo_state()->manifest.count; ++i) if (!strcmp(shown_id, photo_state()->manifest.frames[i].id)) { next = (i + 1) % photo_state()->manifest.count; break; }
      if (allocate_buffers()) submit(FRAME, displayed == 0 ? 1 : 0, &photo_state()->manifest.frames[next]);
    }
  }
  if (photo_state()->manifest.scene_context_version == 3) schedule_info();

}
} // namespace
void photo_frame_ui_init() {
  ensure_photo_storage();
  if (photo_timer) return;
  last_touch = now();
  photo_timer = lv_timer_create(tick, 1000, nullptr);
}
void photo_frame_confirm_timezone(const char *timezone, const char *posix_timezone) {
  if (!timezone || !posix_timezone || strlen(timezone) >= sizeof(confirmed_timezone) || strlen(posix_timezone) >= sizeof(confirmed_posix_timezone) || !lvgl_port_lock(-1)) return;
  strcpy(confirmed_timezone, timezone); strcpy(confirmed_posix_timezone, posix_timezone); last_minute = -1;
  lvgl_port_unlock();
}
void photo_frame_network_init(const char *url, const char *key) {
  if (!url || !key || strlen(url) >= sizeof(bridge_url) || strlen(key) >= sizeof(bridge_key)) return;
  mutex.store(photo_control_mutex());
  xSemaphoreTake(mutex, portMAX_DELAY);
  if (!photo_network_ready.load()) {
    strcpy(bridge_url, url); strcpy(bridge_key, key);
    photo_network_ready.store(true, std::memory_order_release);
  } else {
    epoch.fetch_add(1);
    strcpy(pending_bridge_url, url); strcpy(pending_bridge_key, key);
    network_update_pending.store(true);
  }
  xSemaphoreGive(mutex);
  ensure_photo_worker();
}
void photo_frame_update_network(const char *url, const char *key) {
  if (!url || !key || strlen(url) >= sizeof(bridge_url) || strlen(key) >= sizeof(bridge_key)) return;
  mutex.store(photo_control_mutex());
  xSemaphoreTake(mutex, portMAX_DELAY);
  epoch.fetch_add(1);
  strcpy(pending_bridge_url, url); strcpy(pending_bridge_key, key);
  network_update_pending.store(true);
  xSemaphoreGive(mutex);
}
void photo_frame_apply_web_preferences(bool enabled, int idle, int interval) {
  if (idle < 30 || idle > 3600 || interval < 15 || interval > 3600) return;
  if (!lvgl_port_lock(-1)) return;
  web_photos_enabled = enabled;
  web_timing_enabled = true;
  idle_seconds = idle;
  interval_seconds = interval;
  if (!enabled) {
    manual_requested = false;
    epoch.fetch_add(1);
  }
  lvgl_port_unlock();
}
bool photo_frame_start_now() {
  if (!mutex || !worker.load(std::memory_order_acquire)) {
    return false;
  }
  if (paused.load()) {
    return false;
  }
  if (!web_photos_enabled) {
    return false;
  }
  epoch.fetch_add(1);
  detach();
  manual_requested = true;
  manifest_ready = false;
  last_ready = 0;
  last_poll = 0;
  last_touch = now();
  retry_after = 0;
  retry_step = 0;
  tick(nullptr);
  return true;
}
void photo_frame_set_touch_owner(photo_frame_touch_owner_cb_t owner) { touch_owner = owner; }
bool photo_frame_touch(bool pressed) {
  return process_photo_touch(pressed, 0, 0);
}
void photo_frame_observe_raw_touch(bool pressed) {
  raw_touch_down = pressed;
  raw_touch_known = true;
  if (!pressed && swallow_voice_release) swallow_voice_release = false;
}
void photo_frame_filter_touch(bool pressed, uint16_t x, uint16_t y,
                              lv_indev_data_t *data) {
  if (swallow_voice_release) {
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  if (voice_active) {
    data->point.x = x; data->point.y = y;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    return;
  }
  // A press that starts on a widget above the photo belongs to that widget until
  // release: it must neither exit the photo nor count as a photo gesture.
  if (pressed && !physical_down &&
      (ui_dashboard_backlight_preview_contains(x, y) ||
       (overlay && touch_owner && touch_owner(x, y)))) touch_passthrough = true;
  if (touch_passthrough) {
    data->point.x = x; data->point.y = y;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (!pressed) touch_passthrough = false;
    return;
  }
  if (process_photo_touch(pressed, x, y)) {
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  if (pressed) {
    data->point.x = x;
    data->point.y = y;
    data->state = LV_INDEV_STATE_PRESSED;
  } else
    data->state = LV_INDEV_STATE_RELEASED;
}
void photo_frame_set_voice_active(bool active) {
  if (active != voice_active && (!raw_touch_known || raw_touch_down)) {
    swallow_voice_release = true;
    for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev))
      if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) lv_indev_reset(indev, nullptr);
  }
  if (active && !voice_active) {
    physical_down = touch_started_in_photo = gesture = false;
    touch_hold_opened = touch_hold_cancelled = false;
    touch_start_action = -1;
    touch_passthrough = false;
  }
  voice_active = active;
  if (!active) { last_touch = now(); last_slide = now(); }
}
void photo_frame_reader_closed() {
  manual_requested = false;
  last_touch = now();
  epoch.fetch_add(1);
}
bool photo_frame_pause_for_ota() {
  paused.store(true);
  mutex.store(photo_control_mutex());
  // Serialize with the submit/worker-create admission checks before observing busy.
  xSemaphoreTake(mutex, portMAX_DELAY);
  epoch.fetch_add(1);
  xSemaphoreGive(mutex);
  if (!photo_state()) return true;
  int64_t deadline = esp_timer_get_time() + 3000000;
  while (busy.load() && esp_timer_get_time() < deadline)
    vTaskDelay(pdMS_TO_TICKS(20));
  if (busy.load()) {
    paused.store(false);
    return false;
  }
  if (lvgl_port_lock(3000)) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (photo_state()->job.complete && photo_state()->job.staging) {
      heap_caps_free(photo_state()->job.staging); photo_state()->job.staging = nullptr;
    }
    photo_state()->job.complete = false;
    xSemaphoreGive(mutex);
    free_buffers();
    manifest_ready = false;
    manual_requested = false;
    last_ready = 0;
    last_poll = 0;
    last_touch = now();
    lvgl_port_unlock();
    return true;
  }
  paused.store(false);
  return false;
}
void photo_frame_resume_after_ota() { paused.store(false); }

#ifdef SIMULATOR
void photo_frame_sim_accelerate() { sim_accelerated = true; }
bool photo_frame_sim_visible() { return overlay != nullptr; }
#endif
