#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Host storage only. The guest serializer owns the payload schema, and
// the archive owns the ROM identity, nine guest records and reserved metadata.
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

	// Exact directory entry observed by the UI. An empty key represents
	// an empty slot; a damaged record retains its directory key. Compare
	// under the normal archive write lock before replacing a target.
	struct slot_key
	{
		uint32_t schema_version = 0;
		uint8_t model = 0, compatibility = 0;
		uint32_t length = 0;
		uint64_t checksum = 0;
		bool operator==(const slot_key&) const = default;
	};

	struct slot_record
	{
		uint32_t schema_version = 0;
		uint8_t model = 0, compatibility = 0;
		std::vector<uint8_t> payload;
	};

	// Host-only RGB previews are derived from validated guest payloads
	// and are never serialized to the archive.
	inline constexpr unsigned preview_width = 80, preview_height = 72;
	inline constexpr std::size_t preview_bytes = preview_width * preview_height * 3;
	enum class slot_health { empty, present, damaged };
	struct slot_info
	{
		slot_health health = slot_health::empty;
		uint32_t schema_version = 0;
		uint8_t model = 0, compatibility = 0;
		bool compatible = false; // set by caller using the current guest schema/configuration
		int64_t saved_at = 0; // UTC Unix seconds; zero means unavailable
		std::vector<uint8_t> preview_rgb;
		bool preview_monochrome = false; // neutral DMG shades; host presentation only
		slot_key key; // host-only; no changes to the archive layout
	};
	struct slot_catalog
	{
		std::array<slot_info, slot_count> slots{};
		std::string error; // archive-level error, not an empty archive
	};

	// FNV-1a, shared with the host's streaming ROM identity inspection.
	inline constexpr uint64_t hash_initial = 14695981039346656037ULL;
	inline uint64_t hash_continue(uint64_t value, const uint8_t* bytes, std::size_t count)
	{
		for (std::size_t i = 0; i < count; ++i)
			value = (value ^ bytes[i]) * 1099511628211ULL;
		return value;
	}
	uint64_t hash(const uint8_t* bytes, std::size_t count);
	// Read-only: uses the same checked directory and per-slot checksums as load.
	// An absent archive is an empty catalog; damaged slots are isolated.
	// The optional worker callback receives the already checksum-checked
	// local record, before it is discarded. No second archive read.
	using slot_inspector = void (*)(slot_record&, slot_info&);
	slot_catalog inspect(const std::filesystem::path& rom, rom_identity identity,
		slot_inspector inspect_payload = nullptr);
	bool load(const std::filesystem::path& rom, rom_identity identity,
		unsigned slot, slot_record& result, std::string& error,
		int64_t* saved_at = nullptr, const slot_key* expected = nullptr);
	bool save(const std::filesystem::path& rom, rom_identity identity,
		unsigned slot, slot_record&& record, std::string& error,
		int64_t saved_at = 0, const slot_key* expected = nullptr);

	// A portable .gbstate is the ordinary GBSA archive with exactly one
	// guest entry (export uses slot 1). No guest payload or thumbnail format.
	// Use the same directory/record/metadata codec; caller validates the
	// guest payload for the current model before export or insertion.
	bool read_portable(const std::filesystem::path& path, rom_identity identity,
		slot_record& record, int64_t& saved_at, std::string& error);
	bool write_portable(const std::filesystem::path& path, rom_identity identity,
		slot_record&& record, int64_t saved_at, std::string& error);
}
