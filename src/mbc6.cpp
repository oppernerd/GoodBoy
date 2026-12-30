#include "mbc6.h"
#include "macronix_flash.h"
#include "save_state.h"

namespace
{
	struct mapper_state
	{
		uint8_t rom[2] = {2, 3};
		uint8_t ram[2] = {0, 1};
		bool select[2] = {};
		bool ram_enabled = false, flash_enabled = false, write_enabled = false;
	} state;
	uint32_t physical(unsigned window, uint16_t addr)
	{
		return uint32_t(state.rom[window] & 0x7F) * 0x2000u + (addr & 0x1FFF);
	}
}

void mbc6_reset() { state = {}; macronix_reset(0x81); }
void mbc6_detach() { macronix_detach(); }
void mbc6_bind_frame_clock(const uint32_t& clock) { macronix_bind_frame_clock(clock); }
void mbc6_frame_boundary(uint32_t clocks) { macronix_frame_boundary(clocks); }
void mbc6_synchronize() { macronix_synchronize(); }

mbc6_mapping_change mbc6_write_control(uint16_t addr, uint8_t value)
{
	switch (addr >> 10)
	{
	case 0:
		state.ram_enabled = (value & 15) == 10;
		return mbc6_mapping_change::ram;
	case 1: case 2:
		state.ram[(addr >> 10) - 1] = uint8_t(value & 7);
		return mbc6_mapping_change::ram;
	case 3:
		state.flash_enabled = (value & 1) != 0;
		return mbc6_mapping_change::rom;
	case 4:
		if (addr == 0x1000) state.write_enabled = (value & 1) != 0;
		break;
	case 8: case 9: case 12: case 13:
		state.rom[(addr >> 12) & 1] = value;
		return mbc6_mapping_change::rom;
	case 10: case 11: case 14: case 15:
		state.select[(addr >> 12) & 1] = (value & 8) != 0;
		return mbc6_mapping_change::rom;
	default: break;
	}
	return mbc6_mapping_change::none;
}
uint8_t mbc6_rom_bank(unsigned window) { return state.rom[window]; }
bool mbc6_flash_selected(unsigned window) { return state.select[window]; }
bool mbc6_flash_mapped(unsigned window)
{
	return state.select[window] && state.flash_enabled && !(state.rom[window] & 0x80);
}
bool mbc6_ram_enabled() { return state.ram_enabled; }
uint8_t mbc6_ram_bank(unsigned window) { return state.ram[window]; }
uint8_t mbc6_read_flash(unsigned window, uint16_t addr) { return macronix_read(physical(window, addr)); }
uint8_t mbc6_peek_flash(unsigned window, uint16_t addr) { return macronix_peek(physical(window, addr)); }
uint8_t mbc6_peek_physical_flash(uint32_t addr) { return macronix_physical(addr); }
void mbc6_write_flash(unsigned window, uint16_t addr, uint8_t value)
{
	if (mbc6_flash_mapped(window)) macronix_write(physical(window, addr), value, state.write_enabled);
}

bool mbc6_flash_alias(const std::filesystem::path& rom) { return macronix_flash_alias(rom); }
void mbc6_load_flash(const std::filesystem::path& rom, std::string* errors) { macronix_load_flash(rom, errors); }
void mbc6_save_flash(const std::filesystem::path& rom, std::string* errors) { macronix_save_flash(rom, errors); }

void mbc6_state_fields(state_archive& ar)
{
	if (ar.saving()) macronix_synchronize();
	ar(state.rom, state.select, state.ram_enabled, state.flash_enabled, state.write_enabled);
	macronix_protection_state(ar);
	for (auto& bank : state.ram) ar.bounded(bank, uint8_t(7));
	macronix_state_fields(ar);
}
