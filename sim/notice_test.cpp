// Notice cards: Bridge response parsing, display model and the LVGL card.
#include "../src/notice_model.h"
#include "../src/ui_notice.h"
#include "../src/ui_strings.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

static uint64_t fake_now = 1000;
static bool suppressed;
static int urgent_calls;
static bool urgent_state;
static uint64_t now_fn() { return fake_now; }
static bool suppress_fn() { return suppressed; }
static void urgent_fn(bool urgent) { ++urgent_calls; urgent_state = urgent; }
static void advance(uint32_t ms) { fake_now += ms; lv_tick_inc(ms); lv_timer_handler(); }

static std::string card(const char *id, int rev, const char *urgency, const char *title, const char *body, long expires, bool truncated = false) {
    char buf[2048];
    snprintf(buf, sizeof(buf), "{\"notice_id\":\"%s\",\"rev\":%d,\"urgency\":\"%s\",\"title\":\"%s\",\"body\":\"%s\",%s\"expires_in_ms\":%ld,\"future\":1}",
             id, rev, urgency, title, body, truncated ? "\"truncated\":true," : "", expires);
    return buf;
}
static std::string doc(std::initializer_list<std::string> cards) {
    std::string out = "{\"v\":1,\"notices\":[";
    bool first = true;
    for (const auto &c : cards) { if (!first) out += ","; out += c; first = false; }
    return out + "]}";
}

static void test_parse() {
    notice::List l{};
    assert(!notice::parse("nope", 0, &l));
    assert(!notice::parse("{\"v\":2,\"notices\":[]}", 0, &l));
    assert(notice::parse("{\"v\":1,\"notices\":[]}", 0, &l) && l.count == 0);
    // Sorted by urgency, Bridge order (newest first) kept within a level.
    std::string d = doc({card("1", 1, "info", "a", "", 5000), card("2", 2, "urgent", "b", "", 5000),
                         card("3", 3, "normal", "c", "", 5000), card("4", 4, "urgent", "d", "", 5000),
                         card("x", 5, "urgent", "bad id", "", 5000), card("6", 6, "panic", "bad urgency", "", 5000),
                         card("7", 7, "info", "", "", 5000), card("8", 8, "info", "expired", "", 0)});
    assert(notice::parse(d.c_str(), 100, &l));
    assert(l.count == 4);
    assert(!strcmp(l.cards[0].id, "2") && !strcmp(l.cards[1].id, "4") && !strcmp(l.cards[2].id, "3") && !strcmp(l.cards[3].id, "1"));
    assert(l.cards[0].deadline_ms == 5100);
    // Over-long text is cut on a UTF-8 boundary.
    std::string longtitle;
    for (int i = 0; i < 150; ++i) longtitle += "ж"; // 300 bytes
    d = doc({card("9", 1, "normal", longtitle.c_str(), "", 1000)});
    assert(notice::parse(d.c_str(), 0, &l) && l.count == 1);
    assert(strlen(l.cards[0].title) == 200 && strlen(l.cards[0].title) % 2 == 0);
}

static void test_model() {
    notice::Model m;
    m.clear();
    notice::List l{};
    std::string d = doc({card("1", 1, "normal", "first", "", 10000), card("2", 2, "info", "second", "", 20000)});
    assert(notice::parse(d.c_str(), 0, &l));
    assert(m.replace(l, 0));
    assert(!strcmp(m.current(0)->id, "1") && m.visible_count(0) == 2);
    // Identical poll: no change.
    assert(!m.replace(l, 1));
    // Dismiss hides id 1 until a newer revision arrives.
    assert(m.dismiss_current(5) && !strcmp(m.current(5)->id, "2"));
    assert(notice::parse(d.c_str(), 6, &l));
    m.replace(l, 6);
    assert(!strcmp(m.current(6)->id, "2"));
    d = doc({card("1", 3, "normal", "first, updated", "", 10000), card("2", 2, "info", "second", "", 20000)});
    assert(notice::parse(d.c_str(), 7, &l));
    assert(m.replace(l, 7) && !strcmp(m.current(7)->id, "1"));
    // Expiry without any network: id 1 at 10007, id 2 at 20007.
    assert(m.expire(10007) && !strcmp(m.current(10007)->id, "2"));
    assert(m.expire(20007) && !m.current(20007) && m.visible_count(20007) == 0);
}

static void test_ui() {
    lv_init();
    lv_display_create(1024, 600);
    ui_notice_create(now_fn, suppress_fn, urgent_fn);
    assert(!ui_notice_is_visible());

    notice::List l{};
    std::string d = doc({card("5", 1, "urgent", "Meeting in 10 minutes", "Room 4", 60000, true),
                         card("6", 2, "info", "Package arrived", "", 120000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    for (const char *locale : {"ru", "en", "sr-Latn"}) {
        ui_strings_set_locale(locale);
        ui_notice_apply(&l);
        advance(1000);
        assert(ui_notice_is_visible());
        assert(!strcmp(ui_notice_sim_title(), "Meeting in 10 minutes"));
        assert(!strcmp(ui_notice_sim_body(), "Room 4..."));
        const char *header = !strcmp(locale, "en") ? "URGENT" : !strcmp(locale, "sr-Latn") ? "HITNO" : "СРОЧНО";
        const char *hint = !strcmp(locale, "en") ? "Tap to hide" : !strcmp(locale, "sr-Latn") ? "Dodirnite da sakrijete" : "Нажмите, чтобы скрыть";
        const char *more = !strcmp(locale, "en") ? "+1 more" : !strcmp(locale, "sr-Latn") ? "još 1" : "ещё 1";
        assert(!strcmp(ui_notice_sim_header(), header));
        assert(!strcmp(ui_notice_sim_hint(), hint));
        assert(!strcmp(ui_notice_sim_more(), more));
    }
    assert(urgent_state && ui_notice_sim_background() == 0xA8322A);
    // The card sits on the top layer, above every page and photo mode.
    assert(lv_obj_get_parent(ui_notice_sim_card()) == lv_layer_top());

    // Another overlay owns the screen: hide, then come back.
    suppressed = true;
    advance(1000);
    assert(!ui_notice_is_visible() && !urgent_state);
    suppressed = false;
    advance(1000);
    assert(ui_notice_is_visible() && urgent_state);

    // Touch dismiss shows the next card; it is quiet (info) styling.
    lv_obj_send_event(ui_notice_sim_card(), LV_EVENT_CLICKED, nullptr);
    assert(ui_notice_is_visible() && !strcmp(ui_notice_sim_title(), "Package arrived"));
    assert(!urgent_state && ui_notice_sim_background() == 0xF4F1EA);
    ui_strings_set_locale("en");
    advance(1000);
    assert(!strcmp(ui_notice_sim_header(), "REMINDER"));

    // Expiry hides the card with no further network input and clears text.
    advance(120000);
    assert(!ui_notice_is_visible());
    assert(!*ui_notice_sim_title() && !*ui_notice_sim_body());

    // A cleared notice disappears on the next poll.
    d = doc({card("7", 9, "normal", "Leave now", "", 60000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    ui_notice_apply(&l);
    assert(ui_notice_is_visible() && ui_notice_sim_background() == 0xFFFFFF);
    assert(notice::parse("{\"v\":1,\"notices\":[]}", fake_now, &l));
    ui_notice_apply(&l);
    assert(!ui_notice_is_visible());

    // Long unbroken words wrap at the actual font width and fit half the screen.
    std::string long_text;
    long_text.assign(950, 'W');
    d = doc({card("8", 1, "normal", long_text.c_str(), long_text.c_str(), 60000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    ui_notice_apply(&l);
    advance(100);
    lv_obj_t *title = lv_obj_get_child(ui_notice_sim_card(), 1);
    lv_obj_t *body = lv_obj_get_child(ui_notice_sim_card(), 2);
    assert(lv_obj_get_height(title) == 2 * lv_font_get_line_height(lv_obj_get_style_text_font(title, 0)));
    const int line = lv_font_get_line_height(lv_obj_get_style_text_font(body, 0));
    assert(lv_obj_get_height(body) == 8 * line);
    assert(strstr(ui_notice_sim_body(), "..."));
    assert(lv_obj_get_height(ui_notice_sim_card()) <= 300);
    const int expanded = lv_obj_get_height(ui_notice_sim_card());
    // A long non-urgent card keeps its full height until its deadline.
    for (int ms : {20000, 15000, 24899}) {
        advance(ms);
        ui_notice_apply(&l);
        assert(ui_notice_is_visible() && lv_obj_get_height(body) == 8 * line);
        assert(lv_obj_get_height(ui_notice_sim_card()) == expanded);
    }
    advance(1);
    ui_notice_tick();
    assert(!ui_notice_is_visible());

    // Revision changes resize the card, including across different scripts.
    std::string ru;
    for (int i = 0; i < 10; ++i) ru += "Доставка перенесена на завтра до 20:00.\\n";
    d = doc({card("8", 2, "urgent", "Перенос доставки", ru.c_str(), 40000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    ui_notice_apply(&l);
    assert(urgent_state && lv_obj_get_height(body) == 9 * line);
    assert(lv_obj_get_height(ui_notice_sim_card()) <= 300);
    advance(35000);
    ui_notice_apply(&l);
    assert(urgent_state && lv_obj_get_height(body) == 9 * line);
    assert(strstr(ui_notice_sim_body(), "Доставка"));
    advance(5000);
    assert(!urgent_state && !ui_notice_is_visible());

    // The FedEx deadline must survive both timer boundaries and repeated polls.
    const char *deadline = "Срок — 16.12.2026 до 20:00. Раньше — 15.12.2026 до 20:00.";
    d = doc({card("9", 1, "normal", "FedEx Tracking · Назначена доставка", deadline, 120000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    ui_notice_apply(&l);
    assert(lv_obj_get_height(body) == line);
    for (int ms : {15000, 20000, 84999}) {
        advance(ms);
        ui_notice_apply(&l);
        assert(!lv_obj_has_flag(body, LV_OBJ_FLAG_HIDDEN));
        assert(!strcmp(ui_notice_sim_body(), deadline));
    }
    advance(1);
    ui_notice_tick();
    assert(!ui_notice_is_visible() && !*ui_notice_sim_body());

    d = doc({card("10", 1, "normal", "Calendar", "one\\ntwo\\nthree", 60000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    ui_notice_apply(&l);
    advance(36000);
    assert(lv_obj_get_height(body) == 3 * line);
    assert(!strcmp(ui_notice_sim_body(), "one\ntwo\nthree"));
    lv_obj_send_event(ui_notice_sim_card(), LV_EVENT_CLICKED, nullptr);
    assert(!ui_notice_is_visible());

    d = doc({card("11", 1, "info", "Info", "one\\ntwo\\nthree\\nfour", 40000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    ui_notice_apply(&l);
    assert(lv_obj_get_height(body) == 4 * line);
    advance(39999);
    ui_notice_tick();
    assert(lv_obj_get_height(body) == 4 * line);
    assert(!strcmp(ui_notice_sim_body(), "one\ntwo\nthree\nfour"));
    advance(1);
    ui_notice_tick();
    assert(!ui_notice_is_visible());

    // Tap still dismisses a long card after the old 35 s mark.
    d = doc({card("12", 1, "normal", "Mail", "one\\ntwo\\nthree\\nfour\\nfive\\nsix", 120000)});
    assert(notice::parse(d.c_str(), fake_now, &l));
    ui_notice_apply(&l);
    advance(36000);
    assert(lv_obj_get_height(body) == 6 * line);
    lv_obj_send_event(ui_notice_sim_card(), LV_EVENT_CLICKED, nullptr);
    assert(!ui_notice_is_visible());
}

int main() {
    test_parse();
    test_model();
    test_ui();
    printf("notice tests passed\n");
    return 0;
}
