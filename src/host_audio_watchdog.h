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
    static constexpr auto retry_interval = std::chrono::seconds(2);
    static constexpr unsigned minimum_blocks = 6;

    enum class fault { none, no_output, submission_failed, lock_failed };

    void started(time_point now, uint32_t progress, uint32_t failures)
    {
        progress_ = progress;
        failure_start_ = failures;
        last_observation_ = now;
        blocks_ = 0;
    }

    // Worker only, once per nonempty native PCM block. Require BOTH
    // wall time and continuing producer activity so a guest/link pause
    // or a burst of catch-up frames cannot alone trigger a reopen.
    fault observe(time_point now, uint32_t progress, uint32_t failures)
    {
        if (progress != progress_)
        {
            started(now, progress, failures);
            return fault::none;
        }
        // A whole-process suspension is not 750 ms of observed failure.
        // Begin a fresh window when the worker itself was absent.
        if (!blocks_ || now - last_observation_ >= stall_timeout)
        {
            first_missing_ = now;
            blocks_ = 0;
        }
        last_observation_ = now;
        if (blocks_ < minimum_blocks) ++blocks_;
        if (blocks_ < minimum_blocks || now - first_missing_ < stall_timeout)
            return fault::none;
        return failures != failure_start_ ? fault::submission_failed : fault::no_output;
    }

    // SDL stream-lock failure is a separate host API fault, not a slow
    // emulated producer. The caller only invokes this on nonempty blocks.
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
    uint32_t progress_ = 0, failure_start_ = 0;
    unsigned blocks_ = 0, lock_failures_ = 0;
    time_point last_observation_{}, first_missing_{}, first_lock_failure_{}, next_retry_{time_point::min()};
};
