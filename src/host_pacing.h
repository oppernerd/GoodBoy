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

    // Establish a wall-clock epoch at startup or an explicit legacy hold.
    void reset(time_point now)
    {
        frame_begin_ = deadline_ = delivery_deadline_ = now;
        remainder_ = 0;
    }

    time_point deadline() const { return deadline_; }

    time_point target(time_point now, bool legacy = false)
    {
        if (legacy)
        {
            // Linked BGB frames use the previous frame end, not the
            // accumulated wall-clock backlog of the new frame pacer.
            deadline_ = delivery_deadline_ = frame_begin_ +
                std::chrono::nanoseconds(frame_numerator / clocks_per_second);
            remainder_ = 0;
            return deadline_;
        }

        // Exactly one frame of guest time has elapsed. Carry fractional
        // nanoseconds indefinitely; ordinary host lateness never changes
        // the ideal wall-clock deadline or its fractional phase.
        const uint64_t numerator = frame_numerator + remainder_;
        const auto interval = std::chrono::nanoseconds(numerator / clocks_per_second);
        deadline_ += interval;
        remainder_ = numerator % clocks_per_second;

        // Delivery is a separate constraint, not an emulated-time anchor.
        if (deadline_ >= now)
            delivery_deadline_ = deadline_;
        else
        {
            delivery_deadline_ += interval;
            if (delivery_deadline_ < deadline_) delivery_deadline_ = deadline_;
        }
        return deadline_;
    }

    // Repay as much of the outstanding wall-clock debt as audio can
    // accommodate. Even if delivery must wait, the ideal deadline stays
    // unchanged. There is no frame-debt cap or recovery reanchor.
    time_point limit_recovery(time_point now, std::chrono::milliseconds budget)
    {
        const auto earliest = now - budget;
        const auto next = delivery_deadline_ - budget;
        delivery_deadline_ = next > earliest ? next : earliest;
        if (delivery_deadline_ < deadline_) delivery_deadline_ = deadline_;
        return delivery_deadline_;
    }

    // Legacy only. The new pacer never calls complete().
    void complete(time_point now, bool legacy)
    {
        if (legacy) reset(now);
    }

private:
    time_point frame_begin_{};
    time_point deadline_{};
    time_point delivery_deadline_{};
    uint64_t remainder_ = 0;
};
