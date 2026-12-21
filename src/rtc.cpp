#include "rtc.h"
#include <chrono>
#include <fstream>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <windows.h>
	
uint8_t live[5] = {};
uint8_t latched[5] = {};
uint8_t previous_latch = 0xFF;
using rtc_clock = std::chrono::steady_clock;
// Elapsed divider time, independent of the host-clock sampling anchor.
static uint32_t fractional_clocks = 0;
// The core already counts every T-clock, including HALT/STOP. Borrow its
// frame counter and retain the last observed position instead of polling
// the cartridge oscillator on every scheduler interval.
static const uint32_t* rtc_frame_clock = nullptr;
static uint32_t rtc_frame_cursor = 0;
constexpr uint32_t clocks_per_second = 4194304;

// Disk fractions are unsigned Q0.32 seconds; one emulated T-clock is
// exactly 1024 Q32 units. Nanoseconds round-trip without loss, and no
// native chrono representation or clock-source tag is written to disk.
constexpr uint64_t phase_scale = uint64_t(1) << 32;
constexpr uint64_t phase_units_per_clock = phase_scale / clocks_per_second;
constexpr uint64_t nanoseconds_per_second = 1000000000ULL;

struct rtc_wall_time
{
	uint64_t seconds;
	uint32_t nanoseconds;
};

// Emulated RTC wall-time anchor, paired with the current divider phase.
static rtc_wall_time last_walltime{};
static bool rtc_stamp_pending = false;

static rtc_wall_time wall_time_now(rtc_clock::duration offset = {})
{
	const auto elapsed = std::chrono::system_clock::now().time_since_epoch() +
		std::chrono::duration_cast<std::chrono::system_clock::duration>(offset);
	if (elapsed <= decltype(elapsed)::zero()) return {0, 0};
	const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed);
	const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed - seconds);
	return {static_cast<uint64_t>(seconds.count()), static_cast<uint32_t>(nanos.count())};
}

static uint32_t phase_from_nanoseconds(uint64_t nanos)
{
	// Round to the nearest Q32 unit. Input is strictly below one second.
	return static_cast<uint32_t>((nanos * phase_scale + nanoseconds_per_second / 2) /
		nanoseconds_per_second);
}

static uint32_t phase_to_nanoseconds(uint32_t phase)
{
	const uint64_t nanos = (uint64_t(phase) * nanoseconds_per_second + phase_scale / 2) /
		phase_scale;
	// Never round a fractional phase up to a whole second.
	return static_cast<uint32_t>(nanos < nanoseconds_per_second ? nanos : nanoseconds_per_second - 1);
}

static uint32_t phase_to_clocks(uint32_t phase)
{
	// Nearest tick when changing clock modes; exact for an emulated-mode save.
	const uint64_t clocks = (uint64_t(phase) + phase_units_per_clock / 2) /
		phase_units_per_clock;
	return static_cast<uint32_t>(clocks < clocks_per_second ? clocks : clocks_per_second - 1);
}

// Calculate a nonnegative wall interval, borrowing before division. A
// backwards wall adjustment neither rewinds nor advances the RTC.
static bool wall_elapsed(rtc_wall_time now, rtc_wall_time saved, rtc_wall_time& elapsed)
{
	elapsed = {0, 0};
	if (now.seconds < saved.seconds ||
		(now.seconds == saved.seconds && now.nanoseconds < saved.nanoseconds))
		return false;

	elapsed.seconds = now.seconds - saved.seconds;
	if (now.nanoseconds < saved.nanoseconds)
	{
		--elapsed.seconds;
		elapsed.nanoseconds = static_cast<uint32_t>(nanoseconds_per_second +
			now.nanoseconds - saved.nanoseconds);
	}
	else
		elapsed.nanoseconds = now.nanoseconds - saved.nanoseconds;
	return true;
}

static uint64_t advance_counter(
	uint8_t& counter,
	uint64_t elapsed,
	const uint8_t limit,
	const uint8_t capacity)
{
	if (!elapsed)
		return 0;

	// Invalid counter values wrap at their binary capacity
	// without generating a carry.
	if (counter >= limit)
	{
		const uint64_t n = capacity - counter;

		if (elapsed < n)
		{
			counter += static_cast<uint8_t>(elapsed);
			return 0;
		}

		elapsed -= n;
		counter = 0;
	}

	// Advance the counter and calculate valid carries.
	uint64_t carry = elapsed / limit;
	const uint64_t total = counter + (elapsed % limit);

	carry += total / limit;
	counter = static_cast<uint8_t>(total % limit);

	return carry;
}

void advance(uint64_t elapsed)
{
	if (!elapsed || (live[4] & 0x40))
		return;

	// Advance seconds, generating minute increments.
	elapsed = advance_counter(live[0], elapsed, 60, 64);

	// Advance minutes, generating hour increments.
	elapsed = advance_counter(live[1], elapsed, 60, 64);

	// Advance hours, generating day increments.
	elapsed = advance_counter(live[2], elapsed, 24, 32);

	// Construct the current 9-bit day counter.
	uint64_t days = live[3] | ((live[4] & 1u) << 8);

	// Detect day counter overflow.
	if (elapsed >= 512 ||
		days + (elapsed % 512) >= 512)
	{
		live[4] |= 0x80;
	}

	// Advance and wrap the day counter.
	days = (days + (elapsed % 512)) % 512;

	live[3] = static_cast<uint8_t>(days);

	// Preserve halt and carry flags.
	live[4] = static_cast<uint8_t>(
		(live[4] & 0xC0) | (days >> 8));
}


extern char current_rom[MAX_PATH];



void rtc_init()
{
	std::memset(live, 0, sizeof(live));
	std::memset(latched, 0, sizeof(latched));
	previous_latch = 0xFF;
	last_walltime = wall_time_now();
	rtc_stamp_pending = false;
	fractional_clocks = 0;
	rtc_frame_clock = nullptr;
	rtc_frame_cursor = 0;
}

void rtc_bind_frame_clock(uint32_t& counter)
{
	rtc_frame_clock = &counter;
	rtc_frame_cursor = counter;
}

static void rtc_synchronize()
{
	if (!rtc_frame_clock) return;
	const uint32_t now = *rtc_frame_clock;
	const uint32_t elapsed = now - rtc_frame_cursor;
	rtc_frame_cursor = now; // Consume clocks even while the RTC is halted.
	if (elapsed) rtc_advance_clocks(elapsed, true);
}

void rtc_frame_boundary(uint32_t frame_clocks)
{
	if (!rtc_frame_clock) return;
	rtc_synchronize();
	// The core subtracts the same period immediately after this call.
	// Retain the overshoot, which has already been accounted for.
	rtc_frame_cursor -= frame_clocks;
}

// Commit the timestamp at a CPU/host boundary, before any unclocked wait.
void rtc_checkpoint()
{
	rtc_synchronize();
	if (rtc_stamp_pending)
	{
		last_walltime = wall_time_now();
		rtc_stamp_pending = false;
	}
}

void rtc_advance_clocks(uint32_t clocks, bool defer_stamp)
{
	if (!clocks || (live[4] & 0x40))
		return;

	// Keep the divider remainder in T-clocks. A widened sum also
	// handles large batches without overflowing a 32-bit accumulator.
	const uint64_t total = uint64_t(fractional_clocks) + clocks;
	fractional_clocks = static_cast<uint32_t>(total % clocks_per_second);
	advance(total / clocks_per_second);
	rtc_stamp_pending = true;
	if (!defer_stamp) rtc_checkpoint();
}

// Standalone callers can still advance clocks and then save without a core.
void rtc_advance_clocks(uint32_t clocks)
{
	rtc_advance_clocks(clocks, false);
}

// The frame's T-clocks have already been counted before the host waits
// for their real-time deadline. Do not count that pacing wait again on load.
void rtc_pacing_complete(rtc_clock::time_point deadline)
{
	if (!(live[4] & 0x40))
	{
		last_walltime = wall_time_now(deadline - rtc_clock::now());
		rtc_stamp_pending = false;
	}
}

uint8_t rtc_read(uint8_t reg)
{
	if (reg < 0x08 || reg > 0x0C)
		return 0xFF;

	return latched[reg - 0x08];
}
void rtc_write(uint8_t reg, uint8_t value)
{ 
	if (reg < 0x08 || reg > 0x0C) return;
	// Old halt state and divider phase apply to all elapsed clocks.
	rtc_synchronize();
	constexpr uint8_t masks[] = { 0x3F, 0x3F, 0x1F, 0xFF, 0xC1 };
	live[reg - 0x08] = value & masks[reg - 0x08];

	// Only writing the seconds register resets the divider.
	if (reg == 0x08)
	{
		fractional_clocks = 0;
	}
	// A register write can reset the divider or change the halt state.
	rtc_stamp_pending = true;
	rtc_checkpoint();
}

void rtc_latch(uint8_t value)
{
	if (previous_latch == 0 && value == 1)
	{
		rtc_synchronize();
		std::memcpy(latched, live, sizeof(live));
	}
	previous_latch = value;
}

static void make_rtc_path(const char* rom_path, char* out, size_t out_size)
{
	strncpy_s(out, out_size, rom_path, _TRUNCATE);

	char* filename = out;

	for (char* p = out; *p; ++p)
		if (*p == '\\' || *p == '/')
			filename = p + 1;

	char* dot = strrchr(filename, '.');

	if (dot)
		strcpy_s(dot, out_size - (dot - out), ".rtc");
	else
		strcat_s(out, out_size, ".rtc");
}

// Version 1 (23 bytes): magic/version, live/latched, latch byte, Unix seconds.
// Version 2 (31 bytes): same prefix, then Q0.32 divider phase and Unix
// timestamp nanoseconds. Both four-byte fields are little-endian.
constexpr unsigned rtc_v1_size = 23;
constexpr unsigned rtc_v2_size = 31;

static void write_le(uint8_t* out, uint64_t value, unsigned bytes)
{
	for (unsigned i = 0; i < bytes; ++i)
		out[i] = static_cast<uint8_t>(value >> (8 * i));
}

static uint64_t read_le(const uint8_t* in, unsigned bytes)
{
	uint64_t value = 0;
	for (unsigned i = 0; i < bytes; ++i)
		value |= uint64_t(in[i]) << (8 * i);
	return value;
}

bool rtc_save()
{
	char rtc_path[MAX_PATH];
	if (strlen(current_rom) == 0) return false;
	make_rtc_path(current_rom, rtc_path, sizeof(rtc_path));
	printf("Saving RTC state: %s\n", rtc_path);
	rtc_checkpoint();
	const uint32_t phase = static_cast<uint32_t>(uint64_t(fractional_clocks) * phase_units_per_clock);

	uint8_t data[rtc_v2_size] = { 'G','B','R',2 };
	memcpy(data + 4, live, 5);
	memcpy(data + 9, latched, 5);
	data[14] = previous_latch;
	write_le(data + 15, last_walltime.seconds, 8);
	write_le(data + 23, phase, 4);
	write_le(data + 27, last_walltime.nanoseconds, 4);
	std::ofstream file(rtc_path, std::ios::binary | std::ios::trunc);
	if (!file.write(reinterpret_cast<const char*>(data), sizeof(data))) return false;
	file.close();
	return !file.fail();
}

bool rtc_load()
{
	char rtc_path[MAX_PATH];
	if (strlen(current_rom) == 0) return false;
	make_rtc_path(current_rom, rtc_path, sizeof(rtc_path));
	uint8_t data[rtc_v2_size] = {};
	printf("Loading RTC state: %s\n", rtc_path);
	std::ifstream file(rtc_path, std::ios::binary);

	// Detect first, then validate the exact size for that version.
	if (!file.read(reinterpret_cast<char*>(data), 4) ||
		std::memcmp(data, "GBR", 3) != 0)
		return false;
	const uint8_t version = data[3];
	const unsigned size = version == 1 ? rtc_v1_size : version == 2 ? rtc_v2_size : 0;
	if (!size || !file.read(reinterpret_cast<char*>(data + 4), size - 4) ||
		file.peek() != std::char_traits<char>::eof() || file.bad())
		return false;
	file.close();

	// Validate all input before changing any live state.
	constexpr uint8_t masks[] = { 0x3F, 0x3F, 0x1F, 0xFF, 0xC1 };
	for (unsigned i = 0; i < 5; ++i)
		if ((data[4 + i] & ~masks[i]) || (data[9 + i] & ~masks[i]))
			return false;

	const uint32_t phase = version == 2 ? static_cast<uint32_t>(read_le(data + 23, 4)) : 0;
	const rtc_wall_time stamp = { read_le(data + 15, 8),
		version == 2 ? static_cast<uint32_t>(read_le(data + 27, 4)) : 0 };
	if (stamp.nanoseconds >= nanoseconds_per_second) return false;

	memcpy(live, data + 4, 5);
	memcpy(latched, data + 9, 5);
	previous_latch = data[14];
	fractional_clocks = 0;

	// Offline advancement is independent of the runtime clock source.
	const auto steady_now = rtc_clock::now();
	const auto now = wall_time_now();
	auto elapsed_now = now;
	if (version == 1) elapsed_now.nanoseconds = 0; // Legacy whole-second timestamp.
	rtc_wall_time elapsed{};
	uint64_t total_phase = phase;
	if (!(live[4] & 0x40) && wall_elapsed(elapsed_now, stamp, elapsed))
	{
		total_phase += phase_from_nanoseconds(elapsed.nanoseconds);
		advance(elapsed.seconds + total_phase / phase_scale);
	}

	const auto remainder = static_cast<uint32_t>(total_phase % phase_scale);
	fractional_clocks = phase_to_clocks(remainder);
	last_walltime = now;
	rtc_stamp_pending = false;
	if (rtc_frame_clock) rtc_frame_cursor = *rtc_frame_clock;
	return true;
}
