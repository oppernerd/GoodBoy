#pragma once

// Host playback only. Seconds here refer to the audio input queue, not
// to the Game Boy divider, sample accumulator or channel clocks.
struct host_audio_pacer
{
    static constexpr double base_target = 0.040;
    static constexpr double max_target = 0.100;
    static constexpr double max_correction = 0.005;
    static constexpr double slew_per_second = 0.001;

    double target = base_target;
    double filtered = base_target;
    double integral = 0.0;
    double correction = 0.0;
    double quiet_time = 0.0;
    double recovery_cooldown = 0.0;
    unsigned empty_blocks = 0;
    bool recovery_armed = true;

    static double clamp(double value, double low, double high)
    {
        return value < low ? low : (value > high ? high : value);
    }

    // measured_before is queued input audio before the next block is
    // submitted. wall_gap is the actual monotonic time between blocks.
    // Return true only if a depleted queue warrants re-priming.
    bool observe(double measured_before, double dt, double wall_gap)
    {
        if (measured_before < 0.0 || dt <= 0.0 || wall_gap < 0.0)
            return false;

        recovery_cooldown = clamp(recovery_cooldown - dt, 0.0, 2.0);
        const double lateness = wall_gap - dt;
        if (lateness > 0.006)
        {
            quiet_time = 0.0;
            // A debugger or link pause is not a permanent sample-rate error.
            // For a large discontinuity, use a modest recovery margin;
            // for ordinary jitter, remember the extra time that was needed.
            const double margin = wall_gap > 0.250 ? 0.020 : lateness + 0.008;
            const double wanted = clamp(base_target + margin, base_target, max_target);
            // Do not chase ordinary bursty delivery when there is still
            // ample input reserve. Large gaps or a low reserve merit margin.
            if ((measured_before < 0.008 || wall_gap >= 2.0 * dt) &&
                wanted > target) target = wanted;
        }
        else
        {
            quiet_time = clamp(quiet_time + dt, 0.0, 6.0);
            // Release temporary latency only after delivery has settled
            // and there is a usable reserve. This does not rearm the
            // separate underrun recovery latch any earlier.
            if (quiet_time >= 0.750 && measured_before >= 0.012)
                target = clamp(target - 0.012 * dt, base_target, max_target);
            if (quiet_time >= 5.0 && measured_before >= 0.012)
                recovery_armed = true;
        }

        if (measured_before == 0.0)
        {
            if (empty_blocks < 3) ++empty_blocks;
        }
        else
            empty_blocks = 0;

        // A zero input queue alone is not proof of a device underrun.
        // Demand a significant host gap or repeated depletion; throttle
        // recovery so a slow machine cannot enter a pause/resume loop.
        const bool depleted = measured_before == 0.0 &&
            (wall_gap >= 2.0 * dt || empty_blocks >= 3);
        return depleted && recovery_armed && recovery_cooldown <= 0.0;
    }

    void begin_recovery()
    {
        if (target < 0.060) target = 0.060;
        quiet_time = 0.0;
        recovery_cooldown = 2.0;
        recovery_armed = false;
        empty_blocks = 0;
        filtered = target;
        integral = 0.0;
        // Keep the current frequency correction continuous through recovery.
    }

    double prime_seconds() const
    {
        return target + 0.010; // 50 ms normally; bounded at 110 ms.
    }

    double update(double queue_seconds, double dt)
    {
        if (queue_seconds < 0.0 || dt <= 0.0)
            return 1.0 + correction;

        // Same filtered PI feedback and anti-windup as the old controller.
        filtered += (queue_seconds - filtered) * (dt / (1.0 + dt));
        const double error = filtered - target;
        const double candidate = clamp(integral + 0.008 * error * dt,
            -max_correction, max_correction);
        const double proposed = 0.18 * error + candidate;
        if (!((proposed > max_correction && error > 0.0) ||
            (proposed < -max_correction && error < 0.0)))
            integral = candidate;

        const double requested = clamp(0.18 * error + integral,
            -max_correction, max_correction);
        const double step = slew_per_second * dt;
        correction += clamp(requested - correction, -step, step);
        correction = clamp(correction, -max_correction, max_correction);
        return 1.0 + correction;
    }
};

// Host PCM only: retain a playback endpoint across skipped output blocks.
// The APU's filtered stereo buffer is never modified by this policy.
struct host_pcm_recovery
{
    bool requested = false;
    bool active = false;
    bool splice_pending = false;
    bool have_endpoint = false;
    float last_left = 0.f;
    float last_right = 0.f;

    // A substantial deficit arms fast recovery until the clock is caught
    // up. A peer can temporarily withhold permission without erasing debt.
    void update(bool substantial, bool allowed)
    {
        requested = requested || substantial;
        active = requested && allowed;
    }

    void caught_up()
    {
        requested = active = false;
        // A pending splice must survive the end of catch-up.
    }

    bool should_discard(bool playing, double queued, double reserve) const
    {
        return active && playing && queued >= reserve;
    }

    void discarded()
    {
        if (have_endpoint) splice_pending = true;
    }

    // Blend from the last submitted stereo endpoint into the next
    // retained block over two milliseconds. No extra samples or latency.
    // This is an endpoint crossfade, not a time-stretch of guest PCM.
    const float* prepare(const float* native, unsigned frames,
                         float* scratch, unsigned fade_frames) const
    {
        if (!splice_pending || !have_endpoint || frames == 0)
            return native;
        if (fade_frames > frames) fade_frames = frames;
        for (unsigned i = 0; i < frames * 2; ++i)
            scratch[i] = native[i];
        if (fade_frames > 1)
        {
            for (unsigned i = 0; i < fade_frames; ++i)
            {
                const float f = float(i) / float(fade_frames - 1);
                scratch[i * 2] = last_left * (1.f - f) + native[i * 2] * f;
                scratch[i * 2 + 1] = last_right * (1.f - f) + native[i * 2 + 1] * f;
            }
        }
        return scratch;
    }

    void submitted(const float* data, unsigned frames)
    {
        if (frames == 0) return;
        last_left = data[frames * 2 - 2];
        last_right = data[frames * 2 - 1];
        have_endpoint = true;
        splice_pending = false;
    }
};
