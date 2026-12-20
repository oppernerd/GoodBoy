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

// A partially elapsed fixed-length clock window. Moving its cursor never
// replays completed clocks. Samples at an already reached boundary do
// not issue an empty core advance. Only the owner chooses when to retain
// the remaining clocks or finish the window.
template<uint8_t Clocks>
class clock_window
{
    static_assert(Clocks > 0 && Clocks < 0xff, "Invalid clock window length");
    uint8_t elapsed;
public:
    static constexpr uint8_t length = Clocks;
    explicit clock_window(uint8_t completed = 0) : elapsed(completed)
    {
        assert(completed <= Clocks);
    }
    uint8_t remaining() const { return Clocks - elapsed; }
    void advance_to(uint8_t completed)
    {
        assert(completed >= elapsed && completed <= Clocks);
        if (completed != elapsed)
            core_advance_cpu_clocks(completed - elapsed);
        elapsed = completed;
    }
    void finish() { advance_to(Clocks); }
    template<typename Fire>
    void sample_at(uint8_t completed, Fire fire)
    {
        advance_to(completed);
        fire();
    }
};

// A value captured for an explicit clock-phase commit. The event
// cursor reads it without interpreting or changing the payload.
template<typename T>
struct clock_value_event
{
    uint8_t clock;
    T value;
    clock_phase phase = clock_phase::after_tick;
    static constexpr clock_value_event at(clock_position pos, T value)
    {
        return { pos.clock, value, pos.phase };
    }
};

// Read-only event stream, optionally positioned after an elapsed prefix.
// The event payload is still owned by the caller.
template<typename Event>
class clock_event_cursor
{
    const Event* events;
    uint8_t count, index = 0, prefix;
public:
    clock_event_cursor(const Event* events, uint8_t count, uint8_t prefix = 0)
        : events(events), count(count), prefix(prefix) {}
    clock_position position() const
    {
        return index < count
            ? clock_position{ events[index].clock, events[index].phase }.offset(prefix)
            : clock_position::end();
    }
    const Event& take()
    {
        assert(index < count);
        return events[index++];
    }
};

// Merge two sorted event streams on one timeline. At a shared position,
// consume one event from the first stream before one from the second.
// Further coincident events repeat in that order. This also preserves
// the core's bulk-advance boundaries between events.
template<typename First, typename FirstFire, typename Second, typename SecondFire>
inline void clock_execute_joined_events(uint8_t clocks, First& first, FirstFire first_fire,
    Second& second, SecondFire second_fire)
{
    clock_execute_events(clocks, [&]() {
        const auto a = first.position(), b = second.position();
        return a.key() <= b.key() ? a : b;
    }, [&](clock_position pos) {
        if (first.position() == pos)
            first_fire(first.take());
        if (second.position() == pos)
            second_fire(second.take());
    });
}

// Local-domain phase storage. The owning peripheral explicitly supplies
// the relevant clock edge; none of these helpers advances the CPU or
// assumes that a fetcher, shifter and free-running oscillator share a gate.

// A transition of two sampled levels, including a combinational clock
// mux transition. It does not imply a T-clock advance.
inline constexpr bool clock_falling_edge(bool previous, bool current)
{
    return previous && !current;
}

inline constexpr bool clock_rising_edge(bool previous, bool current)
{
    return !previous && current;
}

// Retained electrical levels or multi-bit signal banks. Unlike the
// pulse/data handoff primitives, a read never consumes the stored level.
template<typename T>
class clock_retained_latch
{
    T held;
public:
    explicit constexpr clock_retained_latch(T initial = T{}) : held(initial) {}
    T level() const { return held; }
    void sample(T value) { held = value; }
};

// Dynamic precharged data lines: an enabled low driver discharges its
// bit for the rest of the aperture. High observations cannot recharge
// it. Only a new precharge restores those lines; a final sample resolves
// the retained lows against the live input. No clock is implied.
template<typename T>
class clock_precharged_bus
{
    static constexpr T charged = T(~T{});
    clock_retained_latch<T> lines{ charged };
public:
    void precharge() { lines.sample(charged); }
    void observe(T value, T mask)
    {
        lines.sample(T(lines.level() & (value | T(~mask))));
    }
    T resolve(T value) const { return T(value & lines.level()); }
};

// Boolean specialization with edge observation. Sampling changes the
// pin only when the owner supplies the new level, not on a CPU advance.
class clock_level_latch : public clock_retained_latch<bool>
{
public:
    explicit constexpr clock_level_latch(bool initial = false)
        : clock_retained_latch<bool>(initial) {}
    bool sample_falling(bool value)
    {
        const bool falling = clock_falling_edge(level(), value);
        sample(value);
        return falling;
    }
};

// A level-sensitive transparent data latch. Opening immediately
// samples the input. Changes propagate while open; closing observes
// the last input only if the latch was open, then holds the output.
template<typename T>
class clock_transparent_latch
{
    clock_retained_latch<T> storage;
    bool transparent = false;
public:
    bool is_open() const { return transparent; }
    T level() const { return storage.level(); }
    void drive(T value)
    {
        if (transparent)
            storage.sample(value);
    }
    void open(T value)
    {
        transparent = true;
        drive(value);
    }
    T close(T value)
    {
        drive(value);
        transparent = false;
        return level();
    }
};

// Local clock edges, not elapsed-time scheduling. A length/one-shot
// counter disarms at zero; a periodic divider treats zero as a reload
// request. Keep the two terminal conditions explicit.
template<typename T>
inline bool clock_countdown_edge(T& count)
{
    return count != 0 && --count == 0;
}

template<typename T>
inline bool clock_period_edge(T& count)
{
    return count == 0 || clock_countdown_edge(count);
}

// Arithmetic of a fixed-width incrementing (possibly complemented-load)
// counter. The caller still supplies the gate, load precedence, clock
// polarity and sampling instant of the actual ripple circuit.
template<unsigned Bits>
struct clock_ripple_counter
{
    static_assert(Bits > 0 && Bits <= 16, "Invalid counter width");
    static constexpr uint32_t mask = (uint32_t(1) << Bits) - 1;

    static constexpr uint32_t complemented_load(uint32_t value)
    { return (~value) & mask; }
    static constexpr uint32_t next(uint32_t value)
    { return (value + 1) & mask; }
    static constexpr bool terminal(uint32_t value)
    { return value == mask; }
    // Number of supplied unit increments before the low Bits wrap.
    // Includes the terminal increment and accepts a wider divider value.
    static constexpr uint32_t clocks_until_wrap(uint32_t value)
    { return (mask + 1) - (value & mask); }
};

// A bank of independent one-shot delays, indexed by a circuit's signals.
// A zero delay cancels a slot. Rescheduling replaces its remaining delay;
// simultaneous expirations are observed together, in caller-defined order.
template<typename Event>
class clock_delayed_events
{
    static constexpr unsigned count = unsigned(Event::count);
    static_assert(count > 0 && count <= 32, "Invalid local event count");
    uint8_t delays[count] = {};
    // Idle domains need not scan empty slots on every oscillator edge.
    uint32_t armed = 0;

    static unsigned index(Event event)
    {
        const unsigned i = unsigned(event);
        assert(i < count);
        return i;
    }

public:
    struct due_events
    {
        uint32_t mask;
        bool operator[](Event event) const
        {
            return (mask & (uint32_t(1) << index(event))) != 0;
        }
    };

    void schedule(Event event, uint8_t delay)
    {
        const unsigned i = index(event);
        const uint32_t bit = uint32_t(1) << i;
        delays[i] = delay;
        if (delay) armed |= bit;
        else armed &= ~bit;
    }
    void cancel(Event event) { schedule(event, 0); }
    uint8_t remaining(Event event) const { return delays[index(event)]; }
    bool pending(Event event) const { return remaining(event) != 0; }

    // Consume exactly one supplied local clock edge. An event scheduled
    // after this call cannot expire until a subsequent edge.
    due_events advance()
    {
        due_events due = {};
        if (!armed) return due;
        for (unsigned i = 0; i < count; ++i)
            if (clock_countdown_edge(delays[i]))
                due.mask |= uint32_t(1) << i;
        armed &= ~due.mask;
        return due;
    }
};

// A sampled pulse can be overwritten, cancelled or consumed exactly once.
// A persistent electrical level is not a pulse; keep those signals separate.
class clock_pulse_latch
{
    bool held = false;
public:
    void sample(bool value = true) { held = value; }
    void clear() { sample(false); }
    bool pending() const { return held; }
    bool take()
    {
        const bool value = held;
        clear();
        return value;
    }
};

// Independent sampled pulses sharing a clock edge mask. Sampling one
// input does not affect the other channels; consuming a subset leaves
// unrelated pending requests armed.
class clock_pulse_bank
{
    uint8_t held = 0;
public:
    void sample(uint8_t mask, bool value)
    {
        held = (held & ~mask) | (value ? mask : 0);
    }
    void set(uint8_t mask) { held |= mask; }
    uint8_t pending() const { return held; }
    uint8_t take(uint8_t mask = 0xff)
    {
        const uint8_t value = held & mask;
        held &= ~mask;
        return value;
    }
};

// One-entry data latch, not a FIFO. A new capture replaces a pending
// payload. The receiving clock consumes it without changing the saved data.
template<typename T>
class clock_data_latch
{
    T data = {};
    bool held = false;
public:
    void capture(const T& value)
    {
        data = value;
        held = true;
    }
    bool pending() const { return held; }
    const T& peek() const { assert(held); return data; }
    bool take(T& value)
    {
        if (!held) return false;
        value = data;
        held = false;
        return true;
    }
};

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
