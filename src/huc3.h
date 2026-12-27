#pragma once
#include <stdint.h>
#include "mbc_common.h"
#include "rtc_clock.h"

constexpr uint8_t huc3_register_window = 0xFD;
constexpr uint32_t huc3_master_frequency = 8388608;
constexpr uint32_t huc3_minute_ticks = huc3_master_frequency * 60u;

// A nominal four crystal-period service interval plus oscillator alignment.
// Actual MCU firmware service time is variable and has not been measured.
constexpr uint32_t huc3_crystal_period = 256;
constexpr uint32_t huc3_command_service_ticks = 4 * huc3_crystal_period;

enum class huc3_mapping_change : uint8_t { none, rom, external };
void huc3_reset();
uint8_t huc3_rom_bank();
uint8_t huc3_ram_bank();
uint8_t huc3_mode();
huc3_mapping_change huc3_write_control(uint16_t addr, uint8_t value);
uint8_t huc3_read_register();
void huc3_write_register(uint8_t value);

// MCU event interface for the RTC driver. Deadlines and outputs are
// expressed solely in emulated cartridge master periods.
bool huc3_next_command_deadline(uint64_t& deadline);
// An accepted MCU time-setting command returns a guest calendar write.
bool huc3_service_command(uint64_t at, const rtc_calendar& current, rtc_calendar& write);
void huc3_cancel_pending_command();

// MCU alarm metadata is queried by the RTC when delivering elapsed minutes.
// The RTC owns the calendar and advances to the indicated event.
struct huc3_alarm_event
{
    uint64_t minutes_until;
    uint8_t address;
};
huc3_alarm_event huc3_next_alarm(bool powered, const rtc_calendar& current);
void huc3_trigger_alarm(uint8_t address, uint64_t at, bool powered, const rtc_calendar& current);

// MCU-owned persistent data. Positions 10-15 are reserved (not stored
// live counters); rtc.cpp populates those slots in the legacy disk format.
struct huc3_persistent_state
{
    uint8_t io[256];
    uint8_t index;
    uint8_t response;
};
huc3_persistent_state huc3_capture_persistent_state();
bool huc3_restore_persistent_state(const huc3_persistent_state& snapshot);

// Independent cartridge speaker mixed only into host output PCM.
bool huc3_mix_audio(const float* pcm, float* mixed, unsigned frames, unsigned rate);
