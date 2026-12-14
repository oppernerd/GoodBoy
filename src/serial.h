#pragma once
#include <stdint.h>
void serial_init();
void serial_advance_clocks();
void serial_on_sc_write(uint8_t value);