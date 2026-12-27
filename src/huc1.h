#pragma once
#include <stdint.h>
#include "mbc_common.h"
#include "cartridge_infrared.h"

// Directly observed HuC1 documentation describes an IR/SRAM switch,
// not an MBC3-style RAM-enable or HuC3-style read-only mode.
// Use the six ROM and two RAM address bits, independently; bank 0 is valid.
inline uint8_t huc1_rom_bank = 1;
inline uint8_t huc1_ram_bank = 0;
inline bool huc1_ir_selected = false;
constexpr uint8_t huc1_ir_window = 0xFE;

inline void huc1_reset()
{
    huc1_rom_bank = 1;
    huc1_ram_bank = 0;
    huc1_ir_selected = false;
    cartridge_ir_select(false);
}

template<void (*RefreshRom)(), void (*RefreshRam)()>
inline void huc1_write(uint16_t addr, uint8_t value)
{
    if (addr <= 0x1FFF)
    {
        const bool ir = (value & 0x0F) == 0x0E;
        if (huc1_ir_selected == ir) return;
        huc1_ir_selected = ir;
        cartridge_ir_select(ir);
        RefreshRam();
    }
    else if (addr <= 0x3FFF)
        mbc_set_mapping_latch<RefreshRom>(huc1_rom_bank, value & 0x3F);
    else if (addr <= 0x5FFF)
        mbc_set_mapping_latch<RefreshRam>(huc1_ram_bank, value & 3);
    // 6000-7FFF: no observed mapping effect.
}

inline uint8_t huc1_read_ir()
{
    return uint8_t(0xC0 | (cartridge_ir_input() ? 1 : 0));
}
inline void huc1_write_ir(uint8_t value)
{
    cartridge_ir_write_led((value & 1) != 0);
}
