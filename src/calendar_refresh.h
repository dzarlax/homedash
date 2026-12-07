#pragma once
#include <stdint.h>

// Packed calendar date (YYYYMMDD); 0 means "no date selected".
inline int32_t calendar_pack_date(int y, int m, int d) { return y * 10000 + m * 100 + d; }

// Retry policy for the calendar day. Touched only by the network task.
struct calendar_refresh_t {
 static constexpr int64_t kRefreshMs = 120000;   // after a complete reply
 static constexpr int64_t kRetryMs = 30000;      // after a failure, when events are on screen
 static constexpr int64_t kFastRetryMs = 5000;   // after a failure, while the day has no events yet
 static constexpr int kFastRetries = 3;

 int year=0, month=0, day=0;
 int64_t completed_ms=0;
 bool attempted=false, failed=false, has_data=false;
 int failures=0; // consecutive failures for this date

 void complete(int y,int m,int d,int64_t now,bool error,bool data_for_date=false) {
  const bool same = attempted && y==year && m==month && d==day;
  failures = error ? (same ? failures + 1 : 1) : 0;
  year=y;month=m;day=d;completed_ms=now;attempted=true;failed=error;has_data=data_for_date;
 }
 int64_t interval_ms() const {
  if (!failed) return kRefreshMs;
  return (!has_data && failures <= kFastRetries) ? kFastRetryMs : kRetryMs;
 }
 bool due(int64_t now) const {return attempted && now>=completed_ms && now-completed_ms >= interval_ms();}

 // Which date to fetch now, if any. The date the UI selected wins over the
 // last fetched one, so a lost or superseded request cannot pin the refresh
 // to a date nobody is looking at.
 bool next(int64_t now, int32_t selected, int &y, int &m, int &d) const {
  if (selected > 0) {
   const int sy = selected / 10000, sm = selected / 100 % 100, sd = selected % 100;
   if (!attempted || sy != year || sm != month || sd != day) { y=sy; m=sm; d=sd; return true; }
  }
  if (!due(now)) return false;
  y=year; m=month; d=day;
  return true;
 }
};
