#include "gb_camera.h"
#include "cgb_clock.h"
#include "hardware_model.h"
#include "save_state.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

namespace
{
	constexpr unsigned image_bytes = gb_camera_width * gb_camera_height / 4;
	constexpr uint32_t max_capture_clocks = 4 * (32446 + 512 + 16 * 65535);
	constexpr unsigned image_offset = 0x100;
	constexpr unsigned pixel_clocks = 8; // two cartridge PHI periods per pixel
	constexpr unsigned pixels = gb_camera_width * gb_camera_height;
	std::atomic<std::shared_ptr<const gb_camera_image>> source;
	// Serialize frontend source selection with worker movie ownership.
	// The exposure path still reads the same immutable source pointer.
	std::mutex source_mutex;
	bool source_live = false, source_locked = false;
	std::shared_ptr<const gb_camera_image> source_before_movie;
	uint8_t* ram = nullptr;
	const uint32_t* frame_clock = nullptr;
	uint64_t frame_base = 0, last_clock = 0;
	struct capture_state
	{
		std::array<uint8_t, 0x36> registers{};
		std::array<uint8_t, image_bytes> tiles{};
		uint32_t remaining = 0, read_tail = 0, written = 0;
		bool running = false;
	} capture;

	uint64_t now()
	{
		return hardware_is_cgb() ? cgb_clock.cpu_edges :
			frame_base + (frame_clock ? *frame_clock : 0);
	}

	const auto& test_card()
	{
		static const auto image = [] {
			auto out = std::make_shared<gb_camera_image>();
			for (unsigned y = 0; y < gb_camera_height; ++y)
				for (unsigned x = 0; x < gb_camera_width; ++x)
				{
					const int dx = int(x) - 64, dy = int(y) - 56;
					const bool ring = dx * dx + dy * dy < 29 * 29 && dx * dx + dy * dy > 23 * 23;
					(*out)[y * gb_camera_width + x] = ring ? 30 :
						uint8_t(y < 80 ? (x * 255 / 127) : ((x / 8 + y / 8) & 1) ? 224 : 32);
				}
			return out;
		}();
		return image;
	}

	// Host images are already exposed and gain-corrected. Approximate
	// the sensor's voltage range and edge operators in fixed-point, then
	// apply the guest's exact threshold matrix and 2bpp tile layout.
	void expose(const gb_camera_image& image)
	{
		const auto& r = capture.registers;
		const unsigned exposure = unsigned(r[2]) * 256 + r[3];
		// The sensor receives PHI/2. At CGB double speed an exposure step
		// is half as long in real time; twice the register value gives
		// the same optical exposure (Pan Docs, Game Boy Camera Timings).
		// Sample the existing clock domain at capture start, like the image.
		const int exposure_scale = hardware_is_cgb() && cgb_clock.double_speed ? 0x600 : 0x300;
		const bool invert = (r[4] & 8) != 0;
		const bool exclusive = (r[1] & 0x80) != 0;
		const unsigned axes = (r[1] >> 5) & 3;
		const bool extract = (r[4] & 0x80) != 0;
		constexpr int edge_ratios[] = {2, 3, 4, 5, 8, 12, 16, 20};
		const int edge = edge_ratios[(r[4] >> 4) & 7];
		// M64282FP (May 1998), sections 11.6.7 and 11.6.9. The 5-bit
		// G field selects a voltage gain in dB; G4 adds 6 dB. Host
		// luminance is already normalized, so retain the existing
		// response at 14 dB (G=0) and apply only the relative gain.
		// Q12 = round(4096 * 10^((gain_dB - 14) / 20)). Fixed-point
		// constants avoid host-dependent floating-point rounding in movies.
		constexpr int gain_q12[] = {
			4096, 4868, 5786, 6876, 8173, 9713, 11544, 13720,
			16306, 23034, 32536, 45958, 64917, 91698, 153943, 307157,
			8173, 9713, 11544, 13720, 16306, 19380, 23034, 27375,
			32536, 45958, 64917, 91698, 129527, 182962, 307157, 612858
		};
		const int gain = gain_q12[r[1] & 31];
		// O is sign/magnitude (O5=1 positive), at nominal 32 mV per
		// step. Map that relative level shift to the documented nominal
		// 2 V peak-to-peak sensor range. Absolute Vref and zero-point
		// calibration (Z) are still not modeled; this is not calibrated ADC data.
		const int magnitude = (r[5] & 31) * 32 * 255 / 2000;
		const int offset = (r[5] & 32) ? magnitude : -magnitude;
		std::array<int, pixels> sensor{};
		for (unsigned i = 0; i < pixels; ++i)
		{
			// A nominal indoor exposure of 0x0300; voltage swing
			// is deliberately compressed around the ADC midpoint.
			int v = std::clamp(128 + (int(image[i]) * int(exposure) / exposure_scale - 128) / 8, 0, 255);
			sensor[i] = (invert ? 255 - v : v) - 128;
		}
		auto sample = [&](int x, int y) {
			return sensor[unsigned(std::clamp(y, 0, int(gb_camera_height) - 1)) * gb_camera_width +
				unsigned(std::clamp(x, 0, int(gb_camera_width) - 1))];
		};
		auto enhanced = [&](int x, int y) {
			const int center = sample(x, y);
			int difference = 0;
			if (axes & 1) difference += 2 * center - sample(x - 1, y) - sample(x + 1, y);
			if (axes & 2) difference += 2 * center - sample(x, y - 1) - sample(x, y + 1);
			if (!axes && exclusive) difference = 2 * center - sample(x, y - 1) - sample(x, y + 1);
			return std::clamp((extract ? 0 : center) + difference * edge / 4, -128, 127);
		};
		capture.tiles.fill(0);
		for (unsigned y = 0; y < gb_camera_height; ++y)
			for (unsigned x = 0; x < gb_camera_width; ++x)
			{
				int v = enhanced(int(x), int(y));
				if (!exclusive)
				{
					const unsigned filter = (r[0] >> 1) & 3;
					if (filter == 0) v = -v;
					else if (filter >= 2) v -= enhanced(int(x), int(y) + 1);
				}
				// The sensor orders edge/filter, gain, then output level.
				// Do not clip the amplified value before the level shift;
				// the offset may bring it back into the ADC's range.
				v = std::clamp(v * gain / 4096 + 128 + offset, 0, 255);
				const unsigned threshold = 6 + 3 * ((y & 3) * 4 + (x & 3));
				const unsigned shade = v < r[threshold] ? 3 : v < r[threshold + 1] ? 2 :
					v < r[threshold + 2] ? 1 : 0;
				const unsigned index = ((y / 8) * 16 + x / 8) * 16 + (y & 7) * 2;
				const uint8_t bit = uint8_t(0x80 >> (x & 7));
				if (shade & 1) capture.tiles[index] |= bit;
				if (shade & 2) capture.tiles[index + 1] |= bit;
			}
	}

	// The sensor transfers pixels progressively. This matters when guest
	// code stops the capture and accesses SRAM before resuming it.
	void transfer()
	{
		const uint32_t left = capture.remaining > capture.read_tail ?
			capture.remaining - capture.read_tail : 0;
		const unsigned due = pixels - (std::min)(pixels, (left + pixel_clocks - 1) / pixel_clocks);
		if (due == pixels && capture.written == 0)
		{
			std::copy(capture.tiles.begin(), capture.tiles.end(), ram + image_offset);
			capture.written = pixels;
			return;
		}
		for (; capture.written < due; ++capture.written)
		{
			const unsigned x = capture.written % gb_camera_width, y = capture.written / gb_camera_width;
			const unsigned i = ((y / 8) * 16 + x / 8) * 16 + (y & 7) * 2;
			const uint8_t mask = uint8_t(0x80 >> (x & 7));
			for (unsigned plane = 0; plane < 2; ++plane)
			{
				auto& dest = ram[image_offset + i + plane];
				dest = uint8_t((dest & ~mask) | (capture.tiles[i + plane] & mask));
			}
		}
	}
}

std::shared_ptr<const gb_camera_image> gb_camera_source()
{
	auto image = source.load();
	return image ? image : test_card();
}

bool gb_camera_set_source(std::shared_ptr<const gb_camera_image> image, bool live)
{
	std::lock_guard lock(source_mutex);
	if (source_locked) return false;
	source_live = live;
	source.store(std::move(image));
	return true;
}

bool gb_camera_source_is_live()
{
	std::lock_guard lock(source_mutex);
	return source_live;
}

bool gb_camera_movie_source_locked()
{
	std::lock_guard lock(source_mutex);
	return source_locked;
}

bool gb_camera_lock_movie_source(std::shared_ptr<const gb_camera_image>& image)
{
	std::lock_guard lock(source_mutex);
	if (source_live || source_locked) return false;
	auto previous = source.load();
	if (!image)
		image = std::make_shared<const gb_camera_image>(*(previous ? previous : test_card()));
	source_before_movie = std::move(previous);
	source.store(image);
	source_locked = true;
	return true;
}

void gb_camera_unlock_movie_source()
{
	std::lock_guard lock(source_mutex);
	if (!source_locked) return;
	source.store(std::move(source_before_movie));
	source_locked = false;
}

void gb_camera_reset(uint8_t* sram)
{
	capture = {};
	ram = sram;
	frame_clock = nullptr;
	frame_base = 0;
	last_clock = now();
}

void gb_camera_detach() { gb_camera_reset(nullptr); }
void gb_camera_bind_frame_clock(const uint32_t& clock) { frame_clock = &clock; last_clock = now(); }
void gb_camera_frame_boundary(uint32_t clocks)
{
	gb_camera_synchronize();
	frame_base += clocks;
}

void gb_camera_synchronize()
{
	if (!ram || !capture.running) return;
	const auto current = now();
	const auto elapsed = current - last_clock;
	last_clock = current;
	capture.remaining -= uint32_t((std::min)(elapsed, uint64_t(capture.remaining)));
	transfer();
	if (!capture.remaining)
	{
		capture.running = false;
		capture.read_tail = capture.written = 0;
		capture.tiles.fill(0);
	}
}

bool gb_camera_busy() { return capture.running; }

uint8_t gb_camera_read_register(uint16_t address)
{
	gb_camera_synchronize();
	return (address & 0x7F) == 0 ? uint8_t((capture.registers[0] & 6) | unsigned(capture.running)) : 0;
}

void gb_camera_write_register(uint16_t address, uint8_t value)
{
	gb_camera_synchronize();
	const unsigned reg = address & 0x7F;
	if (reg >= capture.registers.size()) return;
	capture.registers[reg] = reg == 0 ? uint8_t(value & 6) : value;
	if (reg != 0) return;
	if (!(value & 1)) { capture.running = false; return; }
	if (!ram || capture.running) return;
	if (!capture.remaining)
	{
		const bool n = (capture.registers[1] & 0x80) != 0;
		const unsigned exposure = unsigned(capture.registers[2]) * 256 + capture.registers[3];
		capture.remaining = 4 * (32446 + (n ? 0 : 512) + 16 * exposure);
		// 126 or 128 sensor rows, with the central 112 retained.
		capture.read_tail = 24 + (n ? 6 : 8) * gb_camera_width * pixel_clocks;
		capture.written = 0;
		expose(*gb_camera_source());
	}
	capture.running = true;
	last_clock = now();
}

uint8_t gb_camera_read_ram(const uint8_t* cell)
{
	gb_camera_synchronize();
	return capture.running ? 0 : *cell;
}

void gb_camera_write_ram(uint8_t* cell, uint8_t value)
{
	gb_camera_synchronize();
	if (!capture.running && cell) *cell = value;
}

void gb_camera_state_fields(state_archive& ar)
{
	if (ar.saving()) gb_camera_synchronize();
	ar.ram(capture.registers.data(), capture.registers.size());
	ar.bounded(capture.remaining, max_capture_clocks);
	ar.bounded(capture.read_tail, uint32_t(24 + 8 * gb_camera_width * pixel_clocks));
	ar.bounded(capture.written, uint32_t(pixels));
	ar(capture.running);
	ar.ram(capture.tiles.data(), capture.tiles.size());
	if (ar.loading()) last_clock = now();
}
