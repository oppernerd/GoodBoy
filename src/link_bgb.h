#pragma once
#include <stdint.h>

// Optional DMG TCP link endpoint. All calls belong on the emulation thread.
// Attach AFTER serial_init(); close BEFORE resetting the serial hardware.
// Numeric IPv4 endpoints only. No listener is opened by default.
bool link_bgb_connect(const char* ip, uint16_t port, unsigned timeout_ms = 10000);
bool link_bgb_listen(const char* ip, uint16_t port, unsigned timeout_ms = 10000);
bool link_bgb_open_from_environment(); // true also means intentionally disabled
void link_bgb_close();

// Tick once per emulated T-clock, after serial_advance_clocks().
extern bool link_bgb_connected;
void link_bgb_tick();
