#pragma once

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <atomic>
#include <stdint.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

// Fixed labels and numeric allocator state only; minimum values are boot-wide.
static inline void log_heap_snapshot(const char *stage) {
#ifdef ESP_LOGI
    constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    constexpr uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    (void)stage; (void)internal; (void)dma; // Host log macros may discard arguments.
    ESP_LOGI("heap_snapshot", "%s internal_free=%u internal_largest=%u internal_boot_min=%u dma_free=%u dma_largest=%u dma_boot_min=%u psram_free=%u",
             stage, (unsigned)heap_caps_get_free_size(internal),
             (unsigned)heap_caps_get_largest_free_block(internal),
             (unsigned)heap_caps_get_minimum_free_size(internal),
             (unsigned)heap_caps_get_free_size(dma),
             (unsigned)heap_caps_get_largest_free_block(dma),
             (unsigned)heap_caps_get_minimum_free_size(dma),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    (void)stage;
#endif
}
static inline void log_stack_snapshot(const char *stage) {
#if defined(ESP_PLATFORM) && defined(ESP_LOGI)
    ESP_LOGI("stack_watermark", "%s available_bytes=%u", stage,
             (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
#else
    (void)stage;
#endif
}

// These observations are snapshots, not reservations or exact phase minima.
// At most one begin/end pair per phase per ten seconds; no credentials/payloads.
enum class MemoryPhase : unsigned { PrimaryHttp, PrimaryJson, PhotoHttp, PhotoJson, Count };
class HeapDiagnosticPhase {
public:
    explicit HeapDiagnosticPhase(MemoryPhase phase) {
#ifdef ESP_LOGI
        static std::atomic<uint32_t> emitted[(unsigned)MemoryPhase::Count]{};
        auto &last = emitted[(unsigned)phase];
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        uint32_t previous = last.load(std::memory_order_relaxed);
        if (previous && now - previous < 10000) return;
        if (!last.compare_exchange_strong(previous, now ? now : 1)) return;
        phase_ = phase; started_ = esp_timer_get_time(); enabled_ = true;
        log_heap_snapshot(begin_label()); log_stack_snapshot(begin_label());
#else
        (void)phase;
#endif
    }
    ~HeapDiagnosticPhase() { finish(); }
    void parsed(bool ok) const {
        (void)ok;
        if (!enabled_) return;
        const char *label = phase_ == MemoryPhase::PrimaryJson ? "primary_json_returned" : "photo_json_returned";
        log_heap_snapshot(label); log_stack_snapshot(label);
#ifdef ESP_LOGI
        ESP_LOGI("json_return", "phase=%u parse_ok=%u", (unsigned)phase_, (unsigned)ok);
#else
        (void)ok;
#endif
    }
    void finish() {
        if (!enabled_) return;
        log_heap_snapshot(end_label()); log_stack_snapshot(end_label());
#ifdef ESP_LOGI
        ESP_LOGI("memory_phase", "phase=%u elapsed_ms=%u", (unsigned)phase_,
                 (unsigned)((esp_timer_get_time() - started_) / 1000));
#endif
        enabled_ = false;
    }
    HeapDiagnosticPhase(const HeapDiagnosticPhase &) = delete;
    HeapDiagnosticPhase &operator=(const HeapDiagnosticPhase &) = delete;
private:
    const char *begin_label() const {
        switch (phase_) {
        case MemoryPhase::PrimaryHttp: return "primary_http_begin";
        case MemoryPhase::PrimaryJson: return "primary_json_begin";
        case MemoryPhase::PhotoHttp: return "photo_request_lifetime_begin";
        default: return "photo_json_begin";
        }
    }
    const char *end_label() const {
        switch (phase_) {
        case MemoryPhase::PrimaryHttp: return "primary_http_end";
        case MemoryPhase::PrimaryJson: return "primary_json_end";
        case MemoryPhase::PhotoHttp: return "photo_request_lifetime_end";
        default: return "photo_json_end";
        }
    }
    MemoryPhase phase_ = MemoryPhase::PrimaryHttp;
    [[maybe_unused]] int64_t started_ = 0;
    bool enabled_ = false;
};
