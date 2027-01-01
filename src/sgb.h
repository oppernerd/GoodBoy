#pragma once
#include <array>
#include <cstdint>
#include <vector>

class state_archive;

// SGB2's host-side command receiver/display. All mutable state belongs to
// the emulation thread. The GB's CPU, PPU and APU still run at DMG speed.
namespace sgb
{
	inline constexpr unsigned width = 256, height = 224;
	inline constexpr unsigned lcd_x = 48, lcd_y = 40;
	void reset(bool commands_enabled);
	void write_joyp(uint8_t select);
	uint8_t read_joyp(uint8_t value);
	unsigned player();
	// The incoming image is the unmasked, final DMG shade stream, not VRAM.
	void frame(const uint8_t* shades, bool blank);
	void compose(std::vector<uint16_t>& output);
	void state(state_archive& ar, std::vector<uint16_t>* preview = nullptr);
}
