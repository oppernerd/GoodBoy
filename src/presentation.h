#pragma once
#include "ppu.h"
#include <SDL3/SDL.h>
#include <array>
#include <vector>
#include <mutex>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <utility>

// One producer (emulation thread), one consumer (SDL main thread).
// Each owns a private slot. Only the pending index changes under the
// mutex. Never hold that mutex during pixel drawing, copying or SDL calls.
// Publishing replaces an unconsumed frame rather than blocking emulation.
template<typename Frame>
class presentation_mailbox
{
public:
	Frame& write() { return slots_[write_]; }

	void publish()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		std::swap(write_, pending_);
		pending_valid_ = true;
	}

	// Only the presentation thread may retain the returned reference,
	// until its next consume. An expose can redraw the last snapshot.
	const Frame* consume(bool redraw = false)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (pending_valid_)
		{
			std::swap(read_, pending_);
			pending_valid_ = false;
			read_valid_ = true;
			return &slots_[read_];
		}
		return redraw && read_valid_ ? &slots_[read_] : nullptr;
	}

	// Used only when capturing a save state, never on a frame hot path.
	void copy_latest(Frame& snapshot)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (pending_valid_) snapshot = slots_[pending_];
		else if (read_valid_) snapshot = slots_[read_];
		else snapshot = Frame{};
	}

private:
	std::mutex mutex_;
	Frame slots_[3]{};
	unsigned write_ = 0, pending_ = 1, read_ = 2;
	bool pending_valid_ = false, read_valid_ = false;
};

struct lcd_presentation_frame
{
	bool blank = true;
	bool cgb_color = false;
	std::array<uint8_t, LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT> pixels{};
	std::array<uint16_t, LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT> colors{};
	// Only allocated for SGB2. The host composites this independent
	// RGB555 raster; the original LCD stays 160 x 144.
	std::vector<uint16_t> sgb_colors;
};

inline presentation_mailbox<lcd_presentation_frame>& lcd_presentation()
{
	static presentation_mailbox<lcd_presentation_frame> frames;
	return frames;
}

struct debug_presentation_frame
{
	struct label
	{
		float x, y;
		SDL_Color color;
		char text[256];
	};

	// Preserve the original RGBA8888 byte order. The worker draws into
	// ordinary CPU memory; SDL owns all texture uploads and text drawing.
	unsigned width = 0, height = 0;
	SDL_Color background{};
	SDL_Color color{};
	std::vector<uint8_t> pixels;
	std::vector<label> labels;

	void begin(unsigned w, unsigned h, SDL_Color bg, bool opaque = false)
	{
		width = w;
		height = h;
		background = bg;
		color = {255, 255, 255, 255};
		pixels.resize(w * h * 4);
		if (opaque)
		{
			const uint32_t packed = (uint32_t(bg.r) << 24) | (uint32_t(bg.g) << 16) |
				(uint32_t(bg.b) << 8) | bg.a;
			for (size_t i = 0; i < pixels.size(); i += sizeof(packed))
				std::memcpy(pixels.data() + i, &packed, sizeof(packed));
		}
		else
			std::fill(pixels.begin(), pixels.end(), uint8_t(0));
		labels.clear();
	}

	void set_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
	{
		color = {r, g, b, a};
	}

	template<typename... Args>
	void text(float x, float y, const char* format, Args... args)
	{
		label value{};
		value.x = x;
		value.y = y;
		value.color = color;
		// With no formatting arguments, the caller supplied an unformatted label.
		// Copy it as text rather than interpreting any percent sequences.
		if constexpr (sizeof...(Args) == 0)
			std::snprintf(value.text, sizeof(value.text), "%s", format);
		else
			std::snprintf(value.text, sizeof(value.text), format, args...);
		labels.push_back(value);
	}
};

inline presentation_mailbox<debug_presentation_frame>& apu_debug_presentation()
{
	static presentation_mailbox<debug_presentation_frame> frames;
	return frames;
}


// Bank 0 is in the normal diagnostic bitmap. Bank 1 is a separate,
// compact atlas from the same worker snapshot. Switching it on the SDL
// thread needs neither a new capture nor guest clocks (even while paused).
struct ppu_debug_presentation_frame : debug_presentation_frame
{
	static constexpr unsigned atlas_x = 256, atlas_y = 0;
	static constexpr unsigned atlas_width = 256, atlas_height = 96;
	static constexpr size_t atlas_bytes = atlas_width * atlas_height * 4;
	std::vector<uint8_t> bank1_tiles;

	void begin(unsigned w, unsigned h, SDL_Color bg, bool opaque = false, bool cgb = false)
	{
		debug_presentation_frame::begin(w, h, bg, opaque);
		if (cgb)
			bank1_tiles.resize(atlas_bytes);
		else
			bank1_tiles.clear();
	}

	bool has_bank1() const
	{
		return width >= atlas_x + atlas_width && height >= atlas_y + atlas_height &&
			bank1_tiles.size() == atlas_bytes;
	}
};

// Independent mailbox from the runtime APU viewer.
inline presentation_mailbox<ppu_debug_presentation_frame>& ppu_debug_presentation()
{
	static presentation_mailbox<ppu_debug_presentation_frame> frames;
	return frames;
}
