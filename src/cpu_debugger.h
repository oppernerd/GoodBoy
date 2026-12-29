#pragma once
#include "cpu_disassembly.h"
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
	std::array<uint16_t, 64> breakpoints{};
	unsigned count = 0;
	std::optional<uint16_t> hit;
	// Null request follows the PC. Store only a small, immutable window
	// of decoded rows, not a snapshot of the entire address space.
	std::optional<uint16_t> disassembly_address;
	std::array<cpu_disassembly_line, cpu_disassembly_lines> disassembly{};
	uint16_t disassembly_next = 0;
	bool operator==(const cpu_debug_snapshot&) const = default;
};

class cpu_debug_breakpoints
{
public:
	bool add(uint16_t address)
	{
		if (addresses_.test(address)) return true;
		if (count_ == list_.size()) return false;
		addresses_.set(address);
		list_[count_++] = address;
		return true;
	}
	void remove(uint16_t address)
	{
		if (!addresses_.test(address)) return;
		addresses_.reset(address);
		for (unsigned i = 0; i < count_; ++i)
			if (list_[i] == address)
			{
				list_[i] = list_[--count_];
				break;
			}
		if (skip_ == address) skip_.reset();
		if (hit == address) hit.reset();
	}
	void clear()
	{
		addresses_.reset();
		count_ = 0;
		reset_stop();
	}
	void reset_stop() { skip_.reset(); hit.reset(); }
	bool armed() const { return count_ != 0; }
	// Resume dispatches exactly one scheduler slice past the stopped
	// boundary. A loop back to the same address can immediately break.
	bool stop_before(uint16_t pc)
	{
		if (skip_)
		{
			const bool skip = *skip_ == pc;
			skip_.reset();
			if (skip) return false;
		}
		if (!addresses_.test(pc)) return false;
		hit = skip_ = pc;
		return true;
	}
	void publish(cpu_debug_snapshot& out) const
	{
		out.breakpoints = list_;
		out.count = count_;
		out.hit = hit;
	}
	std::optional<uint16_t> hit;
private:
	std::bitset<65536> addresses_;
	std::array<uint16_t, 64> list_{};
	unsigned count_ = 0;
	std::optional<uint16_t> skip_;
};
