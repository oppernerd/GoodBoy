#pragma once
#include <array>
#include <cstdint>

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
	bool operator==(const memory_debug_snapshot&) const = default;
};

enum class memory_debug_write_result { rejected, unchanged, changed };
