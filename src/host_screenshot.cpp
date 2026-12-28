#include "host_screenshot.h"
#include "host_path.h"
#include "ppu.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <filesystem>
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
	uint32_t crc32(const uint8_t* data, size_t size)
	{
		uint32_t crc = 0xFFFFFFFFu;
		for (size_t i = 0; i < size; ++i)
		{
			crc ^= data[i];
			for (unsigned bit = 0; bit < 8; ++bit)
				crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320u : 0u);
		}
		return ~crc;
	}

	void chunk(bytes& out, const char* type, const bytes& data)
	{
		append_be32(out, uint32_t(data.size()));
		const auto start = out.size();
		out.insert(out.end(), type, type + 4);
		out.insert(out.end(), data.begin(), data.end());
		append_be32(out, crc32(out.data() + start, out.size() - start));
	}

	// A native LCD is only ~69 KiB. Use standard zlib stored DEFLATE
	// blocks rather than introduce a PNG library/build dependency.
	bytes encode_png(const bytes& rgb)
	{
		constexpr size_t row_bytes = LCD_PIXELS_WIDTH * 3;
		bytes raw;
		raw.reserve((row_bytes + 1) * LCD_PIXELS_HEIGHT);
		for (size_t y = 0; y < LCD_PIXELS_HEIGHT; ++y)
		{
			raw.push_back(0); // PNG filter None
			const auto row = rgb.begin() + y * row_bytes;
			raw.insert(raw.end(), row, row + row_bytes);
		}

		// zlib header, <=65535-byte stored blocks, then Adler-32.
		bytes zlib{0x78, 0x01};
		for (size_t start = 0; start < raw.size();)
		{
			const auto count = uint16_t((std::min)(raw.size() - start, size_t(65535)));
			zlib.push_back(start + count == raw.size() ? 1 : 0);
			const auto complement = uint16_t(~count);
			for (auto value : {count, complement})
			{
				zlib.push_back(uint8_t(value));
				zlib.push_back(uint8_t(value >> 8));
			}
			zlib.insert(zlib.end(), raw.begin() + start, raw.begin() + start + count);
			start += count;
		}
		uint32_t a = 1, b = 0;
		for (uint8_t value : raw)
		{
			a = (a + value) % 65521u;
			b = (b + a) % 65521u;
		}
		append_be32(zlib, (b << 16) | a);

		bytes png{137, 80, 78, 71, 13, 10, 26, 10};
		bytes header;
		append_be32(header, LCD_PIXELS_WIDTH);
		append_be32(header, LCD_PIXELS_HEIGHT);
		header.insert(header.end(), {8, 2, 0, 0, 0}); // RGB888, non-interlaced
		chunk(png, "IHDR", header);
		chunk(png, "IDAT", zlib);
		chunk(png, "IEND", {});
		return png;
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

result save(const std::string& rom_path, const std::vector<uint8_t>& rgb)
{
	if (rom_path.empty() || rgb.size() != LCD_PIXELS_WIDTH * LCD_PIXELS_HEIGHT * 3)
		return {{}, "No LCD frame is available for a screenshot."};

	const auto rom = host_path_from_utf8(rom_path);
	const auto png = encode_png(rgb);
	// Retain the complete ROM filename, like RTC and save-state sidecars.
	for (unsigned index = 1; index <= 99999; ++index)
	{
		char suffix[32];
		std::snprintf(suffix, sizeof(suffix), ".screenshot-%04u.png", index);
		auto path = rom;
		path += suffix;
		auto name = host_path_to_utf8(path);
		errno = 0;
		std::FILE* file = open_new(path);
		if (!file)
		{
			const auto code = errno;
			if (code == EEXIST) continue;
			return {{}, "Could not create screenshot: " + name +
				" (" + std::error_code(code, std::generic_category()).message() + ")"};
		}

		const bool written = std::fwrite(png.data(), 1, png.size(), file) == png.size();
		const bool closed = std::fclose(file) == 0;
		if (!written || !closed)
		{
			std::error_code ignored;
			std::filesystem::remove(path, ignored); // remove our incomplete file
			return {{}, "Could not write or close screenshot: " + name};
		}
		return {std::move(name), {}};
	}
	return {{}, "No unused screenshot filename is available beside: " + rom_path};
}
}
