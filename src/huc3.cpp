#include "huc3.h"
#include "cartridge_infrared.h"
#include "cart.h"
#include <array>
#include <cstring>
#include <fstream>

namespace
{
    using steady_clock = std::chrono::steady_clock;
    constexpr uint64_t nanos_per_second = 1000000000;
    struct wall_stamp { uint64_t seconds = 0; uint32_t nanos = 0; };
    struct huc3_state
    {
        std::array<uint8_t, 256> io{};
        uint8_t rom_bank = 1, ram_bank = 0, mode = 0;
        uint8_t index = 0, send = 0x7F, response = 0, pending_command = 0;
        bool busy = false, stamp_pending = false;
        uint64_t cursor = 0, deadline = 0;
        uint32_t phase = 0;
        wall_stamp stamp{};
    } state;

    wall_stamp wall_now(steady_clock::duration offset = {})
    {
        const auto elapsed = std::chrono::system_clock::now().time_since_epoch() +
            std::chrono::duration_cast<std::chrono::system_clock::duration>(offset);
        if (elapsed <= decltype(elapsed)::zero()) return {};
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed);
        const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed - seconds);
        return {static_cast<uint64_t>(seconds.count()), static_cast<uint32_t>(nanos.count())};
    }

    uint16_t get12(unsigned addr)
    {
        return uint16_t(state.io[addr] | (state.io[addr + 1] << 4) |
                        (state.io[addr + 2] << 8));
    }
    void put12(unsigned addr, uint16_t value)
    {
        for (unsigned i = 0; i < 3; ++i)
            state.io[addr + i] = uint8_t((value >> (4 * i)) & 15);
    }
    void put8(unsigned addr, uint8_t value)
    {
        state.io[addr] = value & 15;
        state.io[addr + 1] = value >> 4;
    }

    // The later cartridge experiments identify an alarm-table end pointer.
    // Recognize ordinary entries; actual alarm triggering, repeat formats
    // and tone synthesis are separate, not implemented in this RTC model.
    uint8_t alarm_end()
    {
        for (unsigned i = 0x20; i < 0x100; i += 8)
            if ((state.io[i + 2] & 8) && state.io[i + 7])
                return uint8_t(i + 7);
        return 7;
    }

    void advance_minutes(uint64_t elapsed)
    {
        if (!elapsed) return;
        // Only valid minute values (0..1439) are measured. Normalize other
        // stored 12-bit values at the first elapsed minute, provisionally.
        const uint64_t total = get12(0x10) + elapsed % 1440;
        const uint64_t days = get12(0x13) + (elapsed / 1440) + total / 1440;
        put12(0x10, uint16_t(total % 1440));
        put12(0x13, uint16_t(days & 0xFFF));
        put8(0x0A, alarm_end());
    }

    void advance_ticks(uint64_t ticks)
    {
        if (!ticks) return;
        const uint64_t total = uint64_t(state.phase) + ticks % huc3_minute_ticks;
        state.phase = uint32_t(total % huc3_minute_ticks);
        advance_minutes(ticks / huc3_minute_ticks + total / huc3_minute_ticks);
        state.stamp_pending = true;
    }

    uint8_t read_io(uint8_t addr)
    {
        // Observed aliases to the live mailbox and address counter.
        if (addr == 0x08) return state.send & 15;
        if (addr == 0x09) return state.send >> 4;
        if (addr == 0x1E) return state.index & 15;
        if (addr == 0x1F) return state.index >> 4;
        return state.io[addr];
    }

    void write_io(uint8_t addr, uint8_t value)
    {
        // 08-1F are MCU-owned, even after extended command 62.
        if (addr < 7 || addr >= 0x20) state.io[addr] = value & 15;
        else if (addr == 7) state.io[7] = uint8_t((state.io[7] & 2) | (value & 1));
    }

    void execute(uint8_t command)
    {
        const uint8_t op = command >> 4;
        const uint8_t value = command & 15;
        const bool armed = (state.io[7] & 2) != 0;
        // The arm bit is visible to a read of register 7, then cleared by
        // completion of any command except the first extended E command.
        bool arm_after = false;
        switch (op)
        {
        case 0:
        case 1:
            state.response = read_io(state.index);
            if (op == 1) ++state.index;
            break;
        case 2:
        case 3:
            write_io(state.index, value);
            if (op == 3) ++state.index;
            break;
        case 4:
            state.index = uint8_t((state.index & 0xF0) | value);
            break;
        case 5:
            state.index = uint8_t((state.index & 0x0F) | (value << 4));
            break;
        case 6:
            switch (value)
            {
            case 0: // RTC to scratch; preserve 06/07.
                std::memcpy(state.io.data(), state.io.data() + 0x10, 6);
                state.response = 1;
                break;
            case 1:
                // Later direct tests require 06=1 and 07 bit 0=0.
                if (state.io[6] == 1 && !(state.io[7] & 1))
                {
                    std::memcpy(state.io.data() + 0x10, state.io.data(), 6);
                    state.io[6] = 0;
                    state.phase = 0; // adopted from Gambatte; physical phase unknown
                    state.stamp_pending = true;
                }
                state.response = 1;
                break;
            case 2: // startup status, does not alter memory write permission
                state.response = 1;
                break;
            case 0xE: // model the two-command arm/readback, not acoustic output
                if (armed)
                {
                    std::memset(state.io.data(), 0, 7);
                    put8(0x0E, alarm_end());
                }
                else arm_after = true;
                state.response = 1;
                break;
            default: break; // undocumented extended commands
            }
            break;
        default: break; // command 7: no response or memory change
        }
        state.io[7] = uint8_t((state.io[7] & 1) | (arm_after ? 2 : 0));
    }

    void synchronize()
    {
        const uint64_t now = cartridge_clock_master_ticks();
        if (now < state.cursor) // guard a new epoch, never underflow
        {
            state.cursor = now;
            state.busy = false;
            return;
        }
        // If a deferred command crossed a minute boundary, apply it at
        // its service deadline, not at the later access that observes it.
        if (state.busy && state.deadline <= now)
        {
            advance_ticks(state.deadline - state.cursor);
            state.cursor = state.deadline;
            state.busy = false;
            execute(state.pending_command);
        }
        advance_ticks(now - state.cursor);
        state.cursor = now;
    }

    void append_le(uint8_t* out, uint64_t value, unsigned count)
    {
        for (unsigned i = 0; i < count; ++i) out[i] = uint8_t(value >> (i * 8));
    }
    uint64_t take_le(const uint8_t* in, unsigned count)
    {
        uint64_t result = 0;
        for (unsigned i = 0; i < count; ++i) result |= uint64_t(in[i]) << (8 * i);
        return result;
    }

    void offline_advance(wall_stamp saved, wall_stamp now)
    {
        if (now.seconds < saved.seconds ||
            (now.seconds == saved.seconds && now.nanos < saved.nanos)) return;
        uint64_t seconds = now.seconds - saved.seconds;
        uint64_t nanos = now.nanos;
        if (nanos < saved.nanos) { --seconds; nanos += nanos_per_second; }
        nanos -= saved.nanos;
        advance_minutes(seconds / 60);
        const uint64_t ticks = (seconds % 60) * huc3_master_frequency +
            (nanos * huc3_master_frequency + nanos_per_second / 2) / nanos_per_second;
        advance_ticks(ticks);
    }

    // HUC3 + version + 256 four-bit cells (one per byte), index, response,
    // minute phase in master periods, Unix seconds and nanoseconds.
    constexpr unsigned io_offset = 5, index_offset = io_offset + 256;
    constexpr unsigned phase_offset = index_offset + 2;
    constexpr unsigned stamp_offset = phase_offset + 4;
    constexpr unsigned save_size = stamp_offset + 12;
}

void huc3_reset()
{
    state = {};
    state.io[0x0A] = 7;
    state.cursor = cartridge_clock_master_ticks();
}

void huc3_start_clock()
{
    state.cursor = cartridge_clock_master_ticks();
    state.stamp = wall_now();
    state.stamp_pending = false;
}

uint8_t huc3_rom_bank() { return state.rom_bank; }
uint8_t huc3_ram_bank() { return state.ram_bank; }
uint8_t huc3_mode() { return state.mode; }

huc3_mapping_change huc3_write_control(uint16_t addr, uint8_t value)
{
    if (addr <= 0x1FFF)
    {
        value &= 15;
        if (state.mode == value) return huc3_mapping_change::none;
        state.mode = value;
        cartridge_ir_select(value == 0x0E);
        return huc3_mapping_change::external;
    }
    if (addr <= 0x3FFF)
    {
        value &= 0x7F;
        if (state.rom_bank == value) return huc3_mapping_change::none;
        state.rom_bank = value;
        return huc3_mapping_change::rom;
    }
    if (addr <= 0x5FFF)
    {
        value &= 15;
        if (state.ram_bank == value) return huc3_mapping_change::none;
        state.ram_bank = value;
        return huc3_mapping_change::external;
    }
    return huc3_mapping_change::none;
}

uint8_t huc3_read_register()
{
    synchronize();
    // D7 is undriven. As for the existing cart decoder, use a nominal
    // pulled-high bit rather than inventing a new global open-bus circuit.
    switch (state.mode)
    {
    case 0xB: return uint8_t(0x80 | state.send);
    case 0xC: return uint8_t(0x80 | (state.send & 0x70) | state.response);
    case 0xD: return uint8_t(0x82 | (state.send & 0x7C) | (state.busy ? 0 : 1));
    case 0xE: return uint8_t(0x80 | (state.send & 0x70) |
                      (state.response & 0x0C) | (cartridge_ir_input() ? 1 : 0));
    default: return 0xFF;
    }
}

void huc3_write_register(uint8_t value)
{
    synchronize();
    switch (state.mode)
    {
    case 0xB: state.send = value & 0x7F; break;
    case 0xD:
        if (!(value & 1) && !state.busy)
        {
            state.pending_command = state.send;
            // Phase-aligned nominal service time. Repeated semaphore
            // clears while busy do not queue or restart the transaction.
            const uint64_t now = state.cursor;
            state.deadline = now - now % huc3_crystal_period +
                huc3_crystal_period + huc3_command_service_ticks;
            state.busy = true;
        }
        break;
    case 0xE: cartridge_ir_write_led((value & 1) != 0); break;
    default: break;
    }
}

void huc3_checkpoint()
{
    synchronize();
    if (state.stamp_pending)
    {
        state.stamp = wall_now();
        state.stamp_pending = false;
    }
}

void huc3_pacing_complete(steady_clock::time_point deadline)
{
    state.stamp = wall_now(deadline - steady_clock::now());
    state.stamp_pending = false;
}

bool huc3_rtc_save()
{
    if (cart_rom_path().empty()) return false;
    huc3_checkpoint();
    auto path = cart_rom_path();
    path.replace_extension(".rtc");
    uint8_t data[save_size] = {'H','U','C','3',1};
    std::memcpy(data + io_offset, state.io.data(), state.io.size());
    data[index_offset] = state.index;
    data[index_offset + 1] = state.response;
    append_le(data + phase_offset, state.phase, 4);
    append_le(data + stamp_offset, state.stamp.seconds, 8);
    append_le(data + stamp_offset + 8, state.stamp.nanos, 4);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.write(reinterpret_cast<const char*>(data), sizeof data)) return false;
    file.close();
    return !file.fail();
}

bool huc3_rtc_load()
{
    if (cart_rom_path().empty()) return false;
    auto path = cart_rom_path();
    path.replace_extension(".rtc");
    uint8_t data[save_size]{};
    std::ifstream file(path, std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(data), sizeof data) ||
        file.peek() != std::char_traits<char>::eof() || file.bad() ||
        std::memcmp(data, "HUC3\1", 5) != 0) return false;
    for (unsigned i = 0; i < 256; ++i)
        if (data[io_offset + i] > 15) return false;
    const uint64_t phase = take_le(data + phase_offset, 4);
    const auto nanos = uint32_t(take_le(data + stamp_offset + 8, 4));
    if (phase >= huc3_minute_ticks || nanos >= nanos_per_second ||
        data[index_offset + 1] > 15 || (data[io_offset + 7] & ~3)) return false;
    std::memcpy(state.io.data(), data + io_offset, 256);
    state.io[7] &= 1; // reset cancels any in-flight sound arm
    state.index = data[index_offset];
    state.response = data[index_offset + 1];
    state.send = 0x7F;
    state.busy = false;
    state.phase = uint32_t(phase);
    state.cursor = cartridge_clock_master_ticks();
    const auto now = wall_now();
    offline_advance({take_le(data + stamp_offset, 8), nanos}, now);
    state.stamp = now;
    state.stamp_pending = false;
    return true;
}
