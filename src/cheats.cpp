#include "cheats.h"
#include "memory_bus.h"
#include <algorithm>
#include <array>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <locale>

namespace cheats
{
	bool rom_enabled = false, ram_enabled = false, active = false;
	namespace
	{
		std::array<uint16_t, 0x8000> heads{};
		struct rom_rule { decoded code; uint16_t next; };
		std::vector<rom_rule> rom;
		std::vector<decoded> ram, effective;
		int digit(char c)
		{
			if (c >= '0' && c <= '9') return c - '0';
			if (c >= 'a' && c <= 'f') return c - 'a' + 10;
			if (c >= 'A' && c <= 'F') return c - 'A' + 10;
			return -1;
		}
		bool fail(std::string& error, const char* text) { error = text; return false; }
	}

	bool decode(std::string_view input, decoded& result, std::string& canonical, std::string& error)
	{
		error.clear();
		// Trim external whitespace, accept canonical or compact forms only.
		while (!input.empty() && (input.front() == ' ' || input.front() == '\t')) input.remove_prefix(1);
		while (!input.empty() && (input.back() == ' ' || input.back() == '\t')) input.remove_suffix(1);
		std::string hex;
		if (input.size() == 7 || input.size() == 11)
		{
			if (input[3] != '-' || (input.size() == 11 && input[7] != '-'))
				return fail(error, "Invalid Game Genie grouping.");
			for (size_t i = 0; i < input.size(); ++i)
				if (i != 3 && i != 7) hex += input[i];
		}
		else hex = input;
		if (hex.size() != 6 && hex.size() != 9 && hex.size() != 8)
			return fail(error, "Enter six/nine Game Genie or eight GameShark hexadecimal digits.");
		for (char& c : hex)
		{
			const int d = digit(c);
			if (d < 0) return fail(error, "Cheat code contains a non-hexadecimal digit.");
			c = "0123456789ABCDEF"[d];
		}
		auto n = [&](unsigned i) { return unsigned(digit(hex[i])); };
		auto byte = [&](unsigned i) { return uint8_t(n(i) * 16 + n(i + 1)); };
		decoded next;
		std::string formatted;
		if (hex.size() != 8)
		{
			next.value = byte(0);
			next.address = uint16_t(((n(5) << 12) | (n(2) << 8) | (n(3) << 4) | n(4)) ^ 0xF000);
			if (next.address >= 0x8000) return fail(error, "Game Genie address must be in cartridge ROM ($0000-$7FFF).");
			if (hex.size() == 9)
			{
				const unsigned encoded = (n(6) << 4) | n(8);
				next.compare = uint8_t(((encoded >> 2) | (encoded << 6)) ^ 0xBA);
			}
			formatted = hex.substr(0, 3) + '-' + hex.substr(3, 3);
			if (hex.size() == 9) formatted += '-' + hex.substr(6, 3);
		}
		else
		{
			const uint8_t type = byte(0);
			next.value = byte(2);
			next.address = uint16_t(unsigned(byte(6)) * 256 + byte(4));
			const auto addr = next.address;
			if (type == 0x01)
			{
				next.type = kind::shark;
				if (!((addr >= 0xA000 && addr <= 0xFDFF) || (addr >= 0xFF80 && addr <= 0xFFFE)))
					return fail(error, "GameShark 01 requires SRAM, WRAM/echo or HRAM (not I/O or video RAM).");
			}
			else if ((type & 0xF0) == 0x80 && addr >= 0xA000 && addr <= 0xBFFF)
			{
				next.type = kind::shark_sram;
				next.bank = type & 15;
			}
			else if ((type & 0xF0) == 0x90 && (type & 15) <= 7 && addr >= 0xD000 && addr <= 0xDFFF)
			{
				next.type = kind::shark_wram;
				next.bank = (type & 7) ? type & 7 : 1;
			}
			else return fail(error, "Unsupported GameShark type/address (01, 8x SRAM, 90-97 CGB WRAM supported).");
			formatted = hex;
		}
		result = next;
		canonical = std::move(formatted);
		return true;
	}

	bool validate(configuration& config, std::string& error)
	{
		error.clear();
		if (config.entries.size() > max_entries) return fail(error, "At most 128 cheat codes per ROM.");
		for (auto& entry : config.entries)
		{
			if (entry.description.size() > max_description || std::any_of(entry.description.begin(), entry.description.end(),
				[](unsigned char c) { return c < 0x20 || c == 0x7F; }))
				return fail(error, "Cheat descriptions must be at most 80 bytes without control characters.");
			decoded code;
			std::string canonical;
			if (!decode(entry.code, code, canonical, error)) return false;
			entry.code = std::move(canonical);
		}
		return true;
	}

	bool install(const configuration& config)
	{
		std::vector<decoded> next;
		if (config.active)
			for (const auto& entry : config.entries)
				if (entry.enabled)
				{
					decoded code;
					std::string canonical, error;
					if (decode(entry.code, code, canonical, error)) next.push_back(code);
				}
		active = config.active;
		if (next == effective) return false;
		heads.fill(0);
		rom.clear(); ram.clear();
		for (const auto& code : next)
		{
			if (code.type == kind::genie)
			{
				rom.push_back({code, heads[code.address]});
				heads[code.address] = uint16_t(rom.size());
			}
			else ram.push_back(code);
		}
		rom_enabled = !rom.empty(); ram_enabled = !ram.empty();
		effective = std::move(next);
		return true;
	}

	void clear() { install(configuration{}); }

	uint8_t substitute(uint16_t address, uint8_t original)
	{
		// Last matching enabled entry wins. All compares see the original
		// mapped byte, never a previous replacement.
		for (auto i = heads[address]; i; i = rom[i - 1].next)
		{
			const auto& code = rom[i - 1].code;
			if (!code.compare || *code.compare == original) return code.value;
		}
		return original;
	}

	void apply_frame()
	{
		for (const auto& code : ram)
			memory_bus_cheat_write(code.address, code.value,
				code.type == kind::shark_sram ? cheat_ram_target::sram_bank :
				code.type == kind::shark_wram ? cheat_ram_target::wram_bank : cheat_ram_target::mapped, code.bank);
	}

	namespace
	{
		enum class read_result { missing, loaded, error };
		read_result read_list(const std::filesystem::path& path, uint32_t size, uint64_t hash, std::vector<entry>& entries)
		{
			std::error_code ec;
			const auto status = std::filesystem::symlink_status(path, ec);
			if (status.type() == std::filesystem::file_type::not_found && (!ec || ec == std::errc::no_such_file_or_directory)) return read_result::missing;
			if (ec || !std::filesystem::is_regular_file(status) || std::filesystem::file_size(path, ec) > 32768 || ec) return read_result::error;
			std::ifstream in(path, std::ios::binary);
			std::string line, magic, extra;
			uint32_t file_size = 0;
			uint64_t file_hash = 0;
			if (!std::getline(in, line)) return read_result::error;
			std::istringstream header(line);
			header.imbue(std::locale::classic());
			if (!(header >> magic >> file_size >> std::hex >> file_hash) || header >> extra || magic != "GOODBOY-CHEATS1" || file_size != size || file_hash != hash)
				return read_result::error;
			configuration loaded;
			while (std::getline(in, line))
			{
				std::istringstream row(line);
				entry value;
				int on = -1;
				if (!(row >> on >> value.code >> std::ws) || row.peek() != '"' ||
					!(row >> std::quoted(value.description)) || row >> extra || (on != 0 && on != 1) || loaded.entries.size() >= max_entries)
					return read_result::error;
				value.enabled = on == 1;
				loaded.entries.push_back(std::move(value));
			}
			std::string error;
			if (!in.eof() || in.bad() || !validate(loaded, error)) return read_result::error;
			entries = std::move(loaded.entries);
			return read_result::loaded;
		}
	}

	void storage::close() { path_.clear(); previous_.reset(); writable_ = false; }
	bool storage::open(const std::filesystem::path& rom_path, uint32_t size, uint64_t hash, configuration& config, std::string& error)
	{
		close();
		config = {};
		error.clear();
		path_ = rom_path; path_ += ".cheats"; size_ = size; hash_ = hash;
		const auto found = read_list(path_, size_, hash_, config.entries);
		if (found == read_result::error) return fail(error, "Cheat list unreadable or belongs to a different ROM. File was not changed; back it up or rename it and reload the ROM.");
		if (found == read_result::loaded) previous_ = config.entries;
		writable_ = true;
		return true;
	}

	bool storage::save(const configuration& config, std::string& error)
	{
		error.clear();
		if (!writable_) return fail(error, "Cheat list is not writable. Back up or rename the existing file and reload the ROM.");
		if ((previous_ && *previous_ == config.entries) || (!previous_ && config.entries.empty())) return true;
		auto temp = path_; temp += ".tmp";
		std::error_code ec;
		if (!std::filesystem::create_directory(temp, ec)) return fail(error, "Cannot acquire cheat list for writing (another writer or temporary directory).");
		struct cleanup { std::filesystem::path path; ~cleanup() { std::error_code ignored; std::filesystem::remove_all(path, ignored); } } guard{temp};
		std::vector<entry> current;
		const auto found = read_list(path_, size_, hash_, current);
		if ((previous_ && (found != read_result::loaded || current != *previous_)) || (!previous_ && found != read_result::missing))
			return fail(error, "Cheat list changed on disk; previous file was not overwritten.");
		const auto file = temp / "cheats";
		{
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out.imbue(std::locale::classic());
			out << "GOODBOY-CHEATS1 " << size_ << ' ' << std::hex << hash_ << '\n';
			for (const auto& entry : config.entries) out << (entry.enabled ? 1 : 0) << ' ' << entry.code << ' ' << std::quoted(entry.description) << '\n';
			out.close();
			if (!out) return fail(error, "Cannot write cheat list.");
		}
		std::filesystem::rename(file, path_, ec);
		if (ec) return fail(error, "Cannot replace cheat list; previous file was not removed.");
		previous_ = config.entries;
		return true;
	}
}
