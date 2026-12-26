#include "cgb_clock.h"
#include "boot_ram.h"
#include "cgb_infrared.h"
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
    if (rumble_active) rumble_on_clocks += frame_clocks - rumble_cursor;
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
    if (cgb_clock.native_mode)
        infrared_receiver.set_input(cgb_clock.master_ticks, memory[0xFF56], light);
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
static const uint8_t* rom_windows[2] = {
    cartridge_data, cartridge_data + 0x4000
};

static void memory_bus_refresh_rom_mapping()
{
    const CART_TYPE type = cart_type_data[cartridge_header->cartridge_type].type;
    // Preserve unbanked and unsupported-controller mappings even when
    // no cartridge is loaded, just like the original decoder.
    rom_windows[0] = cartridge_data;
    rom_windows[1] = type == CART_TYPE::NO_MBC
        ? cartridge_data + 0x4000 : nullptr;

    if (type != CART_TYPE::MBC1 && type != CART_TYPE::MBC2 &&
        type != CART_TYPE::MBC3 && type != CART_TYPE::MBC5)
        return;

    const uint16_t num_banks = cart_get_rom_bank_count();
    if (!num_banks)
    {
        rom_windows[0] = nullptr;
        return;
    }

    uint16_t lower = 0;
    uint16_t upper = rom_bank_number;
    if (type == CART_TYPE::MBC1)
    {
        const uint8_t high_shift = cartridge_mbc1_multicart ? 4 : 5;
        const uint8_t low_mask = cartridge_mbc1_multicart ? 0x0F : 0x1F;
        const uint16_t high = mbc1_bank_high << high_shift;
        lower = rom_ram_mode_select ? high : 0;
        upper = high | (rom_bank_number & low_mask);
    }
    rom_windows[0] = cartridge_data + 0x4000u * (lower % num_banks);
    rom_windows[1] = cartridge_data + 0x4000u * (upper % num_banks);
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

// MBC3 and MBC30 share the cartridge type codes for RTC presence.
static inline bool memory_bus_has_rtc()
{
	const uint8_t type = cartridge_header->cartridge_type;
	return type == 0x0F || type == 0x10;
}

// MBC5 rumble variants use bit 3 for motor control, not RAM banking.
static inline bool memory_bus_has_rumble()
{
	const uint8_t type = cartridge_header->cartridge_type;
	return type >= 0x1C && type <= 0x1E;
}

bool memory_bus_bind_rumble_clock(const uint32_t& counter)
{
    if (!memory_bus_has_rumble()) return false;
    rumble_frame_clock = &counter;
    rumble_cursor = counter;
    return true;
}


// Derived cartridge RAM/RTC decoder outputs. An empty span is undriven.
// MBC2 drives only four data bits; force_high describes its open high bits.
struct eram_window_mapping
{
    uint8_t* base = nullptr;
    uint32_t* write_counter = nullptr;
    uint16_t mask = 0x1FFF;
    uint16_t limit = 0;
    uint8_t force_high = 0;
    uint8_t rtc_register = 0;
};
static eram_window_mapping eram_window;

static void memory_bus_refresh_eram_mapping()
{
    eram_window = {};
    const CART_TYPE type = cart_type_data[cartridge_header->cartridge_type].type;

    // RTC selection precedes physical RAM size/availability. It can exist
    // even on cartridges with no external RAM. Never cache RTC data.
    if (memory_bus_has_rtc() && ram_bank_number >= 0x08 && ram_bank_number <= 0x0C)
    {
        if (ram_enabled)
            eram_window.rtc_register = static_cast<uint8_t>(ram_bank_number);
        return;
    }

    // MBC2 has its own 512 four-bit cells independently of the RAM header.
    if (type == CART_TYPE::MBC2)
    {
        if (ram_enabled)
        {
            eram_window.base = eram;
            eram_window.mask = 0x01FF;
            eram_window.limit = 0x0200;
            eram_window.force_high = 0xF0;
        }
        return;
    }

    const uint16_t ram_banks = cart_get_ram_bank_count();
    if (!ram_banks || (type != CART_TYPE::NO_MBC && !ram_enabled))
        return;

    uint16_t bank = 0;
    switch (type)
    {
    case CART_TYPE::NO_MBC:
        break;
    case CART_TYPE::MBC1:
        if (rom_ram_mode_select && !cartridge_mbc1_multicart)
            bank = mbc1_bank_high % ram_banks;
        break;
    case CART_TYPE::MBC3:
        if (ram_bank_number > (cartridge_mbc30 ? 0x07 : 0x03)) return;
        // On RTC-equipped MBC30, unpopulated RAM selections are undriven.
        if (cartridge_mbc30 && memory_bus_has_rtc() && ram_bank_number >= ram_banks) return;
        bank = ram_bank_number % ram_banks;
        break;
    case CART_TYPE::MBC5:
        bank = ram_bank_number % ram_banks;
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

    // Keep diagnostic write counts indexed by the selected register,
    // not the physical bank after mirroring/modulo.
    if (type == CART_TYPE::MBC3)
        eram_window.write_counter = &sram_write_count[ram_bank_number];
}

void memory_bus_refresh_cartridge_mapping()
{
    memory_bus_refresh_rom_mapping();
    memory_bus_refresh_eram_mapping();
}

template<void (*Refresh)(), typename T, typename U>
static inline void memory_bus_set_mapping_latch(T& latch, U value)
{
    const T next = static_cast<T>(value);
    if (latch == next) return;
    latch = next;
    Refresh();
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
        const uint8_t* window = rom_windows[addr >> 14];
        return window ? window[addr & 0x3FFF] : 0xFF;
    }

	if (addr <= 0x9FFF) // VRAM
		return (!dma_access && ppu_vram_read_blocked() &&
            !((cgb_vram_dma_pending_edge || cgb_vram_dma_request) &&
              cgb_vram_dma_vram_read_aperture()))
		? 0xFF : cpu_vram_window[addr & 0x1FFF];

	if (addr <= 0xBFFF) // External RAM / RTC
    {
        if (eram_window.rtc_register)
            return rtc_read(eram_window.rtc_register);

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
		const cart_type_info& cart_info = cart_type_data[cartridge_header->cartridge_type];
		if (cart_info.type == CART_TYPE::MBC1)
		{
			if (addr <= 0x1FFF)
				memory_bus_set_mapping_latch<memory_bus_refresh_eram_mapping>(ram_enabled, (value & 0x0F) == 0x0A);
			else if (addr <= 0x3FFF)
			{
				const uint16_t bank = value & 0x1F;
				memory_bus_set_mapping_latch<memory_bus_refresh_rom_mapping>(rom_bank_number, bank ? bank : 1);
			}
			else if (addr <= 0x5FFF)
				memory_bus_set_mapping_latch<memory_bus_refresh_cartridge_mapping>(mbc1_bank_high, value & 0x03);
			else
				memory_bus_set_mapping_latch<memory_bus_refresh_cartridge_mapping>(rom_ram_mode_select, (value & 1) != 0);
		}
		else if (cart_info.type == CART_TYPE::MBC2 && addr <= 0x3FFF)
		{
			// A8 selects the register; writes to 4000-7FFF are ignored.
			if (addr & 0x0100)
			{
				const uint16_t bank = value & 0x0F;
				memory_bus_set_mapping_latch<memory_bus_refresh_rom_mapping>(rom_bank_number, bank ? bank : 1);
			}
			else
				memory_bus_set_mapping_latch<memory_bus_refresh_eram_mapping>(ram_enabled, (value & 0x0F) == 0x0A);
		}
		else if (cart_info.type == CART_TYPE::MBC3)
		{
			if (addr <= 0x1FFF)
				memory_bus_set_mapping_latch<memory_bus_refresh_eram_mapping>(ram_enabled, (value & 0x0F) == 0x0A);
			else if (addr <= 0x3FFF)
			{
				const uint16_t bank = value & (cartridge_mbc30 ? 0xFF : 0x7F);
				memory_bus_set_mapping_latch<memory_bus_refresh_rom_mapping>(rom_bank_number, bank ? bank : 1);
			}
			else if (addr <= 0x5FFF)
			{
				// MBC30 decodes three RAM bits and the RTC-select bit.
				const uint8_t select = cartridge_mbc30
					? value & (memory_bus_has_rtc() ? 0x0F : 0x07) : value;
				memory_bus_set_mapping_latch<memory_bus_refresh_eram_mapping>(ram_bank_number, select);
			}
			else if (memory_bus_has_rtc())
				rtc_latch(value);
		}
		else if (cart_info.type == CART_TYPE::MBC5)
		{
			if (addr <= 0x1FFF)
				memory_bus_set_mapping_latch<memory_bus_refresh_eram_mapping>(ram_enabled, (value & 0x0F) == 0x0A);
			else if (addr <= 0x2FFF)
				memory_bus_set_mapping_latch<memory_bus_refresh_rom_mapping>(rom_bank_number, (rom_bank_number & 0x100) | value);
			else if (addr <= 0x3FFF)
				memory_bus_set_mapping_latch<memory_bus_refresh_rom_mapping>(rom_bank_number, (rom_bank_number & 0xFF) | ((value & 1) << 8));
			else if (addr <= 0x5FFF)
			{
				const bool rumble = memory_bus_has_rumble();
				if (rumble) memory_bus_rumble_set((value & 0x08) != 0);
				memory_bus_set_mapping_latch<memory_bus_refresh_eram_mapping>(ram_bank_number, value & (rumble ? 0x07 : 0x0F));
			}
			// 6000-7FFF: ignored. ROM bank zero is valid.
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
        if (eram_window.rtc_register)
        {
            rtc_write(eram_window.rtc_register, value);
            return;
        }

        const uint16_t offset = addr & eram_window.mask;
        if (offset < eram_window.limit)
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
#if CORE_RENDER_PPU_DEBUG
			if (addr == 0xFF42)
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
