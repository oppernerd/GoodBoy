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
// Native CGB STOP closes the OAM byte clock after one last old-speed M-cycle.
static uint8_t cgb_oam_stop_tail = 0;
static bool cgb_vram_dma_redirect_oam_byte();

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
    cgb_oam_stop_tail = 0;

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

template<bool stop_tail = false>
static inline void dma_advance_clocks_impl()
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
	if (!stop_tail && !cpu_data_clock_running() && !releasing)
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

			// Only DMG mirrors the high source pages into WRAM.
            // On physical CGB those pages have no DMA source driver.
            const bool invalid_cgb_source = source >= 0xE000 && hardware_is_cgb();
            if (source >= 0xE000 && !invalid_cgb_source)
                source -= 0x2000;

            // The higher-priority VRAM DMA source address/data can
            // drive this OAM write, without stopping the OAM counter.
            if (!(cgb_clock.native_mode && cgb_vram_dma_running &&
                  cgb_vram_dma_redirect_oam_byte()))
            {
                dma_data_latch = invalid_cgb_source ? 0xFF : memory_bus_read(source, true);
                memory[0xFE00 + dma_transfer_index] = dma_data_latch;
            }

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

void dma_advance_clocks()
{
    dma_advance_clocks_impl<>();
}

void cgb_oam_dma_begin_stop_tail()
{
    cgb_oam_stop_tail = dma_clock_idle() ? 0 : 4;
}

void cgb_oam_dma_advance_stop_tail()
{
    if (!cgb_oam_stop_tail) return;
    --cgb_oam_stop_tail;
    dma_advance_clocks_impl<true>();
}

// DMG has two DMA source buses. Physical CGB also separates WRAM
// from cartridge ROM/RAM; its invalid high pages use the external
// conflict decode but do not select a WRAM source.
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
	if (!dma_active) return false;
    if (hardware_is_cgb())
    {
        if (addr >= 0xFE00) return addr < 0xFF00;
        const bool vram = dma_address_is_vram(dma_source_addr);
        if (vram) return dma_address_is_vram(addr);
        if (dma_address_is_vram(addr)) return false;
        // The CGB WRAM source bus does not disconnect cartridge ROM/RAM.
        if (dma_source_addr >= 0xC000 && dma_source_addr < 0xE000)
            return addr >= 0xC000;
    }
    return dma_source_bus_blocks(dma_source_addr, addr);
}

// A fetch that begins while DMA owns (or is restarting onto) its bus
// must observe the bus at the end of M1/M2, like a DMA data read.
// The first fetch after starting an idle DMA is still in the warm-up
// cycle, before the first source byte is driven.
bool dma_cpu_fetch_needs_end_sample(const uint16_t addr)
{
	return dma_cpu_bus_blocked(addr);
}

// OAM is unavailable while DMA drives its bus. CGB cartridge/invalid
// sources retain the DMA-selected WRAM bank bit but share the CPU's
// low address bits on a competing WRAM access. A VRAM conflict also
// clears the OAM byte at that sampling point.
uint8_t dma_cpu_conflict_read(const uint16_t addr)
{
	if (addr >= 0xFE00)
		return 0xFF;

	if (hardware_is_cgb() && dma_transfer_index)
    {
        const uint16_t index = dma_transfer_index - 1;
        if (addr >= 0xC000 && !(dma_source_addr >= 0xC000 && dma_source_addr < 0xE000))
            return memory_bus_read(0xC000 | (dma_source_addr & 0x1000) | (addr & 0xFFF), true);
        const uint8_t sample = memory[0xFE00 + index];
        if (dma_address_is_vram(dma_source_addr)) memory[0xFE00 + index] = 0;
        return sample;
    }

    return dma_data_latch;
}

// Called at the CPU write sample for a blocked address. CGB WRAM
// conflicts either inhibit writes or redirect their bank selection;
// CGB VRAM conflicts clear the currently selected OAM byte.
// On DMG, retain the established source-bus contention behavior.
// No transfer is advanced here.
bool dma_cpu_conflict_write(uint16_t& addr, const uint8_t value)
{
	if (addr >= 0xFE00 || !dma_transfer_index)
		return true;

	const uint16_t index = dma_transfer_index - 1;
	const uint16_t source = dma_source_addr + index;

    if (hardware_is_cgb())
    {
        if (addr >= 0xC000)
        {
            if (dma_source_addr >= 0xC000 && dma_source_addr < 0xE000)
            {
                // Early CGB WRAM bus contention: the CPU write data can
                // reach the current OAM DMA destination, but the CPU's
                // requested WRAM address remains blocked. which.gb v0.4
                // distinguishes CGB-A from B using this behavior.
                // CGB-0 uses the same early-revision model provisionally.
                if (current_hardware_model == hardware_model::cgb_0 ||
                    current_hardware_model == hardware_model::cgb_a)
                    memory[0xFE00 + index] = value;
                // CGB-B has an intermediate, low-dominant data-bus
                // contention model (as modeled by the original quirk
                // discoverer). The independent CGB-B truth table is
                // still to be verified on silicon.
                else if (current_hardware_model == hardware_model::cgb_b)
                    memory[0xFE00 + index] &= value;
                return true;
            }
            addr = 0xC000 | (dma_source_addr & 0x1000) | (addr & 0xFFF);
            return false;
        }
        memory[0xFE00 + index] = dma_address_is_vram(source) ? 0 : value;
        return true;
    }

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
// Distinct request, grant and write apertures, measured in PPU dots.
static constexpr unsigned hdma_sleep_margin = 3;
static constexpr unsigned hdma_double_wake_margin = 1;
static constexpr unsigned hdma_startup_double_sleep_margin = 1;
static constexpr unsigned hdma_grant_delay = 2;
static constexpr unsigned hdma_enable_margin = 3;
extern uint8_t cpu_halt_count;
namespace
{
    // DMA request/acknowledge aperture, independent of STAT's CPU-visible mode.
    // These are CGB-C timing measurements inferred from the hardware tests,
    // not yet a transistor-level model of the arbitration circuit.
    struct vram_dma_state
    {
        uint16_t source = 0;
        uint16_t sampled_source = 0;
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
        bool hblank_valid = false;
        uint8_t hblank_line = 0;
        bool stopped_transfer = false;
        bool switch_request = false;
        bool pin_evaluated = false;
        bool block_transfer = false;
        bool pending_hblank = false;
        bool oam_write_pending = false;
        uint64_t request_cpu_edge = 0;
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
extern bool ppu_first_frame_after_lcd_enable;

enum class hdma_aperture : uint8_t { ordinary, enable_write, sleep, wake };
static bool vram_dma_hblank_period(hdma_aperture aperture = hdma_aperture::ordinary)
{
    unsigned margin = hdma_sleep_margin;
    if (aperture == hdma_aperture::enable_write)
        margin = hdma_enable_margin;
    else if (cgb_clock.double_speed)
    {
        // HALT release and the LCD-start raster origin have a distinct
        // final HBlank sampling aperture from a continuously running LCD.
        if (aperture == hdma_aperture::wake)
            margin = hdma_double_wake_margin;
        else if (aperture == hdma_aperture::sleep && ppu_first_frame_after_lcd_enable)
            margin = hdma_startup_double_sleep_margin;
    }
    // The DMA request signal leads the final renderer mode transition.
    const bool ready = vdma.hblank_valid && vdma.hblank_line == ppu_lcd_registers->ly &&
        cgb_clock.dot_edges >= vdma.hblank_dot &&
        cgb_clock.dot_edges - vdma.hblank_dot < 456;
    return ready &&
        ppu_scanline_dot < 456 - margin;
}

// A retained opcode can sample VRAM when the HBlank request pin
// releases its CPU bus, before the renderer's ordinary mode readout.
uint8_t cgb_vram_dma_prefetch_read(uint16_t addr)
{
    if (addr >= 0x8000 && addr < 0xA000 &&
        !dma_cpu_bus_blocked(addr) && vram_dma_hblank_period())
        return memory_bus_read(addr, true);
    return memory_bus_read(addr);
}

// An active HDMA handoff opens the shared VRAM bus for a CPU read
// already in flight, before the ordinary renderer ownership pin releases.
bool cgb_vram_dma_vram_read_aperture()
{
    return (vdma.hblank || vdma.pending_hblank) && vram_dma_hblank_period();
}

static void vram_dma_request_hblank()
{
    if (!cgb_vram_dma_request)
        vdma.request_cpu_edge = cgb_clock.cpu_edges;
    cgb_vram_dma_request = true;
    vdma.pending_hblank = true;
}

void cgb_vram_dma_capture_request()
{
    if (!vdma.hblank || !cgb_vram_dma_pending_edge || !vram_dma_hblank_period())
        return;
    if (cgb_clock.double_speed &&
        cgb_clock.dot_edges == vdma.hblank_dot)
        return;
    vram_dma_request_hblank();
    cgb_vram_dma_pending_edge = false;
}

// In double speed the request captured during a retained M1 tail
// cannot stop the already-issued CPU bus operation. A request held
// before the tail remains eligible for the ordinary grant path.
bool cgb_vram_dma_request_during_fetch_tail(uint8_t clocks)
{
    return cgb_clock.double_speed && vdma.pending_hblank &&
        cgb_clock.cpu_edges - vdma.request_cpu_edge < clocks;
}

void cgb_vram_dma_cpu_sleep()
{
    // HALT's gate samples the DMA request before the ordinary grant path.
    if (!cgb_clock.cpu_held())
        cgb_vram_dma_capture_request();
    vdma.hblank_at_sleep = vram_dma_hblank_period(hdma_aperture::sleep);
    // If STOP closes the CPU clock with the raster request already
    // latched, keep that request through the speed selector. A later
    // HBlank edge during settling is not a request from the old CPU.
    vdma.switch_request = cgb_clock.stage == cgb_speed_stage::settling &&
        !cgb_clock.double_speed && cgb_vram_dma_request;
}

void cgb_vram_dma_cpu_wake()
{
    if (vdma.hblank && vram_dma_hblank_period(hdma_aperture::wake))
    {
        if (!vdma.hblank_at_sleep)
            vram_dma_request_hblank();
        else
            // Do not replay an edge from a high HBlank level observed
            // on both sides of the CPU clock gate.
            cgb_vram_dma_pending_edge = false;
    }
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
            // The CPU's write aperture and raster request latch are
            // independent. Cancellation cannot erase a latched block.
            // Cancellation is not a request for a general transfer.
            vdma.hblank = false;
            if (!cgb_vram_dma_request)
                cgb_vram_dma_request = vdma.pending_hblank = false;
            return;
        }
        if (vdma.hblank) return;
        vdma.hblank = value & 0x80;
        // Starting HBlank DMA during mode 0 requests the current block.
        cgb_vram_dma_request = !vdma.hblank || !(memory[0xFF40] & 0x80) ||
            vram_dma_hblank_period(hdma_aperture::enable_write);
        vdma.pending_hblank = cgb_vram_dma_request && vdma.hblank;
        if (vdma.pending_hblank) vdma.request_cpu_edge = cgb_clock.cpu_edges;
        if (vdma.pending_hblank) cgb_vram_dma_pending_edge = false;
        break;
    }
}

void cgb_vram_dma_hblank()
{
    cgb_vram_dma_pending_edge = true;
    vdma.hblank_valid = true;
    vdma.pin_evaluated = false;
    vdma.hblank_line = ppu_lcd_registers->ly;
    vdma.hblank_dot = cgb_clock.dot_edges;
}

void cgb_vram_dma_lcd_off()
{
    cgb_vram_dma_pending_edge = false;
    vdma.hblank_valid = false;
    if (vdma.hblank && LCDS_PPU_MODE != LCDS_MODE_0_H_BLANK)
        vram_dma_request_hblank();
}

void cgb_vram_dma_begin()
{
    if (!cgb_vram_dma_request || cgb_vram_dma_running) return;
    cgb_vram_dma_request = false;
    cgb_vram_dma_running = true;
    vdma.block_transfer = vdma.pending_hblank;
    vdma.pending_hblank = false;
    vdma.byte = 0;
    vdma.first_sample = true;
    vdma.release = false;
    // Two-dot startup, then one byte per two dots. Normal-speed
    // release adds two dots; double-speed release needs no extra dots.
    // GDMA and HDMA share the same transfer setup.
    vdma.next_dot = cgb_clock.dot_edges + 2;
}

// If the VRAM DMA source is selected, the OAM controller still
// advances its byte counter, but its SRAM write address follows
// the shared low source-address pins instead.
static bool cgb_vram_dma_redirect_oam_byte()
{
    if (vdma.release || (vdma.first_sample && cgb_clock.dot_edges < vdma.next_dot))
        return false;
    vdma.oam_write_pending = true;
    return true;
}

void cgb_vram_dma_finish_oam_overlap()
{
    if (!vdma.oam_write_pending) return;
    vdma.oam_write_pending = false;
    // The terminal OAM count closes the shared write strobe even while
    // HDMA is still driving its next source byte.
    if (dma_transfer_index == dma_transfer_bytes) return;
    memory_bus_write_cgb_oam(uint16_t(0xFE00 | (vdma.sampled_source & 0xFF)),
        vdma.source_latch);
}

static void vram_dma_sample_source()
{
    const uint16_t source = vdma.source++;
    vdma.sampled_source = source;
    // VRAM and echo/internal bus are not valid VRAM DMA source regions.
    vdma.source_latch = (source < 0x8000 || (source >= 0xA000 && source < 0xE000))
        ? memory_bus_read(source, true) : 0xFF;
}

void cgb_vram_dma_dot()
{
    if (cgb_vram_dma_pending_edge && cgb_clock.dot_edges >= vdma.hblank_dot)
    {
        if (!vdma.pin_evaluated)
        {
            vdma.pin_evaluated = true;
            // A new HBlank edge during an outstanding DMA grant is
            // consumed by its acknowledgement, not queued for replay.
            const bool final_double_byte = cgb_clock.double_speed &&
                !vdma.first_sample && vdma.byte == 15 &&
                (vdma.block_transfer || vdma.blocks == 1) &&
                cgb_clock.dot_edges >= vdma.next_dot;
            const bool releasing = (vdma.release && cgb_clock.dot_edges >= vdma.next_dot) ||
                final_double_byte;
            if (cgb_vram_dma_running && !releasing)
                cgb_vram_dma_pending_edge = false;

        }
        if (cgb_vram_dma_pending_edge && cgb_clock.dot_edges >= vdma.hblank_dot + (cgb_clock.double_speed ? hdma_grant_delay : 0))
        {
            cgb_vram_dma_pending_edge = false;
            if (vdma.hblank && cpu_halt_count == 0)
                vram_dma_request_hblank();
        }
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
    if (vdma.stopped_transfer)
    {
        // DMA may retire one block while the CPU is held during the
        // normal-to-double-speed transition. The length latch is not clocked.
        vdma.stopped_transfer = false;
        vdma.hblank = false;
        cgb_vram_dma_running = false;
        return;
    }
    --vdma.blocks;
    if (!vdma.blocks || !vdma.destination)
        vdma.hblank = false;
    else if (!vdma.block_transfer)
    {
        vram_dma_sample_source();
        return; // successive GDMA blocks have no intervening setup.
    }
    if (cgb_clock.double_speed)
        cgb_vram_dma_running = false;
    else
        vdma.release = true;
}

bool cgb_vram_dma_speed_select()
{
    if (!cgb_clock.double_speed || !vdma.switch_request ||
        !cgb_vram_dma_request)
        return false;
    vdma.switch_request = false;
    vdma.stopped_transfer = true;
    cgb_vram_dma_begin();
    return true;
}
