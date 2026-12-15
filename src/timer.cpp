#include "timer.h"
#include "memory_bus.h"
#include "interrupts.h"
#include "apu.h"
#include <stdio.h>
#include "cpu.h"

static bool timer_interrupt_raised = false;

extern uint8_t cpu_halt_count;

const uint16_t timer_tac_edge_bits[4] = { 9, 3, 5, 7 };
gb_timer_registers* timer_registers = (gb_timer_registers*)(memory + 0xFF04);
uint16_t timer_internal_sysclk = 0;
uint8_t timer_interrupt_delay = 0;

static bool timer_reload_cycle = false;

static inline bool timer_get_input_signal(const uint16_t sysclk, const uint8_t tac)
{
	return (tac & 0x04) && ((sysclk >> timer_tac_edge_bits[tac & 0x03]) & 1);
}

void timer_init()
{
	timer_internal_sysclk = 0xABC8;
	timer_registers->timer_div = timer_internal_sysclk >> 8;
	timer_interrupt_raised = false;
	timer_registers->timer_tac = 0;
	timer_registers->timer_tima = 0;
	timer_registers->timer_tma = 0;

	timer_interrupt_delay = 0;
	timer_reload_cycle = false;
}

void timer_tick_tima()
{
	if (timer_interrupt_delay || timer_reload_cycle)
		return;

	if (++timer_registers->timer_tima == 0)
	{
		timer_interrupt_delay = 4;
		timer_interrupt_raised = false;
	}
}

void timer_check_clock_edges(const uint16_t prev_sysclk)
{
	// Expose the upper eight bits of the internal divider.
	timer_registers->timer_div = timer_internal_sysclk >> 8;

	// APU frame sequencer: falling edge of internal DIV bit 12.
	if ((prev_sysclk & 0x1000) && !(timer_internal_sysclk & 0x1000))
	{
		apu_counter_tick();
	}

	const uint8_t tac = timer_registers->timer_tac;
	if (timer_get_input_signal(prev_sysclk, tac) &&
		!timer_get_input_signal(timer_internal_sysclk, tac))
	{
		timer_tick_tima();
	}
}

static inline void timer_tick()
{
	// The reload flag remains set until the next timer T-cycle.
	timer_reload_cycle = false;

	// Process pending reload before advancing DIV so the overflow
	// cycle itself is not counted toward the four-cycle delay.
	if (timer_interrupt_delay > 0)
	{
		if (--timer_interrupt_delay == 0)
		{
			timer_registers->timer_tima =
				timer_registers->timer_tma;

			timer_reload_cycle = true;

			if (!timer_interrupt_raised)
			{
				interrupt_raise_flag(INTERRUPT_FLAG_TIMER);
			}

			timer_interrupt_raised = false;
		}
	}

	const uint16_t prev_sysclk = timer_internal_sysclk;
	timer_internal_sysclk++;
	timer_check_clock_edges(prev_sysclk);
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
	timer_internal_sysclk = 0;
	timer_check_clock_edges(prev_sysclk);
}

void timer_on_tima_write(const uint8_t value)
{
	// Writes during the reload cycle are ignored.
	if (timer_reload_cycle)
		return;

	// A write during the overflow delay cancels the pending reload/IRQ.
	timer_interrupt_delay = 0;
	timer_registers->timer_tima = value;
}

void timer_on_tma_write(const uint8_t value)
{
	timer_registers->timer_tma = value;

	// During reload, TIMA also receives the newly written TMA value.
	if (timer_reload_cycle)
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

	if (prev_signal && !curr_signal)
	{
		const bool overflow =
			timer_registers->timer_tima == 0xFF &&
			timer_interrupt_delay == 0 &&
			!timer_reload_cycle;

		timer_tick_tima();

		if (overflow)
		{
			// Required to pass Mooneye acceptance/timer/rapid_toggle.
			//
			// Deferring the interrupt request by 4 T-cycles causes
			// an additional DEC BC instruction to execute.
			// Expected BC: 0xFFD9
			// Actual BC without this handling: 0xFFD8
			//
			// Request the interrupt immediately, but retain the
			// normal 4 T-cycle TIMA reload delay.
			// timer_interrupt_raised prevents a duplicate IRQ.
			//
			// TODO: Verify exact TAC-induced overflow timing
			// against real DMG hardware before changing this.
			interrupt_raise_flag(INTERRUPT_FLAG_TIMER);
			timer_interrupt_raised = true;
		}
	}
}
