#pragma once
#include <array>
#include <algorithm>
#include <bitset>
#include <optional>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// A bank override is a viewer coordinate, never an MBC/VBK/SVBK write.
constexpr uint16_t memory_debug_mapped_bank = 0xFFFF;
enum class memory_debug_region : uint8_t { rom_lower, rom_upper, vram, sram, wram_fixed, wram_banked, other };

constexpr memory_debug_region memory_debug_region_at(uint16_t addr)
{
	if (addr < 0x4000) return memory_debug_region::rom_lower;
	if (addr < 0x8000) return memory_debug_region::rom_upper;
	if (addr < 0xA000) return memory_debug_region::vram;
	if (addr < 0xC000) return memory_debug_region::sram;
	if (addr < 0xFE00) return addr & 0x1000 ? memory_debug_region::wram_banked : memory_debug_region::wram_fixed;
	return memory_debug_region::other;
}

struct memory_debug_banks
{
	uint16_t first = 0, count = 0, mapped = memory_debug_mapped_bank;
	bool contains(uint16_t bank) const { return bank >= first && unsigned(bank - first) < count; }
	bool operator==(const memory_debug_banks&) const = default;
};

// Physical-bank window coordinates for the passive debugger only. The
// window is one unique backing-bank aperture, including mapper-specific
// smaller/mirrored windows, not the current CPU bank selection.
struct memory_debug_span
{
	uint16_t first = 0, last = 0;
};

enum memory_watch_access : uint8_t { memory_watch_read = 1, memory_watch_write = 2 };

struct memory_watchpoint
{
	uint16_t address = 0, bank = memory_debug_mapped_bank;
	uint8_t access = 0;
	bool operator==(const memory_watchpoint&) const = default;
};

struct memory_watch_hit
{
	uint16_t address = 0, bank = memory_debug_mapped_bank, mapped_bank = memory_debug_mapped_bank, dispatch_pc = 0;
	uint8_t access = 0, value = 0;
	uint64_t serial = 0;
	bool operator==(const memory_watch_hit&) const = default;
};

inline constexpr unsigned memory_watchpoint_limit = 64;

// Passive value inspection is separate from execution access watchpoints.
inline constexpr unsigned named_memory_watch_limit = 32;
struct named_memory_watch
{
	uint16_t address = 0, bank = memory_debug_mapped_bank;
	std::string name;
	std::optional<uint8_t> value;
	bool operator==(const named_memory_watch&) const = default;
};

enum class memory_search_mode : uint8_t { exact, unknown, changed, unchanged, increased, decreased };
struct memory_search_match
{
	uint16_t address;
	uint8_t value; // value at the last explicit search, not a live observation
	bool operator==(const memory_search_match&) const = default;
};
using memory_search_results = std::vector<memory_search_match>;

// Only mapped CPU addresses are searched. A changed mapping may change a
// result; no physical bank switch or guest bus transaction is performed.
class memory_value_search
{
public:
	const std::shared_ptr<const memory_search_results>& results() const { return results_; }
	void clear() { results_.reset(); }
	template<class Peek>
	bool scan(bool initial, memory_search_mode mode, uint8_t target, Peek peek)
	{
		if (initial ? mode != memory_search_mode::exact && mode != memory_search_mode::unknown :
			!results_ || mode == memory_search_mode::unknown || mode > memory_search_mode::decreased)
			return false;
		auto next = std::make_shared<memory_search_results>();
		next->reserve(initial ? 65536 : results_->size());
		const auto inspect = [&](uint16_t address, uint8_t previous) {
			uint8_t value = 0;
			if (!peek(address, value)) return;
			bool match = false;
			switch (mode)
			{
			case memory_search_mode::exact: match = value == target; break;
			case memory_search_mode::unknown: match = true; break;
			case memory_search_mode::changed: match = value != previous; break;
			case memory_search_mode::unchanged: match = value == previous; break;
			case memory_search_mode::increased: match = value > previous; break;
			case memory_search_mode::decreased: match = value < previous; break;
			}
			if (match) next->push_back({address, value});
		};
		if (initial)
			for (unsigned address = 0; address < 65536; ++address) inspect(uint16_t(address), 0);
		else
			for (const auto& entry : *results_) inspect(entry.address, entry.value);
		results_ = std::move(next);
		return true;
	}
private:
	std::shared_ptr<const memory_search_results> results_;
};

// Copied CPU-address-space page. No hardware pointers cross threads.
struct memory_debug_snapshot
{
	static constexpr unsigned page_size = 256;
	enum access : uint8_t { unavailable, read_only, writable };
	bool visible = false, available = false;
	uint16_t base = 0, pc = 0;
	uint16_t bank = memory_debug_mapped_bank;
	memory_debug_banks banks;
	uint64_t revision = 0;
	std::array<uint8_t, page_size> bytes{};
	std::array<access, page_size> permissions{};
	std::array<memory_watchpoint, memory_watchpoint_limit> watchpoints{};
	unsigned watchpoint_count = 0;
	std::optional<memory_watch_hit> watch_hit;
	std::vector<named_memory_watch> named_watches;
	std::shared_ptr<const memory_search_results> search;
	bool operator==(const memory_debug_snapshot&) const = default;
};

enum class memory_debug_write_result { rejected, unchanged, changed };

// Host execution controls, never serialized. A bitmap rejects the common
// non-matching address before consulting bank-qualified entries.
class memory_watchpoints
{
public:
	bool armed() const { return count_ != 0; }
	bool toggle(uint16_t address, uint16_t bank, uint8_t access)
	{
		if (access != memory_watch_read && access != memory_watch_write) return false;
		for (unsigned i = 0; i < count_; ++i)
		{
			auto& entry = entries_[i];
			if (entry.address != address || entry.bank != bank) continue;
			entry.access ^= access;
			if (!entry.access) entry = entries_[--count_];
			rebuild_address(address);
			return true;
		}
		if (count_ == entries_.size()) return false;
		entries_[count_++] = {address, bank, access};
		rebuild_address(address);
		return true;
	}
	void remove(uint16_t address, uint16_t bank)
	{
		for (unsigned i = 0; i < count_; ++i)
			if (entries_[i].address == address && entries_[i].bank == bank)
			{
				entries_[i] = entries_[--count_];
				rebuild_address(address);
				if (hit && hit->address == address && hit->bank == bank) reset_stop();
				return;
			}
	}
	void clear()
	{
		count_ = 0;
		reads_.reset();
		writes_.reset();
		reset_stop();
	}
	void reset_stop() { hit.reset(); }
	bool candidate(uint16_t address, uint8_t access) const
	{
		return !hit && (access == memory_watch_read ? reads_.test(address) : writes_.test(address));
	}
	void observe(uint16_t address, uint16_t mapped_bank, uint8_t access, uint8_t value)
	{
		if (hit) return;
		for (unsigned i = 0; i < count_; ++i)
		{
			const auto& entry = entries_[i];
			if (entry.address == address && (entry.access & access) &&
				(entry.bank == memory_debug_mapped_bank || entry.bank == mapped_bank))
			{
				hit = memory_watch_hit{address, entry.bank, mapped_bank, dispatch_pc, access, value, ++hit_serial_};
				return;
			}
		}
	}
	void publish(memory_debug_snapshot& out) const
	{
		out.watchpoints = entries_;
		std::sort(out.watchpoints.begin(), out.watchpoints.begin() + count_, [](const auto& a, const auto& b) {
			return a.address != b.address ? a.address < b.address : a.bank < b.bank;
		});
		out.watchpoint_count = count_;
		out.watch_hit = hit;
	}
	uint16_t dispatch_pc = 0;
	std::optional<memory_watch_hit> hit;
private:
	void rebuild_address(uint16_t address)
	{
		uint8_t access = 0;
		for (unsigned i = 0; i < count_; ++i)
			if (entries_[i].address == address) access |= entries_[i].access;
		reads_.set(address, (access & memory_watch_read) != 0);
		writes_.set(address, (access & memory_watch_write) != 0);
	}
	std::array<memory_watchpoint, memory_watchpoint_limit> entries_{};
	unsigned count_ = 0;
	std::bitset<65536> reads_, writes_;
	uint64_t hit_serial_ = 0;
};
