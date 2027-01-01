#pragma once

#include "state_storage.h"
#include <charconv>
#include <optional>
#include <string>
#include <vector>

// The same identity is used by per-ROM preferences, successful loads and
// the read-only library, including the normalized hidden GB Memory map.
namespace host_rom_identity
{
	inline std::string from_hash(size_t size, uint64_t hash, std::optional<uint64_t> map = {})
	{
		auto hex = [](uint64_t value) {
			char buffer[16];
			auto end = std::to_chars(buffer, buffer + sizeof buffer, value, 16).ptr;
			return std::string(buffer, end);
		};
		auto key = hex(size) + "-" + hex(hash);
		if (map) key += "-" + hex(*map);
		return key;
	}

	inline std::string rom_key(const uint8_t* bytes, size_t size, const std::vector<uint8_t>& map = {})
	{
		return from_hash(size, state_storage::hash(bytes, size),
			map.empty() ? std::nullopt : std::optional<uint64_t>(state_storage::hash(map.data(), map.size())));
	}

	inline bool valid_key(const std::string& key)
	{
		// size-hash[-maphash], bounded and safe as a configuration key.
		size_t fields = 1, digits = 0;
		for (char ch : key)
		{
			if (ch == '-')
			{
				if (!digits || ++fields > 3) return false;
				digits = 0;
			}
			else
			{
				if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')) || ++digits > 16)
					return false;
			}
		}
		return fields >= 2 && digits != 0;
	}
}
