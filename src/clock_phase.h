#pragma once
#include <stdint.h>

// Ordered observation points within a single oscillator T-clock.
// These are scheduler boundaries, not additional hardware clocks or
// a claim that the hardware blocks run sequentially in this order.
enum class clock_phase : uint8_t
{
    before_tick,
    after_timer,
    after_ppu,
    after_apu,
    after_dma,
    after_serial,
    after_tick
};

struct clock_position
{
    uint8_t clock;
    clock_phase phase = clock_phase::after_tick;
    uint16_t key() const
    {
        return uint16_t(clock) * 8 + uint8_t(phase);
    }
};

// The caller owns the instruction/bus event context; callbacks are synchronous.
using clock_phase_action = void (*)(void*, clock_phase);
void core_advance_cpu_clock_phased(clock_phase_action action, void* context);

// Single shared peripheral tick, usable by the emulator and the test runners.
// DIV edges can clock the frame sequencer during the timer step; the APU's
// own channel/sample tick comes later, exactly as in the original loop.
template<typename Timer, typename Ppu, typename Apu, typename Dma,
    typename Serial, typename Link, typename Observe>
inline void clock_peripheral_tick(bool active, Timer timer, Ppu ppu,
    Apu apu, Dma dma, Serial serial, Link link, Observe observe)
{
    if (active) timer();
    observe(clock_phase::after_timer);
    if (active) ppu();
    observe(clock_phase::after_ppu);
    if (active) apu();
    observe(clock_phase::after_apu);
    if (active) dma();
    observe(clock_phase::after_dma);
    if (active) serial();
    observe(clock_phase::after_serial);
    if (active) link();
}
