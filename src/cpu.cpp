#include "host_console.h"
#include "save_state.h"
#include "cart.h"
#include "cgb_boot.h"
#include "apu_clock.h"
#include "cgb_clock.h"
#include "cpu.h"
#include "debugger_tools.h"
#include "cpu_instructions.h"
#include "cpu_routines.h"
#include "memory_bus.h"
#include "emulator_core.h"
#include "timer.h"
#include "interrupts.h"
#include "debug_log.h"
#include "dma.h"
#include "serial.h"
#include "link_bgb.h"
#include "host_codegen.h"
#include <algorithm>

#include <stdio.h>
#include <assert.h>

extern uint16_t timer_internal_sysclk;
extern uint16_t rom_bank_number;
gb_cpu_registers cpu_registers;
extern uint8_t mbc1_bank_high;
uint8_t cpu_current_op_code = 0;
uint32_t cpu_instruction_counter = 0;
cpu_execute_op cpu_current_instruction_execute = nullptr;
uint8_t cpu_halt_count = 0; // 0 == not halted, 1 == halt instruction, 2 == stop instruction, 3 == CGB speed switch hold
bool cpu_halt_bug = false;
bool cpu_crashed = false;
bool cpu_debug_instructions = false;

// DMG bus pipeline: retain the final two clocks of the already-sampled
// opcode fetch until the next operation. The bus can overlap those clocks
// with a phased write. A completed instruction cannot leave a tail pending.
static constexpr bool cpu_early_ppu_write_phase = true;
using cpu_mcycle_window = clock_window<cpu_machine_cycle_clocks>;
// A zero count already means no deferred clocks. A retained count is
// sufficient; there is no separate validity bit to maintain on every fetch.
static clock_retained_latch<uint8_t> cpu_pending_fetch_clocks;
static clock_pulse_latch cpu_halt_decode_pending;
// An already sampled opcode may survive a HALT/STOP DMA handoff.
static bool cpu_dma_prefetch_pending = false;
static bool cpu_dma_prefetch_credit = false;
static bool cpu_dma_prefetch_advance_pc = false;
static bool cpu_dma_retiring_prefetch = false;
static uint8_t cpu_dma_prefetched = 0;
static uint8_t cpu_stop_operand = 0;
static bool cpu_stop_irq_pending = false;

// Only actual CPU samples/issued writes are observed, not DMA reads,
// intermediate bus-driver observations, debugger peeks or trace dumps.
static memory_watchpoints* cpu_memory_watches = nullptr;
static debugger_trace* cpu_instruction_trace = nullptr;
void cpu_set_instruction_trace(debugger_trace* trace) { cpu_instruction_trace = trace; }

static inline void cpu_trace_begin(uint16_t address, bool retained = false)
{
	if (cpu_instruction_trace) [[unlikely]]
		cpu_instruction_trace->begin(address, retained ? memory_debug_mapped_bank :
			memory_bus_debug_banks(address).mapped, cpu_current_op_code, retained);
}
static inline void cpu_trace_operand(uint8_t value)
{
	if (cpu_instruction_trace) [[unlikely]] cpu_instruction_trace->operand(value);
}

void cpu_set_memory_watchpoints(memory_watchpoints* watches)
{
	cpu_memory_watches = watches;
}

static inline void cpu_watch_access(uint16_t addr, uint8_t value, uint8_t access)
{
	if (cpu_memory_watches && cpu_memory_watches->candidate(addr, access)) [[unlikely]]
		cpu_memory_watches->observe(addr, memory_bus_debug_banks(addr).mapped, access, value);
}

static inline uint8_t cpu_watch_read_result(uint16_t addr, uint8_t value)
{
	cpu_watch_access(addr, value, memory_watch_read);
	return value;
}

static inline uint8_t cpu_watch_opcode_read(uint16_t addr, const cpu_bus_read_observation& pins = {})
{
	return cpu_watch_read_result(addr, pins.resolve(addr, memory_bus_read(addr)));
}

static inline uint8_t cpu_watch_prefetch_read(uint16_t addr)
{
	return cpu_watch_read_result(addr, cgb_vram_dma_prefetch_read(addr));
}

static uint8_t cpu_take_fetch_tail()
{
	const uint8_t clocks = cpu_pending_fetch_clocks.level();
	cpu_pending_fetch_clocks.sample(0);
	return clocks;
}

static void cpu_complete_read_window(cpu_mcycle_window window, bool retain_tail)
{
	if (retain_tail)
		cpu_pending_fetch_clocks.sample(window.remaining());
	else
		window.finish();
}

// BELU gates the CPU data clock using the SM83 HALT output.
// HALT decode is pending until the next bus M-cycle closes (ynkw).
bool cpu_data_clock_running()
{
	return cpu_halt_count == 0 || cpu_halt_decode_pending.pending();
}
// Host-only eligibility: a passive storage byte must correspond to an
// ordinary upcoming fetch, not a retained opcode or a DMA bus conflict.
bool cpu_debug_stable_fetch()
{
	return !cpu_crashed && !cpu_halt_count && !cpu_halt_bug &&
		!cpu_halt_decode_pending.pending() && !cpu_dma_prefetch_pending &&
		!cpu_pending_fetch_clocks.level() && dma_clock_idle() &&
		!cgb_clock.cpu_held() && !cgb_vram_dma_request &&
		!cgb_vram_dma_running && !cgb_vram_dma_pending_edge;
}
static bool cpu_decode_fetched_opcode(cpu_mcycle_window window);

void cpu_idu_mcycle(const uint16_t addr)
{
	cpu_flush_pending_clocks();

	if ((addr & 0xFF00) == 0xFE00)
		ppu_oam_bus_conflict(addr, ppu_oam_access::write);

	core_advance_cpu_clocks(cpu_machine_cycle_clocks);
}

void cpu_wait_vram_dma()
{
	if (!cgb_vram_dma_request || cpu_dma_retiring_prefetch || cgb_clock.cpu_held() || cpu_halt_count != 0)
		return;
	cgb_vram_dma_begin();
	while (cgb_vram_dma_running)
		core_advance_cpu_clocks(cpu_machine_cycle_clocks);
}

// DMA grants at an instruction boundary retain the next bus opcode.
// No fetch credit is charged here: its M1 still retires after the grant.
// Mid-instruction grants retain the existing operand-cycle path.
static void cpu_wait_vram_dma_at_boundary()
{
	if (!cgb_vram_dma_request || cpu_halt_count != 0 || cgb_clock.cpu_held()) return;
	if (!cpu_dma_prefetch_pending && !cpu_crashed)
	{
		cpu_dma_prefetched = cpu_watch_prefetch_read(cpu_registers.pc);
		cpu_dma_prefetch_pending = true;
		cpu_dma_prefetch_credit = false;
		cpu_dma_prefetch_advance_pc = !cpu_halt_bug;
	}
	cpu_wait_vram_dma();
}

// A native normal-speed HBlank request is acknowledged at instruction
// retirement. A data/operand cycle already issued by the decoder is not
// reissued after DMA. Double speed retains its earlier per-cycle grants.
void cpu_wait_vram_dma_mid_instruction()
{
	if (cgb_clock.double_speed)
		cpu_wait_vram_dma();
}

void cpu_flush_pending_clocks()
{
	const uint8_t clocks = cpu_take_fetch_tail();

	if (clocks)
		core_advance_cpu_clocks(clocks);
	if (cgb_vram_dma_request) [[unlikely]]
	{
		if (!clocks || !cgb_vram_dma_request_during_fetch_tail(clocks))
			cpu_wait_vram_dma_mid_instruction();
	}
}

// PC advances at the bus sample, never at the start of the M-cycle.
// Keep this CPU-side side effect separate from the bus timing policy.
template<cpu_bus_read_kind kind>
static inline uint8_t cpu_sample_read(const uint16_t addr)
{
	if (kind == cpu_bus_read_kind::pc_operand)
		return memory_bus_read(cpu_registers.pc++);

	return memory_bus_read(addr);
}

template<cpu_bus_read_kind kind>
static inline uint8_t cpu_execute_read_mcycle(
	uint16_t addr, const uint8_t mcycles, const bool idu)
{
	cpu_flush_pending_clocks();

	if (kind == cpu_bus_read_kind::pc_operand)
		addr = cpu_registers.pc;

	const bool oam = (addr & 0xFF00) == 0xFE00;
	uint8_t prefix_clocks = 0;

	// Preserve the existing clock boundaries before the final M-cycle.
	// The OAM conflict belongs to the start of that final cycle.
	if (mcycles > 1)
	{
		prefix_clocks = (mcycles - 1) * cpu_machine_cycle_clocks;
		if (cgb_clock.native_mode)
		{
			cpu_advance_mcycles(mcycles - 1);
			if (cgb_vram_dma_request) cpu_wait_vram_dma_mid_instruction();
			prefix_clocks = 0;
		}
		else if (kind == cpu_bus_read_kind::data || oam)
		{
			core_advance_cpu_clocks(prefix_clocks);
			prefix_clocks = 0;
		}
	}

	if (oam)
	{
		ppu_oam_bus_conflict(addr,
			idu ? ppu_oam_access::read_idu : ppu_oam_access::read);
	}

	if (!mcycles)
		return cpu_watch_read_result(addr, cpu_sample_read<kind>(addr));

	const auto plan = memory_bus_plan_cpu_read(
		addr, kind, cpu_early_ppu_write_phase);
	const clock_position sample = plan.sample.offset(prefix_clocks);
	uint8_t value = 0;
	// The VRAM data bus can already be driven when the renderer closes
	// access. Retain that observation through T4. At normal speed the
	// aperture opens at T2; at double speed it opens on the final T-clock.
	// The final sample still handles opening gates and bus conflicts.
	// Compatibility mode uses the same physical CGB VRAM read driver.
	if (kind == cpu_bus_read_kind::data && addr >= 0x8000 && addr < 0xA000 &&
		hardware_is_cgb()) [[unlikely]]
	{
		bool early_available = false;
		uint8_t early = 0;
		const uint8_t aperture = cgb_clock.double_speed ? sample.clock : uint8_t(sample.clock - 2);
		clock_execute_at(sample.clock, { aperture, clock_phase::after_timer }, [&]() {
			// An OAM DMA conflict read has a bus side effect; it
			// must happen at the final CPU sample, not again here.
			early_available = !ppu_vram_read_blocked() && !dma_cpu_bus_blocked(addr);
			if (early_available)
				early = memory_bus_read(addr);
		});
		value = ppu_vram_read_blocked() && early_available
			? early : cpu_sample_read<kind>(addr);
	}
	else if (plan.drive_aperture || plan.discharge_mask || plan.envelope_aperture)
		value = memory_bus_execute_read_aperture(addr, plan, prefix_clocks,
			[&]() { return cpu_sample_read<kind>(addr); });
	else
		clock_execute_at(sample.clock, sample, [&]() {
			value = cpu_sample_read<kind>(addr);
		});

	cpu_watch_access(addr, value, memory_watch_read);
	cpu_complete_read_window(cpu_mcycle_window{ plan.sample.clock }, plan.retain_tail);

	return value;
}

uint8_t cpu_read_mcycle(const uint16_t addr,
	const uint8_t mcycles, const bool idu)
{
	return cpu_execute_read_mcycle<cpu_bus_read_kind::data>(
		addr, mcycles, idu);
}

uint8_t cpu_read_pc_mcycle(const uint8_t mcycles)
{
	const auto value = cpu_execute_read_mcycle<cpu_bus_read_kind::pc_operand>(0, mcycles, true);
	cpu_trace_operand(value);
	return value;
}

static inline void cpu_write_t4(const uint16_t addr, const uint8_t value)
{
	cpu_advance_mcycles();
	memory_bus_write(addr, value);
}

// Execute a phased bus sequence only for registers that need it.
// Keep the usual T4 write out of the event loop.
GOODBOY_NOINLINE
static void cpu_execute_cycle_plan(const uint16_t addr,
	const cpu_bus_write_plan& plan, const cpu_cycle_event* events,
	uint8_t count, void* context)
{
	uint8_t tail = 0;
	if (plan.overlap_fetch_tail && !cgb_vram_dma_request)
		tail = cpu_take_fetch_tail();
	else
	{
		cpu_flush_pending_clocks();
	}

	clock_event_cursor<cpu_bus_write_event> bus(plan.events, plan.count);
	clock_event_cursor<cpu_cycle_event> internal(events, count, tail);
	// Bus commit precedes CPU-internal sampling at a shared boundary.
	clock_execute_joined_events(cpu_machine_cycle_clocks + tail,
		bus, [&](const cpu_bus_write_event& e) {
			if (e.value.observe)
			{
				if (!dma_cpu_bus_blocked(addr))
					e.value.observe(e.value.value);
			}
			else
				memory_bus_write(addr, e.value.value);
		},
		internal, [&](const cpu_cycle_event& e) { e.action(context); });
}

// An internal M-cycle uses the same scheduler, but has no bus writes.
void cpu_idle_mcycle_with_events(const cpu_cycle_event* events,
	uint8_t count, void* context)
{
	const auto no_bus = cpu_bus_write_plan::empty();
	cpu_execute_cycle_plan(0, no_bus, events, count, context);
}

static void cpu_write_phased_mcycle(const uint16_t addr, const uint8_t value)
{
	cpu_bus_write_plan plan;
	if (!memory_bus_plan_io_write(addr, value, plan))
	{
		cpu_write_t4(addr, value);
		return;
	}
	cpu_execute_cycle_plan(addr, plan, nullptr, 0, nullptr);
}

static inline void cpu_prepare_write_mcycle(uint16_t addr)
{
	if ((addr & 0xFF00) == 0xFE00)
	{
		cpu_flush_pending_clocks();
		ppu_oam_bus_conflict(addr, ppu_oam_access::write);
	}
}

void cpu_write_mcycle_with_events(uint16_t addr, uint8_t value,
	const cpu_cycle_event* events, uint8_t count, void* context)
{
	cpu_prepare_write_mcycle(addr);
	cpu_watch_access(addr, value, memory_watch_write);
	cpu_bus_write_plan plan;
	if (!memory_bus_plan_io_write(addr, value, plan))
		plan = cpu_bus_write_plan::commit({ cpu_machine_cycle_clocks }, value);
	cpu_execute_cycle_plan(addr, plan, events, count, context);
}

// Execute one bus write M-cycle. All register-specific bus events are
// supplied by the bus/peripheral timing policy. No clocks are discarded.
void cpu_write_mcycle(const uint16_t addr, const uint8_t value)
{
	cpu_prepare_write_mcycle(addr);
	cpu_watch_access(addr, value, memory_watch_write);

	if (memory_bus_cpu_write_may_be_phased(addr))
		cpu_write_phased_mcycle(addr, value);
	else
		cpu_write_t4(addr, value);
}

void cpu_start_debug()
{
	host_console::request_output(false, true);
	cpu_instruction_counter = 0;
	cpu_debug_instructions = true;
}


void cpu_reset()
{
	// Later DMG bootstrap: the final ADD sums the header checksum and
	// its additive inverse. Z is set, N is clear, and H/C depend on
	// the low nibble / full byte respectively. DMG-0 and CGB override AF.
	const uint8_t checksum = cartridge_header->header_checksum;
	// MGB shares the later DMG handoff, except for its accumulator ID.
	// Retain the checksum-dependent flags for both physical models.
	const uint16_t boot_a = current_hardware_model == hardware_model::mgb ? 0xFF00 : 0x0100;
	cpu_registers.af = uint16_t(boot_a | 0x80 | (checksum ? 0x10 : 0)
									  | ((checksum & 0x0F) ? 0x20 : 0));
	cpu_registers.bc = 0x0013;
	cpu_registers.de = 0x00D8;
	cpu_registers.hl = 0x014D;
	cpu_registers.sp = 0xFFFE;
	cpu_registers.pc = 0x0100;
	cgb_clock.reset(hardware_native_cgb(cartridge_header->cgb_flag));
	if (hardware_is_sgb())
	{
		// SGB1 and SGB2 differ in their cartridge-entry accumulator ID.
		cpu_registers.af = current_hardware_model == hardware_model::sgb1 ? 0x0100 : 0xFF00;
		cpu_registers.bc = 0x0014;
		cpu_registers.de = 0x0000;
		cpu_registers.hl = 0xC060;
	}
	else if (current_hardware_model == hardware_model::dmg_0)
	{
		// The launch firmware checks the header before the animation.
		// Its final register state differs from the later DMG bootstrap.
		cpu_registers.af = 0x0100;
		cpu_registers.bc = 0xFF13;
		cpu_registers.de = 0x00C1;
		cpu_registers.hl = 0x8403;
	}
	else if (hardware_is_cgb())
	{
		memory_bus_reset_infrared();
		// CGB boot ROM handoff differs in native and compatibility mode.
		// The compatibility defaults match Mooneye boot_regs-cgb.
		// Only the deliberate DMG identity override changes A. Keep
		// all other CGB compatibility handoff state/revision timings.
		cpu_registers.af = current_compatibility_request == compatibility_request::dmg
			? 0x0180 : 0x1180;
		cpu_registers.bc = 0x0000;
		cpu_registers.de = cgb_clock.native_mode ? 0xFF56 : 0x0008;
		cpu_registers.hl = cgb_clock.native_mode ? 0x000D : 0x007C;
		if (!cgb_clock.native_mode)
		{
			const auto boot = cgb_boot_profile_for(*cartridge_header);
			cpu_registers.bc = uint16_t(boot.title_checksum) << 8;
			// Documented CGB compatibility handoff for the two titles
			// that retain the legacy logo map.
			if (boot.restore_logo_map()) cpu_registers.hl = 0x991A;
		}
	}

	cpu_pending_fetch_clocks.sample(0);
	cpu_current_op_code = 0;
	cpu_current_instruction_execute = nullptr;
	cpu_instruction_counter = 0;

	cpu_halt_count = 0;
	cpu_halt_decode_pending.clear();
	cpu_halt_bug = false;
	cpu_dma_prefetch_pending = false;
	cpu_dma_prefetch_credit = false;
	cpu_dma_prefetch_advance_pc = false;
	cpu_dma_retiring_prefetch = false;
	cpu_stop_irq_pending = false;
	cpu_crashed = false;

	interrupt_master_enable = false;
	interrupt_enable_ime_delay = 0;
	interrupt_reset_latches();
}




// These are independent bus/CPU boundaries that happen to share a
// coordinate. Retaining fetch clocks does not change a read strobe or
// the request aperture.
static constexpr uint8_t cpu_fetch_split_clock = 2;
static constexpr uint8_t cpu_opcode_strobe_open_clock = 2;
static constexpr uint8_t cpu_fetch_request_clock = 2;
// The M-clock flip-flop (yoii) samples the pending request for the
// HALT SR latch (ynkw). It is independent of IME and vector selection.
static constexpr uint8_t cpu_halt_sample_clock = cpu_machine_cycle_clocks;
static inline uint8_t cpu_pending_interrupt_pins()
{
	return interrupt_enabled_requests(memory[ADDR_IO_IE], memory[ADDR_IO_IF]);
}

static uint8_t cpu_sample_halt_wake(uint8_t remaining)
{
	uint8_t request = 0;
	// Physical CGB observes the wake latch before a coincident PPU step,
	// including monochrome compatibility mode.
	// With the CPU already halted, normal speed closes the request
	// aperture at T3 rather than T4. Always complete the M-cycle;
	// the original DS sample remains unchanged.
	if (hardware_is_cgb() && remaining) [[unlikely]]
	{
		const uint8_t aperture = uint8_t(remaining -
			(!cgb_clock.double_speed && remaining == cpu_machine_cycle_clocks));
		clock_execute_interior_at<clock_phase::after_timer>(remaining, aperture, [&]() {
			request = cpu_pending_interrupt_pins();
		});
		return request;
	}
	cpu_mcycle_window window(cpu_machine_cycle_clocks - remaining);
	window.sample_at(cpu_halt_sample_clock, [&]() { request = cpu_pending_interrupt_pins(); });
	return request;
}

// The ordinary and HALT-prefetch request aperture has no feedback
// or reader while transparent. Materialize its output at the closing
// T2 edge, after all peripherals have advanced, and hold the result
// in the caller. Interrupt-entry vector/ACK latches remain separate.
static uint8_t cpu_sample_fetch_request(cpu_mcycle_window& window)
{
	window.advance_to(cpu_fetch_request_clock);
	return cpu_pending_interrupt_pins();
}

// Opcode reads with live bus data complete at T4. Capture the policy
// before advancing; a DMA transition during the cycle must not replan it.
static bool cpu_opcode_read_is_late(uint16_t addr, bool strobe)
{
	return strobe || (addr >= 0xFF00 && addr < 0xFF80) ||
		(dma_active && dma_cpu_fetch_needs_end_sample(addr));
}

// Finish an opcode read's clock window, without sampling or changing PC.
// Unlike operand reads, opcode reads close the strobe before sampling.
static cpu_bus_read_observation cpu_finish_opcode_read_window(uint16_t addr, bool strobe,
	cpu_mcycle_window& window)
{
	cpu_bus_read_observation pins;
	if (addr == 0xFF41 || memory_bus_cpu_read_pcm_aperture(addr))
	{
		// The interrupt request has its own T2 sample. The data bus's
		// precharge and receiver pins use the ordinary read plan, even
		// when its value is consumed as an opcode or a CB suffix.
		const auto plan = memory_bus_plan_cpu_read(addr, cpu_bus_read_kind::pc_operand, false);
		for (uint8_t t = plan.aperture.clock; t < plan.sample.clock; ++t)
		{
			window.sample_at(t, [&]() { pins.observe(addr, plan); });
			if (plan.envelope_aperture) break;
		}
		window.finish();
	}
	else if (strobe)
	{
		window.sample_at(cpu_opcode_strobe_open_clock, [&]() { memory_bus_open_cpu_read(addr); });
		window.sample_at(cpu_machine_cycle_clocks, [&]() { memory_bus_close_cpu_read(addr); });
	}
	else
		window.finish();
	return pins;
}

// No interrupt entry is possible without an enabled request. Keep
// this test at the original instruction boundary, after the EI delay.
// HALT wake sampling stays independent of IME.
static inline void cpu_service_instruction_interrupt()
{
	if (cgb_vram_dma_request && cpu_halt_count == 0) [[unlikely]]
		cpu_wait_vram_dma_at_boundary();
	if (!cpu_crashed && cpu_halt_count == 0 && interrupt_master_enable &&
		cpu_pending_interrupt_pins())
	{
		// A regular prefetched opcode is discarded by interrupt entry.
		if (cpu_dma_prefetch_pending && !cpu_dma_prefetch_credit)
			cpu_dma_prefetch_pending = false;
		interrupt_service_routine();
	}
}

static void cpu_finish_instruction()
{
	if (cpu_execute())
	{
		cpu_instruction_counter++;
		if (cpu_instruction_trace) [[unlikely]] cpu_instruction_trace->retire(cpu_registers);

		// EI becomes effective after the following
		// instruction has completed.
		if (clock_countdown_edge(interrupt_enable_ime_delay))
			interrupt_master_enable = true;
	}
	cpu_dma_retiring_prefetch = false;
}

// The CPU has no bus observations once YNKW is asserted. Only the
// M-clock wake sample remains. If the enabled IF pins cannot change,
// all complete M-cycles in this prefix are indistinguishable as CPU
// operations. The ordinary peripheral scheduler still clocks each live
// local event and retains the original clock-domain coordinates.
static GOODBOY_NOINLINE bool cpu_try_halt_quiet(uint32_t dot_budget)
{
	if (dot_budget <= 4 || cpu_pending_interrupt_pins() ||
		link_bgb_connected || !dma_clock_idle())
		return false;

	const bool cgb = hardware_is_cgb();
	if (cgb && (cgb_clock.cpu_held() || interrupt_cgb_ack_release_edge ||
		cgb_vram_dma_request || cgb_vram_dma_running || cgb_vram_dma_pending_edge))
		return false;

	const unsigned shift = unsigned(cgb && cgb_clock.double_speed);
	// Observe the next host/input/test boundary in the original M-cycle.
	// In particular a joypad edge delivered by core_on_frame may wake DMG
	// at its T4 sample, so never include the boundary in a quiet span.
	unsigned span = std::min(dot_budget - 1, 252u) << shift;
	const unsigned ppu_dots = ppu_halt_quiet_dots();
	span = std::min(span, ppu_dots << shift);
	const uint16_t div = timer_internal_sysclk;
	span = std::min(span, unsigned(uint16_t(timer_quiet_through - div)));
	const unsigned period = cgb ? serial_cgb_period : (1u << serial_divider_bits);
	// Even an inactive serial port has a physical divider latch.
	span = std::min(span, period - 1 - unsigned(div & (period - 1)));
	// The existing window ABI is eight-bit; always return on an M edge.
	span = std::min(span, 252u) & ~3u;
	if (span < (cgb ? 4u : 8u)) return false;
	core_advance_cpu_clocks(uint8_t(span));
	return true;
}

void cpu_tick(uint32_t halt_dot_budget)
{
	if (cgb_vram_dma_pending_edge && cpu_halt_count == 0) [[unlikely]]
		cgb_vram_dma_capture_request();
	if (cgb_vram_dma_request && cpu_halt_count == 0) [[unlikely]]
		cpu_wait_vram_dma_at_boundary();
	if (cpu_halt_count == 1 && !cpu_crashed)
	{
		const bool first = cpu_halt_decode_pending.pending();
		// The first M-cycle after HALT decode is the next opcode bus
		// cycle (SM83 ynkw sets only at its closing M-clock edge).
		const bool prefetch = first;
		if (prefetch)
			ppu_oam_bus_conflict(cpu_registers.pc, ppu_oam_access::read);
		uint8_t early_request = 0;
		cpu_bus_read_observation pins;
		uint8_t wake;
		if (prefetch)
		{
			// The first bus M-cycle has a request observation at its
			// data-phase handoff and a separate M-clock wake sample.
			cpu_mcycle_window window;
			early_request = cpu_sample_fetch_request(window);
			const uint16_t addr = cpu_registers.pc;
			pins = cpu_finish_opcode_read_window(addr,
				memory_bus_cpu_read_has_strobe(addr), window);
			// YOII samples the request already held by the data-phase
			// latch on the M-clock edge. If IF rises after that aperture,
			// YNKW still enters HALT and the following M-clock wakes it.
			// Do not bypass the halted M-cycle with a fresh IF/IE read.
			wake = early_request;
		}
		else
		{
			if (halt_dot_budget && cpu_try_halt_quiet(halt_dot_budget))
				return;
			wake = cpu_sample_halt_wake(cpu_machine_cycle_clocks);
		}
		cpu_halt_decode_pending.clear();
		if (wake)
		{
			cpu_halt_count = 0;
			if (cgb_clock.native_mode)
				cgb_vram_dma_cpu_wake();
			if (prefetch && early_request)
			{
				cpu_dma_prefetch_pending = false;
				cpu_dma_prefetch_advance_pc = false;
				if (interrupt_master_enable)
				{
					// YOII prevents YNKW from entering HALT. The
					// overlapping fetch is discarded by interrupt entry;
					// retain the HALT instruction's address on the stack,
					// regardless of the IME state when HALT was decoded.
					cpu_registers.pc--;
					interrupt_jump_to(cpu_machine_cycle_clocks);
				}
				else
				{
					// The fetch cycle already occurred; execute the
					// sampled opcode without a PC increment.
					cpu_current_op_code = cpu_watch_opcode_read(cpu_registers.pc, pins);
					cpu_trace_begin(cpu_registers.pc);
					if (cpu_decode_fetched_opcode(cpu_mcycle_window{ cpu_machine_cycle_clocks }))
						cpu_finish_instruction();
					cpu_service_instruction_interrupt();
				}
			}
		}
		return;
	}
	if (cpu_halt_count == 0 && !cpu_crashed)
	{
		if (!cpu_fetch())
			return;

		cpu_finish_instruction();

		// Illegal opcodes have already consumed the opcode fetch cycle.
	}
	else
	{
		if (cpu_halt_count == 3)
		{
			const auto slice = cgb_clock.hold_slice();
			// The clock-selection gate completes unconditionally. Once selected,
			// the CPU hold can be terminated by an enabled interrupt request.
			core_advance_cpu_clocks(slice);
			const bool wake = cgb_clock.stage == cgb_speed_stage::cpu_hold &&
				cpu_pending_interrupt_pins();
			cgb_clock.consume_hold_slice(slice);
			if (wake)
				cgb_clock.remaining_cpu_clocks = 0;
			if (!cgb_clock.remaining_cpu_clocks)
			{
				if (cgb_clock.stage == cgb_speed_stage::settling)
				{
					timer_on_cgb_speed_switch_reset();
					cgb_clock.select_new_speed();
					apu_on_div12_transition();
					if (cgb_vram_dma_speed_select())
					{
						// The grant is latched, but the first source
						// strobe has not yet occurred. Retain the VRAM
						// operand through the newly opened bus aperture.
						const uint16_t operand_addr = cpu_registers.pc - (cpu_stop_irq_pending ? 0 : 1);
						cpu_dma_prefetch_pending = true;
						cpu_dma_prefetch_credit = false;
						cpu_dma_prefetched = operand_addr >= 0x8000 && operand_addr < 0xA000
							? cpu_watch_prefetch_read(operand_addr) : cpu_stop_operand;
						cpu_dma_prefetch_advance_pc = false;
					}
					if (cpu_stop_irq_pending)
					{
						// A request already present at STOP inhibits the
						// operand PC advance and the long CPU hold.
						cgb_clock.remaining_cpu_clocks = 0;
						cgb_clock.release_cpu();
						cpu_halt_count = 0;
						cgb_vram_dma_cpu_wake();
						if (interrupt_master_enable && cpu_pending_interrupt_pins() &&
							!cgb_vram_dma_request && !cpu_dma_prefetch_pending)
						{
							// Effective IRQ-entry overlap inferred from the
							// AGE hardware tables. B/C have one M-cycle more
							// overlap than E. Other revisions use the E handoff
							// provisionally; the tests do not constrain them.
							const bool early = current_hardware_model == hardware_model::cgb_b ||
								current_hardware_model == hardware_model::cgb_c;
							interrupt_jump_to(early ? 8 : 4);
						}
					}
				}
				else
				{
					cgb_clock.release_cpu();
					cpu_halt_count = 0;
					cgb_vram_dma_cpu_wake();
				}
			}
			return;
		}
		core_advance_cpu_clocks(cpu_machine_cycle_clocks);
	}

	if (cpu_instruction_counter > 100000 &&
		cpu_debug_instructions)
	{
		cpu_debug_instructions = false;
		debug_log_close_file();
	}

	cpu_service_instruction_interrupt();
}

static bool cpu_decode_fetched_opcode(cpu_mcycle_window window)
{
	if (cpu_current_op_code == 0xCB)
	{
		// Complete M1, then begin the extended opcode fetch.
		window.finish();
		if (cgb_vram_dma_request) [[unlikely]]
			cpu_wait_vram_dma();
		window = cpu_mcycle_window{};

		if ((cpu_registers.pc & 0xFF00) == 0xFE00)
		{
			ppu_oam_bus_conflict(
				cpu_registers.pc,
				ppu_oam_access::read_idu);
		}

		// The second opcode byte is subject to the same bus timing,
		// including live I/O read data.
		const bool strobe = memory_bus_cpu_read_has_strobe(cpu_registers.pc);
		cpu_bus_read_observation pins;
		if (cpu_opcode_read_is_late(cpu_registers.pc, strobe))
			pins = cpu_finish_opcode_read_window(cpu_registers.pc, strobe, window);

		const uint8_t cpu_current_op_code_cb =
			cpu_watch_opcode_read(cpu_registers.pc++, pins);
		cpu_trace_operand(cpu_current_op_code_cb);
		const gb_cpu_pre_cb_instruction& cb_instruction =
			cb_instructions[cpu_current_op_code_cb];
		cpu_current_instruction_execute =
			cb_instruction.execute;
	}
	else
	{
		const gb_cpu_instruction& instruction =
			instructions[cpu_current_op_code];
		cpu_current_instruction_execute =
			instruction.execute;
	}

	// Decode failures are known as soon as the opcode is sampled.
	if (!cpu_current_instruction_execute)
		cpu_crashed = true;

	// Keep the normal retained tail for most fetches. A late sample
	// has already completed its M-cycle, so no clocks remain to retain.
	if (window.remaining())
	{
		const bool retain = cpu_early_ppu_write_phase && cpu_current_instruction_execute;
		if (retain)
			window.advance_to(cpu_fetch_split_clock);
		cpu_complete_read_window(window, retain);
	}

	return true;
}

bool cpu_fetch()
{
	if (cpu_dma_prefetch_pending) [[unlikely]]
	{
		const uint16_t dispatch_pc = cpu_registers.pc;
		cpu_dma_prefetch_pending = false;
		const bool consumed = cpu_dma_prefetch_credit;
		const bool advance_pc = cpu_dma_prefetch_advance_pc;
		cpu_dma_prefetch_advance_pc = false;
		cpu_dma_prefetch_credit = false;
		cpu_mcycle_window window(consumed ? cpu_machine_cycle_clocks : 0);
		if (!consumed && !cpu_halt_bug && interrupt_master_enable &&
			(memory[ADDR_IO_IE] & INTERRUPT_REQUEST_MASK))
		{
			const bool irq = cpu_sample_fetch_request(window);
			if (irq)
			{
				if (!advance_pc) --cpu_registers.pc;
				interrupt_jump_to(cpu_fetch_request_clock);
				return false;
			}
		}
		if (advance_pc) ++cpu_registers.pc;
		cpu_halt_bug = false;
		cpu_current_op_code = cpu_dma_prefetched;
		cpu_dma_retiring_prefetch = consumed;
		// The retained byte may have been sampled before the capture or
		// a state restore. Its exact source bank is not reconstructed.
		cpu_trace_begin(dispatch_pc, true);
		const bool ok = cpu_decode_fetched_opcode(window);
		if (!ok) cpu_dma_retiring_prefetch = false;
		return ok;
	}
	if (cpu_debug_instructions)
	{
		cpu_dump_registers(cpu_registers);
	}

	const uint16_t fetch_pc = cpu_registers.pc;
	const bool halt_bug_fetch = cpu_halt_bug;
	if ((fetch_pc & 0xFF00) == 0xFE00)
	{
		ppu_oam_bus_conflict(
			fetch_pc,
			halt_bug_fetch
			? ppu_oam_access::read
			: ppu_oam_access::read_idu);
	}

	// Keep the normal early fetch for stable memory. Live I/O registers
	// are driven on the read aperture, so their opcode value may change
	// during M1. Like a DMA-owned bus, sample at T4, not at M1 entry.
	const bool strobe = memory_bus_cpu_read_has_strobe(fetch_pc);
	const bool late_sample = cpu_opcode_read_is_late(fetch_pc, strobe);
	// HALT bug: the already-sampled opcode survives the suppressed
	// PC increment. Retire that bus operation before a later DMA grant.
	if (halt_bug_fetch && cgb_clock.native_mode)
		cpu_dma_retiring_prefetch = true;
	if (!late_sample)
		cpu_current_op_code = cpu_watch_opcode_read(fetch_pc);

	if (cpu_halt_bug)
	{
		cpu_halt_bug = false;
	}
	else
	{
		cpu_registers.pc++;
	}

	// Interrupt acceptance stays at T2, even if the opcode sample
	// is deferred by DMA. A discarded fetch does not execute.
	cpu_mcycle_window window;
	if (interrupt_master_enable &&
		(memory[ADDR_IO_IE] & INTERRUPT_REQUEST_MASK) &&
		!halt_bug_fetch)
	{
		if (cpu_sample_fetch_request(window))
		{
			cpu_registers.pc = fetch_pc;
			interrupt_jump_to(cpu_fetch_request_clock);
			return false;
		}
	}

	if (late_sample)
	{
		const auto pins = cpu_finish_opcode_read_window(fetch_pc, strobe, window);
		cpu_current_op_code = cpu_watch_opcode_read(fetch_pc, pins);
	}

	cpu_trace_begin(fetch_pc);
	return cpu_decode_fetched_opcode(window);
}


bool cpu_execute()
{
	if (!cpu_current_instruction_execute)
	{
		const gb_cpu_instruction& instruction = instructions[cpu_current_op_code];
		const uint8_t pchi = ((cpu_registers.pc - 1) & 0xFF00) >> 8;
		const uint8_t pclo = ((cpu_registers.pc - 1) & 0xFF);
		if (!host_console::stderr_available())
			errorprintf("Unknown instruction %.2X at: %.2X%.2X (%s), count %i\n", cpu_current_op_code, pchi, pclo, instruction.disassembly, cpu_instruction_counter);
		debug_log("Unknown instruction %.2X at: %.2X%.2X (%s), count %i\n", cpu_current_op_code, pchi, pclo, instruction.disassembly, cpu_instruction_counter);
		cpu_crashed = true;
		return false;
	}

	// This actually executes the instruction.
	cpu_current_instruction_execute();

	// No clocks carry across an instruction boundary. In particular,
	// complete the fetch before the EI delay or interrupt polling.
	const uint8_t tail = cpu_take_fetch_tail();
	if (tail) core_advance_cpu_clocks(tail);
	if (cgb_vram_dma_request) [[unlikely]]
		cpu_wait_vram_dma_at_boundary();
	return true;
}

void cpu_dump_registers(const gb_cpu_registers& registers)
{
	const uint8_t op_code = memory_bus_read(registers.pc);
	const gb_cpu_instruction& instruction = instructions[op_code];
	const uint8_t pchi = (registers.pc & 0xFF00) >> 8;
	const uint8_t pclo = (registers.pc & 0xFF);
	const uint8_t sphi = (registers.sp & 0xFF00) >> 8;
	const uint8_t splo = (registers.sp & 0xFF);

	if (instruction.operand_length == 0)
	{
		debug_log("AF: %.2X%.2X  BC: %.2X%.2X  DE: %.2X%.2X  HL: %.2X%.2X  SP: %.2X%.2X  PC: %.2X%.2X %s\n",
			registers.a, registers.f, registers.b, registers.c, registers.d, registers.e, registers.h, registers.l, sphi, splo, pchi, pclo, instruction.disassembly);
	}
	else if (instruction.operand_length == 1)
	{
		const uint8_t operand = memory_bus_read(registers.pc + 1);
		debug_log("AF: %.2X%.2X  BC: %.2X%.2X  DE: %.2X%.2X  HL: %.2X%.2X  SP: %.2X%.2X  PC: %.2X%.2X %s (%.2X)\n",
			registers.a, registers.f, registers.b, registers.c, registers.d, registers.e, registers.h, registers.l, sphi, splo, pchi, pclo, instruction.disassembly, operand);
	}
	else if (instruction.operand_length == 2)
	{
		const uint8_t oplo = memory_bus_read(registers.pc + 1);
		const uint8_t ophi = memory_bus_read(registers.pc + 2);
		debug_log("AF: %.2X%.2X  BC: %.2X%.2X  DE: %.2X%.2X  HL: %.2X%.2X  SP: %.2X%.2X  PC: %.2X%.2X %s (%.2X%.2X)\n",
			registers.a, registers.f, registers.b, registers.c, registers.d, registers.e, registers.h, registers.l, sphi, splo, pchi, pclo, instruction.disassembly, ophi, oplo);
	}
}

void cpu_noop() // 0x00
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_ld_bc_nn() // 0x01
{
	cpu_routine_ld_16(cpu_registers.b, cpu_registers.c);
}

void cpu_ld_bc_a() // 0x02
{
	cpu_routine_ld_ptr8(cpu_registers.bc, cpu_registers.a);
}

void cpu_inc_bc() // 0x03
{
	cpu_routine_inc_16(cpu_registers.bc);
}

void cpu_inc_b() // 0x04
{
	cpu_routine_inc_8(cpu_registers.b);
}

void cpu_dec_b() // 0x05
{
	cpu_routine_dec_8(cpu_registers.b);
}

void cpu_ld_b_n() // 0x06
{
	cpu_routine_ld_8(cpu_registers.b);
}

void cpu_rlca()
{
	SET_FLAG_ZERO(0);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY((cpu_registers.a & 0x80) != 0);
	cpu_registers.a = (cpu_registers.a << 1) | GET_FLAG_CARRY;
}

void cpu_ld_nn_sp()
{
	uint16_t temp = cpu_read_pc_mcycle();
	temp |= ((uint16_t)cpu_read_pc_mcycle()) << 8;
	cpu_write_mcycle(temp, (cpu_registers.sp & 0xFF));
	temp++;
	cpu_write_mcycle(temp, ((cpu_registers.sp & 0xFF00) >> 8));
}

void cpu_add_hl_bc() // 0x09
{
	cpu_routine_add_hl_16(cpu_registers.bc);
}

void cpu_ld_a_bc() // 0x0A
{
	cpu_routine_ld_ptr_16(cpu_registers.a, cpu_registers.bc);
}

void cpu_dec_bc() // 0x0B
{
	cpu_routine_dec_16(cpu_registers.bc);
}

void cpu_inc_c() // 0x0C
{
	cpu_routine_inc_8(cpu_registers.c);
}

void cpu_dec_c() // 0x0D
{
	cpu_routine_dec_8(cpu_registers.c);
}

void cpu_ld_c_n() // 0x0E
{
	cpu_routine_ld_8(cpu_registers.c);
}

void cpu_rrca()
{
	SET_FLAG_ZERO(0);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY((cpu_registers.a & 0x01) != 0);
	cpu_registers.a = (cpu_registers.a >> 1) | (GET_FLAG_CARRY << 7);
}

void cpu_stop()
{
	uint8_t operand;
	cpu_stop_irq_pending = false;
	if (cgb_clock.native_mode && cgb_clock.armed)
	{
		// The STOP operand belongs to the clock gate's retained bus value.
		// On double->normal transitions a coincident request is deferred.
		const uint8_t tail = cpu_take_fetch_tail();
		if (tail) core_advance_cpu_clocks(tail);
		cgb_vram_dma_capture_request();
		// A coincident normal-speed raster request belongs to the
		// STOP handoff, not to an ordinary running-CPU grant.
		operand = cpu_watch_opcode_read(cpu_registers.pc);
		cpu_trace_operand(operand);
		cpu_stop_irq_pending = cpu_pending_interrupt_pins() != 0;
		if (!cpu_stop_irq_pending)
			++cpu_registers.pc;
	}
	else
	{
		cpu_flush_pending_clocks();
		operand = cpu_read_pc_mcycle(0);
	}
	cpu_stop_operand = operand;
	if (operand != 0)
	{
		dbgprintf(
			"CPU - Corrupted STOP at PC: %04X, "
			"should have operand 0x00\n",
			cpu_registers.pc);
	}

	if (cgb_clock.begin_switch())
	{
		cgb_oam_dma_begin_stop_tail();
		cgb_vram_dma_cpu_sleep();
		if (cgb_clock.double_speed && cgb_vram_dma_request)
		{
			cpu_dma_prefetch_pending = true;
			cpu_dma_prefetch_credit = true;
			const uint16_t operand_addr = cpu_registers.pc - (cpu_stop_irq_pending ? 0 : 1);
			cpu_dma_prefetched = operand_addr >= 0x8000 && operand_addr < 0xA000
				? cpu_watch_prefetch_read(operand_addr) : operand;
			cpu_dma_prefetch_advance_pc = false;
		}
		cpu_halt_count = 3;
		return;
	}
	timer_on_div_write(0);
	if (cgb_clock.native_mode)
		cgb_vram_dma_cpu_sleep();
	cpu_halt_count = 2;
}

void cpu_wake_from_stop()
{
	if (cpu_halt_count == 2)
	{
		cpu_halt_count = 0;
		if (cgb_clock.native_mode)
			cgb_vram_dma_cpu_wake();
	}
}


void cpu_ld_de_nn() // 0x11
{
	cpu_routine_ld_16(cpu_registers.d, cpu_registers.e);
}

void cpu_ld_de_a() // 0x12
{
	cpu_routine_ld_ptr8(cpu_registers.de, cpu_registers.a);
}

void cpu_inc_de() // 0x13
{
	cpu_routine_inc_16(cpu_registers.de);
}

void cpu_inc_d() // 0x14
{
	cpu_routine_inc_8(cpu_registers.d);
}

void cpu_dec_d() // 0x15
{
	cpu_routine_dec_8(cpu_registers.d);
}

void cpu_ld_d_n() // 0x16
{
	cpu_routine_ld_8(cpu_registers.d);
}

void cpu_rla()
{
	SET_FLAG_ZERO(0);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	uint8_t temp = GET_FLAG_CARRY;
	SET_FLAG_CARRY((cpu_registers.a & 0x80) != 0);
	cpu_registers.a = (cpu_registers.a << 1) | temp;
}

void cpu_jr_n()
{
	uint8_t temp = cpu_read_pc_mcycle();

	cpu_idu_mcycle(cpu_registers.pc);

	cpu_registers.pc =
		(cpu_registers.pc + (int8_t)temp) & 0xFFFF;
}

void cpu_add_hl_de() // 0x19
{
	cpu_routine_add_hl_16(cpu_registers.de);
}

void cpu_ld_a_de() // 0x1A
{
	cpu_routine_ld_ptr_16(cpu_registers.a, cpu_registers.de);
}

void cpu_dec_de() // 0x1B
{
	cpu_routine_dec_16(cpu_registers.de);
}

void cpu_inc_e() // 0x1C
{
	cpu_routine_inc_8(cpu_registers.e);
}

void cpu_dec_e() // 0x1D
{
	cpu_routine_dec_8(cpu_registers.e);
}

void cpu_ld_e_n() // 0x1E
{
	cpu_routine_ld_8(cpu_registers.e);
}

void cpu_rra()
{
	SET_FLAG_ZERO(0);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	uint8_t temp = GET_FLAG_CARRY;
	SET_FLAG_CARRY((cpu_registers.a & 0x01));
	cpu_registers.a = (cpu_registers.a >> 1) | (temp << 7);
}

void cpu_jr_nz_n() // 0x20
{
	cpu_routine_jr_conditional_n(GET_FLAG_ZERO == 0);
}

void cpu_ld_hl_nn() // 0x21
{
	cpu_routine_ld_16(cpu_registers.h, cpu_registers.l);
}

void cpu_ldi_hl_a()
{
	cpu_write_mcycle(cpu_registers.hl, cpu_registers.a);
	cpu_registers.hl = (cpu_registers.hl + 1) & 0xFFFF;
}

void cpu_inc_hl() // 0x23
{
	cpu_routine_inc_16(cpu_registers.hl);
}

void cpu_inc_h() // 0x24
{
	cpu_routine_inc_8(cpu_registers.h);
}

void cpu_dec_h() // 0x25
{
	cpu_routine_dec_8(cpu_registers.h);
}

void cpu_ld_h_n() // 0x26
{
	cpu_routine_ld_8(cpu_registers.h);
}

void cpu_daa()
{
	if (!GET_FLAG_SUBTRACT)
	{
		// after an addition, adjust if (half-)carry occurred of if result is out of bounds
		if (GET_FLAG_CARRY || cpu_registers.a > 0x99)
		{
			cpu_registers.a += 0x60;
			SET_FLAG_CARRY(1);
		}
		if (GET_FLAG_HALF_CARRY || (cpu_registers.a & 0x0F) > 0x09)
		{
			cpu_registers.a += 0x6;
		}
	}
	else
	{
		// after a subtraction, only adjust if (half-)carry occurred
		if (GET_FLAG_CARRY)
		{
			cpu_registers.a -= 0x60;
		}
		if (GET_FLAG_HALF_CARRY)
		{
			cpu_registers.a -= 0x6;
		}
	}
	SET_FLAG_ZERO(cpu_registers.a == 0);
	SET_FLAG_HALF_CARRY(0);
}

void cpu_jr_z_n() // 0x28
{
	cpu_routine_jr_conditional_n(GET_FLAG_ZERO);
}

void cpu_add_hl_hl()
{
	cpu_advance_mcycles();
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY((cpu_registers.hl & 0x8000) != 0);
	SET_FLAG_HALF_CARRY((cpu_registers.hl & 0x0800) != 0);
	cpu_registers.hl = (cpu_registers.hl << 1) & 0xFFFF;
}

void cpu_ldi_a_hl()
{
	cpu_registers.a =
		cpu_read_mcycle(cpu_registers.hl, 1, true);

	cpu_registers.hl =
		(cpu_registers.hl + 1) & 0xFFFF;
}


void cpu_dec_hl() // 0x2B
{
	cpu_routine_dec_16(cpu_registers.hl);
}

void cpu_inc_l() // 0x2C
{
	cpu_routine_inc_8(cpu_registers.l);
}

void cpu_dec_l() // 0x2D
{
	cpu_routine_dec_8(cpu_registers.l);
}

void cpu_ld_l_n() // 0x2E
{
	cpu_routine_ld_8(cpu_registers.l);
}

void cpu_cpl()
{
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_HALF_CARRY(1);
	cpu_registers.a = ~cpu_registers.a;
}

void cpu_jr_nc_n() // 0x30
{
	cpu_routine_jr_conditional_n(GET_FLAG_CARRY == 0);
}

void cpu_ld_sp_nn() // 0x31
{
	cpu_routine_ld_16(cpu_registers.s, cpu_registers.p);
}

void cpu_ldd_hl_a() // 0x32
{
	cpu_write_mcycle(cpu_registers.hl, cpu_registers.a);
	cpu_registers.hl = (cpu_registers.hl - 1) & 0xFFFF;
}

void cpu_inc_sp() // 0x33
{
	cpu_routine_inc_16(cpu_registers.sp);
}

void cpu_inc__hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY((temp & 0xF) == 0xF);
	temp = (temp + 1) & 0xFF;
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_dec__hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_HALF_CARRY((temp & 0xF) == 0);
	temp = (temp - 1) & 0xFF;
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_ld_hl_n()
{
	uint8_t temp = cpu_read_pc_mcycle();
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_scf()
{
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY(1);
}

void cpu_jr_c_n() // 0x38
{
	cpu_routine_jr_conditional_n(GET_FLAG_CARRY);
}

void cpu_add_hl_sp() // 0x39
{
	cpu_routine_add_hl_16(cpu_registers.sp);
}

void cpu_ldd_a_hl()
{
	cpu_registers.a =
		cpu_read_mcycle(cpu_registers.hl, 1, true);

	cpu_registers.hl =
		(cpu_registers.hl - 1) & 0xFFFF;
}

void cpu_dec_sp() // 0x3B
{
	cpu_routine_dec_16(cpu_registers.sp);
}

void cpu_inc_a() // 0x3C
{
	cpu_routine_inc_8(cpu_registers.a);
}

void cpu_dec_a() // 0x3D
{
	cpu_routine_dec_8(cpu_registers.a);
}

void cpu_ld_a_n() // 0x3E
{
	cpu_routine_ld_8(cpu_registers.a);
}

void cpu_ccf()
{
	SET_FLAG_CARRY(!GET_FLAG_CARRY);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
}

void cpu_ld_b_b() // 0x40
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_ld_b_c() // 0x41
{
	cpu_registers.b = cpu_registers.c;
}

void cpu_ld_b_d() // 0x42
{
	cpu_registers.b = cpu_registers.d;
}

void cpu_ld_b_e() // 0x43
{
	cpu_registers.b = cpu_registers.e;
}

void cpu_ld_b_h() // 0x44
{
	cpu_registers.b = cpu_registers.h;
}

void cpu_ld_b_l() // 0x45
{
	cpu_registers.b = cpu_registers.l;
}

void cpu_ld_b_hl() // 0x46
{
	cpu_routine_ld_ptr_16(cpu_registers.b, cpu_registers.hl);
}

void cpu_ld_b_a() // 0x47
{
	cpu_registers.b = cpu_registers.a;
}

void cpu_ld_c_b() // 0x48
{
	cpu_registers.c = cpu_registers.b;
}

void cpu_ld_c_c() // 0x49
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_ld_c_d() // 0x4A
{
	cpu_registers.c = cpu_registers.d;
}

void cpu_ld_c_e() // 0x4B
{
	cpu_registers.c = cpu_registers.e;
}

void cpu_ld_c_h() // 0x4C
{
	cpu_registers.c = cpu_registers.h;
}

void cpu_ld_c_l() // 0x4D
{
	cpu_registers.c = cpu_registers.l;
}

void cpu_ld_c_hl() // 0x4E
{
	cpu_routine_ld_ptr_16(cpu_registers.c, cpu_registers.hl);
}

void cpu_ld_c_a() // 0x4F
{
	cpu_registers.c = cpu_registers.a;
}

void cpu_ld_d_b() // 0x50
{
	cpu_registers.d = cpu_registers.b;
}

void cpu_ld_d_c() // 0x51
{
	cpu_registers.d = cpu_registers.c;
}

void cpu_ld_d_d() // 0x52
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_ld_d_e() // 0x53
{
	cpu_registers.d = cpu_registers.e;
}

void cpu_ld_d_h() // 0x54
{
	cpu_registers.d = cpu_registers.h;
}

void cpu_ld_d_l() // 0x55
{
	cpu_registers.d = cpu_registers.l;
}

void cpu_ld_d_hl() // 0x56
{
	cpu_routine_ld_ptr_16(cpu_registers.d, cpu_registers.hl);
}

void cpu_ld_d_a() // 0x57
{
	cpu_registers.d = cpu_registers.a;
}

void cpu_ld_e_b() // 0x58
{
	cpu_registers.e = cpu_registers.b;
}

void cpu_ld_e_c() // 0x59
{
	cpu_registers.e = cpu_registers.c;
}

void cpu_ld_e_d() // 0x5A
{
	cpu_registers.e = cpu_registers.d;
}

void cpu_ld_e_e() // 0x5B
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_ld_e_h() // 0x5C
{
	cpu_registers.e = cpu_registers.h;
}

void cpu_ld_e_l() // 0x5D
{
	cpu_registers.e = cpu_registers.l;
}

void cpu_ld_e_hl() // 0x5E
{
	cpu_routine_ld_ptr_16(cpu_registers.e, cpu_registers.hl);
}

void cpu_ld_e_a() // 0x5F
{
	cpu_registers.e = cpu_registers.a;
}

void cpu_ld_h_b() // 0x60
{
	cpu_registers.h = cpu_registers.b;
}

void cpu_ld_h_c() // 0x61
{
	cpu_registers.h = cpu_registers.c;
}

void cpu_ld_h_d() // 0x62
{
	cpu_registers.h = cpu_registers.d;
}

void cpu_ld_h_e() // 0x63
{
	cpu_registers.h = cpu_registers.e;
}

void cpu_ld_h_h() // 0x64
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_ld_h_l() // 0x65
{
	cpu_registers.h = cpu_registers.l;
}

void cpu_ld_h_hl() // 0x66
{
	cpu_routine_ld_ptr_16(cpu_registers.h, cpu_registers.hl);
}

void cpu_ld_h_a() // 0x67
{
	cpu_registers.h = cpu_registers.a;
}

void cpu_ld_l_b() // 0x68
{
	cpu_registers.l = cpu_registers.b;
}

void cpu_ld_l_c() // 0x69
{
	cpu_registers.l = cpu_registers.c;
}

void cpu_ld_l_d() // 0x6A
{
	cpu_registers.l = cpu_registers.d;
}

void cpu_ld_l_e() // 0x6B
{
	cpu_registers.l = cpu_registers.e;
}

void cpu_ld_l_h() // 0x6C
{
	cpu_registers.l = cpu_registers.h;
}

void cpu_ld_l_l() // 0x6D
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_ld_l_hl() // 0x6E
{
	cpu_routine_ld_ptr_16(cpu_registers.l, cpu_registers.hl);
}

void cpu_ld_l_a() // 0x6F
{
	cpu_registers.l = cpu_registers.a;
}

void cpu_ld_hl_b() // 0x70
{
	cpu_routine_ld_ptr8(cpu_registers.hl, cpu_registers.b);
}

void cpu_ld_hl_c() // 0x71
{
	cpu_routine_ld_ptr8(cpu_registers.hl, cpu_registers.c);
}

void cpu_ld_hl_d() // 0x72
{
	cpu_routine_ld_ptr8(cpu_registers.hl, cpu_registers.d);
}

void cpu_ld_hl_e() // 0x73
{
	cpu_routine_ld_ptr8(cpu_registers.hl, cpu_registers.e);
}

void cpu_ld_hl_h() // 0x74
{
	cpu_routine_ld_ptr8(cpu_registers.hl, cpu_registers.h);
}

void cpu_ld_hl_l() // 0x75
{
	cpu_routine_ld_ptr8(cpu_registers.hl, cpu_registers.l);
}


void cpu_halt()
{
	// Sample the same wake flip-flop during HALT decode, before the
	// retained opcode tail is released.
	const uint8_t tail = cpu_take_fetch_tail();
	const uint8_t pending = cpu_sample_halt_wake(tail);

	if (pending != 0)
	{
		// The pending request inhibits the overlapping PC advance
		// independently of IME. If IME is clear, the next opcode is
		// fetched twice; if IME is set, interrupt entry consumes the
		// same PC hold and stacks the HALT address instead.
		cpu_halt_bug = true;
		cpu_halt_count = 0;
	}
	else
	{
		cpu_halt_bug = false;
		if (cgb_clock.native_mode)
		{
			cgb_vram_dma_cpu_sleep();
			if (cgb_vram_dma_request)
			{
				cpu_dma_prefetched = cpu_watch_prefetch_read(cpu_registers.pc);
				cpu_dma_prefetch_advance_pc = false;
				cpu_dma_prefetch_pending = true;
				cpu_dma_prefetch_credit = true;
			}
		}
		cpu_halt_count = 1;
		cpu_halt_decode_pending.sample();
	}
}

void cpu_ld_hl_a() // 0x77
{
	cpu_routine_ld_ptr8(cpu_registers.hl, cpu_registers.a);
}

void cpu_ld_a_b() // 0x78
{
	cpu_registers.a = cpu_registers.b;
}

void cpu_ld_a_c() // 0x79
{
	cpu_registers.a = cpu_registers.c;
}

void cpu_ld_a_d() // 0x7A
{
	cpu_registers.a = cpu_registers.d;
}

void cpu_ld_a_e() // 0x7B
{
	cpu_registers.a = cpu_registers.e;
}

void cpu_ld_a_h() // 0x7C
{
	cpu_registers.a = cpu_registers.h;
}

void cpu_ld_a_l() // 0x7D
{
	cpu_registers.a = cpu_registers.l;
}

void cpu_ld_a_hl() // 0x7E
{
	cpu_routine_ld_ptr_16(cpu_registers.a, cpu_registers.hl);
}

void cpu_ld_a_a() // 0x7F
{
	// The opcode fetch already consumed the full instruction cycle.
}

void cpu_add_a_b() // 0x80
{
	cpu_routine_add_a_8(cpu_registers.b);
}

void cpu_add_a_c() // 0x81
{
	cpu_routine_add_a_8(cpu_registers.c);
}

void cpu_add_a_d() // 0x82
{
	cpu_routine_add_a_8(cpu_registers.d);
}

void cpu_add_a_e() // 0x83
{
	cpu_routine_add_a_8(cpu_registers.e);
}

void cpu_add_a_h() // 0x84
{
	cpu_routine_add_a_8(cpu_registers.h);
}

void cpu_add_a_l() // 0x85
{
	cpu_routine_add_a_8(cpu_registers.l);
}

void cpu_add_a_hl()
{
	const uint8_t operand =
		cpu_read_mcycle(cpu_registers.hl);

	uint32_t temp_a = cpu_registers.a;
	uint32_t temp_hl = operand;

	SET_FLAG_SUBTRACT(0);

	SET_FLAG_HALF_CARRY(
		((temp_a & 0xF) + (temp_hl & 0xF)) > 0xF
	);

	cpu_registers.a += temp_hl;

	SET_FLAG_ZERO(cpu_registers.a == 0);
	SET_FLAG_CARRY(temp_a > cpu_registers.a);
}

void cpu_add_a_a()
{
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY((cpu_registers.a & BIT(3)) != 0);
	SET_FLAG_CARRY((cpu_registers.a & BIT(7)) != 0);
	cpu_registers.a += cpu_registers.a;
	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_adc_a_b() // 0x88
{
	cpu_routine_adc_a_8(cpu_registers.b);
}

void cpu_adc_a_c() // 0x89
{
	cpu_routine_adc_a_8(cpu_registers.c);
}

void cpu_adc_a_d() // 0x8A
{
	cpu_routine_adc_a_8(cpu_registers.d);
}

void cpu_adc_a_e() // 0x8B
{
	cpu_routine_adc_a_8(cpu_registers.e);
}

void cpu_adc_a_h() // 0x8C
{
	cpu_routine_adc_a_8(cpu_registers.h);
}

void cpu_adc_a_l() // 0x8D
{
	cpu_routine_adc_a_8(cpu_registers.l);
}

void cpu_adc_a_hl()
{
	uint32_t temp_hl = cpu_read_mcycle(cpu_registers.hl);
	uint32_t temp_a = cpu_registers.a + temp_hl + GET_FLAG_CARRY;
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY((((cpu_registers.a & 0xF) + (temp_hl & 0xF)) + GET_FLAG_CARRY) > 0xF);
	SET_FLAG_CARRY(temp_a > 0xFF);
	temp_a &= 0xFF;
	cpu_registers.a = temp_a;
	SET_FLAG_ZERO(temp_a == 0);
}

void cpu_adc_a_a()
{
	SET_FLAG_SUBTRACT(0);
	uint32_t temp = (((uint32_t)cpu_registers.a) << 1) + GET_FLAG_CARRY;
	SET_FLAG_HALF_CARRY((cpu_registers.a & 0x08) != 0);
	SET_FLAG_CARRY(temp > 0xFF);
	temp &= 0xFF;
	cpu_registers.a = temp;
	SET_FLAG_ZERO(temp == 0);
}

void cpu_sub_a_b() // 0x90
{
	cpu_routine_sub_a_8(cpu_registers.b);
}

void cpu_sub_a_c() // 0x91
{
	cpu_routine_sub_a_8(cpu_registers.c);
}

void cpu_sub_a_d() // 0x92
{
	cpu_routine_sub_a_8(cpu_registers.d);
}

void cpu_sub_a_e() // 0x93
{
	cpu_routine_sub_a_8(cpu_registers.e);
}

void cpu_sub_a_h() // 0x94
{
	cpu_routine_sub_a_8(cpu_registers.h);
}

void cpu_sub_a_l() // 0x95
{
	cpu_routine_sub_a_8(cpu_registers.l);
}

void cpu_sub_a_hl()
{
	uint8_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_HALF_CARRY((cpu_registers.a & 0xF) < (temp & 0xF));
	SET_FLAG_CARRY(cpu_registers.a < temp);
	cpu_registers.a -= temp;
	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_sub_a_a()
{
	SET_FLAG_ZERO(1);
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY(0);
	cpu_registers.a = 0;
}

void cpu_sbc_a_b() // 0x98
{
	cpu_routine_sbc_a_8(cpu_registers.b);
}

void cpu_sbc_a_c() // 0x99
{
	cpu_routine_sbc_a_8(cpu_registers.c);
}

void cpu_sbc_a_d() // 0x9A
{
	cpu_routine_sbc_a_8(cpu_registers.d);
}

void cpu_sbc_a_e() // 0x9B
{
	cpu_routine_sbc_a_8(cpu_registers.e);
}

void cpu_sbc_a_h() // 0x9C
{
	cpu_routine_sbc_a_8(cpu_registers.h);
}

void cpu_sbc_a_l() // 0x9D
{
	cpu_routine_sbc_a_8(cpu_registers.l);
}

void cpu_sbc_a_hl()
{
	uint32_t temp_hl = cpu_read_mcycle(cpu_registers.hl);
	uint32_t temp_a = cpu_registers.a - (temp_hl + GET_FLAG_CARRY);
	SET_FLAG_CARRY((temp_a & ~0xFF) != 0);
	SET_FLAG_ZERO((temp_a & 0xFF) == 0);
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_HALF_CARRY(((cpu_registers.a ^ temp_hl ^ temp_a) & 0x10) != 0);
	cpu_registers.a = temp_a;
}

void cpu_sbc_a_a()
{
	if (GET_FLAG_CARRY)
	{
		cpu_registers.a = 0xFF;
		SET_FLAG_CARRY(1);
		SET_FLAG_HALF_CARRY(1);
		SET_FLAG_ZERO(0);
	}
	else
	{
		cpu_registers.a = 0;
		SET_FLAG_CARRY(0);
		SET_FLAG_HALF_CARRY(0);
		SET_FLAG_ZERO(1);
	}
	SET_FLAG_SUBTRACT(1);
}

void cpu_and_b() // 0xA0
{
	cpu_routine_and_a_8(cpu_registers.b);
}

void cpu_and_c() // 0xA1
{
	cpu_routine_and_a_8(cpu_registers.c);
}

void cpu_and_d() // 0xA2
{
	cpu_routine_and_a_8(cpu_registers.d);
}

void cpu_and_e() // 0xA3
{
	cpu_routine_and_a_8(cpu_registers.e);
}

void cpu_and_h() // 0xA4
{
	cpu_routine_and_a_8(cpu_registers.h);
}

void cpu_and_l() // 0xA5
{
	cpu_routine_and_a_8(cpu_registers.l);
}

void cpu_and_hl()
{
	const uint8_t operand =
		cpu_read_mcycle(cpu_registers.hl);

	SET_FLAG_HALF_CARRY(1);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);

	cpu_registers.a &= operand;

	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_and_a()
{
	SET_FLAG_HALF_CARRY(1);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);
	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_xor_b() // 0xA8
{
	cpu_routine_xor_a_8(cpu_registers.b);
}

void cpu_xor_c() // 0xA9
{
	cpu_routine_xor_a_8(cpu_registers.c);
}

void cpu_xor_d() // 0xAA
{
	cpu_routine_xor_a_8(cpu_registers.d);
}

void cpu_xor_e() // 0xAB
{
	cpu_routine_xor_a_8(cpu_registers.e);
}

void cpu_xor_h() // 0xAC
{
	cpu_routine_xor_a_8(cpu_registers.h);
}

void cpu_xor_l() // 0xAD
{
	cpu_routine_xor_a_8(cpu_registers.l);
}

void cpu_xor_hl()
{
	const uint8_t operand =
		cpu_read_mcycle(cpu_registers.hl);

	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);
	SET_FLAG_HALF_CARRY(0);

	cpu_registers.a ^= operand;

	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_xor_a() // 0xAF
{
	cpu_registers.a = 0;
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_ZERO(1);
}

void cpu_or_b() // 0xB0
{
	cpu_routine_or_a_8(cpu_registers.b);
}

void cpu_or_c() // 0xB1
{
	cpu_routine_or_a_8(cpu_registers.c);
}

void cpu_or_d() // 0xB2
{
	cpu_routine_or_a_8(cpu_registers.d);
}

void cpu_or_e() // 0xB3
{
	cpu_routine_or_a_8(cpu_registers.e);
}

void cpu_or_h() // 0xB4
{
	cpu_routine_or_a_8(cpu_registers.h);
}

void cpu_or_l() // 0xB5
{
	cpu_routine_or_a_8(cpu_registers.l);
}

void cpu_or_hl()
{
	const uint8_t operand =
		cpu_read_mcycle(cpu_registers.hl);

	SET_FLAG_CARRY(0);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);

	cpu_registers.a |= operand;

	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_or_a()
{
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_cp_b() // 0xB8
{
	cpu_routine_cp_a_8(cpu_registers.b);
}

void cpu_cp_c() // 0xB9
{
	cpu_routine_cp_a_8(cpu_registers.c);
}

void cpu_cp_d() // 0xBA
{
	cpu_routine_cp_a_8(cpu_registers.d);
}

void cpu_cp_e() // 0xBB
{
	cpu_routine_cp_a_8(cpu_registers.e);
}

void cpu_cp_h() // 0xBC
{
	cpu_routine_cp_a_8(cpu_registers.h);
}

void cpu_cp_l() // 0xBD
{
	cpu_routine_cp_a_8(cpu_registers.l);
}

void cpu_cp_hl()
{
	const uint8_t operand =
		cpu_read_mcycle(cpu_registers.hl);

	SET_FLAG_SUBTRACT(1);

	uint32_t temp = operand;

	SET_FLAG_HALF_CARRY(
		(cpu_registers.a & 0xF) < (temp & 0xF));

	SET_FLAG_CARRY((uint32_t)cpu_registers.a < temp);
	SET_FLAG_ZERO(cpu_registers.a == temp);
}

void cpu_cp_a()
{
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_ZERO(1);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY(0);
}

void cpu_ret_nz() // 0xC0
{
	cpu_routine_ret_conditional(GET_FLAG_ZERO == 0);
}

void cpu_pop_bc() // 0xC1
{
	cpu_routine_pop_16(cpu_registers.b, cpu_registers.c);
}

void cpu_jp_nz_nn()	// 0xC2
{
	cpu_routine_jp_conditional_nnnn(GET_FLAG_ZERO == 0);
}

void cpu_jp_nn() // 0xC3
{
	uint32_t temp = cpu_read_pc_mcycle();
	cpu_registers.pc &= 0xFFFF;
	temp |= ((uint32_t)cpu_read_pc_mcycle()) << 8;
	cpu_registers.pc &= 0xFFFF;
	cpu_advance_mcycles();
	cpu_registers.pc = temp;
}

void cpu_call_nz_nn() // 0xC4
{
	cpu_routine_call_conditional_nnnn(GET_FLAG_ZERO == 0);
}

void cpu_push_bc() // 0xC5
{
	cpu_routine_push_16(cpu_registers.b, cpu_registers.c);
}

void cpu_add_a_n()
{
	const uint8_t operand = cpu_read_pc_mcycle();

	cpu_flush_pending_clocks();

	uint32_t temp_a = cpu_registers.a;
	uint32_t temp_op = operand;

	SET_FLAG_SUBTRACT(0);

	SET_FLAG_HALF_CARRY(
		((temp_a & 0xF) + (temp_op & 0xF)) > 0xF);

	cpu_registers.a += temp_op;

	SET_FLAG_ZERO(cpu_registers.a == 0);
	SET_FLAG_CARRY(temp_a > cpu_registers.a);
}

void cpu_rst_00() // 0xC7
{
	cpu_routine_rst_nnnn(0x0000);
}

void cpu_ret_z() // 0xC8
{
	cpu_routine_ret_conditional(GET_FLAG_ZERO);
}

void cpu_ret()
{
	const uint8_t low = cpu_read_sp_mcycle(true);
	const uint8_t high = cpu_read_sp_mcycle();

	cpu_advance_mcycles();

	cpu_registers.pc =
		(uint16_t)low | ((uint16_t)high << 8);
}

void cpu_jp_z_nn()	// 0xCA
{
	cpu_routine_jp_conditional_nnnn(GET_FLAG_ZERO);
}

void cpu_call_z_nn() // 0xCC
{
	cpu_routine_call_conditional_nnnn(GET_FLAG_ZERO);
}

void cpu_call_nn()
{
	uint32_t temp = cpu_read_pc_mcycle();

	temp |= ((uint32_t)cpu_read_pc_mcycle()) << 8;

	// Internal M-cycle.
	cpu_idu_mcycle(cpu_registers.sp);

	// Push high byte of return address.
	cpu_registers.sp--;
	cpu_registers.sp &= 0xFFFF;

	const uint8_t pchi =
		(cpu_registers.pc & 0xFF00) >> 8;

	cpu_write_mcycle(cpu_registers.sp, pchi);

	// Push low byte of return address.
	cpu_registers.sp--;
	cpu_registers.sp &= 0xFFFF;

	const uint8_t pclo =
		cpu_registers.pc & 0xFF;

	cpu_write_mcycle(cpu_registers.sp, pclo);

	cpu_registers.pc = temp;
}

void cpu_adc_a_n()
{
	const uint8_t operand = cpu_read_pc_mcycle();

	cpu_flush_pending_clocks();

	SET_FLAG_SUBTRACT(0);

	uint32_t temp_op = operand;

	uint32_t temp_a =
		cpu_registers.a + temp_op + GET_FLAG_CARRY;

	SET_FLAG_HALF_CARRY(
		(((cpu_registers.a & 0xF) +
			(temp_op & 0xF)) + GET_FLAG_CARRY) > 0xF);

	SET_FLAG_CARRY(temp_a > 0xFF);

	cpu_registers.a = (temp_a & 0xFF);

	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_rst_08() // 0xCF
{
	cpu_routine_rst_nnnn(0x0008);
}

void cpu_ret_nc() // 0xD0
{
	cpu_routine_ret_conditional(GET_FLAG_CARRY == 0);
}

void cpu_pop_de() // 0xD1
{
	cpu_routine_pop_16(cpu_registers.d, cpu_registers.e);
}

void cpu_jp_nc_nn()	// 0xD2
{
	cpu_routine_jp_conditional_nnnn(GET_FLAG_CARRY == 0);
}

void cpu_call_nc_nn() // 0xD4
{
	cpu_routine_call_conditional_nnnn(GET_FLAG_CARRY == 0);
}

void cpu_push_de() // 0xD5
{
	cpu_routine_push_16(cpu_registers.d, cpu_registers.e);
}

void cpu_sub_a_n()
{
	uint32_t temp = cpu_read_pc_mcycle();
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_HALF_CARRY((cpu_registers.a & 0xF) < (temp & 0xF));
	SET_FLAG_CARRY(cpu_registers.a < temp);
	cpu_registers.a -= temp;
	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_rst_10() // 0xD7
{
	cpu_routine_rst_nnnn(0x0010);
}

void cpu_ret_c() // 0xD8
{
	cpu_routine_ret_conditional(GET_FLAG_CARRY);
}

void cpu_reti()
{
	uint32_t temp = cpu_read_sp_mcycle(true);
	cpu_registers.sp &= 0xFFFF;

	temp |= ((uint32_t)cpu_read_sp_mcycle()) << 8;
	cpu_registers.sp &= 0xFFFF;

	cpu_advance_mcycles();

	cpu_registers.pc = temp;

	interrupt_enable_ime_delay = 0;
	interrupt_master_enable = true;
}


void cpu_jp_c_nn() // 0xDA
{
	cpu_routine_jp_conditional_nnnn(GET_FLAG_CARRY);
}

void cpu_call_c_nn() // 0xDC
{
	cpu_routine_call_conditional_nnnn(GET_FLAG_CARRY);
}

void cpu_sbc_a_n()
{
	uint16_t temp_op = cpu_read_pc_mcycle();
	uint16_t temp_a = cpu_registers.a - (temp_op + GET_FLAG_CARRY);
	SET_FLAG_CARRY((temp_a & ~0xFF) != 0);
	SET_FLAG_ZERO((temp_a & 0xFF) == 0);
	SET_FLAG_SUBTRACT(1);
	SET_FLAG_HALF_CARRY(((cpu_registers.a ^ temp_op ^ temp_a) & 0x10) != 0);
	cpu_registers.a = temp_a;
}

void cpu_rst_18() // 0xDF
{
	cpu_routine_rst_nnnn(0x0018);
}

void cpu_ldh_n_a()
{
	uint32_t temp = 0xFF00 + (uint32_t)cpu_read_pc_mcycle();

	cpu_write_mcycle(temp, cpu_registers.a);
}


void cpu_pop_hl()
{
	cpu_routine_pop_16(cpu_registers.h, cpu_registers.l);
}

void cpu_ldh_c_a()
{
	cpu_write_mcycle(0xFF00 + cpu_registers.c, cpu_registers.a);
}

void cpu_push_hl()
{
	cpu_routine_push_16(cpu_registers.h, cpu_registers.l);
}

void cpu_and_n()
{
	const uint8_t operand = cpu_read_pc_mcycle();

	cpu_flush_pending_clocks();

	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);
	SET_FLAG_HALF_CARRY(1);

	cpu_registers.a &= operand;

	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_rst_20() // 0xE7
{
	cpu_routine_rst_nnnn(0x0020);
}

void cpu_add_sp_d()
{
	int8_t temp = (int8_t)cpu_read_pc_mcycle();
	cpu_advance_mcycles(2);
	SET_FLAG_ZERO(0);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(((cpu_registers.sp & 0x00FF) + (temp & 0x00FF)) > 0x00FF);
	SET_FLAG_HALF_CARRY(((cpu_registers.sp & 0x000F) + (temp & 0x000F)) > 0x000F);
	cpu_registers.sp = (cpu_registers.sp + temp);
}

void cpu_jp_hl()
{
	cpu_registers.pc = cpu_registers.hl;
}

void cpu_ld_nn_a()
{
	uint32_t temp = cpu_read_pc_mcycle();
	cpu_registers.pc &= 0xFFFF;
	temp |= ((uint32_t)cpu_read_pc_mcycle()) << 8;
	cpu_registers.pc &= 0xFFFF;
	cpu_write_mcycle(temp, cpu_registers.a);
}

void cpu_xor_n()
{
	const uint8_t operand = cpu_read_pc_mcycle();

	cpu_flush_pending_clocks();

	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);
	SET_FLAG_HALF_CARRY(0);

	cpu_registers.a ^= operand;

	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_rst_28() // 0xEF
{
	cpu_routine_rst_nnnn(0x0028);
}

void cpu_ldh_a_n() // 0xF0
{
	uint32_t temp = 0xFF00 + (uint32_t)cpu_read_pc_mcycle();
	cpu_registers.a = cpu_read_mcycle(temp);
}

void cpu_pop_af() // 0xF1
{
	cpu_routine_pop_16(cpu_registers.a, cpu_registers.f);
	cpu_registers.f &= 0xF0;	// The low nibble of F is always zero.
}

void cpu_ldh_a_c()
{
	cpu_registers.a = cpu_read_mcycle(0xFF00 + cpu_registers.c);
}

void cpu_di()
{
	// Complete the opcode fetch before changing CPU control state.
	cpu_flush_pending_clocks();

	interrupt_master_enable = false;
	interrupt_enable_ime_delay = 0;
}

void cpu_push_af()	// 0xF5
{
	cpu_routine_push_16(cpu_registers.a, cpu_registers.f);
}

void cpu_or_n()
{
	const uint8_t operand = cpu_read_pc_mcycle();

	cpu_flush_pending_clocks();

	SET_FLAG_SUBTRACT(0);
	SET_FLAG_CARRY(0);
	SET_FLAG_HALF_CARRY(0);

	cpu_registers.a |= operand;

	SET_FLAG_ZERO(cpu_registers.a == 0);
}

void cpu_rst_30() // 0xF7
{
	cpu_routine_rst_nnnn(0x0030);
}

void cpu_ld_hl_sp_d()
{
	int8_t temp = (int8_t)cpu_read_pc_mcycle();
	cpu_registers.pc &= 0xFFFF;

	cpu_advance_mcycles();

	int16_t res = (int16_t)cpu_registers.sp + temp;
	cpu_registers.hl = res & 0xFFFF;

	SET_FLAG_ZERO(0);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(((cpu_registers.sp & 0x000F) + (temp & 0x000F)) > 0x000F);
	SET_FLAG_CARRY(((cpu_registers.sp & 0x00FF) + (temp & 0x00FF)) > 0x00FF);
}
void cpu_ld_sp_hl()
{
	cpu_idu_mcycle(cpu_registers.hl);

	cpu_registers.sp = cpu_registers.hl;
}

void cpu_ld_a_nn()
{
	uint32_t temp = cpu_read_pc_mcycle();
	cpu_registers.pc &= 0xFFFF;
	temp |= ((uint32_t)cpu_read_pc_mcycle()) << 8;
	cpu_registers.pc &= 0xFFFF;
	cpu_registers.a = cpu_read_mcycle(temp);
}

void cpu_ei()
{
	// Complete the opcode fetch before changing CPU control state.
	cpu_flush_pending_clocks();

	if (!interrupt_master_enable && interrupt_enable_ime_delay == 0)
		interrupt_enable_ime_delay = 2;
}

void cpu_cp_n()
{
	const uint8_t operand = cpu_read_pc_mcycle();

	cpu_flush_pending_clocks();

	SET_FLAG_SUBTRACT(1);

	uint32_t temp_op = operand;
	uint32_t temp_a = cpu_registers.a;

	SET_FLAG_HALF_CARRY(
		(temp_a & 0xF) < (temp_op & 0xF));

	SET_FLAG_CARRY(temp_a < temp_op);
	SET_FLAG_ZERO(temp_a == temp_op);
}


void cpu_rst_38() // 0xFF
{
	cpu_routine_rst_nnnn(0x0038);
}

void cpu_cb_rlc_b()
{
	cpu_routine_rlc_8(cpu_registers.b);
}

void cpu_cb_rlc_c()
{
	cpu_routine_rlc_8(cpu_registers.c);
}

void cpu_cb_rlc_d()
{
	cpu_routine_rlc_8(cpu_registers.d);
}

void cpu_cb_rlc_e()
{
	cpu_routine_rlc_8(cpu_registers.e);
}

void cpu_cb_rlc_h()
{
	cpu_routine_rlc_8(cpu_registers.h);
}

void cpu_cb_rlc_l()
{
	cpu_routine_rlc_8(cpu_registers.l);
}

void cpu_cb_rlc_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY((temp & 0x80) != 0);
	temp = ((temp << 1) | GET_FLAG_CARRY) & 0xFF;
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_rlc_a()
{
	cpu_routine_rlc_8(cpu_registers.a);
}

void cpu_cb_rrc_b()
{
	cpu_routine_rrc_8(cpu_registers.b);
}

void cpu_cb_rrc_c()
{
	cpu_routine_rrc_8(cpu_registers.c);
}

void cpu_cb_rrc_d()
{
	cpu_routine_rrc_8(cpu_registers.d);
}

void cpu_cb_rrc_e()
{
	cpu_routine_rrc_8(cpu_registers.e);
}

void cpu_cb_rrc_h()
{
	cpu_routine_rrc_8(cpu_registers.h);
}

void cpu_cb_rrc_l()
{
	cpu_routine_rrc_8(cpu_registers.l);
}

void cpu_cb_rrc_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY((temp & 0x01) != 0);
	temp = (temp >> 1) | (GET_FLAG_CARRY << 7);
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_rrc_a()
{
	cpu_routine_rrc_8(cpu_registers.a);
}

void cpu_cb_rl_b()
{
	cpu_routine_rl_8(cpu_registers.b);
}

void cpu_cb_rl_c()
{
	cpu_routine_rl_8(cpu_registers.c);
}

void cpu_cb_rl_d()
{
	cpu_routine_rl_8(cpu_registers.d);
}

void cpu_cb_rl_e()
{
	cpu_routine_rl_8(cpu_registers.e);
}

void cpu_cb_rl_h()
{
	cpu_routine_rl_8(cpu_registers.h);
}

void cpu_cb_rl_l()
{
	cpu_routine_rl_8(cpu_registers.l);
}

void cpu_cb_rl_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	uint32_t temp_c = GET_FLAG_CARRY;
	SET_FLAG_CARRY((temp & 0x80) != 0);
	temp = ((temp << 1) | temp_c) & 0xFF;
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_rl_a()
{
	cpu_routine_rl_8(cpu_registers.a);
}

void cpu_cb_rr_b()
{
	cpu_routine_rr_8(cpu_registers.b);
}

void cpu_cb_rr_c()
{
	cpu_routine_rr_8(cpu_registers.c);
}

void cpu_cb_rr_d()
{
	cpu_routine_rr_8(cpu_registers.d);
}

void cpu_cb_rr_e()
{
	cpu_routine_rr_8(cpu_registers.e);
}

void cpu_cb_rr_h()
{
	cpu_routine_rr_8(cpu_registers.h);
}

void cpu_cb_rr_l()
{
	cpu_routine_rr_8(cpu_registers.l);
}

void cpu_cb_rr_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	uint32_t temp_c = GET_FLAG_CARRY;
	SET_FLAG_CARRY((temp & 0x01) != 0);
	temp = (temp >> 1) | (temp_c << 7);
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_rr_a()
{
	cpu_routine_rr_8(cpu_registers.a);
}

void cpu_cb_sla_b()
{
	cpu_routine_sla_8(cpu_registers.b);
}

void cpu_cb_sla_c()
{
	cpu_routine_sla_8(cpu_registers.c);
}

void cpu_cb_sla_d()
{
	cpu_routine_sla_8(cpu_registers.d);
}

void cpu_cb_sla_e()
{
	cpu_routine_sla_8(cpu_registers.e);
}

void cpu_cb_sla_h()
{
	cpu_routine_sla_8(cpu_registers.h);
}

void cpu_cb_sla_l()
{
	cpu_routine_sla_8(cpu_registers.l);
}

void cpu_cb_sla_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY((temp & 0x80) != 0);
	temp = (temp << 1) & 0xFF;
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_sla_a()
{
	cpu_routine_sla_8(cpu_registers.a);
}

void cpu_cb_sra_b()
{
	cpu_routine_sra_8(cpu_registers.b);
}

void cpu_cb_sra_c()
{
	cpu_routine_sra_8(cpu_registers.c);
}

void cpu_cb_sra_d()
{
	cpu_routine_sra_8(cpu_registers.d);
}

void cpu_cb_sra_e()
{
	cpu_routine_sra_8(cpu_registers.e);
}

void cpu_cb_sra_h()
{
	cpu_routine_sra_8(cpu_registers.h);
}

void cpu_cb_sra_l()
{
	cpu_routine_sra_8(cpu_registers.l);
}

void cpu_cb_sra_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY((temp & 0x01) != 0);
	temp = (temp & 0x80) | (temp >> 1);
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_sra_a()
{
	cpu_routine_sra_8(cpu_registers.a);
}

void cpu_cb_swap_b()
{
	cpu_routine_swap_8(cpu_registers.b);
}

void cpu_cb_swap_c()
{
	cpu_routine_swap_8(cpu_registers.c);
}

void cpu_cb_swap_d()
{
	cpu_routine_swap_8(cpu_registers.d);
}

void cpu_cb_swap_e()
{
	cpu_routine_swap_8(cpu_registers.e);
}

void cpu_cb_swap_h()
{
	cpu_routine_swap_8(cpu_registers.h);
}

void cpu_cb_swap_l()
{
	cpu_routine_swap_8(cpu_registers.l);
}

void cpu_cb_swap_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY(0);
	temp = ((temp >> 4) | (temp << 4)) & 0xFF;
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_swap_a()
{
	cpu_routine_swap_8(cpu_registers.a);
}

void cpu_cb_srl_b()
{
	cpu_routine_srl_8(cpu_registers.b);
}

void cpu_cb_srl_c()
{
	cpu_routine_srl_8(cpu_registers.c);
}

void cpu_cb_srl_d()
{
	cpu_routine_srl_8(cpu_registers.d);
}

void cpu_cb_srl_e()
{
	cpu_routine_srl_8(cpu_registers.e);
}

void cpu_cb_srl_h()
{
	cpu_routine_srl_8(cpu_registers.h);
}

void cpu_cb_srl_l()
{
	cpu_routine_srl_8(cpu_registers.l);
}

void cpu_cb_srl_hl()
{
	uint32_t temp = cpu_read_mcycle(cpu_registers.hl);
	SET_FLAG_SUBTRACT(0);
	SET_FLAG_HALF_CARRY(0);
	SET_FLAG_CARRY((temp & 0x01) != 0);
	temp = temp >> 1;
	SET_FLAG_ZERO(temp == 0);
	cpu_write_mcycle(cpu_registers.hl, temp);
}

void cpu_cb_srl_a()
{
	cpu_routine_srl_8(cpu_registers.a);
}

void cpu_cb_bit_0_b()
{
	cpu_routine_bit_n_8(0, cpu_registers.b);
}

void cpu_cb_bit_0_c()
{
	cpu_routine_bit_n_8(0, cpu_registers.c);
}

void cpu_cb_bit_0_d()
{
	cpu_routine_bit_n_8(0, cpu_registers.d);
}

void cpu_cb_bit_0_e()
{
	cpu_routine_bit_n_8(0, cpu_registers.e);
}

void cpu_cb_bit_0_h()
{
	cpu_routine_bit_n_8(0, cpu_registers.h);
}

void cpu_cb_bit_0_l()
{
	cpu_routine_bit_n_8(0, cpu_registers.l);
}

void cpu_cb_bit_0_hl()
{
	cpu_routine_bit_n_ptr_hl(0);
}

void cpu_cb_bit_0_a()
{
	cpu_routine_bit_n_8(0, cpu_registers.a);
}

void cpu_cb_bit_1_b()
{
	cpu_routine_bit_n_8(1, cpu_registers.b);
}

void cpu_cb_bit_1_c()
{
	cpu_routine_bit_n_8(1, cpu_registers.c);
}

void cpu_cb_bit_1_d()
{
	cpu_routine_bit_n_8(1, cpu_registers.d);
}

void cpu_cb_bit_1_e()
{
	cpu_routine_bit_n_8(1, cpu_registers.e);
}

void cpu_cb_bit_1_h()
{
	cpu_routine_bit_n_8(1, cpu_registers.h);
}

void cpu_cb_bit_1_l()
{
	cpu_routine_bit_n_8(1, cpu_registers.l);
}

void cpu_cb_bit_1_hl()
{
	cpu_routine_bit_n_ptr_hl(1);
}

void cpu_cb_bit_1_a()
{
	cpu_routine_bit_n_8(1, cpu_registers.a);
}

void cpu_cb_bit_2_b()
{
	cpu_routine_bit_n_8(2, cpu_registers.b);
}

void cpu_cb_bit_2_c()
{
	cpu_routine_bit_n_8(2, cpu_registers.c);
}

void cpu_cb_bit_2_d()
{
	cpu_routine_bit_n_8(2, cpu_registers.d);
}

void cpu_cb_bit_2_e()
{
	cpu_routine_bit_n_8(2, cpu_registers.e);
}

void cpu_cb_bit_2_h()
{
	cpu_routine_bit_n_8(2, cpu_registers.h);
}

void cpu_cb_bit_2_l()
{
	cpu_routine_bit_n_8(2, cpu_registers.l);
}

void cpu_cb_bit_2_hl()
{
	cpu_routine_bit_n_ptr_hl(2);
}

void cpu_cb_bit_2_a()
{
	cpu_routine_bit_n_8(2, cpu_registers.a);
}

void cpu_cb_bit_3_b()
{
	cpu_routine_bit_n_8(3, cpu_registers.b);
}

void cpu_cb_bit_3_c()
{
	cpu_routine_bit_n_8(3, cpu_registers.c);
}

void cpu_cb_bit_3_d()
{
	cpu_routine_bit_n_8(3, cpu_registers.d);
}

void cpu_cb_bit_3_e()
{
	cpu_routine_bit_n_8(3, cpu_registers.e);
}

void cpu_cb_bit_3_h()
{
	cpu_routine_bit_n_8(3, cpu_registers.h);
}

void cpu_cb_bit_3_l()
{
	cpu_routine_bit_n_8(3, cpu_registers.l);
}

void cpu_cb_bit_3_hl()
{
	cpu_routine_bit_n_ptr_hl(3);
}

void cpu_cb_bit_3_a()
{
	cpu_routine_bit_n_8(3, cpu_registers.a);
}

void cpu_cb_bit_4_b()
{
	cpu_routine_bit_n_8(4, cpu_registers.b);
}

void cpu_cb_bit_4_c()
{
	cpu_routine_bit_n_8(4, cpu_registers.c);
}

void cpu_cb_bit_4_d()
{
	cpu_routine_bit_n_8(4, cpu_registers.d);
}

void cpu_cb_bit_4_e()
{
	cpu_routine_bit_n_8(4, cpu_registers.e);
}

void cpu_cb_bit_4_h()
{
	cpu_routine_bit_n_8(4, cpu_registers.h);
}

void cpu_cb_bit_4_l()
{
	cpu_routine_bit_n_8(4, cpu_registers.l);
}

void cpu_cb_bit_4_hl()
{
	cpu_routine_bit_n_ptr_hl(4);
}

void cpu_cb_bit_4_a()
{
	cpu_routine_bit_n_8(4, cpu_registers.a);
}

void cpu_cb_bit_5_b()
{
	cpu_routine_bit_n_8(5, cpu_registers.b);
}

void cpu_cb_bit_5_c()
{
	cpu_routine_bit_n_8(5, cpu_registers.c);
}

void cpu_cb_bit_5_d()
{
	cpu_routine_bit_n_8(5, cpu_registers.d);
}

void cpu_cb_bit_5_e()
{
	cpu_routine_bit_n_8(5, cpu_registers.e);
}

void cpu_cb_bit_5_h()
{
	cpu_routine_bit_n_8(5, cpu_registers.h);
}

void cpu_cb_bit_5_l()
{
	cpu_routine_bit_n_8(5, cpu_registers.l);
}

void cpu_cb_bit_5_hl()
{
	cpu_routine_bit_n_ptr_hl(5);
}

void cpu_cb_bit_5_a()
{
	cpu_routine_bit_n_8(5, cpu_registers.a);
}

void cpu_cb_bit_6_b()
{
	cpu_routine_bit_n_8(6, cpu_registers.b);
}

void cpu_cb_bit_6_c()
{
	cpu_routine_bit_n_8(6, cpu_registers.c);
}

void cpu_cb_bit_6_d()
{
	cpu_routine_bit_n_8(6, cpu_registers.d);
}

void cpu_cb_bit_6_e()
{
	cpu_routine_bit_n_8(6, cpu_registers.e);
}

void cpu_cb_bit_6_h()
{
	cpu_routine_bit_n_8(6, cpu_registers.h);
}

void cpu_cb_bit_6_l()
{
	cpu_routine_bit_n_8(6, cpu_registers.l);
}

void cpu_cb_bit_6_hl()
{
	cpu_routine_bit_n_ptr_hl(6);
}

void cpu_cb_bit_6_a()
{
	cpu_routine_bit_n_8(6, cpu_registers.a);
}

void cpu_cb_bit_7_b()
{
	cpu_routine_bit_n_8(7, cpu_registers.b);
}

void cpu_cb_bit_7_c()
{
	cpu_routine_bit_n_8(7, cpu_registers.c);
}

void cpu_cb_bit_7_d()
{
	cpu_routine_bit_n_8(7, cpu_registers.d);
}

void cpu_cb_bit_7_e()
{
	cpu_routine_bit_n_8(7, cpu_registers.e);
}

void cpu_cb_bit_7_h()
{
	cpu_routine_bit_n_8(7, cpu_registers.h);
}

void cpu_cb_bit_7_l()
{
	cpu_routine_bit_n_8(7, cpu_registers.l);
}

void cpu_cb_bit_7_hl()
{
	cpu_routine_bit_n_ptr_hl(7);
}

void cpu_cb_bit_7_a()
{
	cpu_routine_bit_n_8(7, cpu_registers.a);
}

void cpu_cb_res_0_b()
{
	cpu_routine_res_n_8(0, cpu_registers.b);
}

void cpu_cb_res_0_c()
{
	cpu_routine_res_n_8(0, cpu_registers.c);
}

void cpu_cb_res_0_d()
{
	cpu_routine_res_n_8(0, cpu_registers.d);
}

void cpu_cb_res_0_e()
{
	cpu_routine_res_n_8(0, cpu_registers.e);
}

void cpu_cb_res_0_h()
{
	cpu_routine_res_n_8(0, cpu_registers.h);
}

void cpu_cb_res_0_l()
{
	cpu_routine_res_n_8(0, cpu_registers.l);
}

void cpu_cb_res_0_hl()
{
	cpu_routine_res_n_ptr_hl(0);
}

void cpu_cb_res_0_a()
{
	cpu_routine_res_n_8(0, cpu_registers.a);
}

void cpu_cb_res_1_b()
{
	cpu_routine_res_n_8(1, cpu_registers.b);
}

void cpu_cb_res_1_c()
{
	cpu_routine_res_n_8(1, cpu_registers.c);
}

void cpu_cb_res_1_d()
{
	cpu_routine_res_n_8(1, cpu_registers.d);
}

void cpu_cb_res_1_e()
{
	cpu_routine_res_n_8(1, cpu_registers.e);
}

void cpu_cb_res_1_h()
{
	cpu_routine_res_n_8(1, cpu_registers.h);
}

void cpu_cb_res_1_l()
{
	cpu_routine_res_n_8(1, cpu_registers.l);
}

void cpu_cb_res_1_hl()
{
	cpu_routine_res_n_ptr_hl(1);
}

void cpu_cb_res_1_a()
{
	cpu_routine_res_n_8(1, cpu_registers.a);
}

void cpu_cb_res_2_b()
{
	cpu_routine_res_n_8(2, cpu_registers.b);
}

void cpu_cb_res_2_c()
{
	cpu_routine_res_n_8(2, cpu_registers.c);
}

void cpu_cb_res_2_d()
{
	cpu_routine_res_n_8(2, cpu_registers.d);
}

void cpu_cb_res_2_e()
{
	cpu_routine_res_n_8(2, cpu_registers.e);
}

void cpu_cb_res_2_h()
{
	cpu_routine_res_n_8(2, cpu_registers.h);
}

void cpu_cb_res_2_l()
{
	cpu_routine_res_n_8(2, cpu_registers.l);
}

void cpu_cb_res_2_hl()
{
	cpu_routine_res_n_ptr_hl(2);
}

void cpu_cb_res_2_a()
{
	cpu_routine_res_n_8(2, cpu_registers.a);
}

void cpu_cb_res_3_b()
{
	cpu_routine_res_n_8(3, cpu_registers.b);
}

void cpu_cb_res_3_c()
{
	cpu_routine_res_n_8(3, cpu_registers.c);
}

void cpu_cb_res_3_d()
{
	cpu_routine_res_n_8(3, cpu_registers.d);
}

void cpu_cb_res_3_e()
{
	cpu_routine_res_n_8(3, cpu_registers.e);
}

void cpu_cb_res_3_h()
{
	cpu_routine_res_n_8(3, cpu_registers.h);
}

void cpu_cb_res_3_l()
{
	cpu_routine_res_n_8(3, cpu_registers.l);
}

void cpu_cb_res_3_hl()
{
	cpu_routine_res_n_ptr_hl(3);
}

void cpu_cb_res_3_a()
{
	cpu_routine_res_n_8(3, cpu_registers.a);
}

void cpu_cb_res_4_b()
{
	cpu_routine_res_n_8(4, cpu_registers.b);
}

void cpu_cb_res_4_c()
{
	cpu_routine_res_n_8(4, cpu_registers.c);
}

void cpu_cb_res_4_d()
{
	cpu_routine_res_n_8(4, cpu_registers.d);
}

void cpu_cb_res_4_e()
{
	cpu_routine_res_n_8(4, cpu_registers.e);
}

void cpu_cb_res_4_h()
{
	cpu_routine_res_n_8(4, cpu_registers.h);
}

void cpu_cb_res_4_l()
{
	cpu_routine_res_n_8(4, cpu_registers.l);
}

void cpu_cb_res_4_hl()
{
	cpu_routine_res_n_ptr_hl(4);
}

void cpu_cb_res_4_a()
{
	cpu_routine_res_n_8(4, cpu_registers.a);
}

void cpu_cb_res_5_b()
{
	cpu_routine_res_n_8(5, cpu_registers.b);
}

void cpu_cb_res_5_c()
{
	cpu_routine_res_n_8(5, cpu_registers.c);
}

void cpu_cb_res_5_d()
{
	cpu_routine_res_n_8(5, cpu_registers.d);
}

void cpu_cb_res_5_e()
{
	cpu_routine_res_n_8(5, cpu_registers.e);
}

void cpu_cb_res_5_h()
{
	cpu_routine_res_n_8(5, cpu_registers.h);
}

void cpu_cb_res_5_l()
{
	cpu_routine_res_n_8(5, cpu_registers.l);
}

void cpu_cb_res_5_hl()
{
	cpu_routine_res_n_ptr_hl(5);
}

void cpu_cb_res_5_a()
{
	cpu_routine_res_n_8(5, cpu_registers.a);
}

void cpu_cb_res_6_b()
{
	cpu_routine_res_n_8(6, cpu_registers.b);
}

void cpu_cb_res_6_c()
{
	cpu_routine_res_n_8(6, cpu_registers.c);
}

void cpu_cb_res_6_d()
{
	cpu_routine_res_n_8(6, cpu_registers.d);
}

void cpu_cb_res_6_e()
{
	cpu_routine_res_n_8(6, cpu_registers.e);
}

void cpu_cb_res_6_h()
{
	cpu_routine_res_n_8(6, cpu_registers.h);
}

void cpu_cb_res_6_l()
{
	cpu_routine_res_n_8(6, cpu_registers.l);
}

void cpu_cb_res_6_hl()
{
	cpu_routine_res_n_ptr_hl(6);
}

void cpu_cb_res_6_a()
{
	cpu_routine_res_n_8(6, cpu_registers.a);
}

void cpu_cb_res_7_b()
{
	cpu_routine_res_n_8(7, cpu_registers.b);
}

void cpu_cb_res_7_c()
{
	cpu_routine_res_n_8(7, cpu_registers.c);
}

void cpu_cb_res_7_d()
{
	cpu_routine_res_n_8(7, cpu_registers.d);
}

void cpu_cb_res_7_e()
{
	cpu_routine_res_n_8(7, cpu_registers.e);
}

void cpu_cb_res_7_h()
{
	cpu_routine_res_n_8(7, cpu_registers.h);
}

void cpu_cb_res_7_l()
{
	cpu_routine_res_n_8(7, cpu_registers.l);
}

void cpu_cb_res_7_hl()
{
	cpu_routine_res_n_ptr_hl(7);
}

void cpu_cb_res_7_a()
{
	cpu_routine_res_n_8(7, cpu_registers.a);
}

void cpu_cb_set_0_b()
{
	cpu_routine_set_n_8(0, cpu_registers.b);
}

void cpu_cb_set_0_c()
{
	cpu_routine_set_n_8(0, cpu_registers.c);
}

void cpu_cb_set_0_d()
{
	cpu_routine_set_n_8(0, cpu_registers.d);
}

void cpu_cb_set_0_e()
{
	cpu_routine_set_n_8(0, cpu_registers.e);
}

void cpu_cb_set_0_h()
{
	cpu_routine_set_n_8(0, cpu_registers.h);
}

void cpu_cb_set_0_l()
{
	cpu_routine_set_n_8(0, cpu_registers.l);
}

void cpu_cb_set_0_hl()
{
	cpu_routine_set_n_ptr_hl(0);
}

void cpu_cb_set_0_a()
{
	cpu_routine_set_n_8(0, cpu_registers.a);
}

void cpu_cb_set_1_b()
{
	cpu_routine_set_n_8(1, cpu_registers.b);
}

void cpu_cb_set_1_c()
{
	cpu_routine_set_n_8(1, cpu_registers.c);
}

void cpu_cb_set_1_d()
{
	cpu_routine_set_n_8(1, cpu_registers.d);
}

void cpu_cb_set_1_e()
{
	cpu_routine_set_n_8(1, cpu_registers.e);
}

void cpu_cb_set_1_h()
{
	cpu_routine_set_n_8(1, cpu_registers.h);
}

void cpu_cb_set_1_l()
{
	cpu_routine_set_n_8(1, cpu_registers.l);
}

void cpu_cb_set_1_hl()
{
	cpu_routine_set_n_ptr_hl(1);
}

void cpu_cb_set_1_a()
{
	cpu_routine_set_n_8(1, cpu_registers.a);
}

void cpu_cb_set_2_b()
{
	cpu_routine_set_n_8(2, cpu_registers.b);
}

void cpu_cb_set_2_c()
{
	cpu_routine_set_n_8(2, cpu_registers.c);
}

void cpu_cb_set_2_d()
{
	cpu_routine_set_n_8(2, cpu_registers.d);
}

void cpu_cb_set_2_e()
{
	cpu_routine_set_n_8(2, cpu_registers.e);
}

void cpu_cb_set_2_h()
{
	cpu_routine_set_n_8(2, cpu_registers.h);
}

void cpu_cb_set_2_l()
{
	cpu_routine_set_n_8(2, cpu_registers.l);
}

void cpu_cb_set_2_hl()
{
	cpu_routine_set_n_ptr_hl(2);
}

void cpu_cb_set_2_a()
{
	cpu_routine_set_n_8(2, cpu_registers.a);
}

void cpu_cb_set_3_b()
{
	cpu_routine_set_n_8(3, cpu_registers.b);
}

void cpu_cb_set_3_c()
{
	cpu_routine_set_n_8(3, cpu_registers.c);
}

void cpu_cb_set_3_d()
{
	cpu_routine_set_n_8(3, cpu_registers.d);
}

void cpu_cb_set_3_e()
{
	cpu_routine_set_n_8(3, cpu_registers.e);
}

void cpu_cb_set_3_h()
{
	cpu_routine_set_n_8(3, cpu_registers.h);
}

void cpu_cb_set_3_l()
{
	cpu_routine_set_n_8(3, cpu_registers.l);
}

void cpu_cb_set_3_hl()
{
	cpu_routine_set_n_ptr_hl(3);
}

void cpu_cb_set_3_a()
{
	cpu_routine_set_n_8(3, cpu_registers.a);
}

void cpu_cb_set_4_b()
{
	cpu_routine_set_n_8(4, cpu_registers.b);
}

void cpu_cb_set_4_c()
{
	cpu_routine_set_n_8(4, cpu_registers.c);
}

void cpu_cb_set_4_d()
{
	cpu_routine_set_n_8(4, cpu_registers.d);
}

void cpu_cb_set_4_e()
{
	cpu_routine_set_n_8(4, cpu_registers.e);
}

void cpu_cb_set_4_h()
{
	cpu_routine_set_n_8(4, cpu_registers.h);
}

void cpu_cb_set_4_l()
{
	cpu_routine_set_n_8(4, cpu_registers.l);
}

void cpu_cb_set_4_hl()
{
	cpu_routine_set_n_ptr_hl(4);
}

void cpu_cb_set_4_a()
{
	cpu_routine_set_n_8(4, cpu_registers.a);
}

void cpu_cb_set_5_b()
{
	cpu_routine_set_n_8(5, cpu_registers.b);
}

void cpu_cb_set_5_c()
{
	cpu_routine_set_n_8(5, cpu_registers.c);
}

void cpu_cb_set_5_d()
{
	cpu_routine_set_n_8(5, cpu_registers.d);
}

void cpu_cb_set_5_e()
{
	cpu_routine_set_n_8(5, cpu_registers.e);
}

void cpu_cb_set_5_h()
{
	cpu_routine_set_n_8(5, cpu_registers.h);
}

void cpu_cb_set_5_l()
{
	cpu_routine_set_n_8(5, cpu_registers.l);
}

void cpu_cb_set_5_hl()
{
	cpu_routine_set_n_ptr_hl(5);
}

void cpu_cb_set_5_a()
{
	cpu_routine_set_n_8(5, cpu_registers.a);
}

void cpu_cb_set_6_b()
{
	cpu_routine_set_n_8(6, cpu_registers.b);
}

void cpu_cb_set_6_c()
{
	cpu_routine_set_n_8(6, cpu_registers.c);
}

void cpu_cb_set_6_d()
{
	cpu_routine_set_n_8(6, cpu_registers.d);
}

void cpu_cb_set_6_e()
{
	cpu_routine_set_n_8(6, cpu_registers.e);
}

void cpu_cb_set_6_h()
{
	cpu_routine_set_n_8(6, cpu_registers.h);
}

void cpu_cb_set_6_l()
{
	cpu_routine_set_n_8(6, cpu_registers.l);
}

void cpu_cb_set_6_hl()
{
	cpu_routine_set_n_ptr_hl(6);
}

void cpu_cb_set_6_a()
{
	cpu_routine_set_n_8(6, cpu_registers.a);
}

void cpu_cb_set_7_b()
{
	cpu_routine_set_n_8(7, cpu_registers.b);
}

void cpu_cb_set_7_c()
{
	cpu_routine_set_n_8(7, cpu_registers.c);
}

void cpu_cb_set_7_d()
{
	cpu_routine_set_n_8(7, cpu_registers.d);
}

void cpu_cb_set_7_e()
{
	cpu_routine_set_n_8(7, cpu_registers.e);
}

void cpu_cb_set_7_h()
{
	cpu_routine_set_n_8(7, cpu_registers.h);
}

void cpu_cb_set_7_l()
{
	cpu_routine_set_n_8(7, cpu_registers.l);
}

void cpu_cb_set_7_hl()
{
	cpu_routine_set_n_ptr_hl(7);
}

void cpu_cb_set_7_a()
{
	cpu_routine_set_n_8(7, cpu_registers.a);
}




void cpu_state(state_archive& ar)
{
	ar(cpu_registers.af, cpu_registers.bc, cpu_registers.de, cpu_registers.hl, cpu_registers.sp);
	ar(cpu_registers.pc);
	ar.bounded(cpu_halt_count, uint8_t(3));
	ar(cpu_halt_bug);
	ar(cpu_crashed, cpu_pending_fetch_clocks, cpu_halt_decode_pending, cpu_dma_prefetch_pending, cpu_dma_prefetch_credit);
	ar(cpu_dma_prefetch_advance_pc, cpu_dma_retiring_prefetch, cpu_dma_prefetched, cpu_stop_operand, cpu_stop_irq_pending);
	if (ar.loading())
	{
		// These are host instruction diagnostics / a decoded handler, not
		// retained CPU state. The next fetch selects its own instruction.
		cpu_current_instruction_execute = nullptr;
		cpu_current_op_code = 0;
	}
}
