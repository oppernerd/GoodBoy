#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

// Host-only, stereo waveform-similarity overlap/add. Input and output
// have the SAME sample rate, and every grain is read at unity pitch.
// Changing the distance between successive source grains adjusts tempo.
// All access is serialized by the SDL audio stream lock. No heap work,
// guest clocks, network state, SDL calls or blocking inside this class.
class host_audio_stretch
{
public:
    static constexpr unsigned sample_rate = 48000;
    static constexpr unsigned hop = 480;       // 10 ms output advance
    static constexpr unsigned grain = 2 * hop; // 20 ms, 50% overlap
    static constexpr unsigned search = 480;   // +/- 10 ms phase alignment
    static constexpr unsigned capacity = 32768;
    static constexpr unsigned prime_frames = 3200; // 4 native PCM blocks
    static constexpr double normal_reserve = 0.050;
    static constexpr double adaptive_reserve = 0.070;
    // The ring coordinate excludes omitted PCM. Source age must instead
    // use the actual emulated sample coordinate, including omissions.
    static constexpr unsigned max_source_age = sample_rate * 150 / 1000;
    static constexpr unsigned target_source_age = sample_rate * 80 / 1000;

    void reset() { *this = {}; }

    void produced(unsigned frames) { native_frames_ += frames; }

    bool can_push(unsigned frames) const
    {
        // Retain a short history behind the logical input position for
        // similarity searches. Never overwrite still-unconsumed input.
        return frames <= capacity &&
            queued_frames() + frames + grain + 2 * search <= capacity;
    }

    bool push(const float* pcm, unsigned frames)
    {
        if (!can_push(frames)) return false;
        const unsigned at = unsigned(write_ & (capacity - 1));
        const unsigned first = std::min(frames, capacity - at);
        std::memcpy(input_ + 2 * at, pcm, first * 2 * sizeof(float));
        std::memcpy(input_, pcm + 2 * first, (frames - first) * 2 * sizeof(float));
        // produced(frames) precedes push(), even when intervening
        // native blocks were omitted. A tag is one native sample frame,
        // not an SDL output frame or a position in the compact FIFO.
        const uint64_t source_start = native_frames_ - frames;
        for (unsigned i = 0; i < first; ++i)
            source_position_[at + i] = source_start + i;
        for (unsigned i = first; i < frames; ++i)
            source_position_[i - first] = source_start + i;
        write_ += frames;
        return true;
    }

    // Explicit host-device latency recovery only. Retire the oldest
    // unplayed input while preserving one complete grain of look-ahead.
    // Keep an already rendered partial hop and the overlap tail: the
    // next ordinary WSOLA hop naturally crossfades into the new position.
    // Neither native production nor physical output counters advance.
    unsigned discard_stale(unsigned frames)
    {
        const unsigned available = unsigned(std::max(0.0, queued_frames() - grain));
        const unsigned n = std::min(frames, available);
        cursor_ += n;
        return n;
    }

    // Age of the next analysis position in the guest PCM timeline.
    // The same number of retained frames can represent very different
    // spans of emulated time when fresh blocks have been dropped.
    uint64_t source_age_frames() const
    {
        if (write_ == 0 || cursor_ >= double(write_)) return 0;
        return source_age_at(uint64_t(cursor_));
    }

    bool source_expired() const { return source_age_frames() > max_source_age; }

    // Only intervene on an actual source-time overrun. Normally WSOLA
    // and the selective catch-up splice are unchanged. Keep one grain
    // of look-ahead; the usual overlap blends a jump into recent PCM.
    unsigned trim_source_age()
    {
        if (!source_expired() || write_ < grain) return 0;
        const uint64_t first = uint64_t(cursor_);
        const uint64_t latest = write_ - grain;
        if (first >= latest) return 0;
        uint64_t lo = first, hi = latest;
        while (lo < hi)
        {
            const uint64_t mid = lo + (hi - lo) / 2;
            if (source_age_at(mid) > target_source_age) lo = mid + 1;
            else hi = mid;
        }
        // Never move backwards or alter native/output frame counts.
        const auto count = unsigned(std::max(0.0, double(lo) - cursor_));
        cursor_ = std::max(cursor_, double(lo));
        return count;
    }

    // Last chosen source sample handed to the device (before device
    // buffering). A WSOLA overlap may also contain the preceding tail.
    bool has_rendered_source() const { return rendered_source_ != no_source; }
    uint64_t rendered_source_age() const
    {
        return has_rendered_source() ? native_frames_ - rendered_source_ : 0;
    }

    double queued_frames() const { return std::max(0.0, double(write_) - cursor_); }
    double reserve_seconds() const { return adapting_ ? adaptive_reserve : normal_reserve; }
    double queue_seconds() const { return queued_frames() / sample_rate; }
    double measured_speed() const { return measured_; }
    double tempo() const { return rate_; }
    double consumed_frames() const { return cursor_; }
    uint64_t native_frames() const { return native_frames_; }
    uint64_t output_frames() const { return output_frames_; }
    uint64_t aligned_grains() const { return aligned_grains_; }
    uint64_t direct_grains() const { return direct_grains_; }
    uint64_t held_grains() const { return held_grains_; }
    bool adapting() const { return adapting_; }

    // SDL requests arbitrary sizes. Preserve the partial rendered hop so
    // request boundaries can never cause repeated/dropped PCM or clicks.
    void render(float* output, unsigned frames)
    {
        while (frames)
        {
            if (pending_at_ == hop) make_hop();
            const unsigned n = std::min(frames, hop - pending_at_);
            std::memcpy(output, pending_ + 2 * pending_at_, n * 2 * sizeof(float));
            rendered_source_ = pending_sources_[pending_at_ + n - 1];
            output += 2 * n;
            pending_at_ += n;
            output_frames_ += n;
            frames -= n;
        }
    }

private:
    // Power-of-two ring and absolute source positions. Cursor is the
    // ideal analysis position; MATCH SEARCH OFFSETS NEVER accumulate
    // into it, which keeps the average tempo tied to actual production.
    float input_[capacity * 2]{};
    uint64_t source_position_[capacity]{};
    static constexpr uint64_t no_source = UINT64_MAX;
    uint64_t pending_sources_[hop]{};
    uint64_t rendered_source_ = no_source;
    float tail_[hop * 2]{};
    float pending_[hop * 2]{};
    uint64_t write_ = 0, native_frames_ = 0, output_frames_ = 0;
    uint64_t last_start_ = 0, last_produced_ = 0;
    uint64_t aligned_grains_ = 0, direct_grains_ = 0, held_grains_ = 0;
    double cursor_ = 0.0, measured_ = 1.0, rate_ = 1.0;
    double gain_ = 1.0, normal_time_ = 0.0, slow_time_ = 0.0;
    unsigned pending_at_ = hop, quiet_hops_ = 0;
    bool have_tail_ = false, adapting_ = false;
    static constexpr unsigned speed_window = 20; // 200 ms of device time
    uint64_t speed_history_[speed_window]{};
    unsigned history_index_ = 0, history_count_ = 0;

    static double clamp(double x, double lo, double hi)
    {
        return x < lo ? lo : (x > hi ? hi : x);
    }

    uint64_t source_age_at(uint64_t frame) const
    {
        return native_frames_ - source_position_[frame & (capacity - 1)];
    }

    const float* sample(uint64_t frame) const
    {
        return input_ + 2 * (frame & (capacity - 1));
    }

    // Estimate production against samples requested by the physical
    // audio consumer, not producer callbacks or peer timestamps. Use
    // every native block, even those omitted during actual catch-up.
    // The full window spans 12 native blocks at normal speed.
    void update_rate()
    {
        if (!have_tail_)
        {
            for (auto& h : speed_history_) h = native_frames_;
            last_produced_ = native_frames_;
        }
        if (native_frames_ != last_produced_) quiet_hops_ = 0;
        else if (quiet_hops_ < 1000) ++quiet_hops_;
        last_produced_ = native_frames_;

        const uint64_t old = speed_history_[history_index_];
        speed_history_[history_index_] = native_frames_;
        if (++history_index_ == speed_window) history_index_ = 0;
        if (history_count_ < speed_window) ++history_count_;
        else
        {
            const double observed = clamp(double(native_frames_ - old) /
                (hop * speed_window), 0.0, 1.5);
            measured_ += (observed - measured_) * 0.25;
        }

        const double reserve = queue_seconds();
        slow_time_ = measured_ < 0.965 ? slow_time_ + double(hop) / sample_rate : 0.0;
        if (slow_time_ >= 0.070 || reserve < 0.028 || quiet_hops_ > 5)
        {
            adapting_ = true;
            normal_time_ = 0.0;
        }
        else if (adapting_ && measured_ >= 0.985 &&
            reserve >= 0.043 && reserve <= 0.080)
        {
            normal_time_ += double(hop) / sample_rate;
            if (normal_time_ >= 0.35) adapting_ = false;
        }
        else normal_time_ = 0.0;

        // Normal cadence and a healthy queue: zero DSP rate correction
        // and a direct, bit-exact copy. Correct sustained clock/queue
        // drift in tempo, never through a resampler frequency ratio.
        const double reserve_target = reserve_seconds();
        double wanted = 1.0;
        if (adapting_ || reserve > 0.075)
            wanted = clamp(std::min(measured_, 1.0) + 5.0 * (reserve - reserve_target), 0.0, 1.12);
        else if (reserve < 0.033)
            wanted = clamp(1.0 + 5.0 * (reserve - 0.033), 0.0, 1.0);

        // A producer can suddenly stop without any notification. Use
        // the actual available input to protect the look-ahead; at
        // zero progress repeat a waveform-aligned grain, not silence.
        const double available = std::max(0.0, queued_frames() - grain);
        const double guard = clamp(available / (1.25 * hop), 0.0, 1.12);
        wanted = std::min(wanted, guard);
        rate_ += clamp(wanted - rate_, -0.22, 0.10);
        rate_ = clamp(rate_, 0.0, 1.12);
        // Long, truly zero-throughput stops cannot reveal future sound.
        // Fade the last texture after 300 ms rather than play a stuck
        // tone indefinitely, and fade in when new PCM arrives.
        const double gain_target = quiet_hops_ > 30 ? 0.0 : 1.0;
        gain_ += clamp(gain_target - gain_, -0.1, 0.2);
    }

    // Joint stereo normalized squared error, decimated for coarse
    // search. Squaring differences preserves stereo-phase alignment;
    // a tiny distance penalty breaks ties in favor of the ideal tempo.
    double mismatch(uint64_t start, uint64_t center, unsigned stride) const
    {
        double err = 0.0, energy = 0.0;
        for (unsigned i = 0; i < hop; i += stride)
        {
            const auto* p = sample(start + i);
            const float l = tail_[2 * i], r = tail_[2 * i + 1];
            const float dl = l - p[0], dr = r - p[1];
            err += dl * dl + dr * dr;
            energy += l * l + r * r + p[0] * p[0] + p[1] * p[1];
        }
        const double distance = double(start > center ? start - center : center - start);
        return err / (energy + 1e-12) + 0.001 * distance / search;
    }

    uint64_t align(uint64_t center, uint64_t oldest, uint64_t latest) const
    {
        uint64_t low = center > search ? center - search : 0;
        low = std::max(low, oldest);
        const uint64_t high = std::min(center + search, latest);
        uint64_t best = center;
        double score = mismatch(center, center, 8);
        for (uint64_t at = low; at <= high; at += 4)
        {
            const double e = mismatch(at, center, 8);
            if (e < score) { score = e; best = at; }
        }
        // Refine to single-sample alignment, not a resampled waveform.
        const uint64_t lo = best > 4 ? std::max(low, best - 4) : low;
        const uint64_t hi = std::min(high, best + 4);
        score = mismatch(best, center, 2);
        for (uint64_t at = lo; at <= hi; ++at)
        {
            const double e = mismatch(at, center, 2);
            if (e < score) { score = e; best = at; }
        }
        return best;
    }

    void make_hop()
    {
        pending_at_ = 0;
        if (write_ < grain)
        {
            // Device is normally started only after prime_frames.
            std::fill(pending_, pending_ + 2 * hop, 0.0f);
            std::fill(pending_sources_, pending_sources_ + hop, no_source);
            return;
        }
        update_rate();
        const uint64_t oldest = write_ > capacity ? write_ - capacity : 0;
        const uint64_t latest = write_ - grain;
        // Never skip ahead because the producer has been fast; the
        // existing catch-up policy owns intentional PCM omissions.
        cursor_ = clamp(cursor_, double(oldest), double(latest));
        const uint64_t center = uint64_t(cursor_ + 0.5);
        uint64_t start = center;
        bool direct = !have_tail_;
        if (have_tail_)
        {
            const uint64_t consecutive = last_start_ + hop;
            const uint64_t offset = consecutive > center ?
                consecutive - center : center - consecutive;
            // Keep the normal path bit exact until a real timing
            // correction is needed. Match at unity sample spacing.
            direct = consecutive >= oldest && consecutive <= latest &&
                offset <= (std::abs(rate_ - 1.0) < 0.0001 ? 64u : 8u);
            start = direct ? consecutive : align(center, oldest, latest);
        }
        if (direct) ++direct_grains_; else ++aligned_grains_;

        // Apply gain continuously across each grain, including the
        // fade to/from a deliberately inaudible long zero-input hold.
        for (unsigned i = 0; i < hop; ++i)
        {
            const auto* p = sample(start + i);
            pending_sources_[i] = source_position_[(start + i) & (capacity - 1)];
            if (direct)
            {
                pending_[2*i] = p[0];
                pending_[2*i+1] = p[1];
            }
            else
            {
                const float f = float(i) / float(hop - 1);
                pending_[2*i] = tail_[2*i] + (p[0] - tail_[2*i]) * f;
                pending_[2*i+1] = tail_[2*i+1] + (p[1] - tail_[2*i+1]) * f;
            }
            const auto* next = sample(start + hop + i);
            tail_[2*i] = next[0];
            tail_[2*i+1] = next[1];
            const float g = float(last_gain_ + (gain_ - last_gain_) * double(i) / (hop - 1));
            pending_[2*i] *= g;
            pending_[2*i+1] *= g;
        }
        last_gain_ = gain_;
        have_tail_ = true;
        last_start_ = start;
        const double next = std::min(double(latest), cursor_ + hop * rate_);
        if (next - cursor_ < hop * 0.01) ++held_grains_;
        cursor_ = next;
    }

    double last_gain_ = 1.0;
};
