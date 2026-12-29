#pragma once
#include <stdint.h>

// Independent cartridge optical port, shared by Hudson cartridge devices.
// This is a digital input/LED model, not the CGB RP analog receiver.
// All functions (including external light changes and callbacks) are
// emulation-worker operations. Times use 8,388,608 Hz master periods.
using cartridge_ir_output_callback = void (*)(bool light, uint64_t master_ticks);
// Shared cartridge oscillator coordinate, including on physical DMG.
uint64_t cartridge_clock_master_ticks();
void cartridge_ir_attach();
void cartridge_ir_detach();
bool cartridge_ir_attached();
void cartridge_ir_bind_frame_clock(const uint32_t& frame_clock);
void cartridge_ir_frame_boundary(uint32_t frame_clocks);
void cartridge_ir_select(bool selected);
void cartridge_ir_set_input(bool light);
bool cartridge_ir_input();
void cartridge_ir_write_led(bool light);
bool cartridge_ir_led();
void cartridge_ir_set_output_callback(cartridge_ir_output_callback callback);
void cartridge_ir_set_sync_callback(void (*callback)());
