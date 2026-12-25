#pragma once
#include "cgb_clock.h"
#include "peripheral_clock.h"
#include "host_codegen.h"
#include "interrupts.h"

// Scalar reference path: new cross-domain quiet certificates are future
// work. Coincident edge order is provisional; CPU observations remain
// CPU-relative even when a dot boundary precedes the closing CPU edge.
template<typename Ppu, typename Observe>
inline uint8_t cgb_peripheral_tick(bool active, Ppu ppu, Observe observe)
{
    const bool cpu_enabled = active && cgb_clock.cpu_clock_enabled();
    const unsigned periods = cgb_clock.cpu_period();
    uint8_t dots = 0;
    for (unsigned i = 1; i < periods; ++i)
        if (cgb_clock.master_edge())
        {
            ++dots;
            if (active) { ppu(); apu_cgb_clock_tick(); if (cgb_vram_dma_running || cgb_vram_dma_pending_edge) cgb_vram_dma_dot(); }
            if (active && link_bgb_connected) link_bgb_tick();
        }

    const bool dot = cgb_clock.master_edge();
    dots += dot;
    if (cpu_enabled)
    {
        ++cgb_clock.cpu_edges;
        // Only CGB enters this path. The deadline uses CPU-domain edges,
        // not elapsed dot/master clocks or the resettable DIV counter.
        if (cgb_clock.cpu_edges == interrupt_cgb_ack_release_edge) [[unlikely]]
            interrupt_release_cgb_ack();
        timer_advance_clocks();
    }
    observe(clock_phase::after_timer);
    if (active && dot) ppu();
    observe(clock_phase::after_ppu);
    if (active && dot) apu_cgb_clock_tick();
    observe(clock_phase::after_apu);
    const bool overlapping_dma = dma_active && cgb_vram_dma_running;
    if (cpu_enabled) dma_advance_clocks();
    else if (active && cgb_clock.stage == cgb_speed_stage::settling)
        cgb_oam_dma_advance_stop_tail();
    if (active && dot && (cgb_vram_dma_running || cgb_vram_dma_pending_edge)) cgb_vram_dma_dot();
    if (overlapping_dma) cgb_vram_dma_finish_oam_overlap();
    observe(clock_phase::after_dma);
    if (cpu_enabled) serial_advance_clocks();
    observe(clock_phase::after_serial);
    if (active && dot && link_bgb_connected) link_bgb_tick();
    return dots;
}

template<typename Ppu, typename AfterDot>
GOODBOY_NOINLINE uint8_t cgb_peripheral_window(bool active, uint8_t clocks, Ppu ppu, AfterDot after_dot)
{
    unsigned dots = 0;
    for (unsigned i = 0; i < clocks; ++i)
    {
        const auto n = cgb_peripheral_tick(active, ppu, [](clock_phase){});
        dots += n;
        if (n) after_dot();
    }
    assert(dots <= 255);
    return uint8_t(dots);
}

// Dispatch only at existing CPU windows, not on each DMG peripheral edge.
// The DMG quiet window and the original phase ordering are unchanged.
template<typename Ppu, typename AfterDot>
inline uint8_t model_peripheral_window(bool active, uint8_t clocks, Ppu ppu, AfterDot after_dot)
{
    if (hardware_is_cgb()) [[unlikely]]
        return cgb_peripheral_window(active, clocks, ppu, after_dot);
    clock_peripheral_window(active, clocks, ppu, after_dot);
    return clocks;
}

template<typename Ppu, typename Observe>
inline uint8_t model_peripheral_tick(bool active, Ppu ppu, Observe observe)
{
    if (hardware_is_cgb()) [[unlikely]]
        return cgb_peripheral_tick(active, ppu, observe);
    clock_peripheral_tick(active, timer_advance_clocks, ppu, apu_clock_tick,
        dma_advance_clocks, serial_advance_clocks,
        [](){ if (link_bgb_connected) link_bgb_tick(); }, observe);
    return 1;
}
