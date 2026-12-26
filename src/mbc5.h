#pragma once
#include "cart.h"
#include "mbc_common.h"

// MBC5 rumble variants use bit 3 for motor control, not RAM banking.
inline bool mbc5_has_rumble()
{
    const uint8_t type = cartridge_header->cartridge_type;
    return type >= 0x1C && type <= 0x1E;
}

template<void (*RefreshRom)(), void (*RefreshRam)(), void (*RumbleSet)(bool)>
inline void mbc5_write(uint16_t addr, uint8_t value)
{
    if (addr <= 0x1FFF)
        mbc_set_mapping_latch<RefreshRam>(ram_enabled, (value & 0x0F) == 0x0A);
    else if (addr <= 0x2FFF)
        mbc_set_mapping_latch<RefreshRom>(rom_bank_number, (rom_bank_number & 0x100) | value);
    else if (addr <= 0x3FFF)
        mbc_set_mapping_latch<RefreshRom>(rom_bank_number, (rom_bank_number & 0xFF) | ((value & 1) << 8));
    else if (addr <= 0x5FFF)
    {
        const bool rumble = mbc5_has_rumble();
        if (rumble) RumbleSet((value & 0x08) != 0);
        mbc_set_mapping_latch<RefreshRam>(ram_bank_number, value & (rumble ? 0x07 : 0x0F));
    }
    // 6000-7FFF: ignored. ROM bank zero is valid.
}
