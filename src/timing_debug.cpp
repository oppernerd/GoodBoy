#include "timing_debug.h"
#include <stdio.h>

timing_debug_counters timing_debug = {};

void timing_debug_reset()
{
    timing_debug = {};
}

void timing_debug_report()
{
#if CORE_TIMING_DEBUG

    const double master_seconds =
        timing_debug.master_clocks / 4194304.0;

    const double audio_seconds =
        timing_debug.audio_samples / 48000.0;

    const double expected_samples =
        master_seconds * 48000.0;

    const double drift_ms =
        (audio_seconds - master_seconds) * 1000.0;

    const int64_t apu_clock_difference =
        (int64_t)timing_debug.apu_clocks -
        (int64_t)timing_debug.master_clocks;

    const int64_t ppu_clock_difference =
        (int64_t)timing_debug.ppu_clocks -
        (int64_t)timing_debug.master_clocks;

    const int64_t raw_sample_difference =
        (int64_t)timing_debug.apu_raw_samples -
        (int64_t)(timing_debug.apu_clocks / 4);

    const int64_t pending_samples =
        (int64_t)timing_debug.audio_samples -
        (int64_t)timing_debug.audio_submitted_samples;

    const double bytes_per_second =
        48000.0 * 2 * sizeof(float);

    const double queued_ms =
        timing_debug.audio_queued_bytes /
        bytes_per_second * 1000.0;

    const double peak_queued_ms =
        timing_debug.audio_peak_queued_bytes /
        bytes_per_second * 1000.0;

    printf(
        "\n"
        "========== TIMING DEBUG ==========\n"
        "Emulated time:       %.6f s\n"
        "Master clocks:       %llu\n"
        "APU clocks:          %llu\n"
        "APU clock diff:      %lld\n"
        "PPU clocks:          %llu\n"
        "PPU clock diff:      %lld\n"
        "PPU active clocks:   %llu\n"
        "Video frames:        %llu\n"
        "Raw audio samples:   %llu\n"
        "Raw sample diff:     %lld\n"
        "Audio samples:       %llu\n"
        "Expected samples:    %.2f\n"
        "Submitted samples:   %llu\n"
        "Pending samples:     %lld\n"
        "Audio drift:         %+.4f ms\n"
        "Audio submissions:   %llu\n"
        "Submission failures: %llu\n"
        "SDL queued bytes:    %d\n"
        "SDL queued audio:    %.3f ms\n"
        "SDL peak queue:      %.3f ms\n"
        "LCD on/off:          %llu / %llu\n"
        "APU on/off:          %llu / %llu\n"
        "==================================\n",

        master_seconds,

        (unsigned long long)timing_debug.master_clocks,

        (unsigned long long)timing_debug.apu_clocks,
        (long long)apu_clock_difference,

        (unsigned long long)timing_debug.ppu_clocks,
        (long long)ppu_clock_difference,

        (unsigned long long)timing_debug.ppu_active_clocks,
        (unsigned long long)timing_debug.video_frames,

        (unsigned long long)timing_debug.apu_raw_samples,
        (long long)raw_sample_difference,

        (unsigned long long)timing_debug.audio_samples,
        expected_samples,

        (unsigned long long)timing_debug.audio_submitted_samples,
        (long long)pending_samples,

        drift_ms,

        (unsigned long long)timing_debug.audio_submission_count,
        (unsigned long long)timing_debug.audio_submission_failures,

        timing_debug.audio_queued_bytes,
        queued_ms,
        peak_queued_ms,

        (unsigned long long)timing_debug.lcd_enable_count,
        (unsigned long long)timing_debug.lcd_disable_count,

        (unsigned long long)timing_debug.apu_enable_count,
        (unsigned long long)timing_debug.apu_disable_count
    );

#endif
}