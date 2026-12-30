#include "host_screenshot.h"
#include "host_path.h"
#include "ppu.h"
#include "sgb.h"
#include "gb_printer.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <system_error>
#include <utility>

namespace host_screenshot
{
namespace
{
	using bytes = std::vector<uint8_t>;

	void append_be32(bytes& out, uint32_t value)
	{
		for (int shift = 24; shift >= 0; shift -= 8)
			out.push_back(uint8_t(value >> shift));
	}

	// PNG CRC-32: the chunk type and payload, not the length field.
	constexpr auto crc_table()
	{
		std::array<uint32_t, 256> table{};
		for (unsigned i = 0; i < table.size(); ++i)
		{
			uint32_t crc = i;
			for (unsigned bit = 0; bit < 8; ++bit)
				crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320u : 0u);
			table[i] = crc;
		}
		return table;
	}

	uint32_t crc_update(uint32_t crc, const uint8_t* data, size_t size)
	{
		static constexpr auto table = crc_table();
		for (size_t i = 0; i < size; ++i)
			crc = (crc >> 8) ^ table[(crc ^ data[i]) & 255];
		return crc;
	}

	bool write_bytes(std::FILE* file, const uint8_t* data, size_t size)
	{
		return !size || std::fwrite(data, 1, size, file) == size;
	}

	bool chunk(std::FILE* file, const char* type, const bytes& data)
	{
		const uint32_t size = uint32_t(data.size());
		const uint8_t length[] = {uint8_t(size >> 24), uint8_t(size >> 16),
			uint8_t(size >> 8), uint8_t(size)};
		const auto* name = reinterpret_cast<const uint8_t*>(type);
		const uint32_t crc = ~crc_update(crc_update(0xFFFFFFFFu, name, 4), data.data(), data.size());
		const uint8_t checksum[] = {uint8_t(crc >> 24), uint8_t(crc >> 16),
			uint8_t(crc >> 8), uint8_t(crc)};
		return write_bytes(file, length, sizeof(length)) && write_bytes(file, name, 4) &&
			write_bytes(file, data.data(), data.size()) && write_bytes(file, checksum, sizeof(checksum));
	}

	// Nearest-neighbor sampling at output pixel centers, including
	// fractional enlargement and reduction. 64-bit intermediates also
	// keep the calculation correct on 32-bit Windows.
	uint32_t source_pixel(uint32_t position, uint32_t output_size, uint32_t native_size)
	{
		return uint32_t(((uint64_t(position) * 2 + 1) * native_size) / (uint64_t(output_size) * 2));
	}

	// Stream a lossless PNG using stored DEFLATE blocks. Even a high-DPI
	// fullscreen capture needs only one scaled scanline and two small
	// block buffers, not three full-size RGB images in memory.
	bool write_png(std::FILE* file, const bytes& rgb, uint32_t native_width, uint32_t native_height,
		uint32_t width, uint32_t height)
	{
		const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
		bytes header;
		append_be32(header, width);
		append_be32(header, height);
		header.insert(header.end(), {8, 2, 0, 0, 0}); // RGB888, non-interlaced
		if (!write_bytes(file, signature, sizeof(signature)) || !chunk(file, "IHDR", header)) return false;

		constexpr size_t max_block = 65535;
		bytes row(size_t(width) * 3 + 1), block, idat;
		block.reserve(max_block);
		idat.reserve(max_block + 11);
		uint64_t remaining = uint64_t(row.size()) * height;
		uint32_t a = 1, b = 0;
		uint32_t prior_y = native_height; // no row generated yet
		bool first = true;

		for (uint32_t y = 0; y < height; ++y)
		{
			const auto sy = source_pixel(y, height, native_height);
			if (sy != prior_y)
			{
				row[0] = 0; // PNG filter None
				auto* dst = row.data() + 1;
				for (uint32_t x = 0; x < width; ++x)
				{
					const auto sx = source_pixel(x, width, native_width);
					const auto* src = rgb.data() + (size_t(sy) * native_width + sx) * 3;
					*dst++ = src[0];
					*dst++ = src[1];
					*dst++ = src[2];
				}
				prior_y = sy;
			}
			for (size_t offset = 0; offset < row.size();)
			{
				const auto count = (std::min)(max_block - block.size(), row.size() - offset);
				block.insert(block.end(), row.begin() + offset, row.begin() + offset + count);
				offset += count;
				remaining -= count;
				if (block.size() != max_block && remaining) continue;

				// One continuous zlib stream, split across IDAT chunks.
				idat.clear();
				if (first)
				{
					idat.insert(idat.end(), {0x78, 0x01});
					first = false;
				}
				idat.push_back(remaining ? 0 : 1);
				const auto len = uint16_t(block.size());
				for (auto value : {len, uint16_t(~len)})
				{
					idat.push_back(uint8_t(value));
					idat.push_back(uint8_t(value >> 8));
				}
				idat.insert(idat.end(), block.begin(), block.end());
				for (uint8_t value : block)
				{
					a = (a + value) % 65521u;
					b = (b + a) % 65521u;
				}
				if (!remaining) append_be32(idat, (b << 16) | a);
				if (!chunk(file, "IDAT", idat)) return false;
				block.clear();
			}
		}
		return chunk(file, "IEND", {});
	}

	// C11 exclusive creation protects other screenshots (including those
	// created by a second linked instance). Use the native wide path on Windows.
	std::FILE* open_new(const std::filesystem::path& path)
	{
#ifdef _WIN32
		return _wfopen(path.c_str(), L"wbx");
#else
		return std::fopen(path.c_str(), "wbx");
#endif
	}
}

static result save_numbered(const std::string& rom_path, const std::vector<uint8_t>& rgb,
	uint32_t native_width, uint32_t native_height, uint32_t width, uint32_t height, const char* kind)
{
	if (!width || !height || width > 0x7FFFFFFF || height > 0x7FFFFFFF ||
		uint64_t(width) * 3 + 1 > (std::numeric_limits<size_t>::max)())
		return {{}, "Invalid screenshot dimensions."};

	const auto rom = host_path_from_utf8(rom_path);
	// Retain the complete ROM filename, like RTC and save-state sidecars.
	for (unsigned index = 1; index <= 99999; ++index)
	{
		char suffix[32];
		std::snprintf(suffix, sizeof(suffix), ".%s-%04u.png", kind, index);
		auto path = rom;
		path += suffix;
		auto name = host_path_to_utf8(path);
		errno = 0;
		std::FILE* file = open_new(path);
		if (!file)
		{
			const auto code = errno;
			if (code == EEXIST) continue;
			return {{}, std::string("Could not create ") + kind + ": " + name +
				" (" + std::error_code(code, std::generic_category()).message() + ")"};
		}

		bool written = false;
		try { written = write_png(file, rgb, native_width, native_height, width, height); }
		catch (...)
		{
			std::fclose(file);
			std::error_code ignored;
			std::filesystem::remove(path, ignored);
			throw;
		}
		const bool closed = std::fclose(file) == 0;
		if (!written || !closed)
		{
			std::error_code ignored;
			std::filesystem::remove(path, ignored); // remove our incomplete file
			return {{}, std::string("Could not write or close ") + kind + ": " + name};
		}
		return {std::move(name), {}};
	}
	return {{}, std::string("No unused ") + kind + " filename is available beside: " + rom_path};
}
result save(const std::string& rom_path, const std::vector<uint8_t>& rgb,
	uint32_t width, uint32_t height)
{
	const bool sgb_frame = rgb.size() == sgb::width * sgb::height * 3;
	if (rom_path.empty() || (!sgb_frame && rgb.size() != LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT * 3))
		return {{}, "No LCD frame is available for a screenshot."};
	return save_numbered(rom_path, rgb, sgb_frame ? sgb::width : LCD_PIXELS_WIDTH,
		sgb_frame ? sgb::height : LCD_PIXELS_HEIGHT, width, height, "screenshot");
}

result save_print(const std::string& rom_path, const std::vector<uint8_t>& grayscale)
{
	constexpr auto width = gb_printer_page::width;
	if (rom_path.empty() || grayscale.empty() || grayscale.size() % width ||
		grayscale.size() / width > gb_printer::max_page_height)
		return {{}, "No completed printer paper is available."};
	std::vector<uint8_t> rgb;
	rgb.reserve(grayscale.size() * 3);
	for (uint8_t pixel : grayscale) rgb.insert(rgb.end(), {pixel, pixel, pixel});
	const auto height = uint32_t(grayscale.size() / width);
	return save_numbered(rom_path, rgb, width, height, width, height, "print");
}

result save_camera_photo(const camera_album::album& album, size_t index)
{
	if (album.path.empty() || !album.error.empty() || index >= album.photos.size() ||
		index >= camera_album::slots)
		return {{}, "No selected Camera photo is available."};
	std::vector<uint8_t> rgb;
	rgb.reserve(gb_camera_width * gb_camera_height * 3);
	for (uint8_t pixel : album.photos[index].pixels) rgb.insert(rgb.end(), {pixel, pixel, pixel});
	char kind[16];
	std::snprintf(kind, sizeof(kind), "photo-%02u", unsigned(index + 1));
	return save_numbered(album.path, rgb, gb_camera_width, gb_camera_height,
		gb_camera_width, gb_camera_height, kind);
}

result save_camera_sheet(const camera_album::album& album)
{
	if (album.path.empty() || !album.error.empty() || album.photos.empty() ||
		album.photos.size() > camera_album::slots)
		return {{}, "No Camera photos are available."};
	constexpr unsigned gap = 4;
	const unsigned count = unsigned(album.photos.size());
	const unsigned columns = (std::min)(5u, count), rows = (count + columns - 1) / columns;
	const unsigned width = columns * gb_camera_width + (columns + 1) * gap;
	const unsigned height = rows * gb_camera_height + (rows + 1) * gap;
	std::vector<uint8_t> rgb(size_t(width) * height * 3, 255);
	for (unsigned i = 0; i < count; ++i)
	{
		const unsigned left = gap + (i % columns) * (gb_camera_width + gap);
		const unsigned top = gap + (i / columns) * (gb_camera_height + gap);
		for (unsigned y = 0; y < gb_camera_height; ++y)
			for (unsigned x = 0; x < gb_camera_width; ++x)
			{
				const uint8_t pixel = album.photos[i].pixels[y * gb_camera_width + x];
				const size_t dst = (size_t(top + y) * width + left + x) * 3;
				rgb[dst] = rgb[dst + 1] = rgb[dst + 2] = pixel;
			}
	}
	return save_numbered(album.path, rgb, width, height, width, height, "photo-sheet");
}

}
