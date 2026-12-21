#pragma once
#include <stdint.h>
#include <chrono>

void rtc_init();
// Borrow the core's existing frame clock counter for demand-driven updates.
// The counter must remain valid until rtc_init() or a new binding.
void rtc_bind_frame_clock(uint32_t& counter);
// Settle clocks immediately before the core subtracts a frame period.
void rtc_frame_boundary(uint32_t frame_clocks);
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