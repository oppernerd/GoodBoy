#pragma once

#include <stdint.h>

struct gb_timer_registers
{
	uint8_t timer_div;
	uint8_t timer_tima;
	uint8_t timer_tma;
	uint8_t timer_tac;
};

extern gb_timer_registers* timer_registers;
extern uint16_t timer_internal_sysclk;
// Inclusive last quiet DIV coordinate; at most 255 clocks ahead.
// The live divider is still the sole timer timebase.
extern uint16_t timer_quiet_through;

void timer_init();
void timer_advance_clocks();
// Active oscillator only: advance iff all intermediate visible DIV,
// timer and request-latch samples are quiet. False leaves state untouched.
inline bool timer_try_advance_quiet_clocks(uint8_t clocks)
{
    // Bounded unsigned distance also handles the 16-bit DIV wrap.
    if (clocks > uint16_t(timer_quiet_through - timer_internal_sysclk))
        return false;
    timer_internal_sysclk = uint16_t(timer_internal_sysclk + clocks);
    return true;
}
void timer_on_div_write(const uint8_t _value);
// Only the CGB KEY1/STOP speed transition uses this reset path.
void timer_on_cgb_speed_switch_reset();
void timer_tick_tima();
void timer_on_tima_write(const uint8_t value);
void timer_on_tma_write(const uint8_t value);
void timer_on_tac_write(const uint8_t value);
