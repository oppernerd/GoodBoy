#pragma once
#include <chrono>

// A host-only interval, never a guest clock or RTC source. The worker
// checks it after ordinary eligible frames. Pauses/ineligible periods
// discard timing debt; one failed automatic write suspends retries until
// a successful manual checkpoint, changed interval, or new session.
class host_battery_checkpoint
{
public:
	using clock = std::chrono::steady_clock;
	static constexpr int max_seconds = 600;
	void configure(int seconds)
	{
		if (seconds == seconds_) return;
		seconds_ = seconds;
		reset_session();
	}
	int seconds() const { return seconds_; }
	bool enabled() const { return seconds_ > 0 && !failed_; }
	void defer() { deadline_ = {}; }
	void reset_session() { defer(); failed_ = false; }
	bool due(clock::time_point now)
	{
		if (!enabled()) return false;
		if (deadline_ == clock::time_point{}) deadline_ = now + std::chrono::seconds(seconds_);
		return now >= deadline_;
	}
	void attempted(clock::time_point now, bool success)
	{
		failed_ = !success;
		deadline_ = now + std::chrono::seconds(seconds_);
	}
private:
	int seconds_ = 0;
	bool failed_ = false;
	clock::time_point deadline_{};
};
