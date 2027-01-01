#pragma once

#include <stdint.h>

// MBC7's 93LC56 is organized as 128 16-bit words. Store each word little
// endian in the existing cartridge persistence buffer, independently of
// the MSB-first order of bits on the EEPROM pins.
constexpr unsigned mbc7_eeprom_size = 256;
constexpr uint8_t mbc7_register_window = 0xFF;

// All state is owned by the emulation worker. An input source supplies
// acceleration in cartridge-axis g units; the ROM controls the latch.
void mbc7_reset(uint8_t* eeprom);
void mbc7_detach();
void mbc7_set_acceleration(float x_g, float y_g);

// Exact encoded source sample, before the cartridge-controlled latch.
struct mbc7_motion_sample
{
	uint16_t x, y;
	bool operator==(const mbc7_motion_sample&) const = default;
};
mbc7_motion_sample mbc7_get_motion_sample();
void mbc7_set_motion_sample(mbc7_motion_sample sample);

// Borrow the existing frame-clock counter for physical DMG. Physical CGB
// uses its already-maintained master oscillator coordinate instead.
void mbc7_bind_frame_clock(const uint32_t& frame_clock);
void mbc7_frame_boundary(uint32_t frame_clocks);
void mbc7_synchronize();

enum class mbc7_mapping_change : uint8_t { none, rom, registers };
mbc7_mapping_change mbc7_write_control(uint16_t addr, uint8_t value);
uint8_t mbc7_rom_bank();
bool mbc7_registers_enabled();
uint8_t mbc7_read_register(uint16_t addr);
void mbc7_write_register(uint16_t addr, uint8_t value);
