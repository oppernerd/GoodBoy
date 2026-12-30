#include "gb_memory.h"
#include "macronix_flash.h"
#include "memory_bus.h"
#include "save_state.h"
#include <array>

namespace
{
	using mapping = std::array<uint8_t, 3>;
	constexpr mapping full_map = {0x9A, 0x80, 0};
	struct mbc_registers
	{
		uint8_t rom = 1, ram = 0;
		bool ram_enabled = false, mode = false, invalid_ram = false;
		void state_fields(state_archive& ar)
		{
			ar.bounded(rom, uint8_t(63));
			ar.bounded(ram, uint8_t(15));
			ar(ram_enabled, mode, invalid_ram);
		}
	};
	struct mmc_registers
	{
		mapping entry{};
		mbc_registers mbc{}, backup{0, 0, false, false, false};
		uint8_t index = 0, command = 0, args[7]{}, arg_mask = 0;
		bool mmc_enabled = false, mbc_enabled = true, mapping_enabled = true;
		bool wp_unlocked = false, write_enabled = false, reset_pending = false;
	} state;

	const mapping& active_map() { return state.mapping_enabled ? state.entry : full_map; }
	unsigned mbc_type() { return active_map()[0] >> 5; }
	bool mmc_address(uint16_t addr) { return addr >= 0x120 && addr <= 0x13F; }

	void select_mapping(uint8_t index)
	{
		state.index = index;
		state.entry = {};
		if (macronix_hidden(0x7F) == 0 && macronix_hidden(uint8_t(index * 3)) < 0xC0)
			state.entry = {macronix_hidden(uint8_t(index * 3)),
				uint8_t(macronix_hidden(uint8_t(index * 3 + 1)) & 0xBF),
				uint8_t(macronix_hidden(uint8_t(index * 3 + 2)) & 0x3F)};
		state.mapping_enabled = state.mbc_enabled = true;
		state.mmc_enabled = false;
		state.mbc = {};
		macronix_reset_read_mode();
	}

	void mbc_write(uint16_t addr, uint8_t value)
	{
		const auto type = mbc_type();
		auto& mbc = state.mbc;
		if (!type) return;
		if (type == 2)
		{
			if (addr < 0x4000)
			{
				if (addr & 0x100) mbc.rom = value & 15;
				else mbc.ram_enabled = (value & 15) == 10;
			}
			return;
		}
		switch (addr >> 13)
		{
		case 0: mbc.ram_enabled = (type == 5 ? value : value & 15) == 10; break;
		case 1:
			if (type < 4 || addr < 0x3000) mbc.rom = value & 63;
			break;
		case 2:
			if (type == 3)
			{
				mbc.invalid_ram = (value & 12) != 0;
				if (!mbc.invalid_ram) mbc.ram = value & 3;
			}
			else mbc.ram = value & (type == 1 ? 3 : 15);
			break;
		case 3: if (type == 1) mbc.mode = (value & 1) != 0; break;
		}
	}

	bool args_match(unsigned index, uint8_t value)
	{
		return (state.arg_mask & (1u << index)) && state.args[index] == value;
	}

	void execute_command()
	{
		const auto command = state.command;
		if (command == 0x09 && args_match(0, 0xAA) && args_match(1, 0x55))
			state.mmc_enabled = true;
		if (!state.mmc_enabled) return;
		if (command >= 0x80)
		{
			select_mapping(command & 63);
			if (command < 0xC0) state.reset_pending = true;
			return;
		}
		switch (command)
		{
		case 0x02: case 0x03:
			if (state.wp_unlocked) state.write_enabled = command == 0x02;
			break;
		case 0x04:
			state.mapping_enabled = false;
			state.backup = state.mbc;
			state.mbc = {};
			break;
		case 0x05: state.mapping_enabled = true; state.mbc = state.backup; break;
		case 0x08: state.mmc_enabled = state.wp_unlocked = false; break;
		case 0x0A:
			if (args_match(4, 0x62) && args_match(5, 0x04)) state.wp_unlocked = true;
			break;
		case 0x0F:
			if ((state.arg_mask & 0x70) == 0x70)
			{
				const auto addr = uint16_t(uint16_t(state.args[4]) << 8 | state.args[5]);
				if (addr < 0x8000 && !mmc_address(addr))
					macronix_write(gb_memory_rom_address(addr), state.args[6], state.write_enabled);
			}
			break;
		case 0x10: state.mbc_enabled = false; break;
		case 0x11: state.mbc_enabled = true; break;
		}
	}

	uint8_t mmc_read(uint16_t addr)
	{
		switch (addr)
		{
		case 0x120: return 0x21;
		case 0x121: return uint8_t(state.index << 2 | unsigned(state.write_enabled) << 1 | unsigned(state.wp_unlocked));
		case 0x122: case 0x123: case 0x124: return active_map()[addr - 0x122];
		case 0x125: return 0x87;
		case 0x126: return 0x78;
		case 0x127: return 0x5A;
		case 0x13F: return 0xA5;
		default: return 0;
		}
	}
}

size_t gb_memory_boot_offset(const uint8_t* map)
{
	return map[0x7F] == 0 && map[0] < 0xC0 ? size_t(map[1] & 31) * 0x8000u : 0;
}

void gb_memory_reset(const uint8_t* rom, const uint8_t* map)
{
	macronix_reset(0x89, rom, map);
	gb_memory_power_mapping();
}

void gb_memory_power_mapping()
{
	state = {};
	select_mapping(0);
}

uint32_t gb_memory_rom_address(uint16_t addr)
{
	const auto& map = active_map();
	const unsigned type = mbc_type(), size = (map[0] >> 2) & 7;
	unsigned bank = 0;
	if (addr >= 0x4000)
	{
		bank = type == 1 ? state.mbc.rom & 31 : type == 2 ? state.mbc.rom & 15 : state.mbc.rom;
		if (!bank && type != 5) bank = 1;
		if (type == 1) bank |= (state.mbc.ram & 1) << 5;
	}
	if (!type) bank = 0;
	if (size == 7) bank = 0;
	else bank &= (2u << (size < 5 ? size : 5)) - 1;
	const unsigned low = addr & (!type && size != 7 ? 0x7FFF : 0x3FFF);
	return (unsigned(map[1] & 63) * 0x8000u + bank * 0x4000u + low) & 0xFFFFF;
}

uint8_t gb_memory_read(uint16_t addr)
{
	return state.mmc_enabled && mmc_address(addr) ? mmc_read(addr) : macronix_read(gb_memory_rom_address(addr));
}
uint8_t gb_memory_peek(uint16_t addr)
{
	return state.mmc_enabled && mmc_address(addr) ? mmc_read(addr) : macronix_peek(gb_memory_rom_address(addr));
}
void gb_memory_write(uint16_t addr, uint8_t value)
{
	// The original bus access goes to either MBC latches or the flash.
	// MMC register writes are intercepted only if already enabled.
	const bool mmc = mmc_address(addr);
	if (state.mbc_enabled) mbc_write(addr, value);
	else if (!state.mmc_enabled || !mmc)
		macronix_write(gb_memory_rom_address(addr), value, state.write_enabled);
	if (!mmc) return;
	if (addr == 0x120) { state.command = value; state.arg_mask = 0; }
	else if (addr <= 0x127)
	{
		state.args[addr - 0x121] = value;
		state.arg_mask |= uint8_t(1u << (addr - 0x121));
	}
	else if (addr == 0x13F && value == 0xA5)
	{
		execute_command();
		state.arg_mask = 0;
		state.command = 0;
	}
}

uint8_t* gb_memory_ram_cell(uint16_t addr)
{
	const auto& map = active_map();
	const unsigned type = mbc_type(), size = ((map[0] & 3) << 1) | (map[1] >> 7);
	if (!size || size >= 6 || (type && !state.mbc.ram_enabled) || (type == 3 && state.mbc.invalid_ram)) return nullptr;
	const unsigned sizes[] = {0, 2048, 8192, 32768, 65536, 131072};
	unsigned bank = type == 0 || type == 2 || (type == 1 && !state.mbc.mode) ? 0 : state.mbc.ram;
	const unsigned span = type == 2 && size == 1 ? 512 : sizes[size];
	unsigned offset = (type == 0 ? unsigned(addr) : unsigned(addr & 0x1FFF)) + bank * 0x2000u;
	offset = (offset & (span - 1)) + unsigned(map[2] & 63) * 0x800u;
	return eram + (offset & (gb_memory_sram_size - 1));
}

bool gb_memory_take_reset()
{
	const bool reset = state.reset_pending;
	state.reset_pending = false;
	return reset;
}

void gb_memory_state_fields(state_archive& ar)
{
	ar.checked(state.entry[0], [](uint8_t v) { return v < 0xC0; });
	ar.checked(state.entry[1], [](uint8_t v) { return !(v & 0x40); });
	ar.bounded(state.entry[2], uint8_t(63));
	ar(state.mbc, state.backup);
	ar.bounded(state.index, uint8_t(63));
	ar(state.command, state.args);
	ar.bounded(state.arg_mask, uint8_t(127));
	ar(state.mmc_enabled, state.mbc_enabled, state.mapping_enabled, state.wp_unlocked,
		state.write_enabled, state.reset_pending);
	macronix_protection_state(ar);
	macronix_state_fields(ar);
}
