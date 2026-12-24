#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include "host_audio_stretch.h"

// Host-only virtual consumer. Account for time that the audio device
// didn't request output, and retire expired FIFO input, never guest time.
// All accesses are serialized by the existing SDL stream lock.
class host_audio_stall_recovery
{
public:
    using clock = std::chrono::steady_clock;
    using time_point = clock::time_point;
    static constexpr unsigned minimum_grace = host_audio_stretch::sample_rate * 60 / 1000;
    static constexpr unsigned initial_grace = host_audio_stretch::sample_rate / 5;

    void start(time_point now, uint64_t rendered)
    {
        last_ = now;
        rendered_ = rendered;
        debt_ = 0;
        grace_ = initial_grace;
        running_ = true;
        active_ = false;
    }

    // Allow normal batching/large device buffers, not just 10ms pulls.
    // Learn the request quantum after servicing a healthy pull.
    void note_pull(unsigned frames)
    {
        if (running_ && !active_ && frames)
            grace_ = std::max(minimum_grace,
                std::min(host_audio_stretch::capacity, 2u * std::min(frames, host_audio_stretch::capacity)));
    }

    // incoming is a native PCM block about to be offered by the worker.
    // Reserve room for it by skipping OLDER PCM, instead of keeping a
    // stale full queue and discarding the newest block.
    unsigned trim(time_point now, host_audio_stretch& audio, unsigned incoming = 0)
    {
        if (!running_) return 0;
        const double elapsed = std::chrono::duration<double>(now - last_).count();
        const auto rendered = audio.output_frames();
        const auto progress = rendered - rendered_;
        last_ = now;
        rendered_ = rendered;
        debt_ = std::clamp(debt_ + std::max(0.0, elapsed) * host_audio_stretch::sample_rate
            - double(progress), -double(grace_), double(host_audio_stretch::capacity));

        const double reserve = audio.reserve_seconds() * host_audio_stretch::sample_rate;
        const double queued = audio.queued_frames();
        // When the real consumer is serving a healthy queue, don't bank
        // small clock drift as future audio debt. Genuine gaps remain
        // detectable and a slower producer alone cannot cause a trim.
        if (!active_ && progress && queued <= reserve + host_audio_stretch::hop && debt_ < grace_)
            debt_ = std::min(debt_, 0.0);
        if (active_ && progress && debt_ <= 0.0) active_ = false;
        if (debt_ >= grace_) active_ = true;
        if (!active_) return 0;

        const double excess = std::max(0.0, queued + incoming - reserve);
        const unsigned budget = unsigned(std::max(0.0, debt_));
        const unsigned count = audio.discard_stale(std::min(budget, unsigned(excess)));
        skipped_ += count;
        debt_ -= count;
        // A missing physical pull with no excess PCM cannot create debt
        // for samples that have not been produced. Forgive unpayable
        // positive debt. This also lets a resumed consumer settle
        // immediately rather than drag the historical stall into catch-up.
        if (queued + incoming - count <= reserve + 1.0)
            debt_ = std::min(debt_, 0.0);
        return count;
    }

    bool active() const { return active_; }
    uint64_t skipped_frames() const { return skipped_; }

private:
    time_point last_{};
    uint64_t rendered_ = 0, skipped_ = 0;
    double debt_ = 0;
    unsigned grace_ = initial_grace;
    bool running_ = false, active_ = false;
};
