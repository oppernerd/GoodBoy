#pragma once
#include <stdint.h>
#include "hardware_model.h"
#include <cassert>

// Separate physical oscillator coordinate; no CPU DIV reset can rephase it.
enum class cgb_speed_stage : uint8_t { running, settling, cpu_hold };
struct cgb_clock_domains
{
    uint64_t master_ticks = 0, cpu_edges = 0, dot_edges = 0;
    bool native_mode = false, double_speed = false, armed = false;
    uint8_t dot_phase = 0;
    cgb_speed_stage stage = cgb_speed_stage::running;
    uint32_t remaining_cpu_clocks = 0;
    static constexpr uint32_t master_frequency = 8388608;
    static constexpr uint32_t master_periods_per_frame = 140448;
    // Provisional CGB C hardware-test hypothesis: ~65536 dots entering
    // double speed; TIMA continues during the long CPU hold.
    static constexpr uint32_t hold_cpu_clocks = 0x20000;

    void reset(bool native) { *this = {}; native_mode = native; }
    uint8_t key1() const
    { return native_mode ? uint8_t(0x7e | (double_speed ? 0x80 : 0) | (armed ? 1 : 0)) : 0xff; }
    void write_key1(uint8_t v)
    { if (native_mode && stage == cgb_speed_stage::running) armed = (v & 1) != 0; }
    unsigned cpu_period() const { return double_speed ? 1 : 2; }
    uint16_t apu_div_mask() const { return uint16_t(0x1000u << unsigned(double_speed)); }
    bool cpu_held() const { return stage != cgb_speed_stage::running; }
    bool cpu_clock_enabled() const { return stage != cgb_speed_stage::settling; }
    bool begin_switch()
    {
        if (!native_mode || !armed || cpu_held()) return false;
        stage = cgb_speed_stage::settling;
        // The short clock-selection gate is measured in old-speed T-clocks.
        // The long CPU hold below is measured in new-speed T-clocks.
        remaining_cpu_clocks = double_speed ? 8 : 7;
        return true;
    }
    uint8_t hold_slice() const
    { return uint8_t((remaining_cpu_clocks < 4 ? remaining_cpu_clocks : 4)); }
    void consume_hold_slice(uint8_t clocks)
    { assert(cpu_held() && clocks <= remaining_cpu_clocks); remaining_cpu_clocks -= clocks; }
    void select_new_speed()
    {
        assert(stage == cgb_speed_stage::settling && !remaining_cpu_clocks);
        double_speed = !double_speed; armed = false;
        stage = cgb_speed_stage::cpu_hold;
        remaining_cpu_clocks = hold_cpu_clocks;
    }
    void release_cpu()
    { assert(stage == cgb_speed_stage::cpu_hold && !remaining_cpu_clocks); stage = cgb_speed_stage::running; }
    bool master_edge()
    {
        ++master_ticks; dot_phase ^= 1;
        if (dot_phase) return false;
        ++dot_edges; return true;
    }
};
inline cgb_clock_domains cgb_clock;
