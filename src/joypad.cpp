#include "joypad.h"
#include "memory_bus.h"
#include "interrupts.h"

bool joy_button_a = false;
bool joy_button_b = false;
bool joy_button_select = false;
bool joy_button_start = false;
bool joy_dpad_right = false;
bool joy_dpad_left = false;
bool joy_dpad_up = false;
bool joy_dpad_down = false;

void joypad_init()
{
    joy_button_a = false;
    joy_button_b = false;
    joy_button_select = false;
    joy_button_start = false;

    joy_dpad_right = false;
    joy_dpad_left = false;
    joy_dpad_up = false;
    joy_dpad_down = false;

    // DMG post-boot register state.
    memory[JOYPAD_REGISTER_ADDRESS] = 0xCF;
}

static void joypad_update_input()
{
    const uint8_t previous =
        memory[JOYPAD_REGISTER_ADDRESS];

    // Preserve selection bits.
    // Unused bits and input lines default to high.
    uint8_t current = (previous & 0x30) | 0xCF;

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

    memory[JOYPAD_REGISTER_ADDRESS] = current;

    // Request an interrupt on a falling edge
    // of any of the four input lines.
    if (previous & ~current & 0x0F)
    {
        interrupt_raise_flag(INTERRUPT_FLAG_JOYPAD);
    }
}

uint8_t joypad_read_input()
{
    return memory[JOYPAD_REGISTER_ADDRESS];
}

void joypad_write_input(uint8_t flags)
{
    // Only P14 and P15 are writable.
    // Preserve the previous input lines for edge detection.
    memory[JOYPAD_REGISTER_ADDRESS] =
        (memory[JOYPAD_REGISTER_ADDRESS] & 0xCF) |
        (flags & 0x30);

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