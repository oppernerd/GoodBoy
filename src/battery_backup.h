#pragma once
#include "cart_persistence.h"
#include <array>
#include <filesystem>
#include <string>
#include <vector>

// Host-only archive of existing battery files. No guest serialization,
// persistence flush, clock adjustment, or direct mapper commit is performed.
namespace battery_backup
{
	enum class action { inspect, create, restore };
	struct request
	{
		action operation = action::inspect;
		std::string rom, archive, expected_key;
		uint64_t expected_archive = 0;
		std::string patch;
	};
	struct file_info
	{
		bool applicable = false, present = false, valid = false;
		size_t size = 0;
		std::string error;
	};
	struct archive_info
	{
		std::string path, label;
	};
	struct catalog
	{
		std::string rom, title, key, directory, archive, error, archive_error, message;
		cart_persistence_info layout;
		std::array<file_info, 3> current{}, saved{}; // SRAM, RTC, flash
		std::vector<archive_info> archives;
		uint64_t archive_hash = 0;
		int64_t saved_at = 0;
		bool target_valid = false, current_readable = false, current_valid = false;
		bool archive_valid = false, truncated = false, safety = false;
		std::string patch;
	};
	catalog execute(const request& command);

	// Same-directory staging and rollback, separated from payload validation
	// so the existing audit can exercise actual filesystem failure paths.
	namespace detail
	{
		struct replacement
		{
			std::filesystem::path target, previous, staged;
			bool had_previous = false, has_replacement = false;
		};
		bool install(const std::vector<replacement>& files, bool& rollback_ok, std::string& error);
	}
}
