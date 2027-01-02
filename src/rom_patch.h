#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

// Host-only staging. No cartridge or emulation state is touched here.
// A separate limit keeps patch expansion bounded even on 32-bit hosts.
namespace rom_patch
{
	inline constexpr size_t image_limit = 64 * 1024 * 1024;
	inline constexpr size_t patch_limit = 64 * 1024 * 1024;
	inline uint32_t crc32(std::span<const uint8_t> bytes)
	{
		static constexpr auto table = [] {
			std::array<uint32_t, 256> t{};
			for (uint32_t i = 0; i < t.size(); ++i)
			{
				uint32_t n = i;
				for (int b = 0; b < 8; ++b) n = (n >> 1) ^ ((n & 1) ? 0xEDB88320u : 0);
				t[i] = n;
			}
			return t;
		}();
		uint32_t crc = 0xFFFFFFFFu;
		for (auto b : bytes) crc = (crc >> 8) ^ table[(crc ^ b) & 255];
		return ~crc;
	}
	inline bool fail(std::string& error, const char* message) { error = message; return false; }

	inline bool ips(std::span<const uint8_t> source, std::span<const uint8_t> patch,
		std::vector<uint8_t>& target, std::string& error)
	{
		target.assign(source.begin(), source.end());
		size_t pos = 5, expanded = 0;
		auto be = [&](size_t n) {
			size_t value = 0;
			while (n--) value = (value << 8) | patch[pos++];
			return value;
		};
		while (patch.size() - pos >= 3)
		{
			const size_t offset = be(3);
			if (offset == 0x454F46) // EOF, optionally followed by final size
			{
				if (pos == patch.size()) return true;
				if (patch.size() - pos != 3) return fail(error, "Invalid IPS EOF trailer.");
				target.resize(be(3));
				return true;
			}
			if (patch.size() - pos < 2) return fail(error, "Truncated IPS record.");
			size_t count = be(2);
			const bool rle = count == 0;
			uint8_t value = 0;
			if (rle)
			{
				if (patch.size() - pos < 3) return fail(error, "Truncated IPS RLE record.");
				count = be(2); value = patch[pos++];
				if (!count) return fail(error, "Empty IPS RLE record.");
			}
			else if (count > patch.size() - pos) return fail(error, "Truncated IPS literal record.");
			if (offset > image_limit || count > image_limit - offset)
				return fail(error, "IPS record exceeds image limit.");
			// Even many overlapping RLE records cannot request unbounded work.
			if (count > image_limit * 4 - expanded) return fail(error, "IPS expanded records exceed work limit.");
			expanded += count;
			if (target.size() < offset + count) target.resize(offset + count);
			if (rle) std::fill_n(target.begin() + offset, count, value);
			else { std::copy_n(patch.begin() + pos, count, target.begin() + offset); pos += count; }
		}
		return fail(error, "Missing IPS EOF marker.");
	}

	inline bool bps(std::span<const uint8_t> source, std::span<const uint8_t> patch,
		std::vector<uint8_t>& target, std::string& error)
	{
		if (patch.size() < 16) return fail(error, "Truncated BPS patch.");
		const size_t end = patch.size() - 12;
		auto le = [&](size_t p) {
			return uint32_t(patch[p]) | (uint32_t(patch[p+1]) << 8) |
				(uint32_t(patch[p+2]) << 16) | (uint32_t(patch[p+3]) << 24);
		};
		if (crc32(patch.first(patch.size()-4)) != le(end+8)) return fail(error, "BPS patch CRC mismatch.");
		if (crc32(source) != le(end)) return fail(error, "BPS source ROM CRC mismatch.");
		size_t pos = 4;
		// BPS uses a biased base-128 encoding, not standard LEB128.
		auto number = [&](uint64_t& value) {
			value = 0;
			uint64_t shift = 1;
			constexpr auto max = (std::numeric_limits<uint64_t>::max)();
			while (pos < end)
			{
				const uint8_t b = patch[pos++];
				const uint64_t digit = b & 127;
				if (digit > (max - value) / shift) return false;
				value += digit * shift;
				if (b & 128) return true;
				if (shift > max / 128) return false;
				shift *= 128;
				if (shift > max - value) return false;
				value += shift;
			}
			return false;
		};
		uint64_t source_size, target_size, metadata;
		if (!number(source_size) || !number(target_size) || !number(metadata) ||
			source_size != source.size() || target_size > image_limit || metadata > end - pos)
			return fail(error, "Invalid BPS sizes or metadata.");
		pos += size_t(metadata);
		target.resize(size_t(target_size));
		size_t written = 0, source_offset = 0, target_offset = 0;
		auto relative = [&](size_t& offset, size_t limit) {
			uint64_t code;
			if (!number(code)) return false;
			const uint64_t magnitude = code >> 1;
			if (code & 1)
			{
				if (magnitude > offset) return false;
				offset -= size_t(magnitude);
			}
			else
			{
				if (offset > limit || magnitude > limit - offset) return false;
				offset += size_t(magnitude);
			}
			return offset <= limit;
		};
		while (pos < end)
		{
			uint64_t command;
			if (!number(command)) return fail(error, "Invalid BPS command.");
			const uint64_t length = (command >> 2) + 1;
			if (length > target.size() - written) return fail(error, "BPS command exceeds target.");
			const size_t count = size_t(length);
			switch (command & 3)
			{
			case 0: // SourceRead at current target position
				if (written > source.size() || count > source.size() - written) return fail(error, "BPS SourceRead exceeds source.");
				std::copy_n(source.begin() + written, count, target.begin() + written);
				break;
			case 1: // TargetRead literal bytes
				if (count > end - pos) return fail(error, "Truncated BPS TargetRead.");
				std::copy_n(patch.begin() + pos, count, target.begin() + written);
				pos += count;
				break;
			case 2: // SourceCopy, relative source cursor
				if (!relative(source_offset, source.size()) || count > source.size() - source_offset)
					return fail(error, "BPS SourceCopy exceeds source.");
				std::copy_n(source.begin() + source_offset, count, target.begin() + written);
				source_offset += count;
				break;
			case 3: // TargetCopy may overlap, but must start in written data
				if (!relative(target_offset, written) || target_offset >= written)
					return fail(error, "BPS TargetCopy reads unwritten data.");
				for (size_t i = 0; i < count; ++i) target[written + i] = target[target_offset++];
				break;
			}
			written += count;
		}
		if (written != target.size()) return fail(error, "Incomplete BPS target.");
		if (crc32(target) != le(end+4)) return fail(error, "BPS target CRC mismatch.");
		return true;
	}

	inline bool apply(std::span<const uint8_t> source, std::span<const uint8_t> patch,
		std::vector<uint8_t>& result, std::string& error)
	{
		error.clear();
		if (source.size() > image_limit || patch.size() > patch_limit)
			return fail(error, "ROM or patch exceeds the 64 MiB patch-loading limit.");
		try
		{
			std::vector<uint8_t> target;
			bool ok;
			if (patch.size() >= 5 && std::memcmp(patch.data(), "PATCH", 5) == 0)
				ok = ips(source, patch, target, error);
			else if (patch.size() >= 4 && std::memcmp(patch.data(), "BPS1", 4) == 0)
				ok = bps(source, patch, target, error);
			else return fail(error, "Unrecognized patch format; select IPS or BPS.");
			if (ok) result = std::move(target);
			return ok;
		}
		catch (const std::exception&) { return fail(error, "Insufficient memory for ROM patch."); }
	}
	inline bool load(const std::filesystem::path& path, std::vector<uint8_t>& image, std::string& error)
	{
		try
		{
			std::error_code ec;
			if (!std::filesystem::is_regular_file(path, ec)) return fail(error, "Patch is not a regular file.");
			std::ifstream file(path, std::ios::binary | std::ios::ate);
			const auto size = file ? file.tellg() : std::streampos(-1);
			if (size < 0 || size > std::streamoff(patch_limit)) return fail(error, "Cannot read patch or patch exceeds 64 MiB.");
			std::vector<uint8_t> patch{ }; patch.resize(size_t(size));
			file.seekg(0);
			if (!file.read(reinterpret_cast<char*>(patch.data()), std::streamsize(patch.size())))
				return fail(error, "Could not read complete patch.");
			return apply(image, patch, image, error);
		}
		catch (const std::exception&) { return fail(error, "Could not stage ROM patch."); }
	}
}
