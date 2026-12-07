// Desktop simulator stubs for ESP-IDF, hardware, and network-owned requests.

#include <stdint.h>
#include "esp_heap_caps.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <chrono>
#endif

#include "bridge.h"
#include "brightness_runtime.h"
#include "brightness_fixture.h"
namespace brightness_fixture { bool ready=false,time_valid=true,preview=false; int schedule_calls=0,clear_calls=0; uint8_t day=0,night=0; bool is_night=false,wake=false; }
bool brightness_runtime_apply_profile(const brightness_calibration_profile_t *, const brightness_board_identity_t *) { return false; }
bool brightness_runtime_ready() { return brightness_fixture::ready; }
bool brightness_runtime_settings_confirmed() { return false; }
bool brightness_runtime_preview_active() { return brightness_fixture::preview; }
bool brightness_runtime_adjust(uint8_t) { return false; }
bool brightness_runtime_clear_schedule() { ++brightness_fixture::clear_calls; return brightness_fixture::ready; }
bool wifi_time_is_valid() { return brightness_fixture::time_valid; }
void wifi_set_timezone(const char *) {}
const char *brightness_runtime_error() { return ""; }
void brightness_runtime_mark_write_failed() {}
bool brightness_runtime_preview(uint8_t) { return false; }
bool brightness_runtime_restore() { if(!brightness_fixture::ready)return false; brightness_fixture::preview=false; return true; }
bool brightness_runtime_checkpoint(brightness_checkpoint_t *) { return false; }
bool brightness_runtime_rollback(const brightness_checkpoint_t *) { return false; }
bool brightness_runtime_schedule(uint8_t day,uint8_t night,bool is_night,bool wake) {
    ++brightness_fixture::schedule_calls; brightness_fixture::day=day; brightness_fixture::night=night;
    brightness_fixture::is_night=is_night;brightness_fixture::wake=wake;return brightness_fixture::ready;
}
void brightness_runtime_tick() {}
brightness_report_t brightness_runtime_report() {
    brightness_report_t r = {}; r.phase=brightness_fixture::preview ? "preview" : "unknown"; r.error="";
    if(brightness_fixture::preview) {r.has_last_command=true;r.output_known=true;r.last_command=70;r.has_test=true;r.test_command=70;r.return_command=50;r.sample_uptime_ms=1000;r.restore_deadline_uptime_ms=21000;}
    return r;
}
#ifndef BRIGHTNESS_REFERENCE_UI_TEST
brightness_reference_status_t brightness_runtime_reference_status() { return {BRIGHTNESS_REFERENCE_DISABLED, 0}; }
bool brightness_runtime_reference_baseline() { return false; }
brightness_comparison_t brightness_runtime_comparison() { return {}; }
bool brightness_runtime_reference_begin() { return false; }
bool brightness_runtime_reference_step(uint64_t, bool, uint8_t) { return false; }
bool brightness_runtime_reference_mark(uint64_t, bool, bool, bool) { return false; }
bool brightness_runtime_reference_end() { return false; }
#endif
#include "action_feedback_runtime.h"
#include "../src/action_feedback.cpp"
#include "esp_timer.h"

// Physical LCD backlight is controlled through the Waveshare IO extension.
// Keep the desktop simulator window visible while night mode is exercised.
void wavesahre_rgb_lcd_bl_on() {}
void wavesahre_rgb_lcd_bl_off() {}

static bridge_data_t s_data = {};
static bridge_cal_data_t s_calendar = {};
static char s_last_error[64] = "OK";
static char s_sync_diagnostic[96] = "Sync:OK";
void sim_set_connection_status(const char *data, const char *sync)
{
    snprintf(s_last_error, sizeof(s_last_error), "%s", data);
    snprintf(s_sync_diagnostic, sizeof(s_sync_diagnostic), "%s", sync);
}

static void set_calendar_for_date(int year, int month, int day)
{
    s_calendar = {};
    s_calendar.events.resize(6);
    s_calendar.valid = true;
    s_calendar.completeness_known = true;
    s_calendar.year = year;
    s_calendar.month = month;
    s_calendar.day = day;

    s_calendar.count = 6;
    s_calendar.events[0] = {"Домашний день", 0, 0, 0, 0, true, 5};
    s_calendar.events[1] = {"Утренний созвон", 9, 30, 10, 0, false, 0};
    s_calendar.events[2] = {"Забрать заказ", 11, 15, 11, 45, false, 1};
    s_calendar.events[3] = {"Обед", 13, 0, 14, 0, false, 2};
    s_calendar.events[4] = {"Тренировка", 18, 30, 19, 30, false, 3};
    s_calendar.events[5] = {"Вечерний обзор", 21, 0, 21, 20, false, 4};

    time_t now;
    time(&now);
    struct tm t = {};
    localtime_r(&now, &t);
    int today_y = t.tm_year + 1900;
    int today_m = t.tm_mon + 1;
    int today_d = t.tm_mday;

    struct tm tomorrow = t;
    tomorrow.tm_mday += 1;
    mktime(&tomorrow);
    int tomorrow_y = tomorrow.tm_year + 1900;
    int tomorrow_m = tomorrow.tm_mon + 1;
    int tomorrow_d = tomorrow.tm_mday;

    if (year == tomorrow_y && month == tomorrow_m && day == tomorrow_d) {
        s_calendar.count = 2;
        s_calendar.events[0] = {"Домашний день", 0, 0, 0, 0, true, 5};
        s_calendar.events[1] = {"Не планировать встречи", 0, 0, 0, 0, true, 0};
    } else if (year != today_y || month != today_m || day != today_d) {
        s_calendar.count = 3;
        s_calendar.events[0] = {"Запланированное событие", 10, 0, 11, 0, false, 0};
        s_calendar.events[1] = {"Встреча вне дома", 15, 30, 16, 30, false, 2};
        s_calendar.events[2] = {"Напоминание", 19, 0, 19, 15, false, 5};
    }
}

extern "C" void sim_init_fixtures(void)
{
    memset(&s_data, 0, sizeof(s_data));

    s_data.ts = 1;

    s_data.weather.valid = true;
    s_data.weather.temp = 24.0f;
    s_data.weather.humidity = 52.0f;
    s_data.weather.wind_speed = 8.0f;
    s_data.weather.weather_code = 2;
    s_data.weather.daily_count = 3;
    s_data.weather.daily[0] = {26.0f, 17.0f, 2};
    s_data.weather.daily[1] = {28.0f, 18.0f, 1};
    s_data.weather.daily[2] = {23.0f, 16.0f, 61};

    s_data.transport.valid = true;
    s_data.transport.stops[0].count = 4;
    s_data.transport.stops[0].vehicles[0] = {"7L", 180, 2};
    s_data.transport.stops[0].vehicles[1] = {"5", 420, 5};
    s_data.transport.stops[0].vehicles[2] = {"14", 780, 8};
    s_data.transport.stops[0].vehicles[3] = {"6", 1020, 12};
    s_data.transport.stops[1].count = 3;
    s_data.transport.stops[1].vehicles[0] = {"6", 240, 3};
    s_data.transport.stops[1].vehicles[1] = {"7L", 540, 6};
    s_data.transport.stops[1].vehicles[2] = {"5", 900, 10};

    s_data.health.valid = true;
    s_data.health.readiness = 82;
    s_data.health.steps = 8420;
    s_data.health.steps_prev = 7600;
    s_data.health.sleep = 7.4f;
    s_data.health.sleep_prev = 6.8f;
    s_data.health.cal = 2180;
    s_data.health.cal_prev = 2020;
    s_data.health.hr = 74;
    s_data.health.rhr = 58;
    s_data.health.hrv = 46;
    s_data.health.spo2 = 98;

    s_data.task_count = 4;
    s_data.tasks_valid = true;
    s_data.tasks[0] = {"Проверить OTA релиз HomeDash", 4, "2026-05-30"};
    s_data.tasks[1] = {"Обсудить автосброс календаря", 3, "2026-05-30"};
    s_data.tasks[2] = {"Купить фильтр для очистителя", 2, "2026-05-31"};
    s_data.tasks[3] = {"Записать идеи по первому экрану", 1, "2026-06-01"};

    s_data.news_count = 4;
    s_data.news_valid = true;
    s_data.news[0] = {"ESP-IDF 5.3 release notes reviewed", "The release notes focus on build tooling, Wi-Fi stability, and migration guidance for existing ESP32 applications.", "tech", 2};
    s_data.news[1] = {"Belgrade transit delays are moderate", "Several routes are running behind schedule because of peak traffic. Check live arrivals before leaving.", "city", 3};
    s_data.news[2] = {"Weather stays warm through tomorrow", "Temperatures remain above seasonal norms through tomorrow, with a small chance of rain in the evening.", "weather", 4};
    s_data.news[3] = {"Home automations ran normally overnight", "All monitored automations completed successfully overnight and no device errors were reported.", "home", 6};

    s_data.light_count = 6;
    s_data.lights_valid = true;
    s_data.lights[0] = {"light.svet_u_divana", "Диван", true, 180};
    s_data.lights[1] = {"light.svet_u_okna", "Окно", false, 0};
    s_data.lights[2] = {"light.office_light", "Кабинет", true, 220};
    s_data.lights[3] = {"light.bedroom_light", "Спальня", false, 0};
    s_data.lights[4] = {"light.yeelink_bslamp2_2272_light", "Лампа", true, 120};
    s_data.lights[5] = {"light.kukhnia", "Кухня", true, 200};

    s_data.sensor_count = 9;
    s_data.sensors_valid = true;
    s_data.sensors[0] = {"CO2 гостиная", "612", "ppm"};
    s_data.sensors[1] = {"CO2 кабинет", "824", "ppm"};
    s_data.sensors[2] = {"PM2.5", "4", "ug/m3"};
    s_data.sensors[3] = {"Влажность", "44", "%"};
    s_data.sensors[4] = {"Влажность", "47", "%"};
    s_data.sensors[5] = {"Температура", "23.2", "C"};
    s_data.sensors[6] = {"Температура", "24.1", "C"};
    s_data.sensors[7] = {"Температура", "22.8", "C"};
    s_data.sensors[8] = {"Влажность", "45", "%"};

    s_data.climate_valid = true;
    s_data.climate_count = 1;
    s_data.climates[0] = {"climate.gostinaia", "Кондиционер", "dry", 28.1f, 18.0f, true, true};

    time_t now;
    time(&now);
    struct tm t = {};
    localtime_r(&now, &t);
    set_calendar_for_date(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

extern "C" void sim_set_locale_test_fixtures(void)
{
    snprintf(s_data.tasks[0].title, sizeof(s_data.tasks[0].title), "%s", "Today");
    snprintf(s_data.news[0].title, sizeof(s_data.news[0].title), "%s", "Дом");
}

void request_calendar_date(int year, int month, int day)
{
    printf("[SIM] Calendar date requested: %04d-%02d-%02d\n", year, month, day);
    set_calendar_for_date(year, month, day);
}

static ActionFeedback sim_actions;
static action_error_t sim_next_action_error = ACTION_ERROR_NONE;
static bool sim_wifi_connected = true;
static bool sim_clock_enabled = false;
static int64_t sim_clock_us = 0;
static unsigned sim_action_count = 0;
void sim_feedback_reset() { sim_actions = ActionFeedback(); sim_next_action_error = ACTION_ERROR_NONE; sim_wifi_connected = true; sim_clock_enabled = true; sim_clock_us = 0; sim_action_count = 0; }
void sim_feedback_advance(unsigned ms) { sim_clock_us += (int64_t)ms * 1000; }
void sim_feedback_next_error(action_error_t error) { sim_next_action_error = error; }
void sim_feedback_wifi(bool connected) { sim_wifi_connected = connected; }
unsigned sim_feedback_count() { return sim_action_count; }
uint32_t request_home_action(const char *entity, const char *action, float target, const char *mode)
{
    uint64_t now = (uint64_t)(esp_timer_get_time()/1000);
    uint32_t id = sim_actions.begin(entity, action, target, mode, now);
    if (id) {
        ++sim_action_count;
        action_error_t err = !sim_wifi_connected ? ACTION_ERROR_OFFLINE : sim_next_action_error;
        sim_next_action_error = ACTION_ERROR_NONE;
        if (err != ACTION_ERROR_NONE) sim_actions.result(id, ACTION_NOT_SENT, now, err);
        else sim_actions.dispatch(id, now);
    }
    return id;
}
const action_record_t *home_action_find(const char *entity) { return sim_actions.find(entity); }
void home_action_tick(void) { sim_actions.tick((uint64_t)(esp_timer_get_time()/1000)); }
void sim_action_result(uint32_t id, action_phase_t phase, action_error_t error) { sim_actions.result(id, phase, (uint64_t)(esp_timer_get_time()/1000), error); }
bool sim_action_observe(uint32_t id, const action_observation_t &o) { return sim_actions.observe(id, o, (uint64_t)(esp_timer_get_time()/1000)); }

extern "C" void sim_set_action_feedback_fixtures(void)
{
    uint32_t id = request_home_action("light.svet_u_divana", "turn_off", 0, nullptr);
    sim_action_result(id, ACTION_ACCEPTED, ACTION_ERROR_NONE);
    id = request_home_action("light.svet_u_okna", "turn_on", 0, nullptr);
    sim_action_result(id, ACTION_UNKNOWN, ACTION_ERROR_TIMEOUT);
    id = request_home_action("light.office_light", "turn_off", 0, nullptr);
    sim_action_result(id, ACTION_REJECTED, ACTION_ERROR_UNAUTHORIZED);
    id = request_home_action("light.bedroom_light", "turn_on", 0, nullptr);
    sim_action_result(id, ACTION_NOT_SENT, ACTION_ERROR_OFFLINE);
    uint32_t climate_id = request_home_action("climate.gostinaia", "set_temperature", 21, nullptr);
    if (getenv("HOMEDASH_SIM_ACTION_SUCCESS")) {
        action_observation_t observed = {};
        snprintf(observed.entity, sizeof(observed.entity), "%s", "light.svet_u_divana");
        snprintf(observed.kind, sizeof(observed.kind), "%s", "light");
        snprintf(observed.state, sizeof(observed.state), "%s", "off"); observed.available = true;
        const action_record_t *sofa = sim_actions.find(observed.entity);
        if (sofa) sim_action_observe(sofa->id, observed);
        for (int i=0; i<s_data.light_count; ++i)
            if (!strcmp(s_data.lights[i].entity_id, observed.entity)) s_data.lights[i].on = false;
        sim_action_result(climate_id, ACTION_ACCEPTED, ACTION_ERROR_NONE);
        snprintf(observed.entity, sizeof(observed.entity), "%s", "climate.gostinaia");
        snprintf(observed.kind, sizeof(observed.kind), "%s", "climate");
        snprintf(observed.state, sizeof(observed.state), "%s", "cool"); observed.has_target = true; observed.target = 21;
        sim_action_observe(climate_id, observed);
        if (s_data.climate_count) s_data.climates[0].target_temp = 21;
    }
}

void request_light_toggle(const char *entity_id)
{
    printf("[SIM] Toggle light requested: %s\n", entity_id ? entity_id : "");
    if (!entity_id) return;

    for (int i = 0; i < s_data.light_count; i++) {
        if (strcmp(s_data.lights[i].entity_id, entity_id) == 0) {
            s_data.lights[i].on = !s_data.lights[i].on;
            return;
        }
    }
}

void request_climate_action(const char *entity_id, const char *action, float temperature, const char *mode)
{
    (void)entity_id;
    if (strcmp(action, "turn_on") == 0) strcpy(s_data.climates[0].mode, "cool");
    else if (strcmp(action, "turn_off") == 0) strcpy(s_data.climates[0].mode, "off");
    else if (strcmp(action, "set_temperature") == 0) {
        s_data.climates[0].target_temp = temperature;
        s_data.climates[0].has_target_temp = true;
    } else if (strcmp(action, "set_hvac_mode") == 0 && mode) {
        strncpy(s_data.climates[0].mode, mode, sizeof(s_data.climates[0].mode) - 1);
    }
}

void request_ota_check(void)
{
    printf("[SIM] OTA check requested (stub only; no firmware update)\n");
}

void request_recovery_ap(void) {}
void request_voice_pair_start(void) {}
void request_voice_pair_cancel(void) {}
void request_stop_recovery_ap(void) {}

void bridge_init(const char *, const char *) {}
bool bridge_fetch_and_update(void) { return true; }
void bridge_fetch_calendar(int year, int month, int day) { set_calendar_for_date(year, month, day); }
void bridge_toggle_light(const char *entity_id) { request_light_toggle(entity_id); }
void bridge_climate_action(const char *entity_id, const char *action, float temperature, const char *mode) { request_climate_action(entity_id, action, temperature, mode); }

const bridge_data_t *bridge_get_data(void) { return &s_data; }
const bridge_cal_data_t *bridge_get_calendar_data(void) { return &s_calendar; }
const char *bridge_get_last_error(void) { return s_last_error; }
const char *bridge_get_url(void) { return "fixture://homedash"; }
const char *bridge_get_api_key(void) { return ""; }

bool bridge_copy_data(bridge_data_t *out)
{
    if (!out) return false;
    *out = s_data;
    return true;
}

bool bridge_copy_calendar_data(bridge_cal_data_t *out)
{
    if (!out) return false;
    *out = s_calendar;
    return true;
}

bool bridge_has_data(void) { return s_data.ts > 0; }
bool web_sync_copy_diagnostic(char *out, size_t size)
{
    if (!out || !size) return false;
    snprintf(out, size, "%s", s_sync_diagnostic);
    return true;
}

bool bridge_copy_last_error(char *out, size_t out_size)
{
    if (!out || out_size == 0) return false;
    snprintf(out, out_size, "%s", s_last_error);
    return true;
}

bool wifi_is_connected(void) { return sim_wifi_connected; }

extern "C" {
uint32_t esp_get_free_heap_size(void) { return 128u * 1024u; }
uint32_t esp_get_free_internal_heap_size(void) { return 78u * 1024u; }
#ifdef PHOTO_FRAME_TEST
int photo_test_alloc_fail_after = -1;
#endif
size_t sim_heap_fail_size = 0;
size_t sim_heap_tracked_size = 0;
unsigned sim_heap_tracked_allocations = 0;
void *heap_caps_malloc(size_t size, uint32_t caps) {
  if (size == sim_heap_tracked_size) {
    if (caps != (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) abort();
    ++sim_heap_tracked_allocations;
  }
  if (sim_heap_fail_size && size == sim_heap_fail_size) return nullptr;
#ifdef PHOTO_FRAME_TEST
  if (photo_test_alloc_fail_after == 0) return nullptr;
  if (photo_test_alloc_fail_after > 0) --photo_test_alloc_fail_after;
#endif
  return malloc(size);
}
void *sim_heap_watched_pointer = nullptr;
unsigned sim_heap_watched_frees = 0;
void heap_caps_free(void *ptr) {
  if (ptr && ptr == sim_heap_watched_pointer) ++sim_heap_watched_frees;
  free(ptr);
}
#ifndef PHOTO_FRAME_TEST
int64_t esp_timer_get_time(void)
{
    if (sim_clock_enabled) return sim_clock_us;
#if defined(_WIN32)
    static ULONGLONG start_ms = GetTickCount64();
    return (int64_t)(GetTickCount64() - start_ms) * 1000LL;
#else
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count();
#endif
}
#endif
}

// The desktop dashboard has no photo worker; the dedicated test supplies it.

// Isolated reproduction of long provider labels and missing sensor values.
extern "C" void sim_set_settings_test_fixtures(void)
{
    s_data.sensors[0] = {"Sensibo AirQ CO2 in the living room", "1088", "ppm"};
    s_data.sensors[1] = {"CO2 Sensor study extended friendly name", "769", "ppm"};
    s_data.sensors[2] = {"Fine particulate matter PM2.5", "4.0", "µg/m³"};
    s_data.sensors[3] = {"Environment relative humidity long name", "unavailable", "%"};
}
