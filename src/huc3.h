#pragma once
#include <stdint.h>
#include <chrono>
#include "mbc_common.h"

constexpr uint8_t huc3_register_window = 0xFD;
constexpr uint32_t huc3_master_frequency = 8388608;
constexpr uint32_t huc3_minute_ticks = huc3_master_frequency * 60u;

// A nominal four crystal-period service interval plus oscillator alignment.
// Actual MCU firmware service time is variable and has not been measured.
constexpr uint32_t huc3_crystal_period = 256;
constexpr uint32_t huc3_command_service_ticks = 4 * huc3_crystal_period;

enum class huc3_mapping_change : uint8_t { none, rom, external };
void huc3_reset();
void huc3_start_clock();
uint8_t huc3_rom_bank();
uint8_t huc3_ram_bank();
uint8_t huc3_mode();
huc3_mapping_change huc3_write_control(uint16_t addr, uint8_t value);
uint8_t huc3_read_register();
void huc3_write_register(uint8_t value);

// RTC and MCU are lazily settled in cartridge master-clock coordinates.
void huc3_checkpoint();
void huc3_pacing_complete(std::chrono::steady_clock::time_point deadline);
bool huc3_rtc_load();
bool huc3_rtc_save();
