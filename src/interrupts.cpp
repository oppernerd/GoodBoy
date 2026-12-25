#include <stdio.h>
#include "interrupts.h"
#include "clock_phase.h"
#include "memory_bus.h"
#include "emulator_core.h"
#include "cpu.h"
#include "cpu_routines.h"
#include "ppu.h"
#include "cgb_clock.h"

extern uint16_t timer_internal_sysclk;
extern uint8_t cpu_halt_count;
extern bool cpu_halt_bug;
extern void ppu_trace_cpu_event(const char* event);

bool interrupt_master_enable = false;
uint8_t interrupt_enable_ime_delay = 0;
bool interrupt_stat_signal = false;

// Active-low IF reset from the CPU's priority encoder, represented as
// an active-high mask. An edge during the reset pulse is discarded.
static clock_retained_latch<uint8_t> interrupt_ack_mask;

// The CGB timer and serial IF reset stays effective through the next two
// CPU edges after the common T20 release point. STAT/VBlank/joypad retain
// the common schedule. An exclusive CPU-edge deadline lets the CGB clock
// path retire this same retained latch before the following timer phase,
// without adding any checks to IF writes/raises or the DMG clock path.
static constexpr uint8_t cgb_ack_tail_sources =
    INTERRUPT_FLAG_TIMER | INTERRUPT_FLAG_SERIAL;
static constexpr uint8_t cgb_ack_tail_clocks = 2;
uint64_t interrupt_cgb_ack_release_edge = 0;

// dmg_cpu_b: lalu samples a rising STAT pin, regardless of the previous
// IF value. SM83: irq_latch_inst0..4 capture IF & IE during data_phase_n.
// Represent the active-low hardware inputs as an active-high mask.
static clock_transparent_latch<uint8_t> cpu_irq_request;

static inline uint8_t interrupt_request_pins()
{
    return interrupt_enabled_requests(memory[ADDR_IO_IE], memory[ADDR_IO_IF]);
}

static inline void interrupt_refresh_request_latch()
{
    // IF/IE change the input pins, not the clock opening the latch.
    // The closed latch retains its data, so it need not decode the pins.
    if (!cpu_irq_request.is_open())
        return;
    cpu_irq_request.drive(interrupt_request_pins());
}

// ACK is a retained reset level. Mask an IF write/request while the
// outgoing reset is asserted; releasing it never regenerates an edge.
static inline uint8_t interrupt_unacknowledged(uint8_t value)
{
    return value & ~interrupt_ack_mask.level();
}

void interrupt_reset_latches()
{
    cpu_irq_request = {};
    interrupt_cgb_ack_release_edge = 0;
    interrupt_ack_mask.sample(0);
    interrupt_stat_signal = false;
}

void interrupt_release_cgb_ack()
{
    interrupt_cgb_ack_release_edge = 0;
    interrupt_ack_mask.sample(0);
}

void interrupt_open_request_latch()
{
    cpu_irq_request.open(interrupt_request_pins());
}

uint8_t interrupt_close_request_latch()
{
    return cpu_irq_request.close(interrupt_request_pins());
}

void interrupt_enable_write(uint8_t value)
{
    memory[ADDR_IO_IE] = value;
    interrupt_refresh_request_latch();
}

void interrupt_flag_write(uint8_t value)
{
    memory[ADDR_IO_IF] = interrupt_unacknowledged(value);
    interrupt_refresh_request_latch();
}

void interrupt_raise_flag(uint8_t flag)
{
    memory[ADDR_IO_IF] |= interrupt_unacknowledged(flag);
    interrupt_refresh_request_latch();
}

void interrupt_drive_stat(bool level)
{
    // A held pin produces no new IF clock. This is independent of
    // the IF value and of an asserted CPU acknowledge.
    if (level == interrupt_stat_signal)
        return;
    interrupt_stat_signal = level;
    if (level)
        interrupt_raise_flag(INTERRUPT_FLAG_STAT);
}

// CPU-side interrupt-entry latches. The request input and vector
// selection are distinct from the outgoing IF reset line.
struct interrupt_entry_state
{
    clock_retained_latch<uint8_t> selected;

    static void open(void*)
    {
        interrupt_open_request_latch();
    }

    static void sample(void* context)
    {
        auto& state = *static_cast<interrupt_entry_state*>(context);
        const uint8_t request = interrupt_close_request_latch();
        state.selected.sample(request & -request);
    }

    static void assert_ack(void* context)
    {
        interrupt_ack_mask.sample(static_cast<interrupt_entry_state*>(context)->selected.level());
        memory[ADDR_IO_IF] = interrupt_unacknowledged(memory[ADDR_IO_IF]);
        interrupt_refresh_request_latch();
        ppu_trace_cpu_event("IRQ_ACK");
    }

    static void release_ack(void*)
    {
        if (hardware_is_cgb() && (interrupt_ack_mask.level() & cgb_ack_tail_sources))
        {
            // T21/T22, including their timer and serial phases, remain
            // covered. Release at the beginning of T23's CPU edge.
            interrupt_cgb_ack_release_edge =
                cgb_clock.cpu_edges + cgb_ack_tail_clocks + 1;
            return;
        }
        interrupt_ack_mask.sample(0);
    }

    uint16_t vector() const
    {
        for (uint8_t bit = 0; bit < 5; ++bit)
            if (selected.level() == (1 << bit))
                return 0x0040 + bit * 8;
        return 0;
    }
};

// Clock coordinates are relative to the beginning of the discarded fetch.
// M4/M5 stack writes and T18/T19/T20 latch/ACK phases retain the
// existing bus timing.
static constexpr uint8_t irq_push_high_cycle = 4;
static constexpr uint8_t irq_sample_clock = 18;
static constexpr uint8_t irq_assert_clock = 19;
static constexpr uint8_t irq_release_clock = 20;

static_assert(irq_sample_clock <= irq_assert_clock &&
    irq_assert_clock < irq_release_clock && irq_release_clock <= 20,
    "Invalid interrupt-entry phase order");

static void interrupt_entry_mcycle(uint8_t mcycle, uint8_t stack_value,
    bool stack_write, interrupt_entry_state& state)
{
    const cpu_cycle_event absolute[] = {
        { uint8_t(irq_sample_clock - 1), interrupt_entry_state::open, clock_phase::before_tick },
        { irq_sample_clock, interrupt_entry_state::sample },
        { irq_assert_clock, interrupt_entry_state::assert_ack, clock_phase::after_tick },
        { irq_release_clock, interrupt_entry_state::release_ack, clock_phase::after_tick }
    };
    cpu_cycle_event events[4];
    uint8_t count = 0;
    if (cgb_vram_dma_request && cgb_clock.double_speed) [[unlikely]]
        cpu_wait_vram_dma();
    const uint8_t start = (mcycle - 1) * 4;
    for (const auto& event : absolute)
    {
        // A clock exactly at the end of one cycle belongs to that
        // cycle, not also to the start of the next cycle.
        if (event.clock > start && event.clock <= start + 4)
            events[count++] = { static_cast<uint8_t>(event.clock - start), event.action, event.phase };
    }
    if (stack_write)
    {
        --cpu_registers.sp;
        if (count)
            cpu_write_mcycle_with_events(cpu_registers.sp, stack_value, events, count, &state);
        else
            cpu_write_mcycle(cpu_registers.sp, stack_value);
    }
    else if (count)
        cpu_idle_mcycle_with_events(events, count, &state);
    else
        core_advance_cpu_clocks(4);
}

void interrupt_jump_to(uint8_t entry_clocks_elapsed)
{
    interrupt_master_enable = false;
    if (cpu_halt_bug)
    {
        --cpu_registers.pc;
        cpu_halt_bug = false;
    }

    const uint8_t pchi = (cpu_registers.pc >> 8) & 0xFF;
    const uint8_t pclo = cpu_registers.pc & 0xFF;
    interrupt_entry_state state;
    ppu_trace_cpu_event("IRQ_START");

    // A normal-speed CGB interrupt that has acquired the CPU bus owns
    // the complete entry sequence. A later HBlank request remains
    // latched until the next instruction boundary, after both PC writes.
    // Retain the existing double-speed cycle grants.
    // M1: finish the discarded fetch, including any previously consumed tail.
    if (entry_clocks_elapsed == 0)
        ppu_oam_bus_conflict(cpu_registers.pc, ppu_oam_access::read_idu);
    if (entry_clocks_elapsed < 4)
        core_advance_cpu_clocks(4 - entry_clocks_elapsed);
    if (cgb_vram_dma_request && cgb_clock.double_speed) [[unlikely]]
        cpu_wait_vram_dma();

    // M2: internal IDU/stack activity, unchanged from the baseline.
    ppu_oam_bus_conflict(cpu_registers.pc + 1, ppu_oam_access::write);
    ppu_oam_bus_conflict(cpu_registers.sp, ppu_oam_access::write);
    // On the immediate CGB-B/C STOP handoff the second internal M-cycle
    // also overlaps clock selection; stack and acknowledge phases do not.
    if (entry_clocks_elapsed < 8)
        core_advance_cpu_clocks(4);

    // M3-M5: stack bus operations and internal latch transitions share
    // a single CPU phase schedule. Only the CGB timer/serial ACK can remain
    // asserted past the common release point; entry still consumes 20 clocks.
    for (uint8_t mcycle = 3; mcycle <= 5; ++mcycle)
    {
        const bool high = mcycle == irq_push_high_cycle;
        const bool low = mcycle == irq_push_high_cycle + 1;
        interrupt_entry_mcycle(mcycle, high ? pchi : pclo, high || low, state);
    }

    cpu_registers.pc = state.vector();
    ppu_trace_cpu_event("IRQ_END");
}

void interrupt_service_routine()
{
    // With IME clear, only an actually halted CPU can be affected by
    // pending requests here. Keep HALT's independent wake path live.
    if (cpu_halt_count == 2 || (!interrupt_master_enable && cpu_halt_count != 1))
        return;

    const uint8_t pending = interrupt_request_pins();

    if (pending == 0)
    {
        return;
    }

    // A pending interrupt wakes the CPU regardless of IME.
    if (cpu_halt_count == 1)
    {
        cpu_halt_count = 0;
    }

    if (!interrupt_master_enable)
    {
        return;
    }

    // Accept interrupt dispatch, but defer vector selection and
    // acknowledgement to the existing T18/T19 entry phases.
    interrupt_jump_to(0);
}
