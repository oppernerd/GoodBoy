#pragma once
#include <stdint.h>
#include <chrono>

// One RTC for the currently loaded cartridge.
// GOODBOY_RTC_MODE=emulated selects emulated time; default is monotonic.
void rtc_init();
void rtc_update();
// Supply elapsed DMG T-clocks (including HALT/STOP); no-op in monotonic mode.
void rtc_advance_clocks(uint32_t clocks);
// Core batches defer host sampling until a frame, link wait or run exit.
void rtc_advance_clocks(uint32_t clocks, bool defer_stamp);
void rtc_checkpoint();
// Settle host time already represented by T-clocks during frame pacing.
void rtc_pacing_complete(std::chrono::steady_clock::time_point deadline);
uint8_t rtc_read(uint8_t reg);
void rtc_write(uint8_t reg, uint8_t value);
void rtc_latch(uint8_t value);
// Pass a separate RTC filename, not the SRAM filename.
bool rtc_load();
bool rtc_save();