#pragma once
#include "cart_persistence.h"
#include "host_path.h"
#include <filesystem>
#include <string>

namespace rom_patch
{
	// A virtual ROM pathname is used only as the base for the existing
	// sidecar names. Never materialize the patched image on disk.
	inline std::filesystem::path storage_path(const std::filesystem::path& source, const std::string& key)
	{
		auto root = source; root += ".patches";
		return root / key / "game.gb";
	}
	inline bool missing(const std::filesystem::file_status& s, const std::error_code& ec)
	{
		return s.type() == std::filesystem::file_type::not_found &&
			(!ec || ec == std::errc::no_such_file_or_directory);
	}
	inline bool directory(const std::filesystem::path& path, bool create)
	{
		std::error_code ec;
		const auto s = std::filesystem::symlink_status(path, ec);
		if (missing(s, ec))
		{
			if (!create) return true;
			ec.clear();
			std::filesystem::create_directory(path, ec);
			if (ec) return false;
			return std::filesystem::is_directory(std::filesystem::symlink_status(path, ec)) && !ec;
		}
		return !ec && std::filesystem::is_directory(s);
	}
	inline bool sidecar_safe(const std::filesystem::path& path)
	{
		std::error_code ec;
		const auto s = std::filesystem::symlink_status(path, ec);
		if (missing(s, ec)) return true;
		// Reject links even to an otherwise valid save for another variant.
		return !ec && std::filesystem::is_regular_file(s) &&
			std::filesystem::hard_link_count(path, ec) == 1 && !ec;
	}
	inline bool storage_safe(const std::filesystem::path& storage, const std::filesystem::path& source,
		const std::filesystem::path& patch, bool create)
	{
		const auto dir = storage.parent_path();
		if (!directory(dir.parent_path(), create) || !directory(dir, create)) return false;
		std::error_code ec;
		const auto status = std::filesystem::symlink_status(storage, ec);
		if (!missing(status, ec)) return false;
		for (auto kind : {cart_sidecar::sram, cart_sidecar::rtc, cart_sidecar::flash,
			cart_sidecar::inferred_flash, cart_sidecar::map, cart_sidecar::state, cart_sidecar::cheats})
		{
			const auto path = cart_sidecar_path(storage, kind);
			if (!sidecar_safe(path) || host_paths_alias(path, source) || host_paths_alias(path, patch) ||
				host_paths_alias(path, cart_sidecar_path(source, cart_sidecar::map))) return false;
			for (auto base_kind : {cart_sidecar::sram, cart_sidecar::rtc, cart_sidecar::flash,
				cart_sidecar::inferred_flash, cart_sidecar::state, cart_sidecar::cheats})
				if (host_paths_alias(path, cart_sidecar_path(source, base_kind))) return false;
		}
		return true;
	}
}
