#pragma once
#include <stdint.h>
#include "save_state.h"

// Raw write-only latches. No derived bank numbers or host timing state.
struct mmm01_registers
{
	uint8_t enable = 0;
	uint8_t rom = 0;
	uint8_t ram = 0;
	uint8_t mode = 0;

	bool mapped() const { return (enable & 0x40) != 0; }
	bool ram_enabled() const { return (enable & 0x0F) == 0x0A; }
	uint8_t rom_mask() const { return uint8_t((mode >> 1) & 0x1E); }
	uint8_t ram_mask() const { return uint8_t((enable >> 4) & 3); }
	bool multiplex() const { return (mode & 0x40) != 0; }
	uint8_t ram_low() const { return uint8_t(ram & 3); }
	uint8_t ram_lower() const { return uint8_t((mode & 1) ? ram_low() : ram_low() & ram_mask()); }

	void rom_banks(uint16_t& lower, uint16_t& upper) const
	{
		if (!mapped())
		{
			// All high ROM address lines are asserted until game selection.
			lower = 0x1FE;
			upper = 0x1FF;
			return;
		}
		const uint16_t high = uint16_t((ram & 0x30) << 3);
		const uint16_t mid = uint16_t((rom >> 5) & 3);
		const uint8_t low = uint8_t(rom & 0x1F);
		const uint8_t mask = rom_mask();
		// Zero adjustment is on the decoder output, never the latch.
		const uint8_t selected = (low & ~mask) ? low : uint8_t(low | 1);
		lower = uint16_t(high | ((multiplex() ? ram_lower() : mid) << 5) | (low & mask));
		upper = uint16_t(high | ((multiplex() ? ram_low() : mid) << 5) | selected);
	}

	uint16_t ram_bank() const
	{
		return uint16_t((ram & 0x0C) | (multiplex() ? (rom >> 5) & 3 : ram_lower()));
	}

	bool write(uint16_t addr, uint8_t value)
	{
		// Mask bits inhibit later writes even before the mapping latch
		// is set. Mapping cannot be undone by any guest register write.
		uint8_t* reg;
		uint8_t writable;
		if (addr < 0x2000)
		{
			reg = &enable;
			writable = mapped() ? 0x0F : 0x7F;
		}
		else if (addr < 0x4000)
		{
			reg = &rom;
			writable = uint8_t((mapped() ? 0x1F : 0x7F) & ~rom_mask());
		}
		else if (addr < 0x6000)
		{
			reg = &ram;
			writable = uint8_t((mapped() ? 3 : 0x7F) & ~ram_mask());
		}
		else
		{
			reg = &mode;
			writable = uint8_t((mapped() ? 1 : 0x7D) & ((ram & 0x40) ? 0x7C : 0x7F));
		}
		const uint8_t next = uint8_t((*reg & ~writable) | (value & writable));
		if (next == *reg) return false;
		*reg = next;
		return true;
	}

	void state_fields(state_archive& ar)
	{
		ar.bounded(enable, uint8_t(0x7F));
		ar.bounded(rom, uint8_t(0x7F));
		ar.bounded(ram, uint8_t(0x7F));
		ar.checked(mode, [](uint8_t v) { return (v & 0x82) == 0; });
	}
};

inline mmm01_registers mmm01;
