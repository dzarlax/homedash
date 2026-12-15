#include "ui_notice.h"
#include "ui_strings.h"
#include <cstdio>
#include <cstring>
#include <new>
#include <lvgl.h>
#if !defined(SIMULATOR)
#include "esp_heap_caps.h"
#endif

LV_FONT_DECLARE(font_montserrat_16_cyr);
LV_FONT_DECLARE(font_montserrat_24_cyr);

namespace {
// Dashboard palette (see ui_voice.cpp), plus a restrained red for urgent cards.
constexpr uint32_t kPaper = 0xF4F1EA;
constexpr uint32_t kWhite = 0xFFFFFF;
constexpr uint32_t kText = 0x24352E;
constexpr uint32_t kMuted = 0x6B7970;
constexpr uint32_t kGreen = 0x4F7564;
constexpr uint32_t kBorder = 0xD6DDD3;
constexpr uint32_t kUrgent = 0xA8322A;
constexpr uint32_t kUrgentText = 0xFFFFFF;
constexpr uint32_t kUrgentMuted = 0xF3D9D6;

constexpr int32_t kCardWidth = 720;
constexpr int32_t kTop = 18;
constexpr int32_t kVerticalPad = 10;
constexpr int32_t kRowGap = 5;
constexpr int32_t kCompactLines = 3;
constexpr uint32_t kLongMs = 35000;
constexpr int32_t kPad = 22;
constexpr uint32_t kTickMs = 1000;
constexpr int32_t kTextWidth = kCardWidth - (kPad + 10) - kPad; // border 8 + pads

notice::Model *model;
ui_notice_now_cb_t now_cb;
ui_notice_suppress_cb_t suppress_cb;
ui_notice_urgent_cb_t urgent_cb;

lv_obj_t *card;
lv_obj_t *header_label;
lv_obj_t *more_label;
lv_obj_t *title_label;
lv_obj_t *body_label;
lv_obj_t *hint_label;

// What is rendered, to avoid redundant redraws over photo mode.
char shown_id[notice::kIdCap];
uint64_t shown_rev;
char shown_locale[12];
int shown_more = -1;
bool shown_visible;
uint64_t compact_at;
bool urgent_reported;

uint64_t now_ms() { return now_cb ? now_cb() : 0; }

bool is(const char *locale) { return !strcmp(ui_strings_locale(), locale); }

const char *header_text(notice::Urgency urgency) {
    if (urgency == notice::Urgent) return is("en") ? "URGENT" : is("sr-Latn") ? "HITNO" : "СРОЧНО";
    return is("en") ? "REMINDER" : is("sr-Latn") ? "PODSETNIK" : "НАПОМИНАНИЕ";
}

const char *hint_text() {
    return is("en") ? "Tap to hide" : is("sr-Latn") ? "Dodirnite da sakrijete" : "Нажмите, чтобы скрыть";
}

const char *more_format() {
    return is("en") ? "+%d more" : is("sr-Latn") ? "još %d" : "ещё %d";
}

void label_style(lv_obj_t *label, const lv_font_t *font) {
    lv_obj_set_style_text_font(label, font, 0);
}

// LONG_DOT needs a fixed height: cap the label at max_lines, else fit content.
// Measures the source text (the label's own buffer may already hold dots),
// sizes the label, then sets the text so the dots are computed for that size.
int32_t set_fitted_text(lv_obj_t *label, const lv_font_t *font, int max_lines, const char *text) {
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, 0, kTextWidth, LV_TEXT_FLAG_NONE);
    const int32_t limit = max_lines * lv_font_get_line_height(font);
    // Resolve the new height before LONG_DOT sees the text. Otherwise LVGL
    // can truncate a multi-line notice to the previous card's single row.
    lv_obj_set_height(label, size.y > limit ? limit : size.y);
    lv_obj_update_layout(label);
    lv_label_set_text(label, text);
    return size.y > limit ? limit : size.y;
}

void report_urgent(bool urgent) {
    if (urgent == urgent_reported) return;
    urgent_reported = urgent;
    if (urgent_cb) urgent_cb(urgent);
}

void hide_card() {
    if (card && shown_visible) lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);
    shown_visible = false;
    compact_at = 0;
    shown_id[0] = '\0';
    shown_rev = 0;
    shown_more = -1;
    // Do not keep notice text in widgets after the card is gone.
    if (title_label) lv_label_set_text_static(title_label, "");
    if (body_label) lv_label_set_text_static(body_label, "");
}

void apply_style(notice::Urgency urgency) {
    const bool urgent = urgency == notice::Urgent;
    const uint32_t bg = urgent ? kUrgent : urgency == notice::Normal ? kWhite : kPaper;
    lv_obj_set_style_bg_color(card, lv_color_hex(bg), 0);
    // A left accent bar marks the urgency level.
    lv_obj_set_style_border_color(card, lv_color_hex(urgent ? kUrgentMuted : urgency == notice::Normal ? kGreen : kBorder), 0);
    lv_obj_set_style_shadow_width(card, urgent ? 28 : urgency == notice::Normal ? 18 : 0, 0);
    lv_obj_set_style_shadow_opa(card, urgent ? 90 : 50, 0);
    lv_obj_set_style_text_color(header_label, lv_color_hex(urgent ? kUrgentMuted : urgency == notice::Normal ? kGreen : kMuted), 0);
    lv_obj_set_style_text_color(more_label, lv_color_hex(urgent ? kUrgentMuted : kMuted), 0);
    lv_obj_set_style_text_color(title_label, lv_color_hex(urgent ? kUrgentText : kText), 0);
    lv_obj_set_style_text_color(body_label, lv_color_hex(urgent ? kUrgentText : kMuted), 0);
    lv_obj_set_style_text_color(hint_label, lv_color_hex(urgent ? kUrgentMuted : kMuted), 0);
}

void render() {
    if (!card || !model) return;
    const uint64_t now = now_ms();
    model->expire(now);
    const notice::Card *c = (suppress_cb && suppress_cb()) ? nullptr : model->current(now);
    if (!c) {
        hide_card();
        report_urgent(false);
        return;
    }
    const int more = model->visible_count(now) - 1;
    const char *locale = ui_strings_locale();
    const bool content_changed = !shown_visible || strcmp(shown_id, c->id) || shown_rev != c->rev;
    const bool compact_now = !content_changed && compact_at && now >= compact_at;
    if (!content_changed && !compact_now && !strcmp(shown_locale, locale) && shown_more == more) {
        report_urgent(c->urgency == notice::Urgent);
        return;
    }
    if (!shown_visible) {
        // Unhide and lay out first: LONG_DOT measures against real coordinates.
        lv_obj_remove_flag(card, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(card);
        lv_obj_update_layout(card);
    }
    if (content_changed || compact_now) {
        apply_style(c->urgency);
        char text[notice::kBodyCap + 4];
        const bool title_dots = c->truncated && !c->body[0];
        snprintf(text, sizeof(text), "%s%s", c->title, title_dots ? "..." : "");
        compact_at = 0;
        const int32_t title_height = set_fitted_text(title_label, &font_montserrat_24_cyr, 2, text);
        if (c->body[0]) {
            snprintf(text, sizeof(text), "%s%s", c->body, c->truncated ? "..." : "");
            // Header and hint share a row. Reserve two gaps and the measured title.
            const int32_t line = lv_font_get_line_height(&font_montserrat_16_cyr);
            const int32_t half = lv_display_get_vertical_resolution(lv_obj_get_display(card)) / 2;
            const int32_t available = half - 2 * (kVerticalPad + kRowGap) - line - title_height;
            const int32_t cap = compact_now ? kCompactLines : 10;
            const int32_t rows = available / line;
            const int32_t fitted = rows < 1 ? 1 : rows > cap ? cap : rows;
            const int32_t height = set_fitted_text(body_label, &font_montserrat_16_cyr, fitted, text);
            if (c->urgency != notice::Urgent && height > kCompactLines * line) {
                compact_at = now + kLongMs;
            }
            lv_obj_remove_flag(body_label, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_label_set_text_static(body_label, "");
            lv_obj_add_flag(body_label, LV_OBJ_FLAG_HIDDEN);
        }
        memset(text, 0, sizeof(text));
    }
    lv_label_set_text(header_label, header_text(c->urgency));
    lv_label_set_text(hint_label, hint_text());
    if (more > 0) {
        lv_label_set_text_fmt(more_label, more_format(), more);
        lv_obj_remove_flag(more_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text_static(more_label, "");
        lv_obj_add_flag(more_label, LV_OBJ_FLAG_HIDDEN);
    }
    memcpy(shown_id, c->id, sizeof(shown_id));
    shown_rev = c->rev;
    snprintf(shown_locale, sizeof(shown_locale), "%s", locale);
    shown_more = more;
    lv_obj_update_layout(card);
    shown_visible = true;
    report_urgent(c->urgency == notice::Urgent);
}

void on_clicked(lv_event_t *) {
    if (!model) return;
    // Display-local dismiss: the gateway is not told (protocol v1).
    if (model->dismiss_current(now_ms())) render();
}

void on_tick(lv_timer_t *) { render(); }

notice::Model *allocate_model() {
#if defined(SIMULATOR)
    return new (std::nothrow) notice::Model();
#else
    void *memory = heap_caps_malloc(sizeof(notice::Model), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return memory ? new (memory) notice::Model() : nullptr;
#endif
}
} // namespace

void ui_notice_create(ui_notice_now_cb_t now, ui_notice_suppress_cb_t suppress,
                      ui_notice_urgent_cb_t urgent) {
    if (card) return;
    model = allocate_model();
    if (!model) return;
    model->clear();
    now_cb = now;
    suppress_cb = suppress;
    urgent_cb = urgent;

    card = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, kCardWidth);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, kTop);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_offset_y(card, 6, 0);
    lv_obj_set_style_pad_left(card, kPad + 2, 0); // + 8 px border
    lv_obj_set_style_pad_right(card, kPad, 0);
    lv_obj_set_style_pad_ver(card, kVerticalPad, 0);
    lv_obj_set_style_pad_row(card, kRowGap, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(card, on_clicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);

    lv_obj_set_style_border_side(card, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_width(card, 8, 0);

    lv_obj_t *top = lv_obj_create(card);
    lv_obj_remove_style_all(top);
    lv_obj_set_width(top, LV_PCT(100));
    lv_obj_set_height(top, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_CLICKABLE);
    header_label = lv_label_create(top);
    label_style(header_label, &font_montserrat_16_cyr);
    more_label = lv_label_create(top);
    label_style(more_label, &font_montserrat_16_cyr);

    title_label = lv_label_create(card);
    label_style(title_label, &font_montserrat_24_cyr);
    lv_obj_set_width(title_label, kTextWidth);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_DOT);

    body_label = lv_label_create(card);
    label_style(body_label, &font_montserrat_16_cyr);
    lv_obj_set_width(body_label, kTextWidth);
    lv_label_set_long_mode(body_label, LV_LABEL_LONG_DOT);

    hint_label = lv_label_create(top);
    label_style(hint_label, &font_montserrat_16_cyr);

    lv_timer_create(on_tick, kTickMs, nullptr);
}

void ui_notice_apply(const notice::List *list) {
    if (!model || !list) return;
    model->replace(*list, now_ms());
    render();
}

void ui_notice_tick(void) { render(); }

bool ui_notice_is_visible(void) { return shown_visible; }

#if defined(SIMULATOR)
const char *ui_notice_sim_title(void) { return title_label ? lv_label_get_text(title_label) : ""; }
const char *ui_notice_sim_body(void) { return body_label ? lv_label_get_text(body_label) : ""; }
const char *ui_notice_sim_header(void) { return header_label ? lv_label_get_text(header_label) : ""; }
const char *ui_notice_sim_hint(void) { return hint_label ? lv_label_get_text(hint_label) : ""; }
const char *ui_notice_sim_more(void) { return more_label ? lv_label_get_text(more_label) : ""; }
lv_obj_t *ui_notice_sim_card(void) { return card; }
uint32_t ui_notice_sim_background(void) {
    lv_color_t c = lv_obj_get_style_bg_color(card, 0);
    return (uint32_t(c.red) << 16) | (uint32_t(c.green) << 8) | c.blue;
}
#endif
