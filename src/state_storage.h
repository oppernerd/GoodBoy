#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Host storage only. The guest serializer owns the payload schema, and
// the archive format only owns the ROM identity and nine slot records.
namespace state_storage
{
	inline constexpr unsigned slot_count = 9;
	inline constexpr std::size_t legacy_max_payload_size = 1024 * 1024;
	// MBC6 and GB Memory have 1 MiB of nonvolatile flash in addition to guest RAM.
	// The archive directory and existing payload schemas are unchanged.
	inline constexpr std::size_t flash_max_payload_size = 2 * 1024 * 1024;
	// TPP1 can contain 2 MiB of SRAM plus the ordinary guest state.
	inline constexpr std::size_t max_payload_size = 3 * 1024 * 1024;

	struct rom_identity
	{
		uint32_t size;
		uint64_t hash;
	};

	struct slot_record
	{
		uint32_t schema_version = 0;
		uint8_t model = 0, compatibility = 0;
		std::vector<uint8_t> payload;
	};

	uint64_t hash(const uint8_t* bytes, std::size_t count);
	bool load(const std::filesystem::path& rom, rom_identity identity,
		unsigned slot, slot_record& result, std::string& error);
	bool save(const std::filesystem::path& rom, rom_identity identity,
		unsigned slot, slot_record&& record, std::string& error);
}
