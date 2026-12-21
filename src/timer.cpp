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

static clock_level_latch timer_reload_cycle;
// NYDU/MOBA only need an M-clock sample when the sampled TIMA MSB
// differs from its input or the reload pulse is still active. Retain
// that condition until an input changes, rather than polling TIMA
// and both latches in each scheduler window.
static bool timer_reload_sample_pending = false;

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
	// Initialization can replace the divider at an arbitrary phase.
	apu_on_div12_transition();
	timer_registers->timer_div = timer_internal_sysclk >> 8;
	timer_previous_msb.sample(false);
	timer_registers->timer_tac = 0;
	timer_registers->timer_tima = 0;
	timer_registers->timer_tma = 0;

	timer_reload_cycle.sample(false);
	timer_reload_sample_pending = false;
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
			timer_reload_sample_pending = !timer_reload_sample_pending;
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

void timer_check_clock_edges(const uint16_t prev_sysclk)
{
	// Expose the upper eight bits of the internal divider.
	timer_registers->timer_div = timer_internal_sysclk >> 8;

	// Both polarities of DIV12 feed BARA; its own APU phase
	// determines when the new level is actually sampled.
	if ((prev_sysclk ^ timer_internal_sysclk) & 0x1000)
		apu_on_div12_transition();

	const uint8_t tac = timer_registers->timer_tac;
	timer_drive_input(timer_get_input_signal(prev_sysclk, tac),
		timer_get_input_signal(timer_internal_sysclk, tac));
}

static inline void timer_tick()
{
	// Sample the timer latches before the divider ripple at this
	// M-clock edge. Overflow on that edge is visible on the next one.
	if (timer_reload_sample_pending && (timer_internal_sysclk & 3) == 3)
		timer_sample_reload();

	const uint16_t prev_sysclk = timer_internal_sysclk;

	timer_internal_sysclk = clock_ripple_counter<16>::next(timer_internal_sysclk);

	// Neither DIV's upper byte nor any TAC falling edge can change
	// away from this boundary on an ordinary increment. DIV and TAC
	// register writes still drive the general input-edge path directly.
	if (timer_internal_sysclk & timer_fastest_divider::mask)
		return;

	timer_check_clock_edges(prev_sysclk);
}

bool timer_try_advance_quiet_clocks(uint8_t clocks)
{
    // Exclude DIV byte changes and the selected TAC falling edge. No
    // overflow, IF edge, serial toggle or APU DIV12 change can occur.
    if (unsigned(timer_internal_sysclk & 255) + clocks >= 256)
        return false;
    if (unsigned(timer_internal_sysclk & timer_fastest_divider::mask) + clocks > timer_fastest_divider::mask)
    {
        const uint8_t tac = timer_registers->timer_tac;
        if (tac & 4)
        {
            const unsigned mask = (1u << (timer_tac_edge_bits[tac & 3] + 1)) - 1;
            if (unsigned(timer_internal_sysclk & mask) + clocks > mask)
                return false;
        }
    }
    // NYDU/MOBA must be settled if any M-clock sampling edge is crossed.
    if (timer_reload_sample_pending && unsigned(timer_internal_sysclk & 3) + clocks > 3)
        return false;
    timer_internal_sysclk = uint16_t(timer_internal_sysclk + clocks);
    return true;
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
}