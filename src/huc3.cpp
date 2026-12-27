#include "huc3.h"
#include "cartridge_infrared.h"
#include <array>
#include <algorithm>
#include <cstring>

namespace
{
    struct huc3_state
    {
        std::array<uint8_t, 256> io{};
        uint8_t rom_bank = 1, ram_bank = 0, mode = 0;
        uint8_t index = 0, send = 0x7F, response = 0, pending_command = 0;
        bool busy = false, finishing_tone = false;
        uint64_t tone_end = 0;
        uint64_t deadline = 0;
    } state;

    // Cartridge speaker, not the console APU. Keep a small history for
    // audio blocks that straddle a command or minute boundary.
    struct tone_event { uint64_t start = 0, end = 0; uint8_t selection = 0; };
    std::array<tone_event, 16> tone_events{};
    unsigned next_tone = 0;
    constexpr uint64_t ms_ticks(unsigned ms)
    {
        return uint64_t(ms) * huc3_master_frequency / 1000;
    }
    // Acoustic timing has not been measured. These are bounded generic
    // alert sounds, not reconstructed firmware tones or custom melodies.
    constexpr unsigned tone_duration(uint8_t selection)
    {
        if (selection >= 0x20) return 600;
        constexpr unsigned lengths[] = {900, 600, 1200, 480};
        return lengths[selection & 3] * (1 + ((selection >> 2) & 3));
    }

    uint64_t command_deadline(uint64_t at)
    {
        return at - at % huc3_crystal_period + huc3_crystal_period +
            huc3_command_service_ticks;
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

    uint8_t get8(unsigned addr)
    {
        return uint8_t(state.io[addr] | (state.io[addr + 1] << 4));
    }

    struct alarm_entry
    {
        unsigned addr;
        unsigned minute;
        unsigned day;
        unsigned period; // 0 for ordinary alarm; 1..7 days for repeat
        uint8_t selection;
        bool extended;
        bool terminator;
    };

    // The 0x8xx "extended" repeat takes another entry's worth of
    // memory. Its calendar rules are not sufficiently known to fire it.
    alarm_entry read_alarm(unsigned addr)
    {
        const unsigned m = get12(addr), d = get12(addr + 3);
        const uint8_t selection = get8(addr + 6);
        const bool extended = (d & 0xF00) == 0x800;
        return {addr, m & 0x7FF, d, (d & 0x800) ? ((d >> 8) & 7) : 0,
            selection, extended, (m & 0x800) && selection >= 0x10};
    }

    // Includes the terminal entry. A disabled entry cannot terminate.
    // Later cartridge tests confirmed that an unterminated list can fire.
    unsigned scan_alarms(std::array<alarm_entry, 28>& list, uint8_t& end)
    {
        unsigned count = 0;
        end = 7;
        for (unsigned a = 0x20; a < 0x100;)
        {
            auto entry = read_alarm(a);
            list[count++] = entry;
            const unsigned next = a + (entry.extended ? 16 : 8);
            if (entry.terminator && next <= 0x100)
            {
                end = uint8_t(next - 1);
                break;
            }
            a = next;
        }
        return count;
    }

    uint8_t alarm_end()
    {
        std::array<alarm_entry, 28> list;
        uint8_t end;
        scan_alarms(list, end);
        return end;
    }

    void fire_alarm(unsigned addr, uint8_t end, uint64_t at, bool powered,
                    bool manual)
    {
        std::memset(state.io.data(), 0, 7);
        put8(0x0E, end);
        const uint8_t selection = get8(addr + 6);
        if (selection < 0x10) return;

        if (selection >= 0x20)
        {
            // Four-nibble custom tone header is observable. The actual
            // command stream/firmware decoding remains unknown.
            if (selection <= 0xFC)
                for (unsigned i = 0; i < 4; ++i)
                    state.io[0x1A + i] = state.io[selection + i];
            else
                for (unsigned i = 0; i < 4; ++i) state.io[0x1A + i] = 0;
        }
        if (!powered) return; // reconstruct MCU state, never replay stale audio
        if (at < state.tone_end) return; // collision priority unmeasured
        state.tone_end = at + ms_ticks(tone_duration(selection));
        tone_events[next_tone] = {at, state.tone_end, selection};
        next_tone = (next_tone + 1) % tone_events.size();
        if (manual)
        {
            // The second 6E remains busy throughout the tone, whereas
            // an automatic alarm leaves an idle semaphore ready.
            state.busy = state.finishing_tone = true;
            state.deadline = state.tone_end;
        }
        else if (state.busy && !state.finishing_tone && state.deadline >= at)
            state.deadline = command_deadline(state.tone_end);
    }

    // Minutes to the next matching entry, strictly after the old RTC
    // time. Repeating alarms compare only the low eight day bits.
    uint64_t alarm_distance(const alarm_entry& a, const rtc_calendar& current)
    {
        constexpr uint64_t never = UINT64_MAX;
        if (a.extended || a.selection < 0x10 || a.minute >= 1440)
            return never;
        const unsigned mask = a.period ? 0xFF : 0xFFF;
        const int day_delta = int((a.day - current.days) & mask);
        int delta = day_delta * 1440 + int(a.minute) - int(current.minutes);
        if (delta <= 0) delta += (int(mask) + 1) * 1440;
        return delta > 0 ? uint64_t(delta) : never;
    }

    uint8_t read_io(uint8_t addr, const rtc_calendar& current)
    {
        // Observed aliases to the live mailbox and address counter.
        if (addr == 0x08) return state.send & 15;
        if (addr == 0x09) return state.send >> 4;
        // Calendar cells are outputs of the RTC, never a live MCU mirror.
        if (addr >= 0x10 && addr <= 0x12)
            return uint8_t((current.minutes >> (4 * (addr - 0x10))) & 15);
        if (addr >= 0x13 && addr <= 0x15)
            return uint8_t((current.days >> (4 * (addr - 0x13))) & 15);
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

    bool execute(uint8_t command, uint64_t at, const rtc_calendar& current, rtc_calendar& write)
    {
        bool set_calendar = false;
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
            state.response = read_io(state.index, current);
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
                put12(0, current.minutes);
                put12(3, current.days);
                state.response = 1;
                break;
            case 1:
                // Later direct tests require 06=1 and 07 bit 0=0.
                if (state.io[6] == 1 && !(state.io[7] & 1))
                {
                    write = {get12(0), get12(3)};
                    state.io[6] = 0;
                    set_calendar = true;
                }
                state.response = 1;
                break;
            case 2: // startup status, does not alter memory write permission
                state.response = 1;
                break;
            case 0xE: // double command starts the manual preview slot
                if (armed)
                {
                    fire_alarm(0x20, alarm_end(), at, true, true);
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
        return set_calendar;
    }


}

void huc3_reset()
{
    state = {};
    tone_events = {};
    next_tone = 0;
    state.io[0x0A] = 7;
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
    const uint64_t now = cartridge_clock_master_ticks();
    switch (state.mode)
    {
    case 0xB: state.send = value & 0x7F; break;
    case 0xD:
        if (!(value & 1) && !state.busy)
        {
            state.pending_command = state.send;
            // Phase-aligned nominal service time. Repeated semaphore
            // clears while busy do not queue or restart the transaction.
            state.deadline = command_deadline(std::max(now, state.tone_end));
            state.busy = true;
            state.finishing_tone = false;
        }
        break;
    case 0xE: cartridge_ir_write_led((value & 1) != 0); break;
    default: break;
    }
}

bool huc3_next_command_deadline(uint64_t& deadline)
{
    if (!state.busy) return false;
    deadline = state.deadline;
    return true;
}

bool huc3_service_command(uint64_t at, const rtc_calendar& current, rtc_calendar& write)
{
    // An automatic alarm can extend a pending deadline during advancement.
    if (!state.busy || state.deadline > at) return false;
    state.busy = false;
    if (state.finishing_tone)
    {
        state.finishing_tone = false;
        return false;
    }
    return execute(state.pending_command, at, current, write);
}

void huc3_cancel_pending_command()
{
    state.busy = state.finishing_tone = false;
    state.tone_end = 0;
    tone_events = {};
    next_tone = 0;
}

huc3_alarm_event huc3_next_alarm(bool powered, const rtc_calendar& current)
{
    std::array<alarm_entry, 28> list;
    uint8_t end;
    const unsigned count = scan_alarms(list, end);
    put8(0x0A, end);
    huc3_alarm_event nearest{UINT64_MAX, 0};
    if (powered && !(state.io[7] & 1)) return nearest;
    for (unsigned i = 0; i < count; ++i)
    {
        const uint64_t distance = alarm_distance(list[i], current);
        if (distance < nearest.minutes_until) nearest = {distance, uint8_t(list[i].addr)};
    }
    return nearest;
}

void huc3_trigger_alarm(uint8_t address, uint64_t at, bool powered, const rtc_calendar& current)
{
    std::array<alarm_entry, 28> list;
    uint8_t end;
    const unsigned count = scan_alarms(list, end);
    // For simultaneous matches, retain the previous lowest-address
    // priority and advance all matching repetitions.
    for (unsigned i = 0; i < count; ++i)
    {
        const auto& e = list[i];
        const unsigned mask = e.period ? 0xFF : 0xFFF;
        if (!e.extended && e.selection >= 0x10 && e.minute == current.minutes &&
            ((e.day ^ current.days) & mask) == 0 && e.period)
            put12(e.addr + 3, uint16_t((e.day & 0xF00) | ((e.day + e.period) & 0xFF)));
    }
    fire_alarm(address, uint8_t(address + 7), at, powered, false);
}

rtc_calendar huc3_read_clock_latch()
{
    return {get12(0), get12(3)};
}

void huc3_write_clock_latch(const rtc_calendar& latch)
{
    put12(0, latch.minutes);
    put12(3, latch.days);
}

// Persist the actual RTC controller registers only. The alarm table is
// independent battery-backed RTC memory, not external cartridge SRAM.
// No readout aliases, MCU address/response, busy state, deadlines,
// cached scan result or duplicate time counters are saved.
void huc3_read_rtc_registers(uint8_t* data)
{
    data[0] = uint8_t(state.io[6] | ((state.io[7] & 1) << 4));
    data[1] = get8(0x0E); // latched last alarm result
    data[2] = get8(0x1A); // latched tone header, not a live tone
    data[3] = get8(0x1C);
    for (unsigned a = 0x20; a < 0x100; a += 2)
        data[4 + (a - 0x20) / 2] = get8(a);
}

bool huc3_write_rtc_registers(const uint8_t* data)
{
    if (data[0] & 0xE0) return false;
    state.io[6] = data[0] & 15;
    state.io[7] = (data[0] >> 4) & 1;
    put8(0x0E, data[1]);
    put8(0x1A, data[2]);
    put8(0x1C, data[3]);
    for (unsigned a = 0x20; a < 0x100; a += 2)
        put8(a, data[4 + (a - 0x20) / 2]);

    // Reconstruct rather than save calculated state.
    put8(0x0A, alarm_end());
    state.index = 0;
    state.response = 0;
    state.send = 0x7F;
    huc3_cancel_pending_command();
    return true;
}

// Host PCM overlay. APU PCM, HPF/LPF state and digital channel taps are
// untouched. Only the cartridge path invokes this once per output block.
bool huc3_mix_audio(const float* pcm, float* mixed, unsigned frames, unsigned rate)
{
    if (!frames || !rate) return false;
    const uint64_t now = cartridge_clock_master_ticks();
    const uint64_t span = (uint64_t(frames) * huc3_master_frequency + rate - 1) / rate;
    bool intersects = false;
    for (const auto& event : tone_events)
        if (event.end > event.start && event.start < now && event.end > (now > span ? now - span : 0))
            intersects = true;
    if (!intersects) return false;
    for (unsigned i = 0; i < frames; ++i)
    {
        const uint64_t back = ((uint64_t(frames - i) * 2 - 1) * huc3_master_frequency) / (uint64_t(rate) * 2);
        float tone = 0;
        if (back <= now)
        {
            const uint64_t t = now - back;
            for (const auto& e : tone_events)
            {
                if (t < e.start || t >= e.end) continue;
                const uint64_t age = t - e.start;
                const unsigned kind = e.selection >= 0x20 ? 1 : e.selection & 3;
                constexpr unsigned hz[] = {1100, 460, 1520, 820};
                constexpr unsigned cadence[] = {150, 300, 100, 240};
                if ((age / ms_ticks(cadence[kind])) & 1) break;
                // Quantized bipolar output, a generic approximation of
                // the cartridge's three-bit transducer drive.
                constexpr float wave[8] = {0, 0.5f, 1, 0.5f, 0, -0.5f, -1, -0.5f};
                const unsigned phase = unsigned(age * hz[kind] * 8 / huc3_master_frequency) & 7;
                const uint64_t within = age % ms_ticks(cadence[kind]);
                const uint64_t edge = std::min(within, ms_ticks(cadence[kind]) - within);
                const float envelope = float(std::min(edge, ms_ticks(3))) / float(ms_ticks(3));
                tone = wave[phase] * 0.12f * envelope;
                break;
            }
        }
        mixed[2*i] = std::clamp(pcm[2*i] + tone, -1.0f, 1.0f);
        mixed[2*i+1] = std::clamp(pcm[2*i+1] + tone, -1.0f, 1.0f);
    }
    return true;
}
