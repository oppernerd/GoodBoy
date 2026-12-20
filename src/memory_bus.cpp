#include "memory_bus.h"
#include "cart.h"
#include "cart_type.h"
#include "timer.h"
#include "interrupts.h"
#include "ppu.h"
#include "joypad.h"
#include "apu.h"
#include "rtc.h"
#include "dma.h"
#include "serial.h"
#include <stdio.h>
#include "emulator_core.h"

uint16_t rom_bank_number = 1;
uint8_t mbc1_bank_high = 0;
uint16_t ram_bank_number = 0;
bool ram_enabled = false;
bool rom_ram_mode_select = false;
uint8_t memory[MEMORY_SIZE] = { 0x00 };
uint8_t eram[ERAM_SIZE] = { 0x00 };
extern size_t cartridge_ram_size;
uint32_t sram_write_count[4] = {};

void memory_bus_init_wram()
{
	// Deterministic DMG cold-power WRAM profile. Real SRAM power-on
	// bits vary by chip; this represents the observed A8 polarity
	// bias rather than assuming RAM was cleared by the boot ROM.
	for (uint16_t offset = 0; offset < 0x2000; ++offset)
		memory[0xC000 + offset] = (offset & 0x0100) ? 0x00 : 0xFF;
}

static inline bool memory_bus_oam_blocked()
{
	return (memory[0xFF40] & 0x80) &&
		(LCDS_PPU_MODE == LCDS_MODE_2_OAM_SEARCH ||
			LCDS_PPU_MODE == LCDS_MODE_3_DRAWING);
}

// Only these standard MBC3 cartridge types contain an RTC.
static inline bool memory_bus_has_rtc()
{
	const uint8_t type = cartridge_header->cartridge_type;
	return type == 0x0F || type == 0x10;
}

static inline bool memory_bus_rtc_selected()
{
	return memory_bus_has_rtc() &&
		ram_bank_number >= 0x08 && ram_bank_number <= 0x0C;
}

// MBC5 rumble variants use bit 3 for motor control, not RAM banking.
static inline bool memory_bus_has_rumble()
{
	const uint8_t type = cartridge_header->cartridge_type;
	return type >= 0x1C && type <= 0x1E;
}

static bool memory_bus_eram_address(
	const uint16_t addr, uint32_t& offset)
{
	const cart_type_info& cart_info =
		cart_type_data[cartridge_header->cartridge_type];

	// MBC2 has 512 internal 4-bit RAM cells.
	if (cart_info.type == CART_TYPE::MBC2)
	{
		if (!ram_enabled) return false;

		offset = addr & 0x01FF;
		return offset < ERAM_SIZE;
	}

	const uint16_t ram_banks = cart_get_ram_bank_count();

	if (ram_banks == 0) return false;

	offset = addr - 0xA000;

	if (cart_info.type == CART_TYPE::MBC1)
	{
		if (!ram_enabled) return false;

		const uint16_t bank =
			rom_ram_mode_select && !cartridge_mbc1_multicart
			? mbc1_bank_high % ram_banks
			: 0;

		offset += bank * 0x2000u;
	}
	else if (cart_info.type == CART_TYPE::MBC3)
	{
		// RTC and invalid register selections must not alias SRAM.
		if (!ram_enabled || ram_bank_number > 0x03)
			return false;

		offset += (ram_bank_number % ram_banks) * 0x2000u;
	}
	else if (cart_info.type == CART_TYPE::MBC5)
	{
		if (!ram_enabled) return false;

		offset += (ram_bank_number % ram_banks) * 0x2000u;
	}
	else if (cart_info.type != CART_TYPE::NO_MBC)
	{
		return false;
	}

	if (cartridge_header->ram_size == 0x01)
	{
		offset &= 0x07FF;
	}

	return offset < cartridge_ram_size &&
		offset < ERAM_SIZE;
}

bool memory_bus_plan_io_write(const uint16_t addr, const uint8_t value,
	cpu_bus_write_plan& plan)
{
	// DIV reset is asserted during the T2 write aperture. All consumers
	// observe the same divider transition, not an APU-specific early edge.
	if (addr == 0xFF04)
	{
		plan = cpu_bus_write_plan::commit({ 2 }, value);
		return true;
	}

	// IF is latched one clock before the cycle completes. Peripheral
	// requests asserted on the final clock survive this CPU write.
	if (addr == ADDR_IO_IF)
	{
		plan = cpu_bus_write_plan::commit({ 3 }, value);
		return true;
	}

	// Decode the owning I/O domain once. The APU and PPU alone
	// select the clock phases of their respective write latches.
	if (addr >= 0xFF10 && addr <= 0xFF3F)
		return apu_plan_cpu_write(addr, value, plan);
	if (addr >= 0xFF40 && addr <= 0xFF4B)
		return ppu_plan_cpu_write(addr, value, plan);
	return false;
}

bool memory_bus_oam_read_needs_aperture()
{
    return ppu_oam_cpu_read_needs_aperture();
}

void memory_bus_open_cpu_read(uint16_t addr)
{
    if (dma_cpu_bus_blocked(addr))
        return;
    if (addr >= 0xFE00 && addr <= 0xFE9F)
        ppu_open_cpu_oam_read(addr);
    else if (addr >= 0xFF30 && addr <= 0xFF3F)
        apu_open_wave_cpu_read(addr);
}

void memory_bus_close_cpu_read(uint16_t addr)
{
    if (addr >= 0xFE00 && addr <= 0xFE9F)
        ppu_close_cpu_oam_read();
    else if (addr >= 0xFF30 && addr <= 0xFF3F)
        apu_close_wave_cpu_read();
}

uint8_t memory_bus_read(
	const uint16_t addr,
	const bool dma_access)
{
	// A CPU read on the DMA-owned source bus sees the transferred
	// byte, not the contents of its requested address. OAM remains
	// inaccessible and the independent bus/internal I/O are unaffected.
	if (!dma_access && dma_cpu_bus_blocked(addr))
		return dma_cpu_conflict_read(addr);

	if (addr <= 0x7FFF)
	{
		const cart_type_info& cart_info =
			cart_type_data[cartridge_header->cartridge_type];

		if (cart_info.type == CART_TYPE::MBC1)
		{
			const uint16_t num_banks =
				cart_get_rom_bank_count();

			if (num_banks == 0) return 0xFF;

			uint16_t bank = 0;

			const uint8_t high_shift =
				cartridge_mbc1_multicart ? 4 : 5;

			const uint8_t low_mask =
				cartridge_mbc1_multicart ? 0x0F : 0x1F;

			if (addr < 0x4000)
			{
				if (rom_ram_mode_select)
				{
					bank =
						(mbc1_bank_high << high_shift) %
						num_banks;
				}
			}
			else
			{
				bank =
					((mbc1_bank_high << high_shift) |
						(rom_bank_number & low_mask)) %
					num_banks;
			}

			return cartridge_data[
				0x4000u * bank + (addr & 0x3FFF)];
		}

		if (cart_info.type == CART_TYPE::MBC2 ||
			cart_info.type == CART_TYPE::MBC3 ||
			cart_info.type == CART_TYPE::MBC5)
		{
			const uint16_t num_banks =
				cart_get_rom_bank_count();

			if (num_banks == 0) return 0xFF;

			const uint16_t bank =
				addr < 0x4000 ? 0 :
				rom_bank_number % num_banks;

			return cartridge_data[
				0x4000u * bank + (addr & 0x3FFF)];
		}

		if (addr < 0x4000 || cart_info.type == CART_TYPE::NO_MBC)
			return cartridge_data[addr];

		return 0xFF;
	}

	if (addr <= 0x9FFF) // VRAM
		return (!dma_access && ppu_vram_read_blocked())
		? 0xFF : memory[addr];

	if (addr <= 0xBFFF) // External RAM / RTC
	{
		if (memory_bus_rtc_selected())
			return ram_enabled
			? rtc_read(static_cast<uint8_t>(ram_bank_number))
			: 0xFF;

		uint32_t offset;

		if (!memory_bus_eram_address(addr, offset))
			return 0xFF;

		const cart_type_info& cart_info =
			cart_type_data[cartridge_header->cartridge_type];

		if (cart_info.type == CART_TYPE::MBC2)
			return 0xF0 | (eram[offset] & 0x0F);

		return eram[offset];
	}

	if (addr <= 0xDFFF) // WRAM
		return memory[addr];

	if (addr <= 0xFDFF) // Echo RAM
		return memory[addr - 0x2000];

	if (addr <= 0xFE9F) // OAM
		return dma_access ? memory[addr] : ppu_read_cpu_oam(addr);

	if (addr <= 0xFEFF) // Unusable area (DMG)
		return memory_bus_oam_blocked() ? 0xFF : 0x00;

	if (addr <= 0xFF7F)
	{
		if (addr >= 0xFF10 && addr <= 0xFF3F)
			return apu_read(addr);

		switch (addr)
		{
		case 0xFF00: return joypad_read_input();
		case 0xFF02: return memory[addr] | 0x7E;
		case 0xFF07: return timer_registers->timer_tac | 0xF8;

		case 0xFF03:
		case 0xFF08:
		case 0xFF09:
		case 0xFF0A:
		case 0xFF0B:
		case 0xFF0C:
		case 0xFF0D:
		case 0xFF0E:
			return 0xFF;

		case 0xFF0F:
			return memory[addr] | 0xE0;

		case 0xFF41:
			return ppu_read_stat();

		default:
			if (addr >= 0xFF4C && addr <= 0xFF7F)
				return 0xFF;

			return memory[addr];
		}
	}

	return memory[addr]; // HRAM and IE
}

void memory_bus_write(uint16_t addr,
	const uint8_t value)
{
	// DMA either consumes a conflicting write or redirects its address.
	// A redirected cart/VRAM write uses the same decoder as an ordinary
	// write, without another pass through DMA arbitration.
	if (dma_active && dma_cpu_bus_blocked(addr) &&
		dma_cpu_conflict_write(addr, value))
		return;

	// Existing memory mapping continues here.
	if (addr <= 0x7FFF) {
		const cart_type_info& cart_info = cart_type_data[cartridge_header->cartridge_type];
		if (cart_info.type == CART_TYPE::MBC1)
		{
			if (addr <= 0x1FFF)
				ram_enabled = (value & 0x0F) == 0x0A;
			else if (addr <= 0x3FFF)
			{
				rom_bank_number = value & 0x1F;
				if (rom_bank_number == 0) rom_bank_number = 1;
			}
			else if (addr <= 0x5FFF)
				mbc1_bank_high = value & 0x03;
			else
				rom_ram_mode_select = (value & 1) != 0;
		}
		else if (cart_info.type == CART_TYPE::MBC2 && addr <= 0x3FFF)
		{
			// A8 selects the register; writes to 4000-7FFF are ignored.
			if (addr & 0x0100)
			{
				rom_bank_number = value & 0x0F;
				if (rom_bank_number == 0) rom_bank_number = 1;
			}
			else
				ram_enabled = (value & 0x0F) == 0x0A;
		}
		else if (cart_info.type == CART_TYPE::MBC3)
		{
			if (addr <= 0x1FFF)
				ram_enabled = (value & 0x0F) == 0x0A;
			else if (addr <= 0x3FFF)
			{
				rom_bank_number = value & 0x7F;
				if (rom_bank_number == 0) rom_bank_number = 1;
			}
			else if (addr <= 0x5FFF)
				ram_bank_number = value;
			else if (memory_bus_has_rtc())
				rtc_latch(value);
		}
		else if (cart_info.type == CART_TYPE::MBC5)
		{
			if (addr <= 0x1FFF)
				ram_enabled = (value & 0x0F) == 0x0A;
			else if (addr <= 0x2FFF)
				rom_bank_number = (rom_bank_number & 0x100) | value;
			else if (addr <= 0x3FFF)
				rom_bank_number = (rom_bank_number & 0xFF) | ((value & 1) << 8);
			else if (addr <= 0x5FFF)
			{
				// Rumble motor output is not implemented.
				ram_bank_number = value & (memory_bus_has_rumble() ? 0x07 : 0x0F);
			}
			// 6000-7FFF: ignored. ROM bank zero is valid.
		}
		return;
	}
	if (addr <= 0x9FFF) // VRAM
	{
		if (!ppu_vram_write_blocked()) memory[addr] = value;
		return;
	}
	if (addr <= 0xBFFF) // External RAM / RTC
	{
		if (memory_bus_rtc_selected())
		{
			if (ram_enabled) rtc_write(static_cast<uint8_t>(ram_bank_number), value);
			return;
		}

		uint32_t offset;
		if (memory_bus_eram_address(addr, offset))
		{
			const cart_type_info& cart_info = cart_type_data[cartridge_header->cartridge_type];
			if (cart_info.type == CART_TYPE::MBC3 &&
				ram_bank_number < 4)
			{
				sram_write_count[ram_bank_number]++;
			}
			eram[offset] = cart_info.type == CART_TYPE::MBC2 ? value & 0x0F : value;
		}
		return;
	}
	if (addr <= 0xDFFF) // WRAM
	{
		memory[addr] = value;
		return;
	}
	if (addr <= 0xFDFF) // Echo RAM
	{
		memory[addr - 0x2000] = value;
		return;
	}

	if (addr <= 0xFE9F) // OAM
	{
		ppu_write_cpu_oam(addr, value);
		return;
	}
	if (addr <= 0xFEFF) return;
	if (addr <= 0xFF7F)
	{
		if (addr >= 0xFF10 && addr <= 0xFF3F)
		{
			apu_write(addr, value);
			return;
		}
		switch (addr)
		{
		case 0xFF00: joypad_write_input(value); return;
		case 0xFF02:
			serial_on_sc_write(value);
			return;
		case 0xFF04: timer_on_div_write(value); return;
		case 0xFF05: timer_on_tima_write(value); return;
		case 0xFF06: timer_on_tma_write(value); return;
		case 0xFF07: timer_on_tac_write(value); return;
		case 0xFF0F: interrupt_flag_write(value); return;
		case 0xFF40: ppu_on_lcd_control_write(value); return;
		case 0xFF41: ppu_on_lcd_status_write(value); return;
		case 0xFF44: return; // LY is read-only.
		case 0xFF45: ppu_on_lyc_write(value); return;
		case 0xFF46:
			memory[addr] = value;
			dma_start(value);
			return;
		case 0xFF47:
		case 0xFF48:
		case 0xFF49:
			ppu_on_palette_write(addr, value);
			return;
		default:
			memory[addr] = value;
#if CORE_RENDER_PPU_DEBUG
			if (addr == 0xFF42 || addr == 0xFF43)
				ppu_debug_capture_scroll_write(addr);
#endif
			return;
		}
	}
	if (addr == 0xFFFF)
		interrupt_enable_write(value);
	else
		memory[addr] = value;
}
