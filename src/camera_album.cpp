#include "camera_album.h"
#include "host_path.h"
#include <algorithm>
#include <fstream>
#include <utility>

namespace camera_album
{
namespace
{
	// Each byte maps a physical slot to its displayed zero-based number.
	// FF denotes an unused/deleted slot; the two copies have independent
	// Magic signatures and additive/XOR checksums.
	// Format reference: Raphael Boichot, "Game Boy Camera save RAM format".
	bool valid_index(std::span<const uint8_t> index)
	{
		constexpr std::array<uint8_t, 5> magic{'M', 'a', 'g', 'i', 'c'};
		if (!std::equal(magic.begin(), magic.end(), index.begin() + slots)) return false;
		uint8_t sum = 0x2F, x = 0x15;
		std::array<bool, slots> seen{};
		unsigned count = 0;
		for (const uint8_t rank : index.first(slots))
		{
			sum = uint8_t(sum + rank);
			x ^= rank;
			if (rank == 0xFF) continue;
			if (rank >= slots || seen[rank]) return false;
			seen[rank] = true;
			++count;
		}
		return sum == index[slots + magic.size()] && x == index[slots + magic.size() + 1] &&
			std::all_of(seen.begin(), seen.begin() + count, [](bool present) { return present; });
	}

	gb_camera_image decode_pixels(std::span<const uint8_t> tiles)
	{
		gb_camera_image pixels{};
		for (unsigned y = 0; y < gb_camera_height; ++y)
			for (unsigned x = 0; x < gb_camera_width; ++x)
			{
				const size_t offset = ((y / 8) * (gb_camera_width / 8) + x / 8) * 16 + (y % 8) * 2;
				const unsigned bit = 7 - (x % 8);
				const unsigned color = ((tiles[offset] >> bit) & 1u) | (((tiles[offset + 1] >> bit) & 1u) << 1);
				pixels[y * gb_camera_width + x] = uint8_t(255 - color * 85);
			}
		return pixels;
	}
}

album decode(std::span<const uint8_t> bytes, std::string path)
{
	album out;
	out.path = std::move(path);
	if (bytes.size() != save_size)
	{
		out.error = "A Camera save must contain exactly 128 KiB (131072 bytes) of raw SRAM.";
		return out;
	}
	constexpr size_t index_size = slots + 7;
	const auto primary = bytes.subspan(index_offset, index_size);
	const auto backup = bytes.subspan(backup_offset, index_size);
	const bool primary_valid = valid_index(primary), backup_valid = valid_index(backup);
	if (!primary_valid && !backup_valid)
	{
		out.error = "No valid Camera album index. The save may be uninitialized, incomplete or unsupported.";
		return out;
	}
	const auto index = primary_valid ? primary : backup;
	if (!primary_valid)
		out.warning = "Using the valid backup album index.";
	else if (!backup_valid)
		out.warning = "Backup album index is invalid; using the primary index.";
	else if (!std::equal(primary.begin(), primary.end(), backup.begin()))
		out.warning = "Album indexes disagree; using the valid primary index.";

	out.photos.resize(std::count_if(index.begin(), index.begin() + slots,
		[](uint8_t rank) { return rank != 0xFF; }));
	for (unsigned slot = 0; slot < slots; ++slot)
	{
		const auto rank = index[slot];
		if (rank == 0xFF) continue;
		out.photos[rank] = {slot, decode_pixels(bytes.subspan(photo_offset + slot * slot_size,
			gb_camera_width * gb_camera_height / 4))};
	}
	return out;
}

album read(const std::string& path)
{
	std::ifstream file(host_path_from_utf8(path), std::ios::binary | std::ios::ate);
	if (!file) return {path, "Could not open Camera save: " + path};
	if (file.tellg() != std::streamoff(save_size))
		return {path, "A Camera save must contain exactly 128 KiB (131072 bytes) of raw SRAM."};
	auto data = std::make_unique<std::array<uint8_t, save_size>>();
	file.seekg(0);
	if (!file.read(reinterpret_cast<char*>(data->data()), std::streamsize(data->size())) ||
		file.peek() != std::char_traits<char>::eof() || file.bad())
		return {path, "Could not read the complete Camera save: " + path};
	return decode(*data, path);
}
}
