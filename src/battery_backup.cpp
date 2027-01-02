#include "battery_backup.h"
#include "cart.h"
#include "host_path.h"
#include "host_rom_identity.h"
#include "rom_patch_storage.h"
#include "host_rom_library.h"
#include "macronix_flash.h"
#include "rtc.h"
#include "state_storage.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <span>
#include <stdexcept>
#include <system_error>

namespace battery_backup
{
	namespace
	{
		namespace fs = std::filesystem;
		using bytes = std::vector<uint8_t>;
		constexpr std::array<uint8_t, 8> magic = {'G','B','B','A','C','K',1,0};
		// Bounds also cover recoverable invalid pre-restore files, not just
		// valid mapper payloads. Refuse rather than discard oversized data.
		constexpr std::array<size_t, 3> limits = {2 * 1024 * 1024, 4096, 2 * 1024 * 1024};
		constexpr size_t archive_limit = limits[0] + limits[1] + limits[2] + 256;
		constexpr size_t catalog_limit = 512;
		struct payload
		{
			bool present = false;
			bytes data;
			bool operator==(const payload&) const = default;
		};
		using payloads = std::array<payload, 3>;
		struct target
		{
			fs::path rom, directory, source, patch;
			std::string key, title;
			cart_persistence_info layout;
			std::array<fs::path, 3> paths;
		};
		struct record
		{
			std::string key;
			cart_persistence_info layout;
			int64_t saved_at = 0;
			bool safety = false;
			payloads files;
			uint64_t checksum = 0;
		};

		bool fail(std::string& error, const std::string& message)
		{
			error = message; return false;
		}

		// Treat symlinks, directory entries, and any inspection error as
		// errors, not as absent files. Writable files must be unaliased.
		bool absent(const fs::path& path, bool& missing, std::string& error)
		{
			std::error_code ec;
			const auto status = fs::symlink_status(path, ec);
			missing = status.type() == fs::file_type::not_found &&
				(!ec || ec == std::errc::no_such_file_or_directory);
			if (missing) return true;
			if (ec || status.type() == fs::file_type::none || status.type() == fs::file_type::unknown)
				return fail(error, "Cannot inspect " + host_path_to_utf8(path));
			return true;
		}

		bool read_file(const fs::path& path, size_t limit, bool writable, payload& result, std::string& error)
		{
			bool missing = false;
			if (!absent(path, missing, error)) return false;
			if (missing) { result = {}; return true; }
			std::error_code ec;
			if (!fs::is_regular_file(fs::symlink_status(path, ec)) || ec)
				return fail(error, "Not a regular file: " + host_path_to_utf8(path));
			if (writable && (fs::hard_link_count(path, ec) != 1 || ec))
				return fail(error, "Refusing an aliased battery file: " + host_path_to_utf8(path));
			std::ifstream file(path, std::ios::binary | std::ios::ate);
			if (!file) return fail(error, "Cannot read " + host_path_to_utf8(path));
			const auto length = file.tellg();
			if (length < 0 || length > std::streamoff(limit))
				return fail(error, "Battery file exceeds safe backup size: " + host_path_to_utf8(path));
			payload next;
			next.present = true;
			next.data.resize(size_t(length));
			file.seekg(0);
			if ((!next.data.empty() && !file.read(reinterpret_cast<char*>(next.data.data()), std::streamsize(next.data.size()))) ||
				file.peek() != std::char_traits<char>::eof() || file.bad())
				return fail(error, "File changed or could not be read: " + host_path_to_utf8(path));
			result = std::move(next);
			return true;
		}

		bool applies(const cart_persistence_info& layout, size_t i)
		{
			return i == 0 ? layout.sram_size != 0 : i == 1 ? layout.rtc != rtc_record_kind::none :
				layout.flash != cart_flash_kind::none;
		}

		bool validate(const cart_persistence_info& layout, size_t i, const payload& file, std::string& error)
		{
			if (!applies(layout, i)) return !file.present || fail(error, "Unexpected battery file for this mapper");
			if (!file.present) return true; // Explicit absence is a part of a complete snapshot.
			if (i == 0) return file.data.size() == layout.sram_size ||
				fail(error, "SRAM/EEPROM size does not match the cartridge");
			if (i == 1) return rtc_validate_record(file.data, layout.rtc, error);
			return macronix_validate_flash(file.data) || fail(error, "Invalid flash length or protection byte");
		}

		bool describe(const cart_persistence_info& layout, const payloads& files, std::array<file_info, 3>& result)
		{
			bool valid = true;
			for (size_t i = 0; i < files.size(); ++i)
			{
				auto& info = result[i];
				info = {applies(layout, i), files[i].present, false, files[i].data.size(), {}};
				info.valid = validate(layout, i, files[i], info.error);
				valid &= info.valid;
			}
			return valid;
		}

		bool get_target(const std::string& path, const std::string& patch, target& out, std::string& error)
		{
			if (path.empty()) return fail(error, "Select a ROM first");
			std::error_code ec;
			out.source = fs::absolute(host_path_from_utf8(path), ec);
			out.rom = out.source;
			if (ec) return fail(error, "Invalid ROM path");
			cart_file_info info;
			if (patch.empty())
			{
				if (!cart_inspect(host_path_to_utf8(out.source).c_str(), info))
					return fail(error, "Cannot validate the selected ROM or GB Memory map");
			}
			else
			{
				out.patch = fs::absolute(host_path_from_utf8(patch), ec);
				if (ec) return fail(error, "Invalid patch path");
				if (!cart_inspect_patched(host_path_to_utf8(out.source).c_str(),
					host_path_to_utf8(out.patch).c_str(), info, out.rom, error))
					return false;
			}
			out.key = host_rom_identity::from_hash(info.size, info.content_hash, info.map_hash);
			out.title = info.title.empty() ? host_path_to_utf8(out.rom.filename()) : info.title;
			out.layout = info.persistence;
			out.paths = {cart_sidecar_path(out.rom, cart_sidecar::sram),
				cart_sidecar_path(out.rom, cart_sidecar::rtc), cart_sidecar_path(out.rom,
					info.persistence.flash == cart_flash_kind::inferred ? cart_sidecar::inferred_flash : cart_sidecar::flash)};
			out.directory = out.rom;
			out.directory += ".backups";
			if (!applies(out.layout, 0) && !applies(out.layout, 1) && !applies(out.layout, 2))
				return fail(error, "This cartridge has no battery-backed storage");
			return true;
		}

		bool read_live(const target& t, payloads& files, std::string& error)
		{
			if (!t.patch.empty() && !rom_patch::storage_safe(t.rom, t.source, t.patch, false))
				return fail(error, "Unsafe patched-ROM persistence directory.");
			const std::array protected_paths = {t.rom, cart_sidecar_path(t.rom, cart_sidecar::map),
				cart_sidecar_path(t.rom, cart_sidecar::state), cart_sidecar_path(t.rom, cart_sidecar::cheats),
				cart_sidecar_path(t.rom, t.layout.flash == cart_flash_kind::inferred ? cart_sidecar::flash : cart_sidecar::inferred_flash)};
			for (size_t i = 0; i < files.size(); ++i)
			{
				if (!applies(t.layout, i)) continue;
				for (const auto& path : protected_paths)
					if (host_paths_alias(t.paths[i], path))
						return fail(error, "Battery path aliases a protected file: " + host_path_to_utf8(t.paths[i]));
				for (size_t j = 0; j < files.size(); ++j)
					if (j != i && host_paths_alias(t.paths[i], t.paths[j]))
						return fail(error, "Battery sidecars alias one another");
				if (!read_file(t.paths[i], limits[i], true, files[i], error)) return false;
			}
			return true;
		}

		void number(bytes& data, uint64_t value, unsigned width)
		{
			for (unsigned i = 0; i < width; ++i) data.push_back(uint8_t(value >> (8 * i)));
		}
		bool number(std::span<const uint8_t>& data, uint64_t& value, unsigned width)
		{
			if (data.size() < width) return false;
			value = 0;
			for (unsigned i = 0; i < width; ++i) value |= uint64_t(data[i]) << (8 * i);
			data = data.subspan(width);
			return true;
		}

		// GBBACK v1, little-endian: magic[8], mapper/RTC/flash/map[4],
		// expected SRAM bytes[4], UTC seconds[8], safety/presence[2],
		// ROM key length[2], SRAM/RTC/flash lengths[12], ROM key,
		// the three raw file payloads in fixed order, FNV-1a checksum[8].
		// No paths are serialized; a corrupt original in a safety archive
		// remains recoverable as raw bytes but is not a valid restore target.
		bytes encode(const record& r)
		{
			bytes data(magic.begin(), magic.end());
			number(data, r.layout.mapper, 1);
			number(data, uint8_t(r.layout.rtc), 1);
			number(data, uint8_t(r.layout.flash), 1);
			number(data, r.layout.gb_memory, 1);
			number(data, r.layout.sram_size, 4);
			number(data, uint64_t(r.saved_at), 8);
			number(data, r.safety, 1);
			unsigned mask = 0;
			for (size_t i = 0; i < r.files.size(); ++i) if (r.files[i].present) mask |= 1u << i;
			number(data, mask, 1);
			number(data, r.key.size(), 2);
			for (const auto& file : r.files) number(data, file.data.size(), 4);
			data.insert(data.end(), r.key.begin(), r.key.end());
			for (const auto& file : r.files) data.insert(data.end(), file.data.begin(), file.data.end());
			number(data, state_storage::hash(data.data(), data.size()), 8);
			return data;
		}

		bool decode(const bytes& bytes, record& out, std::string& error)
		{
			if (bytes.size() < 48 || !std::equal(magic.begin(), magic.end(), bytes.begin()))
				return fail(error, "Invalid or unsupported GoodBoy battery backup");
			std::span<const uint8_t> data(bytes);
			auto tail = data.last(8);
			number(tail, out.checksum, 8);
			data = data.first(data.size() - 8);
			if (out.checksum != state_storage::hash(data.data(), data.size()))
				return fail(error, "Battery backup checksum mismatch");
			data = data.subspan(8);
			uint64_t mapper, rtc, flash, gb_memory, sram, stamp, safety, mask, key_length;
			if (!number(data, mapper, 1) || !number(data, rtc, 1) || !number(data, flash, 1) ||
				!number(data, gb_memory, 1) || !number(data, sram, 4) || !number(data, stamp, 8) ||
				!number(data, safety, 1) || !number(data, mask, 1) || !number(data, key_length, 2) ||
				rtc > uint8_t(rtc_record_kind::tpp1) || flash > uint8_t(cart_flash_kind::inferred) ||
				gb_memory > 1 || sram > limits[0] || stamp == 0 || stamp > 253402300799ULL ||
				safety > 1 || mask > 7 || key_length == 0 || key_length > 50)
				return fail(error, "Invalid battery backup metadata");
			out.layout = {uint8_t(mapper), size_t(sram), rtc_record_kind(rtc), cart_flash_kind(flash), gb_memory != 0};
			out.saved_at = int64_t(stamp);
			out.safety = safety != 0;
			std::array<uint64_t, 3> sizes{};
			for (size_t i = 0; i < sizes.size(); ++i)
				if (!number(data, sizes[i], 4) || sizes[i] > limits[i] ||
					(!(mask & (1u << i)) && sizes[i]) || ((mask & (1u << i)) && !applies(out.layout, i)))
					return fail(error, "Invalid battery backup file set");
			if (data.size() != key_length + sizes[0] + sizes[1] + sizes[2])
				return fail(error, "Truncated or trailing battery backup data");
			out.key.assign(reinterpret_cast<const char*>(data.data()), size_t(key_length));
			if (!host_rom_identity::valid_key(out.key)) return fail(error, "Invalid backup ROM identity");
			data = data.subspan(size_t(key_length));
			for (size_t i = 0; i < sizes.size(); ++i)
			{
				out.files[i].present = (mask & (1u << i)) != 0;
				out.files[i].data.assign(data.begin(), data.begin() + size_t(sizes[i]));
				data = data.subspan(size_t(sizes[i]));
			}
			return true;
		}

		bool read_archive(const target& t, const fs::path& path, record& out, std::string& error)
		{
			// A portable archive may live anywhere, but never treat an
			// active sidecar or the selected ROM/map as a backup file.
			for (const auto kind : {cart_sidecar::sram, cart_sidecar::rtc, cart_sidecar::flash,
				cart_sidecar::inferred_flash, cart_sidecar::map, cart_sidecar::state, cart_sidecar::cheats})
				if (host_paths_alias(path, cart_sidecar_path(t.rom, kind)))
					return fail(error, "Backup path aliases a cartridge sidecar");
			if (host_paths_alias(path, t.rom) || host_paths_alias(path, t.source) ||
				(!t.patch.empty() && host_paths_alias(path, t.patch))) return fail(error, "Backup path aliases the ROM or patch");
			payload file;
			if (!read_file(path, archive_limit, false, file, error)) return false;
			if (!file.present) return fail(error, "Backup file is missing");
			if (!decode(file.data, out, error)) return false;
			if (t.key != out.key || t.layout != out.layout)
				return fail(error, "Backup ROM identity or mapper layout does not match the selected ROM");
			return true;
		}

		bool directory(const fs::path& path, bool create, bool& exists, std::string& error)
		{
			bool missing;
			if (!absent(path, missing, error)) return false;
			if (missing && !create) { exists = false; return true; }
			std::error_code ec;
			if (missing) fs::create_directory(path, ec);
			if (ec || !fs::is_directory(fs::symlink_status(path, ec)) || ec)
				return fail(error, "Cannot use battery backup directory: " + host_path_to_utf8(path));
			exists = true;
			return true;
		}

		// Exclusive directory ownership, including on Windows. Do not remove
		// another instance's lock or an abandoned recovery transaction.
		class reservation
		{
			fs::path path_;
			bool cleanup_ = false;
		public:
			reservation() = default;
			reservation(const reservation&) = delete;
			reservation& operator=(const reservation&) = delete;
			~reservation() { if (cleanup_) { std::error_code ec; fs::remove_all(path_, ec); } }
			bool make(const fs::path& path)
			{
				std::error_code ec;
				if (!fs::create_directory(path, ec)) return false;
				path_ = path; cleanup_ = true; return true;
			}
			const fs::path& path() const { return path_; }
			void retain() { cleanup_ = false; }
		};

		bool write_file(const fs::path& path, const bytes& data, std::string& error)
		{
			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			if (!out || (!data.empty() && !out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()))))
				return fail(error, "Cannot write " + host_path_to_utf8(path));
			out.close();
			return bool(out) || fail(error, "Cannot finish writing " + host_path_to_utf8(path));
		}

		int64_t timestamp()
		{
			const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
				std::chrono::system_clock::now().time_since_epoch()).count();
			if (seconds <= 0 || seconds > 253402300799LL) throw std::runtime_error("Invalid system time for battery backup");
			return seconds;
		}
		std::string time_label(int64_t seconds)
		{
			auto label = host_rom_library::display_time(seconds);
			std::replace(label.begin(), label.end(), ':', '-');
			std::replace(label.begin(), label.end(), ' ', '_');
			return label + "-" + (seconds % 60 < 10 ? "0" : "") + std::to_string(seconds % 60);
		}

		bool save_archive(const target& t, const payloads& files, bool safety, fs::path& path, std::string& error)
		{
			const auto now = timestamp();
			const auto base = std::string(safety ? "before-restore-" : "backup-") + time_label(now);
			reservation slot;
			for (unsigned i = 0; i < 1000; ++i)
				if (slot.make(t.directory / (base + "-" + std::to_string(i)))) break;
			if (slot.path().empty()) return fail(error, "Cannot reserve a new battery backup");
			auto temp = slot.path() / "pending";
			const auto encoded = encode({t.key, t.layout, now, safety, files});
			if (!write_file(temp, encoded, error)) return false;
			payload verified;
			if (!read_file(temp, archive_limit, true, verified, error) ||
				!verified.present || verified.data != encoded)
				return fail(error, "Could not verify the completed battery backup");
			// Publish only the completed archive, never overwrite a prior backup.
			path = slot.path() / "backup.gbbackup";
			std::error_code ec;
			fs::rename(temp, path, ec);
			if (ec) return fail(error, "Cannot publish battery backup");
			slot.retain();
			return true;
		}

		void list_archives(const target& t, catalog& result)
		{
			bool exists;
			std::string error;
			if (!directory(t.directory, false, exists, error))
			{
				if (result.error.empty()) result.error = error;
				return;
			}
			if (!exists) return;
			std::error_code ec;
			size_t visited = 0;
			for (fs::directory_iterator it(t.directory, ec), end; !ec && it != end; it.increment(ec))
			{
				if (++visited > 4096 || result.archives.size() == catalog_limit)
				{
					result.truncated = true;
					break;
				}
				std::error_code entry_error;
				if (!fs::is_directory(it->symlink_status(entry_error)) || entry_error) continue;
				auto file = it->path() / "backup.gbbackup";
				if (!fs::is_regular_file(fs::symlink_status(file, entry_error)) || entry_error) continue;
				result.archives.push_back({host_path_to_utf8(file), host_path_to_utf8(it->path().filename())});
			}
			if (ec && result.error.empty()) result.error = "Cannot list all battery backups";
			std::sort(result.archives.begin(), result.archives.end(), [](const archive_info& a, const archive_info& b) {
				return a.label > b.label; });
		}

		void inspect_archive(const target& t, catalog& result, record& selected)
		{
			result.archive_valid = false;
			result.archive_error.clear();
			result.archive_hash = 0;
			result.saved_at = 0;
			result.safety = false;
			result.saved = {};
			if (result.archive.empty()) return;
			if (!read_archive(t, host_path_from_utf8(result.archive), selected, result.archive_error)) return;
			result.saved_at = selected.saved_at;
			result.safety = selected.safety;
			result.archive_hash = selected.checksum;
			result.archive_valid = describe(t.layout, selected.files, result.saved);
			if (!result.archive_valid) result.archive_error = "Backup contains invalid battery data (retained for manual recovery)";
		}

		bool perform(const request& command, const target& t, const payloads& original, const record& selected,
			catalog& result)
		{
			if (command.expected_key != t.key) return fail(result.error, "ROM changed since inspection; refresh the selection");
			const bool restore = command.operation == action::restore;
			if (restore && (!result.archive_valid || selected.checksum != command.expected_archive))
				return fail(result.error, "Selected backup is invalid or changed; inspect it again");
			if (!restore && (!result.current_valid || std::none_of(original.begin(), original.end(),
				[](const payload& f) { return f.present; })))
				return fail(result.error, "No valid saved battery files to back up");
			if (!t.patch.empty() && !rom_patch::storage_safe(t.rom, t.source, t.patch, true))
				return fail(result.error, "Cannot use patched-ROM persistence directory.");
			// Lock across backup managers for same-stem SRAM paths; normal
			// emulation never waits for this lock or uses it as a save path.
			auto lock_path = cart_sidecar_path(t.rom, cart_sidecar::sram);
			lock_path += ".backup-lock";
			reservation lock;
			if (!lock.make(lock_path)) return fail(result.error, "Battery backup is locked or the directory is unwritable: " + host_path_to_utf8(lock_path));
			bool exists;
			if (!directory(t.directory, true, exists, result.error)) return false;
			// Recheck the live files after acquiring the lock.
			payloads current;
			if (!read_live(t, current, result.error)) return false;
			if (current != original) return fail(result.error, "Battery files changed since inspection; close other instances and refresh");
			fs::path archive;
			if (!restore)
			{
				if (!save_archive(t, current, false, archive, result.error)) return false;
				result.archive = host_path_to_utf8(archive);
				result.message = "Backup created: " + result.archive;
				return true;
			}
			reservation staging;
			if (!staging.make(t.directory / ".restore-staging"))
				return fail(result.error, "A restore staging directory already exists or cannot be created. Check for recovery files.");
			std::vector<detail::replacement> changes;
			for (size_t i = 0; i < current.size(); ++i)
			{
				if (!applies(t.layout, i) || current[i] == selected.files[i]) continue;
				const auto previous = staging.path() / ("old-" + std::to_string(i));
				const auto staged = staging.path() / ("new-" + std::to_string(i));
				auto permissions = fs::perms::unknown;
				if (current[i].present)
				{
					std::error_code ec;
					permissions = fs::status(t.paths[i], ec).permissions();
					if (ec) return fail(result.error, "Cannot read battery-file permissions");
					const auto writable = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
					if ((permissions & writable) == fs::perms::none)
						return fail(result.error, "Battery file is read-only: " + host_path_to_utf8(t.paths[i]));
				}
				if (selected.files[i].present)
				{
					if (!write_file(staged, selected.files[i].data, result.error)) return false;
					if (current[i].present && permissions != fs::perms::unknown)
					{
						std::error_code ec;
						fs::permissions(staged, permissions, ec);
						if (ec) return fail(result.error, "Cannot preserve battery-file permissions");
					}
				}
				changes.push_back({t.paths[i], previous, staged, current[i].present, selected.files[i].present});
			}
			if (!save_archive(t, current, true, archive, result.error)) return false;
			result.message = "Safety backup: " + host_path_to_utf8(archive);
			// Original identity/map and exact files must still agree before the
			// first rename. The archive is already safely published.
			target rechecked;
			payloads rechecked_files;
			if (!get_target(host_path_to_utf8(t.source), host_path_to_utf8(t.patch), rechecked, result.error) || rechecked.key != t.key ||
				rechecked.layout != t.layout || !read_live(t, rechecked_files, result.error) || rechecked_files != current)
				return fail(result.error, "ROM, map or battery files changed; restore not performed. " + result.message);
			bool rollback_ok = true;
			if (!detail::install(changes, rollback_ok, result.error))
			{
				if (!rollback_ok)
				{
					staging.retain();
					result.error += " Recovery files retained at " + host_path_to_utf8(staging.path()) + ".";
				}
				result.error += " " + result.message;
				return false;
			}
			result.message = "Restored battery files. " + result.message;
			std::error_code cleanup_error;
			fs::remove_all(staging.path(), cleanup_error);
			if (cleanup_error)
			{
				staging.retain();
				result.message += " Remove remaining staging files after reviewing " +
					host_path_to_utf8(staging.path()) + ".";
			}
			else staging.retain(); // already removed; destructor must not touch a later transaction
			return true;
		}
	}

	namespace detail
	{
		bool install(const std::vector<replacement>& files, bool& rollback_ok, std::string& error)
		{
			// Each move goes to an absent, explicitly reserved destination.
			// Never fall back to truncating a live file. On an error roll back
			// in reverse order, keeping the safety archive independently.
			struct progress { bool moved_old = false, moved_new = false; };
			std::vector<progress> done(files.size());
			auto move = [&](const fs::path& from, const fs::path& to) {
				bool missing;
				std::string ignored;
				if (!absent(to, missing, ignored) || !missing) return false;
				std::error_code ec;
				fs::rename(from, to, ec);
				return !ec;
			};
			rollback_ok = true;
			for (size_t i = 0; i < files.size(); ++i)
			{
				const auto& file = files[i];
				bool missing;
				if (!absent(file.target, missing, error) || missing == file.had_previous ||
					(file.had_previous && !move(file.target, file.previous)))
					goto rollback;
				done[i].moved_old = file.had_previous;
				if (file.has_replacement && !move(file.staged, file.target)) goto rollback;
				done[i].moved_new = file.has_replacement;
				continue;
			rollback:
				error = "Battery restore failed; rolling back file replacements.";
				for (size_t n = i + 1; n > 0; --n)
				{
					const size_t j = n - 1;
					const auto& f = files[j];
					if (done[j].moved_new && !move(f.target, f.staged)) rollback_ok = false;
					if (done[j].moved_old && !move(f.previous, f.target)) rollback_ok = false;
				}
				if (rollback_ok) error += " Original files restored.";
				return false;
			}
			return true;
		}
	}

	catalog execute(const request& command)
	{
		catalog result;
		result.rom = command.rom;
		result.patch = command.patch;
		result.archive = command.archive;
		try
		{
			target t;
			if (!get_target(command.rom, command.patch, t, result.error)) return result;
			result.rom = host_path_to_utf8(t.source);
			result.patch = host_path_to_utf8(t.patch);
			result.title = t.title;
			result.key = t.key;
			result.directory = host_path_to_utf8(t.directory);
			result.layout = t.layout;
			result.target_valid = true;
			payloads current;
			result.current_readable = read_live(t, current, result.error);
			if (result.current_readable) result.current_valid = describe(t.layout, current, result.current);
			record selected;
			inspect_archive(t, result, selected);
			if (command.operation != action::inspect && result.current_readable)
			{
				if (perform(command, t, current, selected, result))
				{
					current = {};
					result.current_readable = read_live(t, current, result.error);
					if (result.current_readable) result.current_valid = describe(t.layout, current, result.current);
					record refreshed;
					inspect_archive(t, result, refreshed);
				}
			}
			list_archives(t, result);
		}
		catch (const std::exception& e) { result.error = std::string("Battery backup: ") + e.what(); }
		return result;
	}
}
