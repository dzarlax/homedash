#pragma once
#include <cstdint>
using esp_event_base_t = const char *;
using esp_websocket_client_handle_t = void *;
using ws_callback = void (*)(void *, esp_event_base_t, int32_t, void *);
constexpr int ESP_OK = 0;
enum { WEBSOCKET_EVENT_ERROR=-1, WEBSOCKET_EVENT_ANY, WEBSOCKET_EVENT_BEGIN, WEBSOCKET_EVENT_CONNECTED, WEBSOCKET_EVENT_DISCONNECTED, WEBSOCKET_EVENT_CLOSED, WEBSOCKET_EVENT_FINISH, WEBSOCKET_EVENT_DATA };
struct esp_websocket_event_data_t { int data_len, payload_len, payload_offset; const char *data_ptr; uint8_t op_code; bool fin; };
struct esp_websocket_client_config_t {
 const char *uri, *headers;
 int (*crt_bundle_attach)(void *);
 bool skip_cert_common_name_check, disable_auto_reconnect;
 int ping_interval_sec, pingpong_timeout_sec, buffer_size, task_stack, network_timeout_ms;
};
esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t *);
int esp_websocket_register_events(void *, int, ws_callback, void *);
int esp_websocket_client_start(void *);
int esp_websocket_client_stop(void *);
int esp_websocket_client_destroy(void *);
