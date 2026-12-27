#pragma once
#include <stdint.h>

// Calendar output (minute-of-day and day count), distinct from host time.
// The RTC remains the sole owner of the counters.
struct rtc_calendar
{
    uint16_t minutes;
    uint16_t days;
};
