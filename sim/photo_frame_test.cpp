#include "../src/photo_frame.cpp"
#include "../src/ui_dashboard.cpp"
#include "../src/ui_notice.h"
#include <cassert>
#include "brightness_fixture.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>

extern int photo_test_alloc_fail_after;
extern "C" void *sim_heap_watched_pointer;
extern "C" unsigned sim_heap_watched_frees;
static bool overlay_network_change = false;
static photo_result overlay_result = PHOTO_FAILED;
static int64_t fake_seconds = 0;
static bool pointer_down = false;
static int pointer_x = 10, pointer_y = 10;
static int clicks = 0;
static void pointer_read(lv_indev_t *, lv_indev_data_t *data) {
  photo_frame_observe_raw_touch(pointer_down);
  photo_frame_filter_touch(pointer_down, pointer_x, pointer_y, data);
}
static void clicked(lv_event_t *) { clicks++; }
static void pointer(lv_indev_t *indev, bool down, int x, int y) {
  pointer_down = down;
  pointer_x = x;
  pointer_y = y;
  lv_tick_inc(40);
  lv_indev_read(indev);
}
static void hold_for_controls(lv_indev_t *indev, int x = 10, int y = 10) {
  pointer(indev, true, x, y);
  ++fake_seconds;
  tick(nullptr);
  pointer(indev, false, 0, 0);
  assert(overlay && controls_visible);
}
static lv_area_t control_coords(int index) {
  assert(control_buttons[index]);
  lv_obj_update_layout(overlay);
  lv_area_t coords = {};
  lv_obj_get_coords(control_buttons[index], &coords);
  return coords;
}
static void assert_controls_on_screen() {
  assert(control_bar && controls_visible);
  lv_obj_update_layout(overlay);
  lv_area_t bar = {};
  lv_obj_get_coords(control_bar, &bar);
  assert(bar.x1 >= 0 && bar.y1 >= 0 && bar.x2 < 1024 && bar.y2 < 600);
  const int count = load_error ? 6 : 5;
  for (int i = 0; i < count; ++i) {
    assert(!lv_obj_has_flag(control_buttons[i], LV_OBJ_FLAG_HIDDEN));
    lv_area_t coords = control_coords(i);
    assert(coords.x1 >= 0 && coords.y1 >= 0 && coords.x2 < 1024 && coords.y2 < 600);
    assert(coords.x2 - coords.x1 + 1 >= 44 && coords.y2 - coords.y1 + 1 >= 44);
    int action = i == count - 1 ? 5 : i;
    assert(control_at((coords.x1 + coords.x2) / 2, (coords.y1 + coords.y2) / 2) == action);
  }
}
static void tap_control(lv_indev_t *indev, int index) {
  lv_area_t coords = control_coords(index);
  int x = (coords.x1 + coords.x2) / 2, y = (coords.y1 + coords.y2) / 2;
  pointer(indev, true, x, y);
  // The real GT911 path supplies no coordinates on release; the adapter
  // initializes that sample to (0, 0). Do not retain desktop pointer position.
  pointer(indev, false, 0, 0);
}

extern "C" int64_t esp_timer_get_time() { return fake_seconds * 1000000; }
unsigned ulTaskNotifyTake(int, unsigned) { return 0; }
static bool acknowledge_worker = false;
static bool worker_create_fails = false;
static unsigned photo_task_creates = 0, photo_mutex_takes = 0;
void vTaskDelay(unsigned) {
  ++fake_seconds;
  if (acknowledge_worker)
    busy.store(false);
}
int xTaskCreatePinnedToCore(void (*)(void *), const char *, unsigned stack, void *,
                            unsigned, TaskHandle_t *out, int) {
  assert(stack == 12 * 1024); ++photo_task_creates;
  if (worker_create_fails) return 0;
  *out = (void *)1;
  return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t) {}
SemaphoreHandle_t xSemaphoreCreateMutex() { return (void *)1; }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *p) { return p; }
int xSemaphoreTake(SemaphoreHandle_t, unsigned) { ++photo_mutex_takes; return pdTRUE; }
int xSemaphoreGive(SemaphoreHandle_t) { return pdTRUE; }
bool lvgl_port_lock(int) { return true; }
void lvgl_port_unlock() {}
photo_result photo_fetch_manifest(const char *, const char *, photo_manifest *,
                                  photo_cancel_fn, void *, photo_diagnostic *) {
  return PHOTO_FAILED;
}
photo_result photo_fetch_pixels(const char *, const char *,
                                const photo_frame_entry *, uint8_t *,
                                photo_cancel_fn, void *, photo_diagnostic *) {
  return PHOTO_FAILED;
}
photo_result photo_fetch_context(const char *, const char *, photo_context *, photo_cancel_fn, void *, photo_diagnostic *, int, const char *) { return PHOTO_FAILED; }
photo_result photo_fetch_overlay(const char *, const char *, const photo_overlay_block *, uint8_t *, photo_cancel_fn cancel, void *ctx, photo_diagnostic *, int) {
  if (overlay_network_change) {
    assert(!cancel(ctx));
    photo_frame_update_network("next-fixture", "next-key");
    assert(cancel(ctx));
  }
  return overlay_result;
}
static void complete_context_404() { if (busy && photo_state()->job.kind == CONTEXT) { photo_state()->job.result = PHOTO_NOT_FOUND; photo_state()->job.complete = true; busy = false; tick(nullptr); } }
static void complete_manifest() {
  assert(busy.load() && photo_state()->job.kind == MANIFEST);
  photo_state()->job.manifest = {};
  strcpy(photo_state()->job.manifest.state, "ready");
  photo_state()->job.manifest.idle = 300;
  photo_state()->job.manifest.interval = 60;
  photo_state()->job.manifest.stale = 900;
  photo_state()->job.manifest.count = 2;
  memset(photo_state()->job.manifest.frames[0].id, 'a', 64);
  memset(photo_state()->job.manifest.frames[1].id, 'b', 64);
  photo_state()->job.result = PHOTO_OK;
  photo_state()->job.complete = true;
  busy = false;
}
static void complete_frame(photo_result r = PHOTO_OK) {
  assert(busy.load() && photo_state()->job.kind == FRAME);
  photo_state()->job.result = r;
  photo_state()->job.complete = true;
  busy = false;
}

static unsigned redraw_flushes = 0;
static void count_redraw_flush(lv_display_t *display, const lv_area_t *, uint8_t *) {
  ++redraw_flushes;
  lv_display_flush_ready(display);
}
static unsigned refresh_photo_display(lv_display_t *display) {
  redraw_flushes = 0;
  lv_refr_now(display);
  return redraw_flushes;
}
static void test_paused_photo_redraw(const web_preferences_t &prefs) {
  // Match the panel's two full-size DIRECT buffers. Flushes count the regions
  // actually sent to the display, after LVGL clips and merges invalidations.
  alignas(64) static uint16_t first[1024 * 600], second[1024 * 600];
  auto *display = lv_display_get_default();
  lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(display, first, second, sizeof(first), LV_DISPLAY_RENDER_MODE_DIRECT);
  lv_display_set_flush_cb(display, count_redraw_flush);
  detach();
  assert(!lv_obj_has_flag(tileview, LV_OBJ_FLAG_HIDDEN));
  lv_tileview_set_tile(tileview, nav_tiles[0], LV_ANIM_OFF);
  refresh_photo_display(display);
  assert(lv_obj_is_visible(lbl_datetime));
  lv_label_set_text(lbl_datetime, "Shown");
  assert(refresh_photo_display(display) > 0);
  assert(allocate_buffers());
  memset(buffers[0], 0, PHOTO_FRAME_BYTES);
  photo_state()->manifest = {};
  last_poll = last_ready = context_poll = now();
  publish(0, "static-fixture");
  photo_frame_confirm_timezone(prefs.timezone, prefs.posix_timezone);
  auto &ctx = photo_state()->context;
  ctx.version = 3; ctx.clock_enabled = true;
  strcpy(ctx.locale, "en"); strcpy(ctx.clock_format, "24h");
  strcpy(ctx.timezone, prefs.timezone);
  context_known = true;
  setenv("HOMEDASH_SIM_FIXED_CLOCK", "1793362000", 1);
  execute_control(2);
  assert(slideshow_paused);
  tick(nullptr);
  assert(clock_panel && clock_label && !lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  assert(refresh_photo_display(display) > 0);
  for (int i = 0; i < 10; ++i) {
    ++fake_seconds;
    tick(nullptr);
    assert(refresh_photo_display(display) == 0 && "unchanged paused photo flushed");
  }

  setenv("HOMEDASH_SIM_FIXED_CLOCK", "1793362060", 1);
  tick(nullptr);
  assert(refresh_photo_display(display) > 0);
  set_info_hidden(true);
  assert(refresh_photo_display(display) > 0);
  tick(nullptr);
  assert(refresh_photo_display(display) == 0 && "hidden clock dirtied the photo");
  set_info_hidden(false);
  tick(nullptr);
  assert(refresh_photo_display(display) > 0);
  photo_frame_confirm_timezone("Invalid/Fixture", prefs.posix_timezone);
  tick(nullptr);
  assert(lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  assert(refresh_photo_display(display) > 0);
  const auto check_ineligible_clock_toggle = [&] {
    // A flush may occur between a control action and the next photo tick.
    execute_control(3);
    assert(info_hidden);
    assert(refresh_photo_display(display) == 0);
    execute_control(3);
    assert(!info_hidden);
    assert(lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_flag(date_label, LV_OBJ_FLAG_HIDDEN));
    assert(refresh_photo_display(display) == 0);
  };
  check_ineligible_clock_toggle();
  photo_frame_confirm_timezone(prefs.timezone, prefs.posix_timezone);
  tick(nullptr);
  assert(!lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  assert(refresh_photo_display(display) > 0);
  ctx.clock_enabled = false;
  tick(nullptr);
  assert(!clock_panel && lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  assert(refresh_photo_display(display) > 0);
  check_ineligible_clock_toggle();
  ctx.clock_enabled = true;
  tick(nullptr);
  assert(clock_panel && !lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  assert(refresh_photo_display(display) > 0);

  show_controls();
  assert(refresh_photo_display(display) > 0);
  tick(nullptr);
  assert(refresh_photo_display(display) == 0 && "unchanged controls dirtied the photo");
  execute_control(2);
  assert(!slideshow_paused && refresh_photo_display(display) > 0);
  clear_controls();
  assert(refresh_photo_display(display) > 0);

  assert(lv_obj_has_flag(tileview, LV_OBJ_FLAG_HIDDEN));
  lv_label_set_text(lbl_datetime, "Covered");
  assert(refresh_photo_display(display) == 0 && "covered dashboard dirtied the photo");
  detach();
  assert(!lv_obj_has_flag(tileview, LV_OBJ_FLAG_HIDDEN));
  assert(!strcmp(lv_label_get_text(lbl_datetime), "Covered"));
  assert(refresh_photo_display(display) > 0);
  lv_obj_add_flag(tileview, LV_OBJ_FLAG_HIDDEN);
  publish(0, "second-fixture");
  detach();
  assert(lv_obj_has_flag(tileview, LV_OBJ_FLAG_HIDDEN));
  lv_obj_clear_flag(tileview, LV_OBJ_FLAG_HIDDEN);
  unsetenv("HOMEDASH_SIM_FIXED_CLOCK");
}
static void test_info_v4(const web_preferences_t &prefs) {
  detach();
  assert(allocate_buffers());
  memset(buffers[0], 0, PHOTO_FRAME_BYTES);
  web_photos_enabled = true; busy = false; reset_job(photo_state()->job);
  photo_state()->manifest = {}; strcpy(photo_state()->manifest.state, "ready");
  photo_state()->manifest.scene_context_version = 3; photo_state()->manifest.overlay_context_version = 2;
  photo_state()->manifest.info_context_version = 4; photo_state()->manifest.count = 1;
  memset(photo_state()->manifest.frames[0].id, 'e', 64);
  strcpy(photo_state()->manifest.frames[0].taken, "2023-12-07"); strcpy(photo_state()->manifest.frames[0].place, "Belgrade");
  manifest_ready = true; protocol_negotiated = true; last_ready = last_poll = now();
  publish(0, photo_state()->manifest.frames[0].id);
  photo_frame_confirm_timezone(prefs.timezone, prefs.posix_timezone);
  setenv("HOMEDASH_SIM_FIXED_CLOCK", "1796665200", 1);  // 2026-12-07
  context_poll = 0; tick(nullptr);
  assert(busy && photo_state()->job.kind == CONTEXT && photo_state()->job.version == 4);
  photo_context &c = photo_state()->job.context; c = {};
  c.version = 4; c.server_time = 1796665200; c.clock_enabled = true;
  strcpy(c.locale, "en"); strcpy(c.clock_format, "24h"); strcpy(c.timezone, prefs.timezone);
  c.weather = {true, true, true, 4, 3, -1, 6, "Cloudy", 1796667000};
  c.event = {}; c.event.valid = true; strcpy(c.event.title, "Training");
  c.event.start = 1796665200 + 50 * 60; c.event.end = c.event.start + 3600; c.event.expires_at = 1796665500;
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  // Data only: no raster download is ever scheduled for v4.
  assert(!busy || photo_state()->job.kind != CARD);
  assert(context_known && info_panel && !lv_obj_has_flag(info_panel, LV_OBJ_FLAG_HIDDEN));
  assert(!lv_obj_has_flag(info_weather, LV_OBJ_FLAG_HIDDEN) && !strcmp(lv_label_get_text(info_weather_text), "4° · Cloudy"));
  assert(!strcmp(lv_label_get_text(info_weather_range), "-1° / 6°"));
  assert(!lv_obj_has_flag(info_event, LV_OBJ_FLAG_HIDDEN) && !strcmp(lv_label_get_text(info_event_status), "in 50 min"));
  assert(strstr(lv_label_get_text(info_event_text), "Training") && lv_obj_has_flag(info_event_note, LV_OBJ_FLAG_HIDDEN));
  assert(!strcmp(lv_label_get_text(info_badge), "3 years ago") && !strcmp(lv_label_get_text(info_caption_text), "December 7, 2023 · Belgrade"));
  assert(!lv_obj_has_flag(info_caption, LV_OBJ_FLAG_HIDDEN) && !clock_panel && !clock_label);
  // Tap-to-hide covers the block and the caption.
  set_info_hidden(true); tick(nullptr);
  assert(lv_obj_has_flag(info_panel, LV_OBJ_FLAG_HIDDEN) && lv_obj_has_flag(info_caption, LV_OBJ_FLAG_HIDDEN));
  set_info_hidden(false); tick(nullptr);
  assert(!lv_obj_has_flag(info_panel, LV_OBJ_FLAG_HIDDEN) && !lv_obj_has_flag(info_caption, LV_OBJ_FLAG_HIDDEN));
  // An expired event stays through the grace period and asks for a replacement early.
  if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  fake_seconds += 301; context_poll = context_requested = esp_timer_get_time() / 1000000 - 30; tick(nullptr);
  assert(!lv_obj_has_flag(info_event, LV_OBJ_FLAG_HIDDEN));
  // The manifest poll may win this tick; the context request follows next.
  if (busy && photo_state()->job.kind == MANIFEST) { photo_state()->job.result = PHOTO_CANCELLED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  assert(busy && photo_state()->job.kind == CONTEXT);
  photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr);
  fake_seconds += kCardStaleGraceS; tick(nullptr);
  assert(lv_obj_has_flag(info_event, LV_OBJ_FLAG_HIDDEN) && !lv_obj_has_flag(info_weather, LV_OBJ_FLAG_HIDDEN));
  // Another locale and no caption data: strings follow the context locale.
  if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  photo_state()->manifest.frames[0].taken[0] = photo_state()->manifest.frames[0].place[0] = 0;
  context_poll = 0; tick(nullptr); assert(busy && photo_state()->job.kind == CONTEXT);
  photo_context &d = photo_state()->job.context; d = {};
  d.version = 4; d.server_time = 1796665200 + 1000; d.clock_enabled = false;
  strcpy(d.locale, "ru"); strcpy(d.clock_format, "24h"); strcpy(d.timezone, prefs.timezone);
  d.event.valid = true; strcpy(d.event.title, "Тренировка"); d.event.partial = true;
  d.event.start = 1796665200 - 600; d.event.end = 1796665200 + 1200; d.event.expires_at = d.server_time + 300;
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(lv_obj_has_flag(info_top, LV_OBJ_FLAG_HIDDEN) && lv_obj_has_flag(info_divider, LV_OBJ_FLAG_HIDDEN));
  assert(lv_obj_has_flag(info_weather, LV_OBJ_FLAG_HIDDEN) && !strcmp(lv_label_get_text(info_event_status), "идёт · ещё 20 мин"));
  assert(!lv_obj_has_flag(info_event_note, LV_OBJ_FLAG_HIDDEN) && !strcmp(lv_label_get_text(info_event_note), "По доступным календарям"));
  assert(lv_obj_has_flag(info_caption, LV_OBJ_FLAG_HIDDEN));
  // Bridge without v4 keeps the v3 scene.
  photo_state()->manifest.info_context_version = 0;
  if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  context_poll = 0; tick(nullptr); assert(busy && photo_state()->job.kind == CONTEXT && photo_state()->job.version == 3);
  photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr);
  unsetenv("HOMEDASH_SIM_FIXED_CLOCK");
  detach();
  std::puts("PASS: info context v4 block, caption, grace expiry, hide toggle and v3 fallback");
}

int main() {
  lv_init();
  lv_display_create(1024, 600);
  if (const char *scenario = getenv("PHOTO_STATE_OOM")) {
    if (!strcmp(scenario, "worker-transfer")) {
      photo_frame_ui_init();
      photo_frame_network_init("fixture", "fixture");
      assert(photo_state() && worker.load() && !overlay);
      photo_overlay_block block = {};
      strcpy(block.kind, "weather");
      block.width = 2; block.height = 2;
      for (int changed = 0; changed < 2; ++changed) {
        auto *staging = static_cast<uint8_t *>(heap_caps_malloc(8, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        assert(staging);
        sim_heap_watched_pointer = staging; sim_heap_watched_frees = 0;
        overlay_network_change = changed;
        overlay_result = PHOTO_OK;
        assert(submit(CARD, 0, nullptr, &block, staging));
        assert(busy.load() && photo_state()->job.staging == staging);
        process_photo_job();
        assert(!busy.load() && photo_state()->job.complete && photo_state()->job.result == PHOTO_OK);
        assert(photo_state()->job.staging == staging && !photo_state()->active.staging && sim_heap_watched_frees == 0);
        tick(nullptr);
        assert(!photo_state()->job.staging && !photo_state()->completed.staging && sim_heap_watched_frees == 1);
        tick(nullptr);
        assert(sim_heap_watched_frees == 1);
        sim_heap_watched_pointer = nullptr;
      }
      assert(!strcmp(bridge_url, "next-fixture"));
      puts("PASS: worker CARD staging handoff and in-flight network cancellation");
      return 0;
    }
    const bool task_failure = !strcmp(scenario, "task-pause");
    const bool ota = task_failure || !strcmp(scenario, "ota");
    const bool clear = !strcmp(scenario, "clear");
    const bool handoff = clear || !strcmp(scenario, "handoff");
    if (task_failure) worker_create_fails = true; else photo_test_alloc_fail_after = 0;
    photo_frame_ui_init();
    photo_frame_network_init("fixture", "fixture");
    assert(!photo_frame_start_now());
    if (handoff) photo_frame_update_network(clear ? "" : "new-fixture", clear ? "" : "new-key");
    if (ota) assert(photo_frame_pause_for_ota());
    unsigned creates = photo_task_creates;
    photo_test_alloc_fail_after = -1; worker_create_fails = false;
    fake_seconds = 29; tick(nullptr); assert(!worker.load());
    fake_seconds = 31; tick(nullptr);
    if (ota) {
      photo_frame_network_init("latest-fixture", "latest-key");
      assert(!worker.load() && photo_task_creates == creates);
      photo_frame_resume_after_ota(); tick(nullptr);
    }
    assert(worker.load());
    if (handoff && !ota) {
      assert(!strcmp(bridge_url, clear ? "" : "new-fixture"));
      assert(!strcmp(bridge_key, clear ? "" : "new-key"));
    }
    if (ota) { assert(!strcmp(bridge_url,"latest-fixture") && !strcmp(bridge_key,"latest-key")); }
    auto *original_payload = photo_state(); unsigned workers = photo_task_creates;
    photo_frame_ui_init(); tick(nullptr);
    assert(photo_state() == original_payload && photo_task_creates == workers);
    assert(original_payload->job.diagnostic.stage);
    // A pending handoff must not accept a job with a new epoch and old URL.
    photo_frame_update_network("next-fixture", "next-key");
    assert(!submit(MANIFEST,0,nullptr));
    puts("PASS: photo payload/worker OOM, latest config, OTA defer and stable ownership");
    return 0;
  }
  ui_dashboard_create();
  photo_frame_ui_init();
  photo_frame_network_init("fixture", "fixture");
  lv_obj_t *button = lv_button_create(lv_screen_active());
  lv_obj_set_size(button, 100, 100);
  lv_obj_set_pos(button, 0, 0);
  lv_obj_add_event_cb(button, clicked, LV_EVENT_CLICKED, nullptr);
  lv_obj_update_layout(lv_screen_active());
  lv_indev_t *indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, pointer_read);
  // Before the first input poll, assume an ongoing touch until release.
  photo_frame_set_voice_active(true);
  pointer(indev, true, 10, 10); pointer(indev, false, 0, 0);
  assert(clicks == 0);
  pointer(indev, true, 10, 10); pointer(indev, false, 0, 0);
  assert(clicks == 1);
  photo_frame_set_voice_active(false);
  clicks = 0;
  // Cancel a dashboard press before showing voice: a synthetic release must
  // not click the previously pressed LVGL object.
  pointer(indev, true, 10, 10);
  photo_frame_set_voice_active(true);
  pointer(indev, true, 10, 10);
  pointer(indev, false, 0, 0);
  assert(clicks == 0);
  photo_frame_set_voice_active(false);
  pointer(indev, true, 10, 10);
  pointer(indev, false, 0, 0);
  assert(clicks == 1);
  clicks = 0;
  // Closing voice mid-press cancels the old target and cannot click the
  // dashboard beneath it; a fresh tap after release still works.
  lv_obj_t *voice_test_button = lv_button_create(lv_screen_active());
  lv_obj_set_pos(voice_test_button, 0, 0);
  lv_obj_set_size(voice_test_button, 100, 100);
  lv_obj_add_event_cb(voice_test_button, clicked, LV_EVENT_CLICKED, nullptr);
  lv_obj_move_foreground(voice_test_button);
  lv_obj_update_layout(lv_screen_active());
  photo_frame_set_voice_active(true);
  pointer(indev, true, 10, 10);
  photo_frame_set_voice_active(false);
  lv_obj_add_flag(voice_test_button, LV_OBJ_FLAG_HIDDEN);
  pointer(indev, true, 10, 10);
  pointer(indev, false, 0, 0);
  assert(clicks == 0);
  pointer(indev, true, 10, 10); pointer(indev, false, 0, 0);
  assert(clicks == 1);
  // Rapid close/open while held also cancels the original press.
  clicks = 0;
  lv_obj_clear_flag(voice_test_button, LV_OBJ_FLAG_HIDDEN);
  photo_frame_set_voice_active(true);
  pointer(indev, true, 10, 10);
  photo_frame_set_voice_active(false);
  photo_frame_set_voice_active(true);
  pointer(indev, true, 10, 10); pointer(indev, false, 0, 0);
  assert(clicks == 0);
  pointer(indev, true, 10, 10); pointer(indev, false, 0, 0);
  assert(clicks == 1);
  photo_frame_set_voice_active(false);
  lv_obj_delete(voice_test_button);
  clicks = 0;
  fake_seconds = 299;
  tick(nullptr);
  assert(!busy.load());
  fake_seconds = 300;
  tick(nullptr);
  assert(photo_state()->job.kind == MANIFEST);
  complete_manifest();
  tick(nullptr);
  assert(photo_state()->job.kind == FRAME);
  complete_frame();
  ui_dashboard_open_settings();
  ui_dashboard_update_recovery("HomeDash-Setup-DEMO", "TestOnlyPassword", "http://192.168.4.1");
  reveal_password_cb(nullptr);
  assert(settings_reveal_until_us);
  tick(nullptr);
  assert(!settings_reveal_until_us);
  assert(!strcmp(lv_label_get_text(settings_password), "****************"));
  assert(overlay && displayed >= 0);
  assert(shown_id[0] == 'a');
  complete_context_404();
  // A stationary hold opens controls without exiting on release. A short tap
  // is handled separately below and never reaches the dashboard underneath.
  lv_obj_t *initial_overlay = overlay;
  clear_controls();
  pointer(indev, true, 10, 10);
  assert(overlay == initial_overlay && !controls_visible);
  pointer(indev, true, 15, 14); // Small finger jitter remains a stationary hold.
  ++fake_seconds; tick(nullptr);
  assert(overlay == initial_overlay && controls_visible);
  pointer(indev, false, 0, 0);
  assert(overlay == initial_overlay && controls_visible && clicks == 0);
  assert_controls_on_screen();
  tap_control(indev, 1);
  assert(manual_target_pending && manual_target_id[0] == 'b');
  tap_control(indev, 0);
  assert(!manual_target_pending && shown_id[0] == 'a');
  // Opening controls under the finger must not activate the newly shown Exit.
  lv_area_t exit_area = control_coords(4);
  clear_controls();
  hold_for_controls(indev, (exit_area.x1 + exit_area.x2) / 2, (exit_area.y1 + exit_area.y2) / 2);
  assert(overlay == initial_overlay && controls_visible);
  fake_seconds += 5; tick(nullptr);
  assert(!controls_visible && overlay == initial_overlay);
  // Movement outside the tap slop cancels a hold even below swipe distance.
  pointer(indev, true, 300, 240); pointer(indev, true, 325, 240);
  ++fake_seconds; tick(nullptr);
  assert(!controls_visible && overlay == initial_overlay);
  pointer(indev, false, 0, 0);
  assert(!controls_visible && overlay == initial_overlay);
  // A horizontal swipe advances in manifest order and replaces only after the
  // requested image is ready.
  pointer(indev, true, 300, 240); pointer(indev, true, 380, 245); pointer(indev, false, 0, 0);
  assert(manual_target_pending && manual_target_id[0] == 'b');
  tick(nullptr); assert(busy && photo_state()->job.kind == FRAME && photo_state()->job.frame.id[0] == 'b');
  unsigned obsolete_generation = photo_state()->job.generation;
  pointer(indev, true, 380, 240); pointer(indev, true, 300, 245); pointer(indev, false, 0, 0);
  assert(!manual_target_pending && shown_id[0] == 'a' && epoch.load() != obsolete_generation);
  complete_frame(); tick(nullptr);
  assert(shown_id[0] == 'a' && overlay == initial_overlay && !manual_target_pending);
  // A fresh next request can proceed after the obsolete response is discarded.
  pointer(indev, true, 300, 240); pointer(indev, true, 380, 245); pointer(indev, false, 0, 0);
  assert(manual_target_pending && manual_target_id[0] == 'b');
  tick(nullptr); assert(busy && photo_state()->job.kind == FRAME && photo_state()->job.frame.id[0] == 'b');
  complete_frame(); tick(nullptr); assert(shown_id[0] == 'b');
  assert(overlay == initial_overlay);
  complete_context_404();
  // Pause stops timed changes but manual navigation continues to work.
  hold_for_controls(indev);
  assert_controls_on_screen();
  tap_control(indev, 2);
  assert(slideshow_paused);
  pointer(indev, true, 400, 240); pointer(indev, true, 480, 240); pointer(indev, false, 0, 0);
  assert(manual_target_pending && manual_target_id[0] == 'a');
  tick(nullptr); assert(busy && photo_state()->job.kind == FRAME && photo_state()->job.frame.id[0] == 'a');
  complete_frame(); tick(nullptr); assert(shown_id[0] == 'a' && slideshow_paused);
  complete_context_404();
  assert_controls_on_screen();
  tap_control(indev, 4);
  assert(!overlay && !slideshow_paused && !info_hidden);
  // An unfinished transfer from the previous idle generation cannot publish.
  fake_seconds = 600;
  last_poll = fake_seconds - 60;
  last_touch = fake_seconds - idle_seconds;
  tick(nullptr);
  assert(photo_state()->job.kind == MANIFEST);
  unsigned old = photo_state()->job.generation;
  assert(!photo_frame_touch(true));
  assert(epoch.load() != old);
  photo_frame_touch(false);
  complete_manifest();
  tick(nullptr);
  assert(!overlay);
  // Reader prevents entry and close resets idle.
  open_reader("fixture", "fixture", "fixture", nullptr, nullptr);
  fake_seconds = 1000;
  tick(nullptr);
  assert(!busy.load());
  reader_close_cb(nullptr);
  fake_seconds = 1299;
  tick(nullptr);
  assert(!busy.load());
  fake_seconds = 1300;
  tick(nullptr);
  assert(photo_state()->job.kind == MANIFEST);
  complete_manifest();
  tick(nullptr);
  complete_frame(PHOTO_FAILED);
  photo_state()->job.diagnostic = {"deadline", 200, 0, 8192};
  tick(nullptr);
  assert(!overlay);
  assert(retry_after > fake_seconds);
  fake_seconds += 60;
  tick(nullptr);
  assert(photo_state()->job.kind == MANIFEST);
  complete_manifest();
  tick(nullptr);
  complete_frame();
  tick(nullptr);
  assert(overlay);
  // Just before source expiry the current photo remains visible. Once it
  // expires, stale context/manifest data is stopped while Retry stays available.
  lv_obj_t *stale_overlay = overlay;
  slideshow_paused = true;
  last_ready = fake_seconds - stale_seconds + 1;
  last_poll = fake_seconds;
  busy = false;
  photo_state()->job.complete = false;
  tick(nullptr);
  assert(overlay == stale_overlay && manifest_ready && !busy.load());
  last_ready = fake_seconds - stale_seconds;
  tick(nullptr);
  assert(overlay == stale_overlay && !manifest_ready && load_error);
  assert(busy && photo_state()->job.kind == MANIFEST && stale_refresh_pending);
  photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(overlay == stale_overlay && load_error && retry_requested);
  hold_for_controls(indev);
  assert(controls_visible && control_status && !lv_obj_has_flag(control_status, LV_OBJ_FLAG_HIDDEN));
  assert_controls_on_screen();
  tap_control(indev, 4);
  assert(retry_requested && !stale_refresh_pending);
  tick(nullptr); assert(busy && photo_state()->job.kind == MANIFEST);
  complete_manifest(); tick(nullptr);
  assert(overlay == stale_overlay && manifest_ready && shown_id[0] == 'a');
  if (busy && photo_state()->job.kind == CONTEXT) complete_context_404();
  assert(busy && photo_state()->job.kind == FRAME && photo_state()->job.frame.id[0] == 'b');
  complete_frame(); tick(nullptr);
  assert(overlay == stale_overlay && shown_id[0] == 'b' && !load_error && !retry_requested);
  complete_context_404();
  // The expired manifest never starts a frame until a fresh ready response.
  assert(manifest_ready && overlay == stale_overlay);
  slideshow_paused = false;
  // Slide timing uses the playlist between manifest polls.
  fake_seconds = 3000;
  last_touch = fake_seconds - 300;
  last_poll = fake_seconds;
  last_ready = fake_seconds;
  retry_after = 0;
  interval_seconds = 15;
  photo_state()->manifest = {};
  photo_state()->manifest.count = 2;
  memset(photo_state()->manifest.frames[0].id, 'a', 64);
  memset(photo_state()->manifest.frames[1].id, 'b', 64);
  manifest_ready = true;
  assert(allocate_buffers());
  publish(0, photo_state()->manifest.frames[0].id);
  context_poll = fake_seconds;
  fake_seconds += 14;
  tick(nullptr);
  assert(!busy.load());
  fake_seconds++;
  tick(nullptr);
  assert(busy.load() && photo_state()->job.kind == FRAME);
  assert(photo_state()->job.frame.id[0] == 'b');
  complete_frame();
  tick(nullptr);
  assert(shown_id[0] == 'b');
  complete_context_404();
  // A one-frame playlist must not download the same frame again.
  photo_state()->manifest.frames[0] = photo_state()->manifest.frames[1];
  photo_state()->manifest.count = 1;
  fake_seconds += 15;
  tick(nullptr);
  assert(!busy.load());
  // Disabled and empty manifests release both buffers after worker completion.
  for (const char *state : {"disabled", "empty"}) {
    assert(allocate_buffers());
    publish(0, photo_state()->manifest.frames[0].id);
    assert(submit(MANIFEST, 0, nullptr));
    complete_manifest();
    strcpy(photo_state()->job.manifest.state, state);
    photo_state()->job.manifest.count = 0;
    tick(nullptr);
    assert(!overlay && !buffers[0] && !buffers[1] && !manifest_ready);
  }
  // A worker that misses the OTA deadline retains buffers; after
  // acknowledgement the photo UI and buffers are released and the cached
  // manifest is cleared.
  assert(allocate_buffers());
  publish(0, photo_state()->manifest.frames[0].id);
  manifest_ready = true;
  busy = true;
  acknowledge_worker = false;
  unsigned takes_before_pause = photo_mutex_takes;
  assert(!photo_frame_pause_for_ota());
  assert(photo_mutex_takes > takes_before_pause); // Barrier precedes observing busy.

  assert(buffers[0] && buffers[1]);
  acknowledge_worker = true;
  assert(photo_frame_pause_for_ota());
  assert(!buffers[0] && !buffers[1]);
  assert(!manifest_ready && !overlay);
  photo_frame_resume_after_ota();
  // The web command starts without waiting for the idle threshold.
  fake_seconds = 5000;
  last_touch = fake_seconds;
  last_poll = fake_seconds;
  retry_after = fake_seconds + 300;
  lv_tileview_set_tile(tileview, nav_tiles[2], LV_ANIM_OFF);
  lv_obj_update_layout(lv_screen_active());
  assert(photo_frame_start_now());
  assert(busy.load() && photo_state()->job.kind == MANIFEST);
  assert(manual_requested);
  complete_manifest();
  tick(nullptr);
  assert(busy.load() && photo_state()->job.kind == FRAME);
  complete_frame();
  tick(nullptr);
  assert(overlay);
  // The temporary brightness toolbar receives touch without exiting photo mode.
  brightness_fixture::ready = true; brightness_fixture::preview = true;
  ui_dashboard_show_backlight_preview();lv_obj_update_layout(lv_screen_active());
  assert(ui_dashboard_backlight_preview_contains(650,40));
  pointer(indev,true,650,40);pointer(indev,false,650,40);
  assert(overlay && !brightness_fixture::preview && lv_obj_has_flag(backlight_preview_bar,LV_OBJ_FLAG_HIDDEN));
  brightness_fixture::ready = false;

  complete_context_404();
  assert(lv_tileview_get_tile_active(tileview) == nav_tiles[2]);
  // A held photo touch must never click a voice control that appears under it.
  int voice_clicks_before = clicks;
  pointer(indev, true, 740, 20);
  photo_frame_set_voice_active(true);
  lv_obj_t *voice_button = lv_btn_create(lv_screen_active());
  lv_obj_set_pos(voice_button, 700, 0);
  lv_obj_set_size(voice_button, 100, 80);
  lv_obj_add_event_cb(voice_button, clicked, LV_EVENT_CLICKED, nullptr);
  lv_obj_move_foreground(voice_button);
  lv_obj_update_layout(lv_screen_active());
  pointer(indev, true, 740, 20);
  pointer(indev, false, 0, 0);
  assert(clicks == voice_clicks_before);
  // A new touch after the physical release must reach the voice control.
  pointer(indev, true, 740, 20);
  pointer(indev, false, 0, 0);
  assert(clicks == voice_clicks_before + 1);
  lv_obj_delete(voice_button);
  photo_frame_set_voice_active(false);
  // Opening voice interrupts a held photo gesture without completing it.
  pointer(indev, true, 740, 20);
  assert(physical_down && touch_started_in_photo);
  photo_frame_set_voice_active(true);
  lv_indev_data_t voice_data = {};
  photo_frame_observe_raw_touch(true);
  photo_frame_filter_touch(true, 300, 200, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_RELEASED);
  photo_frame_observe_raw_touch(false);
  photo_frame_filter_touch(false, 0, 0, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_RELEASED);
  photo_frame_set_voice_active(false);
  pointer(indev, false, 0, 0);
  assert(overlay && !physical_down && !touch_started_in_photo);
  tick(nullptr);
  assert(overlay);
  // Closing voice during a touch consumes the rest of that touch.
  photo_frame_set_voice_active(true);
  photo_frame_observe_raw_touch(true);
  photo_frame_filter_touch(true, 740, 20, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_PRESSED);
  photo_frame_set_voice_active(false);
  photo_frame_observe_raw_touch(true);
  photo_frame_filter_touch(true, 740, 20, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_RELEASED && !physical_down);
  photo_frame_observe_raw_touch(false);
  photo_frame_filter_touch(false, 0, 0, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_RELEASED && overlay && !physical_down);
  // Voice can open and close before another input poll during a photo press.
  pointer(indev, true, 740, 20);
  assert(physical_down);
  photo_frame_set_voice_active(true);
  photo_frame_set_voice_active(false);
  photo_frame_observe_raw_touch(true);
  photo_frame_filter_touch(true, 740, 20, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_RELEASED && !physical_down);
  photo_frame_observe_raw_touch(false);
  photo_frame_filter_touch(false, 0, 0, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_RELEASED && overlay && !physical_down);
  pointer(indev, false, 0, 0);
  // The wake filter can consume the press before photo sees any samples.
  ui_screen_off = true; wake_swallow_until_release = false;
  lv_indev_data_t wake_data = {};
  photo_frame_observe_raw_touch(true);
  assert(ui_dashboard_filter_wake_touch(true, &wake_data));
  photo_frame_set_voice_active(true);
  photo_frame_set_voice_active(false);
  photo_frame_observe_raw_touch(true);
  assert(ui_dashboard_filter_wake_touch(true, &wake_data));
  photo_frame_observe_raw_touch(false);
  assert(ui_dashboard_filter_wake_touch(false, &wake_data));
  // A release consumed by the wake filter still clears the pending guard.
  photo_frame_observe_raw_touch(false);
  photo_frame_filter_touch(false, 0, 0, &voice_data);
  assert(voice_data.state == LV_INDEV_STATE_RELEASED && overlay && !physical_down);
  // A notice card above the photo owns its touches: a tap hides only the card.
  ui_notice_create([]() -> uint64_t { return 1000; }, nullptr, nullptr);
  photo_frame_set_touch_owner(ui_notice_contains);
  notice::List notices = {};
  assert(notice::parse("{\"v\":1,\"notices\":["
                       "{\"notice_id\":\"1\",\"rev\":1,\"urgency\":\"normal\",\"title\":\"First\",\"body\":\"one\\ntwo\\nthree\\nfour\",\"expires_in_ms\":60000},"
                       "{\"notice_id\":\"2\",\"rev\":1,\"urgency\":\"info\",\"title\":\"Second\",\"body\":\"\",\"expires_in_ms\":60000}]}",
                       1000, &notices));
  ui_notice_apply(&notices);
  lv_obj_t *notice_photo = overlay;
  assert(overlay && ui_notice_contains(500, 60) && !ui_notice_contains(10, 60));
  pointer(indev, true, 500, 60);
  assert(!physical_down && !touch_started_in_photo);
  pointer(indev, false, 0, 0);
  assert(!strcmp(ui_notice_sim_title(), "Second") && overlay == notice_photo);
  // Holding or dragging on the card neither opens controls nor changes the photo.
  pointer(indev, true, 500, 40);
  ++fake_seconds; tick(nullptr);
  assert(!controls_visible && overlay == notice_photo);
  pointer(indev, true, 500, 400);
  pointer(indev, false, 0, 0);
  assert(!ui_notice_is_visible() && overlay == notice_photo && !controls_visible && !busy.load());
  // Without a card the same point belongs to the photo again.
  assert(!ui_notice_contains(500, 60));
  // A tap beside a visible card still exits the photo and keeps the card.
  notices.cards[0].rev = 2;
  ui_notice_apply(&notices);
  assert(ui_notice_is_visible());
  // Exit is explicit, and the same gesture cannot relaunch the frame.
  pointer(indev, true, 940, 20);
  pointer(indev, false, 0, 0);
  assert(!overlay && !manual_requested && !busy.load());
  assert(ui_notice_is_visible());
  notices.count = 0;
  ui_notice_apply(&notices);
  assert(!ui_notice_is_visible());
  // A failed manual attempt leaves photo mode closed.
  assert(photo_frame_start_now());
  assert(busy.load() && photo_state()->job.kind == MANIFEST);
  photo_state()->job.result = PHOTO_FAILED;
  photo_state()->job.diagnostic = {"HTTP", 401, 0};
  photo_state()->job.complete = true;
  busy = false;
  tick(nullptr);
  assert(!overlay);
  photo_frame_touch(true);
  photo_frame_touch(false);
  // A touch while a manual frame is loading cancels the force override too.
  assert(photo_frame_start_now());
  complete_manifest();
  tick(nullptr);
  assert(busy.load() && photo_state()->job.kind == FRAME);
  photo_frame_touch(true);
  photo_frame_touch(false);
  complete_frame();
  tick(nullptr);
  assert(!overlay && !manual_requested);
  assert(photo_frame_start_now());
  complete_manifest();
  strcpy(photo_state()->job.manifest.state, "disabled");
  photo_state()->job.manifest.count = 0;
  tick(nullptr);
  assert(!overlay && !manual_requested);
  paused = true;
  assert(!photo_frame_start_now());
  paused = false;
  // Keep the current image visible throughout manifest refresh, frame loading
  // and a failed next-frame transfer; replace its source only on success.
  assert(photo_frame_start_now());
  complete_manifest(); tick(nullptr); complete_frame(); tick(nullptr);
  complete_context_404();
  lv_obj_t *visible_overlay = overlay;
  assert(visible_overlay && shown_id[0] == 'a');
  fake_seconds += 60; tick(nullptr);
  complete_context_404();
  assert(busy.load() && photo_state()->job.kind == MANIFEST && overlay == visible_overlay);
  complete_manifest(); tick(nullptr);
  assert(busy.load() && photo_state()->job.kind == FRAME && overlay == visible_overlay);
  complete_frame(PHOTO_FAILED); tick(nullptr);
  assert(overlay == visible_overlay && shown_id[0] == 'a' && load_error);
  hold_for_controls(indev);
  assert(controls_visible && control_status && !lv_obj_has_flag(control_status, LV_OBJ_FLAG_HIDDEN));
  assert_controls_on_screen();
  tap_control(indev, 4);
  assert(!load_error && retry_requested);
  tick(nullptr); assert(busy && photo_state()->job.kind == MANIFEST);
  complete_manifest(); tick(nullptr);
  assert(busy.load() && photo_state()->job.kind == FRAME && photo_state()->job.frame.id[0] == 'b' && overlay == visible_overlay);
  complete_frame(); tick(nullptr);
  assert(overlay == visible_overlay && shown_id[0] == 'b' && !retry_requested);
  // Context changes do not reset the current image or slide time; card failures
  // retain non-expired pixels, and expiry uses monotonic server time.
  complete_context_404();
  int64_t slide_before = last_slide;
  context_poll = 0; tick(nullptr); assert(photo_state()->job.kind == CONTEXT);
  web_preferences_t clock_prefs = {}; web_preferences_defaults(&clock_prefs);
  clock_prefs.revision = 1; strcpy(clock_prefs.settings_url, "https://example.test/settings/");
  ui_dashboard_apply_preferences(&clock_prefs);
  photo_frame_confirm_timezone(clock_prefs.timezone, clock_prefs.posix_timezone);
  photo_state()->job.context = {}; photo_state()->job.context.server_time = 1793361600; photo_state()->job.context.count = 1;
  photo_state()->job.context.clock_enabled = true; strcpy(photo_state()->job.context.locale, "en");
  strcpy(photo_state()->job.context.timezone, clock_prefs.timezone); strcpy(photo_state()->job.context.clock_format, "12h");
  strcpy(photo_state()->job.context.blocks[0].kind, "weather"); memset(photo_state()->job.context.blocks[0].id, 'c', 64);
  photo_state()->job.context.blocks[0].width = 10; photo_state()->job.context.blocks[0].height = 10;
  photo_state()->job.context.blocks[0].expires_at = 1793361700;
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(photo_state()->job.kind == CARD && photo_state()->job.staging); memset(photo_state()->job.staging, 0, 200);
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(photo_state()->cards[0].pixels && overlay == visible_overlay && last_slide == slide_before);
  assert(clock_label && date_label && !lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  clear_controls();
  hold_for_controls(indev);
  assert_controls_on_screen();
  tap_control(indev, 3);
  assert(info_hidden && lv_obj_has_flag(photo_state()->cards[0].object, LV_OBJ_FLAG_HIDDEN));
  assert(lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN) && lv_obj_has_flag(date_label, LV_OBJ_FLAG_HIDDEN));
  tap_control(indev, 3);
  assert(!info_hidden && !lv_obj_has_flag(photo_state()->cards[0].object, LV_OBJ_FLAG_HIDDEN));
  assert(!lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  for (int i = 0; i < 4; ++i) {
    assert(clock_shadow[i] && date_shadow[i]);
    assert(lv_obj_get_index(clock_shadow[i]) < lv_obj_get_index(clock_label));
    assert(!strcmp(lv_label_get_text(clock_shadow[i]), lv_label_get_text(clock_label)));
  }
  lv_obj_update_layout(overlay);
  assert(lv_obj_get_x(clock_shadow[0]) == 37 && lv_obj_get_x(clock_shadow[1]) == 39);
  assert(lv_obj_get_y(clock_shadow[2]) == 474 && lv_obj_get_y(clock_shadow[3]) == 476);
  assert(strstr(lv_label_get_text(clock_label), "AM") || strstr(lv_label_get_text(clock_label), "PM"));
  assert(lv_obj_get_width(clock_label) < 468);
  strcpy(confirmed_timezone, "UTC"); render_clock();
  assert(lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  photo_frame_confirm_timezone(clock_prefs.timezone, clock_prefs.posix_timezone); render_clock();
  assert(!lv_obj_has_flag(clock_label, LV_OBJ_FLAG_HIDDEN));
  context_poll = 0; tick(nullptr); assert(photo_state()->job.kind == CONTEXT);
  photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(photo_state()->cards[0].pixels && overlay == visible_overlay && last_slide == slide_before);
  fake_seconds += 101; last_ready = fake_seconds; last_poll = fake_seconds; last_slide = fake_seconds; context_poll = fake_seconds;
  // Past its expiry the card stays visible while the replacement is fetched,
  // and is dropped only once the grace period is over without one.
  tick(nullptr); assert(photo_state()->cards[0].pixels && overlay == visible_overlay);
  if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  assert(photo_state()->cards[0].pixels);
  fake_seconds += kCardStaleGraceS; last_ready = fake_seconds; last_poll = fake_seconds; last_slide = fake_seconds;
  tick(nullptr); assert(!photo_state()->cards[0].pixels && overlay == visible_overlay);
  // A context delayed in transit must not extend an already expired card.
  context_poll = 0; tick(nullptr); assert(photo_state()->job.kind == CONTEXT);
  photo_state()->job.context = {}; photo_state()->job.context.server_time = 1793362000; photo_state()->job.context.count = 1;
  strcpy(photo_state()->job.context.blocks[0].kind, "event"); memset(photo_state()->job.context.blocks[0].id, 'd', 64);
  photo_state()->job.context.blocks[0].width = 10; photo_state()->job.context.blocks[0].height = 10;
  photo_state()->job.context.blocks[0].expires_at = 1793362005;
  fake_seconds += 6; photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(!photo_state()->cards[1].pixels && (!busy || photo_state()->job.kind != CARD));
  // Late frame-bound metadata and pixels cannot affect the successor frame.
  if (busy) { photo_state()->job.result = PHOTO_CANCELLED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  photo_state()->manifest.overlay_context_version = 2; context_poll = 0; tick(nullptr);
  assert(busy && photo_state()->job.kind == CONTEXT); char previous[65]; strcpy(previous, shown_id);
  char next[65]; memset(next, 'e', 64); next[64] = 0;
  publish(displayed == 0 ? 1 : 0, next); int64_t changed_at = last_slide;
  photo_state()->job.context = {}; photo_state()->job.context.clock_enabled = true; strcpy(photo_state()->job.context.tone, "dark");
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(!context_known && !photo_state()->cards[0].pixels && !strcmp(shown_id, next) && last_slide == changed_at);
  if (busy) { photo_state()->job.result = PHOTO_CANCELLED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  context_poll = esp_timer_get_time() / 1000000; photo_state()->context = {}; context_known = true;
  photo_state()->context.count = 1; strcpy(photo_state()->context.blocks[0].kind, "weather"); memset(photo_state()->context.blocks[0].id, 'f', 64);
  photo_state()->context.blocks[0].width = 10; photo_state()->context.blocks[0].height = 10; photo_state()->context.blocks[0].expires_at = server_now() + 100;
  uint8_t *late = (uint8_t *)malloc(200); assert(submit(CARD, 0, nullptr, &photo_state()->context.blocks[0], late));
  strcpy(photo_state()->job.bound_frame, previous); photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false;
  card_retry = esp_timer_get_time() / 1000000 + 60; tick(nullptr);
  assert(!photo_state()->cards[0].pixels && last_slide == changed_at);
  // Protocol changes on the same slide clear old photo_state()->cards and immediately fetch
  // using the negotiated version, without moving the slide deadline.
  photo_state()->manifest.frames[0] = {}; strcpy(photo_state()->manifest.frames[0].id, next);
  photo_state()->manifest.count = 1; photo_state()->manifest.overlay_context_version = 1;
  for (int target_version : {2, 1}) {
    context_known = true; strcpy(photo_state()->context.tone, "dark");
    photo_state()->cards[0].pixels = (uint8_t *)malloc(200); assert(photo_state()->cards[0].pixels);
    context_poll = esp_timer_get_time() / 1000000;
    assert(submit(MANIFEST, 0, nullptr)); complete_manifest();
    photo_state()->job.manifest.count = 1; strcpy(photo_state()->job.manifest.frames[0].id, next);
    photo_state()->job.manifest.overlay_context_version = target_version;
    int64_t unchanged_slide = last_slide; tick(nullptr);
    assert(!context_known && !photo_state()->cards[0].pixels && last_slide == unchanged_slide && overlay);
    assert(busy && photo_state()->job.kind == CONTEXT && photo_state()->job.version == target_version);
    photo_state()->job.result = PHOTO_NOT_FOUND; photo_state()->job.complete = true; busy = false; tick(nullptr);
  }
  // An in-flight v1 context is invalidated immediately on network handoff.
  photo_state()->manifest.overlay_context_version = 1;
  assert(submit(CONTEXT, 0, nullptr)); unsigned old_network_epoch = photo_state()->job.generation;
  photo_frame_update_network("new-bridge", "new-key"); tick(nullptr);
  assert(!context_known && !manifest_ready && overlay && busy && !strcmp(shown_id, next));
  assert(epoch != old_network_epoch);
  photo_state()->job.context = {}; photo_state()->job.context.clock_enabled = true; photo_state()->job.result = PHOTO_OK;
  photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(!context_known && overlay && busy && photo_state()->job.kind == MANIFEST);
  // The v2 manifest lacks the retained photo: no context or card can be fetched.
  complete_manifest(); photo_state()->job.manifest.overlay_context_version = 2; tick(nullptr);
  assert(manifest_ready && !shown_in_manifest() && !context_known && overlay && !busy);
  context_poll = 0; tick(nullptr); assert(!busy && !photo_state()->cards[0].pixels);
  // Once this same photo is included by the negotiated Bridge, v2 context is allowed.
  photo_state()->manifest.frames[0] = {}; strcpy(photo_state()->manifest.frames[0].id, next);
  tick(nullptr); assert(busy && photo_state()->job.kind == CONTEXT && photo_state()->job.version == 2 && !strcmp(photo_state()->job.bound_frame, next));
  photo_state()->job.result = PHOTO_NOT_FOUND; photo_state()->job.complete = true; busy = false; tick(nullptr);
  // A disabled photo frame retains buffers while the cancelled worker owns them.
  busy = true; web_photos_enabled = false; tick(nullptr);
  assert(buffers[0] && buffers[1]);
  busy = false; tick(nullptr); assert(!buffers[0] && !buffers[1]);

  // The measured clock envelope must contain every displayed minute and date.
  int widths[6]; measure_clock_widths(widths); std::printf("v3 clock widths: %d,%d,%d,%d,%d,%d\n", widths[0], widths[1], widths[2], widths[3], widths[4], widths[5]); char text[128]; lv_point_t size;
  for (int lang = 0; lang < 3; ++lang) for (int twelve = 0; twelve < 2; ++twelve) {
    assert(widths[lang * 2 + twelve] >= 144 && widths[lang * 2 + twelve] <= 480);
    for (int minute = 0; minute < 1440; ++minute) {
      format_time(text, sizeof(text), minute / 60, minute % 60, twelve);
      lv_text_get_size(&size, text, &font_photo_clock_80, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
      assert(size.x + 34 <= widths[lang * 2 + twelve]);
    }
    for (int d = 1; d <= 31; ++d) for (int w = 0; w < 7; ++w) for (int m = 0; m < 12; ++m) {
      format_date(text, sizeof(text), lang, d, w, m);
      lv_text_get_size(&size, text, &font_montserrat_16_cyr, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
      assert(size.x + 34 <= widths[lang * 2 + twelve]);
    }
  }
  // v3 photo_state()->cards and clock persist while three independent photos change.
  web_photos_enabled = true; manual_requested = true; retry_after = 0; card_retry = 0; last_poll = fake_seconds;
  photo_state()->manifest = {}; strcpy(photo_state()->manifest.state, "ready");
  photo_state()->manifest.scene_context_version = 3; photo_state()->manifest.overlay_context_version = 2;
  photo_state()->manifest.count = 3;
  for (int i = 0; i < 3; ++i) memset(photo_state()->manifest.frames[i].id, 'a' + i, 64);
  manifest_ready = true; protocol_negotiated = true; last_ready = fake_seconds; tick(nullptr);
  assert(busy && photo_state()->job.kind == FRAME && !overlay); complete_frame(); tick(nullptr);
  assert(overlay && busy && photo_state()->job.kind == CONTEXT && photo_state()->job.version == 3);
  photo_state()->job.context = {}; photo_state()->job.context.version = 3; photo_state()->job.context.server_time = 1793361600;
  photo_state()->job.context.count = 1; photo_state()->job.context.clock_enabled = true; strcpy(photo_state()->job.context.locale, "en");
  strcpy(photo_state()->job.context.clock_format, "24h"); strcpy(photo_state()->job.context.timezone, clock_prefs.timezone);
  strcpy(photo_state()->job.context.blocks[0].kind, "weather"); memset(photo_state()->job.context.blocks[0].id, 'c', 64);
  photo_state()->job.context.blocks[0].width = 10; photo_state()->job.context.blocks[0].height = 10;
  photo_state()->job.context.blocks[0].expires_at = 1793362500;
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(busy && photo_state()->job.kind == CARD); memset(photo_state()->job.staging, 0, 400);
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(photo_state()->cards[0].pixels && clock_panel);
  auto *pixels = photo_state()->cards[0].pixels; auto *panel = photo_state()->cards[0].object; auto *clock = clock_panel;
  for (int i = 0; i < 3; ++i) {
    fake_seconds += 45; last_ready = fake_seconds; last_poll = fake_seconds; tick(nullptr);
    assert(busy && photo_state()->job.kind == FRAME); complete_frame(); tick(nullptr);
    assert(pending.ready && photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel && clock_panel == clock);
    // A card/context request can remain in flight at the slide deadline.
    if (!busy) { context_poll = 0; tick(nullptr); }
    assert(busy && photo_state()->job.kind == CONTEXT);
    fake_seconds += 15; last_ready = fake_seconds; last_poll = fake_seconds; tick(nullptr);
    assert(!pending.ready && photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel && clock_panel == clock);
    if (i == 0) { photo_state()->job.context = photo_state()->context; photo_state()->job.context.server_time = server_now(); photo_state()->job.result = PHOTO_OK; }
    else photo_state()->job.result = PHOTO_FAILED;
    photo_state()->job.complete = true; busy = false; tick(nullptr);
    assert(photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel && clock_panel == clock && (!busy || photo_state()->job.kind != CARD));
  }
  // Non-ready photo sources retain independent context polling after negotiation.
  photo_manifest saved_manifest = photo_state()->manifest; saved_manifest.stale = 900; saved_manifest.idle = 300; saved_manifest.interval = 60;
  for (const char *state : {"warming", "unavailable"}) {
    assert(submit(MANIFEST, 0, nullptr));
    photo_state()->job.manifest = saved_manifest; strcpy(photo_state()->job.manifest.state, state); photo_state()->job.manifest.count = 0;
    photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false;
    context_poll = esp_timer_get_time() / 1000000; tick(nullptr);
    assert(protocol_negotiated && !manifest_ready && !busy && photo_state()->cards[0].pixels == pixels && clock_panel == clock);
    context_poll = 0; tick(nullptr); assert(busy && photo_state()->job.kind == CONTEXT && photo_state()->job.version == 3);
    photo_state()->job.context = photo_state()->context; photo_state()->job.context.server_time = server_now(); photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
    assert(!busy && photo_state()->cards[0].pixels == pixels && clock_panel == clock);
    assert(submit(MANIFEST, 0, nullptr)); photo_state()->job.manifest = saved_manifest;
    photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
    assert(manifest_ready && photo_state()->cards[0].pixels == pixels && clock_panel == clock);
  }
  // Revoking the shown source frame leaves independent information intact.
  photo_state()->manifest.frames[0] = photo_state()->manifest.frames[1]; photo_state()->manifest.count = 1;
  assert(!shown_in_manifest()); last_poll = fake_seconds; last_ready = fake_seconds;
  fake_seconds += 45; tick(nullptr); assert(busy && photo_state()->job.kind == FRAME);
  assert(photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel && clock_panel == clock);
  complete_frame(); tick(nullptr); fake_seconds += 15; last_ready = fake_seconds; last_poll = fake_seconds; tick(nullptr);
  assert(photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel && clock_panel == clock);
  if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  // OOM during replacement retains the existing unexpired card.
  context_poll = 0; last_poll = fake_seconds; tick(nullptr); assert(busy && photo_state()->job.kind == CONTEXT);
  photo_state()->job.context = photo_state()->context; photo_state()->job.context.server_time = server_now(); photo_state()->job.context.blocks[0].id[0] = 'f';
  photo_test_alloc_fail_after = 0; photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel && !busy && card_retry > esp_timer_get_time() / 1000000);
  photo_test_alloc_fail_after = -1;
  // True TTL expiry keeps the card (and the local clock) until a replacement arrives.
  photo_state()->cards[0].meta.expires_at = server_now() + 1; ++fake_seconds; tick(nullptr);
  assert(photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel && clock_panel == clock);
  // The expiry itself schedules the replacement poll: 10 s after the previous
  // poll (here it ran 1 s ago), not after the regular 60 s interval.
  last_poll = fake_seconds; tick(nullptr); assert(!busy || photo_state()->job.kind != CONTEXT);
  if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  // A second card expiring shortly after must not defeat the 10 s floor.
  { const int64_t scheduled = context_poll; photo_state()->cards[1].pixels = static_cast<uint8_t *>(heap_caps_malloc(4, MALLOC_CAP_SPIRAM));
    photo_state()->cards[1].meta.expires_at = server_now(); ++fake_seconds; last_poll = fake_seconds; last_ready = fake_seconds; tick(nullptr);
    assert(photo_state()->cards[1].pixels && context_poll == scheduled && (!busy || photo_state()->job.kind != CONTEXT));
    if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); } }
  fake_seconds += 7; last_poll = fake_seconds; last_ready = fake_seconds; tick(nullptr); assert(!busy || photo_state()->job.kind != CONTEXT);
  if (busy) { photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  fake_seconds += 1; last_poll = fake_seconds; last_ready = fake_seconds; tick(nullptr); assert(busy && photo_state()->job.kind == CONTEXT);
  // The poll brings a replacement: the expired card stays until its pixels
  // arrive and is then swapped in place, so the slot is never empty.
  photo_state()->job.context = photo_state()->context; photo_state()->job.context.server_time = server_now();
  photo_state()->job.context.blocks[0].id[0] = 'g'; photo_state()->job.context.blocks[0].expires_at = server_now() + 100;
  card_retry = 0; photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(busy && photo_state()->job.kind == CARD && photo_state()->job.staging);
  assert(photo_state()->cards[0].pixels == pixels && photo_state()->cards[0].object == panel);
  { uint8_t *replacement = photo_state()->job.staging;
    memset(replacement, 0, (size_t)photo_state()->job.card.width * photo_state()->job.card.height * 4);
    photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
    assert(photo_state()->cards[0].pixels == replacement && photo_state()->cards[0].meta.id[0] == 'g' && photo_state()->cards[0].object); }
  context_poll = 0; last_poll = fake_seconds; tick(nullptr); assert(busy && photo_state()->job.kind == CONTEXT);
  photo_state()->job.context = {}; photo_state()->job.context.version = 3; photo_state()->job.context.server_time = server_now();
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(!photo_state()->cards[0].pixels && !photo_state()->cards[1].pixels && !clock_panel);
  photo_frame_touch(true); photo_frame_touch(false);
  // Maximum live alpha set plus the largest replacement is below the hard cap.
  manual_requested = true; assert(allocate_buffers()); publish(0, photo_state()->manifest.frames[0].id);
  photo_state()->context = {}; photo_state()->context.version = 3; photo_state()->context.count = 2; context_known = true;
  server_anchor = 1793361600; monotonic_anchor = esp_timer_get_time();
  strcpy(photo_state()->context.blocks[0].kind, "weather"); photo_state()->context.blocks[0].width = 236; photo_state()->context.blocks[0].height = 200;
  strcpy(photo_state()->context.blocks[1].kind, "event"); photo_state()->context.blocks[1].width = 456; photo_state()->context.blocks[1].height = 112;
  for (int i = 0; i < 2; ++i) {
    photo_state()->context.blocks[i].expires_at = server_now() + 200; photo_state()->cards[i].meta = photo_state()->context.blocks[i];
    photo_state()->cards[i].pixels = (uint8_t *)malloc((size_t)photo_state()->context.blocks[i].width * photo_state()->context.blocks[i].height * 4); assert(photo_state()->cards[i].pixels);
  }
  photo_state()->context.blocks[1].id[0] = 'f'; card_retry = 0; context_poll = esp_timer_get_time() / 1000000;
  sim_pixel_peak = 0; schedule_info(); assert(busy && photo_state()->job.kind == CARD);
  assert(sim_pixel_peak == 597376 && sim_pixel_peak <= 768u * 1024u);
  std::printf("v3 alpha peak: %zu bytes\n", sim_pixel_peak);
  // A network handoff cannot free worker-owned staging or accept its late result.
  uint8_t *inflight = photo_state()->job.staging; unsigned old_epoch = photo_state()->job.generation;
  photo_frame_update_network("other-bridge", "new-key"); tick(nullptr);
  assert(busy && photo_state()->job.staging == inflight && epoch.load() != old_epoch && !context_known);
  photo_state()->job.result = PHOTO_OK; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(!photo_state()->cards[0].pixels && !photo_state()->cards[1].pixels && !context_known);
  // A changed Bridge must negotiate a manifest before any v3 information request.
  assert(!manifest_ready && !protocol_negotiated && busy && photo_state()->job.kind == MANIFEST);
  photo_state()->job.result = PHOTO_FAILED; photo_state()->job.complete = true; busy = false; tick(nullptr);
  assert(!manifest_ready && !protocol_negotiated && !busy && !context_known);
  retry_after = 0; last_poll = 0; tick(nullptr); assert(busy && photo_state()->job.kind == MANIFEST);
  complete_manifest(); photo_state()->job.manifest.scene_context_version = 3; tick(nullptr);
  assert(manifest_ready && busy && (photo_state()->job.kind == FRAME || photo_state()->job.kind == CONTEXT));
  if (busy) { photo_state()->job.result = PHOTO_CANCELLED; photo_state()->job.complete = true; busy = false; tick(nullptr); }
  photo_frame_touch(true); photo_frame_touch(false);
  test_info_v4(clock_prefs);
  test_paused_photo_redraw(clock_prefs);
  std::puts("PASS: idle, gestures, stale completion, reader, failure recovery, "
            "slide scheduling, disabled state, OTA acknowledgement and manual button");
}
