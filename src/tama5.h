#pragma once
#include <stdint.h>

constexpr unsigned tama5_ram_size = 32;
constexpr uint8_t tama5_register_window = 0xFA;

void tama5_reset();
uint8_t tama5_rom_bank();
uint8_t tama5_read_register(uint16_t addr);
// Returns true only when a ROM bank latch changes.
bool tama5_write_register(uint16_t addr, uint8_t value);
class state_archive;
void tama5_state_fields(state_archive&);

// RTC carry notification; no MCU timebase or scheduler.
void tama5_rtc_carry(bool hour);
void tama5_rtc_cache_state(state_archive&, bool restore_rtc);
