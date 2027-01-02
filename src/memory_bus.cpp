#include "save_state.h"
#include "cgb_clock.h"
#include "boot_ram.h"
#include "cgb_infrared.h"
#include "memory_bus.h"
#include "cheats.h"
#include "cart.h"
#include "cart_type.h"
#include "tpp1.h"
#include "mbc1.h"
#include "mbc2.h"
#include "mbc3.h"
#include "mbc5.h"
#include "mbc7.h"
#include "mbc6.h"
#include "gb_memory.h"
#include "macronix_flash.h"
#include "tama5.h"
#include "mmm01.h"
#include "gb_camera.h"
#include "huc1.h"
#include "huc3.h"
#include "timer.h"
#include "interrupts.h"
#include "ppu.h"
#include "joypad.h"
#include "apu.h"
#include "rtc.h"
#include "dma.h"
#include "serial.h"
#include <stdio.h>
#include <atomic>
#include "emulator_core.h"

// The emulation worker owns the motor latch and integration cursor.
// Borrow the existing frame-clock counter, just as the RTC does. Only
// actual motor transitions and frame boundaries consume elapsed clocks.
static const uint32_t* rumble_frame_clock = nullptr;
static bool rumble_active = false;
static uint32_t rumble_cursor = 0;
static uint32_t rumble_on_clocks = 0;
static uint32_t rumble_frames = 0;
static unsigned tpp1_rumble_remainder = 0;
static void tpp1_rumble_settle(uint32_t now)
{
	const unsigned maximum = tpp1_max_rumble();
	if (maximum)
	{
		const auto weighted = uint64_t(now - rumble_cursor) * tpp1.rumble + tpp1_rumble_remainder;
		rumble_on_clocks += uint32_t(weighted / maximum);
		tpp1_rumble_remainder = unsigned(weighted % maximum);
	}
	rumble_cursor = now;
}
static void tpp1_rumble_set(unsigned requested)
{
	const auto maximum = tpp1_max_rumble();
	const auto speed = uint8_t(requested < maximum ? requested : maximum);
	if (rumble_frame_clock && speed != tpp1.rumble) tpp1_rumble_settle(*rumble_frame_clock);
	tpp1.rumble = speed;
	rumble_active = speed != 0;
}

// Publish both cumulative counters in one atomic operation. The host can
// subtract two snapshots even when it misses intermediate publications.
static std::atomic<uint64_t> rumble_published{0};

memory_bus_rumble_sample memory_bus_rumble_snapshot()
{
	const uint64_t sample = rumble_published.load(std::memory_order_relaxed);
	return {static_cast<uint32_t>(sample >> 32), static_cast<uint32_t>(sample)};
}

void memory_bus_reset_rumble()
{
	rumble_frame_clock = nullptr;
	rumble_active = false;
	rumble_cursor = 0;
	rumble_on_clocks = 0;
	rumble_frames = 0;
	tpp1_rumble_remainder = 0;
	rumble_published.store(0, std::memory_order_relaxed);
}

static void memory_bus_rumble_set(bool active)
{
	if (!rumble_frame_clock || rumble_active == active) return;
	const uint32_t now = *rumble_frame_clock;
	if (rumble_active) rumble_on_clocks += now - rumble_cursor;
	rumble_cursor = now;
	rumble_active = active;
}

// Called at the existing frame boundary. Only settle the completed
// frame; any scheduler overshoot belongs to the next frame and is
// accounted for by its first transition or boundary.
void memory_bus_rumble_frame_boundary(uint32_t frame_clocks)
{
	if (!rumble_frame_clock) return;
	if (cartridge_tpp1) tpp1_rumble_settle(frame_clocks);
	else if (rumble_active) rumble_on_clocks += frame_clocks - rumble_cursor;
	rumble_cursor = 0;
	++rumble_frames;
	rumble_published.store((uint64_t(rumble_frames) << 32) | rumble_on_clocks,
		std::memory_order_relaxed);
}

uint16_t rom_bank_number = 1;
uint8_t mbc1_bank_high = 0;
uint16_t ram_bank_number = 0;
bool ram_enabled = false;
bool rom_ram_mode_select = false;
uint8_t memory[MEMORY_SIZE] = { 0x00 };
// CPU-selected VRAM window; the PPU has its own independent bank selection.
uint8_t cgb_vram_bank1[0x2000] = {};
static uint8_t* cpu_vram_window = memory + 0x8000;
static uint8_t cgb_vbk = 0;
// C000-CFFF always selects bank zero. D000-DFFF and its echo share
// one decoded window; selecting zero aliases bank one.
static uint8_t cgb_wram_extra[6][0x1000];
static uint8_t* wram_windows[2] = { memory + 0xC000, memory + 0xD000 };
static uint8_t cgb_svbk = 0;
// RP is isolated in the CGB I/O path. The analog envelope advances lazily
// in the oscillator coordinate, independent of CPU speed and DIV resets.
static cgb_infrared_receiver infrared_receiver;
static memory_bus_ir_output_callback infrared_output_callback = nullptr;
static void (*infrared_sync_callback)() = nullptr;

void memory_bus_reset_infrared()
{
	const bool led_was_on = (memory[0xFF56] & 1) != 0;
	infrared_receiver.reset();
	memory[0xFF56] = 0;
	if (led_was_on && infrared_output_callback)
		infrared_output_callback(false, cgb_clock.master_ticks);
}

void memory_bus_set_infrared_input(bool light)
{
	memory_bus_set_infrared_input_at(cgb_clock.master_ticks, light);
}

void memory_bus_set_infrared_input_at(uint64_t master_ticks, bool light)
{
	if (cgb_clock.native_mode)
		infrared_receiver.set_input(master_ticks, memory[0xFF56], light);
}

void memory_bus_set_infrared_sync_callback(void (*callback)())
{
	infrared_sync_callback = callback;
}

bool memory_bus_infrared_led()
{
	return cgb_clock.native_mode && (memory[0xFF56] & 1);
}

void memory_bus_set_infrared_output_callback(memory_bus_ir_output_callback callback)
{
	infrared_output_callback = callback;
}


void memory_bus_write_vram_dma(uint16_t addr, uint8_t value)
{
	// Dedicated DMA write port, not the CPU's mode-3 access gate.
	cpu_vram_window[addr & 0x1FFF] = value;
}

void memory_bus_init_vram()
{
	memset(cgb_vram_bank1, 0, sizeof(cgb_vram_bank1));
	cgb_vbk = 0;
	cpu_vram_window = memory + 0x8000;
}
uint8_t eram[ERAM_SIZE] = { 0x00 };
extern size_t cartridge_ram_size;
uint32_t sram_write_count[8] = {};

// Derived ROM address decoder outputs, not additional MBC register state.
// A null window is undriven. The cartridge buffer has a stable address.
static const uint8_t* rom_windows[4] = {
	cartridge_data, cartridge_data + 0x2000, cartridge_data + 0x4000, cartridge_data + 0x6000
};
static bool rom_flash_windows[4] = {};
static uint16_t mbc6_rom_bank_count()
{
	const size_t banks = (cartridge_rom_size + 0x1FFF) / 0x2000;
	return uint16_t(banks < 128 ? banks : 128);
}
static void map_rom_pair(unsigned first, const uint8_t* base)
{
	rom_windows[first] = base;
	rom_windows[first + 1] = base ? base + 0x2000 : nullptr;
}

static void memory_bus_refresh_rom_mapping()
{
	const CART_TYPE type = cart_type_data[cartridge_header->cartridge_type].type;
	// Normal 16 KiB windows are split into adjacent 8 KiB decoder
	// outputs. MBC6 can independently select each upper half.
	map_rom_pair(0, cartridge_data);
	map_rom_pair(2, type == CART_TYPE::NO_MBC ? cartridge_data + 0x4000 : nullptr);
	rom_flash_windows[0] = rom_flash_windows[1] = rom_flash_windows[2] = rom_flash_windows[3] = false;
	if (cartridge_tpp1)
	{
		const auto* rom = cart_rom_data();
		map_rom_pair(0, rom);
		map_rom_pair(2, tpp1.rom_bank < cart_get_rom_bank_count() ?
			rom + uint32_t(tpp1.rom_bank) * 0x4000u : nullptr);
		return;
	}
	if (cartridge_loaded && cartridge_gb_memory)
	{
		map_rom_pair(0, nullptr);
		map_rom_pair(2, nullptr);
		for (auto& window : rom_flash_windows) window = true;
		return;
	}

	if (type == CART_TYPE::MBC6)
	{
		const auto count = mbc6_rom_bank_count();
		if (!cartridge_loaded || !count) { map_rom_pair(0, nullptr); return; }
		for (unsigned i = 0; i < 2; ++i)
		{
			const auto bank = mbc6_rom_bank(i);
			if (mbc6_flash_selected(i))
				rom_flash_windows[i + 2] = mbc6_flash_mapped(i);
			else if (!(bank & 0x80))
				rom_windows[i + 2] = cartridge_data + 0x2000u * (bank % count);
		}
		return;
	}
	if (type != CART_TYPE::MBC1 && type != CART_TYPE::MBC2 &&
		type != CART_TYPE::MBC3 && type != CART_TYPE::MBC5 && type != CART_TYPE::MBC7 &&
		type != CART_TYPE::HUC1 && type != CART_TYPE::HUC3 && type != CART_TYPE::POCKET_CAMERA && type != CART_TYPE::MMM01 && type != CART_TYPE::BANDAI_TAMA5)
		return;

	const uint16_t num_banks = cart_get_rom_bank_count();
	if (!num_banks)
	{
		map_rom_pair(0, nullptr);
		return;
	}

	uint16_t lower = 0;
	uint16_t upper = rom_bank_number;
	if (type == CART_TYPE::MBC1)
		mbc1_rom_banks(lower, upper);
	else if (type == CART_TYPE::MMM01)
		mmm01.rom_banks(lower, upper);
	else if (type == CART_TYPE::MBC7)
		upper = mbc7_rom_bank();
	else if (type == CART_TYPE::HUC1)
		upper = huc1_rom_bank;
	else if (type == CART_TYPE::HUC3)
		upper = huc3_rom_bank();
	else if (type == CART_TYPE::BANDAI_TAMA5)
		upper = tama5_rom_bank();
	map_rom_pair(0, cartridge_data + 0x4000u * (lower % num_banks));
	map_rom_pair(2, cartridge_data + 0x4000u * (upper % num_banks));
}

void memory_bus_init_wram()
{
	memory_bus_reset_rumble();
	// The CGB post-boot SVBK readback is F8; zero maps to bank one.
	cgb_svbk = 0;
	wram_windows[1] = memory + 0xD000;
	// Deterministic cold RAM, not an assertion about CGB power-on contents.
	for (auto& bank : cgb_wram_extra)
		for (unsigned offset = 0; offset < sizeof bank; ++offset)
			bank[offset] = (offset & 0x100) ? 0x00 : 0xFF;
	// Deterministic DMG cold-power WRAM profile. Real SRAM power-on
	// bits vary by chip; this represents the observed A8 polarity
	// bias rather than assuming RAM was cleared by the boot ROM.
	for (uint16_t offset = 0; offset < 0x2000; ++offset)
		memory[0xC000 + offset] = (offset & 0x0100) ? 0x00 : 0xFF;

	if (hardware_is_cgb())
		cgb_boot_ram(cgb_wram_extra[0], memory + 0xFF80,
			cgb_boot_profile_for(*cartridge_header), current_hardware_model,
			hardware_native_cgb(cartridge_header->cgb_flag));
	else
		dmg_boot_stack(memory + 0xFF80, current_hardware_model);
}

const uint8_t* memory_bus_boot_compat_palettes()
{
	return cgb_boot_selected_palette(cgb_wram_extra[0]);
}

// Physical CGB revisions have different auxiliary OAM row decoders.
// The main FE00-FE9F array is unchanged. For FEA0-FEFF, store only
// the selected cell: mirrored addresses share the same memory byte.
// CGB-E has no writable auxiliary cell; its address nibble is read back.
static inline uint16_t cgb_aux_oam_address(uint16_t addr)
{
	if (current_hardware_model == hardware_model::cgb_d)
		return addr >= 0xFEC0 ? uint16_t(addr | 0x0030) : addr;
	return uint16_t(addr & 0xFFE7); // CGB-0/A/B/C
}

static inline uint8_t cgb_aux_oam_read(uint16_t addr)
{
	if (current_hardware_model == hardware_model::cgb_e)
		return uint8_t((addr & 0xF0) | ((addr & 0xF0) >> 4));
	return memory[cgb_aux_oam_address(addr)];
}

// In addition to ordinary OAM writes, the HDMA overlap can select
// auxiliary OAM via its low source address pins. This is a physical
// SRAM write, not a CPU access (the caller owns the write strobe).
void memory_bus_write_cgb_oam(uint16_t addr, uint8_t value)
{
	if (addr < 0xFEA0)
		memory[addr] = value;
	else if (current_hardware_model != hardware_model::cgb_e)
		memory[cgb_aux_oam_address(addr)] = value;
}

static inline bool memory_bus_oam_blocked()
{
	return (memory[0xFF40] & 0x80) &&
		(LCDS_PPU_MODE == LCDS_MODE_2_OAM_SEARCH ||
			LCDS_PPU_MODE == LCDS_MODE_3_DRAWING);
}

bool memory_bus_bind_rumble_clock(const uint32_t& counter)
{
	if (cartridge_gb_memory || (cartridge_tpp1 ? !tpp1_max_rumble() : !mbc5_has_rumble())) return false;
	rumble_frame_clock = &counter;
	rumble_cursor = counter;
	return true;
}


// Derived cartridge RAM/device decoder outputs. An empty span is undriven.
// MBC2 drives only four data bits; force_high describes its open high bits.
struct eram_window_mapping
{
	uint8_t* base = nullptr;
	uint32_t* write_counter = nullptr;
	uint16_t mask = 0x1FFF;
	uint16_t limit = 0;
	uint16_t write_limit = 0;
	uint8_t force_high = 0;
	// 0: memory/undriven, 08-0C: RTC, F9: GB Memory, FA: TAMA5, FB/FC: camera SRAM/registers, FD: HuC3, FE: HuC1 IR, FF: MBC7.
	uint8_t device_register = 0;
};
static eram_window_mapping eram_windows[2];
static constexpr uint8_t gb_memory_ram_window = 0xF9;

static void memory_bus_refresh_eram_window(eram_window_mapping& eram_window)
{
	eram_window = {};
	if (cartridge_tpp1)
	{
		if (tpp1.mapping == 0 || (tpp1.mapping == 5 && cart_has_rtc()))
			eram_window.device_register = tpp1_register_window;
		else if ((tpp1.mapping == 2 || tpp1.mapping == 3) &&
			tpp1.ram_bank < cart_get_ram_bank_count())
		{
			eram_window.base = cart_sram_data() + uint32_t(tpp1.ram_bank) * 0x2000u;
			eram_window.limit = 0x2000;
			eram_window.write_limit = tpp1.mapping == 3 ? 0x2000 : 0;
		}
		return;
	}
	const CART_TYPE type = cart_type_data[cartridge_header->cartridge_type].type;

	if (type == CART_TYPE::BANDAI_TAMA5)
	{
		if (cartridge_loaded) eram_window.device_register = tama5_register_window;
		return;
	}

	if (type == CART_TYPE::POCKET_CAMERA)
	{
		if (ram_bank_number & 0x10) eram_window.device_register = gb_camera_register_window;
		else
		{
			eram_window.device_register = gb_camera_ram_window;
			eram_window.base = eram + (ram_bank_number & 15) * 0x2000u;
			eram_window.limit = 0x2000;
			eram_window.write_limit = ram_enabled ? 0x2000 : 0;
		}
		return;
	}

	// MBC7 has a peripheral register window rather than byte-addressed RAM.
	if (type == CART_TYPE::MBC7)
	{
		if (mbc7_registers_enabled()) eram_window.device_register = mbc7_register_window;
		return;
	}

	if (type == CART_TYPE::HUC1 && huc1_ir_selected)
	{
		eram_window.device_register = huc1_ir_window;
		return;
	}

	if (type == CART_TYPE::HUC3 && huc3_mode() != 0 && huc3_mode() != 0x0A)
	{
		if (huc3_mode() >= 0x0B && huc3_mode() <= 0x0E)
			eram_window.device_register = huc3_register_window;
		return;
	}

	// RTC selection precedes physical RAM size/availability. It can exist
	// even on cartridges with no external RAM. Never cache RTC data.
	if (mbc3_rtc_selected())
	{
		if (ram_enabled)
			eram_window.device_register = static_cast<uint8_t>(ram_bank_number);
		return;
	}

	// MBC2 has its own 512 four-bit cells independently of the RAM header.
	if (type == CART_TYPE::MBC2)
	{
		if (ram_enabled)
		{
			eram_window.base = eram;
			eram_window.mask = mbc2_ram_mask;
			eram_window.limit = eram_window.write_limit = mbc2_ram_size;
			eram_window.force_high = mbc2_force_high;
		}
		return;
	}

	const uint16_t ram_banks = cart_get_ram_bank_count();
	const bool enabled = type == CART_TYPE::MMM01 ? mmm01.ram_enabled() : ram_enabled;
	if (!ram_banks || (type != CART_TYPE::NO_MBC && type != CART_TYPE::HUC1 && type != CART_TYPE::HUC3 && !enabled))
		return;

	uint16_t bank = 0;
	switch (type)
	{
	case CART_TYPE::NO_MBC:
		break;
	case CART_TYPE::MBC1:
		bank = mbc1_ram_bank(ram_banks);
		break;
	case CART_TYPE::MMM01:
		bank = mmm01.ram_bank() % ram_banks;
		break;
	case CART_TYPE::MBC3:
		if (!mbc3_ram_bank_valid(ram_banks)) return;
		bank = ram_bank_number % ram_banks;
		break;
	case CART_TYPE::MBC5:
		bank = ram_bank_number % ram_banks;
		break;
	case CART_TYPE::HUC1:
		bank = huc1_ram_bank % ram_banks;
		break;
	case CART_TYPE::HUC3:
		bank = huc3_ram_bank() % ram_banks;
		break;
	default:
		return;
	}

	uint32_t offset = bank * 0x2000u;
	if (cartridge_header->ram_size == 0x01)
	{
		// Legacy 2 KiB SRAM mirrors throughout the window, including
		// the bank bits, just as in the original address decoder.
		eram_window.mask = 0x07FF;
		offset = 0;
	}

	const size_t size = cartridge_ram_size < ERAM_SIZE ? cartridge_ram_size : ERAM_SIZE;
	if (offset >= size) return;
	const size_t remaining = size - offset;
	const uint16_t span = eram_window.mask + 1;
	eram_window.base = eram + offset;
	eram_window.limit = static_cast<uint16_t>(remaining < span ? remaining : span);
	eram_window.write_limit = (type == CART_TYPE::HUC3 && huc3_mode() == 0) ? 0 : eram_window.limit;

	// Keep diagnostic write counts indexed by the selected register,
	// not the physical bank after mirroring/modulo.
	if (type == CART_TYPE::MBC3)
		eram_window.write_counter = &sram_write_count[ram_bank_number];
}

static void memory_bus_refresh_eram_mapping()
{
	if (cartridge_loaded && cartridge_gb_memory)
	{
		for (auto& window : eram_windows)
		{
			window = {};
			window.device_register = gb_memory_ram_window;
		}
		return;
	}
	if (cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MBC6)
	{
		for (unsigned i = 0; i < 2; ++i)
		{
			auto& window = eram_windows[i];
			window = {};
			if (cartridge_loaded && mbc6_ram_enabled())
			{
				window.base = eram + mbc6_ram_bank(i) * 0x1000u;
				window.mask = 0x0FFF;
				window.limit = window.write_limit = 0x1000;
			}
		}
		return;
	}
	memory_bus_refresh_eram_window(eram_windows[0]);
	eram_windows[1] = eram_windows[0];
}

void memory_bus_refresh_cartridge_mapping()
{
	memory_bus_refresh_rom_mapping();
	memory_bus_refresh_eram_mapping();
}

bool memory_bus_plan_io_write(const uint16_t addr, const uint8_t value,
	cpu_bus_write_plan& plan)
{
	// A normal-speed FF55 cancel closes the enable latch at the
	// issued bus aperture. A raster request already latched remains
	// eligible for retirement's grant. Writing a new GDMA request
	// here still cannot grant until the instruction retires.
	if (addr == 0xFF55 && cgb_clock.native_mode &&
		!cgb_clock.double_speed && !(value & 0x80))
	{
		plan = cpu_bus_write_plan::commit({ 0 }, value);
		return true;
	}
	// Native double-speed FF55 commits before the coincident DMA grant.
	if (addr == 0xFF55 && cgb_clock.native_mode && cgb_clock.double_speed)
	{
		plan = cpu_bus_write_plan::commit({ 3 }, value);
		return true;
	}
	// DIV reset is asserted during the T2 write aperture. All consumers
	// observe the same divider transition, not an APU-specific early edge.
	if (addr == 0xFF04)
	{
		plan = cpu_bus_write_plan::commit({ 2 }, value);
		return true;
	}

	// DMG and CGB normal speed latch IF one clock before completion.
	// In native CGB double speed the write follows the final peripheral
	// step, so a coincident request can be cleared by the CPU write.
	if (addr == ADDR_IO_IF)
	{
		if (cgb_clock.native_mode && cgb_clock.double_speed)
			plan = cpu_bus_write_plan::commit({ 4 }, value);
		else
			plan = cpu_bus_write_plan::commit({ 3 }, value);
		return true;
	}

	// Decode the owning I/O domain once. The APU and PPU alone
	// select the clock phases of their respective write latches.
	if (addr >= 0xFF10 && addr <= 0xFF3F)
		return apu_plan_cpu_write(addr, value, plan);
	if (addr >= 0xFF40 && addr <= 0xFF4B)
		return ppu_plan_cpu_write(addr, value, plan);
	if (addr >= 0xFF68 && addr <= 0xFF6C &&
		(cgb_clock.native_mode || (hardware_is_cgb() && (addr == 0xFF68 || addr == 0xFF6A))))
	{
		plan = cpu_bus_write_plan::commit({ 3 }, value);
		return true;
	}
	return false;
}

bool memory_bus_oam_read_needs_aperture(uint16_t addr)
{
	return ppu_oam_cpu_read_needs_aperture(addr);
}

void memory_bus_open_cpu_read(uint16_t addr)
{
	if (dma_cpu_bus_blocked(addr))
		return;
	if (addr >= 0xFE00 && addr <= 0xFEFF)
		ppu_open_cpu_oam_read(addr);
	else if (addr >= 0xFF30 && addr <= 0xFF3F)
		apu_open_wave_cpu_read(addr);
}

void memory_bus_close_cpu_read(uint16_t addr)
{
	if (addr >= 0xFE00 && addr <= 0xFEFF)
		ppu_close_cpu_oam_read();
	else if (addr >= 0xFF30 && addr <= 0xFF3F)
		apu_close_wave_cpu_read();
}

static uint8_t tpp1_read_register(uint16_t addr, bool observe)
{
	if (tpp1.mapping == 5) return tpp1_rtc_read(addr & 3);
	switch (addr & 3)
	{
	case 0: return uint8_t(tpp1.rom_bank);
	case 1: return uint8_t(tpp1.rom_bank >> 8);
	case 2: return tpp1.ram_bank;
	default: return uint8_t(0xF0 | tpp1.rumble | (cart_has_rtc() ? tpp1_rtc_status(observe) : 0));
	}
}
bool memory_bus_debug_peek(uint16_t addr, uint8_t& value)
{
	// Use precisely the same *decoded mapping* as the normal bus. Do not
	// call memory_bus_read: DMA, RTC, wave RAM, IR and cartridge devices
	// have observations or side effects that inspection must not create.
	if (addr <= 0x7FFF)
	{
		const unsigned slot = addr >> 13;
		const auto* window = rom_windows[slot];
		if (window) value = window[addr & 0x1FFF];
		else if (rom_flash_windows[slot]) value = cartridge_gb_memory ? gb_memory_peek(addr) : mbc6_peek_flash(slot - 2, addr);
		else return false;
	}
	else if (addr <= 0x9FFF)
		value = cpu_vram_window[addr & 0x1FFF];
	else if (addr <= 0xBFFF)
	{
		const auto& eram_window = eram_windows[(addr >> 12) & 1];
		const uint16_t offset = addr & eram_window.mask;
		if (eram_window.device_register == gb_memory_ram_window)
		{
			const auto* cell = gb_memory_ram_cell(addr);
			if (!cell) return false;
			value = *cell;
			return true;
		}
		if (eram_window.device_register == tpp1_register_window) { value = tpp1_read_register(addr, false); return true; }
		if (eram_window.device_register == tama5_register_window) { value = tama5_read_register(addr); return true; }
		if (eram_window.device_register == gb_camera_ram_window && gb_camera_busy()) { value = 0; return true; }
		if ((eram_window.device_register && eram_window.device_register != gb_camera_ram_window) || offset >= eram_window.limit) return false;
		value = eram_window.base[offset] | eram_window.force_high;
	}
	else if (addr <= 0xFDFF)
		value = wram_windows[(addr >> 12) & 1][addr & 0xFFF];
	else if (addr <= 0xFE9F)
		value = memory[addr]; // physical OAM, without a CPU access aperture
	else if (addr <= 0xFEFF)
	{
		if (!hardware_is_cgb()) return false;
		value = cgb_aux_oam_read(addr);
	}
	else if (addr < 0xFF80)
		return false; // live I/O, never substitute a stale backing latch
	else
		value = memory[addr]; // HRAM and IE
	return true;
}

memory_debug_banks memory_bus_debug_banks(uint16_t addr)
{
	switch (memory_debug_region_at(addr))
	{
	case memory_debug_region::rom_lower:
	case memory_debug_region::rom_upper:
	{
		const unsigned slot = addr >> 13;
		const auto* window = rom_windows[slot];
		if (cartridge_loaded && cartridge_gb_memory) return {0, 64, uint16_t(gb_memory_rom_address(addr) / 0x4000)};
		if (cartridge_loaded && cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MBC6)
		{
			const uint16_t rom_count = mbc6_rom_bank_count();
			const uint16_t mapped = rom_flash_windows[slot] ? uint16_t(rom_count + (mbc6_rom_bank(slot - 2) & 0x7F)) :
				window ? uint16_t((window - cartridge_data) / 0x2000) : memory_debug_mapped_bank;
			return {0, uint16_t(rom_count + 128), mapped};
		}
		const auto count = cart_get_rom_bank_count();
		const auto mapped = window ? uint16_t((window - cart_rom_data()) / 0x4000) : memory_debug_mapped_bank;
		// FFFF is reserved for mapped inspection by the debugger API.
		return {0, uint16_t(count > 0xFFFF ? 0xFFFF : count), mapped < count ? mapped : memory_debug_mapped_bank};
	}
	case memory_debug_region::vram:
		return {0, uint16_t(hardware_is_cgb() ? 2 : 1), uint16_t(cpu_vram_window == cgb_vram_bank1)};
	case memory_debug_region::sram:
	{
		const auto type = cart_type_data[cartridge_header->cartridge_type].type;
		const auto& eram_window = eram_windows[(addr >> 12) & 1];
		if (cartridge_loaded && cartridge_gb_memory)
		{
			const auto* cell = gb_memory_ram_cell(addr);
			return {0, 16, cell ? uint16_t((cell - eram) / 0x2000) : memory_debug_mapped_bank};
		}
		if (cartridge_tpp1)
			return {0, cart_get_ram_bank_count(), eram_window.base ? uint16_t((eram_window.base - cart_sram_data()) / 0x2000) : memory_debug_mapped_bank};
		if (type == CART_TYPE::MBC6)
			return cartridge_loaded ? memory_debug_banks{0, 8, eram_window.base ? uint16_t((eram_window.base - eram) / 0x1000) : memory_debug_mapped_bank} : memory_debug_banks{};
		// MBC7 EEPROM and unimplemented device types are not byte-addressed SRAM.
		if (type != CART_TYPE::NO_MBC && type != CART_TYPE::MBC1 && type != CART_TYPE::MBC2 &&
			type != CART_TYPE::MBC3 && type != CART_TYPE::MBC5 && type != CART_TYPE::HUC1 && type != CART_TYPE::HUC3 && type != CART_TYPE::POCKET_CAMERA && type != CART_TYPE::MMM01)
			return {};
		if (!cartridge_ram_size || cartridge_ram_size > ERAM_SIZE) return {};
		const uint16_t count = uint16_t((cartridge_ram_size + 0x1FFF) / 0x2000);
		const uint16_t mapped = eram_window.base && eram_window.limit && (!eram_window.device_register || eram_window.device_register == gb_camera_ram_window) ?
			uint16_t((eram_window.base - eram) / 0x2000) : memory_debug_mapped_bank;
		return {0, count, mapped};
	}
	case memory_debug_region::wram_fixed: return {0, 1, 0};
	case memory_debug_region::wram_banked:
		return {1, uint16_t(hardware_is_cgb() ? 7 : 1), uint16_t(cgb_svbk <= 1 ? 1 : cgb_svbk)};
	default: return {};
	}
}

std::optional<memory_debug_span> memory_bus_debug_bank_span(uint16_t addr, uint16_t bank)
{
	// Geometry only. The existing passive physical peek remains the
	// sole byte decoder; this prevents a requested bank dump from
	// silently wrapping an address into another region or mirror.
	if (!cartridge_loaded || bank == memory_debug_mapped_bank || !memory_bus_debug_banks(addr).contains(bank))
		return {};
	const auto type = cart_type_data[cartridge_header->cartridge_type].type;
	unsigned size = 0;
	switch (memory_debug_region_at(addr))
	{
	case memory_debug_region::rom_lower:
	case memory_debug_region::rom_upper:
		size = !cartridge_gb_memory && type == CART_TYPE::MBC6 ? 0x2000 : 0x4000;
		break;
	case memory_debug_region::vram: size = 0x2000; break;
	case memory_debug_region::sram:
		if (cartridge_gb_memory || cartridge_tpp1) size = 0x2000;
		else if (type == CART_TYPE::MBC6) size = 0x1000;
		else if (type == CART_TYPE::MBC2) size = mbc2_ram_mask + 1;
		else if (cartridge_header->ram_size == 0x01 && cartridge_header->cartridge_type != 0xFC) size = 0x0800;
		else size = 0x2000;
		break;
	case memory_debug_region::wram_fixed:
	case memory_debug_region::wram_banked: size = 0x1000; break;
	default: return {};
	}
	const unsigned first = unsigned(addr) & ~(size - 1);
	// The banked WRAM echo ends at FDFF, before the OAM aperture.
	const unsigned last = (std::min)(first + size - 1, memory_debug_region_at(addr) == memory_debug_region::wram_banked &&
		first >= 0xF000 ? 0xFDFFu : 0xFFFFu);
	return memory_debug_span{uint16_t(first), uint16_t(last)};
}

static uint8_t* memory_bus_debug_physical_ram(uint16_t addr, uint16_t bank)
{
	if (!memory_bus_debug_banks(addr).contains(bank)) return nullptr;
	switch (memory_debug_region_at(addr))
	{
	case memory_debug_region::vram:
		return (bank ? cgb_vram_bank1 : memory + 0x8000) + (addr & 0x1FFF);
	case memory_debug_region::sram:
	{
		// Explicit bank mode inspects real SRAM even if the CPU has
		// disabled it or mapped a peripheral instead. No device is read.
		unsigned offset = unsigned(bank) * 0x2000 + (addr & 0x1FFF);
		if (cartridge_gb_memory) return eram + offset;
		if (cartridge_tpp1) return cart_sram_data() + offset;
		if (cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MBC6)
			offset = unsigned(bank) * 0x1000 + (addr & 0xFFF);
		else if (cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MBC2)
			offset = addr & mbc2_ram_mask;
		else if (cartridge_header->ram_size == 0x01 && cartridge_header->cartridge_type != 0xFC)
			offset = addr & 0x07FF;
		return offset < cartridge_ram_size ? eram + offset : nullptr;
	}
	case memory_debug_region::wram_fixed:
	case memory_debug_region::wram_banked:
		return (bank < 2 ? memory + 0xC000 + unsigned(bank) * 0x1000 : cgb_wram_extra[bank - 2]) + (addr & 0xFFF);
	default: return nullptr;
	}
}

static uint8_t* memory_bus_debug_ram_cell(uint16_t addr, uint16_t bank)
{
	if (bank != memory_debug_mapped_bank) return memory_bus_debug_physical_ram(addr, bank);
	if (addr < 0x8000) return nullptr; // ROM and MBC controls
	if (addr <= 0x9FFF) return cpu_vram_window + (addr & 0x1FFF);
	if (addr <= 0xBFFF)
	{
		const auto& eram_window = eram_windows[(addr >> 12) & 1];
		const uint16_t offset = addr & eram_window.mask;
		if (eram_window.device_register == gb_memory_ram_window) return gb_memory_ram_cell(addr);
		if (eram_window.device_register == gb_camera_ram_window && gb_camera_busy()) return nullptr;
		if ((eram_window.device_register && eram_window.device_register != gb_camera_ram_window) || offset >= eram_window.write_limit) return nullptr;
		return eram_window.base + offset;
	}
	if (addr <= 0xFDFF) return wram_windows[(addr >> 12) & 1] + (addr & 0xFFF);
	if (addr <= 0xFE9F) return memory + addr;
	if (addr <= 0xFEFF)
		return hardware_is_cgb() && current_hardware_model != hardware_model::cgb_e ?
			memory + cgb_aux_oam_address(addr) : nullptr;
	if (addr >= 0xFF80 && addr < 0xFFFF) return memory + addr;
	return nullptr; // live I/O and IE
}

static uint8_t memory_bus_debug_ram_high(uint16_t addr, uint16_t bank)
{
	if (addr < 0xA000 || addr >= 0xC000 || cartridge_gb_memory) return 0;
	return bank == memory_debug_mapped_bank ? eram_windows[(addr >> 12) & 1].force_high :
		cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MBC2 ? mbc2_force_high : 0;
}

bool memory_bus_debug_peek_bank(uint16_t addr, uint16_t bank, uint8_t& value)
{
	if (bank == memory_debug_mapped_bank) return memory_bus_debug_peek(addr, value);
	if (addr < 0x8000)
	{
		if (!memory_bus_debug_banks(addr).contains(bank)) return false;
		if (cartridge_gb_memory) value = macronix_physical(uint32_t(bank) * 0x4000 + (addr & 0x3FFF));
		else if (cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MBC6)
		{
			const auto count = mbc6_rom_bank_count();
			value = bank < count ? cartridge_data[unsigned(bank) * 0x2000 + (addr & 0x1FFF)] :
				mbc6_peek_physical_flash(uint32_t(bank - count) * 0x2000 + (addr & 0x1FFF));
		}
		else value = cart_rom_data()[unsigned(bank) * 0x4000 + (addr & 0x3FFF)];
		return true;
	}
	const auto* cell = memory_bus_debug_physical_ram(addr, bank);
	if (!cell) return false;
	value = *cell | memory_bus_debug_ram_high(addr, bank);
	return true;
}

bool memory_bus_debug_writable(uint16_t addr, uint16_t bank)
{
	return memory_bus_debug_ram_cell(addr, bank) != nullptr;
}

memory_debug_write_result memory_bus_debug_write(uint16_t addr, uint8_t value, uint16_t bank)
{
	auto* cell = memory_bus_debug_ram_cell(addr, bank);
	if (!cell) return memory_debug_write_result::rejected;
	value &= ~memory_bus_debug_ram_high(addr, bank);
	if (*cell == value) return memory_debug_write_result::unchanged;
	*cell = value;
	// A paused edit changes storage, not the already fetched pixels,
	// OAM parser latches, opcode prefetch or any guest bus event.
	if (addr <= 0x9FFF || (addr >= 0xFE00 && addr <= 0xFEFF))
		ppu_debug_memory_changed();
	return memory_debug_write_result::changed;
}

bool memory_bus_cheat_write(uint16_t addr, uint8_t value, cheat_ram_target target, uint8_t bank)
{
	if (!cartridge_loaded) return false;
	if (target == cheat_ram_target::wram_bank)
	{
		if (!cgb_clock.native_mode || addr < 0xD000 || addr > 0xDFFF || bank < 1 || bank > 7) return false;
		return memory_bus_debug_write(addr, value, bank) != memory_debug_write_result::rejected;
	}
	if (addr >= 0xA000 && addr <= 0xBFFF)
	{
		// Only ordinary RAM. In particular do not touch RTC, IR, camera,
		// EEPROM, flash mapper or TAMA5 device windows through a cheat.
		if (cartridge_gb_memory) return false;
		const auto type = cart_type_data[cartridge_header->cartridge_type].type;
		if (type == CART_TYPE::POCKET_CAMERA || type == CART_TYPE::MBC6 || type == CART_TYPE::MBC7 || type == CART_TYPE::BANDAI_TAMA5) return false;
		if (target == cheat_ram_target::sram_bank)
			return memory_bus_debug_write(addr, value, bank) != memory_debug_write_result::rejected;
		if (target != cheat_ram_target::mapped || eram_windows[(addr >> 12) & 1].device_register) return false;
		return memory_bus_debug_write(addr, value) != memory_debug_write_result::rejected;
	}
	if (target != cheat_ram_target::mapped || !((addr >= 0xC000 && addr <= 0xFDFF) || (addr >= 0xFF80 && addr <= 0xFFFE))) return false;
	return memory_bus_debug_write(addr, value) != memory_debug_write_result::rejected;
}

uint8_t memory_bus_read(
	const uint16_t addr,
	const bool dma_access)
{
	// A CPU read on the DMA-owned source bus sees the transferred
	// byte, not the contents of its requested address. OAM remains
	// inaccessible and the independent bus/internal I/O are unaffected.
	if (!dma_access && dma_active && dma_cpu_bus_blocked(addr))
		return dma_cpu_conflict_read(addr);

	if (addr <= 0x7FFF)
	{
		// Both CPU and DMA sample the current decoded window, after
		// normal bus arbitration. No bank arithmetic on the read path.
		const unsigned slot = addr >> 13;
		const uint8_t* window = rom_windows[slot];
		if (window)
		{
			const auto original = window[addr & 0x1FFF];
			return cheats::rom_enabled ? cheats::substitute(addr, original) : original;
		}
		return rom_flash_windows[slot] ? (cartridge_gb_memory ? gb_memory_read(addr) : mbc6_read_flash(slot - 2, addr)) : 0xFF;
	}

	if (addr <= 0x9FFF) // VRAM
		return (!dma_access && ppu_vram_read_blocked() &&
			!((cgb_vram_dma_pending_edge || cgb_vram_dma_request) &&
			  cgb_vram_dma_vram_read_aperture()))
		? 0xFF : cpu_vram_window[addr & 0x1FFF];

	if (addr <= 0xBFFF) // External RAM / RTC
	{
		const auto& eram_window = eram_windows[(addr >> 12) & 1];
		if (eram_window.device_register)
		{
			if (eram_window.device_register == gb_memory_ram_window)
			{
				const auto* cell = gb_memory_ram_cell(addr);
				return cell ? *cell : 0xFF;
			}
			if (eram_window.device_register == tpp1_register_window) return tpp1_read_register(addr, true);
			if (eram_window.device_register == tama5_register_window) return tama5_read_register(addr);
			if (eram_window.device_register == gb_camera_register_window) return gb_camera_read_register(addr);
			if (eram_window.device_register == gb_camera_ram_window) return gb_camera_read_ram(eram_window.base + (addr & 0x1FFF));
			if (eram_window.device_register == mbc7_register_window) return mbc7_read_register(addr);
			if (eram_window.device_register == huc1_ir_window) return huc1_read_ir();
			if (eram_window.device_register == huc3_register_window) return huc3_read_register();
			return rtc_read(eram_window.device_register);
		}

		const uint16_t offset = addr & eram_window.mask;
		if (offset >= eram_window.limit) return 0xFF;
		return eram_window.base[offset] | eram_window.force_high;
	}

	if (addr <= 0xFDFF) // WRAM and its echo have the same decoded windows.
		return wram_windows[(addr >> 12) & 1][addr & 0xFFF];

	if (addr <= 0xFE9F) // OAM
		return dma_access ? memory[addr] : ppu_read_cpu_oam(addr);

	if (addr <= 0xFEFF)
	{
		if (hardware_is_cgb())
			return ppu_oam_read_blocked() ? 0xFF : cgb_aux_oam_read(addr);
		return memory_bus_oam_blocked() ? 0xFF : 0x00;
	}

	if (addr <= 0xFF7F)
	{
		if (addr >= 0xFF10 && addr <= 0xFF3F)
			return apu_read(addr);

		switch (addr)
		{
		case 0xFF00: return joypad_read_input();
		case 0xFF02: return memory[addr] | (cgb_clock.native_mode ? 0x7C : 0x7E);
		case 0xFF4D: return cgb_clock.key1();
		case 0xFF4F: return hardware_is_cgb() ? uint8_t(0xFE | cgb_vbk) : 0xFF;
		case 0xFF55: return cgb_clock.native_mode ? cgb_vram_dma_status() : 0xFF;
		case 0xFF56:
			if (cgb_clock.native_mode && infrared_sync_callback) infrared_sync_callback();
			return cgb_clock.native_mode ? infrared_receiver.read(
				cgb_clock.master_ticks, memory[addr], current_hardware_model == hardware_model::cgb_e) : 0xFF;
		case 0xFF70: return cgb_clock.native_mode ? uint8_t(0xF8 | cgb_svbk) : 0xFF;
		case 0xFF72: case 0xFF73:
			return hardware_is_cgb() ? memory[addr] : 0xFF;
		case 0xFF74:
			return cgb_clock.native_mode ? memory[addr] : 0xFF;
		case 0xFF76: case 0xFF77:
			return hardware_is_cgb() ? apu_read_pcm(addr) : 0xFF;
		case 0xFF75:
			return hardware_is_cgb() ? uint8_t(0x8F | (memory[addr] & 0x70)) : 0xFF;
		case 0xFF68: case 0xFF6A:
			return hardware_is_cgb() ? ppu_read_cgb_color_register(addr) : 0xFF;
		case 0xFF69: case 0xFF6B: case 0xFF6C:
			return cgb_clock.native_mode ? ppu_read_cgb_color_register(addr) : 0xFF;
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

		case 0xFF44:
			return hardware_is_cgb() ? ppu_read_ly() : memory[addr];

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
		if (cartridge_gb_memory) { gb_memory_write(addr, value); return; }
		const cart_type_info& cart_info = cart_type_data[cartridge_header->cartridge_type];
		switch (cart_info.type)
		{
		case CART_TYPE::TPP1:
			if (addr >= 0x4000) break;
			switch (addr & 3)
			{
			case 0:
				tpp1.rom_bank = uint16_t((tpp1.rom_bank & 0xFF00) | value);
				memory_bus_refresh_rom_mapping(); break;
			case 1:
				tpp1.rom_bank = uint16_t((tpp1.rom_bank & 0x00FF) | (uint16_t(value) << 8));
				memory_bus_refresh_rom_mapping(); break;
			case 2: tpp1.ram_bank = value; memory_bus_refresh_eram_mapping(); break;
			case 3:
				switch (value)
				{
				case 0: case 2: case 3: case 5:
					tpp1.mapping = value; memory_bus_refresh_eram_mapping(); break;
				case 0x10: case 0x11: case 0x14: case 0x18: case 0x19:
					if (cart_has_rtc()) tpp1_rtc_control(value);
					break;
				case 0x20: case 0x21: case 0x22: case 0x23:
					tpp1_rumble_set(value - 0x20); break;
				default: break; // undefined: leave hardware alone
				}
				break;
			}
			break;
		case CART_TYPE::MBC1:
			mbc1_write<memory_bus_refresh_rom_mapping, memory_bus_refresh_eram_mapping,
				memory_bus_refresh_cartridge_mapping>(addr, value);
			break;
		case CART_TYPE::MMM01:
			if (mmm01.write(addr, value)) memory_bus_refresh_cartridge_mapping();
			break;
		case CART_TYPE::MBC2:
			mbc2_write<memory_bus_refresh_rom_mapping, memory_bus_refresh_eram_mapping>(addr, value);
			break;
		case CART_TYPE::MBC3:
			mbc3_write<memory_bus_refresh_rom_mapping, memory_bus_refresh_eram_mapping>(addr, value);
			break;
		case CART_TYPE::MBC5:
			mbc5_write<memory_bus_refresh_rom_mapping, memory_bus_refresh_eram_mapping,
				memory_bus_rumble_set>(addr, value);
			break;
		case CART_TYPE::HUC1:
			huc1_write<memory_bus_refresh_rom_mapping, memory_bus_refresh_eram_mapping>(addr, value);
			break;
		case CART_TYPE::HUC3:
			switch (huc3_write_control(addr, value))
			{
			case huc3_mapping_change::rom: memory_bus_refresh_rom_mapping(); break;
			case huc3_mapping_change::external: memory_bus_refresh_eram_mapping(); break;
			default: break;
			}
			break;
		case CART_TYPE::POCKET_CAMERA:
			if (addr < 0x2000) { ram_enabled = (value & 15) == 10; memory_bus_refresh_eram_mapping(); }
			else if (addr < 0x4000) { rom_bank_number = value & 0x3F; memory_bus_refresh_rom_mapping(); }
			else if (addr < 0x6000) { ram_bank_number = value & 0x1F; memory_bus_refresh_eram_mapping(); }
			break;
		case CART_TYPE::MBC6:
			if (addr >= 0x4000) mbc6_write_flash((addr >> 13) - 2, addr, value);
			else switch (mbc6_write_control(addr, value))
			{
			case mbc6_mapping_change::rom: memory_bus_refresh_rom_mapping(); break;
			case mbc6_mapping_change::ram: memory_bus_refresh_eram_mapping(); break;
			default: break;
			}
			break;
		case CART_TYPE::MBC7:
			switch (mbc7_write_control(addr, value))
			{
			case mbc7_mapping_change::rom: memory_bus_refresh_rom_mapping(); break;
			case mbc7_mapping_change::registers: memory_bus_refresh_eram_mapping(); break;
			default: break;
			}
			break;
		default: break;
		}
		return;
	}
	if (addr <= 0x9FFF) // VRAM
	{
		if (!ppu_vram_write_blocked()) cpu_vram_window[addr & 0x1FFF] = value;
		return;
	}
	if (addr <= 0xBFFF) // External RAM / RTC
	{
		const auto& eram_window = eram_windows[(addr >> 12) & 1];
		if (eram_window.device_register)
		{
			if (eram_window.device_register == gb_memory_ram_window)
			{
				if (auto* cell = gb_memory_ram_cell(addr)) *cell = value;
			}
			else if (eram_window.device_register == tpp1_register_window)
			{
				if (tpp1.mapping == 5) tpp1_rtc_write(addr & 3, value);
			}
			else if (eram_window.device_register == tama5_register_window)
			{
				if (tama5_write_register(addr, value)) memory_bus_refresh_rom_mapping();
			}
			else if (eram_window.device_register == gb_camera_register_window)
				gb_camera_write_register(addr, value);
			else if (eram_window.device_register == gb_camera_ram_window)
				gb_camera_write_ram(eram_window.write_limit ? eram_window.base + (addr & 0x1FFF) : nullptr, value);
			else if (eram_window.device_register == mbc7_register_window)
				mbc7_write_register(addr, value);
			else if (eram_window.device_register == huc1_ir_window)
				huc1_write_ir(value);
			else if (eram_window.device_register == huc3_register_window)
				huc3_write_register(value);
			else
				rtc_write(eram_window.device_register, value);
			return;
		}

		const uint16_t offset = addr & eram_window.mask;
		if (offset < eram_window.write_limit)
		{
			if (eram_window.write_counter)
				++*eram_window.write_counter;
			eram_window.base[offset] = value & ~eram_window.force_high;
		}
		return;
	}

	if (addr <= 0xFDFF) // WRAM and echo
	{
		wram_windows[(addr >> 12) & 1][addr & 0xFFF] = value;
		return;
	}

	if (addr <= 0xFE9F) // OAM
	{
		ppu_write_cpu_oam(addr, value);
		return;
	}
	if (addr <= 0xFEFF)
	{
		if (hardware_is_cgb() && !ppu_oam_write_blocked())
			memory_bus_write_cgb_oam(addr, value);
		return;
	}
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
		case 0xFF4D:
			if (hardware_is_cgb()) cgb_clock.write_key1(value);
			else memory[addr] = value; // retain the original DMG backing-byte behavior
			return;
		case 0xFF4F:
			if (cgb_clock.native_mode)
			{
				cgb_vbk = value & 1;
				cpu_vram_window = cgb_vbk ? cgb_vram_bank1 : memory + 0x8000;
			}
			else memory[addr] = value; // preserve the DMG backing byte
			return;
		case 0xFF51: case 0xFF52: case 0xFF53: case 0xFF54: case 0xFF55:
			if (cgb_clock.native_mode) cgb_vram_dma_write(addr, value);
			else memory[addr] = value;
			return;
		case 0xFF56:
			if (cgb_clock.native_mode)
			{
				if (infrared_sync_callback) infrared_sync_callback();
				const uint8_t old = memory[addr];
				infrared_receiver.settle(cgb_clock.master_ticks, old);
				memory[addr] = value & 0xC1;
				if (((old ^ value) & 1) && infrared_output_callback)
					infrared_output_callback((value & 1) != 0, cgb_clock.master_ticks);
			}
			else memory[addr] = value; // preserve the original backing-byte behavior
			return;
		case 0xFF70:
			if (cgb_clock.native_mode)
			{
				cgb_svbk = value & 7;
				wram_windows[1] = cgb_svbk <= 1 ? memory + 0xD000 : cgb_wram_extra[cgb_svbk - 2];
			}
			else memory[addr] = value;
			return;
		case 0xFF68: case 0xFF6A:
			if (hardware_is_cgb()) ppu_write_cgb_color_register(addr, value);
			else memory[addr] = value;
			return;
		case 0xFF69: case 0xFF6B: case 0xFF6C:
			if (cgb_clock.native_mode) ppu_write_cgb_color_register(addr, value);
			else memory[addr] = value;
			return;
		case 0xFF72: case 0xFF73: case 0xFF74:
			memory[addr] = value;
			return;
		case 0xFF76: case 0xFF77:
			if (!hardware_is_cgb()) memory[addr] = value;
			return;
		case 0xFF75:
			memory[addr] = hardware_is_cgb() ? uint8_t(value & 0x70) : value;
			return;
		case 0xFF04: timer_on_div_write(value); return;
		case 0xFF05: timer_on_tima_write(value); return;
		case 0xFF06: timer_on_tma_write(value); return;
		case 0xFF07: timer_on_tac_write(value); return;
		case 0xFF0F: interrupt_flag_write(value); return;
		case 0xFF40: ppu_on_lcd_control_write(value); return;
		case 0xFF43: ppu_on_scx_write(value); return;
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
		case 0xFF4A:
		case 0xFF4B:
			ppu_on_window_position_write(addr, value);
			return;
		default:
			memory[addr] = value;
			if (addr == 0xFF42)
				ppu_debug_capture_scroll_write(addr);
			return;
		}
	}
	if (addr == 0xFFFF)
		interrupt_enable_write(value);
	else
		memory[addr] = value;
}



void memory_bus_state(state_archive& ar)
{
	if (cartridge_gb_memory) gb_memory_state_fields(ar);
	else if (cartridge_tpp1) ar(tpp1);
	else if (cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MMM01)
		ar(mmm01);
	else if (cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::MBC6)
		mbc6_state_fields(ar);
	else if (cart_type_data[cartridge_header->cartridge_type].type == CART_TYPE::BANDAI_TAMA5)
		tama5_state_fields(ar);
	else
		ar(rom_bank_number, mbc1_bank_high, ram_bank_number, ram_enabled, rom_ram_mode_select);
	// ROM and echo windows are decoded aliases, not additional RAM.
	ar.ram(memory + 0x8000, 0x2000); // VRAM bank zero
	ar.ram(memory + 0xC000, 0x2000); // WRAM banks zero and one
	ar.ram(memory + 0xFE00, 0x0200); // OAM, auxiliary cells, I/O, HRAM, IE
	if (hardware_is_cgb())
	{
		ar(cgb_vram_bank1);
		ar.bounded(cgb_vbk, uint8_t(1));
		ar(cgb_wram_extra);
		ar.bounded(cgb_svbk, uint8_t(7));
		ar(infrared_receiver);
	}
	ar.ram(cart_sram_data(), cartridge_ram_size);
	ar(huc1_rom_bank, huc1_ram_bank);
	ar(huc1_ir_selected, rumble_active);
}


void memory_bus_state_rebind()
{
	cpu_vram_window = cgb_vbk ? cgb_vram_bank1 : memory + 0x8000;
	wram_windows[1] = cgb_svbk <= 1 ? memory + 0xD000 : cgb_wram_extra[cgb_svbk - 2];
	memory_bus_refresh_rom_mapping();
	memory_bus_refresh_eram_mapping();
	// Reset host duty integration. Only the motor's hardware output latch
	// is restored; replaying accumulated host vibration would be incorrect.
	if (cartridge_tpp1) rumble_active = tpp1.rumble != 0;
	rumble_cursor = rumble_frame_clock ? *rumble_frame_clock : 0;
	rumble_on_clocks = rumble_frames = 0;
	tpp1_rumble_remainder = 0;
	rumble_published.store(0, std::memory_order_relaxed);
}
