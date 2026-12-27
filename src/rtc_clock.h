#pragma once
#include <stdint.h>

// Ask the RTC service to settle to the current emulated frame-clock position.
// Returns the existing cartridge master timestamp for mapper MCU/buzzer scheduling. RTC
// divider state and host time are owned exclusively by rtc.cpp.
uint64_t rtc_synchronize_cartridge();


// Calendar output (minute-of-day and day count), distinct from host time.
// The RTC remains the sole owner of the counters.
struct rtc_calendar
{
    uint16_t minutes;
    uint16_t days;
};
