#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>

// Cartridge-defined on-disk battery data, independent of the loaded guest.
// The runtime and the host backup manager use these same names and layout.
enum class rtc_record_kind : uint8_t { none, mbc3, huc3, tama5, tpp1 };
enum class cart_flash_kind : uint8_t { none, normal, inferred };
enum class cart_sidecar : uint8_t { sram, rtc, flash, inferred_flash, map, state, cheats };

inline std::filesystem::path cart_sidecar_path(const std::filesystem::path& rom, cart_sidecar kind)
{
	auto path = rom;
	switch (kind)
	{
	case cart_sidecar::sram: path.replace_extension(".sav"); break;
	case cart_sidecar::rtc: path += ".rtc"; break;
	case cart_sidecar::flash: path += ".flash"; break;
	case cart_sidecar::inferred_flash: path += ".flash.inferred"; break;
	case cart_sidecar::map: path.replace_extension(".map"); break;
	case cart_sidecar::state: path += ".state"; break;
	case cart_sidecar::cheats: path += ".cheats"; break;
	}
	return path;
}

struct cart_persistence_info
{
	uint8_t mapper = 0;
	size_t sram_size = 0;
	rtc_record_kind rtc = rtc_record_kind::none;
	cart_flash_kind flash = cart_flash_kind::none;
	bool gb_memory = false;
	bool operator==(const cart_persistence_info&) const = default;
};
