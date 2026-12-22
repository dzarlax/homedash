#pragma once

// Voice-gateway notice card: a silent, short-lived card on lv_layer_top(), so
// it stays above every page and photo mode. All functions need the LVGL lock.

#include "lvgl.h"
#include "notice_model.h"
#include <stdbool.h>
#include <stdint.h>

typedef uint64_t (*ui_notice_now_cb_t)(void);
// True while another overlay (voice, pairing) owns the screen; the card hides.
typedef bool (*ui_notice_suppress_cb_t)(void);
// Called when the visible card's urgency state changes (true: urgent card shown).
typedef void (*ui_notice_urgent_cb_t)(bool urgent_visible);

void ui_notice_create(ui_notice_now_cb_t now, ui_notice_suppress_cb_t suppress,
                      ui_notice_urgent_cb_t urgent);
// Copies the list; the caller keeps ownership.
void ui_notice_apply(const notice::List *list);
// Re-evaluates expiry, suppression and locale; also runs from a 1 s timer.
void ui_notice_tick(void);
bool ui_notice_is_visible(void);
// True when the visible card covers this screen point.
bool ui_notice_contains(int x, int y);

#if defined(SIMULATOR)
const char *ui_notice_sim_title(void);
const char *ui_notice_sim_body(void);
const char *ui_notice_sim_header(void);
const char *ui_notice_sim_hint(void);
const char *ui_notice_sim_more(void);
lv_obj_t *ui_notice_sim_card(void);
uint32_t ui_notice_sim_background(void);
#endif
