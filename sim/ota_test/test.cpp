#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "ota.h"
#include "voice_push_client.h"
#include "web_identity.h"
#include <cassert>
#include <cstring>
#include <cstdio>
#include <map>
#include <string>
struct mock_http {esp_http_client_config_t config; std::map<std::string,std::string> headers;};
static mock_http client;
static std::string body;
static int status=200, pauses=0,resumes=0,flashes=0,reboots=0;
static bool init_fail=false;
static bool connected=true,may_pause=true,paused=false,voice_blocked=false;
int64_t esp_timer_get_time() { return 0; }
static esp_err_t mark_result=ESP_FAIL; static int mark_calls=0;
esp_err_t esp_ota_mark_app_valid_cancel_rollback(){++mark_calls;return mark_result;}
void voice_push_priority(VoicePriority reason,bool enabled) { assert(reason==VOICE_PRIORITY_OTA); voice_blocked=enabled; }
bool wifi_is_connected(){return connected;}
bool photo_frame_pause_for_ota(){assert(voice_blocked);++pauses;paused=may_pause;return may_pause;}
void photo_frame_resume_after_ota(){++resumes;paused=false;}
void esp_restart(){++reboots;}
esp_err_t esp_crt_bundle_attach(void*){return ESP_OK;}
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c){client.config=*c;return init_fail ? nullptr : &client;}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t h,const char*k,const char*v){h->headers[k]=v;return ESP_OK;}
esp_err_t web_identity_set_http_header(esp_http_client_handle_t h){return esp_http_client_set_header(h,"X-Device-ID","0123456789abcdef0123456789abcdef");}
int esp_http_client_get_status_code(esp_http_client_handle_t){return status;}
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t){return ESP_OK;}
esp_err_t esp_http_client_perform(esp_http_client_handle_t h){
 esp_http_client_event_t e={};e.event_id=HTTP_EVENT_ON_DATA;e.user_data=h->config.user_data;e.data=body.data();e.data_len=body.size();return h->config.event_handler(&e);
}
esp_err_t esp_https_ota(const esp_https_ota_config_t *config){assert(paused);client.headers.clear();assert(config->http_client_init_cb(&client)==ESP_OK);assert(client.headers["X-Device-ID"]=="0123456789abcdef0123456789abcdef");++flashes;return ESP_FAIL;}
static void reset(const char *response){body=response;status=200;pauses=resumes=flashes=reboots=0;connected=true;may_pause=true;paused=false;voice_blocked=false;client.headers.clear();}
int main(){
 ota_init("https://bridge.test","test-key");
 // A failed confirmation must remain retryable; only ESP_OK is success.
 assert(!ota_mark_running_valid() && mark_calls==1);
 mark_result=ESP_OK; assert(ota_mark_running_valid() && mark_calls==2);
 for(const char *response:{"{\"update\":false}","not json"}){reset(response);ota_check_and_update();assert(client.headers["X-Device-ID"]=="0123456789abcdef0123456789abcdef");assert(pauses==0&&resumes==0&&flashes==0);}
 reset("{\"update\":true,\"version\":\"1.0.21\"}");status=503;ota_check_and_update();assert(pauses==0&&flashes==0);
 reset("{\"update\":true,\"version\":\"1.0.21\"}");may_pause=false;ota_check_and_update();assert(pauses==1&&flashes==0&&!voice_blocked);
 reset("{\"update\":true,\"version\":\"1.0.21\"}");ota_check_and_update();assert(pauses==1&&flashes==1&&resumes==1&&!paused&&!voice_blocked);
 reset("{\"update\":true}");connected=false;ota_check_and_update();assert(pauses==0&&flashes==0);
 reset("{\"update\":true}"); init_fail=true;
 bool available=true; assert(!ota_check_available(&available) && !available);
 ota_check_and_update(); assert(pauses==0 && flashes==0 && reboots==0);
 init_fail=false; reset("{\"update\":false}"); assert(ota_check_available(&available) && !available);
 std::puts("PASS: OTA checks preserve photo mode; only flashing pauses it; failed pause blocks flashing; failed flash resumes");
}
