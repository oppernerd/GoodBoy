#include "save_state.h"
#include "joypad.h"
#include "memory_bus.h"
#include "interrupts.h"
#include "cpu.h"
#include "cgb_clock.h"
#include "cart.h"
#include "sgb.h"

bool joy_button_a = false;
bool joy_button_b = false;
bool joy_button_select = false;
bool joy_button_start = false;
bool joy_dpad_right = false;
bool joy_dpad_left = false;
bool joy_dpad_up = false;
bool joy_dpad_down = false;

static std::array<uint8_t, 4> sgb_pads{};

void joypad_init()
{
	sgb_pads = {};
	if (hardware_is_sgb())
		sgb::reset(cartridge_header->sgb_flag == 3 && cartridge_header->old_licensee_code == 0x33);
	joy_button_a = false;
	joy_button_b = false;
	joy_button_select = false;
	joy_button_start = false;

	joy_dpad_right = false;
	joy_dpad_left = false;
	joy_dpad_up = false;
	joy_dpad_down = false;

	// The CGB compatibility boot exits with neither key group selected.
	// Native CGB and physical DMG exit with both groups selected.
	memory[JOYPAD_REGISTER_ADDRESS] = (hardware_is_cgb() && !cgb_clock.native_mode) ||
		current_hardware_model == hardware_model::sgb1 ? 0xFF : 0xCF;
	if (current_hardware_model == hardware_model::sgb1) sgb::write_joyp(0x30);
}

static void joypad_update_input()
{
	const uint8_t previous =
		memory[JOYPAD_REGISTER_ADDRESS];

	// Preserve selection bits.
	// Unused bits and input lines default to high.
	uint8_t current = (previous & 0x30) | 0xCF;

	if (hardware_is_sgb() && sgb::player() != 0)
	{
		const uint8_t buttons = sgb_pads[sgb::player()];
		if (!(current & 0x20)) current &= uint8_t(~(buttons & 15));
		if (!(current & 0x10)) current &= uint8_t(~(buttons >> 4));
	}
	else
	{
		// P15: Action buttons (active low).
		if (!CHECK_BIT(current, 5))
		{
			if (joy_button_start)
				CLEAR_BIT(current, 3);

			if (joy_button_select)
				CLEAR_BIT(current, 2);

			if (joy_button_b)
				CLEAR_BIT(current, 1);

			if (joy_button_a)
				CLEAR_BIT(current, 0);
		}

		// P14: Direction buttons (active low).
		if (!CHECK_BIT(current, 4))
		{
			if (joy_dpad_down)
				CLEAR_BIT(current, 3);

			if (joy_dpad_up)
				CLEAR_BIT(current, 2);

			if (joy_dpad_left)
				CLEAR_BIT(current, 1);

			if (joy_dpad_right)
				CLEAR_BIT(current, 0);
		}
	}

	memory[JOYPAD_REGISTER_ADDRESS] = current;

	// Request an interrupt on a falling edge
	// of any of the four input lines.
	if (previous & ~current & 0x0F)
	{
		cpu_wake_from_stop();
		interrupt_raise_flag(INTERRUPT_FLAG_JOYPAD);
	}
}

uint8_t joypad_read_input()
{
	const uint8_t value = memory[JOYPAD_REGISTER_ADDRESS];
	return hardware_is_sgb() ? sgb::read_joyp(value) : value;
}

void joypad_write_input(uint8_t flags)
{
	// Only P14 and P15 are writable.
	// Preserve the previous input lines for edge detection.
	memory[JOYPAD_REGISTER_ADDRESS] =
		(memory[JOYPAD_REGISTER_ADDRESS] & 0xCF) |
		(flags & 0x30);

	if (hardware_is_sgb()) sgb::write_joyp(flags);
	joypad_update_input();
}

static void joypad_set_button(bool& button, bool pressed)
{
	if (button == pressed)
		return;

	button = pressed;
	joypad_update_input();
}

void on_joypad_button_a(bool pressed)
{
	joypad_set_button(joy_button_a, pressed);
}

void on_joypad_button_b(bool pressed)
{
	joypad_set_button(joy_button_b, pressed);
}

void on_joypad_button_select(bool pressed)
{
	joypad_set_button(joy_button_select, pressed);
}

void on_joypad_button_start(bool pressed)
{
	joypad_set_button(joy_button_start, pressed);
}

void on_joypad_dpad_right(bool pressed)
{
	joypad_set_button(joy_dpad_right, pressed);
}

void on_joypad_dpad_left(bool pressed)
{
	joypad_set_button(joy_dpad_left, pressed);
}

void on_joypad_dpad_up(bool pressed)
{
	joypad_set_button(joy_dpad_up, pressed);
}

void on_joypad_dpad_down(bool pressed)
{
	joypad_set_button(joy_dpad_down, pressed);
}


void joypad_sgb_inputs(const std::array<uint8_t, 4>& players)
{
	sgb_pads = players;
	const uint8_t p = players[0];
	joy_button_a = (p & 1) != 0;
	joy_button_b = (p & 2) != 0;
	joy_button_select = (p & 4) != 0;
	joy_button_start = (p & 8) != 0;
	joy_dpad_right = (p & 16) != 0;
	joy_dpad_left = (p & 32) != 0;
	joy_dpad_up = (p & 64) != 0;
	joy_dpad_down = (p & 128) != 0;
	joypad_update_input();
}

void joypad_state(state_archive& ar)
{
	ar(joy_button_a, joy_button_b, joy_button_select, joy_button_start, joy_dpad_right);
	ar(joy_dpad_left, joy_dpad_up, joy_dpad_down);
	if (hardware_is_sgb()) ar(sgb_pads);
}
