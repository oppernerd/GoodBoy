#include "state_storage.h"
#include "save_state.h"
#include <array>
#include <fstream>
#include <utility>

namespace state_storage
{
uint64_t hash(const uint8_t* bytes, std::size_t count)
{
	uint64_t value = 14695981039346656037ULL;
	for (std::size_t i = 0; i < count; ++i)
		value = (value ^ bytes[i]) * 1099511628211ULL;
	return value;
}

namespace
{
	// Little-endian GBSA archive, independent of the guest schema version:
	// magic, archive version, ROM size/hash, nine directory entries, and
	// the directory checksum. Payloads follow in slot order without gaps.
	constexpr uint32_t archive_magic = 0x41534247u; // "GBSA"
	constexpr uint32_t archive_version = 1;
	constexpr size_t header_body_size = 20 + slot_count * 18;
	constexpr size_t header_size = header_body_size + 8;
	constexpr size_t max_file_size = header_size + slot_count * max_payload_size;

	struct entry
	{
		uint32_t schema_version = 0;
		uint8_t model = 0, compatibility = 0;
		uint32_t length = 0;
		uint64_t checksum = 0;
	};
	using directory = std::array<entry, slot_count>;
	using records = std::array<slot_record, slot_count>;

	std::filesystem::path archive_path(const std::filesystem::path& rom)
	{
		auto path = rom;
		path += ".state";
		return path;
	}

	void directory_fields(state_archive& ar, uint32_t& magic, uint32_t& version,
		rom_identity& identity, directory& entries)
	{
		ar(magic, version, identity.size, identity.hash);
		for (auto& e : entries)
			ar(e.schema_version, e.model, e.compatibility, e.length, e.checksum);
	}

	bool read_directory(std::ifstream& in, rom_identity expected, directory& entries, std::string& error)
	{
		const auto size = in.tellg();
		if (!in || size < std::streamoff(header_size) || size > std::streamoff(max_file_size))
		{
			error = "Save state archive is unreadable or has an invalid size.";
			return false;
		}
		std::vector<uint8_t> header(header_size);
		in.seekg(0);
		in.read(reinterpret_cast<char*>(header.data()), std::streamsize(header.size()));
		uint32_t magic = 0, version = 0;
		rom_identity identity{};
		uint64_t checksum = 0;
		state_archive reader(state_archive::mode::read, header);
		directory_fields(reader, magic, version, identity, entries);
		reader(checksum);
		if (!in || !reader.complete() || magic != archive_magic || version != archive_version)
		{
			error = "Unsupported save state archive format or version.";
			return false;
		}
		if (checksum != hash(header.data(), header_body_size))
		{
			error = "Save state archive directory is damaged.";
			return false;
		}
		if (identity.size != expected.size || identity.hash != expected.hash)
		{
			error = "Save state archive belongs to a different ROM.";
			return false;
		}
		uint64_t total = header_size;
		for (const auto& e : entries)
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
		if (total != uint64_t(size))
		{
			error = "Invalid save state archive length.";
			return false;
		}
		return true;
	}

	// The directory is checked before seeking. Only the requested slot
	// is needed for a load; a corrupt payload elsewhere cannot block it.
	bool read_record(std::ifstream& in, const directory& entries, unsigned index,
		slot_record& result, std::string& error)
	{
		const auto& e = entries[index];
		if (!e.length)
		{
			error = "Save state slot " + std::to_string(index + 1) + " is empty.";
			return false;
		}
		size_t offset = header_size;
		for (unsigned i = 0; i < index; ++i) offset += entries[i].length;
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

	bool write_archive(const std::filesystem::path& path, const std::filesystem::path& temporary,
		rom_identity identity, const records& slots, std::string& error)
	{
		directory entries{};
		for (unsigned i = 0; i < slot_count; ++i)
		{
			const auto& record = slots[i];
			if (!record.payload.empty())
				entries[i] = {record.schema_version, record.model, record.compatibility,
					uint32_t(record.payload.size()), hash(record.payload.data(), record.payload.size())};
		}

		std::vector<uint8_t> header;
		uint32_t magic = archive_magic, version = archive_version;
		state_archive writer(state_archive::mode::write, header);
		directory_fields(writer, magic, version, identity, entries);
		uint64_t checksum = hash(header.data(), header.size());
		writer(checksum);
		if (!writer.complete() || header.size() != header_size)
		{
			error = "Could not encode save state archive directory.";
			return false;
		}

		const auto file = temporary / "state";
		{
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(header.data()), std::streamsize(header.size()));
			for (const auto& record : slots)
				if (!record.payload.empty())
					out.write(reinterpret_cast<const char*>(record.payload.data()), std::streamsize(record.payload.size()));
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

bool load(const std::filesystem::path& rom, rom_identity identity,
	unsigned slot, slot_record& result, std::string& error)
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
	return read_directory(in, identity, entries, error) && read_record(in, entries, slot - 1, result, error);
}

bool save(const std::filesystem::path& rom, rom_identity identity,
	unsigned slot, slot_record&& record, std::string& error)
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
	{
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (in)
		{
			directory entries{};
			if (!read_directory(in, identity, entries, error)) return false;
			for (unsigned i = 0; i < slot_count; ++i)
			{
				// The selected slot is explicitly replaced. All others
				// must be preserved, even if they use another schema/model.
				if (i == slot - 1 || !entries[i].length) continue;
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
		}
	}
	slots[slot - 1] = std::move(record);
	return write_archive(path, cleanup.path, identity, slots, error);
}
}
