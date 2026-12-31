#pragma once
#include "cpu_disassembly.h"
#include "memory_debugger.h"
#include <algorithm>
#include <utility>
#include <array>
#include <bitset>
#include <optional>
#include <stdint.h>

// Entirely host-owned. Neither the breakpoint table nor the register
// snapshot belongs to the serialized guest hardware state.
struct cpu_debug_snapshot
{
	bool visible = false, available = false, crashed = false, ime = false;
	uint8_t halt = 0, interrupt_flags = 0, interrupt_enable = 0;
	uint16_t pc = 0, sp = 0, af = 0, bc = 0, de = 0, hl = 0;
	std::array<uint16_t, 64> breakpoints{}, breakpoint_banks{};
	uint16_t pc_bank = memory_debug_mapped_bank, hit_bank = memory_debug_mapped_bank;
	unsigned count = 0;
	std::optional<uint16_t> hit;
	// Null request follows the PC. Store only a small, immutable window
	// of decoded rows, not a snapshot of the entire address space.
	std::optional<uint16_t> disassembly_address;
	std::array<cpu_disassembly_line, cpu_disassembly_lines> disassembly{};
	std::array<uint16_t, cpu_disassembly_lines> disassembly_banks{};
	uint16_t disassembly_next = 0;
	bool operator==(const cpu_debug_snapshot&) const = default;
};

class cpu_debug_breakpoints
{
public:
	bool add(uint16_t address, uint16_t bank = memory_debug_mapped_bank)
	{
		const auto item = std::pair{address, bank};
		const auto end = list_.begin() + count_;
		const auto at = std::lower_bound(list_.begin(), end, item);
		if (at != end && *at == item) return true;
		if (count_ == list_.size()) return false;
		std::move_backward(at, end, end + 1);
		*at = item;
		++count_;
		addresses_.set(address);
		return true;
	}
	void remove(uint16_t address, uint16_t bank = memory_debug_mapped_bank)
	{
		if (!addresses_.test(address)) return;
		const auto end = list_.begin() + count_;
		const auto at = std::lower_bound(list_.begin(), end, std::pair{address, bank});
		if (at == end || *at != std::pair{address, bank}) return;
		std::move(at + 1, end, at);
		--count_;
		bool remains = false;
		for (unsigned i = 0; i < count_; ++i) if (list_[i].first == address) remains = true;
		addresses_.set(address, remains);
		if (hit == address) reset_stop();
	}
	void clear()
	{
		addresses_.reset();
		count_ = 0;
		reset_stop();
	}
	void reset_stop() { skip_.reset(); hit.reset(); hit_bank = memory_debug_mapped_bank; }
	bool armed() const { return count_ != 0; }
	bool candidate(uint16_t address) const { return addresses_.test(address); }
	// Resume dispatches exactly one scheduler slice past the stopped
	// boundary. A loop back to the same address can immediately break.
	bool stop_before(uint16_t pc, uint16_t mapped = memory_debug_mapped_bank)
	{
		const auto pos = std::pair{pc, mapped};
		if (skip_)
		{
			const bool skip = *skip_ == pos;
			skip_.reset();
			if (skip) return false;
		}
		if (!candidate(pc)) return false;
		for (unsigned i = 0; i < count_; ++i)
		{
			const auto& [address, bank] = list_[i];
			if (address == pc && (bank == memory_debug_mapped_bank || bank == mapped))
			{
				hit = pc;
				hit_bank = mapped;
				skip_ = pos;
				return true;
			}
		}
		return false;
	}
	void publish(cpu_debug_snapshot& out) const
	{
		for (unsigned i = 0; i < count_; ++i)
		{
			out.breakpoints[i] = list_[i].first;
			out.breakpoint_banks[i] = list_[i].second;
		}
		for (unsigned i = count_; i < list_.size(); ++i)
		{
			out.breakpoints[i] = 0;
			out.breakpoint_banks[i] = memory_debug_mapped_bank;
		}
		out.count = count_;
		out.hit = hit;
		out.hit_bank = hit_bank;
	}
	std::optional<uint16_t> hit;
	uint16_t hit_bank = memory_debug_mapped_bank;
private:
	std::bitset<65536> addresses_;
	std::array<std::pair<uint16_t, uint16_t>, 64> list_{};
	unsigned count_ = 0;
	std::optional<std::pair<uint16_t, uint16_t>> skip_;
};
