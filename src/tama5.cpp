#include "tama5.h"
#include "rtc.h"
#include "memory_bus.h"
#include "save_state.h"

namespace
{
	// TAMA5/TAMA6 mailbox. The TC8521 registers and timebase are
	// owned by rtc.cpp; the 32 bytes of battery RAM live in ERAM.
	struct mapper_state
	{
		uint8_t rom_bank = 1;
		uint8_t selected = 0;
		uint8_t input = 0, address = 0, output = 0;
		bool ready = false;
		// Volatile TAMA6 atomic-read latches, not another calendar.
		// FF is an empty latch; neither RTC register pair can return it.
		uint8_t minute = 0xFF, hour = 0xFF;
	} state;

	uint8_t read_cached_pair(unsigned reg, uint8_t& cached)
	{
		// Always settle the shared RTC first. A carry may invalidate the
		// latch during real-time fast-forward, even if it was populated.
		const auto current = rtc_tama_read_pair(reg);
		if (cached == 0xFF) cached = current;
		return cached;
	}

	// Only the documented TAMA6 commands are decoded here. The RTC
	// supplies or accepts actual register values; there is no MCU clock.
	void execute_mcu(uint8_t command)
	{
		switch (command)
		{
		case 0x40: rtc_tama_set_running(false); break;
		case 0x41: rtc_tama_set_running(true); break; // reset seconds
		case 0x44: rtc_tama_write_pair(2, state.input); state.minute = uint8_t(state.input & 0x7F); break;
		case 0x45: rtc_tama_write_pair(4, state.input); state.hour = uint8_t(state.input & 0x3F); break;
		case 0x46: state.output = read_cached_pair(2, state.minute); break;
		case 0x47: state.output = read_cached_pair(4, state.hour); break;
		case 0x50: rtc_tama_set_alarm(false); break;
		case 0x51: rtc_tama_set_alarm(true); break;
		default: break; // undocumented TAMA6 firmware commands
		}
	}

	void execute()
	{
		const auto address = state.address;
		if (address < 0x20)
			eram[address] = state.input;
		else if (address < 0x40)
			state.output = eram[address & 0x1F];
		else if (address >= 0x80 && address <= 0x87)
		{
			const uint8_t page = (address >> 1) & 3;
			const uint8_t reg = state.input & 15;
			if (address & 1)
				state.output = rtc_tama_read(page, reg);
			else
				rtc_tama_write(page, reg, state.input >> 4);
		}
		else if (address >= 0x40 && address < 0x70)
			execute_mcu(address);
		else if (address >= 0x70 && address < 0x80)
			state.output = address; // observed echo, no known device
	}
}

void tama5_reset() { state = {}; }
uint8_t tama5_rom_bank() { return state.rom_bank; }

uint8_t tama5_read_register(uint16_t addr)
{
	// Upper bits are undriven. The selector/data pair is mirrored
	// through the external aperture; odd reads do not clock the MCU.
	if (addr & 1) return 0xFF;
	if (!state.ready) return 0xF0;
	switch (state.selected)
	{
	case 0x0A: return 0xF1;
	case 0x0C: return uint8_t(0xF0 | (state.output & 15));
	case 0x0D: return uint8_t(0xF0 | (state.output >> 4));
	default: return 0xF0;
	}
}

bool tama5_write_register(uint16_t addr, uint8_t value)
{
	value &= 15;
	if (addr & 1)
	{
		state.selected = value;
		if (value == 0x0A) state.ready = true;
		return false;
	}
	if (!state.ready) return false;
	const uint8_t old_bank = state.rom_bank;
	switch (state.selected)
	{
	case 0: state.rom_bank = (state.rom_bank & 0x10) | value; break;
	case 1: state.rom_bank = (state.rom_bank & 15) | ((value & 1) << 4); break;
	case 4: state.input = (state.input & 0xF0) | value; break;
	case 5: state.input = (state.input & 15) | (value << 4); break;
	case 6: state.address = (state.address & 15) | (value << 4); break;
	case 7:
		state.address = (state.address & 0xF0) | value;
		execute();
		break;
	default: break;
	}
	return old_bank != state.rom_bank;
}

void tama5_state_fields(state_archive& ar)
{
	ar.bounded(state.rom_bank, uint8_t(31));
	ar.bounded(state.selected, uint8_t(15));
	ar(state.input, state.address, state.output, state.ready);
}

// The precise MCU polling cadence is unknown. Invalidate only at the
// corresponding real TC8521 carry, including batched/offline advancement.
void tama5_rtc_carry(bool hour)
{
	state.minute = 0xFF;
	if (hour) state.hour = 0xFF;
}

void tama5_rtc_cache_state(state_archive& ar, bool restore_rtc)
{
	// Optional TAMA5-only tail. Old payloads have no latches, and the
	// existing payload remains identical when both latches are empty.
	uint8_t minute = 0xFF, hour = 0xFF;
	if (ar.saving())
	{
		minute = state.minute;
		hour = state.hour;
		if (minute == 0xFF && hour == 0xFF) return;
	}
	if (ar.saving() || !ar.complete())
	{
		ar.checked(minute, [](uint8_t v) { return v <= 0x7F || v == 0xFF; });
		ar.checked(hour, [](uint8_t v) { return v <= 0x3F || v == 0xFF; });
	}
	if (ar.loading() && ar.good())
	{
		// A retained live clock must not regain a latch from an earlier
		// calendar epoch. The mailbox output itself is restored as usual.
		state.minute = restore_rtc ? minute : uint8_t(0xFF);
		state.hour = restore_rtc ? hour : uint8_t(0xFF);
	}
}
