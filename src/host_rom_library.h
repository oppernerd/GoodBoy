#pragma once

#include "cart.h"
#include "host_path.h"
#include "host_rom_identity.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <stop_token>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Optional desktop catalog. Scanning is read-only and receives immutable
// folder paths; no lifecycle command or live cartridge state is involved.
namespace host_rom_library
{
	inline constexpr size_t folder_limit = 64, history_limit = 4096;
	inline constexpr size_t scan_limit = 20000, traversal_limit = 100000;
	inline constexpr size_t depth_limit = 64;

	struct played
	{
		std::string key;
		int64_t time = 0; // host Unix seconds, independent of guest RTC
		bool operator==(const played&) const = default;
	};

	struct preferences
	{
		std::vector<std::string> folders;
		std::vector<played> history;
		bool operator==(const preferences&) const = default;
	};

	inline std::string fold(std::string text)
	{
		for (char& ch : text)
			if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
		return text;
	}

	inline bool valid_folder(const std::string& path)
	{
		if (path.empty() || path.size() > 32768 || path.find('\0') != std::string::npos) return false;
		try { return host_path_from_utf8(path).is_absolute(); }
		catch (const std::exception&) { return false; }
	}

	// Do not canonicalize a selected path to another save-file location.
	inline std::string absolute_folder(const std::string& path)
	{
		std::error_code ec;
		auto absolute = std::filesystem::absolute(host_path_from_utf8(path), ec);
		if (ec) return {};
		if (std::none_of(absolute.begin(), absolute.end(), [](const auto& part) { return part == ".."; }))
			absolute = absolute.lexically_normal();
		// Normalize harmless trailing separators except at filesystem roots.
		while (absolute.has_relative_path() && absolute.filename().empty()) absolute = absolute.parent_path();
		return host_path_to_utf8(absolute);
	}

	inline void touch(std::vector<played>& history, const played& item)
	{
		if (!host_rom_identity::valid_key(item.key) || item.time <= 0 || item.time > 253402300799LL) return;
		std::erase_if(history, [&](const played& old) { return old.key == item.key; });
		history.push_back(item);
		std::sort(history.begin(), history.end(), [](const played& a, const played& b) {
			return a.time != b.time ? a.time > b.time : a.key < b.key;
		});
		if (history.size() > history_limit) history.resize(history_limit);
	}

	inline int64_t last_played(const preferences& prefs, const std::string& key)
	{
		const auto at = std::find_if(prefs.history.begin(), prefs.history.end(),
			[&](const played& item) { return item.key == key; });
		return at != prefs.history.end() ? at->time : 0;
	}

	inline std::string display_time(int64_t timestamp)
	{
		using namespace std::chrono;
		if (timestamp <= 0 || timestamp > 253402300799LL) return "Never";
		const sys_seconds instant{seconds(timestamp)};
		const auto day = floor<days>(instant);
		const year_month_day date{day};
		const hh_mm_ss time{instant - day};
		char text[32];
		std::snprintf(text, sizeof text, "%04d-%02u-%02u %02lld:%02lld",
			int(date.year()), unsigned(date.month()), unsigned(date.day()),
			static_cast<long long>(time.hours().count()), static_cast<long long>(time.minutes().count()));
		return text; // UTC; avoid process-wide localtime state.
	}

	struct entry
	{
		std::string path, title, key;
		uint8_t cgb_flag = 0;
		bool sgb = false;
		size_t copies = 1;
	};

	enum class system_filter { all, monochrome, cgb_compatible, cgb_only, sgb };

	inline bool color_only(const entry& item) { return (item.cgb_flag & 0xC0) == 0xC0; }
	inline bool matches(const entry& item, system_filter filter, const std::string& query)
	{
		switch (filter)
		{
		case system_filter::monochrome: if (color_only(item)) return false; break;
		case system_filter::cgb_compatible: if (!cartridge_supports_cgb(item.cgb_flag)) return false; break;
		case system_filter::cgb_only: if (!color_only(item)) return false; break;
		case system_filter::sgb: if (!item.sgb) return false; break;
		default: break;
		}
		const auto needle = fold(query);
		return needle.empty() || fold(item.title).find(needle) != std::string::npos ||
			fold(item.path).find(needle) != std::string::npos;
	}

	inline std::string compatibility_label(const entry& item)
	{
		std::string label = color_only(item) ? "CGB only" :
			cartridge_supports_cgb(item.cgb_flag) ? "DMG / CGB" : "DMG";
		if (item.sgb) label += " / SGB";
		return label;
	}

	struct scan_result
	{
		std::vector<entry> entries;
		size_t skipped = 0, inaccessible = 0;
		bool limited = false, cancelled = false;
		std::vector<std::string> warnings;
	};

	inline bool is_rom_name(const std::filesystem::path& path)
	{
		const auto extension = fold(host_path_to_utf8(path.extension()));
		return extension == ".gb" || extension == ".gbc";
	}

	// Directory aliases are visited once, overlapping roots don't duplicate
	// paths, and distinct ROM files of the same identity remain separate
	// launch targets (each can have its own battery sidecars).
	inline scan_result scan(const std::vector<std::string>& folders, std::stop_token stop = {})
	{
		namespace fs = std::filesystem;
		scan_result result;
		std::unordered_set<std::string> directories, files;
		std::unordered_map<std::string, size_t> copies;
		struct directory { fs::path path; size_t depth; };
		std::vector<directory> pending;
		size_t traversed = 0, candidates = 0;
		auto warn = [&](const std::string& path) {
			++result.inaccessible;
			if (result.warnings.size() < 12) result.warnings.push_back(path);
		};
		for (auto it = folders.rbegin(); it != folders.rend(); ++it)
		{
			if (!valid_folder(*it)) { warn(*it); continue; }
			try { pending.push_back({host_path_from_utf8(*it), 0}); }
			catch (const std::exception&) { warn(*it); }
		}
		while (!pending.empty() && !result.limited)
		{
			if (stop.stop_requested()) { result.cancelled = true; break; }
			auto current = std::move(pending.back());
			pending.pop_back();
			std::error_code ec;
			const auto canonical = fs::canonical(current.path, ec);
			if (ec) { warn(host_path_to_utf8(current.path)); continue; }
			if (!directories.insert(host_path_to_utf8(canonical)).second) continue;
			fs::directory_iterator it(current.path, ec), end;
			if (ec) { warn(host_path_to_utf8(current.path)); continue; }
			while (it != end)
			{
				if (stop.stop_requested()) { result.cancelled = true; break; }
				if (++traversed > traversal_limit) { result.limited = true; break; }
				const auto path = it->path();
				const auto status = it->symlink_status(ec);
				if (ec) { warn(host_path_to_utf8(path)); ec.clear(); }
				else if (fs::is_directory(status))
				{
					if (current.depth < depth_limit) pending.push_back({path, current.depth + 1});
					else { warn(host_path_to_utf8(path)); }
				}
				else if (fs::is_regular_file(status) && is_rom_name(path))
				{
					const auto name = host_path_to_utf8(path);
					if (files.insert(name).second)
					{
						if (++candidates > scan_limit) { result.limited = true; break; }
						try
						{
							cart_file_info info;
							if (cart_inspect(name.c_str(), info, stop))
							{
								entry item{name, info.title.empty() ? host_path_to_utf8(path.stem()) : info.title,
									host_rom_identity::from_hash(info.size, info.content_hash, info.map_hash),
									info.cgb_flag, info.sgb_enhanced};
								++copies[item.key];
								result.entries.push_back(std::move(item));
							}
							else if (!stop.stop_requested()) ++result.skipped;
						}
						catch (const fs::filesystem_error&) { warn(name); }
					}
				}
				// Don't follow symlinked entries, including directories.
				it.increment(ec);
				if (ec) { warn(host_path_to_utf8(current.path)); break; }
			}
			if (result.cancelled) break;
		}
		for (auto& item : result.entries) item.copies = copies.at(item.key);
		std::sort(result.entries.begin(), result.entries.end(), [](const entry& a, const entry& b) {
			const auto at = fold(a.title), bt = fold(b.title);
			return at != bt ? at < bt : a.path < b.path;
		});
		result.cancelled |= stop.stop_requested();
		return result;
	}
}
