#pragma once

#include "cart.h"
#include "hardware_model.h"

// CGB-C boot handoff, with no boot animation or held joypad buttons.
// This describes the cartridge-dependent portion of the firmware's
// execution time, not an adjustment to the running hardware clock.
// Header checksums and palette-selection metadata are indexed in the
// order searched by the original CGB firmware.
struct cgb_boot_profile
{
    uint8_t title_checksum = 0;
    uint8_t palette_index = 28;
    uint8_t palette_flags = 3;
    int pre_lcd_clocks = 0;

    constexpr bool restore_logo_map() const
    {
        return title_checksum == 0x43 || title_checksum == 0x58;
    }

    constexpr int compatibility_tail_clocks() const
    {
        // Palette pointer calculation: one 32T iteration per palette
        // triplet. Reconstructing the logo adds 1000T (taken CALL plus
        // its body). The callee leaves C=12, replacing the caller's
        // two-byte loop counter. The remaining 11 comparisons cost
        // 10 or 11 additional 40T iterations relative to no match.
        const int logo_clocks = title_checksum == 0x58 ? 1400 :
                               title_checksum == 0x43 ? 1440 : 0;
        return 32 * (int(palette_index) - 28) + logo_clocks;
    }

    constexpr int compatibility_vblank_dot() const
    {
        // Native CGB-C handoff is 164 dots into VBlank. On the default
        // compatibility path, the final mode/palette tail adds 2020T.
        // The 68 unpressed-key scans each add 320T: modulo the 24T
        // VBlank polling period, the successful BIT completes 8T
        // earlier (20 -> 12). 70224T per frame is divisible by 24.
        return 164 + 2020 - 8 + compatibility_tail_clocks();
    }
};

inline cgb_boot_profile cgb_boot_profile_for(const cart_header_struct& header)
{
    static constexpr uint8_t checksums[] = {
        0x00,0x88,0x16,0x36,0xD1,0xDB,0xF2,0x3C,0x8C,0x92,0x3D,0x5C,0x58,0xC9,0x3E,0x70,
        0x1D,0x59,0x69,0x19,0x35,0xA8,0x14,0xAA,0x75,0x95,0x99,0x34,0x6F,0x15,0xFF,0x97,
        0x4B,0x90,0x17,0x10,0x39,0xF7,0xF6,0xA2,0x49,0x4E,0x43,0x68,0xE0,0x8B,0xF0,0xCE,
        0x0C,0x29,0xE8,0xB7,0x86,0x9A,0x52,0x01,0x9D,0x71,0x9C,0xBD,0x5D,0x6D,0x67,0x3F,
        0x6B,0xB3,0x46,0x28,0xA5,0xC6,0xD3,0x27,0x61,0x18,0x66,0x6A,0xBF,0x0D,0xF4
    };
    static constexpr char fourth_letters[] = "BEFAARBEKEK R-URAR INAILICE R";
    static constexpr uint8_t descriptors[] = {
        0x7C,0x08,0x12,0xA3,0xA2,0x07,0x87,0x4B,0x20,0x12,0x65,0xA8,0x16,0xA9,0x86,0xB1,
        0x68,0xA0,0x87,0x66,0x12,0xA1,0x30,0x3C,0x12,0x85,0x12,0x64,0x1B,0x07,0x06,0x6F,
        0x6E,0x6E,0xAE,0xAF,0x6F,0xB2,0xAF,0xB2,0xA8,0xAB,0x6F,0xAF,0x86,0xAE,0xA2,0xA2,
        0x12,0xAF,0x13,0x12,0xA1,0x6E,0xAF,0xAF,0xAD,0x06,0x4C,0x6E,0xAF,0xAF,0x12,0x7C,
        0xAC,0xA8,0x6A,0x6E,0x13,0xA0,0x2D,0xA8,0x2B,0xAC,0x64,0xAC,0x6D,0x87,0xBC,0x60,
        0xB4,0x13,0x72,0x7C,0xB5,0xAE,0xAE,0x7C,0x7C,0x65,0xA2,0x6C,0x64,0x85
    };
    static_assert(sizeof(checksums) == 79 && sizeof(descriptors) == 94);
    static_assert(sizeof(fourth_letters) - 1 == sizeof(descriptors) - 65);

    cgb_boot_profile boot;
    // Legacy $01 or extended ASCII "01" are the only Nintendo codes.
    if (header.old_licensee_code == 0x33)
    {
        if (header.new_licensee_code[0] != '0')
        {
            boot.pre_lcd_clocks = -4;
            return boot;
        }
        boot.pre_lcd_clocks = 32;
        if (header.new_licensee_code[1] != '1') return boot;
    }
    else if (header.old_licensee_code != 1)
        return boot;

    // Sum all 16 bytes $0134..$0143, including the CGB flag.
    unsigned sum = header.cgb_flag;
    for (uint8_t byte : header.title) sum += byte;
    boot.title_checksum = uint8_t(sum);

    unsigned index = 0;
    while (index < sizeof(checksums) && checksums[index] != boot.title_checksum)
        ++index;

    unsigned selected = 0;
    if (index == sizeof(checksums))
    {
        // The entire 79-entry search, including its terminating branch.
        boot.pre_lcd_clocks += 4360;
    }
    else if (index < 65)
    {
        selected = index;
        boot.pre_lcd_clocks += 600 + 48 * int(index);
    }
    else
    {
        // Duplicate checksums use the fourth title byte, with a stride
        // of 14 between candidates. Each failed comparison costs 88T.
        unsigned candidate = index, attempts = 0;
        while (candidate < sizeof(descriptors) &&
               uint8_t(fourth_letters[candidate - 65]) != header.title[3])
        {
            ++attempts;
            candidate += 14;
        }
        if (candidate < sizeof(descriptors))
        {
            selected = candidate;
            boot.pre_lcd_clocks += 668 + 48 * int(index) + 88 * int(attempts);
        }
        else
            boot.pre_lcd_clocks += 632 + 48 * int(index) + 88 * int(attempts);
    }

    boot.palette_index = descriptors[selected] & 31;
    boot.palette_flags = descriptors[selected] >> 5;
    // Palette decoding always runs 30 times, including in native mode.
    // Flags choose loop branches; the dictionary copy length is fixed.
    boot.pre_lcd_clocks += 30 * (
        24 * !(boot.palette_flags & 1) +
        24 * !(boot.palette_flags & 2) +
        36 * !!(boot.palette_flags & 4));
    return boot;
}

inline uint16_t cgb_boot_divider(const cgb_boot_profile& boot, bool native, hardware_model model)
{
    // Anchors retain the earlier CGB-C reference calibration. All title
    // deltas are whole instruction clocks, before LCD enable except the
    // compatibility tail. $2676 was the extended-first-byte rejection.
    // CGB-0 firmware takes 524 extra T-cycles before the common
    // LCD/compatibility handoff, in both cartridge modes.
    const int revision_clocks = model == hardware_model::cgb_0 ? 524 : 0;
    return uint16_t((native ? 0x1E9E : 0x267A) + revision_clocks + boot.pre_lcd_clocks +
        (native ? 0 : boot.compatibility_tail_clocks()));
}
