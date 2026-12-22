#pragma once
#include "clock_phase.h"
#include "timer.h"
#include "ppu.h"
#include "apu_clock.h"
#include "dma.h"
#include "serial.h"
#include "link_bgb.h"

// Only use between existing CPU observation points. Ppu is the ordinary
// per-dot renderer (with optional test-frame capture); AfterTick may only
// account elapsed clocks, not observe or mutate peripheral state.
// A link event or live DMA can observe other peripherals; keep the
// original ordered T-clock pipeline at those boundaries. The serial latch must
// run at every DIV bit-7 falling edge even without an active transfer.
template<typename Ppu, typename AfterTick>
inline void clock_peripheral_window(bool active, uint8_t clocks, Ppu ppu, AfterTick after_tick)
{
    if (active &&
        serial_clock_quiet(timer_internal_sysclk, clocks) && dma_clock_idle() &&
        (!link_bgb_connected || link_bgb_try_advance_quiet_clocks(clocks)))
    {
        if (timer_try_advance_quiet_clocks(clocks))
        {
            // Settled LCD control pins need no per-dot work. Mode 2
            // still samples its OAM entries at the original local edges.
            // No LY edge, DMA read, register write or CPU observation can
            // occur inside this window; APU has no parser dependency.
            if (ppu_try_advance_quiet_clocks(clocks))
            {
                const unsigned prefix = apu_try_advance_quiet_clocks(clocks);
                for (unsigned i = 0; i < prefix; ++i)
                    after_tick();
                for (unsigned i = prefix; i < clocks; ++i)
                {
                    apu_clock_tick();
                    after_tick();
                }
                return;
            }
            for (unsigned i = 0; i < clocks; ++i)
            {
                ppu();
                apu_clock_tick();
                after_tick();
            }
            return;
        }
        for (unsigned i = 0; i < clocks; ++i)
        {
            timer_advance_clocks();
            ppu();
            apu_clock_tick();
            after_tick();
        }
        return;
    }
    for (unsigned i = 0; i < clocks; ++i)
    {
        clock_peripheral_tick(active, timer_advance_clocks, ppu,
            apu_clock_tick, dma_advance_clocks, serial_advance_clocks,
            []() { if (link_bgb_connected) link_bgb_tick(); },
            [](clock_phase) {});
        after_tick();
    }
}
