#pragma once
#include <stdint.h>
#include <assert.h>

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
    static constexpr clock_position end() { return { 0xFF }; }
    bool is_end() const { return clock == end().clock; }
    clock_position offset(uint8_t clocks) const
    {
        if (is_end()) return *this;
        assert(unsigned(clock) + clocks < end().clock);
        return { uint8_t(clock + clocks), phase };
    }
    bool at_boundary() const
    {
        return phase == clock_phase::before_tick || phase == clock_phase::after_tick;
    }
    // A coordinate names the T-clock containing the event (1-based),
    // or the completed-clock boundary (0-based) for after_tick.
    uint8_t clocks_before() const
    {
        return phase == clock_phase::after_tick ? clock : uint8_t(clock - 1);
    }
    uint16_t key() const
    {
        return uint16_t(clock) * 8 + uint8_t(phase);
    }
    bool operator==(clock_position other) const { return key() == other.key(); }
};

// The caller owns the instruction/bus event context; callbacks are synchronous.
using clock_phase_action = void (*)(void*, clock_phase);
void core_advance_cpu_clocks(uint8_t clocks);
void core_advance_cpu_clock_phased(clock_phase_action action, void* context);

// Execute sorted events on a shared clock timeline. Next returns end()
// when exhausted; Fire consumes the current event. Coincident events
// are consumed in caller-supplied order. Only the peripheral observation
// points are dispatched inside the phased tick; after_tick remains after
// the core's accounting. STOP still dispatches observations. Before/after-clock
// actions preserve bulk advances (and the original RTC/host boundaries).
// An interior observation splits exactly one peripheral tick, never adds one.
template<typename Next, typename Fire>
inline void clock_execute_events(uint8_t clocks, Next next, Fire fire)
{
    uint8_t elapsed = 0;
    while (true)
    {
        const clock_position pos = next();
        if (pos.is_end())
            break;

        assert(pos.clock <= clocks);
        assert(pos.phase <= clock_phase::after_tick);
        assert(pos.phase == clock_phase::after_tick || pos.clock != 0);
        const uint8_t boundary = pos.clocks_before();
        assert(boundary >= elapsed);
        if (boundary > elapsed)
            core_advance_cpu_clocks(boundary - elapsed);
        elapsed = boundary;

        if (pos.at_boundary())
        {
            fire(pos);
            continue;
        }

        // All interior events on this T-clock are dispatched together.
        struct tick_context
        {
            Next& next;
            Fire& fire;
            uint8_t clock;
        } ctx = { next, fire, pos.clock };

        core_advance_cpu_clock_phased([](void* opaque, clock_phase phase)
        {
            auto& c = *static_cast<tick_context*>(opaque);
            const clock_position p = { c.clock, phase };
            while (c.next() == p)
                c.fire(p);
        }, &ctx);
        ++elapsed;
    }

    if (elapsed < clocks)
        core_advance_cpu_clocks(clocks - elapsed);
}

// Common one-event path. Preserve the bulk advance and avoid the event
// loop for the usual completed-clock sample.
template<typename Fire>
inline void clock_execute_at(uint8_t clocks, clock_position pos, Fire fire)
{
    assert(!pos.is_end() && pos.clock <= clocks);
    if (pos.phase == clock_phase::after_tick)
    {
        if (pos.clock)
            core_advance_cpu_clocks(pos.clock);
        fire();
        if (pos.clock < clocks)
            core_advance_cpu_clocks(clocks - pos.clock);
        return;
    }
    clock_execute_events(clocks, [&]() { return pos; }, [&](clock_position) {
        fire();
        pos = clock_position::end();
    });
}

// Single shared peripheral tick, usable by the emulator and the test runners.
// The timer updates DIV first; the APU samples its own divider and
// clocks the length, envelope and sweep latches during its later step.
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
