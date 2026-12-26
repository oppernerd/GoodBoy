#pragma once
#include "cart.h"
#include "mbc_common.h"

inline void mbc1_rom_banks(uint16_t& lower, uint16_t& upper)
{
    const uint8_t high_shift = cartridge_mbc1_multicart ? 4 : 5;
    const uint8_t low_mask = cartridge_mbc1_multicart ? 0x0F : 0x1F;
    const uint16_t high = mbc1_bank_high << high_shift;
    lower = rom_ram_mode_select ? high : 0;
    upper = high | (rom_bank_number & low_mask);
}

inline uint16_t mbc1_ram_bank(uint16_t ram_banks)
{
    return rom_ram_mode_select && !cartridge_mbc1_multicart
        ? mbc1_bank_high % ram_banks : 0;
}

template<void (*RefreshRom)(), void (*RefreshRam)(), void (*RefreshAll)()>
inline void mbc1_write(uint16_t addr, uint8_t value)
{
    if (addr <= 0x1FFF)
        mbc_set_mapping_latch<RefreshRam>(ram_enabled, (value & 0x0F) == 0x0A);
    else if (addr <= 0x3FFF)
    {
        const uint16_t bank = value & 0x1F;
        mbc_set_mapping_latch<RefreshRom>(rom_bank_number, bank ? bank : 1);
    }
    else if (addr <= 0x5FFF)
        mbc_set_mapping_latch<RefreshAll>(mbc1_bank_high, value & 0x03);
    else
        mbc_set_mapping_latch<RefreshAll>(rom_ram_mode_select, (value & 1) != 0);
}
