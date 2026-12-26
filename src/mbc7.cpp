#include "mbc7.h"
#include "cgb_clock.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
    // LC56 legacy datasheet typical programming times. They are nominal
    // emulated oscillator durations, not measured per-cartridge timings.
    // The part is self-timed, so CPU DIV, double speed, and host waits
    // cannot change the duration, nor must the guest clock the EEPROM.
    constexpr uint64_t ticks_per_ms(unsigned ms)
    {
        return (uint64_t(cgb_clock_domains::master_frequency) * ms + 999) / 1000;
    }
    constexpr auto word_ticks = ticks_per_ms(4);
    constexpr auto erase_all_ticks = ticks_per_ms(8);
    constexpr auto write_all_ticks = ticks_per_ms(16);

    enum class transfer : uint8_t
    {
        command, payload, read, complete, ignore
    };
    enum class operation : uint8_t
    {
        none, enable, disable, write, erase, erase_all, write_all
    };

    struct mbc7_state
    {
        uint8_t* eeprom = nullptr;
        uint8_t rom_bank = 1;
        bool enable1 = false, enable2 = false;

        uint16_t source_x = 0x81D0, source_y = 0x81D0;
        uint16_t latched_x = 0x8000, latched_y = 0x8000;
        bool latch_ready = true;

        bool cs = false, clk = false, di = false, data_out = true;
        bool write_enabled = false;
        transfer phase = transfer::command;
        operation staged = operation::none, pending = operation::none;
        uint16_t shift = 0, data = 0;
        unsigned bits = 0;
        uint8_t address = 0, pending_address = 0;
        uint16_t pending_data = 0;
        uint64_t busy_until = 0;

        const uint32_t* frame_clock = nullptr;
        uint64_t frame_base = 0;
    };
    mbc7_state state;

    uint64_t now()
    {
        // CGB master time includes both clock speeds and compatibility.
        if (hardware_is_cgb()) return cgb_clock.master_ticks;
        return 2 * (state.frame_base + (state.frame_clock ? *state.frame_clock : 0));
    }

    uint16_t word(uint8_t address)
    {
        const auto* p = state.eeprom + 2 * address;
        return uint16_t(p[0] | (uint16_t(p[1]) << 8));
    }

    void store_word(uint8_t address, uint16_t value)
    {
        auto* p = state.eeprom + 2 * address;
        p[0] = uint8_t(value);
        p[1] = uint8_t(value >> 8);
    }

    void settle(uint64_t ticks)
    {
        if (state.pending == operation::none || ticks < state.busy_until) return;
        switch (state.pending)
        {
        case operation::write: store_word(state.pending_address, state.pending_data); break;
        case operation::erase: store_word(state.pending_address, 0xFFFF); break;
        case operation::erase_all: std::memset(state.eeprom, 0xFF, mbc7_eeprom_size); break;
        case operation::write_all:
            for (unsigned i = 0; i < mbc7_eeprom_size / 2; ++i)
                store_word(uint8_t(i), state.pending_data);
            break;
        default: break;
        }
        state.pending = operation::none;
        state.data_out = true;
    }

    void reset_transfer()
    {
        state.phase = transfer::command;
        state.staged = operation::none;
        state.shift = state.data = 0;
        state.bits = 0;
    }

    void finish_transfer(uint64_t ticks)
    {
        // Incomplete commands, incomplete data payloads, and disabled
        // programming operations have no effect. LC56 begins programming
        // on the falling edge of chip select, not on the last data bit.
        if (state.phase != transfer::complete || state.pending != operation::none) return;
        switch (state.staged)
        {
        case operation::enable: state.write_enabled = true; return;
        case operation::disable: state.write_enabled = false; return;
        case operation::none: return;
        default: break;
        }
        if (!state.write_enabled) return;

        state.pending = state.staged;
        state.pending_address = state.address;
        state.pending_data = state.data;
        uint64_t duration = word_ticks;
        if (state.pending == operation::erase_all) duration = erase_all_ticks;
        if (state.pending == operation::write_all) duration = write_all_ticks;
        state.busy_until = ticks + duration;
    }

    void decode_command()
    {
        // Start bit followed by two opcode bits and eight address/control
        // bits. The high address bit is ignored for the x16 organization.
        const unsigned opcode = (state.shift >> 8) & 3;
        state.address = uint8_t(state.shift & 0x7F);
        state.bits = 0;
        state.data = 0;
        switch (opcode)
        {
        case 2: // READ: dummy zero immediately, then 16 bits per word.
            state.phase = transfer::read;
            state.data = word(state.address);
            state.data_out = false;
            return;
        case 1: state.staged = operation::write; state.phase = transfer::payload; return;
        case 3: state.staged = operation::erase; break;
        case 0:
            switch ((state.shift >> 6) & 3)
            {
            case 0: state.staged = operation::disable; break; // EWDS
            case 1: state.staged = operation::write_all; state.phase = transfer::payload; return;
            case 2: state.staged = operation::erase_all; break;
            case 3: state.staged = operation::enable; break; // EWEN
            }
            break;
        }
        state.phase = transfer::complete;
    }

    void clock_rising()
    {
        if (state.pending != operation::none) return;
        switch (state.phase)
        {
        case transfer::command:
            // Leading zeroes before the start bit are ignored.
            if (!state.bits && !state.di) return;
            state.shift = uint16_t((state.shift << 1) | static_cast<unsigned>(state.di));
            if (++state.bits == 11) decode_command();
            break;
        case transfer::payload:
            state.data = uint16_t((state.data << 1) | static_cast<unsigned>(state.di));
            if (++state.bits == 16) state.phase = transfer::complete;
            break;
        case transfer::read:
            state.data_out = (state.data & 0x8000) != 0;
            state.data = uint16_t(state.data << 1);
            if (++state.bits == 16)
            {
                // Sequential READ streams the next word, wrapping 127->0.
                state.address = uint8_t((state.address + 1) & 0x7F);
                state.data = word(state.address);
                state.bits = 0;
            }
            break;
        case transfer::complete:
            // The datasheet requires deselect after a complete programming
            // instruction, before another clock edge.
            state.phase = transfer::ignore;
            break;
        case transfer::ignore: break;
        }
    }

    void write_pins(uint8_t value)
    {
        const auto ticks = now();
        settle(ticks);
        const bool cs = (value & 0x80) != 0;
        const bool clk = (value & 0x40) != 0;
        state.di = (value & 2) != 0;
        if (state.cs && !cs)
        {
            finish_transfer(ticks);
            reset_transfer();
            state.data_out = true; // DO is high impedance when deselected.
        }
        else if (!state.cs && cs)
        {
            reset_transfer();
            state.data_out = state.pending == operation::none;
        }
        if (cs && !state.clk && clk) clock_rising();
        state.cs = cs;
        state.clk = clk;
    }

    uint16_t encode_acceleration(float g)
    {
        if (!std::isfinite(g)) return 0x81D0;
        // The transfer gain is nominal; the physical saturation range
        // and PHI/HALT-dependent sampling noise have not been measured.
        const double value = 0x81D0 + 0x70 * double(g);
        return uint16_t(std::lround(std::clamp(value, 0.0, 65535.0)));
    }
}

void mbc7_reset(uint8_t* eeprom)
{
    state = {};
    state.eeprom = eeprom;
    std::memset(eeprom, 0xFF, mbc7_eeprom_size); // erased nonvolatile cells
}

void mbc7_detach() { state = {}; }

void mbc7_set_acceleration(float x_g, float y_g)
{
    state.source_x = encode_acceleration(x_g);
    state.source_y = encode_acceleration(y_g);
}

void mbc7_bind_frame_clock(const uint32_t& frame_clock)
{
    state.frame_clock = &frame_clock;
    state.frame_base = 0;
}

void mbc7_frame_boundary(uint32_t clocks) { state.frame_base += clocks; }

void mbc7_synchronize()
{
    if (state.eeprom) settle(now());
}

mbc7_mapping_change mbc7_write_control(uint16_t addr, uint8_t value)
{
    if (addr <= 0x1FFF)
    {
        const bool enabled = value == 0x0A;
        if (state.enable1 == enabled) return mbc7_mapping_change::none;
        state.enable1 = enabled;
        return mbc7_mapping_change::registers;
    }
    if (addr <= 0x3FFF)
    {
        const uint8_t bank = value & 0x7F; // zero is a valid bank
        if (state.rom_bank == bank) return mbc7_mapping_change::none;
        state.rom_bank = bank;
        return mbc7_mapping_change::rom;
    }
    if (addr <= 0x5FFF)
    {
        const bool enabled = value == 0x40;
        if (state.enable2 == enabled) return mbc7_mapping_change::none;
        state.enable2 = enabled;
        return mbc7_mapping_change::registers;
    }
    return mbc7_mapping_change::none;
}

uint8_t mbc7_rom_bank() { return state.rom_bank; }
bool mbc7_registers_enabled() { return state.eeprom && state.enable1 && state.enable2; }

uint8_t mbc7_read_register(uint16_t addr)
{
    if (addr >= 0xB000 || addr < 0xA000 || !mbc7_registers_enabled()) return 0xFF;
    switch ((addr >> 4) & 0xF)
    {
    case 2: return uint8_t(state.latched_x);
    case 3: return uint8_t(state.latched_x >> 8);
    case 4: return uint8_t(state.latched_y);
    case 5: return uint8_t(state.latched_y >> 8);
    case 6: return 0;
    case 8:
        settle(now());
        return uint8_t((!state.cs || state.data_out ? 1 : 0) |
            (state.di ? 2 : 0) | (state.clk ? 0x40 : 0) | (state.cs ? 0x80 : 0));
    default: return 0xFF;
    }
}

void mbc7_write_register(uint16_t addr, uint8_t value)
{
    if (addr >= 0xB000 || addr < 0xA000 || !mbc7_registers_enabled()) return;
    switch ((addr >> 4) & 0xF)
    {
    case 0:
        if (value == 0x55)
        {
            state.latched_x = state.latched_y = 0x8000;
            state.latch_ready = true;
        }
        break;
    case 1:
        if (value == 0xAA && state.latch_ready)
        {
            state.latched_x = state.source_x;
            state.latched_y = state.source_y;
            state.latch_ready = false;
        }
        break;
    case 8: write_pins(value); break;
    default: break;
    }
}
