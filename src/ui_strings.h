#pragma once

#include <stddef.h>

// UI copy catalog. Content supplied by Bridge (names, events, tasks and news)
// is deliberately not passed through this catalog.
void ui_strings_set_locale(const char *locale);
const char *ui_strings_locale(void);
const char *ui_text(const char *russian);
const char *ui_day_name(int weekday_monday_first);
const char *ui_month_name(int month_zero_based);
const char *ui_month_name_full(int month_zero_based);
const char *ui_day_name_full(int weekday_monday_first);
// Writes a localized "day month" date: "7 декабря", "December 7", "7. decembar".
void ui_format_day_month(char *buf, size_t size, int month_zero_based, int day);
// Same lookups for an explicit locale ("ru", "en", "sr-Latn"; anything else is
// Russian), for screens whose locale comes from Bridge context (photo frame).
const char *ui_text_in(const char *locale, const char *russian);
const char *ui_month_name_full_in(const char *locale, int month_zero_based);
void ui_format_day_month_in(const char *locale, char *buf, size_t size, int month_zero_based, int day);
