#include "dma.h"
#include "cpu.h"
#include "memory_bus.h"
#include "ppu.h"
#include <stdio.h>
bool dma_active = false;

static uint16_t dma_source_addr = 0;
static uint16_t dma_transfer_index = 0;
static uint8_t dma_clock_counter = 0;
// Byte most recently driven by the DMA source bus. Keep it through the
// existing final bus-release interval.
static uint8_t dma_data_latch = 0xFF;

// MATU: the physical run pin is distinct from CPU access sampling.
static bool dma_ppu_run = false;
static uint8_t dma_startup_delay = 0;
static uint8_t dma_release_delay = 0;

void dma_init()
{
	dma_active = false;

	dma_source_addr = 0;
	dma_transfer_index = 0;
	dma_clock_counter = 0;
	dma_data_latch = 0xFF;

	dma_ppu_run = false;
	dma_startup_delay = 0;
	dma_release_delay = 0;
}

void dma_start(uint8_t value)
{
	// LAVY opens PULA...MARU: source page changes immediately,
	// independent of the delayed byte-counter reset.
	dma_source_addr = (uint16_t)value << 8;
	dma_startup_delay = 4;
}

void dma_advance_clocks()
{
	// BELU gates the CPU data clock feeding UVYT (DMA_PHI).
	// HALT stops the counter, but leaves DMA_PHI high after its
	// closing edge. A terminal-counter write already sampled
	// still completes its normal MATU run-pin/bus release.
	if (!cpu_data_clock_running() && !dma_release_delay)
		return;

	if (dma_release_delay > 0)
	{
		if (--dma_release_delay == 2)
			dma_ppu_run = false;
		if (dma_release_delay == 0)
		{
			dma_active = false;
		}
	}
	else if (dma_active)
	{
		if (++dma_clock_counter == 2 && dma_transfer_index == 0)
			dma_ppu_run = true;
		if (dma_clock_counter == 4)
		{
			dma_clock_counter = 0;

			uint16_t source =
				dma_source_addr + dma_transfer_index;

			if (source >= 0xE000)
				source -= 0x2000;

			dma_data_latch = memory_bus_read(source, true);
			memory[0xFE00 + dma_transfer_index] = dma_data_latch;

			if (++dma_transfer_index == 160)
				dma_release_delay = 4;
		}
	}

	if (dma_startup_delay > 0)
	{
		if (--dma_startup_delay == 0)
		{
			dma_transfer_index = 0;
			dma_clock_counter = 0;
			// A restart resets the byte counter, not the driven source bus.
			if (!dma_active)
				dma_data_latch = 0xFF;
			dma_release_delay = 0;
			dma_active = true;
		}
	}
}

static bool dma_source_bus_blocks(const uint16_t source, const uint16_t addr)
{
	// DMA owns the OAM address bus, including the unusable portion
	// of the FE page. CPU reads anywhere in that page return FF.
	if ((addr & 0xFF00) == 0xFE00)
		return true;

	// Internal I/O, HRAM and IE.
	if (addr >= 0xFF00)
		return false;

	const bool source_vram = (source & 0xE000) == 0x8000;

	const bool address_vram =
		addr >= 0x8000 &&
		addr <= 0x9FFF;

	const bool address_external =
		addr <= 0x7FFF ||
		(addr >= 0xA000 && addr <= 0xFDFF);

	if (source_vram)
		return address_vram;

	return address_external;
}

// XANE/XEDU selects the DMA VRAM address ahead of the renderer.
// MATU is clocked between the CPU's projected read/write
// observations. The first and final DMA cycles retain their
// existing CPU bus access policy; the PPU sees the run pin.
bool dma_ppu_owns_oam_bus()
{
	return dma_ppu_run;
}

bool dma_vram_bus_owned()
{
    return dma_ppu_owns_oam_bus() && (dma_source_addr & 0xE000) == 0x8000;
}

uint8_t dma_ppu_vram_read(uint16_t addr)
{
    if (dma_vram_bus_owned())
        addr = dma_source_addr + (dma_transfer_index < 160 ? dma_transfer_index : 159);
    return memory[addr];
}

bool dma_cpu_bus_blocked(uint16_t addr)
{
	return dma_active && dma_source_bus_blocks(dma_source_addr, addr);
}

// A fetch that begins while DMA owns (or is restarting onto) its bus
// must observe the bus at the end of M1/M2, like a DMA data read.
// The first fetch after starting an idle DMA is still in the warm-up
// cycle, before the first source byte is driven.
bool dma_cpu_fetch_needs_end_sample(const uint16_t addr)
{
	return dma_active && dma_source_bus_blocks(dma_source_addr, addr);
}

// Called only for a CPU read which conflicts with an owned DMA bus.
// OAM is unavailable. External-bus reads observe the DMA source data,
// including FE/FF source pages that select the corresponding WRAM cells.
uint8_t dma_cpu_conflict_read(const uint16_t addr)
{
	if (addr >= 0xFE00)
		return 0xFF;

	return dma_data_latch;
}

// Called at the CPU write sample for a blocked address. DMG conflicts
// on the source bus affect the byte whose transfer just completed;
// OAM-targeted writes are still ignored. No transfer is advanced here.
bool dma_cpu_conflict_write(uint16_t& addr, const uint8_t value)
{
	if (addr >= 0xFE00 || !dma_transfer_index)
		return true;

	const uint16_t index = dma_transfer_index - 1;
	const uint16_t source = dma_source_addr + index;

	if (source >= 0x8000 && source < 0xA000)
	{
		// SERE enables the CPU data bridge to VRAM. DMA keeps the
		// address selected (XANE/XEDU), and its OAM write strobe
		// samples the byte driven by the CPU, not the old VRAM byte.
		if (!ppu_vram_write_blocked())
		{
			dma_data_latch = value;
			memory[0xFE00 + index] = value;
		}
		addr = source;
		return false;
	}
	// LUMA selects the DMA external address; PUVA forces /WR high
	// and TYMU forces /RD low. CPU writes still drive the data pads,
	// but must never become writes to the selected external device.
	// Resolve simultaneous drivers at the OAM sampling point. DMG08
	// hardware tests show CPU data wins against cartridge devices,
	// whereas onboard WRAM (including high aliases) resolves low.
	if (source < 0xC000)
		memory[0xFE00 + index] = value;
	else
		memory[0xFE00 + index] &= value;
	return true;
}
