// Run the real calendar UI without SDL or a physical display.
#include "../src/ui_dashboard.cpp"
#include <cassert>

static int visible_rows()
{
    int count = 0;
    for (const day_event_row_t &row : event_rows) {
        if (row.row && !lv_obj_has_flag(row.row, LV_OBJ_FLAG_HIDDEN)) ++count;
    }
    return count;
}

static const char *text(lv_obj_t *label)
{
    lv_obj_update_layout(lv_screen_active());
    return lv_label_get_text(label);
}

int main()
{
    lv_init();
    lv_display_create(1024, 600);
    ui_dashboard_create();

    bridge_cal_data_t data = {};
    data.valid = true;
    data.completeness_known = true;
    // A fixed future date keeps the list independent of the wall clock.
    data.year = 2099;
    data.month = 1;
    data.day = 15;
    sel_year = data.year; sel_month = data.month; sel_day = data.day;
    update_schedule_title(sel_year, sel_month, sel_day);
    data.count = 25;
    data.events.resize(data.count);
    for (int i = 0; i < data.count; ++i) {
        std::snprintf(data.events[i].summary, sizeof(data.events[i].summary), "Event %d", i);
        data.events[i].start_hour = (uint8_t)(i * 50 / 60);
        data.events[i].start_min = (uint8_t)(i * 50 % 60);
        data.events[i].end_hour = (uint8_t)((i * 50 + 30) / 60);
        data.events[i].end_min = (uint8_t)((i * 50 + 30) % 60);
        data.events[i].cal_idx = (uint8_t)(i % 6);
    }
    ui_dashboard_update_ha_calendar(&data);
    lv_obj_update_layout(lv_screen_active());
    // Every timed event gets its own row: the list grows beyond the initial pool.
    assert(visible_rows() == 25);
    assert(std::strcmp(text(event_rows[24].title), "Event 24") == 0);
    assert(std::strcmp(text(event_rows[1].time), "00:50-01:20") == 0);
    assert(lv_obj_has_flag(allday_row, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_flag(lbl_past_events, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_flag(lbl_no_events, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_get_scroll_dir(events_scroll) == LV_DIR_VER);
    assert(lv_obj_get_scrollbar_mode(events_scroll) == LV_SCROLLBAR_MODE_AUTO);
    assert(lv_obj_get_scroll_bottom(events_scroll) > 0);
    // The list card shows at least eight rows at once.
    assert(lv_obj_get_height(events_scroll) >= 8 * (kDayRowHeight + 4));
    lv_obj_scroll_to_y(events_scroll, 40, LV_ANIM_OFF);
    const int scroll_y = lv_obj_get_scroll_y(events_scroll);
    assert(scroll_y > 0);
    ui_dashboard_update_ha_calendar(&data);
    lv_obj_update_layout(lv_screen_active());
    assert(lv_obj_get_scroll_y(events_scroll) == scroll_y);
    lv_obj_scroll_to_y(events_scroll, 10000, LV_ANIM_OFF);
    assert(lv_obj_get_scroll_bottom(events_scroll) == 0);

    // All-day events become chips; the third chip counts the rest.
    for (int i = 0; i < 5; ++i) data.events[i].all_day = true;
    ui_dashboard_update_ha_calendar(&data);
    lv_obj_update_layout(lv_screen_active());
    assert(visible_rows() == 20);
    assert(!lv_obj_has_flag(allday_row, LV_OBJ_FLAG_HIDDEN));
    assert(std::strcmp(text(allday_chips[0]), "Event 0") == 0);
    assert(std::strcmp(text(allday_chips[2]), "Event 2 +2") == 0);
    assert(lv_obj_get_y(events_scroll) > lv_obj_get_y(allday_row));

    // Long all-day titles are shortened so every chip, and the "+N", stays inside the row.
    for (int i = 0; i < 5; ++i)
        std::snprintf(data.events[i].summary, sizeof(data.events[i].summary),
                      "Очень длинное событие на весь день номер %d", i);
    ui_dashboard_update_ha_calendar(&data);
    lv_obj_update_layout(lv_screen_active());
    assert(std::strstr(text(allday_chips[2]), "... +2"));
    for (lv_obj_t *chip : allday_chips) {
        assert(lv_obj_get_x(chip) + lv_obj_get_width(chip) <= lv_obj_get_width(allday_row));
    }

    data.count = 2;
    data.events.resize(2);
    data.events[0].all_day = data.events[1].all_day = false;
    ui_dashboard_update_ha_calendar(&data);
    lv_obj_update_layout(lv_screen_active());
    assert(visible_rows() == 2);
    assert(lv_obj_has_flag(allday_row, LV_OBJ_FLAG_HIDDEN));

    data.count = 0;
    data.events.clear();
    ui_dashboard_update_ha_calendar(&data);
    assert(visible_rows() == 0);
    assert(!lv_obj_has_flag(lbl_no_events, LV_OBJ_FLAG_HIDDEN));
    assert(std::strcmp(text(lbl_no_events), "На эту дату нет событий") == 0);
    assert(std::strcmp(text(lbl_day_context), "Свободный день") == 0);
    data.valid = false;
    ui_dashboard_update_ha_calendar(&data);
    assert(visible_rows() == 0);

    // Today: finished events collapse into one line, the running one gets a countdown.
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    const int now_min = t.tm_hour * 60 + t.tm_min;
    if (now_min >= 2 && now_min <= 24 * 60 - 3) {
        bridge_cal_data_t today = {};
        today.valid = true;
        today.completeness_known = true;
        today.year = t.tm_year + 1900; today.month = t.tm_mon + 1; today.day = t.tm_mday;
        sel_year = today.year; sel_month = today.month; sel_day = today.day;
        today.count = 3;
        today.events.resize(3);
        today.events[0] = {"Done", 0, 0, 0, 1, false, 0};
        const int s = now_min - 1, e = now_min + 2;
        today.events[1] = {"Running", (uint8_t)(s / 60), (uint8_t)(s % 60), (uint8_t)(e / 60), (uint8_t)(e % 60), false, 1};
        today.events[2] = {"Late", 23, 59, 0, 0, false, 2};
        ui_dashboard_update_ha_calendar(&today);
        assert(!lv_obj_has_flag(lbl_past_events, LV_OBJ_FLAG_HIDDEN));
        assert(std::strstr(text(lbl_past_events), "Done"));
        assert(visible_rows() == 2);
        assert(std::strcmp(text(event_rows[0].title), "Running") == 0);
        assert(std::strstr(text(event_rows[0].status), "2"));
        assert(event_rows[0].kind == 1 && event_rows[1].kind == 2);
        assert(std::strcmp(text(lbl_sched_title), "Сегодня") == 0);
    }
    std::puts("PASS: 25 rows, scrolling, refresh, all-day chips, smaller/empty/error lists, today countdown");
}
