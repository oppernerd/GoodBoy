#include "debugger_tools.h"
#include "cpu_disassembly.h"
#include "host_path.h"
#include <charconv>
#include <cerrno>
#include <exception>
#include <fstream>
#include <sstream>
#include <cstdio>

namespace
{
	constexpr size_t max_file = 8 * 1024 * 1024, max_labels = 100000, max_name = 255;

	uint32_t key(uint16_t addr, uint16_t bank) { return (uint32_t(bank) << 16) | addr; }

	bool hex(std::string_view text, uint16_t& value)
	{
		if (text.empty() || text.size() > 4) return false;
		const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
		return result.ec == std::errc{} && result.ptr == text.data() + text.size();
	}

	std::string_view trim(std::string_view s)
	{
		const auto first = s.find_first_not_of(" \t\r");
		if (first == s.npos) return {};
		return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
	}

	std::FILE* open_new(const std::filesystem::path& path)
	{
#ifdef _WIN32
		return _wfopen(path.c_str(), L"wbx");
#else
		return std::fopen(path.c_str(), "wbx");
#endif
	}
}

std::shared_ptr<const debugger_symbols> debugger_symbols::load(const std::string& path, std::string& error)
{
	error.clear();
	try
	{
		std::ifstream in(host_path_from_utf8(path), std::ios::binary);
		if (!in) { error = "Could not open symbol file."; return {}; }
		// Read one byte beyond the limit so even a growing file is bounded.
		std::string data(max_file + 1, '\0');
		in.read(data.data(), std::streamsize(data.size()));
		if (in.bad() || (!in.eof() && in.fail())) { error = "Could not read symbol file."; return {}; }
		data.resize(size_t(in.gcount()));
		if (data.size() > max_file) { error = "Symbol file exceeds 8 MiB."; return {}; }
		if (data.starts_with("\xEF\xBB\xBF")) data.erase(0, 3);
		auto table = std::make_shared<debugger_symbols>();
		table->path_ = path;
		std::istringstream lines(data);
		std::string line;
		unsigned number = 0;
		while (std::getline(lines, line))
		{
			++number;
			const auto text = trim(std::string_view(line).substr(0, line.find(';')));
			if (text.empty()) continue;
			const auto space = text.find_first_of(" \t");
			const auto coordinate = text.substr(0, space);
			const auto colon = coordinate.find(':');
			uint16_t bank = 0, address = 0;
			const auto name = space == text.npos ? std::string_view{} : trim(text.substr(space));
			bool valid_name = !name.empty() && name.size() <= max_name;
			for (unsigned char c : name) if (c <= 32 || c >= 127) valid_name = false;
			if (colon == coordinate.npos || !hex(coordinate.substr(0, colon), bank) ||
				bank == memory_debug_mapped_bank || !hex(coordinate.substr(colon + 1), address) ||
				coordinate.size() - colon - 1 != 4 || !valid_name || ++table->count_ > max_labels)
			{
				error = "Invalid or excessive symbol entry at line " + std::to_string(number) + ".";
				return {};
			}
			const debugger_coordinate pos{address, bank};
			table->labels_.try_emplace(key(address, bank), name);
			auto [it, inserted] = table->names_.try_emplace(std::string(name), pos);
			if (!inserted && it->second != pos) it->second.reset();
		}
		if (!table->count_) { error = "Symbol file contains no labels."; return {}; }
		return table;
	}
	catch (const std::exception& e) { error = std::string("Could not load symbols: ") + e.what(); return {}; }
}

std::string_view debugger_symbols::label(uint16_t address, uint16_t bank) const
{
	if (bank == memory_debug_mapped_bank && address >= 0xFE00) bank = 0;
	const auto it = labels_.find(key(address, bank));
	return it == labels_.end() ? std::string_view{} : std::string_view(it->second);
}

std::optional<debugger_coordinate> debugger_symbols::resolve(std::string_view name) const
{
	const auto it = names_.find(std::string(name));
	return it == names_.end() ? std::nullopt : it->second;
}

debugger_trace_export debugger_save_trace(const debugger_trace& trace)
{
	if (trace.rows().empty() || trace.rom().empty()) return {{}, "No retired instructions to export."};
	try
	{
		const auto rom = host_path_from_utf8(trace.rom());
		for (unsigned index = 1; index <= 99999; ++index)
		{
			char suffix[48];
			std::snprintf(suffix, sizeof(suffix), ".instruction-trace-%04u.txt", index);
			auto path = rom; path += suffix;
			const auto name = host_path_to_utf8(path);
			errno = 0;
			auto* file = open_new(path);
			if (!file)
			{
				if (errno == EEXIST) continue;
				return {{}, "Could not create instruction trace file."};
			}
			bool ok = std::fprintf(file, "# GoodBoy instruction trace v1\n# Retired instructions only; registers after execution, before next interrupt dispatch.\n# ???? bank = unknown; retained = previously sampled DMA/STOP byte, address is dispatch PC.\n# Mnemonics use linear decoding; PC is the observed next register value.\n") >= 0;
			size_t i = 0;
			for (const auto& row : trace.rows())
			{
				if (!ok) break;
				char bank[6] = "????";
				if (row.location.bank != memory_debug_mapped_bank)
					std::snprintf(bank, sizeof(bank), "%04X", unsigned(row.location.bank));
				// Decode only the captured byte sequence, never guest memory.
				const auto line = cpu_disassemble(row.location.address, [&](uint16_t address, uint8_t& value) {
					const auto offset = uint16_t(address - row.location.address);
					if (offset >= row.size) return false;
					value = row.bytes[offset];
					return true;
				});
				char bytes[3][3]{};
				for (unsigned j = 0; j < row.size; ++j) cpu_disassembly_byte(bytes[j], row.bytes[j], true);
				const auto label = !row.retained && trace.symbols() ? trace.symbols()->label(row.location.address, row.location.bank) : std::string_view{};
				ok = std::fprintf(file, "%06zu %s:%04X  %-2s %-2s %-2s  %-23s AF:%04X BC:%04X DE:%04X HL:%04X SP:%04X PC:%04X%s%s%.*s\n",
					++i, bank, unsigned(row.location.address), bytes[0], bytes[1], bytes[2], line.mnemonic.data(),
					unsigned(row.af), unsigned(row.bc), unsigned(row.de), unsigned(row.hl), unsigned(row.sp), unsigned(row.next_pc),
					row.retained ? " [retained]" : "", label.empty() ? "" : " ; ", int(label.size()), label.empty() ? "" : label.data()) >= 0;
			}
			if (std::fclose(file) != 0) ok = false;
			if (ok) return {name, {}};
			std::error_code ec;
			std::filesystem::remove(path, ec);
			return {{}, "Could not finish instruction trace export."};
		}
		return {{}, "No available numbered instruction trace filename."};
	}
	catch (const std::exception& e) { return {{}, std::string("Trace export failed: ") + e.what()}; }
}

debugger_memory_comparison debugger_compare_memory(const debugger_memory_capture& a, const debugger_memory_capture& b)
{
	debugger_memory_comparison out;
	if (!a.valid() || !b.valid() || a.rom_key != b.rom_key || a.model != b.model ||
		a.compatibility != b.compatibility || a.native_cgb != b.native_cgb ||
		a.first != b.first || a.last != b.last || a.bank != b.bank)
	{
		out.error = "Compare snapshots with the same ROM, hardware, address range and bank selection.";
		return out;
	}
	for (size_t i = 0; i < a.cells.size(); ++i)
	{
		const auto& x = a.cells[i];
		const auto& y = b.cells[i];
		const bool value = x.value && y.value && x.value != y.value;
		const bool availability = x.value.has_value() != y.value.has_value();
		const bool mapping = x.bank != y.bank;
		out.values += value;
		out.availability += availability;
		out.mappings += mapping;
		if (value || availability || mapping)
			out.changes.push_back({uint16_t(unsigned(a.first) + i), value, availability, mapping});
		else if (x.value && y.value) ++out.unchanged;
		else ++out.unknown;
	}
	return out;
}

debugger_memory_export debugger_save_memory(const debugger_memory_capture& capture)
{
	if (!capture.valid()) return {{}, "No valid memory snapshot to export."};
	try
	{
		const auto rom = host_path_from_utf8(capture.rom);
		for (unsigned index = 1; index <= 99999; ++index)
		{
			char suffix[48];
			std::snprintf(suffix, sizeof(suffix), ".memory-snapshot-%04u.txt", index);
			auto path = rom; path += suffix;
			const auto name = host_path_to_utf8(path);
			errno = 0;
			auto* file = open_new(path);
			if (!file)
			{
				if (errno == EEXIST) continue;
				return {{}, "Could not create memory snapshot file."};
			}
			bool ok = std::fprintf(file, "# GoodBoy memory snapshot v1\n# ROM identity: %s\n# Model: %s; compatibility: %u; native CGB: %u\n# Range: %04X-%04X; PC: %04X\n",
				capture.rom_key.c_str(), hardware_model_name(capture.model), unsigned(capture.compatibility),
				unsigned(capture.native_cgb), unsigned(capture.first), unsigned(capture.last), unsigned(capture.pc)) >= 0;
			if (ok)
				ok = (capture.bank == memory_debug_mapped_bank ?
					std::fprintf(file, "# View: mapped CPU addresses\n") :
					std::fprintf(file, "# View: physical bank %04X\n", unsigned(capture.bank))) >= 0;
			if (ok) ok = std::fprintf(file, "# ---- bank = unknown or unbanked; ?? = unavailable byte\nAddress Bank Value\n") >= 0;
			for (size_t i = 0; ok && i < capture.cells.size(); ++i)
			{
				const auto& cell = capture.cells[i];
				char bank[5] = "----", value[3] = "??";
				if (cell.bank != memory_debug_mapped_bank) std::snprintf(bank, sizeof(bank), "%04X", unsigned(cell.bank));
				if (cell.value) std::snprintf(value, sizeof(value), "%02X", unsigned(*cell.value));
				ok = std::fprintf(file, "%04X %s %s\n", unsigned(capture.first) + unsigned(i), bank, value) >= 0;
			}
			if (std::fclose(file) != 0) ok = false;
			if (ok) return {name, {}};
			std::error_code ec;
			std::filesystem::remove(path, ec);
			return {{}, "Could not finish memory snapshot export."};
		}
		return {{}, "No available numbered memory snapshot filename."};
	}
	catch (const std::exception& e) { return {{}, std::string("Memory snapshot export failed: ") + e.what()}; }
}
