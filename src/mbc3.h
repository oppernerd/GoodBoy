#pragma once
#include "cart.h"
#include "mbc_common.h"
#include "rtc.h"

// MBC3 and MBC30 share the cartridge type codes for RTC presence.
inline bool mbc3_has_rtc()
{
    const uint8_t type = cartridge_header->cartridge_type;
    return type == 0x0F || type == 0x10;
}

inline bool mbc3_rtc_selected()
{
    return mbc3_has_rtc() && ram_bank_number >= 0x08 && ram_bank_number <= 0x0C;
}

inline bool mbc3_ram_bank_valid(uint16_t ram_banks)
{
    if (ram_bank_number > (cartridge_mbc30 ? 0x07 : 0x03)) return false;
    // On RTC-equipped MBC30, unpopulated RAM selections are undriven.
    if (cartridge_mbc30 && mbc3_has_rtc() && ram_bank_number >= ram_banks) return false;
    return true;
}

template<void (*RefreshRom)(), void (*RefreshRam)()>
inline void mbc3_write(uint16_t addr, uint8_t value)
{
    if (addr <= 0x1FFF)
        mbc_set_mapping_latch<RefreshRam>(ram_enabled, (value & 0x0F) == 0x0A);
    else if (addr <= 0x3FFF)
    {
        const uint16_t bank = value & (cartridge_mbc30 ? 0xFF : 0x7F);
        mbc_set_mapping_latch<RefreshRom>(rom_bank_number, bank ? bank : 1);
    }
    else if (addr <= 0x5FFF)
    {
        // MBC30 decodes three RAM bits and the RTC-select bit.
        const uint8_t select = cartridge_mbc30
            ? value & (mbc3_has_rtc() ? 0x0F : 0x07) : value;
        mbc_set_mapping_latch<RefreshRam>(ram_bank_number, select);
    }
    else if (mbc3_has_rtc())
        rtc_latch(value);
}
