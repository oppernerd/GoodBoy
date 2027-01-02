#include "state_storage.h"
#include "save_state.h"
#include <array>
#include <exception>
#include <cstdio>
#include <fstream>
#include <utility>

namespace state_storage
{
uint64_t hash(const uint8_t* bytes, std::size_t count)
{
	return hash_continue(hash_initial, bytes, count);
}

namespace
{
	// Little-endian GBSA: a versioned directory followed by slot payloads.
	// Version 1 has nine guest entries; version 2 appends a reserved
	// host-metadata entry. Guest payloads and their schemas are unchanged.
	constexpr uint32_t archive_magic = 0x41534247u; // "GBSA"
	constexpr uint32_t legacy_archive_version = 1, archive_version = 2;
	constexpr size_t legacy_header_size = 20 + slot_count * 18 + 8;
	constexpr size_t header_size = legacy_header_size + 18;
	// The first (unreleased) metadata schema contained thumbnails.
	// Version 2 contains exactly nine little-endian UTC timestamps.
	constexpr uint32_t metadata_version = 2;
	constexpr size_t metadata_size = slot_count * sizeof(int64_t);
	using timestamps = std::array<int64_t, slot_count>;
	bool valid_timestamp(int64_t value) { return value >= 0 && value <= 253402300799LL; }

	using entry = slot_key;
	struct directory
	{
		uint32_t version = archive_version;
		std::array<entry, slot_count> slots{};
		entry metadata;
		size_t payload_offset() const { return version == legacy_archive_version ? legacy_header_size : header_size; }
		size_t metadata_offset() const
		{
			size_t offset = payload_offset();
			for (const auto& e : slots) offset += e.length;
			return offset;
		}
	};
	using records = std::array<slot_record, slot_count>;

	std::filesystem::path archive_path(const std::filesystem::path& rom)
	{
		auto path = rom;
		path += ".state";
		return path;
	}

	void entry_fields(state_archive& ar, entry& e)
	{
		ar(e.schema_version, e.model, e.compatibility, e.length, e.checksum);
	}

	void directory_fields(state_archive& ar, uint32_t& magic,
		rom_identity& identity, directory& entries)
	{
		ar(magic, entries.version, identity.size, identity.hash);
		for (auto& e : entries.slots) entry_fields(ar, e);
		if (entries.version == archive_version) entry_fields(ar, entries.metadata);
	}

	bool read_directory(std::ifstream& in, rom_identity expected, directory& entries, std::string& error,
		bool strict_metadata = false)
	{
		const auto size = in.tellg();
		if (!in || size < std::streamoff(legacy_header_size))
		{
			error = "Save state archive is unreadable or has an invalid size.";
			return false;
		}

		// Read only the fixed prefix to determine the directory width.
		std::vector<uint8_t> header(8);
		in.seekg(0);
		in.read(reinterpret_cast<char*>(header.data()), std::streamsize(header.size()));
		uint32_t magic = 0, version = 0;
		state_archive prefix(state_archive::mode::read, header);
		prefix(magic, version);
		if (!in || !prefix.complete() || magic != archive_magic ||
			(version != legacy_archive_version && version != archive_version))
		{
			error = "Unsupported save state archive format or version.";
			return false;
		}
		const size_t bytes = version == legacy_archive_version ? legacy_header_size : header_size;
		if (size < std::streamoff(bytes))
		{
			error = "Save state archive directory is truncated.";
			return false;
		}
		header.resize(bytes);
		in.seekg(0);
		in.read(reinterpret_cast<char*>(header.data()), std::streamsize(header.size()));
		rom_identity identity{};
		uint64_t checksum = 0;
		state_archive reader(state_archive::mode::read, header);
		directory_fields(reader, magic, identity, entries);
		reader(checksum);
		if (!in || !reader.complete() || magic != archive_magic || entries.version != version)
		{
			error = "Unsupported save state archive format or version.";
			return false;
		}
		if (checksum != hash(header.data(), bytes - 8))
		{
			error = "Save state archive directory is damaged.";
			return false;
		}
		if (identity.size != expected.size || identity.hash != expected.hash)
		{
			error = "Save state archive belongs to a different ROM.";
			return false;
		}
		uint64_t total = bytes;
		for (const auto& e : entries.slots)
		{
			if (e.length > max_payload_size ||
				(e.length && !e.schema_version) ||
				(!e.length && (e.schema_version || e.model || e.compatibility || e.checksum)))
			{
				error = "Invalid save state slot directory.";
				return false;
			}
			total += e.length;
		}
		if (total > uint64_t(size) ||
			(version == legacy_archive_version && total != uint64_t(size)))
		{
			error = "Invalid save state archive length.";
			return false;
		}

		// A valid checksummed directory gives us all guest offsets. Ignore
		// an absent, truncated, unsupported or malformed metadata tail
		// without invalidating the preceding guest records or allocating
		// according to an unchecked metadata length.
		const auto& m = entries.metadata;
		if (version == archive_version &&
			(m.schema_version != metadata_version || m.model || m.compatibility ||
			 m.length != metadata_size ||
			 total + m.length != uint64_t(size)))
		{
			// Local archive recovery remains unchanged. A portable import
			// is an untrusted, self-contained file: reject damaged metadata
			// or trailing bytes rather than silently accepting a bad record.
			if (strict_metadata && (m != entry{} || total != uint64_t(size)))
			{
				error = "Invalid portable save state metadata directory or length.";
				return false;
			}
			entries.metadata = {};
		}
		return true;
	}

	// The directory is checked before seeking. Only the requested slot
	// is needed for a load; a corrupt payload elsewhere cannot block it.
	bool read_record(std::ifstream& in, const directory& entries, unsigned index,
		slot_record& result, std::string& error)
	{
		const auto& e = entries.slots[index];
		if (!e.length)
		{
			error = "Save state slot " + std::to_string(index + 1) + " is empty.";
			return false;
		}
		size_t offset = entries.payload_offset();
		for (unsigned i = 0; i < index; ++i) offset += entries.slots[i].length;
		slot_record next;
		next.schema_version = e.schema_version;
		next.model = e.model;
		next.compatibility = e.compatibility;
		next.payload.resize(e.length);
		in.seekg(std::streamoff(offset));
		in.read(reinterpret_cast<char*>(next.payload.data()), std::streamsize(next.payload.size()));
		if (!in || hash(next.payload.data(), next.payload.size()) != e.checksum)
		{
			error = "Save state slot " + std::to_string(index + 1) + " is damaged.";
			return false;
		}
		result = std::move(next);
		return true;
	}

	bool read_metadata(std::ifstream& in, const directory& entries, timestamps& result)
	{
		if (entries.version != archive_version || !entries.metadata.length) return false;
		std::vector<uint8_t> bytes(metadata_size);
		in.seekg(std::streamoff(entries.metadata_offset()));
		in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()));
		if (!in || hash(bytes.data(), bytes.size()) != entries.metadata.checksum) return false;
		timestamps next{};
		state_archive reader(state_archive::mode::read, bytes);
		for (auto& date : next) reader.checked(date, valid_timestamp);
		if (!reader.complete()) return false;
		result = next;
		return true;
	}

	entry record_entry(const slot_record& record)
	{
		if (record.payload.empty()) return {};
		return {record.schema_version, record.model, record.compatibility,
			uint32_t(record.payload.size()), hash(record.payload.data(), record.payload.size())};
	}

	std::vector<uint8_t> encode_metadata(const directory& entries, timestamps dates,
		unsigned index, int64_t saved_at)
	{
		// The checksummed directory and atomic archive replacement bind
		// the timestamps to their slots. No duplicated guest/frame data.
		for (unsigned i = 0; i < slot_count; ++i)
			if (!entries.slots[i].length) dates[i] = 0;
		dates[index] = valid_timestamp(saved_at) ? saved_at : 0;
		bool any = false;
		for (const auto date : dates) any |= date != 0;
		if (!any) return {};
		std::vector<uint8_t> bytes;
		state_archive writer(state_archive::mode::write, bytes);
		writer(dates);
		if (!writer.complete() || bytes.size() != metadata_size) return {};
		return bytes;
	}

	// Acquire before reading the old archive, not just before replacement:
	// two offline instances cannot silently overwrite one another's slots.
	// An interrupted transaction leaves the original archive intact.
	struct temporary_directory
	{
		std::filesystem::path path;
		~temporary_directory()
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	};

	bool encode_archive(rom_identity identity, const records& slots, const timestamps& dates,
		unsigned index, int64_t saved_at, std::vector<uint8_t>& header,
		std::vector<uint8_t>& metadata_bytes, std::string& error, bool strict_metadata = false)
	{
		directory entries{};
		for (unsigned i = 0; i < slot_count; ++i)
			entries.slots[i] = record_entry(slots[i]);

		// Encode optional host metadata before committing the one archive.
		// If it cannot be encoded, keep the guest save with an empty entry.
		try { metadata_bytes = encode_metadata(entries, dates, index, saved_at); }
		catch (const std::exception&) { if (strict_metadata) throw; }
		if (strict_metadata && saved_at && metadata_bytes.empty())
		{
			error = "Could not encode portable save state timestamp.";
			return false;
		}
		if (!metadata_bytes.empty())
			entries.metadata = {metadata_version, 0, 0, uint32_t(metadata_bytes.size()),
				hash(metadata_bytes.data(), metadata_bytes.size())};

		uint32_t magic = archive_magic;
		state_archive writer(state_archive::mode::write, header);
		directory_fields(writer, magic, identity, entries);
		uint64_t checksum = hash(header.data(), header.size());
		writer(checksum);
		if (!writer.complete() || header.size() != header_size)
		{
			error = "Could not encode save state archive directory.";
			return false;
		}

		return true;
	}

	bool write_archive(const std::filesystem::path& path, const std::filesystem::path& temporary,
		rom_identity identity, const records& slots, const timestamps& dates,
		unsigned index, int64_t saved_at, std::string& error)
	{
		std::vector<uint8_t> header, metadata_bytes;
		if (!encode_archive(identity, slots, dates, index, saved_at, header, metadata_bytes, error)) return false;
		const auto file = temporary / "state";
		{
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(header.data()), std::streamsize(header.size()));
			for (const auto& record : slots)
				if (!record.payload.empty())
					out.write(reinterpret_cast<const char*>(record.payload.data()), std::streamsize(record.payload.size()));
			if (!metadata_bytes.empty())
				out.write(reinterpret_cast<const char*>(metadata_bytes.data()), std::streamsize(metadata_bytes.size()));
			out.close();
			if (!out)
			{
				error = "Cannot write save state archive.";
				return false;
			}
		}
		std::error_code ec;
		std::filesystem::rename(file, path, ec);
		if (ec)
		{
			error = "Cannot replace save state archive; previous file was not removed.";
			return false;
		}
		return true;
	}
}

slot_catalog inspect(const std::filesystem::path& rom, rom_identity identity, slot_inspector inspect_payload)
{
	slot_catalog result;
	if (rom.empty()) { result.error = "Invalid ROM path."; return result; }
	try
	{
		const auto path = archive_path(rom);
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (!in)
		{
			std::error_code ec;
			const auto status = std::filesystem::symlink_status(path, ec);
			if (status.type() != std::filesystem::file_type::not_found ||
				(ec && ec != std::errc::no_such_file_or_directory))
				result.error = "Save state archive is unreadable.";
			return result;
		}
		directory entries{};
		if (!read_directory(in, identity, entries, result.error)) return result;
		timestamps dates{};
		// Optional timestamps are not part of guest archive validity.
		try { read_metadata(in, entries, dates); }
		catch (const std::exception&) {}
		for (unsigned i = 0; i < slot_count; ++i)
		{
			const auto& e = entries.slots[i];
			if (!e.length) continue;
			auto& slot = result.slots[i];
			slot.key = e;
			slot.schema_version = e.schema_version;
			slot.model = e.model;
			slot.compatibility = e.compatibility;
			slot_record record;
			std::string error;
			in.clear(); // a bad slot cannot mask another valid one
			slot.health = read_record(in, entries, i, record, error) ? slot_health::present : slot_health::damaged;
			if (slot.health == slot_health::present)
			{
				slot.saved_at = dates[i];
				if (inspect_payload) inspect_payload(record, slot);
			}
		}
	}
	catch (const std::exception& e) { result.error = std::string("Could not inspect save states: ") + e.what(); }
	return result;
}

bool load(const std::filesystem::path& rom, rom_identity identity,
	unsigned slot, slot_record& result, std::string& error, int64_t* saved_at, const slot_key* expected)
{
	error.clear();
	if (rom.empty() || !slot || slot > slot_count)
	{
		error = "Invalid save state slot or ROM path.";
		return false;
	}
	std::ifstream in(archive_path(rom), std::ios::binary | std::ios::ate);
	if (!in)
	{
		error = "Save state archive is missing or unreadable.";
		return false;
	}
	directory entries{};
	if (!read_directory(in, identity, entries, error)) return false;
	if (expected && entries.slots[slot - 1] != *expected)
	{
		error = "Selected save state slot changed. Refresh the slot manager and try again.";
		return false;
	}
	if (!read_record(in, entries, slot - 1, result, error)) return false;
	if (saved_at)
	{
		timestamps dates{};
		// Legacy and recoverable local metadata use the existing policy.
		try { read_metadata(in, entries, dates); }
		catch (const std::exception&) {}
		*saved_at = dates[slot - 1];
	}
	return true;
}

bool save(const std::filesystem::path& rom, rom_identity identity,
	unsigned slot, slot_record&& record, std::string& error, int64_t saved_at, const slot_key* expected)
{
	error.clear();
	if (rom.empty() || !slot || slot > slot_count || !record.schema_version ||
		record.payload.empty() || record.payload.size() > max_payload_size)
	{
		error = "Invalid save state slot, ROM path or payload.";
		return false;
	}

	const auto path = archive_path(rom);
	auto temporary = path;
	temporary += ".tmp";
	std::error_code ec;
	if (!std::filesystem::create_directory(temporary, ec))
	{
		error = "Cannot start save state archive write. Another write or a stale .state.tmp path may exist.";
		if (ec) error += " (" + ec.message() + ")";
		return false;
	}
	temporary_directory cleanup{std::move(temporary)};

	records slots{};
	timestamps previous{};
	{
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (in)
		{
			directory entries{};
			if (!read_directory(in, identity, entries, error)) return false;
			if (expected && entries.slots[slot - 1] != *expected)
			{
				error = "Destination save state slot changed. Refresh and confirm again.";
				return false;
			}
			try { read_metadata(in, entries, previous); }
			catch (const std::exception&) {}
			in.clear(); // a failed metadata read cannot affect guest records
			for (unsigned i = 0; i < slot_count; ++i)
			{
				// The selected slot is explicitly replaced. All others
				// must be preserved, even if they use another schema/model.
				if (i == slot - 1 || !entries.slots[i].length) continue;
				if (!read_record(in, entries, i, slots[i], error)) return false;
			}
		}
		else
		{
			// A genuinely missing file starts an empty archive. Never
			// replace an unreadable file or a dangling link.
			const auto status = std::filesystem::symlink_status(path, ec);
			if (status.type() != std::filesystem::file_type::not_found ||
				(ec && ec != std::errc::no_such_file_or_directory))
			{
				error = "Cannot read existing save state archive; it was not overwritten.";
				return false;
			}
			if (expected && *expected != slot_key{})
			{
				error = "Destination save state archive disappeared. Refresh and confirm again.";
				return false;
			}
		}
	}
	slots[slot - 1] = std::move(record);
	return write_archive(path, cleanup.path, identity, slots, previous, slot - 1, saved_at, error);
}

bool read_portable(const std::filesystem::path& path, rom_identity identity,
	slot_record& record, int64_t& saved_at, std::string& error)
{
	error.clear();
	std::error_code ec;
	if (!std::filesystem::is_regular_file(path, ec))
	{
		error = "Portable save state is missing or not a regular file.";
		return false;
	}
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in || in.tellg() > std::streamoff(header_size + max_payload_size + metadata_size))
	{
		error = "Portable save state is unreadable or exceeds the single-slot size limit.";
		return false;
	}
	directory entries{};
	if (!read_directory(in, identity, entries, error, true)) return false;
	unsigned index = slot_count;
	for (unsigned i = 0; i < slot_count; ++i)
		if (entries.slots[i].length)
		{
			if (index != slot_count) { error = "Portable save state must contain exactly one guest slot."; return false; }
			index = i;
		}
	if (index == slot_count) { error = "Portable save state has no guest slot."; return false; }
	timestamps dates{};
	if (entries.metadata.length && !read_metadata(in, entries, dates))
	{
		error = "Portable save state timestamp metadata is damaged.";
		return false;
	}
	for (unsigned i = 0; i < slot_count; ++i)
		if (i != index && dates[i]) { error = "Portable save state has metadata for an empty slot."; return false; }
	if (!read_record(in, entries, index, record, error)) return false;
	saved_at = dates[index];
	return true;
}

bool write_portable(const std::filesystem::path& path, rom_identity identity,
	slot_record&& record, int64_t saved_at, std::string& error)
{
	error.clear();
	if (path.empty() || !record.schema_version || record.payload.empty() ||
		record.payload.size() > max_payload_size || !valid_timestamp(saved_at))
	{
		error = "Invalid portable save state record.";
		return false;
	}
	records slots{};
	slots[0] = std::move(record);
	std::vector<uint8_t> header, metadata;
	if (!encode_archive(identity, slots, {}, 0, saved_at, header, metadata, error, true)) return false;
	// Same exclusive creation policy as input movies. Never truncate an
	// existing ROM, state, battery file or filesystem alias. An incomplete
	// export after an I/O failure is retained, and cannot pass import checks.
#ifdef _WIN32
	auto* file = _wfopen(path.c_str(), L"wbx");
#else
	auto* file = std::fopen(path.c_str(), "wbx");
#endif
	if (!file) { error = "Export needs a new, unused output filename."; return false; }
	const auto write = [&](const std::vector<uint8_t>& bytes) {
		return bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
	};
	const bool written = write(header) && write(slots[0].payload) && write(metadata);
	const bool closed = std::fclose(file) == 0;
	if (!written || !closed) { error = "Could not write complete portable save state (incomplete file retained)."; return false; }
	return true;
}
}
