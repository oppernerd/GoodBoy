#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

// The actual adapter fields are fixed-width, NUL-padded ASCII. The
// extra byte in each host buffer is for the frontend's terminating NUL.
struct gb_mobile_profile
{
	std::array<char, 33> login = {"g000000000"};
	std::array<char, 31> email = {"goodboy@local.invalid"};
	std::array<char, 21> smtp = {"mail.local.invalid"};
	std::array<char, 25> pop = {"pop.local.invalid"};
	bool operator==(const gb_mobile_profile&) const = default;
};

namespace gb_mobile_eeprom
{
	using image = std::array<uint8_t, 256>;

	inline void checksum(image& bytes)
	{
		uint16_t sum = 0;
		for (unsigned i = 0; i < 0xBE; ++i) sum = uint16_t(sum + bytes[i]);
		bytes[0xBE] = uint8_t(sum >> 8);
		bytes[0xBF] = uint8_t(sum);
	}

	template<size_t N>
	inline void read_field(const image& bytes, size_t offset, std::array<char, N>& field)
	{
		field.fill(0);
		for (size_t i = 0; i + 1 < N && bytes[offset + i]; ++i)
		{
			const auto ch = bytes[offset + i];
			field[i] = ch >= 0x20 && ch <= 0x7E ? char(ch) : '?';
		}
	}

	inline gb_mobile_profile fields(const image& bytes)
	{
		gb_mobile_profile profile;
		read_field(bytes, 0x0C, profile.login);
		read_field(bytes, 0x2C, profile.email);
		read_field(bytes, 0x4A, profile.smtp);
		read_field(bytes, 0x5E, profile.pop);
		return profile;
	}

	template<size_t N>
	inline bool valid_field(const std::array<char, N>& value)
	{
		const auto end = std::find(value.begin(), value.end(), '\0');
		return end != value.begin() && end != value.end() &&
			std::all_of(value.begin(), end, [](unsigned char ch) { return ch > 0x20 && ch < 0x7F; });
	}

	inline bool valid(const gb_mobile_profile& p)
	{
		return valid_field(p.login) && valid_field(p.email) && valid_field(p.smtp) && valid_field(p.pop);
	}

	template<size_t N>
	inline void write_field(image& bytes, size_t offset, const std::array<char, N>& value)
	{
		std::fill_n(bytes.begin() + offset, N - 1, uint8_t(0));
		std::copy(value.begin(), std::find(value.begin(), value.end(), '\0'), bytes.begin() + offset);
	}

	inline void apply_profile(image& bytes, const gb_mobile_profile& p)
	{
		write_field(bytes, 0x0C, p.login);
		write_field(bytes, 0x2C, p.email);
		write_field(bytes, 0x4A, p.smtp);
		write_field(bytes, 0x5E, p.pop);
		checksum(bytes);
	}

	inline image defaults(const std::array<uint8_t, 4>& address = {127, 0, 0, 1})
	{
		image bytes{};
		bytes[0] = 'M'; bytes[1] = 'A'; bytes[2] = 0x81;
		std::copy(address.begin(), address.end(), bytes.begin() + 4);
		std::copy(address.begin(), address.end(), bytes.begin() + 8);
		for (size_t offset : {0x76u, 0x8Eu, 0xA6u})
			std::fill_n(bytes.begin() + offset, 8, uint8_t(0xFF));
		bytes[0x76] = 0xA9; bytes[0x77] = 0x67; bytes[0x78] = 0x7F;
		constexpr std::string_view dial = "DION PDC/CDMAONE";
		std::copy(dial.begin(), dial.end(), bytes.begin() + 0x7E);
		apply_profile(bytes, gb_mobile_profile{});
		return bytes;
	}

	// The storage checksum is independent of the adapter's own checksum:
	// Mobile Trainer may write a profile in several commands, including
	// temporarily unregistered or incomplete images. Preserve every byte.
	inline constexpr std::array<uint8_t, 8> file_magic = {'G','B','M','O','B','I','L',1};
	inline uint32_t storage_hash(const image& bytes)
	{
		uint32_t hash = 2166136261u;
		for (auto byte : bytes) hash = (hash ^ byte) * 16777619u;
		return hash;
	}

	enum class load_result { missing, loaded, error };

	inline load_result load(const std::filesystem::path& path, image& bytes)
	{
		std::error_code ec;
		const auto status = std::filesystem::symlink_status(path, ec);
		if (status.type() == std::filesystem::file_type::not_found &&
			(!ec || ec == std::errc::no_such_file_or_directory)) return load_result::missing;
		if (ec || !std::filesystem::is_regular_file(status)) return load_result::error;
		std::ifstream in(path, std::ios::binary);
		std::array<uint8_t, 8> magic{};
		image next{};
		std::array<uint8_t, 4> hash{};
		in.read(reinterpret_cast<char*>(magic.data()), std::streamsize(magic.size()));
		in.read(reinterpret_cast<char*>(next.data()), std::streamsize(next.size()));
		in.read(reinterpret_cast<char*>(hash.data()), std::streamsize(hash.size()));
		if (!in || magic != file_magic || in.peek() != std::char_traits<char>::eof() || in.bad())
			return load_result::error;
		const auto expected = uint32_t(hash[0]) | (uint32_t(hash[1]) << 8) |
			(uint32_t(hash[2]) << 16) | (uint32_t(hash[3]) << 24);
		if (storage_hash(next) != expected) return load_result::error;
		bytes = next;
		return load_result::loaded;
	}

	// A sibling temporary directory serializes writers from different
	// emulator instances. Never truncate the previous image; also refuse
	// a stale writer or a damaged/external replacement.
	inline bool save(const std::filesystem::path& path, const image& bytes,
		const std::optional<image>& previous, std::string& error)
	{
		auto temporary = path;
		temporary += ".tmp";
		std::error_code ec;
		if (!std::filesystem::create_directory(temporary, ec))
		{
			error = "Cannot acquire Mobile Adapter EEPROM file for writing (another writer or an unfinished temporary directory).";
			return false;
		}
		struct cleanup
		{
			std::filesystem::path path;
			~cleanup() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
		} guard{temporary};
#ifndef _WIN32
		std::filesystem::permissions(temporary, std::filesystem::perms::owner_all,
			std::filesystem::perm_options::replace, ec);
		if (ec) { error = "Cannot protect temporary Mobile Adapter EEPROM directory."; return false; }
#endif
		image current{};
		const auto found = load(path, current);
		if ((previous && (found != load_result::loaded || current != *previous)) ||
			(!previous && found != load_result::missing))
		{
			error = "Mobile Adapter EEPROM changed on disk or is unreadable. Previous file was not overwritten.";
			return false;
		}
		const auto file = temporary / "eeprom";
		const auto hash = storage_hash(bytes);
		const std::array<uint8_t, 4> encoded{uint8_t(hash), uint8_t(hash >> 8), uint8_t(hash >> 16), uint8_t(hash >> 24)};
		{
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(file_magic.data()), std::streamsize(file_magic.size()));
			out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
			out.write(reinterpret_cast<const char*>(encoded.data()), std::streamsize(encoded.size()));
			out.close();
			if (!out) { error = "Cannot write Mobile Adapter EEPROM."; return false; }
		}
#ifndef _WIN32
		std::filesystem::permissions(file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
			std::filesystem::perm_options::replace, ec);
		if (ec) { error = "Cannot protect Mobile Adapter EEPROM file."; return false; }
#endif
		std::filesystem::rename(file, path, ec);
		if (ec) { error = "Cannot replace Mobile Adapter EEPROM. Previous file was not removed."; return false; }
		return true;
	}
}
