#pragma once
#include <stdint.h>
#include <chrono>
#include <string>

void rtc_init();
// Completed cartridge-domain clocks (4,194,304 Hz), supplied directly
// by the emulator scheduler. No frame cursor or running wall-based ticking.
void rtc_advance_clocks(uint32_t clocks);
// Core batches defer host sampling until a frame, link wait or run exit.
void rtc_advance_clocks(uint32_t clocks, bool defer_stamp);
void rtc_checkpoint();
// Apply the same offline catch-up as file load, from the existing
// timestamp to now. Call only at an idle-pause boundary, never while
// supplying emulated clocks or servicing guest HuC3 commands.
void rtc_catch_up_paused();
// Optional real-time feeder during intentional fast-forward only.
void rtc_set_fast_forward_realtime(bool enabled);
// Settle host time already represented by T-clocks during frame pacing.
// Returns false for a halted RTC (there is no running clock to timestamp).
bool rtc_pacing_complete(std::chrono::steady_clock::time_point deadline);
uint8_t rtc_read(uint8_t reg);
void rtc_write(uint8_t reg, uint8_t value);
void rtc_latch(uint8_t value);
// Persist next to the ROM as <rom filename>.rtc.
bool rtc_load(std::string* errors = nullptr);
bool rtc_save(std::string* errors = nullptr);

// TAMA6 command interface to the shared TC8521 calendar/register bank.
uint8_t rtc_tama_read(uint8_t page, uint8_t reg);
void rtc_tama_write(uint8_t page, uint8_t reg, uint8_t value);
void rtc_tama_set_running(bool running);
void rtc_tama_set_alarm(bool enabled);
uint8_t rtc_tama_read_pair(unsigned reg);
void rtc_tama_write_pair(unsigned reg, uint8_t value);
