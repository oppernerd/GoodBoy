#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>

// The UI publishes one effective gain; the playback callback samples
// it once per pull. Neither the guest mixer nor queue pacing is affected.
class host_audio_output
{
	std::atomic<int> gain_percent{100};

public:
	void set(int volume, bool muted)
	{
		gain_percent.store(muted ? 0 : (std::clamp)(volume, 0, 100),
			std::memory_order_relaxed);
	}

	int gain() const { return gain_percent.load(std::memory_order_relaxed); }

	static void apply(float* samples, std::size_t count, int volume)
	{
		if (volume == 100) return; // bit-identical default PCM
		if (volume == 0) { std::fill_n(samples, count, 0.f); return; }
		const float factor = float(volume) / 100.f;
		for (std::size_t i = 0; i < count; ++i) samples[i] *= factor;
	}
};
