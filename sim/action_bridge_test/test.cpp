#include "../../src/bridge.cpp"
#include <cassert>
#include <cstdio>
#include <string>

struct mock_http { esp_http_client_config_t config; } client;
static std::string response_body, posted_body, request_url, calendar_header;
static bool connected=true, init_fail=false, header_fail=false, redirect=false;
static int response_status=200, perform_error=0, calls=0, timeout=0;
static int method=HTTP_METHOD_GET;
static int64_t fake_now=0, stream_delay=0;
static bool cache_oom=false, mutex_oom=false;
static int cache_attempts=0, mutex_attempts=0;
extern "C" void *heap_caps_malloc(size_t size, uint32_t caps) {
    assert(size == sizeof(bridge_data_t));
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ++cache_attempts;
    return cache_oom ? nullptr : malloc(size);
}
extern "C" int64_t esp_timer_get_time() { return fake_now; }
bool wifi_is_connected() { return connected; }
SemaphoreHandle_t xSemaphoreCreateMutex() { ++mutex_attempts; return mutex_oom ? nullptr : reinterpret_cast<void *>(1); }
int xSemaphoreTake(SemaphoreHandle_t,unsigned) { return 1; }
int xSemaphoreGive(SemaphoreHandle_t) { return 1; }
esp_err_t esp_crt_bundle_attach(void *) { return ESP_OK; }
const char *esp_err_to_name(esp_err_t) { return "safe-test-code"; }
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config) {
    client.config=*config; request_url=config->url;timeout=config->timeout_ms;
    redirect=!config->disable_auto_redirect; method=config->method;
    return init_fail ? nullptr : &client;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t h,const char *,const char *) { assert(h); return header_fail ? ESP_FAIL : ESP_OK; }
esp_err_t web_identity_set_http_header(esp_http_client_handle_t) { return ESP_OK; }
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t,const char *body,int length) { posted_body.assign(body,length); return ESP_OK; }
esp_err_t esp_http_client_perform(esp_http_client_handle_t h) {
    ++calls;
    if (!calendar_header.empty()) {
        esp_http_client_event_t event={HTTP_EVENT_ON_HEADER,h->config.user_data,nullptr,0,
            const_cast<char *>("X-HomeDash-Calendar-State"), calendar_header.data()};
        if (h->config.event_handler(&event) != ESP_OK) return ESP_FAIL;
    }
    if (!response_body.empty()) {
        for (size_t pos=0; pos<response_body.size();) {
            size_t length = stream_delay ? 1 : response_body.size();
            fake_now += stream_delay;
            esp_http_client_event_t event={HTTP_EVENT_ON_DATA,h->config.user_data,response_body.data()+pos,static_cast<int>(length)};
            if (h->config.event_handler(&event) != ESP_OK) return ESP_FAIL;
            pos += length;
        }
    }
    return perform_error;
}
int esp_http_client_get_errno(esp_http_client_handle_t) { return 0; }
int esp_http_client_get_status_code(esp_http_client_handle_t) { return response_status; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t) { return ESP_OK; }
static void reset(const std::string &body) {
    response_body=body;calendar_header.clear();posted_body.clear();request_url.clear();connected=true;init_fail=false;header_fail=false;calls=0;perform_error=0;response_status=200;fake_now=0;stream_delay=0;
}
static bridge_action_result_t send() { return bridge_action_request("light.a","turn_on",0,nullptr); }
static std::string observation(const char *entity="light.a",const char *state="on",bool available=true,const char *kind="light") {
    return std::string("{\"entity_id\":\"")+entity+"\",\"kind\":\""+kind+"\",\"available\":"+(available?"true":"false")+",\"state\":\""+state+"\"}";
}
int main() {
    bridge_data_t copy = {};
    bridge_cal_data_t calendar_copy = {};
    char error_copy[64] = {};
    assert(!bridge_has_data() && !bridge_copy_data(&copy));
    assert(!bridge_copy_calendar_data(&calendar_copy) && !bridge_copy_last_error(error_copy, sizeof(error_copy)));
    assert(!bridge_fetch_and_update()); bridge_fetch_calendar(2026, 1, 1);
    mutex_oom=true;
    bridge_init("https://bridge.example","test-only-key");
    assert(!s_data_mutex && !s_data && mutex_attempts==1 && cache_attempts==0);
    bridge_fetch_calendar(2026, 1, 1); assert(!bridge_copy_data(&copy));
    mutex_oom=false; cache_oom=true; fake_now=30000000;
    reset("[]"); fake_now=30000000; bridge_fetch_calendar(2026, 1, 1);
    assert(s_data_mutex && !s_data && cache_attempts==1 && s_cal_data.valid);
    reset("{\"ts\":1}"); fake_now=59999000; assert(!bridge_fetch_and_update());
    assert(calls==1 && !bridge_copy_data(&copy) && cache_attempts==1);
    reset("{\"observation\":"+observation()+"}"); fake_now=59999000;
    auto oom_action=bridge_action_read("light.a");
    assert(oom_action.has_observation && oom_action.observation.available);
    bridge_action_merge_observation(oom_action.observation);
    bridge_toggle_light("light.fixture"); bridge_climate_action("climate.fixture","turn_on",0,nullptr);
    assert(!s_data && cache_attempts==1);
    cache_oom=false; fake_now=60000000;
    assert(bridge_copy_data(&copy) && cache_attempts==2 && copy.ts==0);
    reset("{\"ts\":7,\"weather\":{\"temp\":12,\"wc\":0}}"); fake_now=61000000;
    assert(bridge_fetch_and_update()); assert(bridge_has_data() && s_data.load()->weather.valid);
    bridge_data_t *saved=s_data;
    bridge_init("https://bridge.other","new-key");
    assert(s_data==saved && bridge_copy_data(&copy) && copy.ts==7 && copy.weather.temp==12 && cache_attempts==2);
    bridge_init("https://bridge.example","test-only-key");
    // Once both objects exist, another initializer cannot block normal calls.
    assert(!s_init_lock.test_and_set(std::memory_order_acquire));
    assert(bridge_copy_data(&copy));
    reset("[]"); bridge_fetch_calendar(2026, 1, 1);
    assert(bridge_copy_calendar_data(&calendar_copy) && calendar_copy.valid && calls==1);
    reset("{\"ts\":8}"); assert(bridge_fetch_and_update() && calls==1);
    assert(!strcmp(s_last_error, "OK"));
    reset("{}"); connected=false; assert(!bridge_fetch_and_update());
    reset("{}"); init_fail=true; assert(!bridge_fetch_and_update());
    reset("[]"); assert(!bridge_fetch_and_update());
    s_init_lock.clear(std::memory_order_release);
    s_data.load()->light_count=2;s_data.load()->lights_valid=true;
    snprintf(s_data.load()->lights[0].entity_id,sizeof(s_data.load()->lights[0].entity_id),"light.a");
    snprintf(s_data.load()->lights[1].entity_id,sizeof(s_data.load()->lights[1].entity_id),"light.b");s_data.load()->lights[1].on=true;
    reset("{\"ok\":true,\"action_result\":{\"state\":\"accepted\"},\"observation\":"+observation()+"}");
    auto r=send();assert(r.phase==ACTION_ACCEPTED&&r.has_observation&&r.observation.available);
    assert(calls==1&&!redirect&&timeout==10000&&method==HTTP_METHOD_POST);
    assert(posted_body.find("turn_on")!=std::string::npos&&posted_body.find("toggle")==std::string::npos);
    assert(!s_data.load()->lights[0].on); // HTTP parsing alone never commits late results.
    bridge_action_merge_observation(r.observation);
    assert(s_data.load()->light_count==2&&s_data.load()->lights[0].on&&s_data.load()->lights[1].on);
    reset("{\"ok\":true,\"lights\":[{\"id\":\"light.a\",\"on\":false}]}");
    r=send();assert(r.phase==ACTION_ACCEPTED&&!r.has_observation&&s_data.load()->light_count==2&&s_data.load()->lights[0].on);
    reset("{\"observation\":"+observation("light.a","unknown",false)+"}");
    r=bridge_action_read("light.a",800);assert(r.has_observation&&!r.observation.available&&timeout==800&&s_data.load()->lights[0].on);
    for (const auto &o : {observation("light.b"),observation("light.a","unknown",true),observation("light.a","on",true,"climate")}) {
        reset("{\"observation\":"+o+"}");r=bridge_action_read("light.a");assert(!r.has_observation&&r.error==ACTION_ERROR_INVALID_RESPONSE);
    }
    reset("{\"observation\":"+observation("light.a","off")+"}");r=bridge_action_read("light.a",9000);
    assert(s_data.load()->lights[0].on); bridge_action_merge_observation(r.observation);
    assert(r.has_observation&&timeout==3000&&method==HTTP_METHOD_GET&&s_data.load()->light_count==2&&!s_data.load()->lights[0].on&&s_data.load()->lights[1].on);
    assert(request_url=="https://bridge.example/api/ha/state?entity_id=light.a");
    reset("{\"observation\":"+observation()+"}");stream_delay=1000000;
    r=bridge_action_read("light.a",2500);assert(!r.has_observation&&r.error==ACTION_ERROR_TIMEOUT&&calls==1);
    reset("{}");connected=false;r=send();assert(r.phase==ACTION_NOT_SENT&&r.error==ACTION_ERROR_OFFLINE&&calls==0);
    reset("{}");header_fail=true;r=send();assert(r.phase==ACTION_NOT_SENT&&calls==0);
    reset("{}");init_fail=true;r=send();assert(r.phase==ACTION_NOT_SENT&&calls==0);
    reset("{}");perform_error=ESP_ERR_HTTP_CONNECT;r=send();assert(r.phase==ACTION_UNKNOWN&&calls==1);
    reset("{broken");r=send();assert(r.phase==ACTION_UNKNOWN&&r.error==ACTION_ERROR_INVALID_RESPONSE&&calls==1);
    reset("{\"error\":\"raw-secret-and-url\"}");response_status=401;r=send();assert(r.phase==ACTION_REJECTED&&r.error==ACTION_ERROR_UNAUTHORIZED);
    reset("{\"error\":\"timeout\",\"action_result\":{\"state\":\"unknown\",\"error\":\"timeout\"}}");response_status=504;r=send();assert(r.phase==ACTION_UNKNOWN&&r.error==ACTION_ERROR_TIMEOUT);
    reset("{\"error\":\"raw-private-message\"}");response_status=500;r=send();assert(r.phase==ACTION_UNKNOWN&&r.error==ACTION_ERROR_UPSTREAM_UNAVAILABLE);
    reset("{}");response_status=404;r=bridge_action_read("light.a");assert(!r.has_observation&&r.error==ACTION_ERROR_UNSUPPORTED&&calls==1);
    reset(std::string(ACTION_RESPONSE_LIMIT+1,'x'));r=send();assert(r.phase==ACTION_UNKNOWN&&r.error==ACTION_ERROR_INVALID_RESPONSE);
    reset("{}");r=bridge_action_request("light.a?secret=x","turn_on",0,nullptr);assert(r.phase==ACTION_NOT_SENT&&calls==0);
    r=bridge_action_request("light.a","toggle",0,nullptr);assert(r.phase==ACTION_NOT_SENT&&calls==0);
    r=bridge_action_request("climate.a","set_temperature",31,nullptr);assert(r.phase==ACTION_NOT_SENT&&calls==0);
    s_data.load()->climate_count=1;s_data.load()->climate_valid=true;
    snprintf(s_data.load()->climates[0].entity_id,sizeof(s_data.load()->climates[0].entity_id),"climate.a");s_data.load()->climates[0].current_temp=27;s_data.load()->climates[0].has_current_temp=true;
    reset("{\"ok\":true,\"observation\":{\"entity_id\":\"climate.a\",\"kind\":\"climate\",\"available\":true,\"state\":\"cool\",\"target_temperature\":25}}");
    r=bridge_action_request("climate.a","set_temperature",25,nullptr);assert(r.phase==ACTION_ACCEPTED&&r.has_observation&&r.observation.target==25);
    bridge_action_merge_observation(r.observation);
    assert(s_data.load()->climates[0].current_temp==27&&s_data.load()->climates[0].target_temp==25&&s_data.load()->climate_count==1&&s_data.load()->light_count==2);
    // Test the real dashboard parser: zero degrees is data; missing/malformed
    // sections preserve the previous values and their original receipt time.
    reset(R"({"ts":123,"weather":{"temp":0,"wc":0,"daily":[]},"transport":[{"vehicles":[{"ln":"26","sl":120,"sb":2}]}]})");
    fake_now = 60000000;
    bridge_fetch_and_update();
    assert(s_data.load()->weather.valid && s_data.load()->weather.temp == 0 && s_data.load()->weather.daily_count == 0);
    assert(!s_data.load()->weather.last_attempt_failed && s_data.load()->weather.received_ms == 60000);
    assert(s_data.load()->transport.valid && s_data.load()->transport.stops[0].count == 1 && s_data.load()->transport.stops[1].count == 0);
    reset(R"({"ts":124,"weather":{"temp":"bad","wc":0},"transport":null})"); fake_now = 90000000;
    bridge_fetch_and_update();
    assert(s_data.load()->weather.valid && s_data.load()->weather.last_attempt_failed && s_data.load()->weather.received_ms == 60000);
    assert(s_data.load()->transport.valid && s_data.load()->transport.last_attempt_failed && s_data.load()->transport.received_ms == 60000);
    reset("{}"); connected = false; bridge_fetch_and_update();
    assert(s_data.load()->weather.last_attempt_failed && s_data.load()->transport.last_attempt_failed);
    reset(R"({"weather":{"temp":12,"wc":3},"transport":[]})"); fake_now = 120000000;
    bridge_fetch_and_update();
    assert(s_data.load()->weather.temp == 12 && !s_data.load()->weather.last_attempt_failed && s_data.load()->weather.received_ms == 120000);
    assert(s_data.load()->transport.valid && s_data.load()->transport.stops[0].count == 0);
    reset("[]"); fake_now = 180000000; bridge_fetch_and_update();
    assert(s_data.load()->weather.temp == 12 && s_data.load()->weather.last_attempt_failed && s_data.load()->weather.received_ms == 120000);
    http_buf_t header_test = {};
    esp_http_client_event_t header = {HTTP_EVENT_ON_HEADER, &header_test, nullptr, 0,
        const_cast<char *>("x-homedash-calendar-state"), const_cast<char *>("partial")};
    http_event_handler(&header); assert(header_test.calendar_state == 2);
    header.header_value = const_cast<char *>("complete"); http_event_handler(&header);
    assert(header_test.calendar_state == 2); // Conflicting duplicate headers stay conservative.
    reset("[]"); calendar_header="partial"; fake_now = 200000000; bridge_fetch_calendar(2099, 1, 1);
    assert(s_cal_data.valid && !s_cal_data.last_attempt_failed && s_cal_data.received_ms == 200000);
    assert(s_cal_data.completeness_known && s_cal_data.sources_partial && s_cal_data.count == 0);
    reset("{}"); response_status = 500; bridge_fetch_calendar(2099, 1, 1);
    assert(s_cal_data.valid && s_cal_data.last_attempt_failed && s_cal_data.received_ms == 200000);
    bridge_fetch_calendar(2099, 1, 2);
    assert(!s_cal_data.valid && s_cal_data.day == 2 && s_cal_data.last_attempt_failed);
    reset(R"({"ts":1,"health":{"steps":0,"sleep":7,"present":{"steps":true,"sleep":true}},"tasks":[],"news":[{"t":"Example","c":"Local","h":2}],"sections":{"health":{"state":"ready","age_seconds":600},"tasks":{"state":"ready","age_seconds":5},"news":{"state":"ready","age_seconds":30}}})");
    fake_now=500000000;bridge_fetch_and_update();
    assert(s_data.load()->health.valid && (s_data.load()->health.present&2) && !(s_data.load()->health.present&4));
    assert(s_data.load()->tasks_valid && s_data.load()->task_count==0 && s_data.load()->news_count==1);
    assert(s_data.load()->health_state.source_age_seconds==600 && s_data.load()->health_state.received_ms==500000);
    reset(R"({"ts":2,"health":null,"tasks":null,"news":null,"sections":{"health":{"state":"error"},"tasks":{"state":"error"},"news":{"state":"error"}}})");
    fake_now=560000000;bridge_fetch_and_update();
    assert(s_data.load()->health.valid && s_data.load()->health_state.last_attempt_failed && s_data.load()->health_state.received_ms==500000);
    assert(s_data.load()->news_count==1 && s_data.load()->news_state.last_attempt_failed);
    reset(R"({"ts":3,"tasks":[],"sections":{"tasks":{"state":"disabled"}}})");bridge_fetch_and_update();
    assert(s_data.load()->tasks_state.known && !s_data.load()->tasks_state.enabled && !s_data.load()->tasks_state.last_attempt_failed);
    reset("[]");calendar_header="partial";fake_now=1000000000;bridge_fetch_calendar(2026,10,31);int oldcalls=calls;
    fake_now+=119999000;bridge_refresh_calendar_if_due();assert(calls==oldcalls);
    fake_now+=1000;calendar_header="complete";bridge_refresh_calendar_if_due();assert(calls==oldcalls+1 && !s_cal_data.sources_partial && s_cal_data.day==31);
    response_status=500;fake_now+=120000000;bridge_refresh_calendar_if_due();assert(s_cal_data.valid && s_cal_data.last_attempt_failed);
    oldcalls=calls;response_status=200;fake_now+=29999000;bridge_refresh_calendar_if_due();assert(calls==oldcalls);
    fake_now+=1000;bridge_refresh_calendar_if_due();assert(calls==oldcalls+1 && !s_cal_data.last_attempt_failed);
    reset(R"({"ts":4,"health":{"steps":0,"sleep":0,"readiness":0,"present":{}}})");bridge_fetch_and_update();assert(s_data.load()->health.valid && s_data.load()->health.presence_known && s_data.load()->health.present==0);
    http_buf_t reason_buf={};esp_http_client_event_t reason_event={HTTP_EVENT_ON_HEADER,&reason_buf,nullptr,0,const_cast<char*>("X-HomeDash-Calendar-Reason"),const_cast<char*>("cache_stale")};http_event_handler(&reason_event);assert(reason_buf.cache_stale);
    reset(R"({"ts":5,"health":{"steps":42}})"); bridge_fetch_and_update();
    init_fail=true; bridge_fetch_and_update();
    assert(s_data.load()->health.steps==42 && s_data.load()->health_state.last_attempt_failed && !strcmp(s_last_error,"client OOM"));
    http_buf_t failed_buffer={}; char error[64]={};
    assert(!http_get("https://example.test/api/dashboard",&failed_buffer,error,sizeof(error)) && !failed_buffer.data);
    bridge_fetch_calendar(2026,10,31); assert(s_cal_data.valid && s_cal_data.last_attempt_failed);
    bridge_toggle_light("light.fixture"); bridge_climate_action("climate.fixture","set_temperature",20.0f,"");
    assert(calls==1); // No SDK request attempted on any null client.
    init_fail=false; bridge_fetch_and_update(); assert(!s_data.load()->health_state.last_attempt_failed);
    reset("[]"); bridge_fetch_calendar(2026,10,31); assert(!s_cal_data.last_attempt_failed);

    // A selected date is fetched even when its wake-up request was lost, and
    // the periodic refresh follows the selection instead of the last fetched day.
    reset(R"([{"s":"Standup","sh":9,"sm":0,"eh":9,"em":15}])"); fake_now=2000000000;
    bridge_fetch_calendar(2026,11,30); assert(s_cal_data.valid && s_cal_data.day==30 && s_cal_data.count==1);
    bridge_calendar_select(2026,12,1);                 // midnight rollover; no queue entry delivered
    oldcalls=calls; bridge_refresh_calendar_if_due();
    assert(calls==oldcalls+1 && s_cal_data.valid && s_cal_data.month==12 && s_cal_data.day==1);
    oldcalls=calls; bridge_refresh_calendar_if_due(); assert(calls==oldcalls); // no hot loop
    // Rapid taps: only the last selection is fetched.
    bridge_calendar_select(2026,12,2); bridge_calendar_select(2026,12,3); bridge_calendar_select(2026,12,4);
    oldcalls=calls; bridge_refresh_calendar_if_due(); assert(calls==oldcalls+1 && s_cal_data.day==4);
    // Newly selected day fails: quick retries while nothing is on screen, then the normal interval.
    response_status=500; bridge_calendar_select(2026,12,5); bridge_refresh_calendar_if_due();
    assert(!s_cal_data.valid && s_cal_data.day==5 && s_cal_data.last_attempt_failed && s_cal_data.failures==1);
    for (int i=2;i<=4;i++) {
        oldcalls=calls; fake_now+=4999000; bridge_refresh_calendar_if_due(); assert(calls==oldcalls);
        fake_now+=1000; bridge_refresh_calendar_if_due(); assert(calls==oldcalls+1 && s_cal_data.failures==i);
    }
    oldcalls=calls; fake_now+=5000000; bridge_refresh_calendar_if_due(); assert(calls==oldcalls); // now 30 s
    fake_now+=25000000; bridge_refresh_calendar_if_due(); assert(calls==oldcalls+1);
    response_status=200; fake_now+=30000000; bridge_refresh_calendar_if_due();
    assert(s_cal_data.valid && s_cal_data.day==5 && !s_cal_data.last_attempt_failed && s_cal_data.failures==0);
    // Offline: a scheduled refresh waits, a new selection is marked failed at once.
    connected=false; oldcalls=calls; fake_now+=200000000; bridge_refresh_calendar_if_due();
    assert(calls==oldcalls && s_cal_data.valid && !s_cal_data.last_attempt_failed);
    bridge_calendar_select(2026,12,6); bridge_refresh_calendar_if_due();
    assert(calls==oldcalls && !s_cal_data.valid && s_cal_data.day==6 && s_cal_data.last_attempt_failed);
    assert(s_cal_data.failures > calendar_refresh_t::kFastRetries); // UI shows the error, not "loading"
    fake_now+=600000000; bridge_refresh_calendar_if_due(); assert(calls==oldcalls); // still offline: no retry
    connected=true; bridge_refresh_calendar_if_due();                               // back online: retry at once
    assert(calls==oldcalls+1 && s_cal_data.valid && s_cal_data.day==6 && s_cal_data.failures==0);
    puts("PASS: calendar follows the selected date, survives lost requests, coalesces taps, retries quickly and reports offline at once");
    puts("PASS: dashboard receipt, stale retention, recovery, selected-day failure; typed action HTTP, explicit intents, bounded responses, legacy acceptance, normalized observations, safe errors and single-entity merge");
}
