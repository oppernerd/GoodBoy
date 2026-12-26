#pragma once
#include "cgb_clock.h"
#include "peripheral_clock.h"
#include "host_codegen.h"
#include "interrupts.h"

// Scalar reference path for observation and cross-domain event boundaries.
// CPU observations remain
// CPU-relative even when a dot boundary precedes the closing CPU edge.
// KEY0 is locked before the guest starts. Compatibility mode cannot
// select double speed, request VRAM DMA, or select the fast serial tap.
// It still has CGB timer, ACK, PPU, APU, OAM DMA and link apertures.
template<bool Native = true, typename Ppu, typename Observe>
inline uint8_t cgb_peripheral_tick(bool active, Ppu ppu, Observe observe)
{
    const bool cpu_enabled = active && (!Native || cgb_clock.cpu_clock_enabled());
    const unsigned periods = Native ? cgb_clock.cpu_period() : 2;
    uint8_t dots = 0;
    bool dot;
    if constexpr (Native)
    {
        for (unsigned i = 1; i < periods; ++i)
            if (cgb_clock.master_edge())
            {
                ++dots;
                if (active) { ppu(); apu_cgb_clock_tick(); if (cgb_vram_dma_running || cgb_vram_dma_pending_edge) cgb_vram_dma_dot(); }
                if (active && link_bgb_connected) link_bgb_tick();
            }
        dot = cgb_clock.master_edge();
        dots += dot;
    }
    else
    {
        // Reset establishes phase zero; only KEY1 speed transitions
        // could create an odd master phase, and KEY1 is locked here.
        assert(!cgb_clock.native_mode && !cgb_clock.double_speed &&
            cgb_clock.dot_phase == 0 && !cgb_clock.cpu_held());
        cgb_clock.master_ticks += 2;
        ++cgb_clock.dot_edges;
        dots = 1;
        dot = true;
    }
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
    if (active && dot)
    {
        if (periods == 1) apu_cgb_double_clock_tick();
        else apu_cgb_clock_tick();
    }
    observe(clock_phase::after_apu);
    if constexpr (Native)
    {
        const bool overlapping_dma = dma_active && cgb_vram_dma_running;
        if (cpu_enabled) dma_advance_clocks();
        else if (active && cgb_clock.stage == cgb_speed_stage::settling)
            cgb_oam_dma_advance_stop_tail();
        if (active && dot && (cgb_vram_dma_running || cgb_vram_dma_pending_edge)) cgb_vram_dma_dot();
        if (overlapping_dma) cgb_vram_dma_finish_oam_overlap();
    }
    else if (cpu_enabled) dma_advance_clocks();
    observe(clock_phase::after_dma);
    if (cpu_enabled)
    {
        if constexpr (Native) serial_advance_clocks();
        else if (!(timer_internal_sysclk & ((1u << serial_divider_bits) - 1)))
            serial_advance_clocks();
    }
    observe(clock_phase::after_serial);
    if (active && dot && link_bgb_connected) link_bgb_tick();
    return dots;
}

// The whole CPU-domain interval must have no observable edge. Timer and
// serial share DIV but fast serial uses a shorter period. Exclude live DMA
// and pending edges, ACK release, STOP/speed transitions and active transports.
template<bool Native = true>
inline bool cgb_cpu_window_quiet(bool active, uint8_t clocks)
{
    if (!active || clocks < 2 || (Native && cgb_clock.stage != cgb_speed_stage::running))
        return false;
    // These are pure reads of independent wake sources. Evaluate their
    // disjunction once instead of a chain of almost-always-false branches.
    if (static_cast<unsigned>(link_bgb_connected) |
        static_cast<unsigned>(interrupt_cgb_ack_release_edge != 0) |
        static_cast<unsigned>(Native && cgb_vram_dma_running) |
        static_cast<unsigned>(Native && cgb_vram_dma_pending_edge) |
        static_cast<unsigned>(!dma_clock_idle()))
        return false;

    // Both endpoints are the current DIV with a low-bit mask set
    // (timer_rearm_deadline and the power-of-two serial divider).
    // Their intersection is the earlier inclusive quiet endpoint.
    const uint16_t div = timer_internal_sysclk;
    const unsigned period = Native ? serial_cgb_period : (1u << serial_divider_bits);
    const uint16_t through = timer_quiet_through & (div | (period - 1));
    return clocks <= uint16_t(through - div);
}

// Independent dot-domain work can be compressed only under its own
// certificate. A live dot receives its original master, CPU and DIV
// coordinates, including when a normal-speed dot precedes the CPU edge.
// Newly asserted HDMA pins still retire at that very dot. The CPU must
// subsequently acknowledge a request before any transfer can observe APU.
// The two isolated local domains can therefore advance quiet prefixes
// independently; after_dot may only account time, never inspect guest state.
// An aligned window ends on a dot edge. Advance the coordinates
// monotonically, retaining each live dot's original CPU and DIV phase.
// The non-aligned window below retains the general coordinate calculation.
template<bool DoubleSpeed, bool Native = true, typename Ppu, typename AfterDot>
inline uint8_t cgb_advance_aligned_quiet_window(uint8_t dots, Ppu ppu, AfterDot after_dot)
{
    constexpr unsigned cpu_per_dot = DoubleSpeed ? 2 : 1;
    bool ppu_quiet = ppu_try_advance_cgb_quiet_clocks(dots);
    if (!ppu_quiet)
    {
        if constexpr (Native)
            ppu_quiet = ppu_try_advance_native_fused_drawing(dots);
        else
            ppu_quiet = ppu_try_advance_compat_fused_drawing(dots);
    }
    // Successful native PPU admission excludes the x=159 HDMA edge.
    // CPU admission also excludes an outstanding edge or running DMA.
    // Neither APU nor accounting can assert a new raster request.
    if constexpr (Native)
        if (ppu_quiet)
            assert(!cgb_vram_dma_pending_edge && !cgb_vram_dma_running);
    const unsigned apu_prefix = [&] {
        if constexpr (DoubleSpeed) return apu_cgb_double_quiet_prefix(dots);
        else return apu_try_advance_quiet_clocks<true>(dots);
    }();
    auto advance = [](unsigned n) {
        cgb_clock.master_ticks += 2 * n;
        cgb_clock.cpu_edges += cpu_per_dot * n;
        cgb_clock.dot_edges += n;
        timer_internal_sysclk = uint16_t(timer_internal_sysclk + cpu_per_dot * n);
    };
    unsigned i = 0;
    if (ppu_quiet)
    {
        for (; i < apu_prefix; ++i) after_dot();
        advance(apu_prefix);
        if constexpr (Native)
        {
            // All PPU dots have already retired without crossing a DMA
            // request aperture. Only the live APU suffix still needs
            // per-dot work. Preserve its original absolute coordinates.
            assert(!cgb_vram_dma_pending_edge && !cgb_vram_dma_running);
            for (; i < dots; ++i)
            {
                advance(1);
                if constexpr (DoubleSpeed) apu_cgb_double_clock_tick();
                else apu_cgb_clock_tick();
                assert(!cgb_vram_dma_pending_edge && !cgb_vram_dma_running);
                after_dot();
            }
            return dots;
        }
    }
    for (; i < dots; ++i)
    {
        advance(1);
        if (!ppu_quiet) ppu();
        if (i >= apu_prefix)
        {
            if constexpr (DoubleSpeed) apu_cgb_double_clock_tick();
            else apu_cgb_clock_tick();
        }
        if constexpr (Native)
            if (cgb_vram_dma_pending_edge) cgb_vram_dma_dot();
        after_dot();
    }
    return dots;
}

template<typename Ppu, typename AfterDot>
GOODBOY_NOINLINE uint8_t cgb_advance_unaligned_quiet_window(uint8_t clocks, Ppu ppu, AfterDot after_dot)
{
    const unsigned cpu_shift = cgb_clock.double_speed ? 0 : 1;
    const unsigned phase = cgb_clock.dot_phase;
    const unsigned master_count = unsigned(clocks) << cpu_shift;
    const unsigned dots = (phase + master_count) / 2;
    const auto master = cgb_clock.master_ticks;
    const auto cpu = cgb_clock.cpu_edges;
    const auto dot = cgb_clock.dot_edges;
    const auto divider = timer_internal_sysclk;
    bool ppu_quiet = ppu_try_advance_cgb_quiet_clocks(uint8_t(dots));
    const unsigned apu_prefix = cpu_shift ? apu_try_advance_quiet_clocks<true>(uint8_t(dots))
        : apu_cgb_double_quiet_prefix(uint8_t(dots));
    unsigned i = 0;
    if (ppu_quiet)
        for (; i < apu_prefix; ++i) after_dot();
    for (; i < dots; ++i)
    {
        const unsigned offset = 2 * (i + 1) - phase;
        const unsigned cpu_offset = offset >> cpu_shift;
        cgb_clock.master_ticks = master + offset;
        cgb_clock.dot_phase = 0;
        cgb_clock.dot_edges = dot + i + 1;
        cgb_clock.cpu_edges = cpu + cpu_offset;
        timer_internal_sysclk = uint16_t(divider + cpu_offset);
        if (!ppu_quiet) ppu();
        if (i >= apu_prefix)
        {
            if (cpu_shift) apu_cgb_clock_tick();
            else apu_cgb_double_clock_tick();
        }
        if (cgb_vram_dma_pending_edge) cgb_vram_dma_dot();
        after_dot();
    }
    cgb_clock.master_ticks = master + master_count;
    cgb_clock.dot_phase = uint8_t((phase + master_count) & 1);
    cgb_clock.dot_edges = dot + dots;
    cgb_clock.cpu_edges = cpu + clocks;
    timer_internal_sysclk = uint16_t(divider + clocks);
    return uint8_t(dots);
}

template<bool Native = true, typename Ppu, typename AfterDot>
inline uint8_t cgb_advance_quiet_window(uint8_t clocks, Ppu ppu, AfterDot after_dot)
{
    if constexpr (!Native)
    {
        assert(!cgb_clock.native_mode && !cgb_clock.double_speed &&
            cgb_clock.dot_phase == 0 && !cgb_clock.cpu_held());
        return cgb_advance_aligned_quiet_window<false, false>(clocks, ppu, after_dot);
    }
    else
    {
        if (cgb_clock.dot_phase == 0) [[likely]]
        {
            if (!cgb_clock.double_speed)
                return cgb_advance_aligned_quiet_window<false>(clocks, ppu, after_dot);
            if ((clocks & 1) == 0)
                return cgb_advance_aligned_quiet_window<true>(clocks / 2, ppu, after_dot);
        }
        return cgb_advance_unaligned_quiet_window(clocks, ppu, after_dot);
    }
}

template<bool Native = true, typename Ppu, typename AfterDot>
inline uint8_t cgb_peripheral_window_body(bool active, uint8_t clocks, Ppu ppu, AfterDot after_dot)
{
    if (cgb_cpu_window_quiet<Native>(active, clocks))
        return cgb_advance_quiet_window<Native>(clocks, ppu, after_dot);
    unsigned dots = 0;
    for (unsigned i = 0; i < clocks; ++i)
    {
        const auto n = cgb_peripheral_tick<Native>(active, ppu, [](clock_phase){});
        dots += n;
        if (n) after_dot();
    }
    assert(dots <= 255);
    return uint8_t(dots);
}

template<typename Ppu, typename AfterDot>
GOODBOY_NOINLINE uint8_t cgb_peripheral_window(bool active, uint8_t clocks, Ppu ppu, AfterDot after_dot)
{
    return cgb_clock.native_mode ? cgb_peripheral_window_body<true>(active, clocks, ppu, after_dot)
        : cgb_peripheral_window_body<false>(active, clocks, ppu, after_dot);
}

// Retire accounting at exactly the old completed-window boundary.
// Separating the DMG dispatcher lets the caller tail-call this entry.
template<typename Ppu, typename Account>
GOODBOY_NOINLINE void cgb_peripheral_window_accounted(bool active, uint8_t clocks, Ppu ppu, Account account)
{
    if (cgb_clock.native_mode)
        account(cgb_peripheral_window_body<true>(active, clocks, ppu, []() {}), active);
    else
        account(cgb_peripheral_window_body<false>(active, clocks, ppu, []() {}), active);
}

template<typename Ppu, typename Observe, typename Account>
GOODBOY_NOINLINE void cgb_peripheral_tick_accounted(bool active, Ppu ppu, Observe observe, Account account)
{
    if (cgb_clock.native_mode)
        account(cgb_peripheral_tick<true>(active, ppu, observe), active);
    else
        account(cgb_peripheral_tick<false>(active, ppu, observe), active);
}

template<typename Ppu, typename Account, typename CompatPpu>
GOODBOY_NOINLINE void cgb_peripheral_window_accounted(bool active, uint8_t clocks, Ppu ppu, Account account, CompatPpu compat_ppu)
{
    if (cgb_clock.native_mode)
        account(cgb_peripheral_window_body<true>(active, clocks, ppu, []() {}), active);
    else
        account(cgb_peripheral_window_body<false>(active, clocks, compat_ppu, []() {}), active);
}

template<typename Ppu, typename Observe, typename Account, typename CompatPpu>
GOODBOY_NOINLINE void cgb_peripheral_tick_accounted(bool active, Ppu ppu, Observe observe, Account account, CompatPpu compat_ppu)
{
    if (cgb_clock.native_mode)
        account(cgb_peripheral_tick<true>(active, ppu, observe), active);
    else
        account(cgb_peripheral_tick<false>(active, compat_ppu, observe), active);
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
        return cgb_clock.native_mode ? cgb_peripheral_tick<true>(active, ppu, observe)
            : cgb_peripheral_tick<false>(active, ppu, observe);
    clock_peripheral_tick(active, timer_advance_clocks, ppu, apu_clock_tick,
        dma_advance_clocks, serial_advance_clocks,
        [](){ if (link_bgb_connected) link_bgb_tick(); }, observe);
    return 1;
}
