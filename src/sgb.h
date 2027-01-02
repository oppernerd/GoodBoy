#pragma once
#include <array>
#include <cstdint>
#include <vector>

class state_archive;

// SGB1/SGB2 command receiver and display. All mutable state belongs to
// the emulation thread; the GB hardware keeps its model-specific cadence.
namespace sgb
{
	inline constexpr unsigned width = 256, height = 224;
	inline constexpr unsigned lcd_x = 48, lcd_y = 40;
	void reset(bool commands_enabled);
	void write_joyp(uint8_t select);
	uint8_t read_joyp(uint8_t value);
	unsigned player();
	// The incoming image is the unmasked, final DMG shade stream, not VRAM.
	// startup_frame identifies the real LCD-on blank frame, not host refresh.
	void frame(const uint8_t* shades, bool blank, bool startup_frame = false);
	void compose(std::vector<uint16_t>& output);
	void state(state_archive& ar, std::vector<uint16_t>* preview = nullptr);
}
