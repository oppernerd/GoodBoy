#include "stdio.h"
#include "serial.h"
#include "memory_bus.h"
#include "interrupts.h"
#include "timer.h"

static constexpr uint16_t serial_sb = 0xFF01;
static constexpr uint16_t serial_sc = 0xFF02;
static bool serial_transfer_active = false;
static uint8_t serial_bits_shifted = 0;
// DMG serial clock: toggle on every falling edge of internal DIV bit 7.
static bool serial_clock_high = true;
// Two-T-clock phase compensation for GoodBoy's CPU bus scheduler.
// Keep the same phase convention for normal DIV increments and DIV writes.
static constexpr uint16_t serial_div_phase = 2;

static serial_exchange_bit_callback serial_exchange = nullptr;
static void* serial_exchange_context = nullptr;
static bool serial_console_output = true;
static serial_control_callback serial_control = nullptr;
static void* serial_control_context = nullptr;

void serial_init()
{
    serial_transfer_active = false;
    serial_bits_shifted = 0;
    // Reconstruct the post-boot serial clock latch.
    serial_clock_high = true;
    serial_exchange = nullptr;
    serial_exchange_context = nullptr;
    serial_console_output = true;
    serial_control = nullptr;
    serial_control_context = nullptr;
}

void serial_set_exchange_callback(serial_exchange_bit_callback callback,
    void* context)
{
    serial_exchange = callback;
    serial_exchange_context = callback ? context : nullptr;
}

void serial_set_control_callback(serial_control_callback callback, void* context)
{
    serial_control = callback;
    serial_control_context = callback ? context : nullptr;
}

bool serial_get_external_byte(uint8_t* outgoing)
{
    if (!serial_transfer_active || (memory[serial_sc] & 1) || serial_bits_shifted != 0)
        return false;
    if (outgoing)
        *outgoing = memory[serial_sb];
    return true;
}

void serial_set_console_output(bool enabled)
{
    serial_console_output = enabled;
}

static void serial_shift_bit(bool incoming);

static void serial_internal_falling_edge()
{
    if (!serial_transfer_active || !(memory[serial_sc] & 0x01))
        return;

    const bool outgoing = (memory[serial_sb] & 0x80) != 0;
    // A disconnected receiver reads high, as in the original code.
    const bool incoming = serial_exchange ?
        serial_exchange(outgoing, serial_exchange_context) : true;

    serial_shift_bit(incoming);
}

void serial_on_sc_write(uint8_t value)
{
    // Reset the bit counter, then force the serial clock latch low.
    // If it was high, the falling edge sees the OLD SC/transfer state.
    // This can shift one bit of an active internal transfer before the
    // new SC value is stored. DIV itself continues running.
    serial_bits_shifted = 0;
    if (serial_clock_high)
    {
        serial_clock_high = false;
        serial_internal_falling_edge();
    }

    memory[serial_sc] = value | 0x7E;
    serial_transfer_active = (value & 0x80) != 0;

    // Preserve the existing debug convention: print the initially written
    // byte only for an internally clocked transfer, not for each bit.
    if (serial_transfer_active && (value & 0x01) && serial_console_output)
        printf("%c", (char)memory[serial_sb]);

    if (serial_control)
        serial_control(memory[serial_sc], memory[serial_sb], serial_control_context);
}

// Both clock modes share the same shift, completion and IRQ path.
static void serial_shift_bit(bool incoming)
{
    memory[serial_sb] = static_cast<uint8_t>(
        (memory[serial_sb] << 1) | (incoming ? 1 : 0));

    if (++serial_bits_shifted == 8)
    {
        serial_transfer_active = false;
        memory[serial_sc] &= 0x7F;
        interrupt_raise_flag(INTERRUPT_FLAG_SERIAL);
    }
}

bool serial_external_clock_pulse(bool incoming, bool* outgoing)
{
    if (!serial_transfer_active || (memory[serial_sc] & 0x01))
        return false;

    if (outgoing)
        *outgoing = (memory[serial_sb] & 0x80) != 0;

    serial_shift_bit(incoming);
    return true;
}

// Read-only scheduling hint; never changes the hardware divider.
uint16_t serial_clocks_until_internal_edge()
{
    if (!serial_transfer_active || !(memory[serial_sc] & 0x01))
        return 0;
    const uint16_t until_toggle = 256 - ((timer_internal_sysclk + serial_div_phase) & 0xFF);
    return until_toggle + (serial_clock_high ? 0 : 256);
}

static void serial_on_div_change(uint16_t previous, uint16_t current)
{
    // DIV writes (including STOP) can also produce this falling edge.
    previous += serial_div_phase;
    current += serial_div_phase;
    if (!(previous & 0x80) || (current & 0x80))
        return;

    serial_clock_high = !serial_clock_high;
    if (serial_clock_high)
        return;

    serial_internal_falling_edge();
}

void serial_advance_clocks()
{
    // Called after the timer's normal T-clock increment, as before.
    const uint16_t current = timer_internal_sysclk;
    serial_on_div_change(static_cast<uint16_t>(current - 1), current);
}

void serial_on_div_reset(uint16_t previous)
{
    // Handle a CPU DIV write immediately, not at the next ordinary T-clock.
    serial_on_div_change(previous, 0);
}
