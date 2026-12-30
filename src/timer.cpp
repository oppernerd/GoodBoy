#include "save_state.h"
#include "cgb_clock.h"
#include "cart.h"
#include "cgb_boot.h"
#include "timer.h"
#include "clock_phase.h"
#include "memory_bus.h"
#include "interrupts.h"
#include <stdio.h>
#include "cpu.h"
#include "serial.h"
#include "apu_clock.h"

static clock_level_latch timer_previous_msb;

extern uint8_t cpu_halt_count;

// Every selected divider tap is at or above bit 3. On consecutive
// oscillator ticks, the fastest possible falling edge is its wrap.
static constexpr unsigned timer_fastest_tap = 3;
using timer_fastest_divider = clock_ripple_counter<timer_fastest_tap + 1>;
const uint16_t timer_tac_edge_bits[4] = { 9, timer_fastest_tap, 5, 7 };
gb_timer_registers* timer_registers = (gb_timer_registers*)(memory + 0xFF04);
uint16_t timer_internal_sysclk = 0;
uint16_t timer_quiet_through = 0;

static clock_level_latch timer_reload_cycle;
// NYDU/MOBA only need an M-clock sample when the sampled TIMA MSB
// differs from its input or the reload pulse is still active. Retain
// that condition until an input changes, rather than polling TIMA
// and both latches in each scheduler window.
static bool timer_reload_sample_pending = false;

// All wake sources share the divider's binary phase. A pending
// NYDU/MOBA sample takes precedence (4T); otherwise the earliest
// event is the selected enabled TAC falling edge or a DIV byte wrap.
// Every shorter period divides the longer one. OR selects the last
// coordinate before the next event without a second running counter.
static inline void timer_rearm_deadline()
{
	static constexpr uint8_t masks[8] = { 255, 255, 255, 255, 255, 15, 63, 255 };
	const uint16_t mask = timer_reload_sample_pending ? 3 :
		masks[timer_registers->timer_tac & 7];
	timer_quiet_through = timer_internal_sysclk | mask;
}

static inline bool timer_get_input_signal(const uint16_t sysclk, const uint8_t tac)
{
	return (tac & 0x04) && ((sysclk >> timer_tac_edge_bits[tac & 0x03]) & 1);
}

void timer_init()
{
	// The two low bits encode the T-clock phase of the physical
	// 1 MHz divider clock. Start with the shared two-clock alignment
	// previously applied only to serial.
	timer_internal_sysclk = 0xABC8 | 2;
	if (current_hardware_model == hardware_model::dmg_0)
	{
		// Early boot firmware reaches the cartridge with DIV=$18.
		// Mooneye's six startup reads differ by 39 NOPs (156 T)
		// from the later DMG test; retain the shared two-T phase.
		timer_internal_sysclk = 0x182E;
	}
	else if (current_hardware_model == hardware_model::sgb1)
	{
		// Deterministic SGB divider handoff (Mooneye boot_div-S).
		// The real SNES handshake can vary the startup phase.
		timer_internal_sysclk = 0xD85E;
	}
	else if (hardware_is_cgb())
	{
		// Native CGB and CGB compatibility take different boot ROM paths.
		// Hardware-reference startup DIV/TIMA tests constrain each to a
		// four-T-clock interval; retain the shared two-clock alignment.
		timer_internal_sysclk = cgb_boot_divider(cgb_boot_profile_for(*cartridge_header), cgb_clock.native_mode, current_hardware_model);
	}
	// Initialization can replace the divider at an arbitrary phase.
	apu_on_div12_transition();
	timer_registers->timer_div = timer_internal_sysclk >> 8;
	timer_previous_msb.sample(false);
	timer_registers->timer_tac = 0;
	timer_registers->timer_tima = 0;
	timer_registers->timer_tma = 0;

	timer_reload_cycle.sample(false);
	timer_reload_sample_pending = false;
	timer_rearm_deadline();
}

void timer_tick_tima()
{
	if (!timer_reload_cycle.level())
	{
		const uint8_t next = clock_ripple_counter<8>::next(timer_registers->timer_tima);
		timer_registers->timer_tima = next;
		// With MOBA low, flipping TIMA's MSB flips the mismatch.
		// All other increments leave the retained condition unchanged.
		if ((next & 0x7F) == 0)
		{
			timer_reload_sample_pending = !timer_reload_sample_pending;
			timer_rearm_deadline();
		}
	}
}

// nydu samples the previous high bit; moba detects high-to-low
// and drives the reload gate and the timer interrupt together.
static inline void timer_sample_reload()
{
	// Do not gate this on TAC enable: a pending overflow has to
	// finish even after the timer is stopped.
	if (!timer_reload_sample_pending)
		return;
	const bool high = (timer_registers->timer_tima & 0x80) != 0;
	const bool reload = clock_falling_edge(timer_previous_msb.level(), high);
	timer_previous_msb.sample(high && !timer_reload_cycle.level());
	timer_reload_cycle.sample(reload);
	if (reload)
	{
		timer_registers->timer_tima = timer_registers->timer_tma;
		timer_previous_msb.sample(false);
		interrupt_raise_flag(INTERRUPT_FLAG_TIMER);
	}
	// Re-evaluate only after sampling: a reload may replace TIMA and
	// clearing MOBA may leave a new high input for NYDU to capture.
	timer_reload_sample_pending = timer_reload_cycle.level() ||
		timer_previous_msb.level() != bool(timer_registers->timer_tima & 0x80);
}

// DIV advances/resets and TAC writes drive the same gated clock input.
static inline void timer_drive_input(bool previous, bool current)
{
	if (clock_falling_edge(previous, current))
		timer_tick_tima();
}

void timer_check_clock_edges(const uint16_t prev_sysclk, bool natural = false)
{
	// Expose the upper eight bits of the internal divider.
	timer_registers->timer_div = timer_internal_sysclk >> 8;

	// Both polarities of DIV12 feed BARA; its own APU phase
	// determines when the new level is actually sampled.
	if ((prev_sysclk ^ timer_internal_sysclk) & cgb_clock.apu_div_mask())
		apu_on_div12_transition((prev_sysclk & cgb_clock.apu_div_mask()) != 0, natural);

	const uint8_t tac = timer_registers->timer_tac;
	timer_drive_input(timer_get_input_signal(prev_sysclk, tac),
		timer_get_input_signal(timer_internal_sysclk, tac));
}

static inline void timer_tick()
{
	const uint16_t prev_sysclk = timer_internal_sysclk;
	if (prev_sysclk != timer_quiet_through)
	{
		timer_internal_sysclk = clock_ripple_counter<16>::next(prev_sysclk);
		return;
	}

	// Sample NYDU/MOBA before the divider ripple, including coincidences
	// with a TAC edge. A new overflow is visible on the next M-clock.
	if (timer_reload_sample_pending)
		timer_sample_reload();

	timer_internal_sysclk = clock_ripple_counter<16>::next(prev_sysclk);

	if (!(timer_internal_sysclk & timer_fastest_divider::mask))
		timer_check_clock_edges(prev_sysclk, true);

	timer_rearm_deadline();
}

void timer_advance_clocks()
{
	// STOP halts the timer clock. HALT must not stop it.
	if (cpu_halt_count == 2)
		return;

	timer_tick();
}

void timer_on_div_write(const uint8_t _value)
{
	(void)_value;
	const uint16_t prev_sysclk = timer_internal_sysclk;
	// Reset the physical divider stages, not the oscillator phase.
	timer_internal_sysclk &= 3;
	timer_check_clock_edges(prev_sysclk);
	timer_rearm_deadline();
	serial_on_div_reset(prev_sysclk);
}

// CGB speed switching has a timer-local reset sampling aperture. The
// CGB04C hardware tests distinguish the slowest tap from the other three
// by one M-cycle. Model the observed edge, not extra oscillator clocks.
void timer_on_cgb_speed_switch_reset()
{
	const uint16_t prev_sysclk = timer_internal_sysclk;
	timer_internal_sysclk &= 3;
	timer_check_clock_edges(prev_sysclk);

	// Capture the old-speed APU tap across the observed two-T reset
	// aperture. This is a local input projection, not a change to DIV,
	// the CPU hold, or the timer/serial clock domains.
	const uint16_t apu_mask = cgb_clock.apu_div_mask();
	apu_on_cgb_speed_switch_div_reset((prev_sysclk | uint16_t(prev_sysclk + 2)) & apu_mask);


	// The ordinary reset already counted a previously high enabled tap.
	// Count only a rising boundary captured within the wider aperture.
	// These are effective T-clock sample offsets, not measured gate delays.
	const uint8_t tac = timer_registers->timer_tac;
	// CGB-E narrows the effective reset capture on divider bits 5
	// and 7 by one M-cycle. Its bit-3 capture is unchanged. The
	// AGE B/C and E hardware tables constrain these independently.
	const unsigned tap = tac & 3;
	const bool late_slow_tap = current_hardware_model == hardware_model::cgb_e &&
		tap >= 2;
	const uint16_t aperture = tap == 0 || late_slow_tap ? 4 : 8;
	const uint16_t sample = uint16_t(prev_sysclk + aperture);
	if (!timer_get_input_signal(prev_sysclk, tac) &&
		 timer_get_input_signal(sample, tac))
		timer_tick_tima();

	timer_rearm_deadline();
	serial_on_div_reset(prev_sysclk);
}

void timer_on_tima_write(const uint8_t value)
{
	// Writes during the reload cycle are ignored.
	if (timer_reload_cycle.level())
		return;

	// The TIMA load gate resets the sampled high-bit latch,
	// cancelling an overflow that has not reached the reload pulse.
	timer_previous_msb.sample(false);
	timer_registers->timer_tima = value;
	timer_reload_sample_pending = (value & 0x80) != 0;
	timer_rearm_deadline();
}

void timer_on_tma_write(const uint8_t value)
{
	timer_registers->timer_tma = value;

	// During reload, TIMA also receives the newly written TMA value.
	// MOBA already guarantees a pending sample, regardless of TMA.
	if (timer_reload_cycle.level())
		timer_registers->timer_tima = value;
}

void timer_on_tac_write(const uint8_t value)
{
	const bool prev_signal = timer_get_input_signal(
		timer_internal_sysclk,
		timer_registers->timer_tac
	);

	timer_registers->timer_tac = value & 0x07;

	const bool curr_signal = timer_get_input_signal(
		timer_internal_sysclk,
		timer_registers->timer_tac
	);

	timer_drive_input(prev_signal, curr_signal);
	timer_rearm_deadline();
}


void timer_state(state_archive& ar)
{
	ar(timer_previous_msb, timer_internal_sysclk, timer_reload_cycle);
	if (ar.loading())
	{
		timer_reload_sample_pending = timer_reload_cycle.level() ||
			timer_previous_msb.level() != bool(timer_registers->timer_tima & 0x80);
		timer_rearm_deadline();
	}
}
