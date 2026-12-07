// Compile the device implementation, including its actual worker and stop paths.
#include "../../src/voice_push_client.cpp"
#include <cassert>
#include <cstdlib>
#include <functional>
#include <string>
#include <cstdarg>
#include <vector>

static std::vector<std::string> captured_logs;
void capture_log_info(const char *tag,const char *format,...) {
 char text[1024]; va_list args; va_start(args,format); vsnprintf(text,sizeof(text),format,args); va_end(args);
 captured_logs.push_back(std::string(tag)+":"+text);
}
static bool logged_reason(unsigned reason) {
 const std::string needle="voice_memory:reason="+std::to_string(reason)+" ";
 for (const auto &line:captured_logs) if (line.find(needle)!=std::string::npos) return true;
 return false;
}
static uint64_t clock_ms;
static size_t sdk_extra_bytes=0, sdk_allocated_bytes=0;
static size_t internal_free=64000, internal_largest=32000, dma_free=40000, dma_largest=24000;
static unsigned created, started, destroyed, stopped, ui_created, timers, store_reads;
static bool sdk_running, sdk_begin, delayed_begin, stop_before_begin, pressure_before_begin;
static bool paired, wifi_connected=true;
static unsigned legacy_reads;
static bool task_fails, allocation_fails, mutex_fails, filter_fails, destroy_fails, init_pressure;
static ws_callback callback;
static std::function<void()> delay_hook;
static lv_obj_t screen;
static lv_timer_t timer;
extern "C" int64_t esp_timer_get_time() { return clock_ms*1000; }
void vTaskDelay(unsigned ms) { clock_ms+=ms; assert(clock_ms<180000); if (delay_hook) delay_hook(); }
void vTaskDelete(void *) {}
int xTaskCreatePinnedToCore(void (*)(void *),const char *,unsigned stack,void *,unsigned,TaskHandle_t *,int) { assert(stack==4096); ++created; if (task_fails) return 0; internal_free-=4096; dma_free-=4096; return 1; }
SemaphoreHandle_t xSemaphoreCreateMutex() { return mutex_fails ? nullptr : &screen; }
int xSemaphoreTake(SemaphoreHandle_t,unsigned) { return 1; }
int xSemaphoreGive(SemaphoreHandle_t) { return 1; }
void *heap_caps_malloc(size_t size,uint32_t caps) { assert(caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)); return allocation_fails ? nullptr : malloc(size); }
void heap_caps_free(void *p) { free(p); }
size_t heap_caps_get_free_size(uint32_t caps) { return caps&MALLOC_CAP_DMA ? dma_free : internal_free; }
size_t heap_caps_get_largest_free_block(uint32_t caps) { return caps&MALLOC_CAP_DMA ? dma_largest : internal_largest; }
size_t heap_caps_get_minimum_free_size(uint32_t caps) { return heap_caps_get_free_size(caps); }
void esp_log_level_set(const char *,int) {}
int esp_log_level_get(const char *) { return filter_fails ? 1 : ESP_LOG_NONE; }
int esp_crt_bundle_attach(void *) { return ESP_OK; }
uint32_t esp_random() { return 0; }
bool wifi_is_connected() { return wifi_connected; }
bool wifi_time_is_valid() { return true; }
bool wifi_pairing_time_is_valid() { return true; }
bool voice_config_store_load(VoiceProvision &p) { ++legacy_reads; strcpy(p.base_url,"wss://example.test"); strcpy(p.token,"fixture"); return true; }
bool voice_config_store_save(const char *,const char *) { return true; }
bool voice_config_store_clear() { return true; }
namespace voice_pair_store {
Result load(State &s,const voice_pair::EntropyReady &) {
 ++store_reads;
 if (!paired) return Result::Empty;
 s.has_active=true; s.managed_started=true;
 strcpy(s.active.wss,"wss://paired.example.test"); strcpy(s.active.token,"paired-fixture");
 return Result::Ok;
}
void wipe(void *p,size_t n) { voice_secure_zero(p,n); }
}
lv_obj_t *lv_screen_active() { return &screen; }
lv_timer_t *lv_timer_create(void (*)(lv_timer_t *),uint32_t,void *) { ++timers; return &timer; }
bool lvgl_port_lock(int) { return true; }
void lvgl_port_unlock() {}
void ui_voice_create(lv_obj_t *,ui_voice_dismiss_cb_t,ui_voice_activity_cb_t,void *) { ++ui_created; }
void ui_voice_show(const ui_voice_state_t *) {}
void ui_voice_update(const ui_voice_state_t *) {}
void ui_voice_hide() {}
void ui_voice_hide_immediately() {}
void ui_dashboard_hide_sensitive() {}
void ui_dashboard_set_voice_active(bool) {}
void photo_frame_set_voice_active(bool) {}
void *esp_websocket_client_init(const esp_websocket_client_config_t *c) { assert(c->task_stack==8192 && c->crt_bundle_attach && !c->skip_cert_common_name_check);
 assert(std::string(c->uri)==(paired ? "wss://paired.example.test/api/voice/v1/events" : "wss://example.test/api/voice/v1/events"));
 assert(std::string(c->headers)==(paired ? "Authorization: Bearer paired-fixture\r\n" : "Authorization: Bearer fixture\r\n"));
 assert(!paired || legacy_reads==0); sdk_begin=false; if (init_pressure) dma_free=5000; return &screen; }
int esp_websocket_register_events(void *,int,ws_callback cb,void *) { callback=cb; return ESP_OK; }
int esp_websocket_client_start(void *) { ++started; sdk_running=true; sdk_allocated_bytes=8192+sdk_extra_bytes; internal_free-=sdk_allocated_bytes; dma_free-=sdk_allocated_bytes; if (stop_before_begin) voice_push_request_stop();
 if (pressure_before_begin) dma_free=3000;
 if (!delayed_begin) { sdk_begin=true; callback(nullptr,nullptr,WEBSOCKET_EVENT_BEGIN,nullptr); callback(nullptr,nullptr,WEBSOCKET_EVENT_CONNECTED,nullptr); }
 return ESP_OK; }
int esp_websocket_client_stop(void *) { assert(sdk_begin); ++stopped; return ESP_OK; }
int esp_websocket_client_destroy(void *) { ++destroyed; if (destroy_fails) return -1; if (sdk_running) { internal_free+=sdk_allocated_bytes; dma_free+=sdk_allocated_bytes; sdk_allocated_bytes=0; sdk_running=false; } return ESP_OK; }
static void healthy() {
 voice_push_primary_sync_result(true);
 voice_push_primary_dashboard_result(true);
}
static void begin() {
 healthy(); voice_push_poll_start();
 assert(created==1 && worker_started && header[0] && ui_created==1 && timers==1);
}
static void done() {
 assert(voice_push_is_stopped() && !header[0]);
 assert(ui_created==1 && timers==1);
}
int main(int argc,char **argv) {
 assert(argc==2); const std::string mode=argv[1];
 paired=mode=="paired-boot" || mode=="paired-pressure";
 voice_push_poll_start();
 assert(created==0 && store_reads==0); // No journal or worker before primary readiness.
 if (mode=="diagnostics") {
   clock_ms=20000;
   {
     HeapDiagnosticPhase phase(MemoryPhase::PrimaryJson); phase.parsed(true); phase.finish();
   }
   const size_t first=captured_logs.size();
   { HeapDiagnosticPhase phase(MemoryPhase::PrimaryJson); phase.parsed(false); }
   assert(captured_logs.size()==first); // Checkpoints obey the same ten-second limiter.
   clock_ms+=10000;
   { HeapDiagnosticPhase phase(MemoryPhase::PrimaryJson); phase.parsed(false); }
   bool failed_parse_logged=false, boot_min_label=false;
   for (const auto &line:captured_logs) {
     if (line.find("parse_ok=0")!=std::string::npos) failed_parse_logged=true;
     if (line.find("dma_boot_min=")!=std::string::npos) boot_min_label=true;
   }
   assert(failed_parse_logged && boot_min_label);
   log_voice_reason(VoiceMemoryReason::SdkDisconnected); log_voice_reason(VoiceMemoryReason::SdkClosed);
   assert(logged_reason(13) && logged_reason(18));
   connected_once=true; connected_since_ms=1000; connected_until_ms=0;
   clock_ms=4000; end_connection_observation(); clock_ms=9000;
   unsigned backoff=1; retry_wait(backoff,true);
   bool lifetime=false;
   for (const auto &line:captured_logs) if (line.find("connected_ms=3000 ")!=std::string::npos) lifetime=true;
   assert(lifetime); // Waiting/destroy time after disconnect is excluded.
 } else if (mode=="boot" || mode=="paired-boot") {
   voice_push_primary_sync_result(true); voice_push_poll_start(); assert(created==0);
   voice_push_primary_dashboard_result(true); voice_push_poll_start(); assert(created==1);
   voice_push_request_stop(); worker(nullptr); done();
 } else if (mode=="fragmented" || mode=="dma-startup") {
   healthy();
   if (mode=="fragmented") internal_largest=7168; else dma_free=18*1024;
   voice_push_poll_start(); assert(created==0 && store_reads==0);
   internal_largest=32000; dma_free=40000; clock_ms=30000;
   voice_push_poll_start(); assert(created==0); // Recovery alone cannot reuse an old sync.
   healthy(); voice_push_poll_start(); assert(created==1);
   voice_push_request_stop(); worker(nullptr); done();
 } else if (mode=="allocation" || mode=="mutex" || mode=="task") {
   allocation_fails=mode=="allocation"; mutex_fails=mode=="mutex"; task_fails=mode=="task";
   healthy(); voice_push_poll_start(); assert(!worker_started && !header[0]);
   allocation_fails=mutex_fails=task_fails=false; healthy();
   voice_push_poll_start(); assert(!worker_started); // Bounded startup retry.
   clock_ms=30000; voice_push_poll_start();
   assert(worker_started && ui_created==1 && timers==1);
   voice_push_ui_init(); assert(ui_created==1 && timers==1);
   voice_push_request_stop(); worker(nullptr); done();
 } else if (mode=="filter") {
   filter_fails=true; healthy(); voice_push_poll_start();
   assert(created==0 && voice_push_is_stopped() && !header[0]);
   filter_fails=false; clock_ms=30000; healthy(); voice_push_poll_start(); assert(created==0);
 } else if (mode=="stop-before-start") {
   voice_push_request_stop(); assert(voice_push_is_stopped());
   healthy(); voice_push_poll_start(); assert(created==0 && store_reads==0);
 } else if (mode=="duplicate-start") {
   begin(); internal_free=dma_free=1000; voice_push_primary_sync_result(false);
   voice_push_start(); assert(header[0] && lifecycle==1 && created==1);
   voice_push_request_stop(); assert(!voice_push_is_stopped()); worker(nullptr); done();
 } else if (mode=="delayed-stop" || mode=="delayed-pressure" || mode=="missing-begin") {
   begin(); delayed_begin=true; stop_before_begin=mode=="delayed-stop"; pressure_before_begin=mode=="delayed-pressure";
   unsigned phase=0;
   delay_hook=[&] {
     if (mode=="delayed-pressure") {
       if (phase++==0) { internal_free=64000; dma_free=40000; healthy(); }
       else if (!sdk_begin) {
         assert(stopped==0 && destroyed==0);
         sdk_begin=true; callback(nullptr,nullptr,WEBSOCKET_EVENT_CONNECTED,nullptr);
       } else {
         assert(stopped==1 && destroyed==1 && header[0] && !disabled);
         voice_push_request_stop();
       }
     } else {
       assert(stopped==0 && destroyed==0);
       sdk_begin=true; callback(nullptr,nullptr,WEBSOCKET_EVENT_CONNECTED,nullptr);
       voice_push_request_stop();
     }
   };
   worker(nullptr); assert(started==1 && stopped==1 && destroyed==1); done();
 } else if (mode=="admission-reserve") {
   begin(); internal_free=50000; internal_largest=16384; dma_free=24*1024; dma_largest=16384;
   sdk_extra_bytes=4676; // Worst observed total startup delta: 12,868 bytes.
   delay_hook=[] { assert(started==1 && dma_free>=8192 && !memory_pressure()); voice_push_request_stop(); };
   worker(nullptr); assert(logged_reason((unsigned)VoiceMemoryReason::Granted)); done();
 } else if (mode=="deferred-stop") {
   begin(); internal_free=20*1024; internal_largest=9*1024; dma_free=12800; dma_largest=9*1024;
   delay_hook=[] { assert(!started); voice_push_request_stop(); };
   worker(nullptr); assert(destroyed==0);
   assert(logged_reason((unsigned)VoiceMemoryReason::AdmissionDenied)); done();
 } else if (mode=="post-init") {
   begin(); init_pressure=true;
   delay_hook=[] { assert(!started); assert(destroyed==1); voice_push_request_stop(); };
   worker(nullptr); done();
 } else if (mode=="sync-failure" || mode=="pressure" || mode=="paired-pressure" || mode=="dashboard-failure" || mode=="wifi-loss" || mode=="network-change") {
   begin(); bool interrupted=false, recovered=false;
   delay_hook=[&] {
     if (!interrupted && started==1) {
       interrupted=true;
       if (mode=="pressure" || mode=="paired-pressure") dma_free=3000;
       else if (mode=="wifi-loss") wifi_connected=false;
       else if (mode=="dashboard-failure" || mode=="network-change") voice_push_primary_dashboard_result(false);
       else voice_push_primary_sync_result(false);
     } else if (interrupted && destroyed==1 && !recovered) {
       assert(stopped==1 && started==1 && header[0] && !disabled && !voice_push_is_stopped());
       internal_free=64000; dma_free=40000; wifi_connected=true;
       if (mode=="network-change") voice_push_primary_sync_result(true);
       if (clock_ms>=5000) { healthy(); recovered=true; }
     } else if (started==2) voice_push_request_stop();
   };
   worker(nullptr); assert(recovered && started==2 && destroyed==2 && stopped==2 && created==1 && store_reads==1); done();
 } else if (mode=="destroy-failure") {
   begin(); destroy_fails=true;
   delay_hook=[] { voice_push_request_stop(); };
   worker(nullptr); assert(destroyed==1 && !voice_push_is_stopped() && !header[0]);
 } else std::abort();
 for (const auto &line:captured_logs) {
   assert(line.find("paired-fixture")==std::string::npos && line.find("Authorization:")==std::string::npos && line.find("example.test")==std::string::npos);
 }
 std::printf("voice memory %s passed\n",mode.c_str());
}
