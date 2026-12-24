#pragma once

#include <chrono>
#include <cstdint>

// Host device liveness only; never use guest clocks, queue depth, tempo,
// audio content or frame debt as a reason to reset a running device.
class host_audio_watchdog
{
public:
    using clock = std::chrono::steady_clock;
    using time_point = clock::time_point;
    static constexpr auto stall_timeout = std::chrono::milliseconds(750);
    static constexpr auto error_window = std::chrono::milliseconds(500);
    static constexpr auto retry_interval = std::chrono::seconds(2);
    static constexpr unsigned minimum_blocks = 6;
    static constexpr unsigned minimum_bad_pulls = 2;
    static constexpr unsigned bad_windows_required = 2;

    // Counts are modulo 2^32. One nonempty callback is either good or
    // bad; multiple reasons for the same bad callback count only once.
    struct counters
    {
        uint32_t good = 0, buffered = 0, bad = 0;
        uint32_t put_failures = 0, length_mismatches = 0, queue_failures = 0;
    };

    enum class fault { none, no_output, submission_failed, length_mismatch,
        queue_query_failed, lock_failed };

    void started(time_point now, counters counts)
    {
        last_observation_ = first_missing_ = window_start_ = now;
        last_progress_ = missing_start_ = window_base_ = counts;
        blocks_ = bad_windows_ = 0;
    }

    // Worker only, once per nonempty native PCM block. Require BOTH
    // wall time and continuing producer activity so a guest/link pause
    // or a burst of catch-up frames cannot alone trigger a reopen.
    fault observe(time_point now, counters counts)
    {
        // A whole-process suspension is not observed device failure.
        if (now - last_observation_ >= stall_timeout)
        {
            started(now, counts);
            return fault::none;
        }
        last_observation_ = now;

        if (counts.good != last_progress_.good ||
            counts.buffered != last_progress_.buffered)
        {
            last_progress_ = missing_start_ = counts;
            blocks_ = 0;
        }
        else
        {
            if (!blocks_) first_missing_ = now;
            if (blocks_ < minimum_blocks) ++blocks_;
            if (blocks_ >= minimum_blocks && now - first_missing_ >= stall_timeout)
                return error_reason(counts, missing_start_);
        }

        // Separate sustained-error detector: a successful submission
        // does NOT erase intermittent failures. Require two consecutive
        // half-second windows with >=2 bad nonempty pulls and >=10% bad.
        // Buffered-only pulls prove liveness but don't dilute this ratio.
        if (now - window_start_ >= error_window)
        {
            const uint32_t good = counts.good - window_base_.good;
            const uint32_t bad = counts.bad - window_base_.bad;
            const auto reason = error_reason(counts, window_base_);
            if (bad >= minimum_bad_pulls && uint64_t(bad) * 9 >= good)
            {
                if (bad_windows_ < bad_windows_required) ++bad_windows_;
            }
            else bad_windows_ = 0;
            window_start_ = now;
            window_base_ = counts;
            if (bad_windows_ >= bad_windows_required) return reason;
        }
        return fault::none;
    }

    fault lock_failed(time_point now)
    {
        if (!lock_failures_) first_lock_failure_ = now;
        if (lock_failures_ < minimum_blocks) ++lock_failures_;
        return lock_failures_ >= minimum_blocks && now - first_lock_failure_ >= stall_timeout
            ? fault::lock_failed : fault::none;
    }

    void lock_succeeded() { lock_failures_ = 0; }

    bool retry_due(time_point now) const { return now >= next_retry_; }
    void attempted(time_point now) { next_retry_ = now + retry_interval; }

private:
    static fault error_reason(counters counts, counters from)
    {
        if (counts.length_mismatches != from.length_mismatches) return fault::length_mismatch;
        if (counts.put_failures != from.put_failures) return fault::submission_failed;
        if (counts.queue_failures != from.queue_failures) return fault::queue_query_failed;
        return fault::no_output;
    }

    counters last_progress_{}, missing_start_{}, window_base_{};
    unsigned blocks_ = 0, lock_failures_ = 0, bad_windows_ = 0;
    time_point last_observation_{}, first_missing_{}, window_start_{},
        first_lock_failure_{}, next_retry_{time_point::min()};
};
