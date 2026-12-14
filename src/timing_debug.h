#pragma once

#include <stdint.h>

#ifndef CORE_TIMING_DEBUG
#define CORE_TIMING_DEBUG 0
#endif

struct timing_debug_counters
{
    // Master clock counters.
    uint64_t master_clocks;

    // PPU counters.
    uint64_t ppu_clocks;
    uint64_t ppu_active_clocks;
    uint64_t video_frames;

    // APU counters.
    uint64_t apu_clocks;
    uint64_t apu_raw_samples;

    // Audio generation and submission counters.
    uint64_t audio_samples;
    uint64_t audio_submitted_samples;
    uint64_t audio_submission_count;
    uint64_t audio_submission_failures;

    // SDL audio queue measurements.
    int32_t audio_queued_bytes;
    int32_t audio_peak_queued_bytes;

    // LCD power transitions.
    uint64_t lcd_enable_count;
    uint64_t lcd_disable_count;

    // APU power transitions.
    uint64_t apu_enable_count;
    uint64_t apu_disable_count;
};

extern timing_debug_counters timing_debug;

void timing_debug_reset();
void timing_debug_report();
