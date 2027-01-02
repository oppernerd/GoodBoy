#pragma once
#include "cpu_disassembly.h"
#include "memory_debugger.h"
#include <algorithm>
#include <utility>
#include <array>
#include <bitset>
#include <optional>
#include <stdint.h>

enum class breakpoint_operand : uint8_t { af, bc, de, hl, sp, a, b, c, d, e, h, l, f, memory };
enum class breakpoint_compare : uint8_t { equal, not_equal, less, less_equal, greater, greater_equal };
struct breakpoint_condition
{
	breakpoint_operand operand = breakpoint_operand::a;
	breakpoint_compare compare = breakpoint_compare::equal;
	uint16_t value = 0, address = 0, bank = memory_debug_mapped_bank;
	bool valid() const
	{
		return operand <= breakpoint_operand::memory && compare <= breakpoint_compare::greater_equal &&
			(operand <= breakpoint_operand::sp || value <= 0xFF);
	}
	bool matches(uint16_t actual) const
	{
		switch (compare)
		{
		case breakpoint_compare::equal: return actual == value;
		case breakpoint_compare::not_equal: return actual != value;
		case breakpoint_compare::less: return actual < value;
		case breakpoint_compare::less_equal: return actual <= value;
		case breakpoint_compare::greater: return actual > value;
		case breakpoint_compare::greater_equal: return actual >= value;
		}
		return false;
	}
	bool operator==(const breakpoint_condition&) const = default;
};

// A temporary execution stop is independent of the persistent table.
struct cpu_debug_run_target
{
	uint16_t address = 0, bank = memory_debug_mapped_bank;
	std::optional<uint16_t> stack_pointer; // original caller SP for CALL/RST step-over
	bool operator==(const cpu_debug_run_target&) const = default;
};

// Entirely host-owned. Neither the breakpoint table nor the register
// snapshot belongs to the serialized guest hardware state.
struct cpu_debug_snapshot
{
	bool visible = false, available = false, crashed = false, ime = false;
	uint8_t halt = 0, interrupt_flags = 0, interrupt_enable = 0;
	uint16_t pc = 0, sp = 0, af = 0, bc = 0, de = 0, hl = 0;
	std::array<uint16_t, 64> breakpoints{}, breakpoint_banks{};
	std::array<std::optional<breakpoint_condition>, 64> breakpoint_conditions{};
	uint16_t pc_bank = memory_debug_mapped_bank, hit_bank = memory_debug_mapped_bank;
	unsigned count = 0;
	std::optional<uint16_t> hit;
	// Null request follows the PC. Store only a small, immutable window
	// of decoded rows, not a snapshot of the entire address space.
	std::optional<uint16_t> disassembly_address;
	std::array<cpu_disassembly_line, cpu_disassembly_lines> disassembly{};
	std::array<uint16_t, cpu_disassembly_lines> disassembly_banks{};
	uint16_t disassembly_next = 0, disassembly_bank = memory_debug_mapped_bank, rom_bank_count = 0;
	unsigned disassembly_count = cpu_disassembly_lines;
	bool disassembly_has_next = true;
	std::optional<cpu_debug_run_target> temporary, temporary_hit, step_over_target;
	bool operator==(const cpu_debug_snapshot&) const = default;
};

class cpu_debug_breakpoints
{
public:
	bool add(uint16_t address, uint16_t bank = memory_debug_mapped_bank,
		std::optional<breakpoint_condition> condition = {})
	{
		if (condition && !condition->valid()) return false;
		const auto item = std::pair{address, bank};
		const auto end = list_.begin() + count_;
		const auto at = std::lower_bound(list_.begin(), end, item);
		const auto index = at - list_.begin();
		if (at != end && *at == item)
		{
			if (condition) conditions_[index] = condition;
			return true;
		}
		if (count_ == list_.size()) return false;
		std::move_backward(at, end, end + 1);
		std::move_backward(conditions_.begin() + index, conditions_.begin() + count_, conditions_.begin() + count_ + 1);
		conditions_[index] = condition;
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
		const auto index = at - list_.begin();
		std::move(conditions_.begin() + index + 1, conditions_.begin() + count_, conditions_.begin() + index);
		std::move(at + 1, end, at);
		--count_;
		bool remains = false;
		for (unsigned i = 0; i < count_; ++i) if (list_[i].first == address) remains = true;
		addresses_.set(address, remains);
		if (hit == address) reset_stop();
	}
	void clear_persistent()
	{
		addresses_.reset();
		count_ = 0;
		skip_.reset();
		begin_slice();
	}
	void clear()
	{
		clear_persistent();
		cancel_temporary();
	}
	void begin_slice() { hit.reset(); temporary_hit.reset(); hit_bank = memory_debug_mapped_bank; }
	void arm_temporary(cpu_debug_run_target target) { temporary_ = target; begin_slice(); }
	void cancel_temporary() { temporary_.reset(); }
	void reset_stop() { skip_.reset(); begin_slice(); cancel_temporary(); }
	bool armed() const { return count_ != 0 || temporary_.has_value(); }
	bool candidate(uint16_t address) const { return addresses_.test(address) || (temporary_ && temporary_->address == address); }
	// Resume dispatches exactly one scheduler slice past the stopped
	// boundary. A loop back to the same address can immediately break.
	bool stop_before(uint16_t pc, uint16_t mapped = memory_debug_mapped_bank,
		bool (*evaluate)(const breakpoint_condition&) = nullptr, uint16_t sp = 0)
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
				if (conditions_[i] && (!evaluate || !evaluate(*conditions_[i]))) continue;
				hit = pc;
				hit_bank = mapped;
				skip_ = pos;
				cancel_temporary();
				return true;
			}
		}
		if (temporary_ && temporary_->address == pc &&
			(temporary_->bank == memory_debug_mapped_bank || temporary_->bank == mapped) &&
			(!temporary_->stack_pointer || *temporary_->stack_pointer == sp))
		{
			hit = pc;
			hit_bank = mapped;
			temporary_hit = temporary_;
			cancel_temporary();
			return true;
		}
		return false;
	}
	void publish(cpu_debug_snapshot& out) const
	{
		for (unsigned i = 0; i < count_; ++i)
		{
			out.breakpoint_conditions[i] = conditions_[i];
			out.breakpoints[i] = list_[i].first;
			out.breakpoint_banks[i] = list_[i].second;
		}
		for (unsigned i = count_; i < list_.size(); ++i)
		{
			out.breakpoint_conditions[i].reset();
			out.breakpoints[i] = 0;
			out.breakpoint_banks[i] = memory_debug_mapped_bank;
		}
		out.count = count_;
		out.hit = hit;
		out.hit_bank = hit_bank;
		out.temporary = temporary_;
		out.temporary_hit = temporary_hit;
	}
	std::optional<uint16_t> hit;
	uint16_t hit_bank = memory_debug_mapped_bank;
	std::optional<cpu_debug_run_target> temporary_hit;
private:
	std::optional<cpu_debug_run_target> temporary_;
	std::bitset<65536> addresses_;
	std::array<std::pair<uint16_t, uint16_t>, 64> list_{};
	std::array<std::optional<breakpoint_condition>, 64> conditions_{};
	unsigned count_ = 0;
	std::optional<std::pair<uint16_t, uint16_t>> skip_;
};
