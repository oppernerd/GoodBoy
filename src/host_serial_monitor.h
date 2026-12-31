#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

// Host-only log. The emulation worker writes at the existing serial output
// aperture; the UI reads independent snapshots, even while the guest is paused.
// Never serialize this buffer or use it to drive a guest clock or device.
class host_serial_monitor
{
public:
	static constexpr size_t capacity = 64 * 1024;
	struct snapshot
	{
		std::string bytes;
		uint64_t revision = 0;
		bool truncated = false;
	};

	void append(uint8_t byte)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		bytes_[next_] = char(byte);
		next_ = (next_ + 1) % capacity;
		if (size_ < capacity) ++size_;
		else truncated_ = true;
		++revision_;
	}

	bool read(snapshot& out)
	{
		// Reserve before taking the lock so growing the UI's buffer never
		// allocates while the worker is waiting to append a byte.
		out.bytes.reserve(capacity);
		std::lock_guard<std::mutex> lock(mutex_);
		if (out.revision == revision_) return false;
		out.bytes.resize(size_);
		const size_t first = (next_ + capacity - size_) % capacity;
		const size_t tail = (std::min)(size_, capacity - first);
		std::memcpy(out.bytes.data(), bytes_.data() + first, tail);
		std::memcpy(out.bytes.data() + tail, bytes_.data(), size_ - tail);
		out.revision = revision_;
		out.truncated = truncated_;
		return true;
	}

	void clear()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		next_ = size_ = 0;
		truncated_ = false;
		++revision_;
	}

	// Render text safely even for arbitrary binary serial data. Preserve
	// line breaks and escape non-ASCII/control bytes (including embedded NUL).
	static std::string display_text(const std::string& bytes)
	{
		std::string text;
		text.reserve(bytes.size());
		constexpr char hex[] = "0123456789ABCDEF";
		for (size_t i = 0; i < bytes.size(); ++i)
		{
			const auto byte = static_cast<uint8_t>(bytes[i]);
			if (byte == '\r')
			{
				text += '\n';
				if (i + 1 < bytes.size() && bytes[i + 1] == '\n') ++i;
			}
			else if (byte == '\n' || byte == '\t' || (byte >= 0x20 && byte <= 0x7E)) text += char(byte);
			else
			{
				text += "\\x";
				text += hex[byte >> 4];
				text += hex[byte & 15];
			}
		}
		return text;
	}

private:
	std::mutex mutex_;
	std::array<char, capacity> bytes_{};
	size_t next_ = 0, size_ = 0;
	uint64_t revision_ = 1;
	bool truncated_ = false;
};
