#include "rtc.h"
#include <chrono>
#include <fstream>
#include <cstring>
#include <cstdio>
#include <windows.h>
	
uint8_t live[5] = {};
uint8_t latched[5] = {};
uint8_t previous_latch = 0xFF;
// Runtime time is monotonic; only persisted timestamps use wall time.
using rtc_clock = std::chrono::steady_clock;
static rtc_clock::time_point last_update;
// Elapsed divider time, independent of the host-clock sampling anchor.
static rtc_clock::duration fractional{};
constexpr uint64_t day_seconds = 86400;
constexpr uint64_t cycle_seconds = 512 * day_seconds;

static uint64_t wall_seconds()
{
	const auto n = std::chrono::duration_cast<std::chrono::seconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	return n > 0 ? static_cast<uint64_t>(n) : 0;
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
	last_update = rtc_clock::now();
	fractional = {};
}

void rtc_update()
{
	const auto now = rtc_clock::now();
	const auto elapsed = now - last_update;
	last_update = now;

	// Discard time spent halted, but preserve the divider phase.
	if (live[4] & 0x40)
		return;

	fractional += elapsed;
	const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(fractional);
	fractional -= seconds;
	advance(static_cast<uint64_t>(seconds.count()));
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
	rtc_update();
	constexpr uint8_t masks[] = { 0x3F, 0x3F, 0x1F, 0xFF, 0xC1 };
	live[reg - 0x08] = value & masks[reg - 0x08];

	// Only writing the seconds register resets the divider.
	if (reg == 0x08)
		fractional = {};
}

void rtc_latch(uint8_t value)
{
	if (previous_latch == 0 && value == 1)
	{
		rtc_update();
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

// Saving and loading RTC state, versioned: magic/version, live, latched, latch state,
// eight-byte little-endian Unix timestamp. No struct padding.
bool rtc_save()
{
	char rtc_path[MAX_PATH];
	if (strlen(current_rom) == 0)
	{
		return false;
	}
	make_rtc_path(current_rom, rtc_path, sizeof(rtc_path));
	printf("Saving RTC state: %s\n", rtc_path);
	rtc_update();
	const uint64_t stamp = wall_seconds();
	uint8_t data[23] = { 'G','B','R',1 };
	memcpy(data + 4, live, 5);
	memcpy(data + 9, latched, 5);
	data[14] = previous_latch;
	for (unsigned i = 0; i < 8; ++i)
		data[15 + i] = static_cast<uint8_t>(stamp >> (8 * i));
	std::ofstream file(rtc_path, std::ios::binary | std::ios::trunc);
	if (!file.write(reinterpret_cast<const char*>(data), sizeof(data))) return false;
	file.close();
	return !file.fail();
}

bool rtc_load()
{
	char rtc_path[MAX_PATH];
	if (strlen(current_rom) == 0)
	{
		return false;
	}
	make_rtc_path(current_rom, rtc_path, sizeof(rtc_path));
	uint8_t data[23];

	printf("Loading RTC state: %s\n", rtc_path);

	std::ifstream file(rtc_path, std::ios::binary);

	if (!file.read(reinterpret_cast<char*>(data), sizeof(data)))
		return false;

	// Validate file signature and exact file size.
	if (std::memcmp(data, "GBR\x01", 4) != 0 ||
		file.peek() != std::char_traits<char>::eof())
		return false;

	file.close();

	// Validate RTC register contents.
	constexpr uint8_t masks[] = {
		0x3F, 0x3F, 0x1F, 0xFF, 0xC1
	};

	for (unsigned i = 0; i < 5; ++i)
	{
		if ((data[4 + i] & ~masks[i]) ||
			(data[9 + i] & ~masks[i]))
			return false;
	}

	// Restore the saved timestamp.
	uint64_t stamp = 0;

	for (unsigned i = 0; i < 8; ++i)
		stamp |= static_cast<uint64_t>(data[15 + i]) << (8 * i);

	// Restore RTC state.
	std::memcpy(live, data + 4, 5);
	std::memcpy(latched, data + 9, 5);

	previous_latch = data[14];
	// Account for elapsed offline time using the saved Unix timestamp.
	// A backwards wall-clock adjustment does not rewind the cartridge.
	const uint64_t now = wall_seconds();
	if (now >= stamp)
		advance(now - stamp);

	// Runtime updates are independent of subsequent wall-clock changes.
	last_update = rtc_clock::now();
	// Version 1 stores no fractional divider phase.
	fractional = {};

	return true;
}
