#pragma once

#include <stdint.h>

const uint8_t INTERRUPT_FLAG_VBLANK = (1 << 0);
const uint8_t INTERRUPT_FLAG_STAT	= (1 << 1);
const uint8_t INTERRUPT_FLAG_TIMER	= (1 << 2);
const uint8_t INTERRUPT_FLAG_SERIAL = (1 << 3);
const uint8_t INTERRUPT_FLAG_JOYPAD = (1 << 4);

// Only the five real interrupt request pins participate in dispatch.
constexpr uint8_t INTERRUPT_REQUEST_MASK = 0x1F;
inline constexpr uint8_t interrupt_enabled_requests(uint8_t enabled, uint8_t flags)
{
    return enabled & flags & INTERRUPT_REQUEST_MASK;
}

const uint16_t INTERRUPT_HANDLER_V_BLANK = 0x0040;
const uint16_t INTERRUPT_HANDLER_LCD_STATUS = 0x0048;
const uint16_t INTERRUPT_HANDLER_TIMER = 0x0050;
const uint16_t INTERRUPT_HANDLER_SERIAL = 0x0058;
const uint16_t INTERRUPT_HANDLER_JOYPAD = 0x0060;

extern bool interrupt_master_enable;
extern uint8_t interrupt_enable_ime_delay;
extern bool interrupt_stat_signal;

void interrupt_enable_write(uint8_t value);
void interrupt_flag_write(uint8_t value);

// STAT clocks the IF flip-flop on a rising pin, independently of IF writes.
void interrupt_drive_stat(bool level);
void interrupt_reset_latches();

// Exclusive CPU-edge deadline for the CGB-only timer/serial ACK tail.
// Zero means disarmed. The CGB scheduler retires it before timer sampling.
extern uint64_t interrupt_cgb_ack_release_edge;
void interrupt_release_cgb_ack();

// The SM83 request latch is transparent during the low data phase and
// retains its captured input through the high data phase.
void interrupt_open_request_latch();
uint8_t interrupt_close_request_latch();

void interrupt_raise_flag(uint8_t flag);
void interrupt_jump_to(uint8_t fetch_clocks_elapsed);

// called by CPU
void interrupt_service_routine();