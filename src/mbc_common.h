#pragma once
#include <stdint.h>

// Legacy latches shared by mutually exclusive cartridge controllers.
// Derived ROM/RAM windows remain in memory_bus.cpp.
extern uint16_t rom_bank_number;
extern uint8_t mbc1_bank_high;
extern uint16_t ram_bank_number;
extern bool ram_enabled;
extern bool rom_ram_mode_select;

template<void (*Refresh)(), typename T, typename U>
inline void mbc_set_mapping_latch(T& latch, U value)
{
    const T next = static_cast<T>(value);
    if (latch == next) return;
    latch = next;
    Refresh();
}
