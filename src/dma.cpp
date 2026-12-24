#include "dma.h"
#include "clock_phase.h"
#include "cpu.h"
#include "cgb_clock.h"
#include "memory_bus.h"
#include "ppu.h"
#include <stdio.h>
bool dma_active = false;

static constexpr uint16_t dma_transfer_bytes = 160;
using dma_byte_phase = clock_ripple_counter<2>;
static uint16_t dma_source_addr = 0;
static uint16_t dma_transfer_index = 0;
static uint8_t dma_clock_counter = 0;
// Byte most recently driven by the DMA source bus. Keep it through the
// existing final bus-release interval.
static uint8_t dma_data_latch = 0xFF;

// MATU: the physical run pin is distinct from CPU access sampling.
clock_level_latch dma_ppu_run;
using dma_clock_detail::dma_event;
using dma_clock_detail::dma_events;
clock_delayed_events<dma_event> dma_clock_detail::dma_events;

static void dma_schedule_release()
{
	// MATU drops midway through the existing CPU bus release interval.
	dma_events.schedule(dma_event::ppu_release, 2);
	dma_events.schedule(dma_event::cpu_release, 4);
}

static void dma_cancel_release()
{
	dma_events.cancel(dma_event::ppu_release);
	dma_events.cancel(dma_event::cpu_release);
}

void dma_init()
{
    cgb_vram_dma_reset();
	dma_active = false;

	dma_source_addr = 0;
	dma_transfer_index = 0;
	dma_clock_counter = 0;
	dma_data_latch = 0xFF;

	dma_ppu_run.sample(false);
	dma_events = {};
}

void dma_start(uint8_t value)
{
	// LAVY opens PULA...MARU: source page changes immediately,
	// independent of the delayed byte-counter reset.
	dma_source_addr = (uint16_t)value << 8;
	dma_events.schedule(dma_event::startup, 4);
}

void dma_advance_clocks()
{
	// With no running byte counter and no pending pin transition,
	// this edge cannot change DMA state. Startup and bus-release
	// events still use the same local edge and priority below.
	if (dma_clock_idle())
		return;

	// BELU gates the CPU data clock feeding UVYT (DMA_PHI).
	// HALT stops the counter, but leaves DMA_PHI high after its
	// closing edge. A terminal-counter write already sampled
	// still completes its normal MATU run-pin/bus release.
	const bool releasing = dma_events.pending(dma_event::cpu_release);
	if (!cpu_data_clock_running() && !releasing)
		return;

	// Sample the events armed before this edge. A terminal byte can
	// schedule release below, but that release cannot count this edge.
	// While release runs, a pending restart still receives this edge,
	// even when BELU has gated the ordinary byte counter.
	const auto due = dma_events.advance();
	if (releasing)
	{
		if (due[dma_event::ppu_release])
			dma_ppu_run.sample(false);
		if (due[dma_event::cpu_release])
			dma_active = false;
	}
	else if (dma_active)
	{
		dma_clock_counter = dma_byte_phase::next(dma_clock_counter);
		if (dma_clock_counter == 2 && dma_transfer_index == 0)
			dma_ppu_run.sample(true);
		if (dma_clock_counter == 0)
		{
			uint16_t source =
				dma_source_addr + dma_transfer_index;

			if (source >= 0xE000)
				source -= 0x2000;

			dma_data_latch = memory_bus_read(source, true);
			memory[0xFE00 + dma_transfer_index] = dma_data_latch;

			if (++dma_transfer_index == dma_transfer_bytes)
				dma_schedule_release();
		}
	}

	// Startup/restart commits last: an old byte or release edge above
	// still takes effect, then the new counter can cancel that release.
	if (due[dma_event::startup])
	{
		dma_transfer_index = 0;
		dma_clock_counter = 0;
		// A restart resets the byte counter, not the driven source bus.
		if (!dma_active)
			dma_data_latch = 0xFF;
		dma_cancel_release();
		dma_active = true;
	}
}

// The CPU decoder distinguishes OAM and internal I/O from the two
// source buses. DMA's FE/FF source pages still select the external bus.
enum class dma_bus : uint8_t { external, vram, oam, internal };

static bool dma_address_is_vram(uint16_t addr)
{
	return (addr & 0xE000) == 0x8000;
}

static dma_bus dma_source_bus(uint16_t source)
{
	return dma_address_is_vram(source) ? dma_bus::vram : dma_bus::external;
}

static dma_bus dma_cpu_bus(uint16_t addr)
{
	if (addr >= 0xFF00)
		return dma_bus::internal; // I/O, HRAM, IE
	if (addr >= 0xFE00)
		return dma_bus::oam; // including the unusable part of the FE page
	return dma_source_bus(addr);
}

static bool dma_source_bus_blocks(uint16_t source, uint16_t addr)
{
	const dma_bus bus = dma_cpu_bus(addr);
	return bus == dma_bus::oam || bus == dma_source_bus(source);
}

// XANE/XEDU selects the DMA VRAM address ahead of the renderer.
// MATU is clocked between the CPU's projected read/write
// observations. The first and final DMA cycles retain their
// existing CPU bus access policy; the PPU sees the run pin.
bool dma_vram_bus_owned()
{
    return dma_ppu_owns_oam_bus() && dma_source_bus(dma_source_addr) == dma_bus::vram;
}

uint8_t dma_ppu_vram_read(uint16_t addr)
{
    if (dma_vram_bus_owned())
    {
        addr = dma_source_addr + (dma_transfer_index < dma_transfer_bytes ? dma_transfer_index : dma_transfer_bytes - 1);
        return memory_bus_read(addr, true);
    }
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
	return dma_cpu_bus_blocked(addr);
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

	if (dma_address_is_vram(source))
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

// CGB VRAM DMA. A block request and a running transfer are distinct:
// the CPU acknowledges the request at a machine-cycle boundary;
// once acknowledged the DMA uses the fixed-frequency dot domain.
bool cgb_vram_dma_request = false;
bool cgb_vram_dma_running = false;
bool cgb_vram_dma_pending_edge = false;
namespace
{
    // DMA request/acknowledge aperture, independent of STAT's CPU-visible mode.
    // These are CGB-C timing measurements inferred from the hardware tests,
    // not yet a transistor-level model of the arbitration circuit.
    constexpr unsigned hdma_delay = 1;
    constexpr unsigned gdma_extra = 4;
    struct vram_dma_state
    {
        uint16_t source = 0;
        uint16_t destination = 0;
        uint8_t blocks = 0;
        uint8_t byte = 0;
        uint8_t source_latch = 0xFF;
        bool first_sample = true;
        bool hblank = false;
        bool release = false;
        uint64_t next_dot = 0;
        uint64_t hblank_dot = 0;
        bool hblank_at_sleep = false;
    } vdma;
}

void cgb_vram_dma_reset()
{
    vdma = {};
    cgb_vram_dma_request = cgb_vram_dma_running = cgb_vram_dma_pending_edge = false;
}

uint8_t cgb_vram_dma_status()
{
    return uint8_t(((vdma.hblank || cgb_vram_dma_request || cgb_vram_dma_running) ? 0 : 0x80) |
        ((unsigned(vdma.blocks) - 1) & 0x7F));
}

extern uint16_t ppu_scanline_dot;
static bool vram_dma_hblank_period()
{
    return LCDS_PPU_MODE == LCDS_MODE_0_H_BLANK &&
        ppu_scanline_dot < 456 - (cgb_clock.double_speed ? 5 : 7) &&
        (!cgb_vram_dma_pending_edge || cgb_clock.dot_edges >= vdma.hblank_dot);
}

void cgb_vram_dma_cpu_sleep()
{
    vdma.hblank_at_sleep = vram_dma_hblank_period();
}

void cgb_vram_dma_cpu_wake()
{
    if (vdma.hblank && !vdma.hblank_at_sleep && vram_dma_hblank_period())
        cgb_vram_dma_request = true;
}

void cgb_vram_dma_write(uint16_t addr, uint8_t value)
{
    switch (addr)
    {
    case 0xFF51: vdma.source = uint16_t((value << 8) | (vdma.source & 0xF0)); break;
    case 0xFF52: vdma.source = uint16_t((vdma.source & 0xFF00) | (value & 0xF0)); break;
    case 0xFF53: vdma.destination = uint16_t((value << 8) | (vdma.destination & 0xF0)); break;
    case 0xFF54: vdma.destination = uint16_t((vdma.destination & 0xFF00) | (value & 0xF0)); break;
    case 0xFF55:
        vdma.blocks = (value & 0x7F) + 1;
        if (vdma.hblank && !(value & 0x80))
        {
            // Cancellation is not a request for a general transfer.
            vdma.hblank = cgb_vram_dma_request = false;
            return;
        }
        if (vdma.hblank) return;
        vdma.hblank = value & 0x80;
        // Starting HBlank DMA during mode 0 requests the current block.
        cgb_vram_dma_request = !vdma.hblank || !(memory[0xFF40] & 0x80) ||
            vram_dma_hblank_period();
        break;
    }
}

void cgb_vram_dma_hblank()
{
    cgb_vram_dma_pending_edge = true;
    vdma.hblank_dot = cgb_clock.dot_edges + hdma_delay;
}

void cgb_vram_dma_lcd_off()
{
    cgb_vram_dma_pending_edge = false;
    if (vdma.hblank && LCDS_PPU_MODE != LCDS_MODE_0_H_BLANK)
        cgb_vram_dma_request = true;
}

void cgb_vram_dma_begin()
{
    if (!cgb_vram_dma_request || cgb_vram_dma_running) return;
    cgb_vram_dma_request = false;
    cgb_vram_dma_running = true;
    vdma.byte = 0;
    vdma.first_sample = true;
    vdma.release = false;
    // Two-dot startup, then one byte per two dots. Normal-speed
    // release adds two dots; double-speed release needs no extra dots.
    // General DMA at normal speed also holds a four-dot request/acknowledge
    // cycle (as resolved by the gdma_cycles_* STAT timing probes).
    vdma.next_dot = cgb_clock.dot_edges + 2 + (!vdma.hblank && !cgb_clock.double_speed ? gdma_extra : 0);
}

static void vram_dma_sample_source()
{
    const uint16_t source = vdma.source++;
    // VRAM and echo/internal bus are not valid VRAM DMA source regions.
    vdma.source_latch = (source < 0x8000 || (source >= 0xA000 && source < 0xE000))
        ? memory_bus_read(source, true) : 0xFF;
}

void cgb_vram_dma_dot()
{
    if (cgb_vram_dma_pending_edge && cgb_clock.dot_edges >= vdma.hblank_dot)
    {
        cgb_vram_dma_pending_edge = false;
        if (vdma.hblank && cpu_data_clock_running())
            cgb_vram_dma_request = true;
    }
    if (!cgb_vram_dma_running || cgb_clock.dot_edges < vdma.next_dot) return;
    if (vdma.release)
    {
        cgb_vram_dma_running = false;
        return;
    }
    // Source and destination are separate strobes. The source byte
    // remains latched for the two-dot transfer; the destination
    // retirement can share its edge with the next source sample.
    vdma.next_dot += 2;
    if (vdma.first_sample)
    {
        vdma.first_sample = false;
        vram_dma_sample_source();
        return;
    }
    memory_bus_write_vram_dma(vdma.destination++, vdma.source_latch);
    if (++vdma.byte != 16)
    {
        vram_dma_sample_source();
        return;
    }
    vdma.byte = 0;
    --vdma.blocks;
    if (!vdma.blocks || !vdma.destination)
        vdma.hblank = false;
    else if (!vdma.hblank)
    {
        vram_dma_sample_source();
        return; // successive GDMA blocks have no intervening setup.
    }
    if (cgb_clock.double_speed)
        cgb_vram_dma_running = false;
    else
        vdma.release = true;
}
