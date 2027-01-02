#include "sgb.h"
#include "save_state.h"
#include <algorithm>
#include <cstddef>

namespace sgb
{
namespace
{
	constexpr unsigned columns = 20, rows = 18, lcd_width = 160, lcd_height = 144;
	constexpr unsigned packet_bytes = 16, transfer_bytes = 4096;
	// The software hold interval is not the capture latency. Skip the
	// command frame, then capture the next complete LCD raster so another
	// transfer cannot replace a source already presented by the PPU.
	constexpr uint8_t transfer_frames = 1;
	// Before the capture correction, pending states could store 0..5.
	// Keep that wire range and honor their remaining wait on restore.
	constexpr uint8_t legacy_transfer_wait_max = 5;
	enum class receiver : uint8_t { idle, start, bit, release };
	enum class transfer : uint8_t { none, palettes, attributes, characters, picture };

	struct device
	{
		bool enabled = false;
		receiver rx = receiver::idle;
		uint8_t select = 0, bit_value = 0, packet_count = 0, expected_packets = 0;
		uint16_t bit_count = 0;
		std::array<uint8_t, 7 * packet_bytes> command{};
		uint8_t players = 1, active_player = 0;
		std::array<std::array<uint16_t, 4>, 4> palettes{};
		std::array<uint8_t, columns * rows> attributes{};
		std::array<uint8_t, transfer_bytes> palette_ram{}, attribute_ram{};
		std::array<uint8_t, 2 * transfer_bytes> characters{};
		std::array<uint8_t, 0x800> tilemap{};
		std::array<uint16_t, 64> border_palettes{};
		bool border = false;
		uint8_t mask = 0;
		transfer pending = transfer::none;
		uint8_t transfer_bank = 0, transfer_wait = 0;
		// ICD display memory is hardware state: freeze and LCD-off
		// retain this image; the other masks only blank the output.
		std::array<uint8_t, lcd_width * lcd_height> screen{};
	};
	device d;

	uint16_t word(const uint8_t* bytes)
	{
		return uint16_t(bytes[0] | (uint16_t(bytes[1]) << 8));
	}
	uint16_t color(const uint8_t* bytes) { return word(bytes) & 0x7fff; }
	void common_color(uint16_t value)
	{
		for (auto& palette : d.palettes) palette[0] = value;
	}

	void attribute_file(unsigned index)
	{
		if (index >= 45) return;
		for (unsigned i = 0; i < d.attributes.size(); ++i)
			d.attributes[i] = (d.attribute_ram[index * 90 + i / 4] >> (6 - 2 * (i & 3))) & 3;
	}

	void begin_transfer(transfer type, uint8_t bank = 0)
	{
		d.pending = type;
		d.transfer_bank = bank;
		// Discard the frame containing the packet. Capture the next
		// complete raster, not a later frame after the source may change.
		d.transfer_wait = transfer_frames;
	}

	void execute()
	{
		const auto* p = d.command.data();
		const unsigned size = unsigned(d.expected_packets) * packet_bytes;
		const unsigned cmd = p[0] >> 3;
		if (cmd <= 3)
		{
			constexpr unsigned pairs[4][2] = {{0,1},{2,3},{0,3},{1,2}};
			common_color(color(p + 1));
			for (unsigned i = 1; i < 4; ++i)
			{
				d.palettes[pairs[cmd][0]][i] = color(p + 1 + 2 * i);
				d.palettes[pairs[cmd][1]][i] = color(p + 7 + 2 * i);
			}
			return;
		}
		switch (cmd)
		{
		case 0x04: // ATTR_BLK
			for (unsigned i = 0; i < p[1] && 2 + (i + 1) * 6 <= size; ++i)
			{
				const auto* b = p + 2 + i * 6;
				const unsigned flags = b[0] & 7;
				if (b[2] > b[4] || b[3] > b[5]) continue;
				for (unsigned y = 0; y < rows; ++y)
					for (unsigned x = 0; x < columns; ++x)
					{
						const bool outside = x < b[2] || x > b[4] || y < b[3] || y > b[5];
						const bool edge = !outside && (x == b[2] || x == b[4] || y == b[3] || y == b[5]);
						auto& a = d.attributes[y * columns + x];
						if (outside) { if (flags & 4) a = (b[1] >> 4) & 3; }
						else if (edge)
						{
							if (flags & 2) a = (b[1] >> 2) & 3;
							else if (flags == 1) a = b[1] & 3;
							else if (flags == 4) a = (b[1] >> 4) & 3;
						}
						else if (flags & 1) a = b[1] & 3;
					}
			}
			break;
		case 0x05: // ATTR_LIN
			for (unsigned i = 0; i < p[1] && i + 2 < size; ++i)
			{
				const unsigned line = p[i + 2] & 31, pal = (p[i + 2] >> 5) & 3;
				for (unsigned y = 0; y < rows; ++y)
					for (unsigned x = 0; x < columns; ++x)
						if (((p[i+2] & 0x80) ? y : x) == line)
							d.attributes[y * columns + x] = uint8_t(pal);
			}
			break;
		case 0x06: // ATTR_DIV
			for (unsigned y = 0; y < rows; ++y)
				for (unsigned x = 0; x < columns; ++x)
				{
					const unsigned pos = (p[1] & 0x40) ? y : x;
					const unsigned shift = pos < p[2] ? 2 : pos == p[2] ? 4 : 0;
					d.attributes[y * columns + x] = (p[1] >> shift) & 3;
				}
			break;
		case 0x07: // ATTR_CHR
		{
			if (p[1] >= columns || p[2] >= rows) break;
			unsigned x = p[1], y = p[2];
			const unsigned count = std::min({unsigned(word(p+3)), columns * rows, (size - 6) * 4});
			for (unsigned i = 0; i < count; ++i)
			{
				d.attributes[y * columns + x] = (p[6+i/4] >> (6 - 2 * (i & 3))) & 3;
				if (p[5] & 1)
				{
					if (++y == rows) { y = 0; x = (x + 1) % columns; }
				}
				else if (++x == columns) { x = 0; y = (y + 1) % rows; }
			}
			break;
		}
		case 0x0a: // PAL_SET
			for (unsigned i = 0; i < 4; ++i)
			{
				const unsigned offset = (word(p + 1 + i * 2) & 511) * 8;
				for (unsigned j = 0; j < 4; ++j)
					d.palettes[i][j] = color(d.palette_ram.data() + offset + j * 2);
			}
			common_color(d.palettes[0][0]);
			if (p[9] & 0x80) attribute_file(p[9] & 63);
			if (p[9] & 0x40) d.mask = 0;
			break;
		case 0x0b: begin_transfer(transfer::palettes); break;
		case 0x0e: // ICON_EN: only the packet-disable bit is relevant here.
			if (p[1] & 4) d.enabled = false;
			break;
		case 0x11: // MLT_REQ
		{
			// The two controller-counter bits have independent enables.
			// Clearing a set low bit clocks the high bit before the new
			// mask is applied. Mode 2 consequently retains controller 1
			// or 3 (IDs FF/FD) rather than behaving like single player.
			const uint8_t mask = p[1] & 3;
			if (!(mask & 1) && (d.active_player & 1))
				++d.active_player;
			d.players = mask + 1; // encoding retained for state compatibility
			d.active_player &= mask;
			break;
		}
		case 0x13: begin_transfer(transfer::characters, p[1] & 1); break;
		case 0x14: begin_transfer(transfer::picture); break;
		case 0x15: begin_transfer(transfer::attributes); break;
		case 0x16:
			attribute_file(p[1] & 63);
			if (p[1] & 0x40) d.mask = 0;
			break;
		case 0x17: d.mask = p[1] & 3; break;
		// The SNES CPU/APU, menus, built-in artwork and OBJ layer
		// are not emulated. Unsupported commands have no side effects.
		default: break;
		}
	}

	void reject()
	{
		d.rx = receiver::idle;
		d.packet_count = d.expected_packets = 0;
		d.bit_count = 0;
	}

	void accept_bit()
	{
		if (d.bit_count == 128)
		{
			if (d.bit_value) { reject(); return; }
			if (!d.packet_count)
			{
				d.expected_packets = d.command[0] & 7;
				if (!d.expected_packets) { reject(); return; }
			}
			++d.packet_count;
			d.rx = receiver::idle;
			d.bit_count = 0;
			if (d.packet_count == d.expected_packets)
			{
				execute();
				reject();
			}
			return;
		}
		const auto offset = unsigned(d.packet_count) * packet_bytes + d.bit_count / 8;
		if (d.bit_value) d.command[offset] |= uint8_t(1u << (d.bit_count & 7));
		++d.bit_count;
		d.rx = receiver::bit;
	}

	void receive_image(const uint8_t* shades)
	{
		std::array<uint8_t, transfer_bytes> data{};
		for (unsigned tile = 0; tile < 256; ++tile)
			for (unsigned y = 0; y < 8; ++y)
				for (unsigned x = 0; x < 8; ++x)
				{
					const unsigned pixel = shades[(tile / columns * 8 + y) * lcd_width + tile % columns * 8 + x] & 3;
					data[tile * 16 + y * 2] |= uint8_t((pixel & 1) << (7 - x));
					data[tile * 16 + y * 2 + 1] |= uint8_t((pixel >> 1) << (7 - x));
				}
		switch (d.pending)
		{
		case transfer::palettes: d.palette_ram = data; break;
		case transfer::attributes: d.attribute_ram = data; break;
		case transfer::characters:
			std::copy(data.begin(), data.end(), d.characters.begin() + d.transfer_bank * transfer_bytes);
			break;
		case transfer::picture:
			std::copy_n(data.begin(), d.tilemap.size(), d.tilemap.begin());
			// PCT_TRN supplies only border palettes 4–6. Palette 7
			// belongs to SNES menus; the remaining transfer bytes are
			// padding, not a fourth palette. Retain the old state layout.
			for (unsigned i = 0; i < 3 * 16; ++i)
				d.border_palettes[i] = color(data.data() + 0x800 + i * 2);
			d.border = true;
			break;
		default: break;
		}
		d.pending = transfer::none;
	}
}

void reset(bool commands_enabled)
{
	d = {};
	d.enabled = commands_enabled;
	for (auto& palette : d.palettes)
		palette = {0x7fff, 0x56b5, 0x294a, 0};
}

void write_joyp(uint8_t select)
{
	select &= 0x30;
	// Rewriting the same P14/P15 levels cannot clock the ICD, even
	// during a start pulse. Only an actual line transition is visible.
	if (select == d.select) return;
	const auto previous = d.select;
	d.select = select;
	// P15's rising edge clocks the controller counter independently
	// of the packet receiver, including reset/release and data pulses.
	// The old MLT_REQ mask governs edges until the command is decoded.
	if (!(previous & 0x20) && (select & 0x20))
		d.active_player = (d.active_player + 1) & (d.players - 1);
	// ICON_EN suppresses command reception, not controller selection.
	if (!d.enabled)
		return;
	if (select == 0)
	{
		// Start pulses delimit packets, but a reset inside a packet
		// discards the incomplete command rather than appending to it.
		if (d.rx != receiver::idle) reject();
		d.bit_count = 0;
		std::fill_n(d.command.begin() + unsigned(d.packet_count) * packet_bytes, packet_bytes, uint8_t(0));
		d.rx = receiver::start;
		return;
	}
	switch (d.rx)
	{
	case receiver::start:
		if (select == 0x30) d.rx = receiver::bit;
		else reject();
		break;
	case receiver::bit:
		if (select == 0x10 || select == 0x20)
		{
			d.bit_value = select == 0x10;
			d.rx = receiver::release;
		}
		else reject();
		break;
	case receiver::release:
		if (select == 0x30) accept_bit();
		else reject();
		break;
	case receiver::idle:
		break;
	}
}

uint8_t read_joyp(uint8_t value)
{
	// The ICD monitors the P14/P15 output lines, not CPU read strobes.
	// Reading JOYP must not reset an in-progress or multi-packet command.
	if ((value & 0x30) == 0x30)
		return uint8_t((value & 0xf0) | (15 - d.active_player));
	return value;
}

unsigned player() { return d.active_player; }

void frame(const uint8_t* shades, bool blank, bool startup_frame)
{
	if (blank)
	{
		// The first LCD-on frame can delimit the command frame even
		// when the PPU does not publish its pixels. Synthetic LCD-off
		// presentation calls never advance a pending transfer.
		if (startup_frame && d.pending != transfer::none &&
			(d.transfer_wait == transfer_frames || d.transfer_wait == legacy_transfer_wait_max))
			--d.transfer_wait;
		return;
	}
	if (d.pending != transfer::none)
	{
		if (d.transfer_wait) --d.transfer_wait;
		else receive_image(shades);
	}
	// Only freeze stops the retained picture. Black/color-zero masks
	// blank the output, not the incoming LCD image.
	if (d.mask != 1)
		std::copy_n(shades, d.screen.size(), d.screen.begin());
}

static void compose_device(const device& d, std::vector<uint16_t>& output)
{
	output.resize(width * height);
	for (unsigned y = 0; y < height; ++y)
		for (unsigned x = 0; x < width; ++x)
		{
			const bool lcd = x >= lcd_x && x < lcd_x + lcd_width && y >= lcd_y && y < lcd_y + lcd_height;
			uint16_t result = 0;
			if (lcd)
			{
				const unsigned lx = x - lcd_x, ly = y - lcd_y;
				const unsigned pal = d.attributes[(ly / 8) * columns + lx / 8] & 3;
				result = d.mask == 2 ? 0 : d.mask == 3 ? d.palettes[0][0] :
					d.palettes[pal][d.screen[ly * lcd_width + lx] & 3];
			}
			if (d.border)
			{
				const uint16_t entry = word(d.tilemap.data() + ((y / 8) * 32 + x / 8) * 2);
				const unsigned tx = (x & 7) ^ ((entry & 0x4000) ? 7 : 0);
				const unsigned ty = (y & 7) ^ ((entry & 0x8000) ? 7 : 0);
				const auto* tile = d.characters.data() + (entry & 255) * 32 + ty * 2;
				const unsigned bit = 7 - tx;
				const unsigned index = ((tile[0] >> bit) & 1) | (((tile[1] >> bit) & 1) << 1) |
					(((tile[16] >> bit) & 1) << 2) | (((tile[17] >> bit) & 1) << 3);
				if (index || !lcd)
					result = index ? d.border_palettes[((entry >> 10) & 3) * 16 + index] : d.palettes[0][0];
			}
			output[y * width + x] = result;
		}
}

void compose(std::vector<uint16_t>& output) { compose_device(d, output); }

static void device_fields(state_archive& ar, device& d)
{
	ar(d.enabled);
	ar.bounded(d.rx, receiver::release);
	ar.checked(d.select, [](uint8_t v) { return (v & 0xcf) == 0; });
	ar.bounded(d.bit_value, uint8_t(1));
	uint8_t decoded_count = 0;
	ar.checked(d.packet_count, [&](uint8_t v) { decoded_count = v; return v <= 6; });
	ar.checked(d.expected_packets, [&](uint8_t v) { return v <= 7 && (decoded_count == 0 ? v == 0 : v > decoded_count); });
	ar.bounded(d.bit_count, uint16_t(128));
	ar.ram(d.command.data(), d.command.size());
	ar.checked(d.players, [](uint8_t v) { return v >= 1 && v <= 4; });
	ar.bounded(d.active_player, uint8_t(3));
	ar(d.palettes);
	ar.ram(d.attributes.data(), d.attributes.size());
	ar.ram(d.palette_ram.data(), d.palette_ram.size());
	ar.ram(d.attribute_ram.data(), d.attribute_ram.size());
	ar.ram(d.characters.data(), d.characters.size());
	ar.ram(d.tilemap.data(), d.tilemap.size());
	ar(d.border_palettes, d.border);
	ar.bounded(d.mask, uint8_t(3));
	ar.bounded(d.pending, transfer::picture);
	ar.bounded(d.transfer_bank, uint8_t(1));
	ar.bounded(d.transfer_wait, legacy_transfer_wait_max);
	ar.ram(d.screen.data(), d.screen.size());
	if (ar.loading()) d.active_player &= d.players - 1;
}
void state(state_archive& ar, std::vector<uint16_t>* preview)
{
	if (!preview) { device_fields(ar, d); return; }
	// Reuse the hardware schema and compositor with a detached device.
	// The live receiver, retained image, attributes and masks are untouched.
	device saved{};
	ar.read_local([&](state_archive& local) { device_fields(local, saved); });
	if (ar.good()) compose_device(saved, *preview);
}

}
