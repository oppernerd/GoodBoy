#pragma once
#include "mbc_common.h"

// MBC2 has 512 four-bit cells regardless of the header RAM size.
constexpr uint16_t mbc2_ram_size = 0x200;
constexpr uint16_t mbc2_ram_mask = mbc2_ram_size - 1;
constexpr uint8_t mbc2_force_high = 0xF0;

template<void (*RefreshRom)(), void (*RefreshRam)()>
inline void mbc2_write(uint16_t addr, uint8_t value)
{
    // A8 selects the register; writes to 4000-7FFF are ignored.
    if (addr > 0x3FFF) return;
    if (addr & 0x0100)
    {
        const uint16_t bank = value & 0x0F;
        mbc_set_mapping_latch<RefreshRom>(rom_bank_number, bank ? bank : 1);
    }
    else
        mbc_set_mapping_latch<RefreshRam>(ram_enabled, (value & 0x0F) == 0x0A);
}
