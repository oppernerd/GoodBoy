#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>
#include <utility>

// Worker-owned, process-local hardware snapshots. No disk format, ROM
// image, host timing state, cache or quiet-path certificate is stored.
class rewind_history
{
public:
	static constexpr int default_seconds = 0, max_seconds = 30;
	static constexpr std::size_t max_bytes = 128u * 1024u * 1024u;
	using payload = std::vector<uint8_t>;

	void configure(unsigned seconds, unsigned frames_per_second = 60)
	{
		// Round the selected hardware rate upward (60 normally, 62 on SGB1).
		limit_ = seconds ? (std::min)(seconds, unsigned(max_seconds)) * frames_per_second + 1u : 0;
		trim();
	}
	bool enabled() const { return limit_ != 0; }
	unsigned available() const { return frames_.empty() ? 0u : unsigned(frames_.size() - 1); }
	std::size_t payload_size() const { return frames_.empty() ? 0 : frames_.back().size(); }
	std::size_t bytes() const { return bytes_; }
	void clear() { frames_.clear(); bytes_ = 0; }

	bool push(payload&& frame)
	{
		if (!enabled()) return false;
		if (frame.empty() || frame.capacity() > max_bytes)
		{
			clear();
			return false;
		}
		while (!frames_.empty() && (frames_.size() >= limit_ || frame.capacity() > max_bytes - bytes_))
			drop_oldest();
		frames_.push_back(std::move(frame));
		bytes_ += frames_.back().capacity();
		return true;
	}
	// The newest entry describes the present frame. Peek at the older
	// target without restoring intermediate frames; only commit after
	// that payload is successfully restored. Clamp at the oldest frame.
	payload* previous(unsigned steps = 1)
	{
		steps = (std::min)(steps, available());
		return steps ? &frames_[frames_.size() - 1 - steps] : nullptr;
	}
	void commit_step(unsigned steps = 1)
	{
		steps = (std::min)(steps, available());
		while (steps)
		{
			bytes_ -= frames_.back().capacity();
			frames_.pop_back();
			--steps;
		}
	}
private:
	std::deque<payload> frames_;
	std::size_t limit_ = 0, bytes_ = 0;
	void drop_oldest()
	{
		bytes_ -= frames_.front().capacity();
		frames_.pop_front();
	}
	void trim()
	{
		while (frames_.size() > limit_) drop_oldest();
	}
};
