#pragma once

#include <chrono>
#include <cstdint>

// Worker-only, host audio lifecycle. A genuine consumer fault plus a
// substantial frame catch-up can leave downstream audio queued even
// after GoodBoy's native FIFO is healthy. Refresh the device once, only
// after actual native production and SDL pulls have settled.
class host_audio_post_catchup
{
public:
    using clock = std::chrono::steady_clock;
    using time_point = clock::time_point;
    static constexpr auto settle_window = std::chrono::milliseconds(500);
    static constexpr auto fault_lifetime = std::chrono::seconds(2);
    static constexpr unsigned sample_rate = 48000;

    void fault(time_point now, bool catching_up)
    {
        fault_seen_ = true;
        last_fault_ = now;
        saw_catchup_ |= catching_up;
        window_started_ = false;
        previous_settled_ = false;
    }

    // True is permission to refresh the device, subject to the existing
    // watchdog reopen cooldown. Normal frame catch-up without an audio
    // fault never arms this path.
    bool observe(time_point now, unsigned frames, bool catching_up,
        bool trimming, uint32_t good_pulls, uint32_t bad_pulls, uint64_t rendered)
    {
        if (!fault_seen_) return false;
        if (catching_up)
        {
            saw_catchup_ = true;
            window_started_ = previous_settled_ = false;
            return false;
        }
        if (!saw_catchup_)
        {
            // Do not attribute an unrelated future recovery to an old
            // short consumer glitch that happened during normal speed.
            if (now - last_fault_ >= fault_lifetime) *this = {};
            return false;
        }

        // A stall/peer gate or resumed catch-up is not a settled producer.
        if (trimming || !frames)
        {
            window_started_ = previous_settled_ = false;
            return false;
        }

        if (!window_started_ || now - previous_ >= settle_window ||
            bad_pulls != window_bad_)
        {
            window_started_ = true;
            previous_settled_ = false;
            start_ = previous_ = now;
            frames_ = 0;
            window_good_ = good_pulls;
            window_bad_ = bad_pulls;
            window_rendered_ = rendered;
            return false;
        }
        previous_ = now;
        frames_ += frames;
        const auto elapsed = now - start_;
        if (elapsed < settle_window) return false;

        const double seconds = std::chrono::duration<double>(elapsed).count();
        const double producer = double(frames_) / (sample_rate * seconds);
        const double consumer = double(rendered - window_rendered_) / (sample_rate * seconds);
        const bool settled = producer >= .94 && producer <= 1.06 &&
            good_pulls != window_good_ && consumer >= .80 && consumer <= 1.20;
        // Require two complete healthy half-second windows. One average
        // could conceal a transition from overspeed to slowdown.
        const bool ready = settled && previous_settled_;
        previous_settled_ = settled;
        start_ = now;
        frames_ = 0;
        window_good_ = good_pulls;
        window_bad_ = bad_pulls;
        window_rendered_ = rendered;
        return ready;
    }

    bool armed() const { return fault_seen_; }

    void completed() { *this = {}; }

private:
    bool fault_seen_ = false, saw_catchup_ = false, window_started_ = false;
    bool previous_settled_ = false;
    time_point last_fault_{}, start_{}, previous_{};
    uint64_t frames_ = 0, window_rendered_ = 0;
    uint32_t window_good_ = 0, window_bad_ = 0;
};
