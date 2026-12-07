#include "voice_push_client.h"
#include "voice_protocol.h"
#include "voice_backoff.h"
#include "voice_startup.h"
#include "voice_config.h"
#ifndef SIMULATOR
#include "voice_config_store.h"
#include "voice_pair_store.h"
#endif
#include "voice_fragments.h"
#include "ui_voice.h"
#include "ui_dashboard.h"
#include "photo_frame.h"
#include "lvgl_lock.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#ifndef SIMULATOR
#include "wifi_manager.h"
#include "esp_log.h"
#include "esp_crt_bundle.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "heap_diagnostics.h"
 #include "esp_websocket_client.h"
#include "nvs.h"
#endif
#include <atomic>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <new>

namespace {
std::atomic<SemaphoreHandle_t> lock{nullptr};
voice::ViewModel *model;
voice::Fragments fragments;
std::atomic<uint32_t> priorities{0};
std::atomic<bool> finished{false};
std::atomic<bool> sdk_entered{false};
std::atomic<bool> disabled{false};
// 0 idle, 1 startup/worker owns credentials, 2 stopped and wiped.
std::atomic<int> lifecycle{0};
std::atomic<bool> worker_started{false};
#ifndef SIMULATOR
bool boot_checked=false;
bool config_preloaded=false;
uint64_t next_boot_attempt_ms=0;
std::atomic<bool> primary_sync_ok{false}, primary_dashboard_ok{false};
constexpr unsigned supervisor_stack_bytes=4096, websocket_stack_bytes=8192;
constexpr unsigned startup_retry_ms=30000;
// Stable numeric reason codes are documented in the memory recovery report.
enum class VoiceMemoryReason : unsigned {
    BootDenied=1, AdmissionDenied, Granted, InitFailed, RegisterFailed, StartFailed,
    LinkUnavailable, PrimaryUnavailable, Pressure, ExplicitStop, SdkBegin,
    Connected, SdkDisconnected, SdkError, SdkFinish, Destroyed, DestroyFailed, SdkClosed
};
std::atomic<unsigned> readiness_reason{(unsigned)VoiceMemoryReason::PrimaryUnavailable};
std::atomic<unsigned> admission_attempts{0}, admission_denials{0};
void log_voice_reason(VoiceMemoryReason reason) {
    static std::atomic<unsigned> previous{0};
    static std::atomic<uint32_t> last_ms{0};
    uint32_t t=(uint32_t)(esp_timer_get_time()/1000);
    unsigned old=previous.exchange((unsigned)reason);
    uint32_t last=last_ms.load();
    if (old==(unsigned)reason && t-last<10000) return;
    last_ms.store(t);
    ESP_LOGI("voice_memory", "reason=%u init_attempts=%u denials=%u", (unsigned)reason,
             admission_attempts.load(), admission_denials.load());
    log_heap_snapshot("voice_reason"); log_stack_snapshot("voice_calling_task");
}
void suspend_primary(VoiceMemoryReason reason) {
    readiness_reason.store((unsigned)reason);
    primary_sync_ok.store(false);
    log_voice_reason(reason);
}
bool link_ready() {
    bool healthy=wifi_is_connected() && wifi_time_is_valid();
    if (!healthy) suspend_primary(VoiceMemoryReason::LinkUnavailable);
    return healthy;
}
bool primary_ready() { return primary_sync_ok.load() && primary_dashboard_ok.load(); }
bool memory_ready(bool before_supervisor) {
    // Pools overlap: never add internal and DMA totals. These conservative
    // floors include stack/TCB allocations and TLS/Wi-Fi reserve, not a guarantee.
    const uint32_t internal=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    const uint32_t dma=MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA;
    bool ready = heap_caps_get_free_size(internal)>=(before_supervisor?37u:32u)*1024 &&
           heap_caps_get_largest_free_block(internal)>=12u*1024 &&
           heap_caps_get_free_size(dma)>=(before_supervisor?29u:24u)*1024 &&
           heap_caps_get_largest_free_block(dma)>=12u*1024;
    if (!ready) {
        admission_denials.fetch_add(1);
        log_voice_reason(before_supervisor ? VoiceMemoryReason::BootDenied : VoiceMemoryReason::AdmissionDenied);
    }
    return ready;
}
bool memory_pressure() {
    const uint32_t internal=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    const uint32_t dma=MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA;
    return heap_caps_get_free_size(internal)<4096 || heap_caps_get_largest_free_block(internal)<1664 ||
           heap_caps_get_free_size(dma)<4096 || heap_caps_get_largest_free_block(dma)<1664;
}

#endif
uint32_t generation=1, rendered=0;
bool on_screen=false;
std::atomic<bool> connected_once{false};
std::atomic<uint64_t> connected_since_ms{0}, connected_until_ms{0};
void end_connection_observation() {
    if (!connected_once.load()) return;
    uint64_t expected=0;
    connected_until_ms.compare_exchange_strong(expected,(uint64_t)esp_timer_get_time()/1000);
}
char endpoint[192], header[280];
void finish_worker(bool destroyed) {
    voice_secure_zero(header,sizeof(header));
    if (destroyed) lifecycle.store(2,std::memory_order_release);
}
#ifndef SIMULATOR
void release_startup() {
    voice_secure_zero(header,sizeof(header));
    lifecycle.store(0,std::memory_order_release);
    if (disabled.load(std::memory_order_acquire)) voice_push_request_stop();
}
#endif
#ifdef SIMULATOR
uint64_t time_offset_ms=0;
int sim_startup_mode=0;
unsigned sim_allocations=0, sim_constructed=0, sim_destroyed=0, sim_frees=0, sim_mutexes=0, sim_workers=0, sim_clients=0;
#endif
uint64_t now_ms() {
    uint64_t now=(uint64_t)esp_timer_get_time()/1000;
#ifdef SIMULATOR
    now+=time_offset_ms;
#endif
    return now;
}
void dismiss(void *) { xSemaphoreTake(lock,portMAX_DELAY); model->dismiss(); ++generation; xSemaphoreGive(lock); }
void activity(void *) { xSemaphoreTake(lock,portMAX_DELAY); model->touch(now_ms()); xSemaphoreGive(lock); }
ui_voice_phase_t phase(voice::Phase p) {
    switch(p) { case voice::Phase::Listening:return UI_VOICE_LISTENING; case voice::Phase::Processing:return UI_VOICE_PROCESSING; case voice::Phase::Lookup:return UI_VOICE_LOOKUP; case voice::Phase::Answer:return UI_VOICE_ANSWER; case voice::Phase::ApprovalRequired:return UI_VOICE_APPROVAL_REQUIRED; default:return UI_VOICE_ERROR; }
}
void display_update(lv_timer_t *) {
    if (!lock) return;
    xSemaphoreTake(lock,portMAX_DELAY);
    bool old_visible=model->visible(), old_offline=model->offline();
    model->tick(now_ms());
    if (priorities.load()) model->block();
    if (old_visible!=model->visible() || old_offline!=model->offline()) ++generation;
    bool visible=model->visible(), offline=model->offline();
    uint32_t current_generation=generation;
    voice::Snapshot snapshot;
    if (visible) snapshot=model->snapshot();
    xSemaphoreGive(lock);
    // Never hold the model mutex while calling LVGL: scroll callbacks can
    // synchronously report activity and need the same mutex.
    if (visible && !on_screen) {
        ui_dashboard_hide_sensitive();
        photo_frame_set_voice_active(true);
        ui_dashboard_set_voice_active(true);
        ui_voice_state_t v={offline?UI_VOICE_OFFLINE:phase(snapshot.phase),snapshot.text.c_str(),snapshot.interrupted,snapshot.text_truncated};
        ui_voice_show(&v); on_screen=true; rendered=current_generation;
    } else if (!visible && on_screen) {
        if (priorities.load()) ui_voice_hide_immediately(); else ui_voice_hide();
        photo_frame_set_voice_active(false); ui_dashboard_set_voice_active(false); on_screen=false; rendered=current_generation;
    } else if (visible && rendered!=current_generation) {
        ui_voice_state_t v={offline?UI_VOICE_OFFLINE:phase(snapshot.phase),snapshot.text.c_str(),snapshot.interrupted,snapshot.text_truncated};
        ui_voice_update(&v); rendered=current_generation;
    }
    std::fill(snapshot.text.begin(),snapshot.text.end(),'\0');
}
void receive(const char *data, size_t len, size_t offset, size_t total, uint8_t opcode, bool fin) {
    if (opcode==10) { xSemaphoreTake(lock,portMAX_DELAY); model->heartbeat(now_ms()); xSemaphoreGive(lock); return; }
    if (opcode>=8) return;
    auto r=fragments.add(data,len,offset,total,opcode,fin);
    if (r!=voice::Fragments::Result::Complete) return;
    voice::Message message; bool valid=voice::parse_message(fragments.message().data(),fragments.message().size(),message); fragments.reset();
    if (!valid) return;
    xSemaphoreTake(lock,portMAX_DELAY);
    model->heartbeat(now_ms());
    bool changed=message.clear ? model->clear(message.snapshot.lease,message.snapshot.revision) : model->apply(message.snapshot,now_ms(),priorities.load()!=0,message.replay ? voice::Delivery::Replay : voice::Delivery::Live);
    if (changed) ++generation;
    xSemaphoreGive(lock);
    std::fill(message.snapshot.text.begin(),message.snapshot.text.end(), '\0');
}
#ifndef SIMULATOR
void event(void *, esp_event_base_t, int32_t id, void *data) {
    // In the pinned SDK all callbacks originate after task entry. A later
    // event also suffices if allocation pressure prevented delivery of BEGIN.
    sdk_entered.store(true);
    if (id==WEBSOCKET_EVENT_BEGIN) {
        log_voice_reason(VoiceMemoryReason::SdkBegin); log_stack_snapshot("voice_sdk_begin");
    } else if (id==WEBSOCKET_EVENT_ERROR) {
        log_voice_reason(VoiceMemoryReason::SdkError);
    } else if (id==WEBSOCKET_EVENT_CONNECTED) {
        log_voice_reason(VoiceMemoryReason::Connected); log_stack_snapshot("voice_sdk_connected");
        log_heap_snapshot("voice_connected");
        connected_since_ms.store(now_ms()); connected_once.store(true); fragments.reset(); xSemaphoreTake(lock,portMAX_DELAY); model->connected(now_ms()); ++generation; xSemaphoreGive(lock);
    } else if (id==WEBSOCKET_EVENT_DISCONNECTED || id==WEBSOCKET_EVENT_CLOSED) {
        end_connection_observation();
        log_voice_reason(id==WEBSOCKET_EVENT_DISCONNECTED ? VoiceMemoryReason::SdkDisconnected : VoiceMemoryReason::SdkClosed);
        fragments.reset(); xSemaphoreTake(lock,portMAX_DELAY); model->disconnect(now_ms()); ++generation; xSemaphoreGive(lock);
    } else if (id==WEBSOCKET_EVENT_FINISH) { end_connection_observation(); log_voice_reason(VoiceMemoryReason::SdkFinish); finished.store(true); }
    else if (id==WEBSOCKET_EVENT_DATA) {
        auto *e=static_cast<esp_websocket_event_data_t *>(data);
        if (e->data_len<0 || e->payload_len<0 || e->payload_offset<0) { fragments.reset(); return; }
        receive(e->data_ptr,(size_t)e->data_len,(size_t)e->payload_offset,(size_t)e->payload_len,e->op_code,e->fin);
        static std::atomic<uint32_t> last_watermark_ms{0};
        uint32_t t=(uint32_t)now_ms(), prior=last_watermark_ms.load();
        if (t-prior>=10000 && last_watermark_ms.compare_exchange_strong(prior,t)) log_stack_snapshot("voice_sdk_data_done");
    }
}
bool load_legacy_config() {
    VoiceProvision provision={}; bool ok=voice_config_store_load(provision);
    int a=0,b=0;
    if (ok) {
        a=snprintf(endpoint,sizeof(endpoint),"%s/api/voice/v1/events",provision.base_url);
        b=snprintf(header,sizeof(header),"Authorization: Bearer %s\r\n",provision.token);
    }
    voice_secure_zero(&provision,sizeof(provision));
    return ok && a>0 && (size_t)a<sizeof(endpoint) && b>0 && (size_t)b<sizeof(header);
}
void retry_wait(unsigned &delay_sec, bool was_connected=false) {
    uint64_t end=connected_until_ms.load();
    uint64_t connected_for=was_connected ? (end ? end : now_ms())-connected_since_ms.load() : 0;
    delay_sec=voice_reconnect_after_session(delay_sec,was_connected,connected_for);
    unsigned remaining=voice_reconnect_delay_ms(delay_sec,esp_random());
    ESP_LOGI("voice_backoff", "was_connected=%u connected_ms=%llu delay_ms=%u", (unsigned)was_connected,
             (unsigned long long)connected_for, remaining);
    while (remaining && !disabled.load()) {
        unsigned step=std::min(remaining,200u); vTaskDelay(pdMS_TO_TICKS(step)); remaining-=step;
    }
    delay_sec=voice_reconnect_next(delay_sec);
}
void worker(void *) {
    log_stack_snapshot("voice_supervisor");
    unsigned delay_sec=1;
    bool destroyed=true;
    while (!disabled.load()) {
        if (!link_ready() || !primary_ready()) { log_voice_reason((VoiceMemoryReason)readiness_reason.load()); vTaskDelay(pdMS_TO_TICKS(200)); continue; }
        if (!memory_ready(false)) {
            suspend_primary(VoiceMemoryReason::Pressure); retry_wait(delay_sec); continue;
        }
        esp_websocket_client_config_t cfg={}; cfg.uri=endpoint; cfg.headers=header; cfg.crt_bundle_attach=esp_crt_bundle_attach;
        cfg.skip_cert_common_name_check=false; cfg.disable_auto_reconnect=true; cfg.ping_interval_sec=15; cfg.pingpong_timeout_sec=30;
        cfg.buffer_size=2048; cfg.task_stack=websocket_stack_bytes; cfg.network_timeout_ms=10000;
        admission_attempts.fetch_add(1);
        auto c=esp_websocket_client_init(&cfg);
        if (!c) log_voice_reason(VoiceMemoryReason::InitFailed);
        finished.store(false); sdk_entered.store(false); connected_once.store(false); connected_until_ms.store(0);
        if (c) {
            bool registered = esp_websocket_register_events(c,WEBSOCKET_EVENT_ANY,event,nullptr)==ESP_OK;
            if (registered) log_heap_snapshot("voice_before_start");
            else log_voice_reason(VoiceMemoryReason::RegisterFailed);
            // init itself allocates: check again before the SDK creates its task.
            bool resources=memory_ready(false);
            if (!resources) suspend_primary(VoiceMemoryReason::Pressure);
            bool started = false;
            if (registered && resources && primary_ready() && !disabled.load()) {
                log_voice_reason(VoiceMemoryReason::Granted);
                started = esp_websocket_client_start(c)==ESP_OK;
                if (!started) log_voice_reason(VoiceMemoryReason::StartFailed);
            }
            if (started) {
                // start() returns before the SDK task runs. Stopping before entry
                // races its run=true assignment and can wait indefinitely.
                bool suspend=false;
                while (!sdk_entered.load() && !finished.load()) {
                    if (memory_pressure()) suspend_primary(VoiceMemoryReason::Pressure);
                    if (disabled.load() || !link_ready() || !primary_ready()) suspend=true;
                    vTaskDelay(pdMS_TO_TICKS(20));
                }
                while (!suspend && !finished.load() && !disabled.load() && link_ready() && primary_ready()) {
                    if (memory_pressure()) { suspend_primary(VoiceMemoryReason::Pressure); break; }
                    vTaskDelay(pdMS_TO_TICKS(200));
                }
                if (!finished.load()) {
                    if (disabled.load()) log_voice_reason(VoiceMemoryReason::ExplicitStop);
                    else log_voice_reason((VoiceMemoryReason)readiness_reason.load());
                    end_connection_observation();
                    esp_websocket_client_stop(c);
                }
            }
            if (esp_websocket_client_destroy(c)!=ESP_OK) {
                log_voice_reason(VoiceMemoryReason::DestroyFailed);
                destroyed=false; disabled.store(true); voice_push_priority(VOICE_PRIORITY_RECOVERY,true);
            } else log_voice_reason(VoiceMemoryReason::Destroyed);
        }
        xSemaphoreTake(lock,portMAX_DELAY); model->disconnect(now_ms()); ++generation; xSemaphoreGive(lock);
        if (disabled.load()) break;
        retry_wait(delay_sec,connected_once.load());
    }
    finish_worker(destroyed);
    vTaskDelete(nullptr);
}
#endif
}
void voice_push_ui_init() {
    if (lock.load()) return; // Reuse the model, mutex and LVGL timer on resource retries.
    static void *storage = nullptr;
    const VoiceStartupOps ops = {
#ifndef SIMULATOR
        [] { return config_preloaded; },
        [] {
            storage=heap_caps_malloc(sizeof(voice::ViewModel), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (storage) ESP_LOGI("voice_push", "model bytes=%u external=%u",
                                  (unsigned)sizeof(voice::ViewModel), (unsigned)esp_ptr_external_ram(storage));
            return storage != nullptr;
        },
#else
        [] { if (sim_startup_mode==1) return false; if (sim_startup_mode==2) { std::snprintf(header,sizeof(header),"partial fixture"); return voice_config_valid("http://invalid", "token"); } std::snprintf(header,sizeof(header),"fixture"); return true; },
        [] { ++sim_allocations; if (sim_startup_mode==3) return false; storage=::operator new(sizeof(voice::ViewModel),std::nothrow); return storage != nullptr; },
#endif
        [] { model=new (storage) voice::ViewModel();
#ifdef SIMULATOR
            ++sim_constructed;
#endif
        },
        [] {
#ifdef SIMULATOR
            ++sim_mutexes; if (sim_startup_mode==4) return false;
#endif
            lock=xSemaphoreCreateMutex(); return lock.load()!=nullptr;
        },
        [] { model->~ViewModel(); model=nullptr;
#ifdef SIMULATOR
            ++sim_destroyed;
#endif
        },
        [] {
#ifndef SIMULATOR
            heap_caps_free(storage);
#else
            ::operator delete(storage); ++sim_frees;
#endif
            storage=nullptr;
        },
        [] { voice_secure_zero(header,sizeof(header)); }
    };
    if (!voice_initialize(ops)) return;
    ui_voice_create(lv_screen_active(),dismiss,activity,nullptr); lv_timer_create(display_update,100,nullptr);
}
#ifndef SIMULATOR
bool voice_push_provision(const char *base, const char *token) {
    if (!voice_config_valid(base,token)) return false;
    bool saved=voice_config_store_save(base,token);
    // A failed commit can still have written the blob; never resume the old
    // subscription after an ambiguous replacement attempt.
    voice_push_request_stop();
    return saved;
}
bool voice_push_forget() {
    voice_push_request_stop();
    return voice_config_store_clear();
}
#else
bool voice_push_provision(const char *base, const char *token) { return voice_config_valid(base,token); }
bool voice_push_forget() { return true; }
#endif
void voice_push_touch() { if (lock) { xSemaphoreTake(lock,portMAX_DELAY); model->touch(now_ms()); xSemaphoreGive(lock); } }
void voice_push_start() {
    if (worker_started.load()) return; // The existing owner alone may release its bearer.
    if (!lock.load() || disabled.load()) {
#ifndef SIMULATOR
        release_startup();
#endif
        return;
    }
#ifndef SIMULATOR
    if (!primary_ready() || !memory_ready(true)) {
        primary_sync_ok.store(false); next_boot_attempt_ms=now_ms()+startup_retry_ms;
        release_startup(); return;
    }
#endif
    bool expected=false;
    if (!worker_started.compare_exchange_strong(expected,true)) return;
#ifndef SIMULATOR
    esp_log_level_set("transport_ws", ESP_LOG_NONE);
    if (esp_log_level_get("transport_ws") != ESP_LOG_NONE) {
        worker_started.store(false); disabled.store(true); release_startup();
        ESP_LOGE("voice_push", "Log filtering failed");
    } else if (xTaskCreatePinnedToCore(worker,"voice_push",supervisor_stack_bytes,nullptr,1,nullptr,0)!=pdPASS) {
        worker_started.store(false);
        primary_sync_ok.store(false); next_boot_attempt_ms=now_ms()+startup_retry_ms;
        release_startup();
        ESP_LOGE("voice_push", "Worker creation deferred");
    }
#else
    const VoiceStartOps ops = {
        [] { return lock.load()!=nullptr; },
        [] { return true; },
        [] { ++sim_workers; if (sim_startup_mode==5) return false; ++sim_clients; lifecycle.store(1); return true; },
        [] { voice_secure_zero(header,sizeof(header)); }
    };
    voice_start_optional(ops);
#endif
}
void voice_push_request_stop() {
    disabled.store(true, std::memory_order_release);
    voice_push_priority(VOICE_PRIORITY_RECOVERY, true);
    int expected=0;
    if (lifecycle.compare_exchange_strong(expected,1)) {
        voice_secure_zero(header,sizeof(header));
        lifecycle.store(2,std::memory_order_release);
    }
}
bool voice_push_is_stopped() {
    return lifecycle.load(std::memory_order_acquire)==2;
}

#ifndef SIMULATOR
void voice_push_primary_sync_result(bool healthy) {
    if (healthy) primary_sync_ok.store(true);
    else suspend_primary(VoiceMemoryReason::PrimaryUnavailable);
}
void voice_push_primary_dashboard_result(bool healthy) {
    primary_dashboard_ok.store(healthy);
    if (!healthy) suspend_primary(VoiceMemoryReason::PrimaryUnavailable);
}
void voice_push_poll_start() {
    // The network task serializes this with pairing journal operations.
    if (!link_ready()) return;
    if (boot_checked || disabled.load() || !primary_ready() || now_ms()<next_boot_attempt_ms ||
        !wifi_pairing_time_is_valid()) return;
    next_boot_attempt_ms=now_ms()+startup_retry_ms;
    if (!memory_ready(true)) { primary_sync_ok.store(false); return; }
    int expected=0;
    if (!lifecycle.compare_exchange_strong(expected,1)) return;
    config_preloaded=false;
    voice_pair::EntropyReady ready{true,true};
    auto *state=new (std::nothrow) voice_pair_store::State{};
    if (!state) { release_startup(); return; }
    auto result=voice_pair_store::load(*state,ready);
    auto choice=voice_push_boot_choice(result==voice_pair_store::Result::Empty, result==voice_pair_store::Result::Ok, state->has_active, state->has_candidate, state->has_tombstone, state->managed_started, state->recovery_required);
    if (choice==VoiceBootChoice::Legacy) config_preloaded=load_legacy_config();
    else if (choice==VoiceBootChoice::Active) {
        int a=snprintf(endpoint,sizeof(endpoint),"%s/api/voice/v1/events",state->active.wss);
        int b=snprintf(header,sizeof(header),"Authorization: Bearer %s\r\n",state->active.token);
        config_preloaded=a>0 && (size_t)a<sizeof(endpoint) && b>0 && (size_t)b<sizeof(header);
    }
    voice_pair_store::wipe(state,sizeof(*state)); delete state;
    boot_checked=!config_preloaded && !voice_push_boot_retry(result==voice_pair_store::Result::StorageError);
    if (!config_preloaded || disabled.load()) { release_startup(); return; }
    if (!lvgl_port_lock(-1)) { release_startup(); return; }
    voice_push_ui_init();
    lvgl_port_unlock();
    if (!disabled.load()) {
        voice_push_start();
        boot_checked=worker_started.load() || disabled.load();
    }
    else { voice_secure_zero(header,sizeof(header)); lifecycle.store(2,std::memory_order_release); }
}
#endif
void voice_push_priority(VoicePriority reason,bool enabled) {
    if (enabled) priorities.fetch_or(reason); else priorities.fetch_and(~(uint32_t)reason);
    if (enabled && lock && lvgl_port_lock(-1)) {
        display_update(nullptr);
        // A dismissed overlay may still be fading after on_screen was cleared.
        // Priority modes must never remain covered, even for those 180 ms.
        ui_voice_hide_immediately();
        lvgl_port_unlock();
    }
}

#ifdef SIMULATOR
void voice_push_sim_finish_worker(bool destroyed) { finish_worker(destroyed); }
void voice_push_sim_startup_mode(int mode) { sim_startup_mode=mode; }
void voice_push_sim_startup_stats(unsigned *out) {
    out[0]=sim_allocations; out[1]=sim_constructed; out[2]=sim_destroyed; out[3]=sim_frees;
    out[4]=sim_mutexes; out[5]=sim_workers; out[6]=sim_clients; out[7]=header[0] != 0;
    out[8]=lock.load()!=nullptr;
}
void voice_push_sim_connected() { fragments.reset(); xSemaphoreTake(lock,portMAX_DELAY); model->connected(now_ms()); ++generation; xSemaphoreGive(lock); }
void voice_push_sim_disconnected() { fragments.reset(); xSemaphoreTake(lock,portMAX_DELAY); model->disconnect(now_ms()); ++generation; xSemaphoreGive(lock); }
void voice_push_sim_advance(uint64_t ms) { time_offset_ms+=ms; }
void voice_push_sim_frame(const char *p,unsigned n,unsigned off,unsigned total,unsigned opcode,bool fin) { receive(p,n,off,total,(uint8_t)opcode,fin); }
void voice_push_sim_refresh() { display_update(nullptr); }
void voice_push_sim_dismiss() { dismiss(nullptr); }
#endif
