#pragma once

#include "cpu.h"
#include "memory_debugger.h"
#include "hardware_model.h"
#include <array>
#include <optional>
#include <utility>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Immutable host-side RGBDS-style symbol index. Multiple aliases may
// share a coordinate; a repeated name at different coordinates is
// ambiguous and cannot silently resolve to a breakpoint.
struct debugger_coordinate
{
	uint16_t address = 0, bank = memory_debug_mapped_bank;
	bool operator==(const debugger_coordinate&) const = default;
};

class debugger_symbols
{
public:
	static std::shared_ptr<const debugger_symbols> load(const std::string& path, std::string& error);
	const std::string& path() const { return path_; }
	size_t size() const { return count_; }
	std::string_view label(uint16_t address, uint16_t bank) const;
	std::optional<debugger_coordinate> resolve(std::string_view name) const;
private:
	std::string path_;
	size_t count_ = 0;
	std::unordered_map<uint32_t, std::string> labels_;
	std::unordered_map<std::string, std::optional<debugger_coordinate>> names_;
};

struct debugger_trace_entry
{
	debugger_coordinate location;
	std::array<uint8_t, 3> bytes{};
	uint8_t size = 0;
	bool retained = false;
	uint16_t af = 0, bc = 0, de = 0, hl = 0, sp = 0, next_pc = 0;
};

// A fixed-capacity capture of retired instructions. Only actual sampled
// opcode/operand values enter the buffer; no extra bus reads, clocks,
// allocations, file writes or formatted text inside the CPU observer.
class debugger_trace
{
public:
	static constexpr size_t limit = 65536;
	explicit debugger_trace(std::string rom, std::shared_ptr<const debugger_symbols> symbols = {})
		: rom_(std::move(rom)), symbols_(std::move(symbols)) { rows_.reserve(limit); }
	void begin(uint16_t address, uint16_t bank, uint8_t opcode, bool retained = false)
	{
		pending_ = {};
		pending_.location = {address, bank};
		pending_.retained = retained;
		pending_.bytes[0] = opcode;
		pending_.size = 1;
	}
	void operand(uint8_t value)
	{
		if (pending_.size && pending_.size < pending_.bytes.size())
			pending_.bytes[pending_.size++] = value;
	}
	void retire(const gb_cpu_registers& r)
	{
		if (pending_.size && !full())
		{
			pending_.af = r.af; pending_.bc = r.bc; pending_.de = r.de;
			pending_.hl = r.hl; pending_.sp = r.sp; pending_.next_pc = r.pc;
			rows_.push_back(pending_);
		}
		pending_.size = 0;
	}
	bool full() const { return rows_.size() == limit; }
	const std::vector<debugger_trace_entry>& rows() const { return rows_; }
	const std::string& rom() const { return rom_; }
	const std::shared_ptr<const debugger_symbols>& symbols() const { return symbols_; }
private:
	std::string rom_;
	std::shared_ptr<const debugger_symbols> symbols_;
	std::vector<debugger_trace_entry> rows_;
	debugger_trace_entry pending_{};
};

struct debugger_trace_export
{
	std::string path, error;
};

// Export from an immutable, stopped capture. Exclusive creation beside
// the originating ROM; never overwrite a ROM, save or earlier export.
debugger_trace_export debugger_save_trace(const debugger_trace& trace);

// Host-owned snapshots. Mapped coordinates may change their effective
// bank independently of the byte value; an absent value is never zero.
struct debugger_memory_request
{
	uint16_t first = 0, last = 0xFF, bank = memory_debug_mapped_bank;
	bool whole_bank = false;
	bool valid() const { return whole_bank ? bank != memory_debug_mapped_bank : first <= last; }
};

struct debugger_memory_cell
{
	std::optional<uint8_t> value;
	uint16_t bank = memory_debug_mapped_bank; // actual/selected bank; FFFF = unknown or unbanked
	bool operator==(const debugger_memory_cell&) const = default;
};

struct debugger_memory_capture
{
	std::string rom, rom_key;
	hardware_model model = default_dmg_model;
	compatibility_request compatibility = compatibility_request::automatic;
	bool native_cgb = false;
	uint16_t first = 0, last = 0, bank = memory_debug_mapped_bank, pc = 0;
	std::vector<debugger_memory_cell> cells;
	bool valid() const
	{
		return !rom.empty() && !rom_key.empty() && first <= last && cells.size() == size_t(last) - first + 1;
	}
};

struct debugger_memory_delta
{
	uint16_t address = 0;
	bool value = false, availability = false, mapping = false;
};

struct debugger_memory_comparison
{
	std::string error;
	// Counts can overlap (e.g. a bank switch also changes the byte).
	size_t values = 0, availability = 0, mappings = 0, unchanged = 0, unknown = 0;
	std::vector<debugger_memory_delta> changes;
};

// Compare only identical ranges, requested bank, ROM identity and
// hardware configuration. A mapped view can report bank changes.
debugger_memory_comparison debugger_compare_memory(const debugger_memory_capture& a, const debugger_memory_capture& b);
struct debugger_memory_export { std::string path, error; };
// Exclusive numbered text export, including unknowns and per-byte bank.
debugger_memory_export debugger_save_memory(const debugger_memory_capture& capture);
