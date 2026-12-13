#pragma once
#include <stdint.h>
#include <stdio.h>
#include <time.h>

// Shared device date defaults. The existing network settings byte is reused.
inline bool validSystemDateFormat(uint8_t value) {
  return (value & 0xf0) == 0 && (value & 7) <= 5;
}
inline const char* systemDateFormatName(uint8_t value) {
  const char* names[] = {"short", "weekday", "long", "written", "numeric", "iso"};
  return names[validSystemDateFormat(value) ? value & 7 : 0];
}
inline void formatSystemDate(char* out, size_t cap, const tm& date, uint8_t value) {
  const unsigned day = date.tm_mday;
  const char* suffix = "";
  if (validSystemDateFormat(value) && (value & 8))
    suffix = day % 100 >= 11 && day % 100 <= 13 ? "th" :
        day % 10 == 1 ? "st" : day % 10 == 2 ? "nd" : day % 10 == 3 ? "rd" : "th";
  const char* months[] = {"January","February","March","April","May","June","July","August","September","October","November","December"};
  const char* days[] = {"Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"};
  if (date.tm_mon < 0 || date.tm_mon > 11 || date.tm_wday < 0 || date.tm_wday > 6 || day < 1 || day > 31) {
    if (cap) out[0] = 0;
    return;
  }
  const char* month = months[date.tm_mon];
  const char* weekday = days[date.tm_wday];
  const int year = date.tm_year + 1900;
  switch (validSystemDateFormat(value) ? value & 7 : 0) {
    case 1: snprintf(out, cap, "%s, %u%s %s", weekday, day, suffix, month); break;
    case 2: snprintf(out, cap, "%s, %u%s %s %d", weekday, day, suffix, month, year); break;
    case 3: snprintf(out, cap, "%u%s %s %d", day, suffix, month, year); break;
    case 4: snprintf(out, cap, "%02u/%02d/%04d", day, date.tm_mon + 1, year); break;
    case 5: snprintf(out, cap, "%04d-%02d-%02u", year, date.tm_mon + 1, day); break;
    default: snprintf(out, cap, "%.3s, %u%s %.3s", weekday, day, suffix, month); break;
  }
}
