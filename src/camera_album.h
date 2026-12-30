#pragma once

#include "gb_camera.h"
#include <array>
#include <span>
#include <string>
#include <vector>

// Host-only reader of the retail Camera/Pocket Camera SRAM album format.
// No mapped bus reads, capture synchronization or persistent writes.
namespace camera_album
{
	inline constexpr size_t save_size = 0x20000, slots = 30;
	inline constexpr size_t index_offset = 0x11B2, backup_offset = 0x11D7;
	inline constexpr size_t photo_offset = 0x2000, slot_size = 0x1000;
	struct snapshot
	{
		std::string path; // originating .sav path, even if not yet on disk
		std::array<uint8_t, save_size> bytes{};
	};
	struct photo
	{
		unsigned slot = 0; // zero-based physical slot
		gb_camera_image pixels{}; // white=255, black=0
	};
	struct album
	{
		std::string path, error, warning;
		std::vector<photo> photos; // in camera album order
	};

	album decode(std::span<const uint8_t> bytes, std::string path);
	album read(const std::string& path);
}
