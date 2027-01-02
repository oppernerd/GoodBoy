#include "host_console.h"
#include "save_state.h"
#include "cgb_clock.h"
#include "stdio.h"
#include "serial.h"
#include "clock_phase.h"
#include "memory_bus.h"
#include "interrupts.h"
#include "timer.h"
#include "gb_mobile.h"

static constexpr uint16_t serial_sb = 0xFF01;
static constexpr uint16_t serial_sc = 0xFF02;
static bool serial_transfer_active = false;
// Remaining shifts in the current byte (8 when the counter is reset).
// This is the existing transfer count in countdown form, not a new
// oscillator or an additional clock. Completion disarms it at zero.
static constexpr uint8_t serial_byte_bits = 8;
static uint8_t serial_bits_remaining = serial_byte_bits;
// DMG serial clock: toggle on every falling edge of internal DIV bit 7.
using serial_divider = clock_ripple_counter<serial_divider_bits>;
static clock_level_latch serial_clock(true);
// Retain the selected divider period; it changes only on SC writes.
unsigned serial_cgb_period = 256;

static serial_exchange_bit_callback serial_exchange = nullptr;
static void* serial_exchange_context = nullptr;
static bool serial_console_output = true;
// Host destination survives guest reset just like the diagnostic observer.
static serial_output_callback serial_output = nullptr;
static void* serial_output_context = nullptr;
// Host-only observer deliberately survives serial_init so an unexpected
// callback reset while the adapter remains attached is still observable.
static serial_console_observer serial_console_watch = nullptr;
static serial_control_callback serial_control = nullptr;
static void* serial_control_context = nullptr;

void serial_reset_guest()
{
	serial_transfer_active = false;
	serial_cgb_period = cgb_clock.native_mode && (memory[serial_sc] & 2) ? 8 : 256;
	serial_bits_remaining = serial_byte_bits;
	// Reconstruct the post-boot serial clock latch.
	serial_clock.sample(true);
}

void serial_init()
{
	serial_reset_guest();
	// Physical attachment is host state, independent of the guest's
	// serial registers. Reinitialize its protocol and bind it before
	// returning; a guest reboot must not fall through to console I/O.
	// Ordinary cartridge replacement detaches first; an idle attachment
	// is retained only for a compatible native CGB boot.
	if (gb_mobile_attached()) { gb_mobile_reset_guest(); return; }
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

bool serial_host_device_attached() { return serial_exchange || serial_control; }

bool serial_get_external_byte(uint8_t* outgoing)
{
	if (!serial_transfer_active || (memory[serial_sc] & 1) || serial_bits_remaining != serial_byte_bits)
		return false;
	if (outgoing)
		*outgoing = memory[serial_sb];
	return true;
}

void serial_set_console_output(bool enabled)
{
	serial_console_output = enabled;
}

void serial_set_output_callback(serial_output_callback callback, void* context)
{
	serial_output = callback;
	serial_output_context = callback ? context : nullptr;
}

void serial_set_console_observer(serial_console_observer observer)
{
	serial_console_watch = observer;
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
	serial_bits_remaining = serial_byte_bits;
	if (serial_clock.sample_falling(false))
		serial_internal_falling_edge();

	memory[serial_sc] = value | (cgb_clock.native_mode ? 0x7C : 0x7E);
	serial_cgb_period = cgb_clock.native_mode && (value & 2) ? 8 : 256;
	serial_transfer_active = (value & 0x80) != 0;

	// Preserve the existing debug convention: emit the initially written
	// byte only for an internally clocked transfer, not for each bit.
	// The same endpoint suppression applies to both host destinations.
	if (serial_transfer_active && (value & 0x01) && serial_console_output &&
		(serial_output || host_console::stdout_available()))
	{
		if (serial_output) serial_output(memory[serial_sb], serial_output_context);
		else printf("%c", (char)memory[serial_sb]);
		if (serial_console_watch) serial_console_watch();
	}

	if (serial_control)
		serial_control(memory[serial_sc], memory[serial_sb], serial_control_context);
}

// Both clock modes share the same shift, completion and IRQ path.
static void serial_shift_bit(bool incoming)
{
	memory[serial_sb] = static_cast<uint8_t>(
		(memory[serial_sb] << 1) | (incoming ? 1 : 0));

	if (clock_countdown_edge(serial_bits_remaining))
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
	const unsigned period = serial_cgb_period;
	return period - (timer_internal_sysclk & (period - 1)) + (serial_clock.level() ? 0 : period);
}

static void serial_toggle_clock()
{
	if (serial_clock.sample_falling(!serial_clock.level()))
		serial_internal_falling_edge();
}

static void serial_on_div_change(uint16_t previous, uint16_t current)
{
	// DIV writes (including STOP) can also produce this falling edge.
	const unsigned tap = serial_cgb_period >> 1;
	if (clock_falling_edge(previous & tap, current & tap))
		serial_toggle_clock();
}

void serial_advance_clocks()
{
	// On an ordinary divider increment the bit-7 falling edge is
	// exactly the low-byte wrap. Preserve the free-running serial
	// latch even with no active transfer or with external clock selected.
	if (timer_internal_sysclk & (serial_cgb_period - 1))
		return;

	serial_toggle_clock();
}

void serial_on_div_reset(uint16_t previous)
{
	// Handle a CPU DIV write immediately, not at the next ordinary T-clock.
	serial_on_div_change(previous, timer_internal_sysclk);
}



void serial_state(state_archive& ar)
{
	ar(serial_transfer_active);
	ar.bounded(serial_bits_remaining, uint8_t(8));
	ar(serial_clock);
	if (ar.loading()) serial_cgb_period = cgb_clock.native_mode && (memory[serial_sc] & 2) ? 8 : 256;
}
