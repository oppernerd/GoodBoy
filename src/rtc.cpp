#include "host_file_error.h"
#include "debug_log.h"
#include "save_state.h"
#include "rtc.h"
#include "rtc_clock.h"
#include "huc3.h"
#include "tama5.h"
#include "cartridge_infrared.h"
#include "host_path.h"
#include <chrono>
#include <fstream>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include "cart.h"
	
uint8_t live[5] = {};
uint8_t latched[5] = {};
uint8_t previous_latch = 0xFF;
using rtc_clock = std::chrono::steady_clock;
// Elapsed divider time, independent of the host-clock sampling anchor.
static uint32_t fractional_clocks = 0;

// The same RTC divider drives both calendars. HuC3 additionally
// counts the whole seconds below its minute-resolution output.
static bool rtc_is_huc3 = false;
// Cartridge-defined width/period of the existing live/latched day counter.
// TPP1 exposes weeks and weekdays rather than a 9-bit day number.
static constexpr uint16_t mbc3_day_period = 512;
static constexpr uint16_t tpp1_day_period = 256 * 7;
static uint16_t rtc_day_period = mbc3_day_period;
static uint8_t rtc_day_high_mask = 1;

static uint8_t rtc_register_mask(unsigned reg, uint8_t high_mask = rtc_day_high_mask)
{
	const uint8_t masks[] = { 0x3F, 0x3F, 0x1F, 0xFF, uint8_t(0xC0 | high_mask) };
	return masks[reg];
}

static uint16_t rtc_days(const uint8_t* registers, uint8_t high_mask = rtc_day_high_mask)
{
	return uint16_t(registers[3] | ((registers[4] & high_mask) << 8));
}

static void rtc_set_days(uint8_t* registers, uint16_t days)
{
	registers[3] = uint8_t(days);
	registers[4] = uint8_t((registers[4] & 0xC0) | (days >> 8));
}
static rtc_calendar cartridge_calendar{};
static uint8_t huc3_seconds = 0;
constexpr uint32_t clocks_per_second = standard_clock_hz;
static uint32_t rtc_guest_rate = clocks_per_second;
static uint32_t rtc_guest_remainder = 0; // numerator in canonical ticks / guest Hz

// Disk fractions are unsigned Q0.32 seconds; one canonical divider tick is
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
// Only the optional real-time fast-forward policy uses this host feeder.
// The calendar and fractional divider remain the existing RTC state.
static bool rtc_fast_forward_realtime = false;
static rtc_clock::time_point rtc_realtime_anchor{};
static uint64_t rtc_realtime_remainder = 0;
// Never replace an existing RTC file that could not be loaded.
static bool rtc_save_blocked = false;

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

template<typename T>
static uint64_t advance_counter(
	T& counter,
	uint64_t elapsed,
	const uint32_t limit,
	const uint32_t capacity = 0)
{
	if (!elapsed)
		return 0;

	// Invalid counter values wrap at their binary capacity
	// without generating a carry.
	if (capacity && counter >= limit)
	{
		const uint64_t n = capacity - counter;

		if (elapsed < n)
		{
			counter += static_cast<T>(elapsed);
			return 0;
		}

		elapsed -= n;
		counter = 0;
	}

	// Advance the counter and calculate valid carries.
	uint64_t carry = elapsed / limit;
	const uint64_t total = counter + (elapsed % limit);

	carry += total / limit;
	counter = static_cast<T>(total % limit);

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

	// All day-based cartridges use this same carry operation. Only
	// the hardware's day-counter period (512 or 256 weeks) differs.
	const uint64_t days = rtc_days(live);
	if (elapsed >= rtc_day_period ||
		days + (elapsed % rtc_day_period) >= rtc_day_period)
		live[4] |= 0x80;

	rtc_set_days(live, uint16_t((days + (elapsed % rtc_day_period)) % rtc_day_period));
}






static void rtc_advance_huc3_calendar(uint64_t elapsed)
{
	const uint64_t days = advance_counter(cartridge_calendar.minutes, elapsed, 1440);
	advance_counter(cartridge_calendar.days, days, 4096);
}

static void rtc_advance_huc3_minutes(uint64_t elapsed, uint64_t first_tick, bool powered, bool realtime = false)
{
	// Split only at relevant alarms, not at every elapsed minute.
	while (elapsed)
	{
		const auto alarm = huc3_next_alarm(powered, cartridge_calendar);
		if (alarm.minutes_until > elapsed || !alarm.address)
		{
			rtc_advance_huc3_calendar(elapsed);
			break;
		}
		rtc_advance_huc3_calendar(alarm.minutes_until);
		const uint64_t at = powered ? (realtime ? first_tick :
			first_tick + (alarm.minutes_until - 1) * uint64_t(rtc_guest_rate) * 2 * 60) : 0;
		huc3_trigger_alarm(alarm.address, at, powered, cartridge_calendar);
		elapsed -= alarm.minutes_until;
		if (powered && !realtime) first_tick = at + uint64_t(rtc_guest_rate) * 2 * 60;
	}
}

// Convert the original RTC's elapsed seconds into HuC3 minute carries.
// No independent divider, oscillator cursor or host-clock progression.
static void rtc_advance_huc3_seconds(uint64_t elapsed, uint64_t first_tick, bool powered, bool realtime = false)
{
	if (!elapsed) return;
	const unsigned left = 60 - huc3_seconds;
	const uint64_t minutes = advance_counter(huc3_seconds, elapsed, 60);
	if (minutes)
		rtc_advance_huc3_minutes(minutes,
			powered ? (realtime ? first_tick : first_tick + uint64_t(left - 1) * rtc_guest_rate * 2) : 0,
			powered, realtime);
}

// TC8521 calendar registers are held by the shared RTC, not the mapper.
// Keep writable digits verbatim (including invalid BCD); only the
// calendar carry logic interprets them. Page 1 includes hour mode and
// an independent modulo-four leap-year counter.
static bool rtc_is_tama5 = false;
static uint8_t tama_pages[4][13]{};
static uint8_t tama_control = 8;
constexpr uint8_t tama_masks[2][13] = {
	{15, 7, 15, 7, 15, 3, 7, 15, 3, 15, 1, 15, 15},
	{0, 0, 15, 7, 15, 3, 7, 15, 3, 0, 1, 3, 0}
};
static uint8_t tama_mask(unsigned page, unsigned reg)
{
	return page < 2 ? tama_masks[page][reg] : uint8_t(15);
}
static unsigned tama_number(unsigned reg)
{
	return tama_pages[0][reg] + 10u * tama_pages[0][reg + 1];
}
static void tama_set_number(unsigned reg, unsigned n)
{
	tama_pages[0][reg] = uint8_t(n % 10);
	tama_pages[0][reg + 1] = uint8_t(n / 10);
}
static bool tama_valid_bcd(unsigned reg)
{
	return tama_pages[0][reg] <= 9 && tama_pages[0][reg + 1] <= 9;
}

// Invalid digits can be written on hardware. Measurements show that
// invalid odd units digits carry to a valid even digit; the precise
// behavior of all invalid dates is not known.
static bool tama_decimal_step(uint8_t& digit)
{
	if (digit >= 9 && (digit & 1))
	{
		digit = uint8_t((9 - int(digit)) & 7);
		return true;
	}
	digit = uint8_t((digit + 1) & 15);
	return false;
}
static uint64_t tama_advance_minutes_or_seconds(unsigned reg, uint64_t elapsed)
{
	uint64_t carry = 0;
	auto& low = tama_pages[0][reg];
	auto& high = tama_pages[0][reg + 1];
	// Resolve invalid BCD through bounded digit carries before using
	// arithmetic on the ordinary 00..59 counter.
	while (elapsed && (low > 9 || high > 5))
	{
		--elapsed;
		if (tama_decimal_step(low))
		{
			if ((high & 1) && high >= 5)
			{
				high = uint8_t((5 - int(high)) & 3);
				++carry;
			}
			else high = uint8_t((high + 1) & 7);
		}
	}
	if (!elapsed) return carry;
	uint8_t n = uint8_t(tama_number(reg));
	carry += advance_counter(n, elapsed, 60);
	tama_set_number(reg, n);
	return carry;
}

static unsigned tama_hour()
{
	if (tama_pages[1][10]) return tama_number(4);
	const unsigned high = tama_pages[0][5];
	return tama_pages[0][4] + 10 * (high & 1) + 12 * (high >> 1);
}

static void tama_set_hour(unsigned hour)
{
	if (tama_pages[1][10]) tama_set_number(4, hour);
	else
	{
		tama_set_number(4, hour % 12);
		tama_pages[0][5] |= uint8_t((hour / 12) << 1);
	}
}

static unsigned tama_month_length(unsigned month)
{
	constexpr unsigned lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	return lengths[month - 1] + unsigned(month == 2 && tama_pages[1][11] == 0);
}

static void tama_advance_days(uint64_t days)
{
	if (!days) return;
	auto& weekday = tama_pages[0][6];
	weekday = uint8_t((weekday + days % 7) % 7);
	unsigned month = tama_number(9), day = tama_number(7);
	// The chip accepts impossible dates, but their carry behavior is
	// not fully characterized. Normalize only when a day carry occurs.
	if (!month || month > 12 || !tama_valid_bcd(9)) month = 1;
	if (!day || day > tama_month_length(month) || !tama_valid_bcd(7)) day = 1;
	while (days)
	{
		// Calendar and leap counter repeat every 100 years. Weekday
		// has already advanced above. Large offline gaps stay bounded.
		if (tama_valid_bcd(11)) days %= 36525;
		if (!days) break;
		const unsigned span = tama_month_length(month) - day + 1;
		if (days < span) { day += unsigned(days); break; }
		days -= span;
		day = 1;
		if (++month == 13)
		{
			month = 1;
			if (tama_decimal_step(tama_pages[0][11]))
				tama_decimal_step(tama_pages[0][12]);
			tama_pages[1][11] = uint8_t((tama_pages[1][11] + 1) & 3);
		}
	}
	tama_set_number(7, day);
	tama_set_number(9, month);
}

static void rtc_advance_tama_seconds(uint64_t elapsed)
{
	if (!elapsed) return;
	elapsed = tama_advance_minutes_or_seconds(0, elapsed);
	if (!elapsed) return;
	elapsed = tama_advance_minutes_or_seconds(2, elapsed);
	tama5_rtc_carry(elapsed != 0);
	if (!elapsed) return;
	// In 12-hour mode D1 of the tens digit is AM/PM. Invalid hours
	// retain their raw digits until an hour carry normalizes them.
	uint8_t hour = uint8_t(tama_hour() % 24);
	const auto days = advance_counter(hour, elapsed, 24);
	tama_set_hour(hour);
	tama_advance_days(days);
}

static bool rtc_halted()
{
	if (rtc_is_tama5) return !(tama_control & 8);
	return !rtc_is_huc3 && (live[4] & 0x40);
}

// Shared by disk-load and the optional idle-pause policy. The existing
// wall anchor and Q32 conversion are the only source of offline time;
// the running scheduler still supplies every emulated RTC clock.
static uint32_t rtc_apply_offline_elapsed(uint32_t phase, rtc_wall_time stamp, rtc_wall_time now)
{
	rtc_wall_time elapsed{};
	uint64_t total_phase = phase;
	if (!rtc_halted() && wall_elapsed(now, stamp, elapsed))
	{
		total_phase += phase_from_nanoseconds(elapsed.nanoseconds);
		const uint64_t whole_seconds = elapsed.seconds + total_phase / phase_scale;
		if (rtc_is_huc3)
			rtc_advance_huc3_seconds(whole_seconds, 0, false);
		else if (rtc_is_tama5)
			rtc_advance_tama_seconds(whole_seconds);
		else
			advance(whole_seconds);
	}
	const auto remainder = static_cast<uint32_t>(total_phase % phase_scale);
	return phase_to_clocks(remainder);
}

void rtc_catch_up_paused()
{
	const auto now = wall_time_now();
	const auto phase = static_cast<uint32_t>(uint64_t(fractional_clocks) * phase_units_per_clock);
	fractional_clocks = rtc_apply_offline_elapsed(phase, last_walltime, now);
	last_walltime = now;
	rtc_stamp_pending = false;
}

void rtc_init()
{
	rtc_save_blocked = false;
	rtc_guest_rate = hardware_clock_hz(current_hardware_model);
	rtc_guest_remainder = 0;
	rtc_fast_forward_realtime = false;
	rtc_realtime_remainder = 0;
	rtc_is_huc3 = cartridge_loaded && cartridge_header->cartridge_type == 0xFE;
	rtc_is_tama5 = cartridge_loaded && cartridge_header->cartridge_type == 0xFD;
	const bool tpp1_clock = cartridge_loaded && cartridge_tpp1 && cart_has_rtc();
	rtc_day_period = tpp1_clock ? tpp1_day_period : mbc3_day_period;
	rtc_day_high_mask = tpp1_clock ? 7 : 1;
	std::memset(tama_pages, 0, sizeof tama_pages);
	tama_pages[0][7] = tama_pages[0][9] = 1; // deterministic new calendar: 01/01/00
	tama_pages[1][10] = 1; // 24-hour mode
	if (rtc_is_tama5) tama5_rtc_carry(true);
	tama_control = 8;
	cartridge_calendar = {};
	huc3_seconds = 0;
	std::memset(live, 0, sizeof(live));
	if (tpp1_clock) live[4] = 0x40; // TPP1 starts stopped until commanded
	std::memset(latched, 0, sizeof(latched));
	previous_latch = 0xFF;
	last_walltime = wall_time_now();
	rtc_stamp_pending = false;
	fractional_clocks = 0;
}

static void rtc_advance_clocks_at(uint32_t clocks, bool defer_stamp, uint64_t at, bool realtime = false);

// Feed elapsed monotonic time through the same divider used by the guest
// clock and offline catch-up. Carry sub-tick time across samples, including
// frequent latches, to avoid accumulating rounding drift. HuC3 command
// deadlines remain in guest clocks; real-time alarms are labeled at the
// current guest observation, not projected onto an accelerated oscillator.
static void rtc_sync_realtime_at(uint64_t at, rtc_clock::time_point now = rtc_clock::now())
{
	const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - rtc_realtime_anchor);
	if (elapsed.count() <= 0) return;
	rtc_realtime_anchor = now;
	if (rtc_halted()) return;
	const uint64_t ns = uint64_t(elapsed.count());
	const uint64_t numerator = (ns % nanoseconds_per_second) * clocks_per_second + rtc_realtime_remainder;
	uint64_t clocks = (ns / nanoseconds_per_second) * clocks_per_second + numerator / nanoseconds_per_second;
	rtc_realtime_remainder = numerator % nanoseconds_per_second;
	while (clocks)
	{
		const uint32_t batch = clocks > UINT32_MAX ? UINT32_MAX : uint32_t(clocks);
		rtc_advance_clocks_at(batch, true, at, true);
		clocks -= batch;
	}
}

void rtc_set_fast_forward_realtime(bool enabled)
{
	if (rtc_fast_forward_realtime == enabled) return;
	rtc_checkpoint(); // settle the old clock source before switching
	rtc_fast_forward_realtime = enabled;
	rtc_realtime_anchor = rtc_clock::now();
	rtc_realtime_remainder = 0;
	// Neither elapsed accelerated guest time nor elapsed wall time is
	// owed again after changing the host delivery epoch.
	last_walltime = wall_time_now();
	rtc_stamp_pending = false;
}

// A pending HuC3 command may fall inside an explicit batch of
// guest cartridge clocks. Split that batch at the command deadline.
// The MCU timestamp labels events only; it is not an RTC timebase.
static void rtc_service_huc3(uint32_t clocks)
{
	const uint64_t now = cartridge_clock_master_ticks();
	const uint64_t end = now / 2;
	uint64_t start = end >= clocks ? end - clocks : 0;
	uint64_t service;
	while (huc3_next_command_deadline(service) && service <= now)
	{
		const uint64_t dot = service / 2;
		const uint32_t before = dot > start ?
			uint32_t(dot - start < clocks ? dot - start : clocks) : 0;
		start += before;
		clocks -= before;
		if (rtc_fast_forward_realtime) rtc_sync_realtime_at(service);
		else rtc_advance_clocks_at(before, true, start * 2);
		rtc_calendar write{};
		if (huc3_service_command(service, cartridge_calendar, write))
		{
			cartridge_calendar = write;
			fractional_clocks = 0;
			rtc_guest_remainder = 0;
			huc3_seconds = 0;
			rtc_realtime_remainder = 0;
			rtc_stamp_pending = true;
		}
	}
	if (!rtc_fast_forward_realtime) rtc_advance_clocks_at(clocks, true, end * 2);
}

// Commit the timestamp at a CPU/host boundary, before any unclocked wait.
void rtc_checkpoint()
{
	if (rtc_fast_forward_realtime) rtc_sync_realtime_at(rtc_is_huc3 ? cartridge_clock_master_ticks() : 0);
	if (rtc_stamp_pending)
	{
		last_walltime = wall_time_now();
		rtc_stamp_pending = false;
	}
}

static void rtc_advance_clocks_at(uint32_t clocks, bool defer_stamp, uint64_t at, bool realtime)
{
	if (!clocks || rtc_halted())
		return;

	// Keep the divider remainder in T-clocks. A widened sum also
	// handles large batches without overflowing a 32-bit accumulator.
	// Only guest-clock batches use the faster SGB1 oscillator. Wall time,
	// offline catch-up and RTC disk fractions stay on the original divider.
	if (!realtime && rtc_guest_rate != clocks_per_second)
	{
		const uint64_t numerator = uint64_t(clocks) * clocks_per_second + rtc_guest_remainder;
		clocks = uint32_t(numerator / rtc_guest_rate);
		rtc_guest_remainder = uint32_t(numerator % rtc_guest_rate);
	}
	const uint64_t total = uint64_t(fractional_clocks) + clocks;
	fractional_clocks = static_cast<uint32_t>(total % clocks_per_second);
	if (rtc_is_huc3)
	{
		const uint64_t elapsed = total / clocks_per_second;
		if (elapsed)
		{
			// The master timestamp labels alarm events; elapsed time
			// comes only from the explicitly supplied clocks above.
			const uint64_t back = 2 * ((uint64_t(fractional_clocks) * rtc_guest_rate +
				rtc_guest_remainder) / clocks_per_second + (elapsed - 1) * rtc_guest_rate);
			rtc_advance_huc3_seconds(elapsed, realtime ? at : (at >= back ? at - back : 0), true, realtime);
		}
	}
	else if (rtc_is_tama5)
		rtc_advance_tama_seconds(total / clocks_per_second);
	else
		advance(total / clocks_per_second);
	rtc_stamp_pending = true;
	if (!defer_stamp) rtc_checkpoint();
}

void rtc_advance_clocks(uint32_t clocks, bool defer_stamp)
{
	if (rtc_is_huc3)
	{
		rtc_service_huc3(clocks);
		if (!defer_stamp) rtc_checkpoint();
		return;
	}
	if (!rtc_fast_forward_realtime) rtc_advance_clocks_at(clocks, defer_stamp, 0);
	else if (!defer_stamp) rtc_checkpoint();
}

// Standalone callers can still advance clocks and then save without a core.
void rtc_advance_clocks(uint32_t clocks)
{
	rtc_advance_clocks(clocks, false);
}

// The frame's T-clocks have already been counted before the host waits
// for their real-time deadline. Do not count that pacing wait again on load.
bool rtc_pacing_complete(rtc_clock::time_point deadline)
{
	if (rtc_halted()) return false;
	last_walltime = wall_time_now(deadline - rtc_clock::now());
	rtc_stamp_pending = false;
	return true;
}

uint8_t rtc_read(uint8_t reg)
{
	if (reg < 0x08 || reg > 0x0C)
		return 0xFF;

	return latched[reg - 0x08];
}
static void rtc_reset_divider()
{
	fractional_clocks = 0;
	rtc_guest_remainder = 0;
	rtc_realtime_remainder = 0;
}

static void rtc_live_register_changed()
{
	// A live register write can reset the divider or change halt.
	rtc_stamp_pending = true;
	rtc_checkpoint();
}

void rtc_write(uint8_t reg, uint8_t value)
{ 
	if (reg < 0x08 || reg > 0x0C) return;
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	live[reg - 0x08] = value & rtc_register_mask(reg - 0x08);

	// Only writing the seconds register resets the divider.
	if (reg == 0x08) rtc_reset_divider();
	rtc_live_register_changed();
}

void rtc_latch(uint8_t value)
{
	if (previous_latch == 0 && value == 1)
	{
		if (rtc_fast_forward_realtime) rtc_checkpoint();
		std::memcpy(latched, live, sizeof(live));
	}
	previous_latch = value;
}

// Command-driven mapper access to the same day-based RTC registers.
// These helpers only manipulate existing storage and use the original
// latch, divider reset and persistence checkpoint operations.
void rtc_write_latched(uint8_t reg, uint8_t value)
{
	if (reg >= 0x08 && reg <= 0x0C)
		latched[reg - 0x08] = value & rtc_register_mask(reg - 0x08);
}

uint8_t rtc_live_flags(bool observe)
{
	if (observe && rtc_fast_forward_realtime) rtc_checkpoint();
	return live[4] & 0xC0;
}

void rtc_update_live_flags(uint8_t clear, uint8_t set)
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	live[4] = uint8_t((live[4] & ~(clear & 0xC0)) | (set & 0xC0));
	rtc_live_register_changed();
}

void rtc_apply_latched_time()
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	// One atomic calendar write. Halt and overflow belong to live status.
	std::memcpy(live, latched, 4);
	rtc_set_days(live, rtc_days(latched));
	rtc_reset_divider();
	rtc_live_register_changed();
}

// TAMA6 commands use the already-settled guest RTC. Only the optional
// real-time fast-forward feeder needs sampling here, just as on MBC3.
uint8_t rtc_tama_read(uint8_t page, uint8_t reg)
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	tama_control = uint8_t((tama_control & 12) | (page & 3));
	if (reg < 13) return tama_pages[page & 3][reg];
	return reg == 13 ? tama_control : 0;
}

void rtc_tama_write(uint8_t page, uint8_t reg, uint8_t value)
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	page &= 3;
	tama_control = uint8_t((tama_control & 12) | page);
	// TAMA6 filters writes to shared PAGE/TEST/RESET registers.
	if (reg >= 13) return;
	tama_pages[page][reg] = value & tama_mask(page, reg);
	if (page == 0 || (page == 1 && (reg == 10 || reg == 11)))
	{
		rtc_stamp_pending = true;
		rtc_checkpoint();
	}
}

void rtc_tama_set_running(bool running)
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	if (running)
	{
		tama_control |= 8;
		tama_set_number(0, 0);
		rtc_reset_divider();
	}
	else tama_control &= 7;
	rtc_stamp_pending = true;
	rtc_checkpoint();
}

void rtc_tama_set_alarm(bool enabled)
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	if (enabled) tama_control |= 4;
	else tama_control &= 11;
}

uint8_t rtc_tama_read_pair(unsigned reg)
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	return uint8_t(tama_pages[0][reg] | (tama_pages[0][reg + 1] << 4));
}

void rtc_tama_write_pair(unsigned reg, uint8_t value)
{
	if (rtc_fast_forward_realtime) rtc_checkpoint();
	tama_pages[0][reg] = value & 15;
	tama_pages[0][reg + 1] = (value >> 4) & tama_mask(0, reg + 1);
	rtc_stamp_pending = true;
	rtc_checkpoint();
}

// GBR v3: the original 31-byte v2 clock record, followed by any
// additional actual RTC register bytes belonging to the attached
// hardware. MBC3 has no extension; HuC3 has its RTC alarm registers,
// and TAMA5 has its remaining TC8521 register pages.
// The ROM header supplies the register count; no mapper ID, size tag,
// duplicate calendar, derived caches or execution state is serialized.
// All variants share the same header, timestamp/phase offsets and I/O.
constexpr unsigned rtc_v1_size = 23;
constexpr unsigned rtc_v2_size = 31;
constexpr unsigned rtc_v3_base_size = rtc_v2_size;
constexpr unsigned rtc_v3_max_size = rtc_v3_base_size + huc3_rtc_register_bytes;
// TAMA5 uses the common base clock slots for its 13 packed timer
// digits and PAGE control. Alarm and the two free pages append seven
// packed bytes apiece. No duplicate calendar or MCU register data.
constexpr unsigned tama_page_bytes = 7;
constexpr unsigned tama_rtc_register_bytes = 3 * tama_page_bytes;
static_assert(tama_rtc_register_bytes <= huc3_rtc_register_bytes);
static void tama_pack_page(uint8_t* out, const uint8_t (&page)[13])
{
	for (unsigned i = 0; i < 13; ++i)
		out[i / 2] |= uint8_t(page[i] << (4 * (i & 1)));
}

static bool tama_unpack_page(uint8_t (&out)[13], const uint8_t* in, unsigned page)
{
	if (in[6] & 0xF0) return false;
	for (unsigned i = 0; i < 13; ++i)
	{
		out[i] = uint8_t((in[i / 2] >> (4 * (i & 1))) & 15);
		if (out[i] & ~tama_mask(page, i)) return false;
	}
	return true;
}


static rtc_record_kind active_record_kind()
{
	return rtc_is_huc3 ? rtc_record_kind::huc3 : rtc_is_tama5 ? rtc_record_kind::tama5 :
		rtc_day_period == tpp1_day_period ? rtc_record_kind::tpp1 : rtc_record_kind::mbc3;
}

static unsigned rtc_record_size(rtc_record_kind kind, uint8_t version)
{
	return version == 1 ? rtc_v1_size : version == 2 ? rtc_v2_size :
		version == 3 ? rtc_v3_base_size + (kind == rtc_record_kind::huc3 ? huc3_rtc_register_bytes :
			kind == rtc_record_kind::tama5 ? tama_rtc_register_bytes : 0) : 0;
}

static unsigned rtc_v3_size() { return rtc_record_size(active_record_kind(), 3); }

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

// Local decoded disk payload only; no live RTC or wall time is touched.
struct decoded_rtc_record
{
	uint8_t restored_live[5]{}, restored_latched[5]{};
	uint8_t restored_latch = 0xFF;
	rtc_calendar calendar{};
	uint8_t seconds = 0;
	uint32_t phase = 0;
	rtc_wall_time stamp{};
	uint8_t restored_tama_pages[4][13]{};
	uint8_t restored_tama_control = 0;
	rtc_calendar clock_latch{};
};

static bool decode_rtc_record(std::span<const uint8_t> bytes, rtc_record_kind kind,
	decoded_rtc_record& out, std::string& error)
{
	const auto reject = [&](const std::string& reason) { error = reason; return false; };
	if (kind == rtc_record_kind::none) return reject("Cartridge has no RTC");
	if (bytes.size() < 4) return reject("truncated RTC header");
	const auto* data = bytes.data();
	if (std::memcmp(data, "GBR", 3) != 0) return reject("invalid signature (expected GBR)");
	const uint8_t version = data[3];
	const auto size = rtc_record_size(kind, version);
	if (!size || bytes.size() != size) return reject("unexpected RTC record version or size");
	const bool is_huc3 = kind == rtc_record_kind::huc3, is_tama5 = kind == rtc_record_kind::tama5;
	const uint16_t day_period = kind == rtc_record_kind::tpp1 ? tpp1_day_period : mbc3_day_period;
	const uint8_t high_mask = kind == rtc_record_kind::tpp1 ? 7 : 1;
	if (is_huc3 && version != 3) return reject("GBR version does not contain HuC3 RTC registers");
	if (is_tama5 && version != 3) return reject("GBR version does not contain TAMA5 RTC registers");
	// The original GBR offsets and numeric units are unchanged.
	out.phase = version >= 2 ? uint32_t(read_le(data + 23, 4)) : 0;
	out.stamp = {read_le(data + 15, 8),
		version >= 2 ? uint32_t(read_le(data + 27, 4)) : 0};
	if (out.stamp.nanoseconds >= nanoseconds_per_second)
		return reject("invalid timestamp nanoseconds: " + std::to_string(out.stamp.nanoseconds));

	if (is_tama5)
	{
		if (!tama_unpack_page(out.restored_tama_pages[0], data + 4, 0) ||
			data[11] > 15 || data[12] || data[13] || data[14])
			return reject("invalid TAMA5 timer/PAGE register bytes");
		out.restored_tama_control = data[11];
		for (unsigned i = 1; i < 4; ++i)
			if (!tama_unpack_page(out.restored_tama_pages[i],
				data + rtc_v3_base_size + (i - 1) * tama_page_bytes, i))
				return reject("invalid TAMA5 RTC register page " + std::to_string(i));
	}
	else if (!is_huc3)
	{
		for (unsigned i = 0; i < 5; ++i)
		{
			const auto mask = rtc_register_mask(i, high_mask);
			if ((data[4 + i] & ~mask) || (data[9 + i] & ~mask))
				return reject(std::string(day_period == mbc3_day_period ?
					"invalid bits in MBC3 RTC register " : "invalid bits in TPP1 RTC register ") + std::to_string(8 + i) +
					(data[4 + i] & ~mask ? " (live)" : " (latched)"));
		}
		// The same live/latched day-count fields and GBR record are used.
		// MBC3's mask already enforces its period; TPP1's is non-binary.
		if (rtc_days(data + 4, high_mask) >= day_period || rtc_days(data + 9, high_mask) >= day_period)
			return reject("RTC day counter exceeds the cartridge's calendar period");
		memcpy(out.restored_live, data + 4, 5);
		memcpy(out.restored_latched, data + 9, 5);
		out.restored_latch = data[14];
	}
	else
	{
		// Preserve invalid 12-bit guest values, as before, but reject
		// wider disk values. There is no serialized mapper identifier.
		out.calendar = {uint16_t(read_le(data + 4, 2)),
			uint16_t(read_le(data + 6, 2))};
		out.seconds = data[8];
		out.clock_latch = {uint16_t(read_le(data + 9, 2)),
			uint16_t(read_le(data + 11, 2))};
		if (out.calendar.minutes >= 4096 || out.calendar.days >= 4096)
			return reject("HuC3 live calendar exceeds its 12-bit register width");
		if (out.seconds >= 60)
			return reject("invalid HuC3 seconds: " + std::to_string(out.seconds));
		if (out.clock_latch.minutes >= 4096 || out.clock_latch.days >= 4096)
			return reject("HuC3 latched calendar exceeds its 12-bit register width");
		if (data[13] || data[14] != 0xFF)
			return reject("invalid HuC3 reserved latch bytes");
	}

	if (is_huc3 && !huc3_validate_rtc_registers(data + rtc_v3_base_size))
		return reject("invalid HuC3 RTC alarm registers");
	return true;
}

bool rtc_validate_record(std::span<const uint8_t> data, rtc_record_kind kind, std::string& error)
{
	decoded_rtc_record decoded;
	return decode_rtc_record(data, kind, decoded, error);
}

bool rtc_save(std::string* errors)
{
	if (cart_rom_path().empty()) return false;
	const auto rtc_path = cart_sidecar_path(cart_rom_path(), cart_sidecar::rtc);
	if (!cart_persistence_safe() || cart_protected_input(rtc_path))
	{
		report_file_error(errors, "RTC path points to the ROM file: " + host_path_to_utf8(rtc_path));
		return false;
	}
	if (rtc_save_blocked)
	{
		report_file_error(errors, "RTC save skipped: existing file was not loaded: " + host_path_to_utf8(rtc_path));
		return false;
	}
	dbgprintf("Saving RTC state: %s\n", host_path_to_utf8(rtc_path).c_str());
	rtc_checkpoint();
	const uint32_t phase = static_cast<uint32_t>(uint64_t(fractional_clocks) * phase_units_per_clock);

	uint8_t data[rtc_v3_max_size] = { 'G','B','R',3 };
	if (rtc_is_tama5)
	{
		tama_pack_page(data + 4, tama_pages[0]);
		data[11] = tama_control;
		for (unsigned i = 1; i < 4; ++i)
			tama_pack_page(data + rtc_v3_base_size + (i - 1) * tama_page_bytes, tama_pages[i]);
	}
	else if (!rtc_is_huc3)
	{
		memcpy(data + 4, live, 5);
		memcpy(data + 9, latched, 5);
		data[14] = previous_latch;
	}
	else
	{
		// Same live and latched payload slots; HuC3 has a
		// minute-of-day/day calendar plus the elapsed whole seconds.
		write_le(data + 4, cartridge_calendar.minutes, 2);
		write_le(data + 6, cartridge_calendar.days, 2);
		data[8] = huc3_seconds;
		const auto latch = huc3_read_clock_latch();
		write_le(data + 9, latch.minutes, 2);
		write_le(data + 11, latch.days, 2);
		data[14] = 0xFF; // MBC3 latch-edge state is not used by HuC3
		huc3_read_rtc_registers(data + rtc_v3_base_size);
	}
	write_le(data + 15, last_walltime.seconds, 8);
	write_le(data + 23, phase, 4);
	write_le(data + 27, last_walltime.nanoseconds, 4);
	std::ofstream file(rtc_path, std::ios::binary | std::ios::trunc);
	if (!file.is_open())
	{
		report_file_error(errors, "Could not open RTC file for writing: " + host_path_to_utf8(rtc_path));
		return false;
	}
	if (!file.write(reinterpret_cast<const char*>(data), rtc_v3_size()))
	{
		report_file_error(errors, "Could not write RTC file: " + host_path_to_utf8(rtc_path));
		return false;
	}
	file.close();
	if (file.fail())
	{
		report_file_error(errors, "Could not flush or close RTC file: " + host_path_to_utf8(rtc_path));
		return false;
	}
	return true;
}

bool rtc_load(std::string* errors)
{
	if (cart_rom_path().empty()) return false;
	const auto rtc_path = cart_sidecar_path(cart_rom_path(), cart_sidecar::rtc);
	if (!cart_persistence_safe() || cart_protected_input(rtc_path))
	{
		rtc_save_blocked = true;
		report_file_error(errors, "RTC path points to the ROM file: " + host_path_to_utf8(rtc_path));
		return false;
	}
	uint8_t data[rtc_v3_max_size] = {};
	dbgprintf("Loading RTC state: %s\n", host_path_to_utf8(rtc_path).c_str());
	errno = 0;
	std::ifstream file(rtc_path, std::ios::binary);
	const int open_error = errno;

	// Missing files may be created. Any other read failure, including
	// unexpected headers and sizes, must leave the existing file intact.
	// Mark the file protected until the full load succeeds.
	rtc_save_blocked = true;
	if (!file)
	{
		std::error_code ec;
		const auto status = std::filesystem::symlink_status(rtc_path, ec);
		if (status.type() == std::filesystem::file_type::not_found &&
			(!ec || ec == std::errc::no_such_file_or_directory))
		{
			rtc_save_blocked = false;
			dbgprintf("RTC file does not exist yet; a new file will be created on save.\n");
		}
		else
		{
			const auto reason = ec ? ec.message() :
				open_error ? std::error_code(open_error, std::generic_category()).message() :
				std::string("unable to open existing file");
			report_file_error(errors, "RTC load failed (" + host_path_to_utf8(rtc_path) + "): " + reason +
				"; existing RTC file will not be overwritten.");
		}
		return false;
	}

	const auto reject = [&](const std::string& reason) {
		report_file_error(errors, "RTC file rejected (" + host_path_to_utf8(rtc_path) + "): " + reason +
			"; existing RTC file will not be overwritten.");
		return false;
	};

	// One reader and one validation/commit path. Decode older payloads
	// into the same local representation; never create a second RTC.
	if (!file.read(reinterpret_cast<char*>(data), 4))
		return reject(file.bad() ? "I/O error reading header" :
			"truncated header (expected 4 bytes, read " + std::to_string(file.gcount()) + ")");
	if (std::memcmp(data, "GBR", 3) != 0)
		return reject("invalid signature (expected GBR)");
	const uint8_t version = data[3];
	const unsigned size = rtc_record_size(active_record_kind(), version);
	if (!size)
		return reject("unsupported GBR version " + std::to_string(version));
	if (!file.read(reinterpret_cast<char*>(data + 4), size - 4))
		return reject(file.bad() ? "I/O error reading RTC payload" :
			"truncated file (expected " + std::to_string(size) + " bytes, read " +
			std::to_string(4 + file.gcount()) + ")");
	if (file.peek() != std::char_traits<char>::eof())
		return reject("unexpected trailing data (expected exactly " + std::to_string(size) + " bytes)");
	if (file.bad())
		return reject("I/O error checking end of file");
	file.close();

	decoded_rtc_record decoded;
	std::string decode_error;
	if (!decode_rtc_record(std::span<const uint8_t>(data, size), active_record_kind(), decoded, decode_error))
		return reject(decode_error);

	// Restore the actual RTC alarm registers before offline advancement.
	// The setter validates its entire payload before applying it.
	if (rtc_is_huc3 && !huc3_write_rtc_registers(data + rtc_v3_base_size))
		return reject("invalid HuC3 RTC alarm registers");

	// Commit the validated live and latched calendar data.
	memcpy(live, decoded.restored_live, 5);
	memcpy(latched, decoded.restored_latched, 5);
	previous_latch = decoded.restored_latch;
	cartridge_calendar = decoded.calendar;
	huc3_seconds = decoded.seconds;
	if (rtc_is_huc3) huc3_write_clock_latch(decoded.clock_latch);
	if (rtc_is_tama5)
	{
		std::memcpy(tama_pages, decoded.restored_tama_pages, sizeof tama_pages);
		tama_control = decoded.restored_tama_control;
		tama5_rtc_carry(true);
	}
	fractional_clocks = 0;

	// Original offline calculation: one wall interval, one Q32 phase
	// addition, one whole-second advance and one conversion to ticks.
	const auto now = wall_time_now();
	auto elapsed_now = now;
	if (version == 1) elapsed_now.nanoseconds = 0; // Legacy whole-second timestamp.
	fractional_clocks = rtc_apply_offline_elapsed(decoded.phase, decoded.stamp, elapsed_now);
	rtc_guest_remainder = 0;
	last_walltime = now;
	rtc_stamp_pending = false;
	rtc_save_blocked = false;
	return true;
}



void rtc_state(state_archive& ar, bool restore_live)
{
	// Model-tagged payload extension; other models retain byte-for-byte
	// state layout. Live-RTC restores (including rewind) retain live phase.
	if (rtc_guest_rate != clocks_per_second)
	{
		auto remainder = rtc_guest_remainder;
		ar.bounded(remainder, rtc_guest_rate - 1);
		if (ar.loading() && ar.good() && restore_live) rtc_guest_remainder = remainder;
	}
	if (rtc_is_tama5)
	{
		// Calendar, hour mode, leap counter and timer-enable are live
		// battery-clock state. Other page registers and the page/alarm
		// selection are guest hardware and restore under either policy.
		uint8_t pages[4][13];
		std::memcpy(pages, tama_pages, sizeof pages);
		auto control = tama_control;
		auto phase = fractional_clocks;
		for (unsigned p = 0; p < 4; ++p)
			for (unsigned i = 0; i < 13; ++i)
				ar.checked(pages[p][i], [p, i](uint8_t v) { return !(v & ~tama_mask(p, i)); });
		ar.bounded(control, uint8_t(15));
		ar.bounded(phase, clocks_per_second - 1);
		if (ar.loading() && ar.good())
		{
			if (restore_live)
			{
				std::memcpy(tama_pages, pages, sizeof tama_pages);
				tama_control = control;
				fractional_clocks = phase;
			}
			else
			{
				const uint8_t hour_mode = tama_pages[1][10], leap = tama_pages[1][11];
				for (unsigned p = 1; p < 4; ++p)
					std::memcpy(tama_pages[p], pages[p], sizeof pages[p]);
				tama_pages[1][10] = hour_mode;
				tama_pages[1][11] = leap;
				tama_control = uint8_t((tama_control & 8) | (control & 7));
			}
		}
		return;
	}

	uint8_t saved_live[5];
	std::memcpy(saved_live, live, sizeof live);
	auto phase = fractional_clocks;
	auto calendar = cartridge_calendar;
	auto seconds = huc3_seconds;
	ar(saved_live, latched, previous_latch);
	ar.bounded(phase, clocks_per_second - 1);
	ar.bounded(calendar.minutes, uint16_t(4095));
	ar.bounded(calendar.days, uint16_t(4095));
	ar.bounded(seconds, uint8_t(59));
	if (ar.loading() && restore_live)
	{
		std::memcpy(live, saved_live, sizeof live);
		fractional_clocks = phase;
		cartridge_calendar = calendar;
		huc3_seconds = seconds;
	}
}

void rtc_state_reanchor()
{
	last_walltime = wall_time_now();
	rtc_stamp_pending = false;
}
