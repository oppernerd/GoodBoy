#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Host policy only: these are not guest registers or serialized state.
namespace cheats
{
	inline constexpr unsigned max_entries = 128;
	inline constexpr unsigned max_description = 80;
	enum class kind : uint8_t { genie, shark, shark_sram, shark_wram };
	struct decoded
	{
		kind type = kind::genie;
		uint16_t address = 0;
		uint8_t value = 0, bank = 0;
		std::optional<uint8_t> compare;
		bool operator==(const decoded&) const = default;
	};
	struct entry
	{
		std::string code, description;
		bool enabled = true;
		bool operator==(const entry&) const = default;
	};
	struct configuration
	{
		// Deliberately session-only; loading a ROM never activates cheats.
		bool active = false;
		std::vector<entry> entries;
		bool operator==(const configuration&) const = default;
	};
	bool decode(std::string_view code, decoded& result, std::string& canonical, std::string& error);
	bool validate(configuration& config, std::string& error);

	// Worker-owned compiled rules; cheap inactive branch at ROM reads and
	// frame boundaries. No bus clocks, mapper writes, or allocations there.
	extern bool rom_enabled, ram_enabled, active;
	bool install(const configuration& config); // returns effective-rule change
	void clear();
	uint8_t substitute(uint16_t address, uint8_t original);
	void apply_frame();

	// ROM-specific sidecar. Retains the exact previously loaded list;
	// malformed or externally modified files are never overwritten.
	class storage
	{
	public:
		bool open(const std::filesystem::path& rom, uint32_t size, uint64_t hash,
			configuration& config, std::string& error);
		bool save(const configuration& config, std::string& error);
		void close();
	private:
		std::filesystem::path path_;
		uint32_t size_ = 0;
		uint64_t hash_ = 0;
		std::optional<std::vector<entry>> previous_;
		bool writable_ = false;
	};
}
