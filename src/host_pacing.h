#pragma once

#include <atomic>
#include <chrono>
#include <optional>
#include <string_view>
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

	static constexpr uint64_t default_recovery_overspeed = 15;

	// Nonnegative decimal percentage points above nominal speed.
	// Extremely large values saturate safely; the clock cannot represent
	// a delivery interval shorter than one nanosecond.
	static std::optional<uint64_t> parse_recovery_overspeed(std::string_view value)
	{
		if (value.empty()) return std::nullopt;
		uint64_t percent = 0;
		for (char c : value)
		{
			if (c < '0' || c > '9') return std::nullopt;
			const uint64_t digit = static_cast<uint64_t>(c - '0');
			if (percent > (UINT64_MAX - digit) / 10)
				percent = UINT64_MAX;
			else
				percent = percent * 10 + digit;
		}
		return percent;
	}

	bool configure_recovery_overspeed(const char* value)
	{
		const auto percent = value && *value ? parse_recovery_overspeed(value) :
			std::optional<uint64_t>(default_recovery_overspeed);
		set_recovery_overspeed(percent.value_or(default_recovery_overspeed));
		return percent.has_value();
	}

	void set_recovery_overspeed(uint64_t percent)
	{
		recovery_overspeed_ = percent;
		minimum_interval_ = recovery_interval(percent, clock_rate_);
	}

	// Only change the oscillator across cartridge epochs, before reset.
	void set_clock_rate(uint64_t hz)
	{
		clock_rate_ = hz;
		minimum_interval_ = recovery_interval(recovery_overspeed_, clock_rate_);
	}
	uint64_t recovery_overspeed() const { return recovery_overspeed_; }

	static constexpr std::chrono::nanoseconds recovery_interval(uint64_t percent, uint64_t hz = clocks_per_second)
	{
		constexpr uint64_t numerator = frame_numerator * 100;
		// Beyond this representable rate, avoid overflow and round up to 1 ns.
		if (percent >= numerator / hz)
			return std::chrono::nanoseconds(1);
		const uint64_t denominator = hz * (100 + percent);
		return std::chrono::nanoseconds(1 + (numerator - 1) / denominator);
	}

	// Establish a wall-clock epoch once, before the first guest frame.
	void reset(time_point now)
	{
		deadline_ = delivery_deadline_ = last_release_ = now;
		remainder_ = 0;
	}

	time_point deadline() const { return deadline_; }

	time_point target(time_point now)
	{
		// Exactly one frame of guest time has elapsed. Carry fractional
		// nanoseconds indefinitely; neither host lateness nor peer waits
		// change the ideal wall-clock deadline or its fractional phase.
		const uint64_t numerator = frame_numerator + remainder_;
		const auto interval = std::chrono::nanoseconds(numerator / clock_rate_);
		frame_interval_ = interval;
		deadline_ += interval;
		remainder_ = numerator % clock_rate_;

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
		// The rate floor is based on actual release, not stale scheduled
		// delivery time: a long host/peer stall cannot bank burst credit.
		// Audio and peer budgets can be stricter than the configured cap.
		auto permitted_interval = frame_interval_ - budget;
		if (permitted_interval < minimum_interval_)
			permitted_interval = minimum_interval_;
		return constrain_delivery(delivery_deadline_, permitted_interval);
	}

	// Keep the cadence bound on the final frame of recovery too, even
	// if its ideal target is now in the future. No change to that target.
	time_point limit_delivery(time_point desired)
	{
		return constrain_delivery(desired, minimum_interval_);
	}

	// Record actual completion of host sleep AND peer service, not a
	// scheduled deadline. This is delivery state only, never a reanchor.
	void frame_released(time_point now) { last_release_ = now; }

private:
	time_point constrain_delivery(time_point desired, std::chrono::nanoseconds interval)
	{
		const auto earliest = last_release_ + interval;
		if (desired < earliest) desired = earliest;
		if (delivery_deadline_ < desired) delivery_deadline_ = desired;
		return desired;
	}

	uint64_t clock_rate_ = clocks_per_second;
	uint64_t recovery_overspeed_ = default_recovery_overspeed;
	std::chrono::nanoseconds minimum_interval_ = recovery_interval(default_recovery_overspeed);
	std::chrono::nanoseconds frame_interval_{};
	time_point deadline_{};
	time_point delivery_deadline_{};
	time_point last_release_{};
	uint64_t remainder_ = 0;
};


// Intentional fast-forward is a separate host delivery epoch. Do not
// bank catch-up debt or change the normal pacer's recovery cap.
class host_fast_forward_pacer
{
public:
	using time_point = host_frame_pacer::time_point;
	static constexpr int default_speed = 2, min_speed = 2, max_speed = 16;

	void reset(time_point now, unsigned speed, uint64_t hz = host_frame_pacer::clocks_per_second)
	{
		deadline_ = now;
		remainder_ = 0;
		denominator_ = hz * speed;
	}

	time_point target(time_point now)
	{
		const uint64_t numerator = host_frame_pacer::frame_numerator + remainder_;
		deadline_ += std::chrono::nanoseconds(numerator / denominator_);
		remainder_ = numerator % denominator_;
		// A host stall is not a request for an accelerated burst.
		if (deadline_ < now) deadline_ = now;
		return deadline_;
	}

private:
	time_point deadline_{};
	uint64_t remainder_ = 0;
	uint64_t denominator_ = host_frame_pacer::clocks_per_second * default_speed;
};

// One host preference crosses the UI/worker boundary. The UI never
// touches delivery state; the worker samples it at completed frames
// (and at cartridge start). Updating the cap does not reset the epoch.
class host_recovery_setting
{
public:
	void publish(uint64_t percent) { value_.store(percent, std::memory_order_relaxed); }

	void apply(host_frame_pacer& pacer) const
	{
		const auto percent = value_.load(std::memory_order_relaxed);
		if (percent != pacer.recovery_overspeed()) pacer.set_recovery_overspeed(percent);
	}

private:
	std::atomic<uint64_t> value_{host_frame_pacer::default_recovery_overspeed};
};
