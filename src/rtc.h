#pragma once
#include <stdint.h>

// One RTC for the currently loaded cartridge.
void rtc_init();
void rtc_update();
uint8_t rtc_read(uint8_t reg);
void rtc_write(uint8_t reg, uint8_t value);
void rtc_latch(uint8_t value);
// Pass a separate RTC filename, not the SRAM filename.
bool rtc_load();
bool rtc_save();