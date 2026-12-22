#pragma once

#include <chrono>
#include <stdint.h>

// Host-only frame pacing. Hardware clocks are never added, removed or scaled.
class host_frame_pacer
{
public:
    using clock = std::chrono::steady_clock;
    using time_point = clock::time_point;
    static constexpr uint64_t clocks_per_second = 4194304;
    static constexpr uint64_t clocks_per_frame = 70224;
    static constexpr uint64_t frame_numerator = clocks_per_frame * 1000000000ULL;

    void reset(time_point now)
    {
        frame_begin_ = deadline_ = now;
        remainder_ = 0;
    }

    time_point deadline() const { return deadline_; }

    time_point target(time_point now, bool legacy, unsigned late_frames = 1)
    {
        if (legacy)
        {
            // Explicit link waits/transitions and opt-out retain the original limiter.
            deadline_ = frame_begin_ + frame_duration();
            remainder_ = 0;
        }
        else
        {
            // Carry fractional nanoseconds; do not round down every frame.
            const uint64_t numerator = frame_numerator + remainder_;
            deadline_ += std::chrono::nanoseconds(numerator / clocks_per_second);
            remainder_ = numerator % clocks_per_second;

            // Recover small lateness by shortening later waits, but never
            // replay a backlog beyond the bounded host callback budget.
            if (now - deadline_ >= frame_duration() * late_frames)
                reset(now);
        }
        return deadline_;
    }

    void complete(time_point now, bool legacy, unsigned late_frames = 1)
    {
        frame_begin_ = now;
        // Also cover a long oversleep inside the host wait itself.
        if (legacy || now - deadline_ >= frame_duration() * late_frames)
            reset(now);
    }

private:
    static std::chrono::nanoseconds frame_duration()
    {
        return std::chrono::nanoseconds(frame_numerator / clocks_per_second);
    }

    time_point frame_begin_{};
    time_point deadline_{};
    uint64_t remainder_ = 0;
};
