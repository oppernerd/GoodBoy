#include "stdio.h"
#include "serial.h"
#include "memory_bus.h"
#include "interrupts.h"

static bool serial_transfer_active = false;
static uint8_t serial_bits_shifted = 0;
static uint16_t serial_clock_counter = 0;

void serial_init()
{
    serial_transfer_active = false;
    serial_bits_shifted = 0;
    // Post-boot serial clock phase for DMG ABC/MGB.
    // Validated against Mooneye boot_sclk_align-dmgABCmgb.
    serial_clock_counter = 0x1CC;
}
void serial_on_sc_write(uint8_t value)
{
    memory[0xFF02] = value | 0x7E; // Unused bits 1..6 read back as 1 on DMG

    if ((value & 0x81) == 0x81) // Start + Internal Clock
    {
        serial_transfer_active = true;
        serial_bits_shifted = 0;

        // Keep Blargg test ROM console output working
        printf("%c", (char)memory[0xFF01]);
    }
    else if (!(value & 0x80))
    {
        serial_transfer_active = false;
    }
}

void serial_advance_clocks()
{
    // Serial clock runs continuously, even when idle.
    if (++serial_clock_counter != 512)
        return;

    serial_clock_counter = 0;

    if (!serial_transfer_active)
        return;

    // External clock mode waits for a link partner.
    if (!(memory[0xFF02] & 0x01))
        return;

    // Shift incoming bit into SB.
    memory[0xFF01] = (memory[0xFF01] << 1) | 0x01;

    if (++serial_bits_shifted == 8)
    {
        serial_transfer_active = false;

        memory[0xFF02] &= 0x7F;

        interrupt_raise_flag(INTERRUPT_FLAG_SERIAL);
    }
}