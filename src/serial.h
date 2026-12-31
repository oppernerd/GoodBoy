#pragma once
#include <stdint.h>

void serial_init();
void serial_reset_guest(); // reset hardware, retaining attached host device callbacks
void serial_advance_clocks();
// Free-running serial divider: even an idle or externally clocked port
// retains the toggled physical clock latch. Ordinary T-clock windows may
// omit serial evaluations only before the next divider wrap. DIV writes
// use serial_on_div_reset instead and must stay at their CPU aperture.
static constexpr unsigned serial_divider_bits = 8;
inline bool serial_clock_quiet(uint16_t divider, uint8_t clocks)
{
	constexpr unsigned period = 1u << serial_divider_bits;
	return unsigned(divider & (period - 1)) + clocks < period;
}
// CGB selects a shorter free-running period even when no byte is active.
extern unsigned serial_cgb_period;
inline bool serial_cgb_clock_quiet(uint16_t divider, uint8_t clocks)
{
	const unsigned period = serial_cgb_period;
	return unsigned(divider & (period - 1)) + clocks < period;
}
// An explicit divider reset can cause a serial edge without a T-clock.
void serial_on_div_reset(uint16_t previous);
// Read-only hint: 1..512 T-clocks to the next internal edge, or 0
// when no internally clocked transfer is active.
uint16_t serial_clocks_until_internal_edge();
void serial_on_sc_write(uint8_t value);

// Internal clock: exchange one bit with an optional attached endpoint.
// The callback receives the actual outgoing SB bit before SB is shifted.
// Return the incoming bit. nullptr restores the disconnected high input.
// Call and configure this on the emulation thread; do not reenter serial.
using serial_exchange_bit_callback = bool (*)(bool outgoing, void* context);
void serial_set_exchange_callback(serial_exchange_bit_callback callback,
	void* context = nullptr);

bool serial_host_device_attached(); // worker-owned callback attachment query

// External clock: one completed incoming bit. Returns false if the port
// isn't armed in external-clock mode; outgoing is untouched in that case.
// The optional outgoing bit is captured before the same shift.
bool serial_external_clock_pulse(bool incoming, bool* outgoing = nullptr);

// Keep the existing Blargg console output by default, but allow a test
// endpoint or a future link frontend to suppress it.
void serial_set_console_output(bool enabled);

// Optional host-only destination for standalone serial output. Install and
// remove on the emulation thread. nullptr retains headless console output.
// This does not attach a device or participate in the guest shift/IRQ path.
using serial_output_callback = void (*)(uint8_t byte, void* context);
void serial_set_output_callback(serial_output_callback callback, void* context = nullptr);

// Optional worker-owned diagnostic observer, called when a standalone serial
// byte is emitted (monitor or console). No byte or hardware state is exposed.
// Its owner installs/removes it across the attachment lifecycle.
using serial_console_observer = void (*)();
void serial_set_console_observer(serial_console_observer observer);

// Notify an endpoint of SC writes after the hardware state is updated.
// The endpoint may inspect the byte, but must not reenter serial hardware.
using serial_control_callback = void (*)(uint8_t control, uint8_t outgoing, void* context);
void serial_set_control_callback(serial_control_callback callback, void* context = nullptr);

// Snapshot the outgoing byte only when a fresh external-clock transfer is armed.
bool serial_get_external_byte(uint8_t* outgoing);
